#include "RenderMap/Artifacts.h"

#include "RenderMap/Serialization.h"
#ifdef DEVBENCH_BRIDGE_ENABLED
# include "Utils/PassTimingCapture.h"
#endif
#include "Utils/CryptoHash.h"
#include "Utils/StringUtils.h"

#include <Windows.h>
#include <winrt/base.h>

#include <algorithm>
#include <atomic>
#include <format>
#include <fstream>
#include <set>
#include <stdexcept>

namespace CSX::RenderMap
{
	nlohmann::json BuildSkyrimModuleIdentity(bool a_virtualReality, std::string_view a_version,
		std::optional<bool> a_shaderVirtualReality)
	{
		if (a_shaderVirtualReality && *a_shaderVirtualReality != a_virtualReality)
			throw std::invalid_argument("shader compile context contradicts the loaded Skyrim runtime");
		return {
			{ "name", a_virtualReality ? "SkyrimVR.exe" : "SkyrimSE.exe" },
			{ "version", a_version.empty() ? nlohmann::json(nullptr) : nlohmann::json(a_version) },
			{ "sha256", nullptr },
		};
	}

	namespace
	{
		using json = nlohmann::json;

		std::string FileSha256(const std::filesystem::path& a_path)
		{
			winrt::file_handle file{ CreateFileW(a_path.c_str(), GENERIC_READ, FILE_SHARE_READ,
				nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr) };
			if (!file)
				throw std::runtime_error(std::format("could not open committed render-map artifact for hashing ({})", GetLastError()));
			return Util::CryptoHash::ToHex(Util::CryptoHash::Sha256File(file.get()));
		}

		bool WriteTextFileAtomicNoReplace(
			const std::filesystem::path& a_path,
			std::string_view a_contents,
			std::string& a_error)
		{
			a_error.clear();
			std::error_code ec;
			std::filesystem::create_directories(a_path.parent_path(), ec);
			if (ec) {
				a_error = std::format("could not create artifact directory: {}", ec.message());
				return false;
			}
			if (std::filesystem::exists(a_path, ec) || ec) {
				a_error = ec ? std::format("could not inspect artifact destination: {}", ec.message()) :
				               "artifact destination already exists";
				return false;
			}

			static std::atomic_uint64_t stagingSequence{ 1 };
			auto staging = a_path;
			staging += std::format(L".{}.{}.tmp", GetCurrentProcessId(),
				stagingSequence.fetch_add(1, std::memory_order_relaxed));
			{
				std::ofstream stream(staging, std::ios::binary | std::ios::trunc);
				if (!stream) {
					a_error = "could not open artifact staging file";
					return false;
				}
				stream.write(a_contents.data(), static_cast<std::streamsize>(a_contents.size()));
				stream.flush();
				stream.close();
				if (!stream) {
					std::filesystem::remove(staging, ec);
					a_error = "could not finish artifact staging write";
					return false;
				}
			}

			if (!MoveFileExW(staging.c_str(), a_path.c_str(), MOVEFILE_WRITE_THROUGH)) {
				const auto error = GetLastError();
				std::filesystem::remove(staging, ec);
				a_error = std::format("could not atomically commit artifact (Windows error {})", error);
				return false;
			}
			return true;
		}

		json DescribeArtifact(
			std::string_view a_kind,
			const std::filesystem::path& a_path,
			std::string_view a_mediaType,
			bool a_complete)
		{
			std::error_code ec;
			const auto bytes = std::filesystem::file_size(a_path, ec);
			if (ec)
				throw std::runtime_error(std::format("could not determine artifact size: {}", ec.message()));
			return {
				{ "kind", a_kind },
				{ "path", Util::PathToUtf8(a_path.filename()) },
				{ "mediaType", a_mediaType },
				{ "sha256", FileSha256(a_path) },
				{ "bytes", bytes },
				{ "complete", a_complete },
			};
		}

		json SerializeGapEvent(
			const CompletedCapture& a_capture,
			std::uint32_t a_processId,
			std::uint64_t a_sequence,
			std::uint64_t a_dropped)
		{
			return {
				{ "schema", {
								{ "name", "csx.render-event" },
								{ "major", 1 },
								{ "minor", 19 },
								{ "producerVersion", "collector-v1" },
							} },
				{ "captureId", a_capture.descriptor.captureId },
				{ "sequence", a_sequence },
				{ "timestampQpc", a_capture.snapshot.endTimestampTicks },
				{ "processId", a_processId },
				{ "threadId", 0 },
				{ "frame", {
							   { "cpuFrame", nullptr },
							   { "sceneEpoch", nullptr },
							   { "submissionEpoch", nullptr },
							   { "eye", "unknown" },
							   { "eyeMask", nullptr },
						   } },
				{ "execution", {
								   { "observationDomain", "unknown" },
								   { "commandStreamSequence", nullptr },
								   { "gpuTimestampTicks", nullptr },
								   { "gpuTimestampFrequencyHz", nullptr },
							   } },
				{ "deviceContextObservationId", nullptr },
				{ "type", "gap" },
				{ "scopes", {
								{ "renderPass", nullptr },
								{ "technique", nullptr },
								{ "geometry", nullptr },
								{ "commandList", nullptr },
							} },
				{ "causes", json::array() },
				{ "manifestRefs", json::array() },
				{ "engineRefs", json::array() },
				{ "observationRefs", json::array() },
				{ "payload", {
								 { "droppedEventCount", a_dropped },
								 { "reason", a_capture.snapshot.statistics.droppedByteLimit != 0 ? "byte-limit" : a_capture.snapshot.statistics.droppedEventLimit != 0 ? "event-limit" :
																																										 "stop-race" },
							 } },
				{ "extensions", { { "csx.syntheticGap", true } } },
			};
		}
	}

	CaptureArtifactBundle WriteCaptureArtifacts(
		const CompletedCapture& a_capture,
		const CaptureArtifactContext& a_context,
		std::uint32_t a_processId)
	{
		CaptureArtifactBundle bundle;
		bundle.directory = a_context.outputRoot / a_capture.descriptor.captureId;
		try {
			if (a_context.outputRoot.empty())
				throw std::runtime_error("render-map artifact root is unavailable");

			std::set<std::string> eventKinds;
			std::string eventsJsonl;
			for (const auto& event : a_capture.snapshot.events) {
				auto serialized = SerializeEvent(
					event, a_capture.descriptor.captureId, a_processId, &a_capture.snapshot);
				eventKinds.insert(serialized["type"].get<std::string>());
				eventsJsonl += serialized.dump();
				eventsJsonl.push_back('\n');
			}

			const auto completeness = EvaluateCaptureCompleteness(a_capture.snapshot);
			const auto lostEvents = completeness.lostEventCount;
			if (lostEvents != 0) {
				eventKinds.insert("gap");
				eventsJsonl += SerializeGapEvent(
					a_capture, a_processId, a_capture.snapshot.events.size(), lostEvents)
				                   .dump();
				eventsJsonl.push_back('\n');
			}
			const auto observedEventKinds = eventKinds;
			// Retain the legacy non-empty field for manifest 1.x consumers. It is an
			// output inventory, not the capture selector; an empty events artifact has
			// historically been represented by the synthetic capture-marker label.
			if (eventKinds.empty())
				eventKinds.insert("capture-marker");

			const auto eventsPath = bundle.directory / "events.jsonl";
			if (!WriteTextFileAtomicNoReplace(eventsPath, eventsJsonl, bundle.error))
				return bundle;
			const auto& snapshot = a_capture.snapshot;
#ifdef DEVBENCH_BRIDGE_ENABLED
			std::string gpuTimingsJsonl;
			for (const auto& timing : a_capture.gpuTimings) {
				const auto sample = timing.handle ? timing.handle->Read() : Util::PassTimingSnapshot{};
				const auto stateName = [](Util::PassTimingState state) {
					switch (state) {
					case Util::PassTimingState::Pending: return "pending";
					case Util::PassTimingState::Ready: return "ready";
					case Util::PassTimingState::Failed: return "failed";
					default: return "unavailable";
					}
				};
				json row = {
					{ "captureId", a_capture.descriptor.captureId }, { "name", timing.name },
					{ "frame", timing.frame.cpuFrame == kUnknownFrame ? json(nullptr) : json(timing.frame.cpuFrame) },
					{ "eye", static_cast<std::uint8_t>(timing.frame.eye) }, { "commandSample", timing.commandSample },
					{ "cpu", { { "state", stateName(sample.cpuState) }, { "inclusiveMs", sample.cpuState == Util::PassTimingState::Ready ? json(sample.cpuInclusiveMs) : json(nullptr) }, { "selfMs", timing.timing.cpuState == Util::PassTimingState::Ready ? json(sample.cpuSelfMs) : json(nullptr) }, { "reason", sample.cpuReason } } },
					{ "gpu", { { "state", stateName(sample.gpuState) }, { "inclusiveMs", sample.gpuState == Util::PassTimingState::Ready ? json(sample.gpuInclusiveMs) : json(nullptr) }, { "selfMs", timing.timing.gpuState == Util::PassTimingState::Ready ? json(sample.gpuSelfMs) : json(nullptr) }, { "reason", sample.gpuReason } } }
				};
				gpuTimingsJsonl += row.dump(); gpuTimingsJsonl.push_back('\n');
			}
			if (!a_capture.gpuTimings.empty() || a_capture.gpuTimingDroppedCount != 0) {
				const auto timingPath = bundle.directory / "gpu-timings.jsonl";
				if (!WriteTextFileAtomicNoReplace(timingPath, gpuTimingsJsonl, bundle.error)) return bundle;
				bundle.gpuTimingsArtifact = DescribeArtifact("gpu-timings-jsonl", timingPath, "application/x-ndjson", a_capture.gpuTimingDroppedCount == 0);
			}
#endif
			const auto summary = SerializeCaptureSummary(a_capture);
			const auto transferAdmissionFailures = completeness.transferAdmissionFailures;
			const auto serializedEventCount = snapshot.events.size() + (lostEvents == 0 ? 0 : 1);
			const bool truncated = lostEvents != 0;
			const bool incomplete = completeness.Incomplete();
			bundle.eventsArtifact = DescribeArtifact(
				"events-jsonl", eventsPath, "application/x-ndjson", !incomplete);
			json extensions = a_context.extensions.is_object() ?
			                      a_context.extensions :
			                      json::object();
			extensions.update({
				{ "csx.captureWindow", SerializeCaptureWindow(snapshot.window) },
#ifdef DEVBENCH_BRIDGE_ENABLED
				{ "csx.gpuTimingObservationCount", a_capture.gpuTimings.size() },
				{ "csx.gpuTimingDroppedCount", a_capture.gpuTimingDroppedCount },
#endif
#ifdef DEVBENCH_BRIDGE_ENABLED
				{ "csx.gpuTimingObservationCount", a_capture.gpuTimings.size() },
				{ "csx.gpuTimingDroppedCount", a_capture.gpuTimingDroppedCount },
#endif
				{ "csx.processId", a_processId },
				{ "csx.captureIncompleteReasons", completeness.reasons },
				{ "csx.sessionGeneration", snapshot.sessionGeneration },
				{ "csx.acceptedEventCount", snapshot.events.size() },
				{ "csx.filteredEventCount", snapshot.statistics.filtered },
				{ "csx.requestedEventKinds", SerializeEventKindMask(snapshot.config.requestedEventKindMask) },
				{ "csx.resolvedEventKinds", SerializeEventKindMask(snapshot.config.eventKindMask) },
				{ "csx.boundaryRejectionCount", snapshot.statistics.droppedFrameLimit + snapshot.statistics.droppedTimeLimit },
				{ "csx.stopRaceRejectionCount", snapshot.statistics.droppedStopped },
				{ "csx.shaderObservationCount", snapshot.shaderObservations.size() },
				{ "csx.droppedShaderObservationCount", snapshot.statistics.droppedShaderObservations },
				{ "csx.stageShaderObservationCount", snapshot.stageShaderObservations.size() },
				{ "csx.droppedStageShaderObservationCount", snapshot.statistics.droppedStageShaderObservations },
				{ "csx.resourceObservationCount", snapshot.resourceObservations.size() },
				{ "csx.droppedResourceObservationCount", snapshot.statistics.droppedResourceObservations },
				{ "csx.targetViewObservationCount", snapshot.targetViewObservations.size() },
				{ "csx.droppedTargetViewObservationCount", snapshot.statistics.droppedTargetViewObservations },
				{ "csx.targetBindingObservationCount", snapshot.targetBindingObservations.size() },
				{ "csx.droppedTargetBindingObservationCount", snapshot.statistics.droppedTargetBindingObservations },
				{ "csx.sceneObjectObservationCount", snapshot.sceneObjectObservations.size() },
				{ "csx.droppedSceneObjectObservationCount", snapshot.statistics.droppedSceneObjectObservations },
				{ "csx.geometryObservationCount", snapshot.geometryObservations.size() },
				{ "csx.droppedGeometryObservationCount", snapshot.statistics.droppedGeometryObservations },
				{ "csx.maximumTransferVersionResources", TransferVersions::kCapacity },
				{ "csx.observedTransferVersionAdmissionFailures", transferAdmissionFailures },
				{ "csx.materialStateObservationCount", snapshot.materialStateObservations.size() },
				{ "csx.droppedMaterialStateObservationCount", snapshot.statistics.droppedMaterialStateObservations },
			});

			json artifacts = json::array({ bundle.eventsArtifact });
#ifdef DEVBENCH_BRIDGE_ENABLED
			if (!bundle.gpuTimingsArtifact.empty()) artifacts.push_back(bundle.gpuTimingsArtifact);
#endif
			json manifest = {
				{ "schema", {
								{ "name", "csx.render-capture-manifest" },
								{ "major", 1 },
								{ "minor", 9 },
								{ "producerVersion", "collector-v1" },
							} },
				{ "captureId", a_capture.descriptor.captureId },
				{ "status", incomplete ? "incomplete" : "complete" },
				{ "createdAtUtc", a_context.createdAtUtc },
				{ "producer", a_context.producer },
				{ "capabilities", a_context.capabilities },
				{ "inputs", a_context.inputs },
				{ "environment", a_context.environment },
				{ "scenario", a_context.scenario },
				{ "bounds", {
								{ "eventKinds", eventKinds },
								{ "requestedEventKinds", SerializeEventKindMask(snapshot.config.requestedEventKindMask) },
								{ "resolvedEventKinds", SerializeEventKindMask(snapshot.config.eventKindMask) },
								{ "observedEventKinds", observedEventKinds },
								{ "maxFrames", snapshot.config.maxFrames },
								{ "maxDurationMs", std::chrono::duration_cast<std::chrono::milliseconds>(snapshot.config.maxDuration).count() },
								{ "maxEvents", snapshot.config.maxEvents },
								{ "maxBytes", snapshot.config.maxBytes },
								{ "maxShaderObservations", snapshot.config.maxShaderObservations },
								{ "maxStageShaderObservations", snapshot.config.maxStageShaderObservations },
								{ "maxResourceObservations", snapshot.config.maxResourceObservations },
								{ "maxTargetViewObservations", snapshot.config.maxTargetViewObservations },
								{ "maxTargetBindingObservations", snapshot.config.maxTargetBindingObservations },
								{ "maxSceneObjectObservations", snapshot.config.maxSceneObjectObservations },
								{ "maxGeometryObservations", snapshot.config.maxGeometryObservations },
								{ "maxTransferVersionResources", TransferVersions::kCapacity },
								{ "maxMaterialStateObservations", snapshot.config.maxMaterialStateObservations },
								{ "geometryShaderTypes", SerializeGeometryShaderTypeMask(snapshot.config.geometryShaderTypeMask) },
								{ "executionWithinSelectedGeometry", snapshot.config.executionWithinSelectedGeometry },
								{ "activation", summary["bounds"]["activation"] },
								{ "pointerPolicy", "retain" },
							} },
				{ "clock", {
							   { "source", "QueryPerformanceCounter" },
							   { "frequencyHz", snapshot.clockFrequencyHz },
							   { "startTick", snapshot.startTimestampTicks },
						   } },
				{ "artifacts", artifacts },
				{ "completion", {
									{ "reason", summary["completion"]["reason"] },
									{ "firstSequence", serializedEventCount == 0 ? json(nullptr) : json(0) },
									{ "lastSequence", serializedEventCount == 0 ? json(nullptr) : json(serializedEventCount - 1) },
									{ "eventCount", serializedEventCount },
									{ "droppedEventCount", lostEvents },
									{ "truncated", truncated },
									{ "collectorOverheadUs", nullptr },
									{ "errors", completeness.errors },
								} },
				{ "extensions", std::move(extensions) },
			};

			const auto manifestPath = bundle.directory / "capture-manifest.json";
			if (!WriteTextFileAtomicNoReplace(manifestPath, manifest.dump(2), bundle.error))
				return bundle;
			bundle.manifestArtifact = {
				{ "kind", "capture-manifest" },
				{ "path", Util::PathToUtf8(manifestPath) },
				{ "mediaType", "application/json" },
				{ "sha256", FileSha256(manifestPath) },
				{ "bytes", std::filesystem::file_size(manifestPath) },
				{ "complete", true },
			};
			bundle.success = true;
			return bundle;
		} catch (const std::exception& error) {
			bundle.error = error.what();
			return bundle;
		}
	}

	nlohmann::json SerializeArtifactBundle(const CaptureArtifactBundle& a_bundle)
	{
		return {
			{ "success", a_bundle.success },
			{ "directory", a_bundle.directory.empty() ? json(nullptr) : json(Util::PathToUtf8(a_bundle.directory)) },
			{ "events", a_bundle.eventsArtifact.empty() ? json(nullptr) : a_bundle.eventsArtifact },
			{ "manifest", a_bundle.manifestArtifact.empty() ? json(nullptr) : a_bundle.manifestArtifact },
#ifdef DEVBENCH_BRIDGE_ENABLED
			{ "gpuTimings", a_bundle.gpuTimingsArtifact.empty() ? json(nullptr) : a_bundle.gpuTimingsArtifact },
#endif
			{ "error", a_bundle.error.empty() ? json(nullptr) : json(a_bundle.error) },
		};
	}
}
