#include "TextureStreaming.h"
#include "Features/Upscaling.h"
#include "Globals.h"
#include "Menu/FeaturePresets.h"
#include "Menu/SettingsPage.h"
#include "State.h"
#include "TextureStreaming/ConsumerInventory.h"
#include "TextureStreaming/DemandDiagnostics.h"
#include "TextureStreaming/Diagnostics.h"
#include "TextureStreaming/GeometryDemand.h"
#include "TextureStreaming/LoadHooks.h"
#include "TextureStreaming/MaterialDemandCache.h"
#include "TextureStreaming/Presets.h"
#include "TextureStreaming/Preview.h"
#include "TextureStreaming/RestorationCache.h"
#include "TextureStreaming/RestorationPriority.h"
#include "TextureStreaming/RestorationQueue.h"
#include "TextureStreaming/Settings.h"
#include "TextureStreaming/TextureData.h"
#include "TextureStreaming/WorkSchedule.h"
#include "TruePBR/TextureEnumeration.h"
#include "Utils/Game.h"
#include "Utils/GpuMemoryBudget.h"
#include "Utils/RendererContextAccess.h"
#include "Utils/ResourceName.h"
#include "Utils/UI.h"
#include "Utils/VirtualFunctionHook.h"
#ifdef DEVBENCH_BRIDGE_ENABLED
#	include "Diagnostics/EngineStutterMonitor.h"
#	include "Diagnostics/AssetLoadHooks.h"
#endif
#ifdef TRACY_SUPPORT
#	include "TextureStreaming/TracyDiagnostics.h"
#	include <cstdio>
#endif
#include <RE/P/PlayerCharacter.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <stop_token>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace RE
{
	BSShaderProperty::ForEachVisitor::~ForEachVisitor() = default;
}

namespace
{
	using Microsoft::WRL::ComPtr;
	using Memory = Util::GpuMemoryBudget;
	namespace Policy = TextureStreamingPolicy;
	using Diagnostics = StreamingTextures::Diagnostics;
	using Block = Diagnostics::Block;
	using Exclusion = Diagnostics::Exclusion;
	constexpr auto streamingConflictWarning = "SPS is active, so CSX texture streaming is inactive. Disable SPS and restart the game to use CSX texture streaming.";
	constexpr std::size_t maximumRecords = 16384, maximumConsumers = 256, maximumFrontier = 16384;

	/** Visits used child slots, rejecting implausible addresses and inventory overflow before retention. */
	template <class Children, class Visitor>
	bool VisitInventoryChildren(const Children& children, std::size_t available, Visitor&& visit)
	{
		const auto capacity = children.capacity();
		const auto slots = children.free_idx();
		const auto count = children.size();
		const auto* data = children.begin();
		if (slots > capacity || count > slots || count > available ||
			(capacity && !Util::IsLikelyValidPointer(data)))
			return false;
		std::size_t observed = 0;
		// NiTArray::end() includes unused capacity; free_idx() includes active slots and holes.
		for (std::uint32_t index = 0; index < slots; ++index) {
			auto* child = data[index].get();
			if (!child)
				continue;
			// Address plausibility does not establish lifetime against concurrent native mutation.
			if (!Util::IsLikelyValidPointer(child) || observed >= count)
				return false;
			++observed;
			visit(child);
		}
		return observed == count;
	}

	std::atomic_bool originHookReady{ false };
	std::atomic_uint64_t originSerial{ 0 };
	// DDS-loader ABI and runtime addresses reference dnai92/SPS; see README.md#texture-streaming-reference.
	using DDSLoader = std::int32_t (*)(void*, void*, RE::BSGraphics::Texture**, void*, std::uint64_t, std::uint64_t);
	DDSLoader originalDDSLoader = nullptr;

	std::int32_t LoadDDS(void* device, void* stream, RE::BSGraphics::Texture** output, void* header, std::uint64_t maximum, std::uint64_t flags)
	{
		auto remembered = StreamingTextures::LoadHooks::Prepare(static_cast<ID3D11Device*>(device), maximum);
		const auto limit = remembered ? (std::max(remembered->size.full.Width, remembered->size.full.Height) >> remembered->size.drop) : maximum;
		std::int32_t result;
		{
#ifdef DEVBENCH_BRIDGE_ENABLED
			CSX::Diagnostics::Stutters::AssetScope asset(CSX::Diagnostics::Stutters::AssetKind::Texture, {}, "Texture::NativeDDSLoad");
#endif
			result = originalDDSLoader(device, stream, output, header, limit, flags);
#ifdef DEVBENCH_BRIDGE_ENABLED
			asset.Result(result >= 0 && output && *output && (*output)->texture, result);
#endif
		}
		if (result >= 0 && output && *output && (*output)->texture) {
			const StreamingTextures::Origin origin{ ++originSerial, false };
			const auto status = StreamingTextures::WriteOrigin(REX::W32::AsReal((*output)->texture), origin);
			if (FAILED(status))
				logger::warn("[TextureStreaming] DDS provenance unavailable: 0x{:08X}", static_cast<std::uint32_t>(status));
		}
		if (remembered)
			StreamingTextures::LoadHooks::Complete(std::move(*remembered), result >= 0 && output && *output ? REX::W32::AsReal((*output)->texture) : nullptr, result >= 0);
		return result;
	}

	std::optional<std::string> TexturePath(RE::NiSourceTexture* texture, std::uint32_t& categories)
	{
		if (!texture || !texture->name.c_str() || !*texture->name.c_str())
			return std::nullopt;
		std::string path = StreamingTextures::NormalizeTexturePath(texture->name.c_str());
		const auto required = StreamingTextures::PathCategories(path);
		if (!required)
			return std::nullopt;
		categories = *required;
		return path;
	}

	nlohmann::json DiagnosticStatus(const Diagnostics& value, const Diagnostics& initial = {})
	{
		nlohmann::json excluded = nlohmann::json::object(), blocked = nlohmann::json::object();
		bool hasBlockedChecks = false;
		for (std::size_t i = 0; i < value.excluded.size(); ++i)
			excluded[std::string(Diagnostics::exclusionNames[i])] = value.excluded[i] - initial.excluded[i];
		for (std::size_t i = 0; i < value.blocked.size(); ++i) {
			const auto count = value.blocked[i] - initial.blocked[i];
			blocked[std::string(Diagnostics::blockNames[i])] = count;
			hasBlockedChecks |= count != 0;
		}
		return { { "nodesVisited", value.nodesVisited - initial.nodesVisited },
			{ "geometryObservations", value.geometryObservations - initial.geometryObservations },
			{ "staticGeometryObservations", value.staticGeometryObservations - initial.staticGeometryObservations },
			{ "supportedMaterialObservations", value.supportedMaterialObservations - initial.supportedMaterialObservations },
			{ "measurableGeometryObservations", value.measurableGeometryObservations - initial.measurableGeometryObservations },
			{ "textureObservations", value.textureObservations - initial.textureObservations },
			{ "candidateRegistrations", value.candidateRegistrations - initial.candidateRegistrations },
			{ "scansCompleted", value.scansCompleted - initial.scansCompleted },
			{ "demandChecks", value.demandChecks - initial.demandChecks },
			{ "shrinkCandidates", value.shrinkCandidates - initial.shrinkCandidates },
			{ "requiredRestoreCandidates", value.requiredRestoreCandidates - initial.requiredRestoreCandidates },
			{ "retiredReplacements", value.retiredReplacements - initial.retiredReplacements },
			{ "retiredReductions", value.retiredReductions - initial.retiredReductions },
			{ "retiredLogicalReductionBytes", value.retiredLogicalReductionBytes - initial.retiredLogicalReductionBytes },
			{ "retiredCancelledUploads", value.retiredCancelledUploads - initial.retiredCancelledUploads },
			{ "excludedObservations", std::move(excluded) }, { "blockedChecks", std::move(blocked) }, { "lastBlock", hasBlockedChecks ? value.LastBlock() : "none" } };
	}

#ifdef DEVBENCH_BRIDGE_ENABLED
	template <std::size_t Count>
	nlohmann::json DiagnosticSampleStatus(const StreamingTextures::DiagnosticSamples<Count>& value, const std::array<std::string_view, Count>& names)
	{
		auto result = nlohmann::json::object();
		for (std::size_t i = 0; i < Count; ++i)
			if (value.observed[i])
				result[std::string(names[i])] = { { "texturePath", value.texturePaths[i] }, { "geometryName", value.geometryNames[i] } };
		return result;
	}

	nlohmann::json MaterialDiagnosticStatus(const StreamingTextures::MaterialDiagnostics& value)
	{
		nlohmann::json reasons = nlohmann::json::object(), types = nlohmann::json::object();
		nlohmann::json flags = nlohmann::json::object(), samples = nlohmann::json::object();
		for (std::size_t i = 0; i < value.reasons.size(); ++i) {
			const auto name = std::string(value.names[i]);
			reasons[name] = value.reasons[i];
			if (value.reasons[i]) {
				const auto& sample = value.samples[i];
				samples[name] = { { "geometryName", value.geometryNames[i] }, { "geometryType", sample.geometryType },
					{ "shaderFlags", sample.flags }, { "disallowedFlags", sample.disallowedFlags },
					{ "materialType", sample.materialType == UINT32_MAX ? nlohmann::json(nullptr) : nlohmann::json(sample.materialType) },
					{ "materialFeature", sample.materialFeature == UINT32_MAX ? nlohmann::json(nullptr) : nlohmann::json(sample.materialFeature) } };
			}
		}
		for (std::size_t i = 0; i < value.geometryTypes.size(); ++i)
			if (value.geometryTypes[i])
				types[std::to_string(i)] = value.geometryTypes[i];
		for (std::size_t i = 0; i < value.disallowedFlagBits.size(); ++i)
			if (value.disallowedFlagBits[i])
				flags[std::to_string(i)] = value.disallowedFlagBits[i];
		return { { "reasons", std::move(reasons) }, { "geometryTypes", std::move(types) },
			{ "disallowedFlagBits", std::move(flags) }, { "samples", std::move(samples) } };
	}

	nlohmann::json DemandDiagnosticStatus(const StreamingTextures::DemandDiagnostics& value)
	{
		nlohmann::json reasons = nlohmann::json::object(), samples = nlohmann::json::object();
		for (std::size_t i = 0; i < value.reasons.size(); ++i) {
			const auto name = std::string(value.names[i]);
			reasons[name] = value.reasons[i];
			if (!value.reasons[i])
				continue;
			const auto& s = value.samples[i];
			nlohmann::json eyes = nlohmann::json::array();
			for (unsigned eye = 0; eye < std::min<unsigned>(s.context.eyeCount, static_cast<unsigned>(s.context.eyes.size())); ++eye) {
				const auto& e = s.context.eyes[eye];
				eyes.push_back({ { "position", s.context.positions[eye] }, { "renderWidth", e.renderWidth }, { "renderHeight", e.renderHeight },
					{ "outputWidth", e.outputWidth }, { "outputHeight", e.outputHeight }, { "projectionX", e.projectionX }, { "projectionY", e.projectionY } });
			}
			samples[name] = { { "texturePath", value.texturePaths[i] }, { "geometryName", value.geometryNames[i] },
				{ "requiredEdge", std::isfinite(s.requiredEdge) ? nlohmann::json(s.requiredEdge) : nlohmann::json(nullptr) },
				{ "fullWidth", s.fullWidth }, { "fullHeight", s.fullHeight }, { "mipLevels", s.mipLevels }, { "desiredDrop", s.desiredDrop },
				{ "consumers", s.consumers }, { "boundCenter", s.boundCenter }, { "boundRadius", s.boundRadius },
				{ "currentFrame", s.currentFrame }, { "sourceFrame", s.context.frame }, { "sampledAtMs", s.context.sampledAtMs },
				{ "mipBias", s.context.mipBias }, { "eyeCount", s.context.eyeCount }, { "eyes", std::move(eyes) } };
		}
		return { { "reasons", std::move(reasons) }, { "samples", std::move(samples) } };
	}

	nlohmann::json TextureDiagnosticStatus(const StreamingTextures::TextureDiagnostics& value)
	{
		nlohmann::json reasons = nlohmann::json::object(), samples = nlohmann::json::object();
		for (std::size_t i = 0; i < value.reasons.size(); ++i) {
			const auto name = std::string(value.names[i]);
			reasons[name] = value.reasons[i];
			if (!value.reasons[i])
				continue;
			const auto& s = value.samples[i];
			const auto& d = s.texture;
			const auto& v = s.view;
			samples[name] = { { "texturePath", value.texturePaths[i] },
				{ "unorderedAccess", s.unorderedAccess }, { "viewAvailable", s.viewAvailable },
				{ "engineWidth", s.engineWidth }, { "engineHeight", s.engineHeight }, { "engineMips", s.engineMips },
				{ "texture", s.descriptorAvailable ? nlohmann::json{
														 { "width", d.Width }, { "height", d.Height }, { "mipLevels", d.MipLevels }, { "arraySize", d.ArraySize },
														 { "format", d.Format }, { "sampleCount", d.SampleDesc.Count }, { "sampleQuality", d.SampleDesc.Quality },
														 { "usage", d.Usage }, { "bindFlags", d.BindFlags }, { "cpuAccessFlags", d.CPUAccessFlags }, { "miscFlags", d.MiscFlags } } :
													 nlohmann::json(nullptr) },
				{ "view", s.descriptorAvailable ? nlohmann::json{ { "format", v.Format }, { "dimension", v.ViewDimension }, { "firstMip", v.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D ? nlohmann::json(v.Texture2D.MostDetailedMip) : nlohmann::json(nullptr) }, { "mipLevels", v.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D ? nlohmann::json(v.Texture2D.MipLevels) : nlohmann::json(nullptr) } } : nlohmann::json(nullptr) } };
		}
		return { { "reasons", std::move(reasons) }, { "samples", std::move(samples) } };
	}

#endif

	enum class ReadKind
	{
		ValidateSource,
		Restore
	};
	struct ReadRequest
	{
		std::uint64_t serial = 0, epoch = 0;
		std::string path;
		D3D11_TEXTURE2D_DESC full{};
		std::uint32_t drop = 0;
		ReadKind kind = ReadKind::Restore;
		std::uint64_t cacheGeneration = 0;
		Memory::Reservation preparationReservation;
		ComPtr<ID3D11Device> device;
		ComPtr<ID3D11Resource> copySource;
		D3D11_SHADER_RESOURCE_VIEW_DESC view{};
		std::uint32_t sourceDrop = 0;
		bool sourceValidated = false, queuedBehindUpload = false;
#ifdef TRACY_SUPPORT
		std::uint64_t traceId = 0, traceWaitingSince = 0;
		std::optional<std::uint64_t> traceRequiredSince, traceEligibleSince;
		std::uint64_t traceFullBytes = 0, traceRequestedBytes = 0;
		std::uint32_t traceResidentDrop = 0, tracePriority = 0;
		std::uint32_t traceDemandedDrop = UINT32_MAX, traceAllowedDrop = UINT32_MAX;
		bool traceAdmissionObserved = false, traceRequired = false;
#endif
	};
	struct ReadResult
	{
		ReadRequest request;
		StreamingTextures::TexturePixels image;
		StreamingTextures::Upload preparedUpload;
		ComPtr<ID3D11Query> preparedRetirement;
		std::uint32_t imageFirstMip = 0;
		std::uint64_t headerHash = 0, fileBytes = 0;
		bool sourceRejected = false;
		std::string error;

#if defined(DEVBENCH_BRIDGE_ENABLED) || defined(TRACY_SUPPORT)
		bool cacheHit = false;
		std::uint64_t sourceBytesRead = 0;
#endif
#ifdef TRACY_SUPPORT
		std::uint64_t traceFileBytes = 0;
#endif
	};

#ifdef TRACY_SUPPORT
	void TraceRequest(const ReadRequest& request, std::string_view phase, const ReadResult* result = nullptr) noexcept
	{
		if (!request.traceId || !TracyIsConnected)
			return;
		const auto now = GetTickCount64();
		const auto waiting = request.traceWaitingSince && now >= request.traceWaitingSince ? now - request.traceWaitingSince : 0;
		std::array<char, 2048> buffer;
		const auto message = std::snprintf(buffer.data(), buffer.size(),
			"TextureStreaming::Request id=%llu serial=%llu epoch=%llu phase=%.*s kind=%s residentDrop=%u drop=%u priority=%u demandObserved=%u demandedDrop=%u allowedDrop=%u admissionObserved=%u required=%u fullBytes=%llu requestedBytes=%llu cacheGeneration=%llu waitObserved=%u waitMs=%llu requiredWaitObserved=%u requiredWaitMs=%llu eligibleWaitObserved=%u eligibleWaitMs=%llu resultKnown=%u cacheHit=%u completedReadBytes=%llu fileBytes=%llu payloadFirstMip=%u pixelBytes=%llu error=%.*s path=%.*s",
			static_cast<unsigned long long>(request.traceId), static_cast<unsigned long long>(request.serial), static_cast<unsigned long long>(request.epoch),
			static_cast<int>(std::min<std::size_t>(phase.size(), 64)), phase.empty() ? "" : phase.data(), request.kind == ReadKind::Restore ? "restore" : "validate",
			request.traceResidentDrop, request.drop, request.tracePriority, static_cast<unsigned>(request.traceDemandedDrop != UINT32_MAX), request.traceDemandedDrop, request.traceAllowedDrop,
			static_cast<unsigned>(request.traceAdmissionObserved), static_cast<unsigned>(request.traceRequired),
			static_cast<unsigned long long>(request.traceFullBytes), static_cast<unsigned long long>(request.traceRequestedBytes),
			static_cast<unsigned long long>(request.cacheGeneration), static_cast<unsigned>(request.traceWaitingSince != 0), static_cast<unsigned long long>(waiting),
			static_cast<unsigned>(request.traceRequiredSince.has_value()), static_cast<unsigned long long>(request.traceRequiredSince && now >= *request.traceRequiredSince ? now - *request.traceRequiredSince : 0),
			static_cast<unsigned>(request.traceEligibleSince.has_value()), static_cast<unsigned long long>(request.traceEligibleSince && now >= *request.traceEligibleSince ? now - *request.traceEligibleSince : 0),
			static_cast<unsigned>(result != nullptr), static_cast<unsigned>(result && result->cacheHit),
			static_cast<unsigned long long>(result ? result->sourceBytesRead : 0), static_cast<unsigned long long>(result ? result->traceFileBytes : 0),
			result && result->image ? result->imageFirstMip : UINT32_MAX,
			static_cast<unsigned long long>(result && result->image ? result->image->GetPixelsSize() : 0),
			result ? static_cast<int>(std::min<std::size_t>(result->error.size(), 256)) : 0, result ? result->error.c_str() : "",
			static_cast<int>(std::min<std::size_t>(request.path.size(), 260)), request.path.c_str());
		if (message > 0) {
			TracyMessage(buffer.data(), std::min(buffer.size() - 1, static_cast<std::size_t>(message)));
		} else {
			TracyMessageL("TextureStreaming::Request telemetry formatting failed");
		}
	}
#endif

	struct ReaderMemory
	{
		std::uint64_t availableCommit = 0;
		bool cacheHealthy = false;
	};
	ReaderMemory CheckReaderMemory(StreamingTextures::RestorationCache& cache)
	{
#ifdef TRACY_SUPPORT
		ZoneScopedN("TextureStreaming::ReaderMemory");
#endif
		MEMORYSTATUSEX memory{ sizeof(memory) };
		const bool memoryValid = GlobalMemoryStatusEx(&memory) != FALSE;
		if (!memoryValid)
			memory = { sizeof(memory) };
#ifdef TRACY_SUPPORT
		TracyPlot("TextureStreaming::ReaderMemorySampleValid", static_cast<std::int64_t>(memoryValid));
		TracyPlot("TextureStreaming::AvailablePhysicalBytes", static_cast<std::int64_t>(memory.ullAvailPhys));
		TracyPlot("TextureStreaming::AvailableCommitBytes", static_cast<std::int64_t>(memory.ullAvailPageFile));
		StreamingTextures::TracyDiagnostics::GetSnapshot();
#endif
		const bool healthy = memory.ullAvailPhys >= Policy::SystemMemoryReserveBytes &&
		                     memory.ullAvailPageFile >= Policy::SystemMemoryReserveBytes + Policy::CacheCommitReserveBytes;
		if (!healthy)
			cache.Clear(true);
		return { memory.ullAvailPageFile, healthy };
	}

	void CheckReaderCancellation(std::stop_token stop)
	{
		if (stop.stop_requested())
			throw std::runtime_error("DDS preparation was cancelled");
	}

	/** Preserve DDS bytes through bounded reads and non-seekable archive streams. */
	std::uint64_t ReadDDSRange(RE::BSResourceNiBinaryStream& stream, const ReadRequest& request,
		std::span<const std::uint8_t> header, std::uint64_t fileBytes, std::uint64_t offset, std::span<std::uint8_t> output,
		StreamingTextures::RestorationCache& cache, std::stop_token stop)
	{
		const auto read = [stop](auto& source, std::span<std::uint8_t> bytes) {
			while (!bytes.empty()) {
				CheckReaderCancellation(stop);
				const auto count = static_cast<std::uint32_t>(std::min<std::size_t>(bytes.size(), 16 * Policy::MiB));
				if (!source.read(bytes.data(), count))
					throw std::runtime_error("DDS mip-range payload read was incomplete");
				bytes = bytes.subspan(count);
			}
		};
		auto position = static_cast<std::uint64_t>(stream.tell());
		if (header.size() > 148 || offset < header.size() || offset < position || offset > fileBytes || output.size() > fileBytes - offset)
			throw std::runtime_error("DDS mip range is outside the buffered source");
		while (position < offset) {
			CheckReaderCancellation(stop);
			const auto step = static_cast<std::int32_t>(std::min<std::uint64_t>(offset - position, INT32_MAX));
			stream.seek(step);
			const auto next = static_cast<std::uint64_t>(stream.tell());
			if (next != position + step)
				break;
			position = next;
		}
		if (stream.tell() == offset) {
			read(stream, output);
			return output.size();
		}
		// Archive decompression may prevent seeking; reopen and verify identity before discarding the prefix.
		CheckReaderCancellation(stop);
		RE::BSResourceNiBinaryStream fallback(request.path);
		std::array<std::uint8_t, 148> repeated{};
		if (!fallback.good() || !fallback.stream)
			throw std::runtime_error("DDS source could not be reopened for sequential reading");
		const bool changedSize = fallback.stream->totalSize != fileBytes;
		if (!changedSize && !fallback.read(repeated.data(), static_cast<std::uint32_t>(header.size())))
			throw std::runtime_error("Reopened DDS source header read was incomplete");
		if (changedSize || std::memcmp(repeated.data(), header.data(), header.size()) != 0) {
			cache.Invalidate(request.serial, request.cacheGeneration);
			throw std::runtime_error("DDS source changed while reopening its mip range");
		}
		std::array<std::uint8_t, 64 * 1024> discard;
		for (auto remaining = offset - header.size(); remaining;) {
			const auto count = std::min<std::uint64_t>(remaining, discard.size());
			read(fallback, std::span(discard).first(static_cast<std::size_t>(count)));
			remaining -= count;
		}
		read(fallback, output);
		return offset + output.size();
	}

	ReadResult ReadDDS(ReadRequest request, StreamingTextures::RestorationCache& cache, std::stop_token stop = {})
	{
#ifdef TRACY_SUPPORT
		ZoneScopedN("TextureStreaming::ReadDDS");
		ZoneValue(request.traceId);
		TraceRequest(request, "reader_started");
#endif
#ifdef DEVBENCH_BRIDGE_ENABLED
		CSX::Diagnostics::Stutters::AssetScope asset(CSX::Diagnostics::Stutters::AssetKind::Texture, request.path, "TextureStreaming::ReadDDS");
#endif
		ReadResult result;
		result.request = std::move(request);
		try {
			CheckReaderCancellation(stop);
			if (result.request.kind == ReadKind::Restore &&
				(result.request.drop >= result.request.full.MipLevels || result.request.drop > Policy::MaximumDrop))
				throw std::runtime_error("DDS restoration mip range is invalid");
			const auto memory = CheckReaderMemory(cache);
			StreamingTextures::RestorationCache::Payload cached;
			if (result.request.kind == ReadKind::Restore && memory.cacheHealthy) {
#ifdef TRACY_SUPPORT
				ZoneScopedN("TextureStreaming::CacheLookup");
#endif
				cached = cache.FindPayload(result.request.serial, result.request.path, result.request.full, result.request.cacheGeneration, result.request.drop);
#ifdef TRACY_SUPPORT
				ZoneValue(cached.image ? cached.image->GetPixelsSize() : 0);
#endif
				if (cached.image && cached.firstMip <= result.request.drop) {
					result.image = std::move(cached.image);
					result.imageFirstMip = cached.firstMip;
					result.headerHash = cached.headerHash;
					result.fileBytes = cached.fileBytes;
#ifdef TRACY_SUPPORT
					result.traceFileBytes = cached.fileBytes;
#endif
#if defined(DEVBENCH_BRIDGE_ENABLED) || defined(TRACY_SUPPORT)
					result.cacheHit = true;
#endif
#ifdef DEVBENCH_BRIDGE_ENABLED
					asset.CacheHit(true);
					asset.Result(true);
					asset.Bytes(0);
#endif
					return result;
				}
			}
#ifdef DEVBENCH_BRIDGE_ENABLED
			if (result.request.kind == ReadKind::Restore)
				asset.CacheHit(false);
#endif
			auto stream = [&] {
#ifdef TRACY_SUPPORT
				ZoneScopedN("TextureStreaming::OpenDDS");
#endif
				return RE::BSResourceNiBinaryStream(result.request.path);
			}();
			if (!stream.good() || !stream.stream)
				throw std::runtime_error("DDS source is unavailable in the game resource namespace");
			const auto size = stream.stream->totalSize;
#ifdef TRACY_SUPPORT
			result.traceFileBytes = size;
#endif
			if (cached.image && cached.fileBytes != size) {
				cache.Invalidate(result.request.serial, result.request.cacheGeneration);
				cached = {};
			}
			if (size < 128 || size > Policy::MaximumPayloadBytes) {
				result.sourceRejected = true;
				throw std::runtime_error("DDS payload exceeds the bounded reader contract");
			}
			std::array<std::uint8_t, 148> header{};
			const auto headerBytes = std::min<std::size_t>(size, header.size());
			{
#ifdef TRACY_SUPPORT
				ZoneScopedN("TextureStreaming::ReadHeader");
				ZoneValue(headerBytes);
#endif
				if (!stream.read(header.data(), static_cast<std::uint32_t>(headerBytes)))
					throw std::runtime_error("DDS source header read was incomplete");
			}
#if defined(DEVBENCH_BRIDGE_ENABLED) || defined(TRACY_SUPPORT)
			result.sourceBytesRead = headerBytes;
#endif
#ifdef TRACY_SUPPORT
			StreamingTextures::TracyDiagnostics::SourceRead(headerBytes);
#endif
			const std::span<const std::uint8_t> headerSpan(header.data(), headerBytes);
			result.headerHash = StreamingTextures::HeaderHash(headerSpan);
			result.fileBytes = size;
			// Observed source changes invalidate retained tails even if this upgrade fails.
			if (cached.image && cached.headerHash != result.headerHash) {
				cache.Invalidate(result.request.serial, result.request.cacheGeneration);
				cached = {};
			}
			if (result.request.kind == ReadKind::ValidateSource) {
				if (!StreamingTextures::MatchesDDSHeader(headerSpan, size, result.request.full)) {
					result.sourceRejected = true;
					throw std::runtime_error("DDS source layout is incompatible with the tracked texture");
				}
#ifdef DEVBENCH_BRIDGE_ENABLED
				asset.Bytes(headerBytes);
				asset.Result(true);
#endif
				return result;
			}
			const auto endMip = cached.image ? cached.firstMip : result.request.full.MipLevels;
			const auto range = StreamingTextures::DDSRangeForMips(headerSpan, size, result.request.full, result.request.drop, endMip);
			if (!range) {
				result.sourceRejected = true;
				throw std::runtime_error("DDS source layout is incompatible with the restoration mip range");
			}
			const auto pixelBytes = StreamingTextures::LogicalBytes(result.request.full, result.request.drop);
			CheckReaderCancellation(stop);
			if (!pixelBytes || memory.availableCommit < Policy::SystemMemoryReserveBytes + pixelBytes)
				throw std::runtime_error("Insufficient system commit headroom for DDS restoration");
#ifdef TRACY_SUPPORT
			auto image = std::make_shared<StreamingTextures::TracyDiagnostics::Pixels>();
#else
			auto image = std::make_shared<DirectX::ScratchImage>();
#endif
			{
#ifdef TRACY_SUPPORT
				ZoneScopedN("TextureStreaming::AllocateMipPayload");
				ZoneValue(pixelBytes);
#endif
				const auto& full = result.request.full;
				if (FAILED(image->Initialize2D(full.Format, std::max(1u, full.Width >> result.request.drop), std::max(1u, full.Height >> result.request.drop), 1, full.MipLevels - result.request.drop)) ||
					image->GetPixelsSize() != pixelBytes)
					throw std::runtime_error("DDS restoration payload allocation failed");
			}
#ifdef TRACY_SUPPORT
			image->Track();
#endif
			// Legacy DDS probes include payload bytes that must not require a backward seek.
			const auto prefixBytes = range->offset < headerBytes ? std::min<std::uint64_t>(range->bytes, headerBytes - range->offset) : 0;
			auto readBytes = range->bytes - prefixBytes;
			{
#ifdef TRACY_SUPPORT
				ZoneScopedN("TextureStreaming::ReadPayload");
				ZoneValue(readBytes);
#endif
				if (prefixBytes)
					std::memcpy(image->GetPixels(), header.data() + range->offset, static_cast<std::size_t>(prefixBytes));
				if (readBytes)
					readBytes = ReadDDSRange(stream, result.request, headerSpan, size, range->offset + prefixBytes,
						std::span(image->GetPixels() + prefixBytes, static_cast<std::size_t>(readBytes)), cache, stop);
			}
#if defined(DEVBENCH_BRIDGE_ENABLED) || defined(TRACY_SUPPORT)
			result.sourceBytesRead += readBytes;
#endif
#ifdef TRACY_SUPPORT
			StreamingTextures::TracyDiagnostics::SourceRead(readBytes);
#endif
			if (cached.image) {
#ifdef TRACY_SUPPORT
				ZoneScopedN("TextureStreaming::CopyCachedMips");
#endif
				for (auto mip = cached.firstMip; mip < result.request.full.MipLevels; ++mip) {
					CheckReaderCancellation(stop);
					const auto* from = cached.image->GetImage(mip - cached.firstMip, 0, 0);
					const auto* to = image->GetImage(mip - result.request.drop, 0, 0);
					if (!from || !to || from->width != to->width || from->height != to->height || from->rowPitch != to->rowPitch || from->slicePitch != to->slicePitch)
						throw std::runtime_error("Cached DDS tail no longer matches the restoration range");
					std::memcpy(to->pixels, from->pixels, from->slicePitch);
				}
			}
			CheckReaderCancellation(stop);
			if (!StreamingTextures::MatchesDDS(*image, result.request.full, result.request.drop))
				throw std::runtime_error("DDS mip chain is invalid or incomplete");
			result.image = std::move(image);
			result.imageFirstMip = result.request.drop;
#ifdef TRACY_SUPPORT
			if (cached.image)
				TraceRequest(result.request, "cache_upgrade", &result);
#endif
#ifdef DEVBENCH_BRIDGE_ENABLED
			asset.Bytes(result.sourceBytesRead);
			asset.Result(true);
#endif
			if (memory.cacheHealthy) {
#ifdef TRACY_SUPPORT
				ZoneScopedN("TextureStreaming::CacheStore");
#endif
				cache.Store(result.request.serial, result.request.path, result.request.full, result.image, result.request.cacheGeneration,
					result.imageFirstMip, result.headerHash, result.fileBytes);
			}
		} catch (const std::exception& error) {
			result.image.reset();
			result.error = error.what();
#ifdef DEVBENCH_BRIDGE_ENABLED
			asset.Result(false);
#endif
		}
		return result;
	}

	ReadResult PrepareRequest(ReadRequest request, StreamingTextures::RestorationCache& cache, std::stop_token stop = {})
	{
		ReadResult result;
		if (request.sourceValidated)
			result.request = std::move(request);
		else
			result = ReadDDS(std::move(request), cache, stop);
		if (stop.stop_requested()) {
			result.image.reset();
			result.error = "DDS preparation was cancelled";
			return result;
		}
#ifdef TRACY_SUPPORT
		TraceRequest(result.request, result.error.empty() ? "reader_ready" : "read_failed", &result);
#endif
		if (result.error.empty() && result.request.device) {
#ifdef TRACY_SUPPORT
			ZoneScopedN("TextureStreaming::WorkerCreateReplacement");
			TraceRequest(result.request, "creation_started", &result);
#endif
			const auto& job = result.request;
			const auto hr = StreamingTextures::CreateReplacement(job.device.Get(), job.full, job.view, job.drop,
				job.copySource.Get(), job.sourceDrop, result.preparedUpload, result.preparedRetirement);
			result.request.copySource.Reset();
			if (FAILED(hr))
				result.error = std::format("Replacement creation failed: 0x{:08X}", static_cast<std::uint32_t>(hr));
#ifdef TRACY_SUPPORT
			TraceRequest(job, FAILED(hr) ? "creation_failed" : "creation_ready", &result);
#endif
		}
		return result;
	}

	/** Worker requests own immutable metadata, reservations and COM resources. */
	class Reader
	{
	public:
		~Reader()
		{
			worker.request_stop();
			wake.notify_all();
		}
		void Start(ReadRequest request)
		{
			request.cacheGeneration = cache.GetStatus().generation;
#ifdef TRACY_SUPPORT
			TraceRequest(request, "queued");
#endif
			std::scoped_lock lock(mutex);
			if (pending)
				throw std::logic_error("A preparation request is already pending");
			if (!worker.joinable()) {
				worker = std::jthread([this](std::stop_token stop) {
					while (!stop.stop_requested()) {
						std::unique_lock lock(mutex);
						if (cache.GetStatus().entries)
							wake.wait_for(lock, stop, std::chrono::seconds(1), [&] { return input.has_value(); });
						else
							wake.wait(lock, stop, [&] { return input.has_value(); });
						if (stop.stop_requested())
							return;
						if (!input) {
							lock.unlock();
							CheckReaderMemory(cache);
							continue;
						}
						auto request = std::move(*input);
						input.reset();
						lock.unlock();
						ReadResult value;
						try {
							value = PrepareRequest(std::move(request), cache, stop);
						} catch (const std::exception& error) {
							value.request.serial = request.serial;
							value.request.epoch = request.epoch;
							value.error = error.what();
						} catch (...) {
							value.request.serial = request.serial;
							value.request.epoch = request.epoch;
							value.error = "Unknown preparation worker failure";
						}
#ifdef TRACY_SUPPORT
						TraceRequest(value.request, value.error.empty() ? "preparation_ready" : "preparation_failed", &value);
#endif
						lock.lock();
						output = std::move(value);
					}
				});
			}
			input = std::move(request);
			pending = true;
			wake.notify_one();
		}
		std::optional<ReadResult> Poll()
		{
			std::scoped_lock lock(mutex);
			if (output)
				pending = false;
			return std::exchange(output, std::nullopt);
		}
		StreamingTextures::RestorationCache::Snapshot CacheStatus() const { return cache.GetStatus(); }
		void ClearCache(bool onlyIfPopulated = false) { cache.Clear(onlyIfPopulated); }
		void SetCacheLimit(std::uint64_t bytes) { cache.SetLimit(bytes); }

	private:
		StreamingTextures::RestorationCache cache;
		std::mutex mutex;
		std::condition_variable_any wake;
		std::optional<ReadRequest> input;
		std::optional<ReadResult> output;
		bool pending = false;
		std::jthread worker;
	};

	template <class Get, class Set>
	bool VisitBindings(ID3D11DeviceContext* context, Get get, Set set,
		ID3D11ShaderResourceView* oldView, ID3D11ShaderResourceView* replacement)
	{
		std::array<ID3D11ShaderResourceView*, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> views{};
		(context->*get)(0, static_cast<UINT>(views.size()), views.data());
		const SKSE::stl::scope_exit release([&] { for (auto* view : views) if (view) view->Release(); });
		bool found = false;
		for (UINT i = 0; i < views.size(); ++i) {
			if (views[i] == oldView) {
				found = true;
				if (replacement)
					(context->*set)(i, 1, &replacement);
			}
		}
		return found;
	}

	template <class Shadow>
	void ReplaceCachedView(Shadow& shadow, ID3D11ShaderResourceView* oldView, ID3D11ShaderResourceView* newView)
	{
		const auto oldEngineView = REX::W32::AsW32(oldView);
		const auto newEngineView = REX::W32::AsW32(newView);
		for (std::size_t i = 0; i < std::size(shadow.PSTexture); ++i) {
			if (shadow.PSTexture[i] == oldEngineView) {
				shadow.PSTexture[i] = newEngineView;
				shadow.PSResourceModifiedBits |= 1u << i;
			}
		}
		for (std::size_t i = 0; i < std::size(shadow.CSTexture); ++i) {
			if (shadow.CSTexture[i] == oldEngineView) {
				shadow.CSTexture[i] = newEngineView;
				shadow.CSResourceModifiedBits |= 1u << i;
			}
		}
	}
}

struct TextureStreaming::State
{
	struct Consumer
	{
		RE::NiPointer<RE::BSGeometry> geometry;
		bool actor = false, worldObject = false;
	};
	struct Record
	{
		std::uint64_t exclusionEpoch = 0;
		bool userExcluded = false;
		RE::NiPointer<RE::NiSourceTexture> source;
		RE::BSGraphics::Texture* engine = nullptr;
		ID3D11Resource* current = nullptr;
		ID3D11ShaderResourceView* currentView = nullptr;
		std::string path;
		RE::BSFixedString pathName;
		std::uint32_t pathCategories = 0;
		D3D11_TEXTURE2D_DESC full{};
		D3D11_SHADER_RESOURCE_VIEW_DESC view{};
		std::array<std::uint64_t, Policy::MaximumDrop + 1> bytes{};
		StreamingTextures::ConsumerInventory<Consumer> consumers;
		std::uint64_t stableSince = 0, retryAfter = 0, restorationWaitingSince = 0;
		std::uint64_t rejectedSourceEpoch = 0;
		Policy::AdmissionRetry admissionRetry;
		Policy::RestorationHold restorationHold;
#ifdef TRACY_SUPPORT
		StreamingTextures::TracyDiagnostics::DetailWait traceDetail;
#endif
		double restorationUrgency = 0;
		bool previewProtected = false;
		std::uint32_t drop = 0, desired = 0, candidateDrop = 0;
		bool protectedConsumer = false, sourceValidated = false;
#ifdef DEVBENCH_BRIDGE_ENABLED
		bool terrainConsumer = false;
#endif
		std::uint64_t headerHash = 0, fileBytes = 0;
		std::uint32_t rememberedDrop = UINT32_MAX, distanceDrop = 0, cappedDrop = 0;
		std::shared_ptr<void> loadLifetime;
	};
	struct Node
	{
		RE::NiPointer<RE::NiAVObject> object;
		StreamingTextures::SceneCoverage coverage;
	};
	struct Transaction
	{
		Memory::Reservation reservation;
		ReadResult payload;
		StreamingTextures::Upload upload;
		ComPtr<ID3D11Resource> oldTexture;
		ComPtr<ID3D11ShaderResourceView> oldView;
		ComPtr<ID3D11Query> retirement;
		ComPtr<ID3D11DeviceContext> context;
		bool published = false, replacementCommitted = false, retirementFailed = false, resourcesReady = false;
		std::uint32_t lastPolledFrame = UINT32_MAX;
#ifdef TRACY_SUPPORT
		bool traceRetirementFailed = false;
		StreamingTextures::TracyDiagnostics::Progress traceProgress;
#endif
		std::uint64_t logicalReductionBytes = 0;
#ifdef DEVBENCH_BRIDGE_ENABLED
		bool terrainConsumer = false;
#endif
	};

	mutable std::mutex mutex;
	bool requestedEnabled = StreamingTextures::DefaultEnabled, enabled = StreamingTextures::DefaultEnabled, externalStreamingConflict = false;
	StreamingTextures::Modes modes;
	StreamingTextures::Options options;
#ifdef DEVBENCH_BRIDGE_ENABLED
	StreamingTextures::MaterialDiagnostics materialDiagnostics, terrainMaterialDiagnostics;
	StreamingTextures::TextureDiagnostics textureDiagnostics, terrainTextureDiagnostics;
	StreamingTextures::DemandDiagnostics demandDiagnostics, terrainDemandDiagnostics;
	Diagnostics terrainInventoryDiagnostics;
	StreamingTextures::DiagnosticSamples<Diagnostics::exclusionNames.size()> terrainExclusions;
	StreamingTextures::DiagnosticSamples<Diagnostics::blockNames.size()> terrainBlocks;
#endif
	std::uint32_t maximumDrop = 2;
	StreamingTextures::Categories categories;
	std::uint64_t epoch = 1, scan = 0, completeScan = 0, deviceGeneration = 0;
	StreamingTextures::WorkSchedule workSchedule;
	std::size_t learningRemaining = 0;
	std::uint32_t worldStart = 0, lastFrame = UINT32_MAX;
	bool paused = false, worldLoading = false, resumeDemandPending = false, reading = false;
	std::unordered_map<std::uint64_t, Record> records;
	std::unordered_set<std::uint64_t> reducedRecords;
	std::uint64_t selectionCursor = 0, reducedCursor = 0, pruneCursor = 0;
	std::vector<Node> frontier;
	std::unordered_set<RE::NiAVObject*> visited;
	std::optional<Transaction> transaction;
	std::array<std::optional<Transaction>, StreamingTextures::MaximumPendingRetirements> retirements;
	std::array<std::optional<Transaction>, StreamingTextures::MaximumPendingUploads> uploads;
	Reader reader;
	std::uint64_t readingSerial = 0;
	StreamingTextures::RestorationQueue<Policy::RestorationQueueCapacity> restorations;
	std::optional<bool> concurrentCreation;
#ifdef TRACY_SUPPORT
	std::optional<std::uint64_t> traceConnection;
	std::uint64_t traceMemoryAt = 0;
	bool traceConserving = false, tracePriority = false;
	void TraceMemory(std::uint64_t now);
	void TraceDetail(Record& record, std::uint64_t serial, std::uint32_t demanded, std::optional<bool> eligible = std::nullopt);
	void TraceGate(Transaction& work, StreamingTextures::TracyDiagnostics::Gate gate, HRESULT result);
#endif
	Policy::Pressure pressure;
	bool firstPressureReductionPending = false;
	Diagnostics diagnostics;
	StreamingTextures::PressureEpisode pressureEpisode;
	StreamingTextures::DemandContext demand;
	StreamingTextures::MaterialDemandCache materialDemand;
	StreamingTextures::FrameWorkBudget workBudget;
	std::uint64_t shrinks = 0, restores = 0, failures = 0, admissionDeferrals = 0, cancelled = 0;
#ifdef DEVBENCH_BRIDGE_ENABLED
	std::uint64_t gpuCopyShrinks = 0, cachedRestores = 0, ddsRestores = 0, sourceHeaderReads = 0, sourcePayloadReads = 0, sourceBytesRead = 0;
	std::uint64_t terrainShrinks = 0, terrainRestores = 0, terrainRetiredReductions = 0, terrainRetiredLogicalBytes = 0;
	struct TerrainReduction
	{
		std::array<char, 257> path{};
		std::uint64_t serial = 0;
		std::uint32_t requiredCategories = 0, fullWidth = 0, fullHeight = 0, width = 0, height = 0, previousDrop = 0, drop = 0;
	} terrainReduction;
#endif
	std::string detail = "Disabled";
	std::string inventoryFailure;
	Memory::Snapshot memory;

	void SuspendInventory(const char* reason);
	void ObserveTexture(RE::NiSourceTexture* source, RE::BSGeometry* geometry, bool eligible, std::uint32_t requiredCategories, bool actor = false);
	void Defer(Block reason, const Record& record)
	{
		diagnostics.Defer(reason);
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (record.terrainConsumer) {
			terrainInventoryDiagnostics.Defer(reason);
			const auto* geometry = record.consumers.committed.empty() ? nullptr : record.consumers.committed.front().geometry.get();
			terrainBlocks.Observe(static_cast<std::size_t>(reason), record.path, geometry && geometry->name.c_str() ? geometry->name.c_str() : "");
		}
#else
		(void)record;
#endif
	}
	std::vector<RE::NiPointer<RE::NiAVObject>> previewRoots, previewFrontier;
	std::unordered_set<RE::NiAVObject*> previewVisited;
	std::uint64_t nextPreviewScanMs = 0;
	bool previewActive = false, actorProtectionReady = false;
	void ScanPreviews();
	void ProtectPreviewTexture(RE::NiSourceTexture* texture);
	using Deadline = std::chrono::steady_clock::time_point;
	enum class Selection
	{
		Reduced,
		Full,
		Preview
	};
	void InvalidateInventory(std::uint64_t now);
	void Scan(Deadline deadline);
	void Prune(Deadline deadline);
	void AdoptLoads();
	std::uint32_t Demand(Record& record);
	std::uint32_t Target(const Record& record, std::uint32_t demanded) const
	{
		return ReductionRequested() ? demanded : std::min(demanded, StreamingTextures::CappedMipDrop(record.full, options.maximumSize));
	}
	bool ReductionRequested() const noexcept;
	StreamingTextures::InventoryWork InventoryMode() const;
	void UpdateConfigurationDetail();
	std::optional<StreamingTextures::RestorationPriority> EvaluateCandidate(std::uint64_t id, Record& record, Selection selection);
	void Select(Deadline deadline, Selection selection);
	void ServicePreparation();
	void ServiceUpload();
	void ServiceTransaction(bool servicePending = true);
	void CancelTransaction();
	bool HasRetirements() const;
	bool RetirementBackpressure() const;
	bool IsRetiring(std::uint64_t serial) const;
	std::size_t PendingReductions() const;
	void CancelUploads();
	void QueueRetirement();
	HRESULT Retire(Transaction& work);
	void ServiceRetirements();
	void Publish(Record& record, Transaction& work);
	void Tick();
	void UpdatePressureDiagnostics(std::uint64_t now);
	void ReportPressureEpisode(std::string_view reason, std::uint64_t now);
	void Fail(std::string reason)
	{
		++failures;
		detail = std::move(reason);
		logger::warn("[TextureStreaming] {}", detail);
	}
};

void TextureStreaming::State::AdoptLoads()
{
	if (!StreamingTextures::LoadHooks::HasPending())
		return;
	const auto deadline = std::min(workBudget.deadline, std::chrono::steady_clock::now() + std::chrono::microseconds(50));
	for (unsigned count = 0; count < 64 && std::chrono::steady_clock::now() < deadline; ++count) {
		auto load = StreamingTextures::LoadHooks::Poll();
		if (!load)
			break;
		auto* source = load->source;
		auto* engine = source ? source->rendererTexture : nullptr;
		StreamingTextures::Origin origin;
		if (!engine || !REX::W32::AsReal(engine->resourceView) || !StreamingTextures::ReadOrigin(REX::W32::AsReal(engine->texture), origin) || origin.serial != load->serial)
			continue;
		if (records.contains(origin.serial)) {
			Fail("Reduced-load source was observed before ownership transfer");
			continue;
		}
		Record record;
#ifdef DEVBENCH_BRIDGE_ENABLED
		record.terrainConsumer = ((origin.requiredCategories | load->size.categories) & StreamingTextures::Terrain) != 0;
#endif
		record.source.reset(source);
		record.engine = engine;
		record.current = REX::W32::AsReal(engine->texture);
		record.currentView = REX::W32::AsReal(engine->resourceView);
		record.path = std::move(load->path);
		record.full = load->size.full;
		REX::W32::AsReal(engine->resourceView)->GetDesc(&record.view);
		record.view.Texture2D.MipLevels = record.full.MipLevels;
		record.drop = record.desired = load->size.drop;
		auto resident = record.full;
		resident.Width = std::max(1u, record.full.Width >> record.drop);
		resident.Height = std::max(1u, record.full.Height >> record.drop);
		resident.MipLevels -= record.drop;
		StreamingTextures::UpdateEngineMetadata(*engine, resident);
		record.headerHash = load->size.headerHash;
		record.fileBytes = load->size.fileBytes;
		record.sourceValidated = true;
		record.protectedConsumer = origin.protectedConsumer;
		if (record.protectedConsumer)
			StreamingTextures::LoadHooks::Forget(record.path);
		record.loadLifetime = std::move(load->lifetime);
		origin.requiredCategories |= load->size.categories;
		if (FAILED(StreamingTextures::WriteOrigin(record.current, origin)))
			record.protectedConsumer = true;
		for (std::uint32_t drop = 0; drop < record.bytes.size(); ++drop)
			record.bytes[drop] = StreamingTextures::LogicalBytes(record.full, drop);
		records.emplace(origin.serial, std::move(record));
		reducedRecords.insert(origin.serial);
	}
}

void TextureStreaming::State::ObserveTexture(RE::NiSourceTexture* source, RE::BSGeometry* geometry, bool eligible, std::uint32_t requiredCategories, bool actor)
{
	++diagnostics.textureObservations;
#ifdef DEVBENCH_BRIDGE_ENABLED
	const bool terrain = (requiredCategories & StreamingTextures::Terrain) != 0;
	if (terrain)
		++terrainInventoryDiagnostics.textureObservations;
#endif
	const auto exclude = [&](Exclusion reason) {
		diagnostics.Exclude(reason);
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (terrain) {
			terrainInventoryDiagnostics.Exclude(reason);
			terrainExclusions.Observe(static_cast<std::size_t>(reason), source && source->name.c_str() ? source->name.c_str() : "",
				geometry && geometry->name.c_str() ? geometry->name.c_str() : "");
		}
#endif
	};
	if (!source || !source->rendererTexture || !source->rendererTexture->texture) {
		exclude(Exclusion::MissingTexture);
		return;
	}
	auto* engine = source->rendererTexture;
	StreamingTextures::Origin origin;
	if (!StreamingTextures::ReadOrigin(REX::W32::AsReal(engine->texture), origin)) {
		exclude(Exclusion::MissingProvenance);
		return;
	}
	auto it = records.find(origin.serial);
	std::uint32_t pathCategories = 0;
	std::optional<std::string> normalizedPath;
	const std::string* path = nullptr;
	// Pin the immutable name; provenance and consumer requirements remain live reads.
	if (it != records.end() && !it->second.pathName.empty() && it->second.source.get() == source && it->second.engine == engine &&
		it->second.current == REX::W32::AsReal(engine->texture) && it->second.pathName.c_str() == source->name.c_str()) {
		path = &it->second.path;
		pathCategories = it->second.pathCategories;
	} else {
		normalizedPath = TexturePath(source, pathCategories);
		if (normalizedPath)
			path = &*normalizedPath;
	}
	eligible &= path != nullptr && (!(pathCategories & StreamingTextures::Characters) || actor) &&
	            (!(pathCategories & StreamingTextures::Clothing) || actor || (requiredCategories & StreamingTextures::WorldObjects));
	// A shared resource must have one DDS identity for restoration and path exclusions.
	if (it != records.end() && path && path != &it->second.path && *path != it->second.path)
		eligible = false;
	requiredCategories = StreamingTextures::ConsumerCategories(pathCategories, requiredCategories);
	const bool movingConsumer = ((requiredCategories | origin.requiredCategories) & StreamingTextures::WorldObjects) != 0;
	const bool movingPathProtected = movingConsumer && it != records.end() && path == &it->second.path &&
	                                 (origin.requiredCategories & StreamingTextures::WorldObjects);
	// Revoke prior static learning once per tracked moving DDS identity, including aliases.
	if (path && (!eligible || (movingConsumer && !movingPathProtected)))
		StreamingTextures::LoadHooks::Forget(*path);
	if ((!eligible && !origin.protectedConsumer) || (requiredCategories & ~origin.requiredCategories)) {
		origin.protectedConsumer |= !eligible;
		origin.requiredCategories |= requiredCategories;
		if (FAILED(StreamingTextures::WriteOrigin(REX::W32::AsReal(engine->texture), origin))) {
			Fail("Could not preserve texture consumer requirements");
			enabled = false;
			StreamingTextures::LoadHooks::Configure(false, modes, options, categories, maximumDrop);
			return;
		}
	}
	if (it == records.end()) {
		if (origin.preloaded)
			return;
		if (origin.protectedConsumer || !eligible) {
			exclude(path ? Exclusion::ProtectedConsumer : Exclusion::ProtectedPath);
			return;
		}
		constexpr auto recordAllowance = sizeof(Record) + 4 * maximumConsumers * sizeof(Consumer) + 1024;
		if (records.size() >= std::min<std::size_t>(maximumRecords, Policy::InventoryTrackingBytes / recordAllowance)) {
			exclude(Exclusion::InventoryLimit);
			return;
		}
		if (!categories.Allows(origin.requiredCategories)) {
			exclude(Exclusion::CategoryDisabled);
			return;
		}
#ifdef DEVBENCH_BRIDGE_ENABLED
		StreamingTextures::TextureInspection inspection;
		inspection.unorderedAccess = engine->UAV != nullptr;
		inspection.viewAvailable = REX::W32::AsReal(engine->resourceView) != nullptr;
		inspection.engineWidth = engine->width;
		inspection.engineHeight = engine->height;
		inspection.engineMips = engine->mips;
#endif
		const auto classify = [&]([[maybe_unused]] StreamingTextures::TextureRejection reason) {
#ifdef DEVBENCH_BRIDGE_ENABLED
			inspection.reason = reason;
			textureDiagnostics.Observe(inspection, *path);
			if (terrain)
				terrainTextureDiagnostics.Observe(inspection, *path);
#endif
			if (reason != StreamingTextures::TextureRejection::None)
				exclude(Exclusion::TextureContract);
		};
		if (engine->UAV) {
			classify(StreamingTextures::TextureRejection::UnorderedAccess);
			return;
		}
		if (!REX::W32::AsReal(engine->resourceView)) {
			classify(StreamingTextures::TextureRejection::MissingView);
			return;
		}
		ComPtr<ID3D11Texture2D> texture;
		if (FAILED(REX::W32::AsReal(engine->texture)->QueryInterface(IID_PPV_ARGS(&texture)))) {
			classify(StreamingTextures::TextureRejection::NotTexture2D);
			return;
		}
		ComPtr<ID3D11Resource> viewedResource;
		REX::W32::AsReal(engine->resourceView)->GetResource(&viewedResource);
		if (viewedResource.Get() != REX::W32::AsReal(engine->texture)) {
			classify(StreamingTextures::TextureRejection::ViewResource);
			return;
		}
		Record value;
		texture->GetDesc(&value.full);
		REX::W32::AsReal(engine->resourceView)->GetDesc(&value.view);
#ifdef DEVBENCH_BRIDGE_ENABLED
		inspection.descriptorAvailable = true;
		inspection.texture = value.full;
		inspection.view = value.view;
#endif
		const auto contract = StreamingTextures::ClassifyTexture(value.full, value.view, engine->width, engine->height, engine->mips);
		if (contract != StreamingTextures::TextureRejection::None) {
			classify(contract);
			return;
		}
		// Textures that cannot shrink under any selectable cap need no demand tracking.
		if (!StreamingTextures::CappedMipDrop(value.full, Policy::MinimumEdge)) {
			classify(StreamingTextures::TextureRejection::Dimensions);
			return;
		}
		if (!StreamingTextures::LogicalBytes(value.full, 0)) {
			classify(StreamingTextures::TextureRejection::PayloadSize);
			return;
		}
		classify(StreamingTextures::TextureRejection::None);
		for (std::uint32_t drop = 0; drop < value.bytes.size(); ++drop)
			value.bytes[drop] = StreamingTextures::LogicalBytes(value.full, drop);
		value.source.reset(source);
		value.engine = engine;
		value.current = REX::W32::AsReal(engine->texture);
		value.currentView = REX::W32::AsReal(engine->resourceView);
		value.path = *path;
		it = records.emplace(origin.serial, std::move(value)).first;
		++diagnostics.candidateRegistrations;
	}
	auto& record = it->second;
	if (normalizedPath && record.source.get() == source && record.engine == engine &&
		record.current == REX::W32::AsReal(engine->texture) && record.path == *normalizedPath) {
		record.pathName = source->name;
		record.pathCategories = pathCategories;
	}
#ifdef DEVBENCH_BRIDGE_ENABLED
	const bool terrainConsumer = (origin.requiredCategories & StreamingTextures::Terrain) != 0;
	if (terrainConsumer && !record.terrainConsumer)
		++terrainInventoryDiagnostics.candidateRegistrations;
	record.terrainConsumer |= terrainConsumer;
#endif
	record.consumers.Observe(scan, completeScan);
	record.protectedConsumer |= origin.protectedConsumer || !eligible || record.engine != engine;
	if (record.protectedConsumer)
		StreamingTextures::LoadHooks::Forget(record.path);
	if (!record.protectedConsumer && record.consumers.scanning.size() < maximumConsumers)
		record.consumers.Add({ RE::NiPointer<RE::BSGeometry>(geometry), actor, bool(requiredCategories & StreamingTextures::WorldObjects) },
			[](const Consumer& previous, const Consumer& current) {
				return previous.geometry.get() == current.geometry.get() && previous.actor == current.actor && previous.worldObject == current.worldObject;
			});
	else if (record.consumers.scanning.size() >= maximumConsumers)
		record.protectedConsumer = true;
}

void TextureStreaming::State::SuspendInventory(const char* reason)
{
	if (!inventoryFailure.empty())
		return;
	inventoryFailure = reason;
	enabled = false;
	++epoch;
	completeScan = 0;
	frontier.clear();
	visited.clear();
	previewFrontier.clear();
	previewVisited.clear();
	previewRoots.clear();
	for (auto& [id, record] : records)
		record.consumers.Clear();
	StreamingTextures::LoadHooks::Configure(false, modes, options, categories, maximumDrop);
	for (const auto id : reducedRecords)
		if (auto found = records.find(id); found != records.end()) {
			found->second.previewProtected = found->second.protectedConsumer = true;
			StreamingTextures::LoadHooks::Forget(found->second.path);
		}
	Fail(reason);
}

void TextureStreaming::State::ProtectPreviewTexture(RE::NiSourceTexture* texture)
{
	if (!texture || !texture->rendererTexture)
		return;
	const auto* name = texture->name.c_str();
	if (name && *name)
		StreamingTextures::LoadHooks::Forget(StreamingTextures::NormalizeTexturePath(name));
	StreamingTextures::Origin origin;
	auto* resource = REX::W32::AsReal(texture->rendererTexture->texture);
	if (!StreamingTextures::ReadOrigin(resource, origin))
		return;
	origin.protectedConsumer = true;
	if (FAILED(StreamingTextures::WriteOrigin(resource, origin))) {
		enabled = false;
		StreamingTextures::LoadHooks::Configure(false, modes, options, categories, maximumDrop);
		Fail("Could not protect a preview texture; distance streaming suspended");
	}
	if (const auto found = records.find(origin.serial); found != records.end()) {
		found->second.previewProtected = true;
		found->second.protectedConsumer = true;
	}
}

void TextureStreaming::State::ScanPreviews()
{
	if (!inventoryFailure.empty())
		return;
	auto preview = StreamingTextures::Preview::Roots();
	if (!preview.complete) {
		SuspendInventory("Invalid or oversized preview root inventory; texture streaming suspended until restart");
		return;
	}
	auto roots = std::move(preview.roots);
	previewActive = !roots.empty() || StreamingTextures::Preview::Active();
	// Player textures share the bounded protection scan without pausing world streaming.
	if (auto* player = RE::PlayerCharacter::GetSingleton(); (categories.characters || categories.clothing) && player) {
		for (bool firstPerson : { false, true }) {
			auto* root = player->Get3D(firstPerson);
			if (!root)
				continue;
			if (!Util::IsLikelyValidPointer(root)) {
				SuspendInventory("Invalid player texture protection root; texture streaming suspended until restart");
				return;
			}
			if (std::ranges::none_of(roots, [&](const auto& item) { return item.get() == root; }))
				roots.emplace_back(root);
		}
	}
	if (roots != previewRoots) {
		actorProtectionReady = false;
		previewRoots = std::move(roots);
		previewFrontier.clear();
		previewVisited.clear();
		nextPreviewScanMs = 0;
	}
	if (previewRoots.empty())
		return;
	const auto now = GetTickCount64();
	if (previewFrontier.empty()) {
		if (now < nextPreviewScanMs)
			return;
		previewFrontier = previewRoots;
		previewVisited.clear();
	}
	const auto deadline = std::min(workBudget.deadline, std::chrono::steady_clock::now() + std::chrono::microseconds(50));
	for (unsigned count = 0; !previewFrontier.empty() && count < 512 && std::chrono::steady_clock::now() < deadline; ++count) {
		auto object = std::move(previewFrontier.back());
		previewFrontier.pop_back();
		if (!object || !previewVisited.insert(object.get()).second)
			continue;
		if (auto* geometry = object->AsGeometry())
			if (auto* property = geometry->GetGeometryRuntimeData().shaderProperty.get()) {
				struct Visitor final : RE::BSShaderProperty::ForEachVisitor
				{
					State& state;
					explicit Visitor(State& value) : state(value) {}
					std::uint32_t Accept(RE::NiSourceTexture* texture) override
					{
						state.ProtectPreviewTexture(texture);
						return 1;
					}
				} visitor(*this);
				PBRTextures::ForEach(*property, visitor);
			}
		if (auto* branch = object->AsNode()) {
			if (!VisitInventoryChildren(branch->GetChildren(), maximumFrontier - previewFrontier.size(), [&](auto* child) {
					previewFrontier.emplace_back(child);
				})) {
				SuspendInventory("Invalid or oversized preview child inventory; texture streaming suspended until restart");
				return;
			}
		}
		if (previewVisited.size() >= 20000) {
			SuspendInventory("Preview exceeds the bounded scan; texture streaming suspended until restart");
			return;
		}
	}
	if (previewFrontier.empty()) {
		actorProtectionReady = true;
		nextPreviewScanMs = now + 250;
	}
}

void TextureStreaming::State::InvalidateInventory(std::uint64_t now)
{
	frontier.clear();
	visited.clear();
	completeScan = 0;
	learningRemaining = 0;
	selectionCursor = 0;
	workSchedule.Reset(now);
	for (auto& [id, record] : records)
		record.consumers.Clear();
}

void TextureStreaming::State::Scan(Deadline deadline)
{
	if (std::chrono::steady_clock::now() >= deadline)
		return;
	if (!inventoryFailure.empty())
		return;
	if (frontier.empty()) {
		const auto now = GetTickCount64();
		if (learningRemaining || !workSchedule.Due(now))
			return;
		auto* root = RE::Main::WorldRootNode();
		if (!root)
			return;
		if (!Util::IsLikelyValidPointer(root)) {
			SuspendInventory("Invalid world inventory root; texture streaming suspended until restart");
			return;
		}
		if (workSchedule.DeferUnchangedLearning(now, globals::state->frameCount, demand, epoch, originSerial.load(), root,
				StreamingTextures::LoadHooks::NeedsLearningRefresh()))
			return;
		if (workSchedule.DeferUnchangedActive(now, globals::state->frameCount, demand, epoch, originSerial.load(), root,
				reading || transaction || HasRetirements() || StreamingTextures::LoadHooks::NeedsLearningRefresh()))
			return;
		++scan;
		workSchedule.Begin(now);
		visited.clear();
		frontier.push_back({ RE::NiPointer<RE::NiAVObject>(root), {} });
	}
	materialDemand.Invalidate();
	const auto* player = RE::PlayerCharacter::GetSingleton();
	unsigned count = 0;
	while (!frontier.empty() && ++count <= 512 && std::chrono::steady_clock::now() < deadline) {
		auto node = std::move(frontier.back());
		frontier.pop_back();
		if (!node.object || !visited.insert(node.object.get()).second)
			continue;
		++diagnostics.nodesVisited;
		auto& coverage = node.coverage;
		coverage.Observe(node.object.get(), player);
		if (auto* geometry = node.object->AsGeometry()) {
			++diagnostics.geometryObservations;
			std::uint32_t requiredCategories = 0;
			StreamingTextures::MaterialTextureSlots slots;
			const bool worldObject = coverage.RequiresWorldObjects(geometry);
			bool supportedHierarchy = !coverage.protectedHierarchy && (!coverage.animatedHierarchy || coverage.actorOwner || worldObject);
#ifdef DEVBENCH_BRIDGE_ENABLED
			StreamingTextures::MaterialInspection inspection;
			auto* material = supportedHierarchy ? StreamingTextures::StreamingMaterial(geometry, &requiredCategories, coverage.actorOwner, &slots, worldObject, &inspection) : nullptr;
			if (supportedHierarchy) {
				const auto* name = geometry->name.c_str() ? geometry->name.c_str() : "";
				materialDiagnostics.Observe(inspection, name);
				if (inspection.materialFeature == static_cast<std::uint32_t>(RE::BSShaderMaterial::Feature::kMultiTexLandLODBlend))
					terrainMaterialDiagnostics.Observe(inspection, name);
			}
#else
			auto* material = supportedHierarchy ? StreamingTextures::StreamingMaterial(geometry, &requiredCategories, coverage.actorOwner, &slots, worldObject) : nullptr;
#endif
			supportedHierarchy &= coverage.staticOwner || coverage.actorOwner || worldObject || (requiredCategories & StreamingTextures::Terrain);
			if (!supportedHierarchy)
				material = nullptr;
			const bool categoryEnabled = categories.Allows(requiredCategories);
			const auto& bound = geometry->worldBound;
			const auto actorBounds = material && coverage.actorOwner && (categories.characters || categories.clothing) ? StreamingTextures::ActorBoundsFor(geometry) : std::nullopt;
			const bool measurable = material && (coverage.actorOwner ? actorBounds.has_value() : (std::isfinite(bound.radius) && bound.radius > 0 && std::isfinite(bound.center.x) && std::isfinite(bound.center.y) && std::isfinite(bound.center.z)));
			const bool eligible = material && (worldObject || !(coverage.actorOwner ? (categories.characters || categories.clothing) : categoryEnabled) || measurable);
#ifdef DEVBENCH_BRIDGE_ENABLED
			if (inspection.materialFeature == static_cast<std::uint32_t>(RE::BSShaderMaterial::Feature::kMultiTexLandLODBlend)) {
				++terrainInventoryDiagnostics.geometryObservations;
				terrainInventoryDiagnostics.staticGeometryObservations += supportedHierarchy;
				terrainInventoryDiagnostics.supportedMaterialObservations += material != nullptr;
				terrainInventoryDiagnostics.measurableGeometryObservations += measurable;
			}
#endif
			diagnostics.staticGeometryObservations += supportedHierarchy && !coverage.actorOwner && !worldObject;
			diagnostics.supportedMaterialObservations += material != nullptr;
			diagnostics.measurableGeometryObservations += measurable;
			if (auto* property = geometry->GetGeometryRuntimeData().shaderProperty.get()) {
				struct Visitor final : RE::BSShaderProperty::ForEachVisitor
				{
					State& state;
					RE::BSGeometry* geometry;
					const StreamingTextures::MaterialTextureSlots& slots;
					std::array<RE::NiSourceTexture*, StreamingTextures::MaterialTextureSlots::Capacity> observed;
					std::size_t observedCount = 0;
					bool eligible, actor;
					std::uint32_t requiredCategories;
					Visitor(State& s, RE::BSGeometry* g, const StreamingTextures::MaterialTextureSlots& m, bool e, std::uint32_t c, bool a) :
						state(s), geometry(g), slots(m), eligible(e), actor(a), requiredCategories(c) {}
					std::uint32_t Accept(RE::NiSourceTexture* texture) override
					{
						if (!texture || std::find(observed.begin(), observed.begin() + observedCount, texture) != observed.begin() + observedCount)
							return 1;
						if (observedCount < observed.size())
							observed[observedCount++] = texture;
						const auto slotCategories = slots.CategoriesFor(texture);
						state.ObserveTexture(texture, geometry, eligible && slotCategories.has_value(), requiredCategories | slotCategories.value_or(0), actor);
						return 1;
					}
				} visitor(*this, geometry, slots, eligible, requiredCategories, coverage.actorOwner);
				PBRTextures::ForEach(*property, visitor);
			}
		}
		if (auto* branch = node.object->AsNode()) {
			if (!VisitInventoryChildren(branch->GetChildren(), maximumFrontier - frontier.size(), [&](auto* child) {
					frontier.push_back({ RE::NiPointer<RE::NiAVObject>(child), coverage });
				})) {
				SuspendInventory("Invalid or oversized world child inventory; texture streaming suspended until restart");
				return;
			}
		}
		if (visited.size() > 131072) {
			SuspendInventory("Scene exceeds the bounded inventory; texture streaming suspended until restart");
			return;
		}
	}
	if (frontier.empty()) {
		completeScan = scan;
		++diagnostics.scansCompleted;
#ifdef DEVBENCH_BRIDGE_ENABLED
		++terrainInventoryDiagnostics.scansCompleted;
#endif
		workSchedule.Complete(GetTickCount64());
		if (workSchedule.mode == StreamingTextures::InventoryWork::Learning) {
			selectionCursor = 0;
			learningRemaining = records.size();
		}
	}
}

std::uint32_t TextureStreaming::State::Demand(Record& record)
{
#ifdef TRACY_SUPPORT
	ZoneScopedN("TextureStreaming::Demand");
#endif
	++diagnostics.demandChecks;
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (record.terrainConsumer)
		++terrainInventoryDiagnostics.demandChecks;
#endif
	record.distanceDrop = 0;
	record.cappedDrop = 0;
	record.restorationUrgency = 1;
	if (record.previewProtected) {
		record.restorationUrgency = 64;
		return 0;
	}
	record.consumers.Promote(completeScan);
	if (!enabled)
		return 0;
	if (record.exclusionEpoch != epoch) {
		record.userExcluded = options.excludedPaths.Matches(record.path);
		record.exclusionEpoch = epoch;
	}
	if (record.userExcluded) {
		Defer(Block::CustomExclusion, record);
		return 0;
	}

	if (!record.consumers.Ready(completeScan)) {
		Defer(Block::InventoryIncomplete, record);
		return 0;
	}
	if (record.protectedConsumer) {
		Defer(Block::ProtectedConsumer, record);
		return 0;
	}
	StreamingTextures::Origin origin;
	if (record.source->rendererTexture != record.engine || REX::W32::AsReal(record.engine->texture) != record.current ||
		!StreamingTextures::ReadOrigin(record.current, origin) || origin.protectedConsumer) {
		Defer(Block::SourceChanged, record);
		return 0;
	}
	if (!categories.Allows(origin.requiredCategories) || ((origin.requiredCategories & StreamingTextures::ActorTextures) && !actorProtectionReady)) {
		Defer(Block::CategoryDisabled, record);
		return 0;
	}
	double required = 0;
	std::uint32_t minimumSize = 0;
#ifdef DEVBENCH_BRIDGE_ENABLED
	RE::BSGeometry* limitingGeometry = nullptr;
	std::optional<StreamingTextures::ReferenceBounds> limitingBounds;
#endif
	for (auto& consumer : record.consumers.committed) {
		const auto& sample = materialDemand.Get(consumer.geometry.get(), consumer.actor, [&] {
			StreamingTextures::MaterialDemand result;
			const auto* material = StreamingTextures::StreamingMaterial(consumer.geometry.get(), &result.categories, consumer.actor, &result.slots, consumer.worldObject);
			if (!material)
				return result;
			result.bounds = consumer.actor ? StreamingTextures::ActorBoundsFor(consumer.geometry.get()) :
				consumer.worldObject ? StreamingTextures::WorldObjectBoundsFor(consumer.geometry.get(), materialDemand.boundsBudget) : std::nullopt;
			if ((consumer.actor || consumer.worldObject) && !result.bounds)
				return result;
			result.edge = StreamingTextures::RequiredEdgeForValidatedMaterial(consumer.geometry.get(), material, demand, result.bounds ? &*result.bounds : nullptr);
			result.valid = true;
			return result; }, consumer.worldObject);
		const auto slotCategories = sample.slots.CategoriesFor(record.source.get());
		const auto requiredCategories = StreamingTextures::ConsumerCategories(record.pathCategories, sample.categories | slotCategories.value_or(0));
		if (!sample.valid || !categories.Allows(requiredCategories) || !slotCategories) {
			Defer(Block::ConsumerContract, record);
			return 0;
		}
		minimumSize = std::max(minimumSize, StreamingTextures::MinimumSizeForCategories(options, requiredCategories));
		const auto edge = sample.edge;
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (!limitingGeometry || edge > required) {
			limitingGeometry = consumer.geometry.get();
			limitingBounds = sample.bounds;
		}
#endif
		required = std::max(required, edge);
	}
	// A cached material must not extend the lifetime of its camera sample.
	if (!demand.Fresh(globals::state->frameCount, GetTickCount64()))
		required = std::numeric_limits<double>::infinity();
	record.restorationUrgency = required / std::max(1u, std::max(record.full.Width, record.full.Height) >> record.drop);
	const auto drop = StreamingTextures::SafeMipDrop(record.full,
		Policy::DesiredDrop(std::max(record.full.Width, record.full.Height), record.full.MipLevels, required, maximumDrop, minimumSize));
	record.cappedDrop = StreamingTextures::CappedMipDrop(record.full, options.maximumSize);
	const auto desired = std::max(drop, record.cappedDrop);
#ifdef DEVBENCH_BRIDGE_ENABLED
	StreamingTextures::DemandDiagnostics::Sample sample;
	sample.requiredEdge = required;
	sample.fullWidth = record.full.Width;
	sample.fullHeight = record.full.Height;
	sample.mipLevels = record.full.MipLevels;
	sample.desiredDrop = desired;
	sample.consumers = record.consumers.committed.size();
	sample.currentFrame = globals::state->frameCount;
	sample.context = demand;
	if (limitingGeometry) {
		const auto& bound = limitingGeometry->worldBound;
		sample.boundCenter = limitingBounds ? limitingBounds->center : std::array<double, 3>{ bound.center.x, bound.center.y, bound.center.z };
		sample.boundRadius = limitingBounds ? limitingBounds->radius : bound.radius;
	}
	const auto* geometryName = limitingGeometry && limitingGeometry->name.c_str() ? limitingGeometry->name.c_str() : "";
	demandDiagnostics.Observe(sample, record.path, geometryName);
	if (record.terrainConsumer)
		terrainDemandDiagnostics.Observe(sample, record.path, geometryName);
#endif
	if (!desired)
		Defer(Block::FullDetailDemand, record);
	record.distanceDrop = drop;
	return desired;
}

bool TextureStreaming::State::ReductionRequested() const noexcept
{
	return enabled && (modes.continuous || (modes.onPressure && pressure.conserving));
}

std::optional<StreamingTextures::RestorationPriority> TextureStreaming::State::EvaluateCandidate(std::uint64_t id, Record& record, Selection selection)
{
	const auto now = GetTickCount64();
	if (selection == Selection::Preview && !record.previewProtected)
		return std::nullopt;
	if (id == readingSerial || (transaction && transaction->payload.request.serial == id) || IsRetiring(id))
		return std::nullopt;
	if (record.source->rendererTexture != record.engine || REX::W32::AsReal(record.engine->texture) != record.current || REX::W32::AsReal(record.engine->resourceView) != record.currentView || record.engine->UAV) {
		Defer(Block::SourceChanged, record);
		return std::nullopt;
	}
	if (record.rejectedSourceEpoch == epoch) {
		Defer(Block::SourceLayout, record);
		return std::nullopt;
	}
	if (record.loadLifetime && !completeScan && enabled && !record.previewProtected)
		return std::nullopt;
	const auto demanded = Demand(record);
	const bool inventoryReady = record.consumers.Ready(completeScan);
	auto target = Target(record, demanded);
#ifdef TRACY_SUPPORT
	bool traceEligible = false;
	const SKSE::stl::scope_exit traceDetail([&] { TraceDetail(record, id, demanded, traceEligible); });
#endif
	if (record.sourceValidated && record.headerHash && record.rememberedDrop != record.distanceDrop && inventoryReady && !record.protectedConsumer) {
		StreamingTextures::Origin origin;
		if (StreamingTextures::ReadOrigin(record.current, origin) && !origin.protectedConsumer) {
			StreamingTextures::LoadHooks::Remember(record.path, { record.full, record.distanceDrop, origin.requiredCategories, record.headerHash, record.fileBytes });
			record.rememberedDrop = record.distanceDrop;
		}
	}
	if (record.desired != target) {
		record.desired = target;
		record.stableSince = now;
	}
	if (record.drop == target) {
		record.restorationWaitingSince = 0;
		return std::nullopt;
	}
	if (target < record.drop) {
		if (!record.restorationWaitingSince)
			record.restorationWaitingSince = now;
	} else {
		record.restorationWaitingSince = 0;
	}
	if (now < record.retryAfter) {
		Defer(Block::RetryBackoff, record);
		return std::nullopt;
	}
	const bool refill = target < record.drop;
	const bool required = demanded < record.drop;
	const bool urgent = options.urgentRestores && Policy::UrgentRestore(required, record.previewProtected, record.restorationUrgency);
	if (!refill)
		++diagnostics.shrinkCandidates;
	else if (required)
		++diagnostics.requiredRestoreCandidates;
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (record.terrainConsumer) {
		terrainInventoryDiagnostics.shrinkCandidates += !refill;
		terrainInventoryDiagnostics.requiredRestoreCandidates += refill && required;
	}
#endif
	if (refill && memory.priorityWork) {
		Defer(Block::PriorityWork, record);
		return std::nullopt;
	}
	if (!refill && (!inventoryReady || !Policy::ReductionSettled(now, record.stableSince, memory, options.reserveMiB * Policy::MiB, pressure.conserving))) {
		Defer(!inventoryReady ? Block::InventoryIncomplete : Block::DemandSettling, record);
		return std::nullopt;
	}
	if (options.adaptiveRestoreHold) {
		target = record.restorationHold.Limit(now, memory, options.reserveMiB * Policy::MiB,
			pressure.conserving, record.drop, target, record.cappedDrop);
		if (target == record.drop) {
			Defer(Block::RestoredDetailHold, record);
			return std::nullopt;
		}
	}
	if (!record.drop && options.maximumReducedTextures && Policy::ReductionAdmissionFull(reducedRecords.size(), PendingReductions(), options.maximumReducedTextures)) {
		Defer(Block::ReducedLimit, record);
		return std::nullopt;
	}
	const bool fits = Memory::StreamingFits(memory.local.Budget, memory.local.CurrentUsage, memory.pendingBytes,
		record.bytes[target], refill, required, memory.priorityWork, memory.recoveryDemandBytes, options.reserveMiB * Policy::MiB, urgent);
	if (!record.admissionRetry.Ready(now, memory, options.retryOnHeadroom && refill, fits)) {
		Defer(Block::RetryBackoff, record);
		return std::nullopt;
	}
	if (!fits) {
		const bool softDemandBlocked = memory.recoveryDemandBytes && Memory::StreamingFits(memory.local.Budget,
																		 memory.local.CurrentUsage, memory.pendingBytes, record.bytes[target], refill, required, memory.priorityWork, 0, options.reserveMiB * Policy::MiB, urgent);
		Defer(softDemandBlocked ? Block::RecoveryHeadroom : Block::ReplacementHeadroom, record);
		// Discovery must not turn transient in-flight overlap into a retry cooldown.
		if (!reading && !transaction && !HasRetirements()) {
			record.admissionRetry.Block(now, memory);
			++admissionDeferrals;
		}
		return std::nullopt;
	}
	const auto saving = record.bytes[record.drop] - std::min(record.bytes[record.drop], record.bytes[target]);
	// Settling follows requested demand; dispatch may satisfy only a cap during a hold.
	record.candidateDrop = target;
#ifdef TRACY_SUPPORT
	traceEligible = true;
#endif
	const StreamingTextures::RestorationPriority priority{ StreamingTextures::RestorationPriority::Kind(refill, required, record.previewProtected),
		record.restorationUrgency, record.restorationWaitingSince, saving, id };
	return priority;
}

void TextureStreaming::State::Select(Deadline deadline, Selection selection)
{
	unsigned visits = 0;
#ifdef TRACY_SUPPORT
	ZoneScopedN("TextureStreaming::Select");
	const bool selectionBusy = reading || transaction.has_value();
	const SKSE::stl::scope_exit traceSelection([&] {
		TracyPlot("TextureStreaming::SelectionVisits", static_cast<std::int64_t>(visits));
		TracyPlot("TextureStreaming::KnownRestores", static_cast<std::int64_t>(restorations.Size()));
		TracyPlot("TextureStreaming::SelectionBusy", static_cast<std::int64_t>(selectionBusy));
	});
#endif
	if (std::chrono::steady_clock::now() >= deadline)
		return;
	restorations.Begin(epoch);
	if (((reading && selection != Selection::Reduced) || (transaction && selection == Selection::Preview)) || RetirementBackpressure() || !memory.Fresh(GetTickCount64())) {
		diagnostics.Defer(reading ? Block::ReaderPending : transaction          ? (transaction->published ? Block::RetirementPending : Block::UploadPending) :
													   RetirementBackpressure() ? Block::RetirementPending :
																				  Block::StaleBudget);
		return;
	}
	std::uint64_t selected = 0;
	bool selectedRefill = false;
	StreamingTextures::RestorationPriority selectedPriority;
	const auto now = GetTickCount64();

	const auto consider = [&](std::uint64_t id, Record& record) {
		++visits;
		if (const auto priority = EvaluateCandidate(id, record, selection)) {
			restorations.Observe(*priority, now);
			if (!selected || priority->BetterThan(selectedPriority, now)) {
				selected = id;
				selectedRefill = priority->kind != 0;
				selectedPriority = *priority;
			}
		} else {
			restorations.Forget(id);
		}
	};
	if (!reading && selection != Selection::Full) {
		if (const auto candidate = restorations.Best(now)) {
			if (auto found = records.find(candidate->serial); found != records.end())
				consider(found->first, found->second);
			else
				restorations.Forget(candidate->serial);
		}
	}
	// Service the bounded reduced set first so refill demand cannot queue behind the full inventory.
	auto reduced = reducedRecords.find(reducedCursor);
	if (reduced == reducedRecords.end())
		reduced = reducedRecords.begin();
	for (unsigned count = 0; selection != Selection::Full && reduced != reducedRecords.end() && count < 64 && visits < 64 && std::chrono::steady_clock::now() < deadline; ++count) {
		const auto id = *reduced++;
		reducedCursor = reduced == reducedRecords.end() ? 0 : *reduced;
		if (auto entry = records.find(id); entry != records.end() && !restorations.Observed(id))
			consider(id, entry->second);
	}
	auto entry = records.find(selectionCursor);
	if (entry == records.end())
		entry = records.begin();
	const bool learning = workSchedule.mode == StreamingTextures::InventoryWork::Learning;
	for (unsigned count = 0; selection == Selection::Full && entry != records.end() && count < 64 &&
							 (!learning || learningRemaining) && std::chrono::steady_clock::now() < deadline;
		++count) {
		auto current = entry++;
		if (learning)
			--learningRemaining;
		selectionCursor = entry == records.end() ? 0 : entry->first;
		if (!current->second.drop)
			consider(current->first, current->second);
	}
	if (selection == Selection::Full && learning && entry == records.end())
		learningRemaining = 0;

	if (reading)
		return;
	// Complete the admitted candidate even when its indivisible demand check exhausts the slice.
	if (selection == Selection::Full && restorations.Size())
		return;
	if (selection != Selection::Full) {
		if (const auto candidate = restorations.Best(now)) {
			// Cached priorities never authorize dispatch without this pass's validation.
			if (!restorations.Observed(candidate->serial))
				return;
			selected = candidate->serial;
			selectedRefill = true;
			selectedPriority = *candidate;
		}
	}
	if (!selected)
		return;
	restorations.Forget(selected);
	auto& record = records.at(selected);
	ReadRequest request{ selected, epoch, record.path, record.full, record.candidateDrop, selectedRefill ? ReadKind::Restore : ReadKind::ValidateSource };
	request.queuedBehindUpload = transaction.has_value() || HasRetirements();
#ifdef TRACY_SUPPORT
	request.traceId = TracyIsConnected ? StreamingTextures::TracyDiagnostics::NextRequest() : 0;
	request.traceResidentDrop = record.drop;
	request.traceWaitingSince = record.restorationWaitingSince;
	request.traceRequiredSince = record.traceDetail.requiredSince;
	request.traceEligibleSince = record.traceDetail.eligibleSince;
	request.tracePriority = selectedPriority.kind;
	request.traceFullBytes = record.bytes[0];
	request.traceRequestedBytes = record.bytes[request.drop];
	if (request.traceId)
		StreamingTextures::TracyDiagnostics::GetSnapshot();
	TraceRequest(request, "selected");
#endif
	if (!concurrentCreation.has_value())
		concurrentCreation = StreamingTextures::SupportsConcurrentCreation(globals::d3d::device);
	request.sourceValidated = !selectedRefill && record.sourceValidated;
	if (*concurrentCreation) {
		const auto demanded = Demand(record);
		if (request.drop > Target(record, demanded))
			return;
		Memory::Snapshot observed;
		const bool urgent = options.urgentRestores && Policy::UrgentRestore(demanded < record.drop, record.previewProtected, record.restorationUrgency);
		request.preparationReservation = Memory::Get().TryReserveStreaming(globals::d3d::device, record.bytes[request.drop],
			selectedRefill, demanded < record.drop, options.reserveMiB * Policy::MiB, urgent, &observed);
		if (!request.preparationReservation) {
			Defer(Block::ReplacementHeadroom, record);
			record.admissionRetry.Block(GetTickCount64(), observed);
			++admissionDeferrals;
			return;
		}
		request.device = globals::d3d::device;
		request.view = record.view;
		request.sourceDrop = record.drop;
		if (!selectedRefill)
			request.copySource = record.current;
#ifdef TRACY_SUPPORT
		request.traceAdmissionObserved = true;
		request.traceRequired = demanded < record.drop;
		request.traceDemandedDrop = demanded;
		request.traceAllowedDrop = Target(record, demanded);
		TraceRequest(request, "admitted");
#endif
	}
	if (!transaction && !request.device && !selectedRefill && record.sourceValidated) {
#ifdef TRACY_SUPPORT
		TraceRequest(request, "queued_gpu_copy");
#endif
		transaction.emplace();
		transaction->payload.request = std::move(request);
		detail = "Copying resident lower mips on the GPU";
	} else {
		try {
			reader.Start(std::move(request));
			reading = true;
			readingSerial = selected;
			detail = selectedRefill ? "Preparing restoration mips or using RAM cache" : "Preparing a resident-mip reduction";
		} catch (const std::exception& error) {
			record.retryAfter = GetTickCount64() + 10000;
			Fail(std::format("Preparation worker unavailable: {}", error.what()));
		}
	}
}

void TextureStreaming::State::Publish(Record& record, Transaction& work)
{
	materialDemand.Invalidate();
	auto* context = globals::d3d::context;
	auto* old = REX::W32::AsReal(record.engine->resourceView);
	StreamingTextures::Origin origin;
	if (!StreamingTextures::ReadOrigin(record.current, origin) || origin.serial != work.payload.request.serial) {
		record.retryAfter = GetTickCount64() + 10000;
		Fail("Texture provenance changed before replacement publication");
		CancelTransaction();
		return;
	}
	origin.protectedConsumer |= record.protectedConsumer;
	origin.preloaded = false;
	if (FAILED(StreamingTextures::WriteOrigin(work.upload.texture.Get(), origin))) {
		record.retryAfter = GetTickCount64() + 10000;
		Fail("Could not preserve replacement consumer requirements");
		CancelTransaction();
		return;
	}
	const auto visitSpecialBindings = [&](ID3D11ShaderResourceView* replacement) {
		bool found = false;
		found |= VisitBindings(context, &ID3D11DeviceContext::VSGetShaderResources, &ID3D11DeviceContext::VSSetShaderResources, old, replacement);
		found |= VisitBindings(context, &ID3D11DeviceContext::HSGetShaderResources, &ID3D11DeviceContext::HSSetShaderResources, old, replacement);
		found |= VisitBindings(context, &ID3D11DeviceContext::DSGetShaderResources, &ID3D11DeviceContext::DSSetShaderResources, old, replacement);
		found |= VisitBindings(context, &ID3D11DeviceContext::GSGetShaderResources, &ID3D11DeviceContext::GSSetShaderResources, old, replacement);
		found |= VisitBindings(context, &ID3D11DeviceContext::CSGetShaderResources, &ID3D11DeviceContext::CSSetShaderResources, old, replacement);
		return found;
	};
	const auto hasCachedComputeView = [&](const auto& shadow) {
		return std::ranges::find(shadow.CSTexture, REX::W32::AsW32(old)) != std::end(shadow.CSTexture);
	};
	const bool fullDetail = work.payload.request.drop == 0;
	if (!fullDetail) {
		const bool cachedCompute = globals::game::isVR ? hasCachedComputeView(globals::game::shadowState->GetVRRuntimeData()) :
		                                                 hasCachedComputeView(globals::game::shadowState->GetRuntimeData());
		if (visitSpecialBindings(nullptr) || cachedCompute) {
			record.protectedConsumer = origin.protectedConsumer = true;
			if (FAILED(StreamingTextures::WriteOrigin(record.current, origin))) {
				enabled = false;
				Fail("Could not protect a non-pixel texture consumer");
			}
			CancelTransaction();
			return;
		}
	}
	// Finish fallible preparation before changing live bindings or engine ownership.
	if (work.payload.request.drop)
		reducedRecords.insert(work.payload.request.serial);
	else
		reducedRecords.erase(work.payload.request.serial);
	if (fullDetail)
		visitSpecialBindings(work.upload.view.Get());
	VisitBindings(context, &ID3D11DeviceContext::PSGetShaderResources, &ID3D11DeviceContext::PSSetShaderResources, old, work.upload.view.Get());
	if (globals::game::isVR)
		ReplaceCachedView(globals::game::shadowState->GetVRRuntimeData(), old, work.upload.view.Get());
	else
		ReplaceCachedView(globals::game::shadowState->GetRuntimeData(), old, work.upload.view.Get());
	work.oldTexture.Attach(REX::W32::AsReal(record.engine->texture));
	work.oldView.Attach(REX::W32::AsReal(record.engine->resourceView));
	record.engine->texture = REX::W32::AsW32(work.upload.texture.Detach());
	record.engine->resourceView = REX::W32::AsW32(work.upload.view.Detach());
	// Some runtimes leave optional wrapper metadata unset; preserve that representation.
	StreamingTextures::UpdateEngineMetadata(*record.engine, work.upload.desc);
	record.current = REX::W32::AsReal(record.engine->texture);
	record.currentView = REX::W32::AsReal(record.engine->resourceView);
#ifdef DEVBENCH_BRIDGE_ENABLED
	work.terrainConsumer = (origin.requiredCategories & StreamingTextures::Terrain) != 0;
#endif
	if (work.payload.request.drop < record.drop) {
		++restores;
#ifdef DEVBENCH_BRIDGE_ENABLED
		work.payload.cacheHit ? ++cachedRestores : ++ddsRestores;
		terrainRestores += work.terrainConsumer;
#endif
	} else {
		++shrinks;
#ifdef DEVBENCH_BRIDGE_ENABLED
		++gpuCopyShrinks;
		if (work.terrainConsumer && work.payload.request.drop > record.drop) {
			++terrainShrinks;
			const auto length = std::min(record.path.size(), terrainReduction.path.size() - 1);
			std::copy_n(record.path.data(), length, terrainReduction.path.data());
			terrainReduction.path[length] = '\0';
			terrainReduction.serial = origin.serial;
			terrainReduction.requiredCategories = origin.requiredCategories;
			terrainReduction.fullWidth = record.full.Width;
			terrainReduction.fullHeight = record.full.Height;
			terrainReduction.width = work.upload.desc.Width;
			terrainReduction.height = work.upload.desc.Height;
			terrainReduction.previousDrop = record.drop;
			terrainReduction.drop = work.payload.request.drop;
		}
#endif
	}
	const auto previousDrop = record.drop;
	record.drop = work.payload.request.drop;
#ifdef TRACY_SUPPORT
	TraceDetail(record, work.payload.request.serial, work.payload.request.traceDemandedDrop, false);
#endif
	if (!record.drop)
		record.loadLifetime.reset();
	record.stableSince = GetTickCount64();
	record.restorationHold.Published(previousDrop, record.drop, record.stableSince);
	record.admissionRetry = {};
	context->End(work.retirement.Get());
	work.published = true;
	work.replacementCommitted = true;
	work.logicalReductionBytes = record.bytes[previousDrop] - std::min(record.bytes[previousDrop], record.bytes[record.drop]);
#ifdef TRACY_SUPPORT
	TraceRequest(work.payload.request, "published", &work.payload);
#endif
	work.payload.image.reset();
	detail = "Waiting for old texture GPU retirement";
	if (firstPressureReductionPending && record.drop > previousDrop) {
		firstPressureReductionPending = false;
		logger::info("[TextureStreaming] First reduction under memory pressure committed: mip drop {} -> {}, logical capacity removed {:.2f} MiB; old resource awaiting GPU retirement",
			previousDrop, record.drop, static_cast<double>(record.bytes[previousDrop] - record.bytes[record.drop]) / Policy::MiB);
	}
}

bool TextureStreaming::State::HasRetirements() const
{
	const auto active = [](const auto& pending) { return pending.has_value(); };
	return std::ranges::any_of(retirements, active) || std::ranges::any_of(uploads, active);
}

bool TextureStreaming::State::RetirementBackpressure() const
{
	return std::ranges::all_of(retirements, [](const auto& pending) { return pending.has_value(); }) ||
	       std::ranges::any_of(retirements, [](const auto& pending) { return pending && pending->retirementFailed; }) ||
	       std::ranges::any_of(uploads, [](const auto& pending) { return pending && pending->retirementFailed; });
}

bool TextureStreaming::State::IsRetiring(std::uint64_t serial) const
{
	const auto matches = [serial](const auto& pending) { return pending && pending->payload.request.serial == serial; };
	return std::ranges::any_of(retirements, matches) || std::ranges::any_of(uploads, matches);
}

std::size_t TextureStreaming::State::PendingReductions() const
{
	const auto reducing = [&](const auto& work) {
		if (!work || work->published || work->payload.request.kind != ReadKind::ValidateSource)
			return false;
		const auto found = records.find(work->payload.request.serial);
		return found != records.end() && !found->second.drop;
	};
	return reducing(transaction) + std::ranges::count_if(uploads, reducing);
}

void TextureStreaming::State::QueueRetirement()
{
	if (!transaction || !transaction->published)
		return;
	const auto slot = std::ranges::find_if(retirements, [](const auto& pending) { return !pending; });
	if (slot == retirements.end())
		return;
#ifdef TRACY_SUPPORT
	TraceRequest(transaction->payload.request, "retirement_queued", &transaction->payload);
#endif
	slot->emplace(std::move(*transaction));
	transaction.reset();
}

HRESULT TextureStreaming::State::Retire(Transaction& work)
{
	const auto hr = work.context && work.retirement ? work.context->GetData(work.retirement.Get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH) : E_UNEXPECTED;
	work.retirementFailed = FAILED(hr);
#ifdef TRACY_SUPPORT
	if (hr == S_OK && !work.traceProgress.retirementReady) {
		work.traceProgress.retirementReady = true;
		TraceRequest(work.payload.request, "retirement_fence_ready", &work.payload);
	} else if (hr == S_FALSE) {
		TraceGate(work, StreamingTextures::TracyDiagnostics::Gate::RetirementFence, hr);
	}
	if (FAILED(hr) && !work.traceRetirementFailed)
		TraceRequest(work.payload.request, "retirement_failed", &work.payload);
	work.traceRetirementFailed = FAILED(hr);
#endif
	if (hr == S_OK) {
		work.oldView.Reset();
		work.oldTexture.Reset();
		work.upload.copySource.Reset();
		// The reservation outlives both GPU completion and a post-release memory observation.
		memory = Memory::Get().Sample(globals::d3d::device, 0, true);
		if (!memory.Fresh(GetTickCount64())) {
#ifdef TRACY_SUPPORT
			TraceGate(work, StreamingTextures::TracyDiagnostics::Gate::RetirementBudget, hr);
#endif
			return S_FALSE;
		}
		const auto logicalReductionBytes = work.logicalReductionBytes;
		const bool reportReduction = work.replacementCommitted && logicalReductionBytes &&
		                             pressureEpisode.active && !pressureEpisode.retirementReported;
		if (work.replacementCommitted) {
			++diagnostics.retiredReplacements;
			if (logicalReductionBytes) {
				++diagnostics.retiredReductions;
				diagnostics.retiredLogicalReductionBytes += logicalReductionBytes;
#ifdef DEVBENCH_BRIDGE_ENABLED
				if (work.terrainConsumer) {
					++terrainRetiredReductions;
					terrainRetiredLogicalBytes += logicalReductionBytes;
				}
#endif
			}
		} else {
			++diagnostics.retiredCancelledUploads;
		}
#ifdef TRACY_SUPPORT
		TraceRequest(work.payload.request, work.replacementCommitted ? "retired" : "cancel_retired", &work.payload);
#endif
		detail = enabled ? "Monitoring texture demand and GPU memory" : "Disabled";
		if (reportReduction) {
			pressureEpisode.retirementReported = true;
			logger::info("[TextureStreaming] First reduced replacement retired during pressure episode: logical capacity removed {:.2f} MiB; physical VRAM relief is not measured",
				static_cast<double>(logicalReductionBytes) / Policy::MiB);
		}
	} else if (FAILED(hr)) {
		diagnostics.Defer(Block::RetirementFailed);
		detail = "Retirement fence failed; retaining the old texture and reservation";
	}
	return hr;
}

void TextureStreaming::State::ServiceRetirements()
{
#ifdef TRACY_SUPPORT
	ZoneScopedN("TextureStreaming::ServiceRetirements");
#endif
	bool released = false;
	for (auto& pending : retirements) {
		if (!pending)
			continue;
		if (!workBudget.Available())
			break;
		if (Retire(*pending) == S_OK) {
			pending.reset();
			released = true;
		}
	}
	if (released)
		memory = Memory::Get().Sample(globals::d3d::device);
}

void TextureStreaming::State::CancelTransaction()
{
	if (!transaction || transaction->published)
		return;
	++cancelled;
	auto& work = *transaction;
#ifdef TRACY_SUPPORT
	TraceRequest(work.payload.request, "cancelled", &work.payload);
#endif
	// Preparation binds no context; only owner-bound uploads can need GPU retirement.
	if (work.context && work.upload.texture && work.retirement) {
		// Cancellation must retire submitted uploads before releasing their peak reservation.
		work.oldTexture = work.upload.texture;
		work.oldView = work.upload.view;
		work.upload.texture.Reset();
		work.upload.view.Reset();
		work.payload.image.reset();
		work.context->End(work.retirement.Get());
		work.published = true;
		QueueRetirement();
	} else {
		transaction.reset();
	}
}

void TextureStreaming::State::CancelUploads()
{
	for (auto& pending : uploads)
		if (pending)
			StreamingTextures::VisitTransaction(transaction, pending, [&] { CancelTransaction(); });
}

void TextureStreaming::State::ServicePreparation()
{
	if (!transaction && reading) {
		if (auto result = reader.Poll()) {
			reading = false;
			readingSerial = 0;
#ifdef TRACY_SUPPORT
			if (TracyIsConnected && !result->request.traceId) {
				result->request.traceId = StreamingTextures::TracyDiagnostics::NextRequest();
				TraceRequest(result->request, "capture_adopted", &*result);
			}
			TraceRequest(result->request, "result_polled", &*result);
#endif
#ifdef DEVBENCH_BRIDGE_ENABLED
			sourceBytesRead += result->sourceBytesRead;
			if (result->sourceBytesRead)
				result->request.kind == ReadKind::ValidateSource ? ++sourceHeaderReads : ++sourcePayloadReads;
#endif
			if (result->request.epoch != epoch || !records.contains(result->request.serial)) {
#ifdef TRACY_SUPPORT
				TraceRequest(result->request, "stale_result", &*result);
#endif
				++cancelled;
			} else if (!result->error.empty()) {
#ifdef TRACY_SUPPORT
				TraceRequest(result->request, "read_rejected", &*result);
#endif
				auto& record = records.at(result->request.serial);
				if (result->sourceRejected) {
					record.sourceValidated = false;
					StreamingTextures::LoadHooks::Forget(record.path);
				}
				if (result->sourceRejected && !record.drop) {
					// A resource reload or lifecycle/configuration epoch admits a fresh source probe.
					record.rejectedSourceEpoch = epoch;
				} else {
					// Existing reductions retain retries so cached or repaired sources can restore required detail.
					record.retryAfter = GetTickCount64() + 10000;
				}
				Fail(std::format("{}: {}", result->error, result->request.path));
			} else {
				auto& record = records.at(result->request.serial);
				record.sourceValidated = true;
				if (result->headerHash) {
					record.headerHash = result->headerHash;
					record.fileBytes = result->fileBytes;
				}
				transaction.emplace();
				transaction->reservation = std::move(result->request.preparationReservation);
				transaction->upload = std::move(result->preparedUpload);
				transaction->retirement = std::move(result->preparedRetirement);
				transaction->payload = std::move(*result);
			}
		}
	}
}

void TextureStreaming::State::ServiceUpload()
{
	if (!transaction || !workBudget.Available())
		return;
	auto& work = *transaction;
#ifdef TRACY_SUPPORT
	ZoneScopedN("TextureStreaming::ServiceUpload");
	ZoneValue(work.payload.request.traceId);
#endif
	auto* context = globals::d3d::context;
	if (work.published) {
		if (Retire(work) == S_OK)
			transaction.reset();
		else
			QueueRetirement();
		return;
	}
	const auto found = records.find(work.payload.request.serial);
	if (work.payload.request.epoch != epoch || found == records.end() ||
		(work.payload.request.device && work.payload.request.device.Get() != globals::d3d::device)) {
#ifdef TRACY_SUPPORT
		TraceRequest(work.payload.request, "epoch_or_record_rejected", &work.payload);
#endif
		CancelTransaction();
		return;
	}
	auto& record = found->second;
	const auto target = work.payload.request.drop;
	if (record.source->rendererTexture != record.engine || REX::W32::AsReal(record.engine->texture) != record.current || REX::W32::AsReal(record.engine->resourceView) != record.currentView || record.engine->UAV) {
#ifdef TRACY_SUPPORT
		TraceRequest(work.payload.request, "source_rejected", &work.payload);
#endif
		CancelTransaction();
		return;
	}
	const auto uploadFailed = [&](HRESULT hr) {
		if (SUCCEEDED(hr))
			return false;
#ifdef TRACY_SUPPORT
		TraceRequest(work.payload.request, "upload_failed", &work.payload);
#endif
		record.retryAfter = GetTickCount64() + 10000;
		Fail(std::format("Replacement upload failed: 0x{:08X}", static_cast<std::uint32_t>(hr)));
		CancelTransaction();
		return true;
	};
	if (work.upload.submitted) {
		const auto ready = work.upload.Poll(context);
		if (uploadFailed(ready))
			return;
		if (ready != S_OK) {
#ifdef TRACY_SUPPORT
			TraceGate(work, StreamingTextures::TracyDiagnostics::Gate::UploadFence, ready);
#endif
			return;
		}
	}
	// Publication and first transfer revalidate independently of cached selection demand.
	materialDemand.Invalidate();
	auto demanded = Demand(record);
	if (!work.resourcesReady && demanded && !demand.Fresh(globals::state->frameCount, GetTickCount64()))
		demanded = Demand(record);
	const auto allowed = Target(record, demanded);
#ifdef TRACY_SUPPORT
	work.payload.request.traceDemandedDrop = demanded;
	work.payload.request.traceAllowedDrop = allowed;
	TraceDetail(record, work.payload.request.serial, demanded);
	work.payload.request.traceRequiredSince = record.traceDetail.requiredSince;
	work.payload.request.traceEligibleSince = record.traceDetail.eligibleSince;
#endif
	if (!record.drop && target && Policy::ReductionAdmissionFull(reducedRecords.size(), 0, options.maximumReducedTextures)) {
		diagnostics.Defer(Block::ReducedLimit);
		CancelTransaction();
		return;
	}
	if (target > allowed) {
#ifdef TRACY_SUPPORT
		TraceGate(work, StreamingTextures::TracyDiagnostics::Gate::DemandRejected, E_ABORT);
		TraceRequest(work.payload.request, "demand_rejected", &work.payload);
#endif
		CancelTransaction();
		return;
	}
	if (options.adaptiveRestoreHold && target > record.restorationHold.Limit(GetTickCount64(), memory, options.reserveMiB * Policy::MiB,
													pressure.conserving, record.drop, target, record.cappedDrop)) {
		Defer(Block::RestoredDetailHold, record);
		CancelTransaction();
		return;
	}
	if (!work.resourcesReady && work.payload.request.queuedBehindUpload) {
		const auto priority = StreamingTextures::RestorationPriority::Kind(target < record.drop, demanded < record.drop, record.previewProtected);
		if (const auto waiting = restorations.Best(GetTickCount64()); waiting && waiting->kind > priority) {
#ifdef TRACY_SUPPORT
			TraceRequest(work.payload.request, "lookahead_priority_yield", &work.payload);
#endif
			// Only private preparations may yield; submitted work retains its retirement path.
			CancelTransaction();
			return;
		}
	}
	if (!work.reservation) {
		const bool refill = target < record.drop;
#ifdef TRACY_SUPPORT
		work.payload.request.traceAdmissionObserved = true;
		work.payload.request.traceRequired = demanded < record.drop;
#endif
		Memory::Snapshot observed;
		const bool urgent = options.urgentRestores && Policy::UrgentRestore(demanded < record.drop, record.previewProtected, record.restorationUrgency);
		work.reservation = Memory::Get().TryReserveStreaming(globals::d3d::device, StreamingTextures::LogicalBytes(record.full, target),
			refill, demanded < record.drop, options.reserveMiB * Policy::MiB, urgent, &observed);
		if (!work.reservation) {
#ifdef TRACY_SUPPORT
			TraceRequest(work.payload.request, "admission_deferred", &work.payload);
#endif
			++admissionDeferrals;
			diagnostics.Defer(Block::ReplacementHeadroom);
			detail = "Replacement overlap waits for shared memory headroom";
			record.admissionRetry.Block(GetTickCount64(), observed);
			transaction.reset();
			return;
		}
#ifdef TRACY_SUPPORT
		TraceRequest(work.payload.request, "admitted", &work.payload);
		TraceRequest(work.payload.request, "creation_owner", &work.payload);
#endif
		const auto hr = StreamingTextures::CreateReplacement(globals::d3d::device, record.full, record.view, target,
			work.payload.request.kind == ReadKind::ValidateSource ? record.current : nullptr, record.drop, work.upload, work.retirement);
		if (FAILED(hr)) {
#ifdef TRACY_SUPPORT
			TraceRequest(work.payload.request, "creation_failed", &work.payload);
#endif
			record.retryAfter = GetTickCount64() + 10000;
			Fail(std::format("Replacement creation failed: 0x{:08X}", static_cast<std::uint32_t>(hr)));
			transaction.reset();
			return;
		}
	}
	if (!work.resourcesReady) {
		if (!work.upload.texture || !work.retirement ||
			FAILED(StreamingTextures::WriteOrigin(work.upload.texture.Get(), { work.payload.request.serial, record.protectedConsumer }))) {
			Fail("Could not prepare replacement resource provenance");
			record.retryAfter = GetTickCount64() + 10000;
			transaction.reset();
			return;
		}
		work.context = context;
		work.resourcesReady = true;
	}
	if (target < record.drop && Memory::Get().Sample(globals::d3d::device).priorityWork) {
#ifdef TRACY_SUPPORT
		TraceRequest(work.payload.request, "priority_work_rejected", &work.payload);
#endif
		diagnostics.Defer(Block::PriorityWork);
		CancelTransaction();
		return;
	}
	// Finish one admitted validation/transfer; the caller gates subsequent work on the deadline.
	if (!work.upload.submitted && !workBudget.remainingBytes)
		return;
	const auto transferred = work.upload.transferredBytes;
	const auto hr = [&] {
		if (work.upload.submitted)
			return S_OK;
		if (work.payload.request.kind == ReadKind::ValidateSource) {
			CS_GPU_PASS("TextureStreaming::Shrink");
			return work.upload.AdvanceCopy(context, workBudget.remainingBytes);
		}
		CS_GPU_PASS("TextureStreaming::Restore");
		return work.payload.image ? work.upload.Advance(context, *work.payload.image, workBudget.remainingBytes, work.payload.imageFirstMip) : E_UNEXPECTED;
	}();
	workBudget.Consume(work.upload.transferredBytes - transferred);
#ifdef TRACY_SUPPORT
	if (work.upload.submitted && !work.traceProgress.submitted) {
		work.traceProgress.submitted = true;
		TraceRequest(work.payload.request, "upload_submitted", &work.payload);
	}
	if (hr == S_OK && !work.traceProgress.uploadReady) {
		work.traceProgress.uploadReady = true;
		TraceRequest(work.payload.request, "upload_fence_ready", &work.payload);
	}
	if (hr == S_FALSE)
		TraceGate(work, work.upload.submitted ? StreamingTextures::TracyDiagnostics::Gate::UploadFence : StreamingTextures::TracyDiagnostics::Gate::Transfer, hr);
	else if (hr == S_OK)
		TraceGate(work, StreamingTextures::TracyDiagnostics::Gate::Publication, hr);
#endif
	if (uploadFailed(hr))
		return;
	if (hr == S_OK) {
		Publish(record, work);
		QueueRetirement();
	}
}

void TextureStreaming::State::ServiceTransaction(bool servicePending)
{
	if (!transaction && !reading && !HasRetirements())
		return;
#ifdef TRACY_SUPPORT
	ZoneScopedN("TextureStreaming::ServiceTransaction");
	TracyPlot("TextureStreaming::PreparationPending", static_cast<std::int64_t>(reading));
	TracyPlot("TextureStreaming::PreparationOverlapsUpload", static_cast<std::int64_t>(reading && (transaction || std::ranges::any_of(uploads, [](const auto& pending) { return pending.has_value(); }))));
#endif
	if (servicePending) {
		ServiceRetirements();
		for (auto& pending : uploads) {
			if (pending && pending->lastPolledFrame != globals::state->frameCount && workBudget.Available()) {
				pending->lastPolledFrame = globals::state->frameCount;
				StreamingTextures::VisitTransaction(transaction, pending, [&] { ServiceUpload(); });
			}
		}
	}
	for (unsigned handoff = 0; handoff < StreamingTextures::MaximumWorkHandoffs && !RetirementBackpressure() && workBudget.Available(); ++handoff) {
		ServicePreparation();
		if (!transaction)
			return;
		ServiceUpload();
		if (transaction && transaction->upload.submitted && !transaction->published) {
			const auto slot = std::ranges::find_if(uploads, [](const auto& pending) { return !pending; });
			if (slot != uploads.end()) {
				transaction->lastPolledFrame = globals::state->frameCount;
				slot->emplace(std::move(*transaction));
				transaction.reset();
			}
		}
		if (transaction || !workBudget.remainingBytes)
			return;
	}
}

#ifdef TRACY_SUPPORT
void TextureStreaming::State::TraceGate(Transaction& work, StreamingTextures::TracyDiagnostics::Gate gate, HRESULT result)
{
	if (!work.payload.request.traceId || !TracyIsConnected || work.traceProgress.gate == gate)
		return;
	work.traceProgress.gate = gate;
	constexpr std::array names{ "transfer_budget_wait", "upload_fence_wait", "inventory_publication_wait", "publication_eligible",
		"retirement_fence_wait", "retirement_budget_wait", "demand_rejected" };
	const auto& request = work.payload.request;
	std::array<char, 1024> buffer;
	const auto size = std::snprintf(buffer.data(), buffer.size(),
		"TextureStreaming::Gate id=%llu serial=%llu epoch=%llu stage=%s result=0x%08X submitted=%u frontier=%llu scan=%llu completeScan=%llu demandedDrop=%u allowedDrop=%u conserving=%u reductionRequested=%u priorityWork=%u budgetFresh=%u budgetBytes=%llu usageBytes=%llu pendingBytes=%llu recoveryBytes=%llu sampledAtMs=%llu memorySequence=%llu generation=%llu",
		static_cast<unsigned long long>(request.traceId), static_cast<unsigned long long>(request.serial), static_cast<unsigned long long>(request.epoch),
		names[static_cast<std::size_t>(gate)], static_cast<unsigned>(result), static_cast<unsigned>(work.upload.submitted),
		static_cast<unsigned long long>(frontier.size()), static_cast<unsigned long long>(scan), static_cast<unsigned long long>(completeScan),
		request.traceDemandedDrop, request.traceAllowedDrop, static_cast<unsigned>(pressure.conserving), static_cast<unsigned>(ReductionRequested()),
		static_cast<unsigned>(memory.priorityWork), static_cast<unsigned>(memory.Fresh(GetTickCount64())),
		static_cast<unsigned long long>(memory.local.Budget), static_cast<unsigned long long>(memory.local.CurrentUsage),
		static_cast<unsigned long long>(memory.pendingBytes), static_cast<unsigned long long>(memory.recoveryDemandBytes),
		static_cast<unsigned long long>(memory.sampledAtMs), static_cast<unsigned long long>(memory.sequence), static_cast<unsigned long long>(memory.generation));
	if (size > 0)
		TracyMessage(buffer.data(), std::min(buffer.size() - 1, static_cast<std::size_t>(size)));
	else
		TracyMessageL("TextureStreaming::Gate telemetry formatting failed");
}

void TextureStreaming::State::TraceDetail(Record& record, std::uint64_t serial, std::uint32_t demanded, std::optional<bool> eligible)
{
	if (!TracyIsConnected)
		return;
	const auto now = GetTickCount64();
	const auto previous = record.traceDetail;
	if (!record.traceDetail.Observe(demanded < record.drop, demanded, eligible, now))
		return;
	const auto& observed = record.traceDetail;
	const auto since = observed.requiredSince ? observed.requiredSince : previous.requiredSince;
	std::array<char, 768> buffer;
	const auto size = std::snprintf(buffer.data(), buffer.size(),
		"TextureStreaming::Detail serial=%llu epoch=%llu required=%u demandedDrop=%u residentDrop=%u requiredSinceMs=%llu requiredWaitMs=%llu eligibleObserved=%u eligibleSinceMs=%llu path=%.*s",
		static_cast<unsigned long long>(serial), static_cast<unsigned long long>(epoch), static_cast<unsigned>(observed.requiredSince.has_value()), demanded, record.drop,
		static_cast<unsigned long long>(since.value_or(0)), static_cast<unsigned long long>(since && now >= *since ? now - *since : 0),
		static_cast<unsigned>(observed.eligibleSince.has_value()), static_cast<unsigned long long>(observed.eligibleSince.value_or(0)),
		static_cast<int>(std::min<std::size_t>(record.path.size(), 260)), record.path.c_str());
	if (size > 0)
		TracyMessage(buffer.data(), std::min(buffer.size() - 1, static_cast<std::size_t>(size)));
	else
		TracyMessageL("TextureStreaming::Detail telemetry formatting failed");
}

void TextureStreaming::State::TraceMemory(std::uint64_t now)
{
	if (!TracyIsConnected || (traceMemoryAt && now >= traceMemoryAt && now - traceMemoryAt < 250 &&
								 traceConserving == pressure.conserving && tracePriority == memory.priorityWork))
		return;
	traceMemoryAt = now;
	traceConserving = pressure.conserving;
	tracePriority = memory.priorityWork;
	TracyPlot("TextureStreaming::GPUBudgetBytes", static_cast<std::int64_t>(memory.local.Budget));
	TracyPlot("TextureStreaming::GPUUsageBytes", static_cast<std::int64_t>(memory.local.CurrentUsage));
	TracyPlot("TextureStreaming::GPUPendingBytes", static_cast<std::int64_t>(memory.pendingBytes));
	TracyPlot("TextureStreaming::GPURecoveryDemandBytes", static_cast<std::int64_t>(memory.recoveryDemandBytes));
	TracyPlot("TextureStreaming::GPUReserveBytes", static_cast<std::int64_t>(options.reserveMiB * Policy::MiB));
	TracyPlot("TextureStreaming::GPUSampleValid", static_cast<std::int64_t>(memory.Fresh(now)));
	TracyPlot("TextureStreaming::GPUSampleAgeMs", now >= memory.sampledAtMs ? static_cast<std::int64_t>(now - memory.sampledAtMs) : -1ll);
	TracyPlot("TextureStreaming::PressureConserving", static_cast<std::int64_t>(pressure.conserving));
	TracyPlot("TextureStreaming::PriorityWork", static_cast<std::int64_t>(memory.priorityWork));
	TracyPlot("TextureStreaming::ReductionRequested", static_cast<std::int64_t>(ReductionRequested()));
	TracyPlot("TextureStreaming::FrontierCount", static_cast<std::int64_t>(frontier.size()));
	TracyPlot("TextureStreaming::ReducedCount", static_cast<std::int64_t>(reducedRecords.size()));
	TracyPlot("TextureStreaming::ReducedLimit", static_cast<std::int64_t>(options.maximumReducedTextures));
	TracyPlot("TextureStreaming::PendingRetirements", static_cast<std::int64_t>(std::ranges::count_if(retirements, [](const auto& pending) { return pending.has_value(); })));
	TracyPlot("TextureStreaming::PendingUploads", static_cast<std::int64_t>(std::ranges::count_if(uploads, [](const auto& pending) { return pending.has_value(); })));
	TracyPlot("TextureStreaming::RetirementBackpressure", static_cast<std::int64_t>(RetirementBackpressure()));
	TracyPlot("TextureStreaming::Blocked::ReplacementHeadroom", static_cast<std::int64_t>(diagnostics.blocked[static_cast<std::size_t>(Block::ReplacementHeadroom)]));
	TracyPlot("TextureStreaming::Blocked::RecoveryHeadroom", static_cast<std::int64_t>(diagnostics.blocked[static_cast<std::size_t>(Block::RecoveryHeadroom)]));
	TracyPlot("TextureStreaming::Blocked::PriorityWork", static_cast<std::int64_t>(diagnostics.blocked[static_cast<std::size_t>(Block::PriorityWork)]));
	TracyPlot("TextureStreaming::Blocked::RetryBackoff", static_cast<std::int64_t>(diagnostics.blocked[static_cast<std::size_t>(Block::RetryBackoff)]));
	TracyPlot("TextureStreaming::Blocked::ReducedLimit", static_cast<std::int64_t>(diagnostics.blocked[static_cast<std::size_t>(Block::ReducedLimit)]));
}
#endif

StreamingTextures::InventoryWork TextureStreaming::State::InventoryMode() const
{
	return StreamingTextures::ResolveInventoryWork(enabled, ReductionRequested(), options.maximumSize != 0,
		!reducedRecords.empty(), reading || transaction.has_value() || HasRetirements() || StreamingTextures::LoadHooks::HasPending(), options.rememberedSizes);
}

void TextureStreaming::State::Tick()
{
	if (!globals::d3d::device || !globals::d3d::context || !globals::game::renderer || !globals::state || !globals::game::shadowState)
		return;
	const auto frame = globals::state->frameCount;
	if (lastFrame == frame)
		return;
	lastFrame = frame;
#ifdef TRACY_SUPPORT
	if (!TracyIsConnected) {
		traceConnection.reset();
	} else {
#	ifdef TRACY_ON_DEMAND
		const auto connection = tracy::GetProfiler().ConnectionId();
#	else
		constexpr std::uint64_t connection = 0;
#	endif
		if (traceConnection != connection) {
			traceConnection = connection;
			traceMemoryAt = 0;
			const auto adopt = [&](Transaction& pending) {
				if (!pending.payload.request.traceId)
					pending.payload.request.traceId = StreamingTextures::TracyDiagnostics::NextRequest();
				pending.traceProgress = {};
				pending.payload.request.traceRequiredSince.reset();
				pending.payload.request.traceEligibleSince.reset();
				TraceRequest(pending.payload.request, "capture_adopted", &pending.payload);
			};
			if (transaction)
				adopt(*transaction);
			for (auto& pending : retirements) {
				if (pending)
					adopt(*pending);
			}
			for (auto& pending : uploads) {
				if (pending)
					adopt(*pending);
			}
			for (auto& [id, record] : records)
				record.traceDetail = {};
			StreamingTextures::TracyDiagnostics::GetSnapshot();
			reader.CacheStatus();
		}
	}
#endif
	if (!enabled && workSchedule.mode == StreamingTextures::InventoryWork::Idle && records.empty() && !reading && !transaction && !HasRetirements() && !StreamingTextures::LoadHooks::HasPending()) {
		detail = "Disabled";
		return;
	}
	workBudget.Begin();
	memory = Memory::Get().SampleStreaming(globals::d3d::device);
	const bool transition = globals::features::upscaling.IsTextureStreamingTransitionActive();
	memory.priorityWork |= transition;
	const auto start = globals::state->worldLoadTransitionStartFrame.load(std::memory_order_acquire);
	const bool loading = globals::state->IsSaveLoadSafeModeActive();
	const bool blocked = loading || transition;
	const auto now = GetTickCount64();
	const auto pressureChange = pressure.Update(now, memory.sampledAtMs, memory.Fresh(now), memory.local.Budget,
		Memory::Add(memory.local.CurrentUsage, memory.pendingBytes), options.reserveMiB * Policy::MiB);
#ifdef TRACY_SUPPORT
	TraceMemory(now);
#endif
	if (pressureChange != Policy::PressureChange::None) {
		firstPressureReductionPending = pressure.conserving;
		logger::info("[TextureStreaming] Memory pressure {}: usage {:.1f} MiB, budget {:.1f} MiB, pending {:.1f} MiB; enabled={}, paused={}",
			pressure.conserving ? "entered" : "recovered; restoration remains subject to headroom and priority work",
			static_cast<double>(memory.local.CurrentUsage) / Policy::MiB, static_cast<double>(memory.local.Budget) / Policy::MiB,
			static_cast<double>(memory.pendingBytes) / Policy::MiB, enabled, blocked);
	}
	UpdatePressureDiagnostics(now);
	const bool inventoryChanged = start != worldStart || loading != worldLoading || deviceGeneration != memory.generation;
	const bool lifecycleChanged = inventoryChanged || blocked != paused;
	// Active work includes pending loads, reduced textures and GPU retirement.
	if (enabled && !blocked && !lifecycleChanged && !resumeDemandPending && workSchedule.mode != StreamingTextures::InventoryWork::Active &&
		frontier.empty() && !learningRemaining && !workSchedule.Due(now) && InventoryMode() == workSchedule.mode)
		return;
	Util::RendererOwnership owner(Util::GetRendererContextLock(globals::game::renderer, globals::d3d::context));
	if (!owner)
		return;
	const StreamingTextures::MaterialDemandCache::Update cacheScope(materialDemand);
	AdoptLoads();
	ScanPreviews();
	if (paused && !blocked) {
		// A recent sample can still describe the pre-relatch render size and bias.
		demand = {};
		resumeDemandPending = true;
		workSchedule.Resume(now);
		detail = ReductionRequested() ? "Scanning textures for safe detail reductions" : "Monitoring GPU memory pressure";
	}
	if (lifecycleChanged) {
		++epoch;
		worldStart = start;
		paused = blocked;
		worldLoading = loading;
		if (deviceGeneration && deviceGeneration != memory.generation) {
#ifdef TRACY_SUPPORT
			if (transaction)
				TraceRequest(transaction->payload.request, "device_reset", &transaction->payload);
#endif
			CancelTransaction();
			CancelUploads();
			concurrentCreation.reset();
			records.clear();
			reducedRecords.clear();
			reader.ClearCache();
		}
		deviceGeneration = memory.generation;
		// Render-scale pauses change projected demand, not scene consumer ownership.
		if (inventoryChanged)
			InvalidateInventory(GetTickCount64());
	}
	if (blocked) {
		workSchedule.Pause(now);
		diagnostics.Defer(loading ? Block::WorldLoading : Block::Transition);
		const bool previewWork = transaction && records.contains(transaction->payload.request.serial) && records.at(transaction->payload.request.serial).previewProtected;
		if (transition || !previewWork) {
			CancelTransaction();
			CancelUploads();
		}
		ServiceTransaction();
		const auto deadline = workBudget.deadline;
		if (loading && !transition && previewActive)
			Select(deadline, Selection::Preview);
		Prune(deadline);
		detail = loading ? "Waiting for world loading" : "Waiting for render-scale or NR transition";
		return;
	}
	const auto inventoryWork = InventoryMode();
	if (workSchedule.Update(inventoryWork, now))
		InvalidateInventory(now);
	ServiceTransaction();
	if (enabled && resumeDemandPending) {
		if (!demand.Fresh(frame, now)) {
			workSchedule.Pause(now);
			diagnostics.Defer(Block::Transition);
			detail = "Waiting for current world texture demand";
			return;
		}
		workSchedule.Resume(now);
		resumeDemandPending = false;
	}
	const bool activeUploadServiced = transaction.has_value();
	const bool inventoryDue = !frontier.empty() || workSchedule.Due(now);
	const bool fullSelection = inventoryWork == StreamingTextures::InventoryWork::Active || learningRemaining;
	if (enabled && !inventoryDue && !fullSelection && reducedRecords.empty())
		return;
	const auto startWork = std::chrono::steady_clock::now();
	const auto deadline = workBudget.deadline;
	if (!reducedRecords.empty())
		Select(std::min(deadline, startWork + StreamingTextures::RestorationBudget), Selection::Reduced);
	if (inventoryDue || fullSelection || !enabled || !reducedRecords.empty())
		Prune(std::min(deadline, std::chrono::steady_clock::now() + StreamingTextures::PruningBudget));
	// Validated reductions receive a slice before discovery can consume the remaining frame budget.
	const bool selectedBeforeScan = completeScan && inventoryDue && inventoryWork == StreamingTextures::InventoryWork::Active && !workSchedule.prioritizeInventory;
	if (selectedBeforeScan)
		Select(std::min(deadline, std::chrono::steady_clock::now() + StreamingTextures::SelectionBudget), Selection::Full);
	if (enabled && originHookReady && inventoryDue) {
		// An indivisible demand check may overrun its slice; give discovery the next opportunity.
		workSchedule.prioritizeInventory = selectedBeforeScan && !workBudget.Available();
		Scan(std::min(deadline, std::chrono::steady_clock::now() + StreamingTextures::InventoryBudget));
	} else if (enabled && !originHookReady)
		diagnostics.Defer(Block::OriginUnavailable);
	if (!selectedBeforeScan && (inventoryWork == StreamingTextures::InventoryWork::Active || learningRemaining))
		Select(deadline, Selection::Full);
	for (std::size_t handoff = 0; handoff < StreamingTextures::MaximumWorkHandoffs && workBudget.Available() && workBudget.remainingBytes &&
								  !activeUploadServiced && !reading && transaction && !RetirementBackpressure();
		++handoff) {
		ServiceTransaction(false);
		if (reading || transaction || RetirementBackpressure())
			break;
		if (!reducedRecords.empty())
			Select(std::min(deadline, std::chrono::steady_clock::now() + StreamingTextures::RestorationBudget), Selection::Reduced);
		if (!reading && !transaction && (inventoryWork == StreamingTextures::InventoryWork::Active || learningRemaining))
			Select(deadline, Selection::Full);
	}
}

void TextureStreaming::State::UpdatePressureDiagnostics(std::uint64_t now)
{
	if (pressureEpisode.active && (!pressure.conserving || !enabled)) {
		ReportPressureEpisode(enabled ? "recovered" : "disabled", now);
		pressureEpisode.active = false;
	} else if (!pressureEpisode.active && pressure.conserving && enabled) {
		pressureEpisode = { true, false, false, now, diagnostics, shrinks, restores, failures, cancelled };
	}
	if (pressureEpisode.SummaryDue(now))
		ReportPressureEpisode("ongoing", now);
}

void TextureStreaming::State::ReportPressureEpisode(std::string_view reason, std::uint64_t now)
{
	if (!spdlog::should_log(spdlog::level::info))
		return;
	logger::info("[TextureStreaming] Pressure episode {}: elapsed {} ms, shrinks {}, restores {}, failures {}, cancelled {}, records {}, reduced {}, scan {}/{}, frontier {}, enabled {}, hook {}, paused {}, pending {:.1f} MiB, future recovery {:.1f} MiB, demand eyes {}, demand age {} ms; observations {}",
		reason, now >= pressureEpisode.startedAtMs ? now - pressureEpisode.startedAtMs : 0,
		shrinks - pressureEpisode.initialShrinks, restores - pressureEpisode.initialRestores,
		failures - pressureEpisode.initialFailures, cancelled - pressureEpisode.initialCancelled,
		records.size(), reducedRecords.size(), completeScan, scan, frontier.size(), enabled, originHookReady.load(), paused,
		static_cast<double>(memory.pendingBytes) / Policy::MiB, static_cast<double>(memory.recoveryDemandBytes) / Policy::MiB,
		demand.eyeCount, now >= demand.sampledAtMs ? now - demand.sampledAtMs : 0,
		DiagnosticStatus(diagnostics, pressureEpisode.initial).dump());
}

void TextureStreaming::State::Prune(Deadline deadline)
{
	if (!enabled && reducedRecords.empty() && !reading && !transaction && !HasRetirements())
		reader.ClearCache(true);
	auto entry = records.find(pruneCursor);
	if (entry == records.end())
		entry = records.begin();
	for (unsigned count = 0; entry != records.end() && count < 128 && std::chrono::steady_clock::now() < deadline; ++count) {
		auto current = entry++;
		pruneCursor = entry == records.end() ? 0 : entry->first;
		const auto& [id, record] = *current;
		const bool replaced = record.source->rendererTexture != record.engine || REX::W32::AsReal(record.engine->texture) != record.current;
		// A partially scanned texture belongs to the next inventory, not an expired one.
		if ((!record.drop && (!enabled || record.consumers.Expired(completeScan))) || replaced) {
			materialDemand.Invalidate();
			reducedRecords.erase(id);
			records.erase(current);
		}
	}
}

TextureStreaming::TextureStreaming() : state(std::make_unique<State>()) {}
TextureStreaming::~TextureStreaming() = default;
TextureStreaming& TextureStreaming::Instance()
{
	static TextureStreaming instance;
	return instance;
}
std::pair<std::string, std::vector<std::string>> TextureStreaming::GetFeatureSummary()
{
	return { "Balance texture detail and memory use, choose streaming coverage, and monitor activity.",
		{ "VRAM reserve and distant texture detail", "Optional texture categories", "Current memory use and streaming status" } };
}
void TextureStreaming::PostPostLoad()
{
	// All SKSE plugins are loaded before this phase, independent of their DLL load order.
	if (GetModuleHandleW(L"SPS.dll")) {
		std::scoped_lock lock(state->mutex);
		state->externalStreamingConflict = true;
		state->enabled = false;
		state->detail = streamingConflictWarning;
		StreamingTextures::LoadHooks::Configure(false, state->modes, state->options, state->categories, state->maximumDrop);
		logger::warn("[TextureStreaming] {}", streamingConflictWarning);
		return;
	}
	if (originHookReady.load())
		return;
	try {
		originalDDSLoader = reinterpret_cast<DDSLoader>(REL::Relocation<std::uintptr_t>{ REL::VariantID(75721, 77533, 0xDD2B60) }.address());
		const auto result = Util::AttachDetour(reinterpret_cast<void**>(&originalDDSLoader), reinterpret_cast<void*>(&LoadDDS));
		originHookReady.store(result.error == NO_ERROR, std::memory_order_release);
#ifdef DEVBENCH_BRIDGE_ENABLED
		CSX::Diagnostics::Stutters::AssetLoadHooks::SetDDSAvailable(result.error == NO_ERROR);
#endif
		if (result.error == NO_ERROR)
			StreamingTextures::LoadHooks::Install();
		StreamingTextures::Preview::Install();
		if (result.error != NO_ERROR)
			logger::error("[TextureStreaming] DDS provenance hook failed ({}); streaming unavailable", result.error);
	} catch (const std::exception& error) {
		logger::error("[TextureStreaming] DDS provenance unavailable: {}", error.what());
	}
}
void TextureStreaming::Reset()
{
	std::scoped_lock lock(state->mutex);
	if (state->externalStreamingConflict)
		return;
	try {
		state->Tick();
	} catch (const std::exception& error) {
		state->enabled = false;
		StreamingTextures::LoadHooks::Configure(false, state->modes, state->options, state->categories, state->maximumDrop);
		state->Fail(std::format("Streaming stopped after an exception: {}", error.what()));
	}
}
void TextureStreaming::CaptureWorldDemand(float mipBias)
{
	if (!loaded)
		return;
	std::scoped_lock lock(state->mutex);
	if (!state->enabled || !globals::game::shadowState || !globals::state)
		return;
	auto& demand = state->demand;
	demand = {};
	const auto now = GetTickCount64();
	const auto work = state->InventoryMode();
	if (!state->resumeDemandPending && !state->workSchedule.NeedsDemand(work, now, state->learningRemaining,
										   work != StreamingTextures::InventoryWork::Learning || StreamingTextures::LoadHooks::NeedsLearningRefresh()))
		return;
	const auto& plan = globals::features::upscaling.GetRuntimeResolutionPlan();
	if (plan.menuContextActive || plan.loadingMenuActive || globals::state->IsSaveLoadSafeModeActive())
		return;
	demand.eyeCount = globals::game::isVR ? 2 : 1;
	demand.mipBias = mipBias;
	demand.frame = globals::state->frameCount;
	demand.sampledAtMs = now;
	for (unsigned i = 0; i < demand.eyeCount; ++i) {
		const auto camera = Util::GetCameraData(i);
		const auto position = Util::GetEyePosition(i);
		demand.positions[i] = { position.x, position.y, position.z };
		demand.forward[i] = { camera.viewForward.x, camera.viewForward.y, camera.viewForward.z };
		demand.eyes[i] = { plan.engineRenderSize.x / demand.eyeCount, plan.engineRenderSize.y,
			plan.finalOutputSize.x / demand.eyeCount, plan.finalOutputSize.y,
			std::abs(camera.projMatrixUnjittered._11), std::abs(camera.projMatrixUnjittered._22), 0 };
	}
}
void TextureStreaming::State::UpdateConfigurationDetail()
{
	detail = externalStreamingConflict ? streamingConflictWarning :
	         !inventoryFailure.empty() ? inventoryFailure :
	         !enabled                  ? "Restoring texture detail as headroom permits" :
	         modes.continuous          ? "Continuous texture streaming" :
	         modes.onPressure          ? "Monitoring GPU memory pressure" :
	                                     "Distance streaming off; texture size limit retained";
}
void TextureStreaming::Configure(bool enabled, std::uint32_t maximumDrop, std::optional<StreamingTextures::Categories> categories,
	std::optional<StreamingTextures::Modes> modes, std::optional<StreamingTextures::Options> options)
{
	std::scoped_lock lock(state->mutex);
	ConfigureLocked(enabled, maximumDrop, categories, modes, options);
}
void TextureStreaming::ConfigureLocked(bool enabled, std::uint32_t maximumDrop, std::optional<StreamingTextures::Categories> categories,
	std::optional<StreamingTextures::Modes> modes, std::optional<StreamingTextures::Options> options)
{
	if (options)
		StreamingTextures::ValidateOptions(*options);
	if (maximumDrop < 1 || maximumDrop > Policy::MaximumDrop)
		throw std::invalid_argument("MaximumMipDrop must be between 1 and 6");
	const auto nextModes = modes.value_or(state->modes);
	const bool coverageChanged = categories && state->categories != *categories;
	const bool active = enabled && !state->externalStreamingConflict && state->inventoryFailure.empty();
	const bool residencyChanged = options && (state->options.reserveMiB != options->reserveMiB ||
												 state->options.rememberedSizes != options->rememberedSizes || state->options.maximumSize != options->maximumSize ||
												 state->options.minimumSize != options->minimumSize || state->options.characterMinimumSize != options->characterMinimumSize ||
												 state->options.clothingMinimumSize != options->clothingMinimumSize || state->options.excludedPaths != options->excludedPaths || state->options.retryOnHeadroom != options->retryOnHeadroom ||
												 state->options.urgentRestores != options->urgentRestores || state->options.adaptiveRestoreHold != options->adaptiveRestoreHold);
	if (coverageChanged || state->modes != nextModes || state->enabled != active || state->maximumDrop != maximumDrop || residencyChanged)
		++state->epoch;
	if (options && state->options.reserveMiB != options->reserveMiB)
		state->pressure = {};
	if (options) {
		if (state->options.ramCacheMiB != options->ramCacheMiB)
			state->reader.SetCacheLimit(options->ramCacheMiB * Policy::MiB);
		state->options = *options;
	}
	if (coverageChanged) {
		state->categories = *categories;
		state->InvalidateInventory(GetTickCount64());
	}
	state->modes = nextModes;
	state->requestedEnabled = enabled;
	state->enabled = active;
	if (!active)
		state->UpdatePressureDiagnostics(GetTickCount64());
	state->maximumDrop = maximumDrop;
	StreamingTextures::LoadHooks::Configure(active, state->modes, state->options, state->categories, state->maximumDrop);
	state->UpdateConfigurationDetail();
}
#ifdef DEVBENCH_BRIDGE_ENABLED
void TextureStreaming::SetDebugForceStreaming(bool enabled)
{
	std::scoped_lock lock(state->mutex);
	if (enabled && !state->enabled)
		throw std::invalid_argument("Enable Texture Streaming before forcing reductions");
	if (state->modes.continuous == enabled)
		return;
	state->modes.continuous = enabled;
	state->enabled = state->requestedEnabled && !state->externalStreamingConflict && state->inventoryFailure.empty();
	StreamingTextures::LoadHooks::Configure(state->enabled, state->modes, state->options, state->categories, state->maximumDrop);
	++state->epoch;
	state->UpdateConfigurationDetail();
}
#endif
void TextureStreaming::LoadSettings(nlohmann::json& object)
{
	try {
		RestorePerformanceToggleState(object);
	} catch (const std::exception& error) {
		logger::warn("[TextureStreaming] Invalid saved settings retained previous configuration: {}", error.what());
	}
}
void TextureStreaming::SaveSettings(nlohmann::json& object)
{
	object = CapturePerformanceCostMeasurementState();
}
void TextureStreaming::RestoreDefaultSettings()
{
	Configure(StreamingTextures::DefaultEnabled, 2, StreamingTextures::Categories{}, StreamingTextures::Modes{}, StreamingTextures::Options{});
	MenuUI::FeaturePresets::Apply(*this, "Automatic");
}
nlohmann::json TextureStreaming::GetStatus() const
{
	std::scoped_lock lock(state->mutex);
	std::uint64_t full = 0, resident = 0, protectedCount = 0, reduced = 0, desiredShrinks = 0, desiredRestores = 0;
	for (const auto& [id, record] : state->records) {
		full += record.bytes[0];
		resident += record.bytes[record.drop];
		protectedCount += record.protectedConsumer;
		reduced += record.drop != 0;
		desiredShrinks += record.desired > record.drop;
		desiredRestores += record.desired < record.drop;
	}
	const auto& memory = state->memory;
	const auto unavailableReason = state->externalStreamingConflict ? streamingConflictWarning :
	                               !state->inventoryFailure.empty() ? state->inventoryFailure :
	                                                                  failedLoadedMessage;
	nlohmann::json result = { { "enabled", state->enabled }, { "requestedEnabled", state->requestedEnabled }, { "maximumMipDrop", state->maximumDrop },
		{ "externalStreamingConflict", state->externalStreamingConflict }, { "unavailableReason", unavailableReason },
		{ "modes", StreamingTextures::SerializeModes(state->modes) },
		{ "options", StreamingTextures::SerializeOptions(state->options) }, { "rememberedSizes", StreamingTextures::LoadHooks::Status() },
		{ "categories", StreamingTextures::SerializeCategories(state->categories) }, { "originHookReady", originHookReady.load() },
		{ "conserving", state->pressure.conserving }, { "records", state->records.size() }, { "protectedRecords", protectedCount },
		{ "reducedTextures", reduced }, { "fullLogicalBytes", full }, { "residentLogicalBytes", resident },
		{ "logicalBytesRemoved", full - resident }, { "physicalBytesReclaimed", nullptr },
		{ "shrinks", state->shrinks }, { "restores", state->restores }, { "failures", state->failures },
		{ "cancelled", state->cancelled }, { "admissionDeferrals", state->admissionDeferrals },
		{ "diagnostics", DiagnosticStatus(state->diagnostics) },
		{ "demand", { { "eyeCount", state->demand.eyeCount }, { "sourceFrame", state->demand.frame },
						{ "sampledAtMs", state->demand.sampledAtMs }, { "mipBias", state->demand.mipBias } } },
		{ "previewActive", state->previewActive }, { "maximumPayloadMiB", Policy::MaximumPayloadBytes / Policy::MiB },
		{ "inventory", { { "scan", state->scan }, { "completeScan", state->completeScan }, { "frontierNodes", state->frontier.size() },
						   { "desiredShrinks", desiredShrinks }, { "desiredRestores", desiredRestores } } },
		{ "pressureEpisode", { { "active", state->pressureEpisode.active }, { "startedAtMs", state->pressureEpisode.startedAtMs },
								 { "summaryReported", state->pressureEpisode.summaryReported },
								 { "committedShrinks", state->pressureEpisode.active ? nlohmann::json(state->shrinks - state->pressureEpisode.initialShrinks) : nlohmann::json(nullptr) },
								 { "committedRestores", state->pressureEpisode.active ? nlohmann::json(state->restores - state->pressureEpisode.initialRestores) : nlohmann::json(nullptr) },
								 { "observations", state->pressureEpisode.active ? DiagnosticStatus(state->diagnostics, state->pressureEpisode.initial) : nlohmann::json(nullptr) } } },
		{ "reading", state->reading }, { "transactionActive", state->transaction.has_value() || state->HasRetirements() },
		{ "retirementCount", std::ranges::count_if(state->retirements, [](const auto& pending) { return pending.has_value(); }) },
		{ "retirementLimit", StreamingTextures::MaximumPendingRetirements },
		{ "uploadCount", std::ranges::count_if(state->uploads, [](const auto& pending) { return pending.has_value(); }) },
		{ "uploadLimit", StreamingTextures::MaximumPendingUploads }, { "paused", state->paused && (state->enabled || !state->records.empty() || state->reading || state->transaction.has_value() || state->HasRetirements()) }, { "detail", state->detail },
		{ "memory", { { "valid", memory.Fresh(GetTickCount64()) }, { "budgetBytes", memory.local.Budget },
						{ "usageBytes", memory.local.CurrentUsage }, { "pendingBytes", memory.pendingBytes }, { "recoveryDemandBytes", memory.recoveryDemandBytes }, { "priorityWork", memory.priorityWork },
						{ "sampledAtMs", memory.sampledAtMs }, { "deviceGeneration", memory.generation }, { "sampleSequence", memory.sequence },
						{ "adapterLuidLow", memory.adapter.LowPart }, { "adapterLuidHigh", memory.adapter.HighPart } } } };
#ifdef DEVBENCH_BRIDGE_ENABLED
	const auto demandCache = state->materialDemand.GetSnapshot();
	result["materialDemandCache"] = { { "hits", demandCache.hits }, { "computations", demandCache.computations } };
	const auto simulation = Memory::Get().GetStreamingPressure();
	const auto now = GetTickCount64();
	const bool simulationActive = simulation.Active(now, simulation.generation);
	result["pressureSimulation"] = { { "active", simulationActive }, { "headroomMiB", simulation.headroomMiB },
		{ "budgetBytes", simulation.budgetBytes }, { "startedAtMs", simulation.startedAtMs }, { "expiresAtMs", simulation.expiresAtMs },
		{ "remainingMilliseconds", simulationActive ? simulation.expiresAtMs - now : 0 }, { "deviceGeneration", simulation.generation } };
	result["memory"]["physicalBudgetBytes"] = memory.physicalBudgetBytes;
	result["memory"]["pressureSimulated"] = memory.pressureSimulated;
	const auto cache = state->reader.CacheStatus();
	result["transfers"] = { { "gpuCopyShrinks", state->gpuCopyShrinks }, { "cachedRestores", state->cachedRestores }, { "ddsRestores", state->ddsRestores },
		{ "sourceHeaderReads", state->sourceHeaderReads }, { "sourcePayloadReads", state->sourcePayloadReads }, { "sourceBytesRead", state->sourceBytesRead } };
	result["restorationCache"] = { { "limitBytes", cache.limitBytes }, { "bytes", cache.bytes }, { "entries", cache.entries }, { "generation", cache.generation },
		{ "hits", cache.hits }, { "misses", cache.misses }, { "evictions", cache.evictions }, { "storeFailures", cache.storeFailures } };
	result["debugForceStreaming"] = state->modes.continuous;
	result["materialDiagnostics"] = MaterialDiagnosticStatus(state->materialDiagnostics);
	const auto& terrain = state->terrainReduction;
	std::uint64_t terrainRecords = 0, terrainReduced = 0, terrainDesiredShrinks = 0;
	for (const auto& [id, record] : state->records)
		if (record.terrainConsumer) {
			++terrainRecords;
			terrainReduced += record.drop != 0;
			terrainDesiredShrinks += record.desired > record.drop;
		}
	result["terrainDiagnostics"] = {
		{ "records", terrainRecords }, { "reducedTextures", terrainReduced }, { "desiredShrinks", terrainDesiredShrinks },
		{ "inventory", DiagnosticStatus(state->terrainInventoryDiagnostics) },
		{ "exclusionSamples", DiagnosticSampleStatus(state->terrainExclusions, Diagnostics::exclusionNames) },
		{ "blockedSamples", DiagnosticSampleStatus(state->terrainBlocks, Diagnostics::blockNames) },
		{ "textures", TextureDiagnosticStatus(state->terrainTextureDiagnostics) },
		{ "demand", DemandDiagnosticStatus(state->terrainDemandDiagnostics) },
		{ "committedShrinks", state->terrainShrinks }, { "committedRestores", state->terrainRestores },
		{ "retiredReductions", state->terrainRetiredReductions }, { "retiredLogicalReductionBytes", state->terrainRetiredLogicalBytes },
		{ "materials", MaterialDiagnosticStatus(state->terrainMaterialDiagnostics) },
		{ "lastReduction", !state->terrainShrinks ? nlohmann::json(nullptr) : nlohmann::json{ { "texturePath", terrain.path.data() }, { "resourceSerial", terrain.serial }, { "requiredCategories", terrain.requiredCategories }, { "fullWidth", terrain.fullWidth }, { "fullHeight", terrain.fullHeight }, { "width", terrain.width }, { "height", terrain.height }, { "previousDrop", terrain.previousDrop }, { "drop", terrain.drop } } }
	};
	result["textureDiagnostics"] = TextureDiagnosticStatus(state->textureDiagnostics);
	result["demandDiagnostics"] = DemandDiagnosticStatus(state->demandDiagnostics);
#endif
	result["distanceReductionRequested"] = state->ReductionRequested();
	result["reductionRequested"] = state->enabled && (state->ReductionRequested() || state->options.maximumSize != 0);
	return result;
}
Feature::SettingsHeaderStatus TextureStreaming::GetSettingsHeaderStatus() const
{
	std::scoped_lock lock(state->mutex);
	if (state->externalStreamingConflict)
		return { "Conflict", true, streamingConflictWarning };
	if (!state->inventoryFailure.empty())
		return { "Suspended", true, state->inventoryFailure };
	if (!originHookReady.load())
		return { "Unavailable", true, "Texture source tracking could not start. Restart the game to try again." };
	return state->requestedEnabled ? SettingsHeaderStatus{} : SettingsHeaderStatus{ "Off", true, "Texture streaming is turned off. Use Enabled to allow texture reductions; full detail returns as memory allows." };
}

void TextureStreaming::DrawSettingsEnabledControl()
{
	bool enabled;
	std::uint32_t maximum;
	bool conflict;
	bool inventorySuspended;
	{
		std::scoped_lock lock(state->mutex);
		enabled = state->requestedEnabled;
		maximum = state->maximumDrop;
		conflict = state->externalStreamingConflict;
		inventorySuspended = !state->inventoryFailure.empty();
	}
	const auto disabled = Util::DisableGuard(conflict || inventorySuspended || !originHookReady.load());
	if (Util::Widgets::Checkbox("Enabled", &enabled))
		Configure(enabled, maximum);
	Util::AddTooltip("Reduce texture detail to save graphics memory, using the controls below. Turning this off restores full detail as memory allows.", ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_AllowWhenDisabled);
}

bool TextureStreaming::IsPerformanceCostMeasurementEnabled() const
{
	std::scoped_lock lock(state->mutex);
	return state->requestedEnabled;
}

void TextureStreaming::SetPerformanceCostMeasurementEnabled(bool value)
{
	std::uint32_t maximum;
	{
		std::scoped_lock lock(state->mutex);
		maximum = state->maximumDrop;
	}
	Configure(value, maximum);
}

const char* TextureStreaming::GetPresetConflictReason() const
{
	std::scoped_lock lock(state->mutex);
	return state->externalStreamingConflict ? streamingConflictWarning : nullptr;
}

const char* TextureStreaming::GetPerformanceToggleBlockReason() const
{
	std::scoped_lock lock(state->mutex);
	if (state->externalStreamingConflict)
		return streamingConflictWarning;
	return !state->inventoryFailure.empty() || !originHookReady.load() ?
	           "Texture Streaming is unavailable; check its feature page for the hook or inventory issue." :
	           nullptr;
}
static void DrawTextureCoverageControls(StreamingTextures::Options& options)
{
	const auto& sizes = Policy::MinimumSizeChoices;
	constexpr auto labels =
		"Same as main minimum\0"
		"256\0"
		"512\0"
		"1K\0"
		"2K\0"
		"4K\0";
	const auto selection = [&](std::uint32_t minimum) {
		return minimum ? static_cast<int>(std::find(sizes.begin(), sizes.end(), minimum) - sizes.begin()) + 1 : 0;
	};
	const auto sizeFor = [&](int index) { return index > 0 && index <= static_cast<int>(sizes.size()) ? sizes[index - 1] : 0u; };
	int characterMinimum = selection(options.characterMinimumSize);
	if (Util::Widgets::Combo("Character minimum distance size", &characterMinimum, labels))
		options.characterMinimumSize = sizeFor(characterMinimum);
	Util::AddTooltip("Distance minimum for NPC body, face and hair textures, measured on the longest side. Same as main minimum follows Minimum distance size above. Requires Characters. Maximum size takes priority.");
	int clothingMinimum = selection(options.clothingMinimumSize);
	if (Util::Widgets::Combo("Clothing and armor minimum distance size", &clothingMinimum, labels))
		options.clothingMinimumSize = sizeFor(clothingMinimum);
	Util::AddTooltip("Distance minimum for NPC clothing and armor textures, measured on the longest side. Same as main minimum follows Minimum distance size above. Requires Clothing and armor. Maximum size takes priority.");

	static std::array<char, StreamingTextures::PathExclusions::MaximumTextLength + 1> draft{};
	static StreamingTextures::PathExclusions applied;
	static std::string error;
	const auto syncDraft = [&] {
		std::size_t offset = 0;
		for (const auto& path : options.excludedPaths.Paths()) {
			std::copy(path.begin(), path.end(), draft.begin() + offset);
			offset += path.size();
			draft[offset++] = '\n';
		}
		draft[offset] = '\0';
		applied = options.excludedPaths;
		error.clear();
	};
	if (applied != options.excludedPaths)
		syncDraft();
	Util::Widgets::InputTextMultiline("Texture exclusions", draft.data(), draft.size(), ImVec2(-1, ImGui::GetTextLineHeightWithSpacing() * 5));
	Util::AddTooltip("Keep matching textures at full detail. Enter one part of a texture path per line, such as armor/my_pack. Case and slash direction do not matter; wildcards are unsupported. Click Apply texture exclusions to use the list.");
	if (ImGui::Button("Apply texture exclusions")) {
		try {
			options.excludedPaths = StreamingTextures::PathExclusions::FromText(draft.data());
			syncDraft();
		} catch (const std::invalid_argument& failure) {
			error = failure.what();
		}
	}
	Util::AddTooltip("Use this list now. Clear the box and apply to remove custom exclusions. Restoring detail waits for enough VRAM; save settings to keep the list next session.");
	if (!error.empty())
		Util::Text::WrappedWarning("%s", error.c_str());
}

json TextureStreaming::CapturePerformanceCostMeasurementState() const
{
	std::scoped_lock lock(state->mutex);
	return { { "Enabled", state->requestedEnabled }, { "Modes", StreamingTextures::SerializeModes(state->modes) },
		{ "MaximumMipDrop", state->maximumDrop }, { "Categories", StreamingTextures::SerializeCategories(state->categories) },
		{ "Options", StreamingTextures::SerializeOptions(state->options) } };
}
void TextureStreaming::RestorePerformanceToggleState(const json& settings)
{
	const auto maximum = StreamingTextures::ParseMaximumMipDrop(settings.value("MaximumMipDrop", json(2)));
	const auto modes = settings.contains("Modes") ? StreamingTextures::ParseModes(settings.at("Modes")) : StreamingTextures::Modes{};
	Configure(settings.value("Enabled", StreamingTextures::DefaultEnabled), maximum,
		settings.contains("Categories") ? StreamingTextures::ParseCategories(settings.at("Categories"), true) : StreamingTextures::Categories{}, modes,
		settings.contains("Options") ? StreamingTextures::ParseOptions(settings.at("Options")) : StreamingTextures::Options{});
}
std::vector<std::string> TextureStreaming::GetPerformancePresetNames() const
{
	return { "Performance", "Balanced", "Quality" };
}
std::string TextureStreaming::GetPerformancePresetName() const
{
	const auto hardware = PerformancePresets::Hardware();
	std::scoped_lock lock(state->mutex);
	for (const auto name : Util::Hardware::TierNames) {
		const auto preset = StreamingTextures::MakePreset(name, *hardware, state->options);
		if (state->options == preset.options && state->categories == preset.categories &&
			state->modes == preset.modes && state->maximumDrop == preset.maximumDrop)
			return std::string(name);
	}
	return {};
}
bool TextureStreaming::ApplyPerformancePreset(std::string_view name)
{
	if (std::ranges::find(Util::Hardware::TierNames, name) == Util::Hardware::TierNames.end())
		return false;
	const auto hardware = PerformancePresets::Hardware();
	std::scoped_lock lock(state->mutex);
	const auto preset = StreamingTextures::MakePreset(name, *hardware, state->options);
	ConfigureLocked(state->requestedEnabled, preset.maximumDrop, preset.categories, preset.modes, preset.options);
	return true;
}
void TextureStreaming::DrawSettings()
{
	MenuUI::SettingsPage page("TextureStreaming", {});
	if (!page.Is("overview"))
		return;
	MenuUI::FeaturePresets::Draw(*this, "TextureStreamingPresets", [](std::string_view name) -> std::string_view {
		return name == "Performance" ? "Always stream all supported categories. Distance minimums: 512 for world textures, 1K for characters and clothing. Resets Maximum size to Unlimited." :
		       name == "Balanced"    ? "Always stream with a 512 world minimum and 1K clothing minimum. Protects characters and parallax surfaces. Resets Maximum size to Unlimited." :
		                               "Stream only under memory pressure with a 1K distance minimum. Protects characters, clothing, parallax and terrain detail maps. Resets Maximum size to Unlimited.";
	});
	bool enabled, conflict;
	StreamingTextures::Modes modes;
	int maximum;
	StreamingTextures::Options options;
	StreamingTextures::Categories categories;
	std::string detail;
	std::string inventoryFailure;
	std::uint64_t reduced, logicalBytesRemoved = 0;
	{
		std::scoped_lock lock(state->mutex);
		enabled = state->requestedEnabled;
		conflict = state->externalStreamingConflict;
		modes = state->modes;
		maximum = state->maximumDrop;
		options = state->options;
		categories = state->categories;
		detail = state->detail;
		inventoryFailure = state->inventoryFailure;
		reduced = state->reducedRecords.size();
		for (const auto id : state->reducedRecords)
			if (auto entry = state->records.find(id); entry != state->records.end()) {
				const auto& record = entry->second;
				logicalBytesRemoved += record.bytes[0] - record.bytes[record.drop];
			}
	}
	const bool available = originHookReady.load() && !conflict && inventoryFailure.empty();
	{
		const auto settingsAvailabilityGuard = Util::DisableGuard(!available || !enabled);
		MenuUI::SectionPanelScope nestedSectionPanels;
		MenuUI::SectionHeading("Texture detail");
		const auto previousModes = modes;
		const auto previousOptions = options;
		const auto previousMaximum = maximum;
		Util::Widgets::Checkbox("On pressure", &modes.onPressure);
		Util::AddTooltip("Reduce distant detail when free VRAM falls below Keep free. Detail returns as memory recovers, unless Always stream is also enabled.");
		ImGui::Spacing();
		Util::Widgets::Checkbox("Always stream", &modes.continuous);
		Util::AddTooltip("Reduce distant texture detail even when VRAM is plentiful. Nearby textures regain detail as memory allows, within Maximum size.");
		ImGui::Spacing();
		int reserveSteps = options.reserveMiB / Util::TextureMemoryPolicy::ReserveStepMiB;
		const auto reserveLabel = std::format("{} MiB", options.reserveMiB);
		if (Util::Widgets::SliderInt("Keep free", &reserveSteps, 1, Util::TextureMemoryPolicy::MaximumReserveMiB / Util::TextureMemoryPolicy::ReserveStepMiB,
				reserveLabel.c_str(), ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput))
			options.reserveMiB = std::clamp(reserveSteps, 1, static_cast<int>(Util::TextureMemoryPolicy::MaximumReserveMiB / Util::TextureMemoryPolicy::ReserveStepMiB)) * Util::TextureMemoryPolicy::ReserveStepMiB;
		Util::AddTooltip("Preferred free VRAM reserve. Higher values start pressure streaming sooner and leave less room to restore detail. Urgent detail reserve allowance can use part of it.");
		Util::Widgets::Checkbox("Remember sizes", &options.rememberedSizes);
		Util::AddTooltip("Load known textures at their remembered reduced size to reduce loading work while streaming is active. Characters, clothing and movable objects load at full detail first. Off still allows Maximum size.");
		Util::Widgets::Checkbox("Retry restores when memory frees", &options.retryOnHeadroom);
		Util::AddTooltip("Restore needed detail sooner when enough VRAM becomes available, instead of waiting for the next timed retry.");
		Util::Widgets::Checkbox("Urgent detail reserve allowance", &options.urgentRestores);
		Util::AddTooltip("Let urgently needed detail use up to 256 MiB of Keep free, while retaining at least 256 MiB. Can reduce visible blur when VRAM is tight.");
		Util::Widgets::Checkbox("Adaptive restored detail hold", &options.adaptiveRestoreHold);
		Util::AddTooltip("Keep recently restored detail for up to 30 seconds to avoid repeated reductions and reloads. The delay shortens as VRAM fills. Maximum size still applies.");
		int cacheMiB = static_cast<int>(options.ramCacheMiB);
		if (Util::Widgets::SliderInt("Restoration RAM cache", &cacheMiB, 0, Policy::MaximumRestorationCacheMiB, "%d MiB", ImGuiSliderFlags_AlwaysClamp))
			options.ramCacheMiB = std::clamp(cacheMiB, 0, static_cast<int>(Policy::MaximumRestorationCacheMiB));
		Util::AddTooltip("Keep restored texture data in system RAM for faster reuse. Higher values use more RAM; 0 disables this cache. The cache clears when system RAM is low.");
		int reducedLimit = static_cast<int>(options.maximumReducedTextures);
		if (Util::Widgets::SliderInt("Reduced texture admission limit", &reducedLimit, Policy::MinimumReducedTextures, Policy::MaximumReducedTextures, reducedLimit ? "%d" : "Automatic", ImGuiSliderFlags_AlwaysClamp))
			options.maximumReducedTextures = std::clamp(reducedLimit, static_cast<int>(Policy::MinimumReducedTextures), static_cast<int>(Policy::MaximumReducedTextures));
		Util::AddTooltip("Automatic uses bounded tracking memory and frame work without a separate texture-count limit. A number caps new reductions. Lowering it keeps existing reductions; remembered-size loads may exceed it.");
		const auto& minimumSizes = Policy::MinimumSizeChoices;
		int selectedMinimum = static_cast<int>(std::find(minimumSizes.begin(), minimumSizes.end(), options.minimumSize) - minimumSizes.begin());
		if (Util::Widgets::Combo("Minimum distance size", &selectedMinimum,
				"256\0"
				"512\0"
				"1K\0"
				"2K\0"
				"4K\0"))
			options.minimumSize = minimumSizes[selectedMinimum];
		Util::AddTooltip("Minimum longest-side size for distant textures. Higher values preserve detail but save less VRAM. Nearby detail restores as memory allows. Character and clothing controls can override this; shared textures keep the larger minimum. Maximum size takes priority.");
		const auto& sizes = Policy::MaximumSizeChoices;
		int selectedSize = static_cast<int>(std::find(sizes.begin(), sizes.end(), options.maximumSize) - sizes.begin());
		if (Util::Widgets::Combo("Maximum size", &selectedSize,
				"Unlimited\0"
				"256\0"
				"512\0"
				"1K\0"
				"2K\0"
				"4K\0"
				"8K\0"))
			options.maximumSize = sizes[selectedSize];
		Util::AddTooltip("Unlimited allows original detail up close while distance streaming still works. Fixed values cap the longest side of eligible textures even nearby and override distance minimums. Some compressed textures may remain larger. Built-in streaming presets reset this to Unlimited.");
		Util::Widgets::SliderInt("Maximum mip levels removed", &maximum, 1, Policy::MaximumDrop, "%d", ImGuiSliderFlags_AlwaysClamp);
		maximum = std::clamp(maximum, 1, static_cast<int>(Policy::MaximumDrop));
		Util::AddTooltip("Remove up to this many mip levels as textures become distant. Each level halves texture width and height. Actual reduction follows visible detail needs and distance minimums; Maximum size can reduce further.");
		if (modes != previousModes || options != previousOptions || maximum != previousMaximum)
			Configure(enabled, maximum, std::nullopt, modes, options);
	}
	{
		const auto settingsAvailabilityGuard = Util::DisableGuard(!available || !enabled);
		MenuUI::SectionPanelScope nestedSectionPanels;
		MenuUI::SectionHeading("Coverage", "Choose which additional texture types may lose detail. Protected textures remain at full quality.");
		const auto previous = categories;
		const auto previousOptions = options;
		const std::array choices{
			MenuUI::ToggleChoice{ "Landscape", &categories.landscapeStatics, "Allows reduced texture detail on static objects using landscape textures. Off keeps those objects at full texture detail." },
			MenuUI::ToggleChoice{ "Cutouts", &categories.alphaTestedStatics, "Allows reduced detail on static cutout surfaces such as fences. Fine edges may soften. Off protects their full detail." },
			MenuUI::ToggleChoice{ "Emissive", &categories.emissiveStatics, "Allows reduced surface detail on glowing static objects. The Glow maps switch controls glow detail. Off protects all of their textures." },
			MenuUI::ToggleChoice{ "Terrain", &categories.terrain, "Allow distant ground textures to lose detail. Nearby ground keeps the detail it needs. Terrain with depth effects also requires Parallax." },
			MenuUI::ToggleChoice{ "Movable and animated objects", &categories.worldObjects, "Allow supported doors, furniture, containers, clutter and animated world objects to lose distant detail. Uses current ownership and bounds. Off restores their full detail; NPC settings stay separate." },
			MenuUI::ToggleChoice{ "Characters (body, face, hair)", &categories.characters, "Allow supported NPC body, face and hair textures to lose distant detail. Player, preview and generated face textures stay protected. Off keeps full detail." },
			MenuUI::ToggleChoice{ "Clothing and armor", &categories.clothing, "Allow distant NPC clothing and armor textures to lose detail. Player equipment and inventory previews stay protected. Off keeps full detail." },
			MenuUI::ToggleChoice{ "Parallax", &categories.parallax, "Allow textures on surfaces with depth effects to lose detail. The Height maps switch controls depth-map detail. Ground textures also require Terrain. Off keeps full detail." },
			MenuUI::ToggleChoice{ "Height maps", &categories.heightMaps, "Reduce distant parallax and displacement-map detail. Surface and terrain coverage switches still apply; off keeps these maps full size." },
			MenuUI::ToggleChoice{ "Material property maps", &categories.materialProperties, "Reduce distant PBR roughness, metalness, occlusion and reflectance-map detail. Off keeps these maps full size." },
			MenuUI::ToggleChoice{ "Glow maps", &categories.glowMaps, "Reduce distant glow and emissive-map detail. Static glowing surfaces also require Emissive; off keeps their glow maps full size." },
			MenuUI::ToggleChoice{ "Reflection masks", &categories.reflectionMasks, "Reduce distant 2D reflection and complex-material masks. Cubemaps stay protected; off keeps these masks full size." },
			MenuUI::ToggleChoice{ "Lighting maps", &categories.lightingMaps, "Reduce distant rim, soft-lighting, specular and backlighting-map detail. Off keeps these maps full size." },
			MenuUI::ToggleChoice{ "Layer and PBR feature maps", &categories.layerMaps, "Reduce distant multilayer, coat, fuzz and subsurface feature-map detail. Off keeps these maps full size." },
			MenuUI::ToggleChoice{ "Character detail maps", &categories.characterDetailMaps, "Reduce eligible file-backed face tint, detail and subsurface maps. Requires Characters; player and generated textures stay protected." },
			MenuUI::ToggleChoice{ "Terrain detail maps", &categories.terrainDetailMaps, "Reduce distant terrain overlay and noise-map detail. Requires Terrain; height and PBR property maps use their own switches." },
		};
		for (const auto& choice : choices) {
			Util::Widgets::Checkbox(choice.label, choice.value);
			Util::AddTooltip(choice.tooltip, ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_AllowWhenDisabled);
			ImGui::Spacing();
		}
		DrawTextureCoverageControls(options);
		if (categories != previous || options != previousOptions)
			Configure(enabled, maximum, categories, std::nullopt, options);
	}
	MenuUI::SectionPanelScope sectionPanels;
	MenuUI::SectionHeading("Status");
	MenuUI::DetailNote(detail.c_str());
	MenuUI::DetailText(std::format("Reduced textures: {}", reduced).c_str());
	Util::AddTooltip("Number of textures currently stored at reduced detail.");
	MenuUI::DetailText(std::format("Capacity removed: {:.1f} MiB", static_cast<double>(logicalBytesRemoved) / Policy::MiB).c_str());
	Util::AddTooltip("Texture data removed from GPU resources. Actual VRAM savings may differ.");
}
