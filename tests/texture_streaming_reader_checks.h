#pragma once

#include "Features/TextureStreaming/RestorationCache.h"
#include <array>
#include <atomic>
#include <condition_variable>
#include <optional>
#include <stop_token>
#include <utility>

namespace StreamingReaderFixture
{
	using Memory = Util::GpuMemoryBudget;
	using Microsoft::WRL::ComPtr;
	namespace Policy = TextureStreamingPolicy;
	std::vector<std::uint8_t> file;
	std::uint64_t bytesRead = 0, backwardSeeks = 0;
	std::atomic_uint64_t physical{ 4 * Policy::RestorationCacheBytes }, commit{ 4 * Policy::RestorationCacheBytes };
	bool available = true, completeRead = true, memoryAvailable = true, allowSeek = true, failPayloadRead = false, changeOnFailedSeek = false;
	std::stop_source* cancelAfterRead = nullptr;
	std::uint64_t cancelAtBytes = 0;
	BOOL FixtureMemoryStatusEx(MEMORYSTATUSEX* value)
	{
		value->ullAvailPhys = physical;
		value->ullAvailPageFile = commit;
		return memoryAvailable;
	}
	namespace RE
	{
		struct BSResourceNiBinaryStream
		{
			struct Size
			{
				std::uint64_t totalSize;
			};
			std::unique_ptr<Size> stream;
			std::size_t position = 0;
			explicit BSResourceNiBinaryStream(const std::string&)
			{
				if (available)
					stream = std::make_unique<Size>(Size{ file.size() });
			}
			bool good() const { return stream != nullptr; }
			std::uint32_t tell() const { return static_cast<std::uint32_t>(position); }
			void seek(std::int32_t offset)
			{
				if (offset < 0) {
					++backwardSeeks;
					return;
				}
				const auto next = static_cast<std::int64_t>(position) + offset;
				if (!allowSeek && changeOnFailedSeek) {
					file[32] ^= 1;
					changeOnFailedSeek = false;
				}
				if (allowSeek && next >= 0 && static_cast<std::uint64_t>(next) <= file.size())
					position = static_cast<std::size_t>(next);
			}
			bool read(void* output, std::size_t size)
			{
				if (!completeRead || (failPayloadRead && position >= 148) || position > file.size() || size > file.size() - position)
					return false;
				std::memcpy(output, file.data() + position, size);
				position += size;
				bytesRead += size;
				if (cancelAfterRead && bytesRead >= cancelAtBytes)
					cancelAfterRead->request_stop();
				return true;
			}
		};
	}
#define GlobalMemoryStatusEx FixtureMemoryStatusEx
#include "streaming_reader_under_test.h"
#undef GlobalMemoryStatusEx
	ReadRequest CloneRequest(const ReadRequest& request)
	{
		return { request.serial, request.epoch, request.path, request.full, request.drop, request.kind, request.cacheGeneration };
	}

	StreamingTextures::TexturePixels Pixels(DXGI_FORMAT format = DXGI_FORMAT_BC1_UNORM)
	{
		auto pixels = std::make_shared<DirectX::ScratchImage>();
		Check(pixels->Initialize2D(format, 1024, 1024, 1, 11));
		for (std::size_t mip = 0; mip < pixels->GetImageCount(); ++mip) {
			const auto& image = pixels->GetImages()[mip];
			for (std::size_t byte = 0; byte < image.slicePitch; ++byte) image.pixels[byte] = static_cast<std::uint8_t>(37 + mip * 17 + byte * 3);
		}
		return pixels;
	}
}

void CheckReadDiagnostics([[maybe_unused]] const StreamingReaderFixture::ReadResult& result, [[maybe_unused]] std::uint64_t bytes, [[maybe_unused]] bool cached)
{
#ifdef DEVBENCH_BRIDGE_ENABLED
	Require(result.sourceBytesRead == bytes && result.cacheHit == cached, "Reader diagnostics disagreed with completed reads");
#endif
}

void CheckStreamingReader(ID3D11Device* device)
{
	using namespace StreamingReaderFixture;
	using namespace StreamingTextures;
	const D3D11_TEXTURE2D_DESC full{ 1024, 1024, 11, 1, DXGI_FORMAT_BC1_UNORM, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
	const auto pixels = Pixels();
	DirectX::Blob blob;
	Check(DirectX::SaveToDDSMemory(pixels->GetImages(), pixels->GetImageCount(), pixels->GetMetadata(), DirectX::DDS_FLAGS_NONE, blob));
	const auto* begin = static_cast<const std::uint8_t*>(blob.GetBufferPointer());
	file.assign(begin, begin + blob.GetBufferSize());
	const auto original = file;
	RestorationCache cache;
	ReadRequest request{ 123, 77, "textures\\test.dds", full, 2, ReadKind::ValidateSource, cache.GetStatus().generation };
	auto result = ReadDDS(CloneRequest(request), cache);
	CheckReadDiagnostics(result, 148, false);
	Require(result.error.empty() && !result.image && bytesRead == 148,
		"A shrink read pixels instead of validating only the DDS header");
	request.kind = ReadKind::Restore;
	request.drop = 0;
	result = ReadDDS(CloneRequest(request), cache);
	CheckReadDiagnostics(result, file.size(), false);
	Require(result.error.empty() && result.image &&
				cache.GetStatus().bytes == pixels->GetPixelsSize(),
		"First restoration failed to populate bounded immutable pixels");
	const auto retained = result.image;
	const auto sourceHeaderHash = result.headerHash;
	const auto readsBeforeHit = bytesRead;
	available = false;
	result = ReadDDS(CloneRequest(request), cache);
	CheckReadDiagnostics(result, 0, true);
	Require(result.error.empty() && result.image == retained && bytesRead == readsBeforeHit,
		"A cache hit reopened the source or duplicated pixels");
	Require(result.headerHash == sourceHeaderHash && result.fileBytes == original.size(),
		"A cache hit lost its validated source fingerprint or file length");
	request.serial++;
	result = ReadDDS(CloneRequest(request), cache);
	Require(!result.error.empty() && !result.image, "A new resource serial reused stale restoration pixels");
	request.serial--;
	request.path = "textures\\different.dds";
	Require(!ReadDDS(CloneRequest(request), cache).error.empty(), "A different path reused stale restoration pixels");
	request.path = "textures\\test.dds";
	request.full.Format = DXGI_FORMAT_BC1_UNORM_SRGB;
	Require(!ReadDDS(CloneRequest(request), cache).error.empty(), "Different metadata reused stale restoration pixels");
	request.full = full;
	available = true;
	request.kind = ReadKind::ValidateSource;
	file.resize(148);
	result = ReadDDS(CloneRequest(request), cache);
	Require(!result.error.empty() && result.sourceRejected, "A truncated payload was admitted or scheduled for repeated retries");
	file = original;
	request.full.Width /= 2;
	result = ReadDDS(CloneRequest(request), cache);
	Require(!result.error.empty() && result.sourceRejected, "An incompatible DDS contract was admitted or scheduled for repeated retries");
	request.full = full;
	completeRead = false;
	result = ReadDDS(CloneRequest(request), cache);
	Require(!result.error.empty() && !result.sourceRejected, "A short source read was admitted or permanently rejected");
	completeRead = true;

	RestorationCache limited(2 * pixels->GetPixelsSize());
	const auto generation = limited.GetStatus().generation;
	Require(limited.Store(1, "a", full, pixels, generation) && limited.Store(2, "b", full, pixels, generation), "Cache rejected entries within its budget");
	const auto pinned = limited.Find(1, "a", full, generation);
	Require(pinned == pixels && limited.Store(3, "c", full, pixels, generation), "LRU insertion or promotion failed");
	Require(!limited.Find(2, "b", full, generation) && limited.Find(1, "a", full, generation) &&
				limited.GetStatus().bytes <= limited.GetStatus().limitBytes,
		"Cache evicted the wrong entry or exceeded its budget");
	limited.Clear();
	Require(pinned->GetPixels()[0] == 37 && !limited.GetStatus().bytes &&
				!limited.Store(4, "d", full, pixels, generation),
		"Eviction corrupted an active upload or stale work repopulated a cleared cache");
	const auto nextGeneration = limited.GetStatus().generation;
	Require(limited.Store(1, "a", full, pixels, nextGeneration), "Cache rejected its new generation");
	limited.Invalidate(1, generation);
	Require(limited.Find(1, "a", full, nextGeneration) == pixels, "Stale invalidation erased a newer generation's pixels");
	limited.Invalidate(1, nextGeneration);
	limited.Invalidate(1, nextGeneration);
	Require(!limited.GetStatus().bytes && !limited.GetStatus().entries && pinned->GetPixels()[0] == 37,
		"Targeted or repeated invalidation corrupted cache accounting or a pinned owner");
	RestorationCache tooSmall(pixels->GetPixelsSize() - 1);
	Require(!tooSmall.Store(1, "a", full, pixels, tooSmall.GetStatus().generation) && !tooSmall.GetStatus().bytes,
		"An oversized entry bypassed the cache limit");
	RestorationCache adjustable;
	adjustable.SetLimit(2048 * Policy::MiB);
	const auto adjustableGeneration = adjustable.GetStatus().generation;
	for (std::uint64_t id = 1; id <= 1100; ++id)
		Require(adjustable.Store(id, "capacity", full, pixels, adjustableGeneration), "Expanded cache rejected a valid entry");
	Require(adjustable.GetStatus().entries == 1100 && adjustable.GetStatus().bytes > Policy::RestorationCacheBytes,
		"Expanded cache retained a hidden 512 MiB or 1024-entry ceiling");
	const auto activePixels = adjustable.Find(1100, "capacity", full, adjustableGeneration);
	adjustable.SetLimit(pixels->GetPixelsSize());
	Require(adjustable.GetStatus().entries == 1 && adjustable.GetStatus().bytes == pixels->GetPixelsSize() &&
				adjustable.Find(1100, "capacity", full, adjustableGeneration) == activePixels,
		"Lowering cache capacity failed to trim the least recently used entries");
	adjustable.SetLimit(0);
	Require(!adjustable.GetStatus().bytes && !adjustable.GetStatus().entries && activePixels->GetPixels()[0] == 37 &&
				!adjustable.Store(1101, "capacity", full, pixels, adjustableGeneration),
		"Disabled cache retained entries, accepted an in-flight store or invalidated pinned pixels");
	adjustable.SetLimit(Policy::RestorationCacheBytes);
	Require(adjustable.Store(1102, "capacity", full, pixels, adjustableGeneration), "Re-enabling the cache failed");
	adjustable.SetLimit(UINT64_MAX);
	Require(adjustable.GetStatus().limitBytes == Policy::MaximumRestorationCacheMiB * Policy::MiB,
		"Cache capacity bypassed its allocation boundary");

	request.kind = ReadKind::Restore;
	physical = 0;
	result = ReadDDS(CloneRequest(request), cache);
	Require(result.error.empty() && result.image && !cache.GetStatus().bytes,
		"Low physical headroom did not release the optional cache and use bounded restoration");
	physical = 4 * Policy::RestorationCacheBytes;
	commit = 0;
	Require(!ReadDDS(CloneRequest(request), cache).error.empty(), "Restoration ignored insufficient commit headroom");
	commit = physical.load();
	memoryAvailable = false;
	Require(!ReadDDS(CloneRequest(request), cache).error.empty(), "Restoration allocated without known commit headroom");
	request.kind = ReadKind::ValidateSource;
	Require(ReadDDS(CloneRequest(request), cache).error.empty(), "An allocation-free source check required restoration memory");
	memoryAvailable = true;

	const auto formats = { DXGI_FORMAT_BC1_UNORM, DXGI_FORMAT_BC7_UNORM_SRGB, DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R16G16B16A16_FLOAT,
		DXGI_FORMAT_A8_UNORM, DXGI_FORMAT_R8G8_UNORM, DXGI_FORMAT_R16_FLOAT, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
		DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, DXGI_FORMAT_B8G8R8X8_UNORM, DXGI_FORMAT_B8G8R8X8_UNORM_SRGB,
		DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_R16G16B16A16_UNORM, DXGI_FORMAT_B5G6R5_UNORM, DXGI_FORMAT_B5G5R5A1_UNORM, DXGI_FORMAT_B4G4R4A4_UNORM };
	for (const auto format : formats) {
		const auto image = Pixels(format);
		Check(DirectX::SaveToDDSMemory(image->GetImages(), image->GetImageCount(), image->GetMetadata(), DirectX::DDS_FLAGS_NONE, blob));
		const auto* header = static_cast<const std::uint8_t*>(blob.GetBufferPointer());
		auto descriptor = full;
		descriptor.Format = format;
		Require(MatchesDDSHeader({ header, 148 }, blob.GetBufferSize(), descriptor), "A legacy or DX10 DDS header was rejected");
		Require(!MatchesDDSHeader({ header, 127 }, blob.GetBufferSize(), descriptor), "An incomplete DDS header was accepted");
	}
	for (const auto format : formats) {
		const auto source = Pixels(format);
		Check(DirectX::SaveToDDSMemory(source->GetImages(), source->GetImageCount(), source->GetMetadata(), DirectX::DDS_FLAGS_NONE, blob));
		const auto* data = static_cast<const std::uint8_t*>(blob.GetBufferPointer());
		file.assign(data, data + blob.GetBufferSize());
		if (format == DXGI_FORMAT_B8G8R8A8_UNORM) {
			std::uint32_t flags = 0;
			std::memcpy(&flags, file.data() + 8, sizeof(flags));
			flags = (flags & ~0x8u) | 0x80000u;
			const auto slicePitch = static_cast<std::uint32_t>(source->GetImage(0, 0, 0)->slicePitch);
			std::memcpy(file.data() + 8, &flags, sizeof(flags));
			std::memcpy(file.data() + 20, &slicePitch, sizeof(slicePitch));
		}
		const auto payloadOffset = file.size() - source->GetPixelsSize();
		Require(payloadOffset == 128 || payloadOffset == 148, "DDS fixture has an unexpected payload boundary");
		RestorationCache ranges;
		auto rangeRequest = CloneRequest(request);
		rangeRequest.kind = ReadKind::Restore;
		rangeRequest.full.Format = format;
		rangeRequest.cacheGeneration = ranges.GetStatus().generation;
		std::uint32_t previousMip = rangeRequest.full.MipLevels;
		TexturePixels firstTail;
		std::uint64_t firstHeaderHash = 0;
		for (const auto firstMip : { 5u, 4u, 3u, 2u, 1u, 0u }) {
			rangeRequest.drop = firstMip;
			const auto before = bytesRead;
			auto partial = ReadDDS(CloneRequest(rangeRequest), ranges);
			const auto expected = LogicalBytes(rangeRequest.full, firstMip) - LogicalBytes(rangeRequest.full, previousMip);
			const auto retainedPrefix = firstMip == 0 ? 148 - payloadOffset : 0;
			Require(partial.error.empty() && partial.image && partial.imageFirstMip == firstMip && bytesRead - before == 148 + expected - retainedPrefix,
				"A mip upgrade reread the cached suffix or omitted missing data");
			Require(partial.headerHash == HeaderHash(std::span(file.data(), 148)), "Range reading changed the shared source fingerprint");
			for (auto mip = firstMip; mip < rangeRequest.full.MipLevels; ++mip) {
				const auto* from = source->GetImage(mip, 0, 0);
				const auto* to = partial.image->GetImage(mip - firstMip, 0, 0);
				Require(from && to && from->slicePitch == to->slicePitch && std::memcmp(from->pixels, to->pixels, from->slicePitch) == 0,
					"Partial or upgraded DDS pixels differ from the original mip chain");
			}
			if (firstMip == 2) {
				firstTail = partial.image;
				firstHeaderHash = partial.headerHash;
			}
			available = false;
			const auto beforeHit = bytesRead;
			auto hit = ReadDDS(CloneRequest(rangeRequest), ranges);
			Require(hit.error.empty() && hit.image == partial.image && bytesRead == beforeHit, "A partial cache hit reopened its source");
			available = true;
			previousMip = firstMip;
		}
		Require(ranges.Store(rangeRequest.serial, rangeRequest.path, rangeRequest.full, firstTail, rangeRequest.cacheGeneration,
					2, firstHeaderHash, file.size()) &&
					ranges.GetStatus().bytes == LogicalBytes(rangeRequest.full, 0),
			"A smaller store discarded a cache entry's already restored higher mips");
		const std::span<const std::uint8_t> header(file.data(), 148);
		Require(!DDSRangeForMips(header, file.size(), rangeRequest.full, 2, 1) &&
					!DDSRangeForMips(header, file.size(), rangeRequest.full, 0, UINT32_MAX) &&
					!DDSRangeForMips(header, file.size() / 2, rangeRequest.full, 1, 2),
			"Invalid or truncated DDS mip ranges bypassed source validation");
		ranges.Clear();
		rangeRequest.cacheGeneration = ranges.GetStatus().generation;
		rangeRequest.drop = 2;
		allowSeek = false;
		auto rejected = ReadDDS(CloneRequest(rangeRequest), ranges);
		Require(rejected.error.empty() && rejected.image && ranges.GetStatus().entries == 1, "A non-seekable archive could not restore through sequential reading");
		Require(std::memcmp(rejected.image->GetPixels(), source->GetImage(2, 0, 0)->pixels, rejected.image->GetPixelsSize()) == 0, "Archive fallback changed mip bytes");
		ranges.Clear();
		rangeRequest.cacheGeneration = ranges.GetStatus().generation;
		allowSeek = true;
		failPayloadRead = true;
		rejected = ReadDDS(CloneRequest(rangeRequest), ranges);
		Require(!rejected.error.empty() && !rejected.image && !ranges.GetStatus().entries, "An incomplete payload populated the restoration cache");
		failPayloadRead = false;
		Require(ReadDDS(CloneRequest(rangeRequest), ranges).error.empty(), "A valid retry failed after a resource read error");
		ranges.Clear();
		rangeRequest.cacheGeneration = ranges.GetStatus().generation;
		rangeRequest.drop = 0;
		allowSeek = false;
		const auto beforeFull = bytesRead;
		auto fullRead = ReadDDS(CloneRequest(rangeRequest), ranges);
		Require(fullRead.error.empty() && fullRead.image && !fullRead.imageFirstMip &&
					bytesRead - beforeFull == file.size() && fullRead.image->GetPixelsSize() == source->GetPixelsSize() &&
					std::memcmp(fullRead.image->GetPixels(), source->GetPixels(), source->GetPixelsSize()) == 0,
			"A cold full-detail read required seeking, duplicated bytes or changed pixels");
		allowSeek = true;
		enum class SourceChange
		{
			Header,
			Size,
			InvalidHeader,
			None
		};
		for (const auto change : { SourceChange::Header, SourceChange::Size, SourceChange::InvalidHeader, SourceChange::None }) {
			ranges.Clear();
			rangeRequest.cacheGeneration = ranges.GetStatus().generation;
			file.assign(data, data + blob.GetBufferSize());
			rangeRequest.drop = 2;
			const auto tail = ReadDDS(CloneRequest(rangeRequest), ranges);
			Require(tail.error.empty() && tail.image && ranges.Store(rangeRequest.serial + 1, "unrelated", rangeRequest.full, tail.image, rangeRequest.cacheGeneration, 2, tail.headerHash, tail.fileBytes),
				"Source-change fixture failed to retain two independent tails");
			if (change == SourceChange::Header)
				file[32] ^= 1;
			else if (change == SourceChange::Size) {
				file.push_back(0);
				completeRead = false;
			} else if (change == SourceChange::InvalidHeader)
				file[0] ^= 1;
			failPayloadRead = true;
			rangeRequest.drop = 0;
			Require(!ReadDDS(CloneRequest(rangeRequest), ranges).error.empty(), "An incomplete or changed source upgrade unexpectedly succeeded");
			completeRead = true;
			failPayloadRead = false;
			available = false;
			rangeRequest.drop = 2;
			const auto retry = ReadDDS(CloneRequest(rangeRequest), ranges);
			Require(change == SourceChange::None ? retry.error.empty() && retry.image == tail.image : !retry.error.empty() && !retry.image,
				"A changed source retained stale pixels or a transient error discarded a valid tail");
			Require(ranges.GetStatus().entries == (change == SourceChange::None ? 2 : 1) &&
						ranges.FindPayload(rangeRequest.serial + 1, "unrelated", rangeRequest.full, rangeRequest.cacheGeneration, 2).image == tail.image &&
						tail.image->GetPixels()[0] == source->GetImage(2, 0, 0)->pixels[0],
				"Source invalidation removed an unrelated entry or corrupted pinned pixels");
			available = true;
		}
	}
	Require(!backwardSeeks, "DDS range reading attempted a backward resource seek");

	file = original;
	Reader reader;
	request.kind = ReadKind::Restore;
	reader.Start(CloneRequest(request));
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	std::optional<ReadResult> threaded;
	while (!(threaded = reader.Poll()) && std::chrono::steady_clock::now() < deadline)
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	Require(threaded && threaded->error.empty() && threaded->image && reader.CacheStatus().entries == 1,
		"The worker failed to publish a restoration or capture its cache generation");
	D3D11_SHADER_RESOURCE_VIEW_DESC view{};
	view.Format = full.Format;
	view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
	view.Texture2D.MipLevels = full.MipLevels;
	{
		RestorationCache retryCache;
		auto failedPreparation = CloneRequest(request);
		failedPreparation.drop = 2;
		failedPreparation.cacheGeneration = retryCache.GetStatus().generation;
		failedPreparation.device = device;
		failedPreparation.view = view;
		failedPreparation.view.Format = DXGI_FORMAT_BC7_UNORM;
		failedPreparation.preparationReservation = Memory::Get().Reserve(Memory::Owner::Streaming, device, LogicalBytes(full, 2));
		auto rejected = PrepareRequest(std::move(failedPreparation), retryCache);
		Require(!rejected.error.empty() && rejected.image && !rejected.preparedUpload.texture && retryCache.GetStatus().entries == 1,
			"Failed GPU preparation did not retain only its validated CPU payload");
		const auto retryPixels = rejected.image;
		rejected = {};
		auto retry = CloneRequest(request);
		retry.drop = 2;
		retry.cacheGeneration = retryCache.GetStatus().generation;
		retry.device = device;
		retry.view = view;
		retry.preparationReservation = Memory::Get().Reserve(Memory::Owner::Streaming, device, LogicalBytes(full, 2));
		available = false;
		const auto beforeRetry = bytesRead;
		auto recovered = PrepareRequest(std::move(retry), retryCache);
		Require(recovered.error.empty() && recovered.image == retryPixels && recovered.imageFirstMip == 2 && bytesRead == beforeRetry &&
					recovered.headerHash == sourceHeaderHash && recovered.fileBytes == original.size() &&
					recovered.preparedUpload.texture && recovered.preparedUpload.view && recovered.preparedUpload.fence &&
					recovered.preparedRetirement && !recovered.preparedUpload.submitted,
			"A cache retry after failed worker creation lost source identity, reread data or failed preparation");
		available = true;
	}
	Require(!Memory::Get().Sample(device).pendingBytes, "Failed preparation or its cache retry leaked a reservation");
	reader.ClearCache();
	auto activeReservation = Memory::Get().Reserve(Memory::Owner::Streaming, device, LogicalBytes(full, 0));
	auto preparation = CloneRequest(request);
	preparation.drop = 2;
	preparation.device = device;
	preparation.view = view;
	preparation.preparationReservation = Memory::Get().Reserve(Memory::Owner::Streaming, device, LogicalBytes(full, preparation.drop));
	reader.Start(std::move(preparation));
	bool duplicateRejected = false;
	try {
		reader.Start(CloneRequest(request));
	} catch (const std::logic_error&) {
		duplicateRejected = true;
	}
	Require(duplicateRejected, "A second look-ahead request replaced pending preparation");
	std::optional<ReadResult> prepared;
	const auto preparationDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while (!(prepared = reader.Poll()) && std::chrono::steady_clock::now() < preparationDeadline)
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	Require(prepared && prepared->error.empty() && prepared->image && prepared->preparedUpload.texture &&
				prepared->preparedUpload.view && prepared->preparedUpload.fence && prepared->preparedRetirement &&
				prepared->request.preparationReservation && prepared->imageFirstMip == 2 &&
				prepared->preparedUpload.desc.Width == (full.Width >> 2) && !prepared->preparedUpload.submitted,
		"Combined preparation failed to return pixels, private resources and their reservation together");
	Require(Memory::Get().Sample(device).pendingBytes == activeReservation.Bytes() + prepared->request.preparationReservation.Bytes(),
		"Overlapped preparation did not account for both live reservations");
	Require(!SupportsConcurrentCreation(nullptr), "A missing device allowed worker creation");
	prepared.reset();
	Require(Memory::Get().Sample(device).pendingBytes == activeReservation.Bytes(),
		"Discarding look-ahead preparation released another job's reservation");
	activeReservation.Reset();
	Require(!Memory::Get().Sample(device).pendingBytes, "Discarding unsubmitted preparation leaked its reservation");

	physical = 0;
	const auto idleDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
	while (reader.CacheStatus().bytes && std::chrono::steady_clock::now() < idleDeadline)
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	Require(!reader.CacheStatus().bytes, "Idle RAM cache did not release pixels under system memory pressure");
	physical = 4 * Policy::RestorationCacheBytes;
	reader.ClearCache();
	Require(!reader.CacheStatus().bytes && reader.CacheStatus().generation > threaded->request.cacheGeneration,
		"Device/cancellation cache clearing retained the worker generation");
}

void CheckDDSInterpretations()
{
	using namespace StreamingReaderFixture;
	using namespace StreamingTextures;
	for (const auto formats : { std::pair{ DXGI_FORMAT_BC1_UNORM, DXGI_FORMAT_BC1_TYPELESS },
			 std::pair{ DXGI_FORMAT_BC7_UNORM, DXGI_FORMAT_BC7_UNORM_SRGB },
			 std::pair{ DXGI_FORMAT_BC7_UNORM_SRGB, DXGI_FORMAT_BC7_TYPELESS },
			 std::pair{ DXGI_FORMAT_R8_UINT, DXGI_FORMAT_R8_TYPELESS },
			 std::pair{ DXGI_FORMAT_R16_SNORM, DXGI_FORMAT_R16_TYPELESS } }) {
		const auto original = Pixels(formats.first);
		DirectX::Blob blob;
		Check(DirectX::SaveToDDSMemory(original->GetImages(), original->GetImageCount(), original->GetMetadata(), DirectX::DDS_FLAGS_NONE, blob));
		const auto* data = static_cast<const std::uint8_t*>(blob.GetBufferPointer());
		file.assign(data, data + blob.GetBufferSize());
		const D3D11_TEXTURE2D_DESC full{ 1024, 1024, 11, 1, formats.second, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
		RestorationCache cache;
		ReadRequest request{ 999, 1, "textures\\test.dds", full, 2, ReadKind::ValidateSource, cache.GetStatus().generation };
		Require(ReadDDS(CloneRequest(request), cache).error.empty(), "Compatible DDS metadata was rejected before shrinking");
		request.kind = ReadKind::Restore;
		for (const auto drop : { 2u, 0u }) {
			request.drop = drop;
			const auto result = ReadDDS(CloneRequest(request), cache);
			Require(result.error.empty() && result.image && result.image->GetMetadata().format == formats.second,
				"DDS interpretation was not preserved during restore");
			for (auto mip = drop; mip < full.MipLevels; ++mip) {
				const auto* expected = original->GetImage(mip, 0, 0);
				const auto* actual = result.image->GetImage(mip - drop, 0, 0);
				Require(actual && actual->slicePitch == expected->slicePitch && std::memcmp(actual->pixels, expected->pixels, expected->slicePitch) == 0,
					"Compatible DDS restoration changed original pixel bytes");
			}
			available = false;
			Require(ReadDDS(CloneRequest(request), cache).image == result.image, "Compatible restore missed its immutable cache");
			available = true;
		}
		cache.Clear();
		request.cacheGeneration = cache.GetStatus().generation;
		request.drop = 2;
		Require(ReadDDS(CloneRequest(request), cache).image != nullptr, "Could not seed the archive upgrade fixture");
		request.drop = 1;
		allowSeek = false;
		changeOnFailedSeek = true;
		const auto changed = ReadDDS(CloneRequest(request), cache);
		Require(!changed.error.empty() && !changed.image && !cache.GetStatus().entries, "A changed archive retained stale cached mips");
		allowSeek = true;
		changeOnFailedSeek = false;
	}
}

void CheckReaderCancellation()
{
	using namespace StreamingReaderFixture;
	using namespace StreamingTextures;
	const auto pixels = Pixels();
	DirectX::Blob blob;
	Check(DirectX::SaveToDDSMemory(pixels->GetImages(), pixels->GetImageCount(), pixels->GetMetadata(), DirectX::DDS_FLAGS_NONE, blob));
	const auto* data = static_cast<const std::uint8_t*>(blob.GetBufferPointer());
	file.assign(data, data + blob.GetBufferSize());
	const D3D11_TEXTURE2D_DESC full{ 1024, 1024, 11, 1, DXGI_FORMAT_BC1_UNORM, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
	RestorationCache cache;
	ReadRequest request{ 999, 1, "textures\\test.dds", full, 2, ReadKind::Restore, cache.GetStatus().generation };
	std::stop_source cancelled;
	cancelled.request_stop();
	const auto before = bytesRead;
	const auto skipped = ReadDDS(CloneRequest(request), cache, cancelled.get_token());
	Require(!skipped.error.empty() && !skipped.image && bytesRead == before && !cache.GetStatus().entries,
		"Cancelled restoration still read or cached source data");
	auto preparedRequest = CloneRequest(request);
	preparedRequest.sourceValidated = true;
	Require(!PrepareRequest(std::move(preparedRequest), cache, cancelled.get_token()).error.empty(),
		"Previously validated preparation bypassed shutdown cancellation");
	for (bool seekable : { false, true }) {
		std::stop_source stopped;
		cancelAfterRead = &stopped;
		allowSeek = seekable;
		const auto start = bytesRead;
		const auto expectedBytes = seekable ? 148 + LogicalBytes(full, request.drop) : 2 * 148 + 64 * 1024;
		cancelAtBytes = start + expectedBytes;
		const auto result = ReadDDS(CloneRequest(request), cache, stopped.get_token());
		cancelAfterRead = nullptr;
		Require(stopped.stop_requested() && !result.error.empty() && !result.image && !cache.GetStatus().entries && bytesRead - start == expectedBytes,
			"Cancellation continued archive discards or published a completed cancelled payload");
	}
	allowSeek = true;
	Require(ReadDDS(CloneRequest(request), cache).error.empty(), "Cancelled restoration prevented a later valid request");
}
