#include "Features/ScreenshotApi.h"

#include "BuildProvenance.h"
#include "Features/ScreenshotApiPolicy.h"
#include "Features/ScreenshotFeature.h"
#include "Features/ScreenshotReadback.h"
#ifdef DEVBENCH_BRIDGE_ENABLED
#	include "Features/ScreenshotReferencePolicy.h"
#endif
#include "Features/Upscaling.h"
#include "Globals.h"
#include "ScreenshotDevBenchBridge.h"
#include "State.h"
#include "Utils/CaptureRetention.h"
#include "Utils/StringUtils.h"
#include "Utils/WinApi.h"
#include "VRAPI/CSpluginapi.h"

#include <Plugin.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <ctime>
#include <format>
#include <iomanip>
#include <iterator>
#include <sstream>
#include <unordered_set>

namespace
{
	using json = nlohmann::json;

	class CaptureDescriptorError final : public std::runtime_error
	{
	public:
		CaptureDescriptorError(std::string a_code, std::string a_field, std::string a_message) :
			std::runtime_error(std::move(a_message)), code(std::move(a_code)), field(std::move(a_field))
		{}

		std::string code;
		std::string field;
	};

	std::filesystem::path ResolveConfiguredCaptureDirectory(
		const std::filesystem::path& a_configured,
		bool a_sequence,
		std::filesystem::path* a_approvedRoot = nullptr)
	{
		if (a_configured.empty())
			throw std::runtime_error("the configured screenshot directory is empty");
		if (a_configured.is_absolute())
			return std::filesystem::weakly_canonical(a_configured);

		const auto knownFolder = a_sequence ? Util::GetVideosPath() : Util::GetPicturesPath();
		if (!knownFolder)
			throw std::runtime_error("the Windows capture folder is unavailable");
		const auto root = std::filesystem::weakly_canonical(*knownFolder / "Community Shaders");
		const auto resolved = std::filesystem::weakly_canonical(root / a_configured);
		if (!CSX::ScreenshotPolicy::IsContainedPath(root, resolved))
			throw std::runtime_error("the configured screenshot directory escapes its Windows capture root");
		if (a_approvedRoot)
			*a_approvedRoot = std::filesystem::weakly_canonical(*knownFolder);
		return resolved;
	}

	json DescribeCommittedArtifact(
		const std::filesystem::path& a_path,
		const CSX::ScreenshotStorage::CommittedArtifact& a_description)
	{
		json artifact = json::object();
		const Util::JsonCleanupGuard cleanup(artifact);
		artifact["path"] = Util::PathToUtf8(a_path);
		artifact["bytes"] = a_description.bytes;
		artifact["committed"] = true;
		artifact["sha256"] = a_description.sha256;
		return json(std::move(artifact));
	}

	CSX::ScreenshotStorage::CommittedArtifact WriteJsonAtomically(
		const CSX::ScreenshotStorage::DirectoryLease& a_directoryLease,
		const std::filesystem::path& a_destination,
		const json& a_document,
		uint64_t a_generation,
		bool a_replaceExisting)
	{
		a_directoryLease.VerifyDirectChild(a_destination);
		const auto temporary = std::filesystem::path(
			a_destination.native() + std::format(L".{}.tmp", a_generation));
		a_directoryLease.VerifyDirectChild(temporary);
		const auto document = a_document.dump(2);
		const auto committed = CSX::ScreenshotStorage::CommittedFile::WriteAtomically(
			temporary, a_destination, document.data(), document.size(), a_replaceExisting);
		a_directoryLease.VerifyDirectChild(a_destination);
		return committed;
	}

	std::string SourceName(ScreenshotFeature::VRCaptureSource a_source)
	{
		switch (a_source) {
		case ScreenshotFeature::VRCaptureSource::DesktopMirror:
			return "desktop_mirror";
		case ScreenshotFeature::VRCaptureSource::FramedEye:
		case ScreenshotFeature::VRCaptureSource::FramedStereo:
		case ScreenshotFeature::VRCaptureSource::HMDSubmission:
		default:
			return "hmd_submission";
		}
	}

	std::string ViewName(const ScreenshotFeature& a_feature)
	{
		switch (a_feature.vrCaptureSource) {
		case ScreenshotFeature::VRCaptureSource::FramedStereo:
			return "framed_combined";
		case ScreenshotFeature::VRCaptureSource::FramedEye:
			return a_feature.vrFramedView == ScreenshotFeature::VRFramedView::Right ? "framed_right" : "framed_left";
		case ScreenshotFeature::VRCaptureSource::HMDSubmission:
			return "side_by_side";
		case ScreenshotFeature::VRCaptureSource::DesktopMirror:
		default:
			return "source_native";
		}
	}

	std::string CaptureEyeName(ScreenshotFeature::CaptureEye a_eye)
	{
		switch (a_eye) {
		case ScreenshotFeature::CaptureEye::Right:
			return "right";
		case ScreenshotFeature::CaptureEye::Both:
			return "both";
		case ScreenshotFeature::CaptureEye::Left:
		default:
			return "left";
		}
	}

	ScreenshotFeature::CaptureEye CaptureEyeFromName(std::string_view a_eye)
	{
		if (a_eye == "right")
			return ScreenshotFeature::CaptureEye::Right;
		if (a_eye == "both")
			return ScreenshotFeature::CaptureEye::Both;
		return ScreenshotFeature::CaptureEye::Left;
	}

	bool IsTerminal(std::string_view a_state)
	{
		return a_state == "completed" || a_state == "completed_with_warnings" ||
		       a_state == "failed" || a_state == "failed_partial" ||
		       a_state == "rejected" || a_state == "cancelled" ||
		       a_state == "cancelled_partial" || a_state == "stopped" ||
		       a_state == "dropped";
	}

	bool HasCompleteArtifactProvenance(const json& a_actual)
	{
		return a_actual.is_object() &&
		       a_actual.contains("view") && a_actual["view"].is_string() && !a_actual["view"].get_ref<const std::string&>().empty() &&
		       a_actual.contains("width") && a_actual["width"].is_number_unsigned() && a_actual["width"].get<uint64_t>() > 0 &&
		       a_actual.contains("height") && a_actual["height"].is_number_unsigned() && a_actual["height"].get<uint64_t>() > 0 &&
		       a_actual.contains("format") && a_actual["format"].is_string() && !a_actual["format"].get_ref<const std::string&>().empty() &&
		       a_actual.contains("colourContract") && a_actual["colourContract"].is_string() && !a_actual["colourContract"].get_ref<const std::string&>().empty();
	}

	std::string TimestampUtcAt(std::chrono::system_clock::time_point a_time)
	{
		const auto seconds = std::chrono::time_point_cast<std::chrono::seconds>(a_time);
		const auto millis = std::chrono::duration_cast<std::chrono::milliseconds>(a_time - seconds).count();
		const std::time_t value = std::chrono::system_clock::to_time_t(a_time);
		std::tm utc{};
		gmtime_s(&utc, &value);
		std::ostringstream stream;
		stream << std::put_time(&utc, "%Y-%m-%dT%H:%M:%S") << '.'
			   << std::setw(3) << std::setfill('0') << millis << 'Z';
		return stream.str();
	}

}

ScreenshotApi::ScreenshotApi() :
	service(
		{ "csx.screenshot", kContractMajor, kContractMinor, kSchemaRevision },
		{ .maximumCommands = kMaximumCommands, .maximumEvents = kMaximumEvents, .commandRetention = kRetention })
{
	manifestWorkerState = std::make_shared<ManifestWorkerState>();
	manifestWorker = std::make_unique<CSX::Screenshot::WorkerThread<ManifestWorkerState>>(manifestWorkerState, &ScreenshotApi::ManifestWorkerLoop);
	preparationWorkerState = std::make_shared<PreparationWorkerState>();
	preparationWorker = std::make_unique<CSX::Screenshot::WorkerThread<PreparationWorkerState>>(preparationWorkerState, &ScreenshotApi::PreparationWorkerLoop);
	service.SetServerMetadataProvider([this] {
		auto metadata = BuildProvenance::GetProducer();
		metadata.update(json{
			{ "csxBuild", CSBuildNumber },
			{ "csxVersion", std::string(Plugin::VERSION_LABEL) },
			{ "featureVersion", "1.0.0" },
			{ "serviceSessionId", service.SessionId() },
			{ "runtime", {
							 { "game", globals::game::isVR ? "SkyrimVR" : "SkyrimSE" },
							 { "presentation", globals::game::isVR ? "openvr" : "dxgi" },
							 { "hmd", "unknown" },
						 } },
			{ "devBenchBuilt", ScreenshotDevBenchBridge::IsBuilt() },
			{ "devBenchRegistered", ScreenshotDevBenchBridge::IsRegistered() },
		});
		return metadata;
	});
}

bool ScreenshotApi::CanAdmitPreparationLocked() const
{
	std::scoped_lock lock(preparationWorkerState->mutex, manifestWorkerState->mutex);
	return !preparationWorkerState->stopRequested &&
	       preparationWorkerState->outstanding < CSX::ScreenshotPolicy::MaximumPreparationJobs &&
	       manifestWorkerState->retiredChildren.size() < CSX::ScreenshotPolicy::MaximumRetiredManifestSnapshots;
}

ScreenshotApi::PreparationWorkerState::~PreparationWorkerState()
{
	// A detached worker can release the final owner while allocation still fails.
	for (auto* preparations : { &preparationJobs, &activePreparation, &preparationResults }) {
		for (auto& preparation : *preparations) {
			Util::ClearJsonWithoutAllocation(preparation.capture);
#ifdef DEVBENCH_BRIDGE_ENABLED
			if (preparation.requestedProvider)
				Util::ClearJsonWithoutAllocation(preparation.requestedProvider->options);
#endif
		}
	}
}

ScreenshotApi::~ScreenshotApi()
{
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
	{
		std::lock_guard lock(manifestWorkerState->mutex);
		manifestWorkerState->retiredSequences = std::move(sequences);
	}
	manifestWorker->RequestStop();
	preparationWorker->RequestStop();
	const bool manifestExited = manifestWorker->ShutdownUntil(deadline);
	const bool preparationExited = preparationWorker->ShutdownUntil(deadline);
	if (!manifestExited || !preparationExited)
		logger::error("Screenshot I/O workers exceeded the shared two-second shutdown deadline; active filesystem calls retain isolated state until they finish.");
}

void ScreenshotApi::PreparationWorkerLoop(std::shared_ptr<PreparationWorkerState> a_state)
{
	while (true) {
		bool stopping;
		{
			std::unique_lock lock(a_state->mutex);
			a_state->condition.wait(lock, [&] { return a_state->stopRequested || !a_state->preparationJobs.empty(); });
			if (a_state->preparationJobs.empty() && a_state->stopRequested)
				break;
			a_state->activePreparation.splice(
				a_state->activePreparation.end(), a_state->preparationJobs, a_state->preparationJobs.begin());
			stopping = a_state->stopRequested;
		}
		auto& result = a_state->activePreparation.front();
		try {
			if (stopping || result.cancelled) {
				result.cancelled = true;
#ifdef DEVBENCH_BRIDGE_ENABLED
			} else if (result.requestedProvider) {
				auto& provider = *result.requestedProvider;
				auto directory = CSX::ScreenshotStorage::DirectoryLease::OpenOutputDirectory(
					std::filesystem::u8path(provider.options.at("outputDir").get<std::string>()));
				const auto manifest = std::filesystem::u8path(provider.options.at("manifestPath").get<std::string>());
				provider.manifestDirectory = CSX::ScreenshotStorage::DirectoryLease::OpenOutputDirectory(manifest.parent_path());
				provider.manifestPath = provider.manifestDirectory->Path() / manifest.filename();
				provider.manifestDirectory->VerifyDirectChild(provider.manifestPath);
				if (std::filesystem::exists(provider.manifestPath))
					throw std::runtime_error("burst manifest destination already exists");
				provider.options["outputDir"] = Util::PathToUtf8(directory->Path());
				provider.options["manifestPath"] = Util::PathToUtf8(provider.manifestPath);
				result.capture["destination"]["resolvedDirectory"] = Util::PathToUtf8(directory->Path());
				result.provider = std::shared_ptr<const CSX::Screenshot::ProviderBurst>(
					new CSX::Screenshot::ProviderBurst(std::move(provider)), [](CSX::Screenshot::ProviderBurst* owned) {
						Util::ClearJsonWithoutAllocation(owned->options);
						delete owned;
					});
				result.directoryLease = std::move(directory);
				result.success = true;
#endif
			} else {
				std::filesystem::path approvedRoot;
				const auto resolvedDirectory = ResolveDestinationDirectory(
					result.capture, result.configuredDirectory, true, &approvedRoot);
				result.directoryLease = CSX::ScreenshotStorage::DirectoryLease::CreateExclusive(
					resolvedDirectory, result.requestId, approvedRoot);
				result.capture["destination"]["resolvedDirectory"] = Util::PathToUtf8(result.directoryLease->Destination());
				result.success = true;
			}
		} catch (...) {
			result.failure = std::current_exception();
		}
		{
			std::lock_guard lock(a_state->mutex);
			// Admission owns this node; completion must not allocate while handling a failure.
			a_state->preparationResults.splice(a_state->preparationResults.end(), a_state->activePreparation);
		}
		a_state->condition.notify_all();
	}
	{
		std::lock_guard lock(a_state->mutex);
		a_state->exited = true;
	}
	a_state->condition.notify_all();
}

void ScreenshotApi::ManifestWorkerLoop(std::shared_ptr<ManifestWorkerState> a_state)
{
	while (true) {
		ManifestJob job;
		std::shared_ptr<const ManifestChildNode> retiredChildren;
		std::unordered_map<std::string, SequenceRecord> retiredSequences;
		{
			std::unique_lock lock(a_state->mutex);
			a_state->condition.wait(lock, [&] {
				return a_state->stopRequested || !a_state->retiredSequences.empty() ||
				       !a_state->jobs.empty() || !a_state->retiredChildren.empty();
			});
			if (a_state->retiredSequences.empty() && a_state->jobs.empty() &&
				a_state->retiredChildren.empty() && a_state->stopRequested)
				break;
			if (!a_state->retiredChildren.empty()) {
				retiredChildren = std::move(a_state->retiredChildren.front());
				a_state->retiredChildren.pop_front();
			} else if (!a_state->retiredSequences.empty()) {
				retiredSequences.swap(a_state->retiredSequences);
			} else {
				job = std::move(a_state->jobs.front());
				a_state->jobs.pop_front();
			}
		}
		if (!retiredSequences.empty()) {
			for (auto& [_, sequence] : retiredSequences)
				CSX::Screenshot::ReleaseManifestChildren(sequence.manifestChildren);
			continue;
		}
		if (retiredChildren) {
			CSX::Screenshot::ReleaseManifestChildren(retiredChildren);
			continue;
		}
		ManifestResult result{
			.requestId = job.requestId,
			.generation = job.generation,
			.final = job.final,
			.destination = job.destination,
		};
		try {
			std::vector<std::shared_ptr<const ManifestChildNode>> orderedChildren;
			for (auto child = job.children; child; child = child->previous)
				orderedChildren.push_back(child);
			std::ranges::reverse(orderedChildren);
			auto document = std::move(job.header);
			const Util::JsonCleanupGuard documentCleanup(document);
			document["children"] = json::array();
			document["children"].get_ref<json::array_t&>().reserve(orderedChildren.size());
			for (const auto& child : orderedChildren)
				document["children"].push_back(child->child);
			if (!job.directoryLease)
				throw std::runtime_error("sequence directory ownership expired before manifest write");
			const auto committed = WriteJsonAtomically(
				*job.directoryLease, job.destination, document, job.generation,
				!job.final);
			if (job.final) {
				job.directoryLease->VerifyDirectChild(job.partialPath);
				if (!DeleteFileW(job.partialPath.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND)
					logger::warn("Screenshot partial manifest cleanup failed with Win32 error {}", GetLastError());
				result.artifact = DescribeCommittedArtifact(job.destination, committed);
			}
#ifdef DEVBENCH_BRIDGE_ENABLED
			if (job.final && job.providerBurst) {
				const auto& provider = *job.providerBurst;
				auto manifest = CSX::Screenshot::ProviderManifest(document, provider);
				const Util::JsonCleanupGuard manifestCleanup(manifest);
				const auto hostCommitted = WriteJsonAtomically(*provider.manifestDirectory, provider.manifestPath,
					manifest, job.generation, false);
				result.providerArtifact = DescribeCommittedArtifact(provider.manifestPath, hostCommitted);
				result.providerArtifact["width"] = manifest.at("width");
				result.providerArtifact["height"] = manifest.at("height");
				result.providerArtifact["uiExcluded"] = manifest.at("uiExcluded");
			}
#endif
			result.success = true;
		} catch (const std::exception& error) {
			result.error = error.what();
		} catch (...) {
			result.error = "manifest worker failed with an unknown exception";
		}
		CSX::Screenshot::ReleaseManifestChildren(job.children);
		{
			std::lock_guard lock(a_state->mutex);
			a_state->results.push_back(std::move(result));
		}
		a_state->condition.notify_all();
	}
	{
		std::lock_guard lock(a_state->mutex);
		a_state->exited = true;
	}
	a_state->condition.notify_all();
}

ScreenshotApi::json ScreenshotApi::HandleRequest(ScreenshotFeature& a_feature, const json& a_request)
{
	return DispatchRequest(a_feature, a_request);
}

#ifdef DEVBENCH_BRIDGE_ENABLED
ScreenshotApi::json ScreenshotApi::HandleReferenceRequest(ScreenshotFeature& a_feature, const json& a_request, std::function<void(const json&)> a_completion)
{
	if (!a_completion)
		throw std::invalid_argument("reference capture requires a completion callback");
	const auto command = CSX::Screenshot::ReferenceCommand(a_request, globals::game::isVR);
	auto response = DispatchRequest(a_feature, command, a_completion);
	if (response.value("ok", false)) {
		const auto& receipt = response.at("result");
		if (receipt.value("idempotentReplay", false) && IsTerminal(receipt.at("state").get<std::string>()))
			a_completion(CSX::Screenshot::ReferenceCompletion(receipt));
	}
	return response;
}

ScreenshotApi::json ScreenshotApi::HandleProviderBurst(ScreenshotFeature& a_feature, const json& a_request, std::function<void(const json&)> a_notification)
{
	if (a_request.value("action", std::string{}) == "burstStatus") {
		const auto runId = ScreenshotBurst::Read(a_request, "runId", 1, 9007199254740991ull);
		std::lock_guard lock(mutex);
		DrainWorkerResultsLocked();
		TrimLocked();
		for (const auto& [id, sequence] : sequences) {
			if (sequence.providerRunId == runId)
				return { { "ok", true }, { "result", CSX::Screenshot::ProviderBurstStatus(LookupReceiptLocked(id)) } };
		}
		throw std::invalid_argument("burst runId is not retained in this API session");
	}
	if (a_request.value("action", std::string{}) != "burst" || !a_notification)
		throw std::invalid_argument("burst requires an action and notification callback");
	const auto command = CSX::Screenshot::ProviderBurstCommand(a_request, globals::game::isVR);
	auto response = DispatchRequest(a_feature, command, a_notification);
	if (response.value("ok", false)) {
		json receipt;
		const Util::JsonCleanupGuard receiptCleanup(receipt);
		{
			std::lock_guard lock(mutex);
			DrainWorkerResultsLocked();
			receipt = LookupReceiptLocked(response.at("result").at("requestId").get<std::string>());
		}
		if (receipt.is_null())
			return MakeError(command, "request_not_retained", "burst operation has expired; use a new requestId");
		receipt["idempotentReplay"] = response.at("result").value("idempotentReplay", false);
		response["result"] = CSX::Screenshot::ProviderBurstStatus(receipt);
		if (receipt.value("idempotentReplay", false) && response["result"].at("done").get<bool>())
			a_notification(response["result"]);
		response["result"]["queued"] = !response["result"].at("done").get<bool>();
		response["result"]["idempotentReplay"] = receipt.value("idempotentReplay", false);
	}
	return response;
}

void ScreenshotApi::DrainReferenceNotifications()
{
	std::vector<ReferenceNotification> ready;
	struct Cleanup
	{
		std::vector<ReferenceNotification>& notifications;
		~Cleanup()
		{
			for (auto& notification : notifications) Util::ClearJsonWithoutAllocation(notification.receipt);
		}
	} cleanup{ ready };
	{
		std::lock_guard lock(mutex);
		ready.swap(providerProgress);
		for (;;) {
			RequestRecord* next = nullptr;
			for (auto& [requestId, record] : requests) {
				if (!HasPendingWorkLocked(record) && record.referenceCompletion &&
					(!next || record.referenceNotificationOrder < next->referenceNotificationOrder))
					next = &record;
			}
			if (!next)
				break;
			try {
				const auto sequence = sequences.find(next->requestId);
				const bool provider = sequence != sequences.end() && sequence->second.providerRunId != 0;
				auto input = provider ? MakeSequenceReceipt(*next, &sequence->second) : MakeReceipt(*next);
				const Util::JsonCleanupGuard inputCleanup(input);
				auto receipt = provider ? CSX::Screenshot::ProviderBurstStatus(input) : CSX::Screenshot::ReferenceCompletion(input);
				const Util::JsonCleanupGuard receiptCleanup(receipt);
				ready.emplace_back();
				ready.back().receipt.swap(receipt);
				ready.back().completion = std::move(next->referenceCompletion);
			} catch (...) {
				next->referenceNotificationFailure = std::current_exception();
				break;
			}
		}
	}
	for (auto& notification : ready) {
		try {
			notification.completion(notification.receipt);
		} catch (const std::exception& error) {
			logger::error("Screenshot capture notification failed: {}", error.what());
		} catch (...) {
			logger::error("Screenshot capture notification failed with an unknown exception");
		}
	}
}

#endif
ScreenshotApi::json ScreenshotApi::DispatchRequest(ScreenshotFeature& a_feature, const json& a_request
#ifdef DEVBENCH_BRIDGE_ENABLED
	,
	std::function<void(const json&)> a_completion
#endif
)
{
	return service.Dispatch(
		a_request,
		[this, &a_feature
#ifdef DEVBENCH_BRIDGE_ENABLED
			,
			completion = std::move(a_completion)
#endif
	](const json& validatedRequest) {
			{
				std::lock_guard lock(mutex);
				DrainWorkerResultsLocked();
				if (persistedSettings.is_null())
					persistedSettings = BuildSettings(a_feature);
				TrimLocked();
			}
			return HandleValidatedRequest(a_feature, validatedRequest
#ifdef DEVBENCH_BRIDGE_ENABLED
				,
				completion
#endif
			);
		},
		[this](std::string_view requestId) {
			std::lock_guard lock(mutex);
			return LookupReceiptLocked(requestId);
		});
}

ScreenshotApi::json ScreenshotApi::HandleValidatedRequest(ScreenshotFeature& a_feature, const json& a_request
#ifdef DEVBENCH_BRIDGE_ENABLED
	,
	std::function<void(const json&)> a_completion
#endif
)
{
	const std::string action = a_request.at("action").get<std::string>();
	if (a_request.contains("providerBurst")) {
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (!a_completion || action != "sequence_start")
#endif
			return MakeError(a_request, "invalid_field", "providerBurst is reserved for the capture provider");
	}
	if (action == "capabilities") {
		auto response = MakeEnvelope(a_request, true);
		response["result"] = BuildCapabilities(a_feature);
		return response;
	}
	if (action == "status") {
		auto response = MakeEnvelope(a_request, true);
		response["result"] = BuildStatus(a_feature);
		return response;
	}
	if (action == "settings_get") {
		json persisted;
		{
			std::lock_guard lock(mutex);
			persisted = persistedSettings;
		}
		auto response = MakeEnvelope(a_request, true);
		response["result"] = {
			{ "settingsSchemaVersion", 2 },
			{ "effective", BuildSettings(a_feature) },
			{ "persisted", std::move(persisted) },
		};
		return response;
	}
	if (action == "settings_validate" || action == "settings_apply") {
		const auto patch = a_request.value("patch", json::object());
		const auto validation = ValidateSettingsPatch(patch);
		if (!validation["valid"].get<bool>()) {
			auto response = MakeEnvelope(a_request, true);
			response["result"] = validation;
			return response;
		}
		if (action == "settings_apply") {
			const auto scope = a_request.value("scope", std::string{});
			if (scope != "runtime_session" && scope != "persistent_user")
				return MakeError(a_request, "invalid_field", "scope must be runtime_session or persistent_user", "validation", false, "scope");
			ApplySettingsPatch(a_feature, patch);
			if (scope == "persistent_user") {
				if (!globals::state || !globals::state->Save(State::USER))
					return MakeError(a_request, "persistence_failed", "settings were applied at runtime but could not be persisted", "persistence", true);
				std::lock_guard lock(mutex);
				persistedSettings = BuildSettings(a_feature);
			}
		}
		auto response = MakeEnvelope(a_request, true);
		response["result"] = validation;
		response["result"]["effective"] = BuildSettings(a_feature);
		response["result"]["applied"] = action == "settings_apply";
		return response;
	}
	if (action == "capture") {
		if (!a_feature.IsRuntimeEnabled())
			return MakeError(a_request, "feature_disabled", "CSX screenshot capture is disabled", "validation", true);
		json descriptor;
		try {
			descriptor = NormalizeCaptureDescriptor(a_feature, a_request);
#ifdef DEVBENCH_BRIDGE_ENABLED
			if (a_completion) {
				const auto path = std::filesystem::u8path(a_request.at("referenceOutputPath").get<std::string>());
				if (std::filesystem::exists(path))
					throw std::runtime_error("reference destination already exists");
				descriptor["referenceOutputPath"] = Util::PathToUtf8(path);
			}
#endif
		} catch (const CaptureDescriptorError& e) {
			return MakeError(a_request, e.code, e.what(), "validation", false, e.field);
		} catch (const std::exception& e) {
			const std::string message = e.what();
			const bool pathError = message.find("destination") != std::string::npos || message.find("directory") != std::string::npos || message.find("folder") != std::string::npos;
			return MakeError(a_request, pathError ? "unsafe_path" : "invalid_capture_descriptor", message);
		}
		const std::string requestId = CSX::Api::ServiceFoundation::NewId();
		{
			std::lock_guard lock(mutex);
#ifdef DEVBENCH_BRIDGE_ENABLED
			for (const auto& [id, active] : sequences) {
				if (active.burst && HasPendingWorkLocked(requests.at(id)))
					return MakeError(a_request, "busy", "a burst is acquiring or draining", "dispatch", true);
			}
#endif
			if (!acceptingRequests)
				return MakeError(a_request, "service_stopping", "screenshot admission is closed", "admission", true);
			if (!CSX::ScreenshotPolicy::CanAdmitPendingOperations(CountPendingOperationsLocked()))
				return MakeError(a_request, "operation_capacity", "the screenshot pending-operation limit is full", "admission", true);
			[[maybe_unused]] auto& record = CreateRequestLocked("still", a_request, descriptor, {}, 0, requestId);
#ifdef DEVBENCH_BRIDGE_ENABLED
			record.referenceCompletion = std::move(a_completion);
#endif
			manualDispatchQueue.push_back({
				.requestId = requestId,
				.capture = descriptor,
				.expiresAt = std::chrono::steady_clock::now() + std::chrono::seconds(10),
			});
		}
		auto response = MakeEnvelope(a_request, true);
		{
			std::lock_guard lock(mutex);
			response["result"] = LookupReceiptLocked(requestId);
		}
		return response;
	}
	if (action == "sequence_start") {
		if (!a_feature.IsRuntimeEnabled())
			return MakeError(a_request, "feature_disabled", "CSX screenshot capture is disabled", "validation", true);
		const auto requestedSequence = a_request.value("sequence", json::object());
#ifndef DEVBENCH_BRIDGE_ENABLED
		if (requestedSequence.contains("burst"))
			return MakeError(a_request, "unsupported", "native bursts require a DevBench build", "validation", false, "sequence.burst");
#endif
		const uint32_t frameCount = requestedSequence.value("frameCount", a_feature.sequenceDefaults.frameCount);
		if (frameCount == 0 || frameCount > kMaximumSequenceFrames)
			return MakeError(a_request, "invalid_field", "sequence.frameCount is outside the advertised limit", "validation", false, "sequence.frameCount");
		json descriptorRequest = a_request;
		descriptorRequest["capture"] = requestedSequence.value("capture", json::object());
		const bool sequenceUsesSettings = requestedSequence.value("useSettings", descriptorRequest["capture"].empty());
		descriptorRequest["useSettings"] = sequenceUsesSettings;
		json descriptor;
		try {
			descriptor = NormalizeCaptureDescriptor(a_feature, descriptorRequest, true);
		} catch (const CaptureDescriptorError& e) {
			return MakeError(a_request, e.code, e.what(), "validation", false, e.field);
		} catch (const std::exception& e) {
			const std::string message = e.what();
			const bool pathError = message.find("destination") != std::string::npos || message.find("directory") != std::string::npos || message.find("folder") != std::string::npos;
			return MakeError(a_request, pathError ? "unsafe_path" : "invalid_capture_descriptor", message);
		}
		SequenceRecord sequence;
		sequence.requested = requestedSequence;
		sequence.capture = descriptor;
		sequence.frameCount = frameCount;
		const auto schedule = requestedSequence.value("schedule", json::object());
		sequence.scheduleBasis = schedule.value("basis", std::string("game_frames"));
		if (sequence.scheduleBasis != "game_frames" && sequence.scheduleBasis != "wall_clock")
			return MakeError(a_request, "invalid_field", "schedule basis must be game_frames or wall_clock", "validation", false, "sequence.schedule.basis");
		if (schedule.value("pausePolicy", "hold") != "hold")
			return MakeError(a_request, "invalid_field", "only pausePolicy=hold is supported", "validation", false, "sequence.schedule.pausePolicy");
		sequence.intervalFrames = sequence.scheduleBasis == "game_frames" ?
		                              std::max(1u, schedule.value("intervalFrames", a_feature.sequenceDefaults.intervalFrames)) :
		                              1u;
		sequence.startDelayFrames = sequence.scheduleBasis == "game_frames" ? schedule.value("startDelayFrames", 0u) : 0u;
		sequence.intervalMs = sequence.scheduleBasis == "wall_clock" ? std::max(1u, schedule.value("intervalMs", 100u)) : 1u;
		sequence.startDelayMs = sequence.scheduleBasis == "wall_clock" ? schedule.value("startDelayMs", 0u) : 0u;
		if (sequence.scheduleBasis == "wall_clock" &&
			!CSX::ScreenshotPolicy::IsWallClockScheduleWithinLimit(sequence.startDelayMs, sequence.intervalMs, frameCount))
			return MakeError(a_request, "invalid_field", "sequence wall-clock span exceeds the advertised limit", "validation", false, "sequence.schedule");
		if (sequence.scheduleBasis == "game_frames" &&
			!CSX::ScreenshotPolicy::IsGameFrameScheduleWithinLimit(sequence.startDelayFrames, sequence.intervalFrames, frameCount))
			return MakeError(a_request, "invalid_field", "sequence game-frame span exceeds the advertised limit", "validation", false, "sequence.schedule");
		const auto backpressure = requestedSequence.value("backpressure", json::object());
		sequence.backpressurePolicy = backpressure.value("policy", std::string("skip"));
		sequence.maximumConsecutiveSkips = backpressure.value("maximumConsecutiveSkips", 10u);
		if (sequence.backpressurePolicy != "skip" && sequence.backpressurePolicy != "abort")
			return MakeError(a_request, "invalid_field", "backpressure policy must be skip or abort", "validation", false, "sequence.backpressure.policy");
		sequence.failurePolicy = requestedSequence.value("failurePolicy", std::string("continue"));
		if (sequence.failurePolicy != "continue" && sequence.failurePolicy != "abort")
			return MakeError(a_request, "invalid_field", "failurePolicy must be continue or abort", "validation", false, "sequence.failurePolicy");
		const auto packaging = requestedSequence.value("packaging", json::object());
		sequence.frameManifest = packaging.value("frameManifest", true);
		const auto preview = packaging.value("previewVideo", json::object());
		if (preview.value("requested", false) && preview.value("required", false))
			return MakeError(a_request, "optional_component_unavailable", "required preview video packaging is not available", "validation", false, "sequence.packaging.previewVideo");
		sequence.packaging = {
			{ "frameManifest", {
								   { "requested", sequence.frameManifest },
								   { "state", sequence.frameManifest ? "pending" : "not_requested" },
							   } },
			{ "previewVideo", {
								  { "requested", preview.value("requested", false) },
								  { "required", false },
								  { "state", preview.value("requested", false) ? "unsupported" : "not_requested" },
							  } },
		};
		json effectiveSchedule = { { "basis", sequence.scheduleBasis }, { "pausePolicy", "hold" } };
		if (sequence.scheduleBasis == "game_frames") {
			effectiveSchedule["intervalFrames"] = sequence.intervalFrames;
			effectiveSchedule["startDelayFrames"] = sequence.startDelayFrames;
		} else {
			effectiveSchedule["intervalMs"] = sequence.intervalMs;
			effectiveSchedule["startDelayMs"] = sequence.startDelayMs;
		}
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (requestedSequence.contains("burst")) {
			try {
				const auto count = static_cast<uint32_t>(ScreenshotBurst::Read(requestedSequence, "frameCount", 1, ScreenshotBurst::MaximumFrames));
				sequence.burst = ScreenshotBurst::Parse(requestedSequence.at("burst"), count, globals::game::isVR ? 2u : 1u);
				const auto& outputs = descriptor.at("outputs");
				if (sequenceUsesSettings || sequence.scheduleBasis != "game_frames" || sequence.intervalFrames != 1 ||
					schedule.value("pausePolicy", "hold") != "hold" ||
					ScreenshotBurst::Read(json{ { "intervalFrames", schedule.value("intervalFrames", json(1)) } }, "intervalFrames", 1, 1) != 1 ||
					!sequence.frameManifest || outputs.size() != 1 || outputs[0].contains("crop") ||
					outputs[0].at("view") != (globals::game::isVR ? "side_by_side" : "source_native") ||
					descriptor.at("source").at("kind") != (globals::game::isVR ? "hmd_submission" : "desktop_mirror") ||
					descriptor.at("source").at("fallback") != "reject")
					throw std::invalid_argument("burst requires explicit native stereo/desktop output, reject fallback, frame manifest and intervalFrames=1");
				if (schedule.contains("startDelayFrames"))
					(void)ScreenshotBurst::Read(schedule, "startDelayFrames", 0, CSX::ScreenshotPolicy::MaximumSequenceSpanFrames);
				sequence.capture["burst"] = requestedSequence.at("burst");
				sequence.capture["clipboard"] = "none";
			} catch (const std::exception& error) {
				return MakeError(a_request, "invalid_burst", error.what());
			}
		}
#endif
		json effectiveSequence = {
			{ "frameCount", sequence.frameCount },
			{ "useSettings", sequenceUsesSettings },
			{ "schedule", std::move(effectiveSchedule) },
			{ "backpressure", {
								  { "policy", sequence.backpressurePolicy },
								  { "maximumConsecutiveSkips", sequence.maximumConsecutiveSkips },
							  } },
			{ "failurePolicy", sequence.failurePolicy },
			{ "capture", sequence.capture },
			{ "packaging", {
							   { "frameManifest", sequence.frameManifest },
							   { "previewVideo", {
													 { "requested", preview.value("requested", false) },
													 { "required", false },
												 } },
						   } },
		};
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (sequence.burst)
			effectiveSequence["burst"] = requestedSequence.at("burst");
#endif
		sequence.effective = effectiveSequence;

		const std::string requestId = CSX::Api::ServiceFoundation::NewId();
		{
			std::lock_guard lock(mutex);
#ifdef DEVBENCH_BRIDGE_ENABLED
			for (const auto& [id, active] : sequences) {
				if (active.burst && HasPendingWorkLocked(requests.at(id)))
					return MakeError(a_request, "busy", "a burst is acquiring or draining", "dispatch", true);
			}
#endif
			if (!acceptingRequests)
				return MakeError(a_request, "service_stopping", "screenshot admission is closed", "admission", true);
			if (!CSX::ScreenshotPolicy::CanAdmitPendingOperations(CountPendingOperationsLocked()))
				return MakeError(a_request, "operation_capacity", "the screenshot pending-operation limit is full", "admission", true);
#ifdef DEVBENCH_BRIDGE_ENABLED
			if (a_request.contains("providerBurst")) {
				for (const auto& [id, active] : sequences) {
					if (active.providerRunId != 0 && HasPendingWorkLocked(requests.at(id)))
						return MakeError(a_request, "busy", "a capture provider burst is acquiring or publishing", "admission", true);
				}
				if (nextProviderRunId > 9007199254740991ull)
					return MakeError(a_request, "run_id_exhausted", "capture provider run IDs are exhausted for this session");
			}
			if (sequence.burst && CountPendingOperationsLocked() != 0)
				return MakeError(a_request, "busy", "burst requires an idle capture service", "dispatch", true);
#endif
			const auto state = preparationWorkerState;
			if (!CanAdmitPreparationLocked())
				return MakeError(a_request, "preparation_capacity", "the bounded preparation or snapshot-retirement lane is full or stopping", "admission", true);
			std::unique_lock workerLock(state->mutex);
			if (state->stopRequested || state->outstanding >= CSX::ScreenshotPolicy::MaximumPreparationJobs)
				return MakeError(a_request, "preparation_capacity", "the bounded destination preparation lane is full or stopping", "admission", true);
			sequence.requestId = requestId;
			sequence.preparationPending = true;
			bool queued = false;
			try {
				DirectoryPreparationJob preparation{
					.requestId = requestId,
					.configuredDirectory = a_feature.frameCapturePath,
				};
				const Util::JsonCleanupGuard preparationCleanup(preparation.capture);
				Util::CopyJsonInto(preparation.capture, sequence.capture);
#ifdef DEVBENCH_BRIDGE_ENABLED
				const Util::JsonCleanupGuard packagingCleanup(sequence.packaging);
#endif
#ifdef DEVBENCH_BRIDGE_ENABLED
				if (a_request.contains("providerBurst")) {
					sequence.providerRunId = nextProviderRunId++;
					preparation.requestedProvider.emplace();
					preparation.requestedProvider->runId = sequence.providerRunId;
					Util::CopyJsonInto(preparation.requestedProvider->options, a_request.at("providerBurst"));
					Util::PopulateJsonObject(sequence.packaging["captureManifest"], [](json& manifest) {
						manifest["requested"] = true;
						manifest["state"] = "pending";
					});
				}
#endif
				state->preparationJobs.push_back(std::move(preparation));
				queued = true;
				auto& record = CreateRequestLocked(
					"sequence", a_request, effectiveSequence, {}, 0, requestId);
				record.expectedArtifacts = CSX::ScreenshotPolicy::ExpectedSequenceArtifacts(sequence.frameManifest);
#ifdef DEVBENCH_BRIDGE_ENABLED
				if (sequence.providerRunId != 0) {
					record.expectedArtifacts = 2;
					record.referenceCompletion = std::move(a_completion);
				}
#endif
				sequences.emplace(requestId, std::move(sequence));
				sequenceOrder.push_back(requestId);
				TransitionLocked(record, "preparing", "sequence.preparing", { { "frameCount", frameCount } });
				++state->outstanding;
			} catch (...) {
				if (queued)
					state->preparationJobs.pop_back();
				sequences.erase(requestId);
				requests.erase(requestId);
				std::erase(sequenceOrder, requestId);
				std::erase(requestOrder, requestId);
				service.ForgetRequest(requestId);
				throw;
			}
			workerLock.unlock();
			state->condition.notify_one();
		}
		auto response = MakeEnvelope(a_request, true);
		{
			std::lock_guard lock(mutex);
			response["result"] = LookupReceiptLocked(requestId);
		}
		return response;
	}
	if (action == "sequence_stop" || action == "request_cancel") {
		const auto requestId = a_request.value("requestId", std::string{});
		std::string childToCancel;
		bool queuedCancellation = false;
		{
			std::lock_guard lock(mutex);
			auto found = requests.find(requestId);
			if (found == requests.end())
				return MakeError(a_request, "request_not_found", "requestId is not retained", "lookup", false, "requestId", requestId);
			if (IsTerminal(found->second.state)) {
				auto response = MakeEnvelope(a_request, true);
				response["result"] = MakeReceipt(found->second);
				response["result"]["alreadyTerminal"] = true;
				return response;
			}
			if (auto sequence = sequences.find(requestId); sequence != sequences.end()) {
#ifdef DEVBENCH_BRIDGE_ENABLED
				// Publication uses an immutable snapshot once the last acquisition has drained.
				if (sequence->second.providerBurst && sequence->second.finalizing) {
					auto response = MakeEnvelope(a_request, true);
					response["result"] = MakeSequenceReceipt(found->second, &sequence->second);
					response["result"]["alreadyFinalizing"] = true;
					return response;
				}
#endif
				if (action == "sequence_stop") {
					CancelQueuedPreparationLocked(requestId);
					sequence->second.stopRequested = true;
					TransitionLocked(found->second, "stop_requested", "sequence.stop_requested");
				} else {
					MarkSequenceCancellationLocked(sequence->second);
					childToCancel = sequence->second.activeChildRequestId;
					queuedCancellation = RemoveQueuedDispatchLocked(childToCancel);
					TransitionLocked(found->second, "cancel_requested", "request.cancel_requested");
				}
				TryFinalizeSequenceLocked(sequence->second);
			} else {
				found->second.cancelRequested = true;
				childToCancel = requestId;
				queuedCancellation = RemoveQueuedDispatchLocked(requestId);
				TransitionLocked(found->second, "cancel_requested", "request.cancel_requested", { { "irreversibleWorkMayFinish", true } });
			}
		}
		if (!childToCancel.empty() && (queuedCancellation || a_feature.CancelApiCapture(childToCancel)))
			OnSourceTerminal(childToCancel, "cancelled", "client_requested");
		auto response = MakeEnvelope(a_request, true);
		{
			std::lock_guard lock(mutex);
			response["result"] = LookupReceiptLocked(requestId);
		}
		return response;
	}
	if (action == "request_get") {
		const auto requestId = a_request.value("requestId", std::string{});
		std::lock_guard lock(mutex);
		if (!requests.contains(requestId))
			return MakeError(a_request, "request_not_found", "requestId is not retained", "lookup", false, "requestId", requestId);
		auto response = MakeEnvelope(a_request, true);
		response["result"] = LookupReceiptLocked(requestId);
		return response;
	}
	if (action == "request_list") {
		const auto limit = std::clamp(a_request.value("limit", 50u), 1u, 200u);
		const auto stateFilter = a_request.value("state", std::string{});
		json list = json::array();
		std::lock_guard lock(mutex);
		for (auto it = requestOrder.rbegin(); it != requestOrder.rend() && list.size() < limit; ++it) {
			const auto found = requests.find(*it);
			if (found == requests.end() || (!stateFilter.empty() && found->second.state != stateFilter))
				continue;
			list.push_back(MakeReceipt(found->second));
		}
		auto response = MakeEnvelope(a_request, true);
		response["result"] = { { "requests", std::move(list) }, { "retained", requests.size() } };
		return response;
	}
	if (action == "events_poll") {
		const uint64_t after = a_request.value("afterEventId", 0ull);
		const auto limit = std::clamp(a_request.value("limit", 100u), 1u, 500u);
		const auto requestFilter = a_request.value("requestId", std::string{});
		auto response = MakeEnvelope(a_request, true);
		response["result"] = service.PollEvents(after, limit, requestFilter);
		return response;
	}
	if (action == "acknowledge") {
		const auto requestId = a_request.value("requestId", std::string{});
		{
			std::lock_guard lock(mutex);
			if (!requestId.empty()) {
				if (auto found = requests.find(requestId); found != requests.end())
					found->second.acknowledged = true;
				else
					return MakeError(a_request, "request_not_found", "requestId is not retained", "lookup", false, "requestId", requestId);
			}
		}
		uint64_t acknowledgedThrough = service.JournalStatus().value("acknowledgedThroughEventId", 0ull);
		if (a_request.contains("throughEventId"))
			acknowledgedThrough = service.AcknowledgeEvents(a_request["throughEventId"].get<uint64_t>());
		auto response = MakeEnvelope(a_request, true);
		response["result"] = { { "acknowledgedThroughEventId", acknowledgedThrough }, { "requestId", requestId.empty() ? json(nullptr) : json(requestId) } };
		{
			std::lock_guard lock(mutex);
			TrimLocked();
		}
		return response;
	}

	return MakeError(a_request, "unknown_action", "action is not supported", "validation", false, "action");
}

ScreenshotApi::json ScreenshotApi::NormalizeCaptureDescriptor(
	const ScreenshotFeature& a_feature,
	const json& a_request,
	bool a_sequenceSettings) const
{
	json capture = a_request.value("capture", json::object());
	const bool useSettings = a_request.value("useSettings", capture.empty());
	if (!capture.is_object())
		throw std::runtime_error("capture must be an object");
	const bool settingsUsePng = a_sequenceSettings ? a_feature.frameCaptureUsePng : a_feature.sdrUsePng;
	json settingsOutputs;
	if (useSettings) {
		auto settingsCapture = a_feature.BuildCaptureDescriptor(
			a_sequenceSettings ? a_feature.frameCaptureEye : a_feature.screenshotEye,
			settingsUsePng,
			!a_sequenceSettings && a_feature.copyToClipboard);
		settingsOutputs = settingsCapture.at("outputs");
		settingsCapture.merge_patch(capture);
		capture = std::move(settingsCapture);
	}

	json source = capture.value("source", json::object());
	const auto settingsSourceKind = CSX::ScreenshotPolicy::SelectSettingsCaptureSource(
		SourceName(a_feature.vrCaptureSource), globals::game::isVR);
	std::string requestedSourceKind = source.value("kind", useSettings ? settingsSourceKind : std::string{});
	if (requestedSourceKind == "settings_default")
		requestedSourceKind = settingsSourceKind;
	if (requestedSourceKind != "desktop_mirror" && requestedSourceKind != "hmd_submission"
#ifdef DEVBENCH_BRIDGE_ENABLED
		&& requestedSourceKind != "clean_scene"
#endif
	)
		throw std::runtime_error("capture.source.kind is unsupported by this build");
	const auto fallback = source.value("fallback", "reject");
	if (fallback != "reject" && fallback != "desktop_mirror")
		throw std::runtime_error("capture.source.fallback must be reject or desktop_mirror");
	const auto sourceResolution = CSX::ScreenshotPolicy::ResolveCaptureSource(
		requestedSourceKind, fallback, globals::game::isVR);
	if (!sourceResolution)
		throw CaptureDescriptorError(
			"source_unavailable", "capture.source.kind",
			"requested capture source or fallback is unavailable on this runtime");
	const std::string sourceKind(sourceResolution.resolved);
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (sourceKind == "clean_scene" && !a_feature.CanCaptureCleanScene())
		throw CaptureDescriptorError("source_unavailable", "capture.source.kind", "the flat pre-interface capture hook is unavailable");
#endif

	json outputs = capture.value("outputs", json::array());
	if (!outputs.is_array())
		throw std::runtime_error("capture outputs must be an array");
	if (outputs.empty() && useSettings)
		outputs = std::move(settingsOutputs);
	if (outputs.empty()) {
		outputs.push_back({
			{ "view", "source_native" },
			{ "dominantEye", a_feature.vrFramedDominantEye == vr::Eye_Right ? "right" : "left" },
			{ "encoding", { { "format", settingsUsePng ? "png" : "bmp" }, { "colourContract", "sdr_srgb" } } },
		});
	}
	if (outputs.empty() || outputs.size() > CSX::ScreenshotPolicy::MaximumOutputsPerFrame)
		throw std::runtime_error("capture outputs must contain 1 to 4 entries");
	static constexpr std::array views = {
		"source_native", "left_eye", "right_eye", "side_by_side", "framed_left", "framed_right", "framed_combined"
	};
	std::unordered_set<std::string> suffixes;
	for (auto& output : outputs) {
		if (!output.is_object())
			throw std::runtime_error("each capture output must be an object");
		const auto view = output.value("view", std::string("source_native"));
		if (std::find(views.begin(), views.end(), view) == views.end())
			throw std::runtime_error("capture output view is unsupported");
		if (sourceKind != "hmd_submission" && view != "source_native")
			throw std::runtime_error("flat capture sources support only source_native outputs");
		auto encoding = output.value("encoding", json::object());
		const auto format = encoding.value("format", std::string(useSettings && !settingsUsePng ? "bmp" : "png"));
		if (format != "png" && format != "bmp")
			throw std::runtime_error("encoding format must be png or bmp");
		if (encoding.value("colourContract", std::string("sdr_srgb")) != "sdr_srgb")
			throw std::runtime_error("only the sdr_srgb colour contract is supported");
		output["encoding"] = { { "format", format }, { "colourContract", "sdr_srgb" } };
		if (view.starts_with("framed_")) {
			if (output.contains("crop") && !output["crop"].is_null())
				throw std::runtime_error("framed views do not accept an additional crop");
			const auto resolution = output.value("resolution", std::string("4k"));
			if (resolution != "4k" && resolution != "native")
				throw std::runtime_error("framed resolution must be 4k or native");
			if (resolution == "native") {
				if (output.contains("width") || output.contains("height"))
					throw std::runtime_error("native framing derives dimensions from the submitted eye");
			} else {
				const bool legacySize = !output.contains("resolution") &&
				                        (output.value("width", json()) == 2560 || output.value("height", json()) == 1440);
				const uint32_t width = legacySize ? 2560 : CSX::ScreenshotPolicy::FramedWidth;
				const uint32_t height = legacySize ? 1440 : CSX::ScreenshotPolicy::FramedHeight;
				if ((output.contains("width") && (!output["width"].is_number() || output["width"] != width)) ||
					(output.contains("height") && (!output["height"].is_number() || output["height"] != height)))
					throw std::runtime_error("framed dimensions must be 3840 x 2160 or explicit legacy 2560 x 1440");
				output["width"] = width;
				output["height"] = height;
			}
		} else if (output.contains("width") || output.contains("height") || output.contains("resolution")) {
			throw std::runtime_error("custom resizing is not supported for native outputs");
		}
		if (output.contains("crop") && output["crop"].is_object()) {
			const auto& crop = output["crop"];
			const float x = crop.value("x", -1.0f);
			const float y = crop.value("y", -1.0f);
			const float width = crop.value("width", -1.0f);
			const float height = crop.value("height", -1.0f);
			if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(width) || !std::isfinite(height) ||
				x < 0.0f || y < 0.0f || width <= 0.0f || height <= 0.0f || x + width > 1.0f || y + height > 1.0f)
				throw std::runtime_error("output crop must be a finite normalized rectangle");
		}
		const auto suffix = output.value("nameSuffix", view);
		if (suffix.size() > 48 || !CSX::ScreenshotPolicy::IsSafeWindowsFilenameSegment(suffix) ||
			!suffixes.insert(CSX::ScreenshotPolicy::FilenameCollisionKey(suffix)).second)
			throw std::runtime_error("output nameSuffix values must be unique and path-safe");
		output["nameSuffix"] = suffix;
	}

	json destination = capture.value("destination", json::object());
	const auto policy = destination.value("policy", std::string("settings_default"));
	if (policy != "settings_default" && policy != "game_relative" && policy != "absolute")
		throw std::runtime_error("destination policy is unsupported");
	if (destination.value("overwrite", std::string("never")) != "never")
		throw std::runtime_error("version 1 never overwrites artifacts");
	if (destination.contains("baseName") && !destination["baseName"].is_null()) {
		const auto baseName = destination["baseName"].get<std::string>();
		if (baseName.size() > 96 || !CSX::ScreenshotPolicy::IsSafeWindowsFilenameSegment(baseName))
			throw std::runtime_error("destination.baseName is unsafe");
	}

	json tags = capture.value("tags", json::object());
	if (!tags.is_object() || tags.dump().size() > 4096 || tags.size() > 32)
		throw std::runtime_error("capture tags exceed the advertised bound");
	for (const auto& [key, value] : tags.items()) {
		if (key.size() > 64 || !value.is_string() || value.get_ref<const std::string&>().size() > 256)
			throw std::runtime_error("capture tags must be bounded string pairs");
	}

	const auto clipboard = capture.value("clipboard", a_feature.copyToClipboard ? "file_reference" : "none");
	if (clipboard != "none" && clipboard != "file_reference")
		throw std::runtime_error("capture.clipboard must be none or file_reference");

	json normalized = {
		{ "source", {
						{ "kind", sourceKind },
						{ "requestedKind", requestedSourceKind },
						{ "fallback", fallback },
						{ "fallbackApplied", sourceResolution.fallbackUsed },
						{ "fallbackReason", sourceResolution.fallbackUsed ?
												json("hmd_submission is unavailable on this runtime") :
												json(nullptr) },
					} },
		{ "outputs", outputs },
		{ "destination", {
							 { "policy", policy },
							 { "directory", destination.value("directory", json(nullptr)) },
							 { "baseName", destination.value("baseName", json(nullptr)) },
							 { "overwrite", "never" },
						 } },
		{ "clipboard", clipboard },
		{ "tags", std::move(tags) },
	};
	if (!a_sequenceSettings) {
		normalized["destination"]["resolvedDirectory"] = Util::PathToUtf8(ResolveDestinationDirectory(
			normalized, a_feature.screenshotPath, false));
	}
	return normalized;
}

ScreenshotApi::json ScreenshotApi::BuildSettings(const ScreenshotFeature& a_feature) const
{
	return {
		{ "Enabled", a_feature.IsRuntimeEnabled() },
		{ "Destination", { { "Policy", "settings_default" }, { "Directory", a_feature.screenshotPath }, { "Overwrite", "never" } } },
		{ "Encoding", { { "Format", a_feature.sdrUsePng ? "png" : "bmp" }, { "ColourContract", "sdr_srgb" } } },
		{ "Clipboard", a_feature.copyToClipboard ? "file_reference" : "none" },
		{ "VR", {
					{ "Source", SourceName(a_feature.vrCaptureSource) },
					{ "View", ViewName(a_feature) },
					{ "Eye", CaptureEyeName(a_feature.screenshotEye) },
					{ "DominantEye", a_feature.vrFramedDominantEye == vr::Eye_Right ? "right" : "left" },
					{ "FramedResolution", a_feature.vrFramedNativeResolution ? "native" : "4k" },
					{ "ApplyCrop", a_feature.applyCropToScreenshot },
				} },
		{ "Sequence", {
						  { "Destination", { { "Policy", "settings_default" }, { "Directory", a_feature.frameCapturePath }, { "Overwrite", "never" } } },
						  { "Encoding", { { "Format", a_feature.frameCaptureUsePng ? "png" : "bmp" }, { "ColourContract", "sdr_srgb" } } },
						  { "Eye", CaptureEyeName(a_feature.frameCaptureEye) },
						  { "FrameCount", a_feature.sequenceDefaults.frameCount },
						  { "Schedule", { { "Basis", "game_frames" }, { "IntervalFrames", a_feature.sequenceDefaults.intervalFrames } } },
						  { "Backpressure", { { "Policy", "skip" }, { "MaximumConsecutiveSkips", 10 } } },
						  { "FailurePolicy", "continue" },
						  { "Outputs", { { "SeparateEyes", a_feature.frameCaptureEye == ScreenshotFeature::CaptureEye::Both } } },
						  { "Packaging", { { "PreviewVideo", { { "Requested", a_feature.sequenceDefaults.writePreviewVideo }, { "FramesPerSecond", a_feature.sequenceDefaults.previewFramesPerSecond } } } } },
					  } },
	};
}

ScreenshotApi::json ScreenshotApi::ValidateSettingsPatch(const json& a_patch) const
{
	json errors = json::array();
	if (!a_patch.is_object())
		errors.push_back({ { "field", "patch" }, { "code", "wrong_type" }, { "message", "patch must be an object" } });
	auto checkUInt = [&errors](const json& object, std::string_view key, uint32_t min, uint32_t max, std::string_view path) {
		if (!object.contains(key))
			return;
		if (!object[key].is_number_unsigned() && !object[key].is_number_integer())
			errors.push_back({ { "field", path }, { "code", "wrong_type" } });
		else {
			const auto value = object[key].get<int64_t>();
			if (value < min || value > max)
				errors.push_back({ { "field", path }, { "code", "out_of_range" } });
		}
	};
	auto checkConfiguredDirectory = [&errors](
										const json& a_destination,
										std::string_view a_field,
										bool a_sequence) {
		if (!a_destination.contains("Directory") || !a_destination["Directory"].is_string())
			return;
		try {
			(void)ResolveConfiguredCaptureDirectory(
				std::filesystem::u8path(a_destination["Directory"].get<std::string>()),
				a_sequence);
		} catch (const std::exception& e) {
			errors.push_back({ { "field", a_field }, { "code", "unsafe_path" }, { "message", e.what() } });
		}
	};
	if (a_patch.is_object()) {
		if (a_patch.contains("Enabled") && !a_patch["Enabled"].is_boolean())
			errors.push_back({ { "field", "Enabled" }, { "code", "wrong_type" } });
		if (const auto destination = a_patch.find("Destination"); destination != a_patch.end()) {
			if (!destination->is_object()) {
				errors.push_back({ { "field", "Destination" }, { "code", "wrong_type" } });
			} else {
				if (destination->contains("Directory") && !(*destination)["Directory"].is_string())
					errors.push_back({ { "field", "Destination.Directory" }, { "code", "wrong_type" } });
				else
					checkConfiguredDirectory(*destination, "Destination.Directory", false);
				if (destination->contains("Policy") && (!(*destination)["Policy"].is_string() || (*destination)["Policy"] != "settings_default"))
					errors.push_back({ { "field", "Destination.Policy" }, { "code", "unsupported_value" } });
				if (destination->contains("Overwrite") && (!(*destination)["Overwrite"].is_string() || (*destination)["Overwrite"] != "never"))
					errors.push_back({ { "field", "Destination.Overwrite" }, { "code", "unsupported_value" } });
			}
		}
		if (const auto encoding = a_patch.find("Encoding"); encoding != a_patch.end()) {
			if (!encoding->is_object()) {
				errors.push_back({ { "field", "Encoding" }, { "code", "wrong_type" } });
			} else {
				if (encoding->contains("Format") && (!(*encoding)["Format"].is_string() || ((*encoding)["Format"] != "png" && (*encoding)["Format"] != "bmp")))
					errors.push_back({ { "field", "Encoding.Format" }, { "code", "unsupported_value" } });
				if (encoding->contains("ColourContract") && (!(*encoding)["ColourContract"].is_string() || (*encoding)["ColourContract"] != "sdr_srgb"))
					errors.push_back({ { "field", "Encoding.ColourContract" }, { "code", "unsupported_value" } });
			}
		}
		if (a_patch.contains("Clipboard") && (!a_patch["Clipboard"].is_string() ||
												 (a_patch["Clipboard"] != "none" && a_patch["Clipboard"] != "file_reference")))
			errors.push_back({ { "field", "Clipboard" }, { "code", "unsupported_value" } });
		if (const auto vr = a_patch.find("VR"); vr != a_patch.end()) {
			if (!vr->is_object()) {
				errors.push_back({ { "field", "VR" }, { "code", "wrong_type" } });
			} else if (vr->contains("Eye") &&
					   (!(*vr)["Eye"].is_string() ||
						   ((*vr)["Eye"] != "left" && (*vr)["Eye"] != "right" && (*vr)["Eye"] != "both"))) {
				errors.push_back({ { "field", "VR.Eye" }, { "code", "unsupported_value" } });
			}
			if (vr->is_object() && vr->contains("FramedResolution") &&
				(!(*vr)["FramedResolution"].is_string() ||
					((*vr)["FramedResolution"] != "4k" && (*vr)["FramedResolution"] != "native")))
				errors.push_back({ { "field", "VR.FramedResolution" }, { "code", "unsupported_value" } });
		}
		if (const auto seq = a_patch.find("Sequence"); seq != a_patch.end()) {
			if (!seq->is_object())
				errors.push_back({ { "field", "Sequence" }, { "code", "wrong_type" } });
			else {
				checkUInt(*seq, "FrameCount", 1, kMaximumSequenceFrames, "Sequence.FrameCount");
				if (seq->contains("Eye") &&
					(!(*seq)["Eye"].is_string() ||
						((*seq)["Eye"] != "left" && (*seq)["Eye"] != "right" && (*seq)["Eye"] != "both"))) {
					errors.push_back({ { "field", "Sequence.Eye" }, { "code", "unsupported_value" } });
				}
				if (const auto encoding = seq->find("Encoding"); encoding != seq->end()) {
					if (!encoding->is_object()) {
						errors.push_back({ { "field", "Sequence.Encoding" }, { "code", "wrong_type" } });
					} else {
						if (encoding->contains("Format") &&
							(!(*encoding)["Format"].is_string() ||
								((*encoding)["Format"] != "png" && (*encoding)["Format"] != "bmp"))) {
							errors.push_back({ { "field", "Sequence.Encoding.Format" }, { "code", "unsupported_value" } });
						}
						if (encoding->contains("ColourContract") &&
							(!(*encoding)["ColourContract"].is_string() || (*encoding)["ColourContract"] != "sdr_srgb")) {
							errors.push_back({ { "field", "Sequence.Encoding.ColourContract" }, { "code", "unsupported_value" } });
						}
					}
				}
				if (const auto destination = seq->find("Destination"); destination != seq->end()) {
					if (!destination->is_object()) {
						errors.push_back({ { "field", "Sequence.Destination" }, { "code", "wrong_type" } });
					} else {
						if (destination->contains("Directory") && !(*destination)["Directory"].is_string())
							errors.push_back({ { "field", "Sequence.Destination.Directory" }, { "code", "wrong_type" } });
						else
							checkConfiguredDirectory(*destination, "Sequence.Destination.Directory", true);
						if (destination->contains("Policy") && (!(*destination)["Policy"].is_string() || (*destination)["Policy"] != "settings_default"))
							errors.push_back({ { "field", "Sequence.Destination.Policy" }, { "code", "unsupported_value" } });
						if (destination->contains("Overwrite") && (!(*destination)["Overwrite"].is_string() || (*destination)["Overwrite"] != "never"))
							errors.push_back({ { "field", "Sequence.Destination.Overwrite" }, { "code", "unsupported_value" } });
					}
				}
				if (seq->contains("Schedule")) {
					if (!(*seq)["Schedule"].is_object())
						errors.push_back({ { "field", "Sequence.Schedule" }, { "code", "wrong_type" } });
					else {
						checkUInt((*seq)["Schedule"], "IntervalFrames", 1, 1000000, "Sequence.Schedule.IntervalFrames");
						if ((*seq)["Schedule"].contains("Basis") && (!(*seq)["Schedule"]["Basis"].is_string() || (*seq)["Schedule"]["Basis"] != "game_frames"))
							errors.push_back({ { "field", "Sequence.Schedule.Basis" }, { "code", "unsupported_value" } });
					}
				}
				if (seq->contains("Outputs")) {
					if (!(*seq)["Outputs"].is_object())
						errors.push_back({ { "field", "Sequence.Outputs" }, { "code", "wrong_type" } });
					else if ((*seq)["Outputs"].contains("SeparateEyes") && !(*seq)["Outputs"]["SeparateEyes"].is_boolean())
						errors.push_back({ { "field", "Sequence.Outputs.SeparateEyes" }, { "code", "wrong_type" } });
				}
				if (seq->contains("Packaging")) {
					if (!(*seq)["Packaging"].is_object()) {
						errors.push_back({ { "field", "Sequence.Packaging" }, { "code", "wrong_type" } });
					} else if ((*seq)["Packaging"].contains("PreviewVideo")) {
						const auto& preview = (*seq)["Packaging"]["PreviewVideo"];
						if (!preview.is_object()) {
							errors.push_back({ { "field", "Sequence.Packaging.PreviewVideo" }, { "code", "wrong_type" } });
						} else {
							if (preview.contains("Requested") && !preview["Requested"].is_boolean())
								errors.push_back({ { "field", "Sequence.Packaging.PreviewVideo.Requested" }, { "code", "wrong_type" } });
							checkUInt(preview, "FramesPerSecond", 1, 240, "Sequence.Packaging.PreviewVideo.FramesPerSecond");
						}
					}
				}
			}
		}
	}
	return { { "valid", errors.empty() }, { "errors", std::move(errors) }, { "normalizedPatch", a_patch } };
}

void ScreenshotApi::ApplySettingsPatch(ScreenshotFeature& a_feature, const json& a_patch) const
{
	if (a_patch.contains("Enabled"))
		a_feature.SetEnabled(a_patch["Enabled"].get<bool>());
	if (a_patch.contains("Destination") && a_patch["Destination"].is_object() && a_patch["Destination"].contains("Directory"))
		a_feature.screenshotPath = a_patch["Destination"]["Directory"].get<std::string>();
	if (a_patch.contains("Encoding") && a_patch["Encoding"].is_object() && a_patch["Encoding"].contains("Format"))
		a_feature.sdrUsePng = a_patch["Encoding"]["Format"].get<std::string>() != "bmp";
	if (a_patch.contains("Clipboard"))
		a_feature.copyToClipboard = a_patch["Clipboard"].get<std::string>() == "file_reference";
	if (a_patch.contains("VR") && a_patch["VR"].is_object() && a_patch["VR"].contains("Eye"))
		a_feature.screenshotEye = CaptureEyeFromName(a_patch["VR"]["Eye"].get<std::string>());
	if (a_patch.contains("VR") && a_patch["VR"].is_object() && a_patch["VR"].contains("FramedResolution"))
		a_feature.vrFramedNativeResolution = a_patch["VR"]["FramedResolution"] == "native";
	if (const auto seq = a_patch.find("Sequence"); seq != a_patch.end() && seq->is_object()) {
		if (seq->contains("Destination") && (*seq)["Destination"].is_object() && (*seq)["Destination"].contains("Directory"))
			a_feature.frameCapturePath = (*seq)["Destination"]["Directory"].get<std::string>();
		if (seq->contains("FrameCount"))
			a_feature.sequenceDefaults.frameCount = (*seq)["FrameCount"].get<uint32_t>();
		if (seq->contains("Encoding") && (*seq)["Encoding"].is_object() && (*seq)["Encoding"].contains("Format"))
			a_feature.frameCaptureUsePng = (*seq)["Encoding"]["Format"].get<std::string>() != "bmp";
		if (seq->contains("Eye")) {
			a_feature.frameCaptureEye = CaptureEyeFromName((*seq)["Eye"].get<std::string>());
			a_feature.sequenceDefaults.saveSeparateEyes =
				a_feature.frameCaptureEye == ScreenshotFeature::CaptureEye::Both;
		}
		if (seq->contains("Schedule") && (*seq)["Schedule"].is_object() && (*seq)["Schedule"].contains("IntervalFrames"))
			a_feature.sequenceDefaults.intervalFrames = (*seq)["Schedule"]["IntervalFrames"].get<uint32_t>();
		if (seq->contains("Outputs") && (*seq)["Outputs"].is_object() && (*seq)["Outputs"].contains("SeparateEyes")) {
			const bool separateEyes = (*seq)["Outputs"]["SeparateEyes"].get<bool>();
			a_feature.sequenceDefaults.saveSeparateEyes = separateEyes;
			if (!seq->contains("Eye"))
				a_feature.frameCaptureEye = separateEyes ? ScreenshotFeature::CaptureEye::Both : ScreenshotFeature::CaptureEye::Left;
		}
		a_feature.sequenceDefaults.saveSeparateEyes =
			a_feature.frameCaptureEye == ScreenshotFeature::CaptureEye::Both;
		if (seq->contains("Packaging") && (*seq)["Packaging"].is_object() && (*seq)["Packaging"].contains("PreviewVideo")) {
			const auto& preview = (*seq)["Packaging"]["PreviewVideo"];
			if (preview.contains("Requested"))
				a_feature.sequenceDefaults.writePreviewVideo = preview["Requested"].get<bool>();
			if (preview.contains("FramesPerSecond"))
				a_feature.sequenceDefaults.previewFramesPerSecond = preview["FramesPerSecond"].get<uint32_t>();
		}
	}
}

ScreenshotApi::json ScreenshotApi::BuildCapabilities(const ScreenshotFeature& a_feature) const
{
	json sources = { "desktop_mirror" };
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (a_feature.CanCaptureCleanScene())
		sources.push_back("clean_scene");
#else
	(void)a_feature;
#endif
	if (globals::game::isVR)
		sources.push_back("hmd_submission");
	return {
		{ "schema", "urn:csx:devbench:screenshot:1" },
#ifdef DEVBENCH_BRIDGE_ENABLED
		{ "nrCaptureDiagnostics", { { "schemaVersion", 1 }, { "location", "actual.captureDiagnostics" },
									  { "retention", "capture_owned_until_terminal_then_immutable" }, { "cpuOnly", true },
									  { "maximumPinnedMeasurementBatches", Util::kCaptureRetentionCapacity },
									  { "maximumPinnedExposures", Util::kCaptureRetentionCapacity } } },
		{ "burst", { { "maximumFrames", ScreenshotBurst::MaximumFrames }, { "maximumBytes", ScreenshotBurst::MaximumBytes },
					   { "maximumRegions", ScreenshotBurst::MaximumRegions }, { "nativeRegionAtlas", true }, { "deferredEncoding", true }, { "deferredReadback", true } } },
#endif
		{ "readback", { { "owner", "render_thread" }, { "maximumBytesPerPresent", CSX::ScreenshotReadback::BytesPerPresent },
						  { "progressTimeoutMs", CSX::ScreenshotReadback::ProgressTimeout.count() },
						  { "maximumActiveMs", std::chrono::duration_cast<std::chrono::milliseconds>(CSX::ScreenshotReadback::TotalTimeout).count() },
						  { "storagePreparation", "worker" }, { "encodingStartsAfterReadback", true } } },
		{ "sources", std::move(sources) },
		{ "views", { "source_native", "left_eye", "right_eye", "side_by_side", "framed_left", "framed_right", "framed_combined" } },
		{ "formats", { "png", "bmp" } },
		{ "framing", { { "resolutions", { "4k", "native" } }, { "defaultResolution", "4k" },
						 { "width", CSX::ScreenshotPolicy::FramedWidth }, { "height", CSX::ScreenshotPolicy::FramedHeight },
						 { "nativeSize", "selected_eye_crop_or_bounded_combined_central_density_at_least_4k" },
						 { "maximumDimension", CSX::ScreenshotPolicy::MaximumFramedDimension } } },
		{ "colourContracts", { "sdr_srgb" } },
		{ "scheduleBases", { "game_frames", "wall_clock" } },
		{ "pathPolicies", { "settings_default", "game_relative", "absolute" } },
		{ "optional", {
						  { "separateEyeArtifacts", true },
						  { "nrCaptureEvidenceSchemaVersion", 1 },
						  { "clipboardFileReference", true },
						  { "previewVideo", { { "available", false }, { "encoders", json::array() }, { "runsAfterFrameFinalization", true } } },
					  } },
		{ "limits", {
						{ "activeSourceCaptures", 1 },
						{ "outstandingCaptureJobs", 2 },
						{ "maximumOutputsPerCaptureJob", CSX::ScreenshotPolicy::MaximumOutputsPerFrame },
						{ "pendingOperations", CSX::ScreenshotPolicy::MaximumPendingOperations },
						{ "destinationPreparationJobs", CSX::ScreenshotPolicy::MaximumPreparationJobs },
						{ "manifestPublicationJobs", CSX::ScreenshotPolicy::MaximumManifestJobs },
						{ "partialManifestPublicationJobs", CSX::ScreenshotPolicy::MaximumPartialManifestJobs },
						{ "retiredManifestSnapshotsBeforeAdmissionCloses", CSX::ScreenshotPolicy::MaximumRetiredManifestSnapshots },
						{ "maximumOutputsPerFrame", 4 },
						{ "maximumSequenceFrames", kMaximumSequenceFrames },
						{ "maximumSequenceDurationMs", CSX::ScreenshotPolicy::MaximumSequenceDurationMs },
						{ "maximumSequenceSpanFrames", CSX::ScreenshotPolicy::MaximumSequenceSpanFrames },
						{ "maximumRetainedTerminalRequests", kMaximumRequests },
						{ "maximumRetainedEvents", kMaximumEvents },
						{ "retentionSeconds", std::chrono::duration_cast<std::chrono::seconds>(kRetention).count() },
					} },
	};
}

ScreenshotApi::json ScreenshotApi::BuildStatus(const ScreenshotFeature& a_feature) const
{
	// Snapshot feature-owned locks before the journal lock. Capture transitions
	// deliberately acquire them in the opposite phase and then publish events.
	const auto activeRequestId = a_feature.GetActiveCaptureRequestId();
	const auto outstandingCaptureJobs = a_feature.GetOutstandingCaptureJobCount();
	auto journal = service.JournalStatus();
	std::lock_guard lock(mutex);
	json last = nullptr;
	for (auto it = requestOrder.rbegin(); it != requestOrder.rend(); ++it) {
		if (const auto found = requests.find(*it); found != requests.end() && IsTerminal(found->second.state)) {
			last = { { "requestId", found->second.requestId }, { "state", found->second.state }, { "terminalUtc", found->second.terminalUtc } };
			break;
		}
	}
	std::size_t pending = 0;
	std::size_t activeSequences = 0;
	for (const auto& [_, record] : requests)
		if (!IsTerminal(record.state))
			++pending;
	for (const auto& [_, sequence] : sequences)
		if (!sequence.finalizing)
			++activeSequences;
	journal["retainedRequests"] = requests.size();
	json ioWorkers;
	{
		std::scoped_lock workerLock(preparationWorkerState->mutex, manifestWorkerState->mutex);
		ioWorkers = {
			{ "independentLanes", true },
			{ "destinationPreparationOutstanding", preparationWorkerState->outstanding },
			{ "manifestPublicationOutstanding", manifestWorkerState->outstanding },
			{ "retiredManifestSnapshots", manifestWorkerState->retiredChildren.size() },
			{ "destinationPreparationAdmissionClosed", preparationWorkerState->stopRequested },
			{ "manifestPublicationAdmissionClosed", manifestWorkerState->stopRequested },
		};
	}
	return {
		{ "feature", { { "loaded", a_feature.loaded }, { "enabled", a_feature.IsRuntimeEnabled() }, { "settingsSchemaVersion", 2 } } },
		{ "sourceReadiness", {
								 { "desktopPresentObserved", globals::state && globals::state->frameCount != 0 },
								 { "openVrSubmitHookInstalled", globals::game::isVR },
								 { "lastAcceptedEyeFrame", nullptr },
								 { "loadingMenuOpen", globals::state && globals::state->isLoadingMenuOpen },
							 } },
		{ "dispatcher", {
							{ "activeAcquisitionRequestId", activeRequestId.empty() ? json(nullptr) : json(activeRequestId) },
							{ "pendingOperations", pending },
							{ "queuedManualCaptures", manualDispatchQueue.size() },
							{ "queuedSequenceFrames", sequenceDispatchQueue.size() },
							{ "activeSequences", activeSequences },
						} },
		{ "worker", { { "outstandingCaptureJobs", outstandingCaptureJobs }, { "captureJobCapacity", 2 }, { "completedArtifacts", completedArtifacts }, { "failedArtifacts", failedArtifacts } } },
		{ "journal", std::move(journal) },
		{ "ioWorkers", std::move(ioWorkers) },
		{ "lastTerminalRequest", std::move(last) },
	};
}

bool ScreenshotApi::IsSequenceRecording() const
{
	std::lock_guard lock(mutex);
	return std::any_of(sequences.begin(), sequences.end(), [](const auto& entry) {
		const auto& sequence = entry.second;
		return !sequence.preparationPending && sequence.directoryLease &&
		       !sequence.finalizing && !sequence.stopRequested && !sequence.cancelRequested &&
		       sequence.nextOrdinal <= sequence.frameCount;
	});
}

ScreenshotApi::json ScreenshotApi::MakeEnvelope(const json& a_request, bool a_ok) const
{
	return service.MakeEnvelope(a_request, a_ok);
}

ScreenshotApi::json ScreenshotApi::MakeError(const json& a_request, std::string_view a_code, std::string_view a_message, std::string_view a_phase, bool a_retryable, std::string_view a_field, std::string_view a_requestId) const
{
	return service.MakeError(a_request, a_code, a_message, a_phase, a_retryable, a_field, a_requestId);
}

ScreenshotApi::RequestRecord& ScreenshotApi::CreateRequestLocked(std::string a_kind, const json& a_request, json a_effective, std::string a_parentRequestId, uint32_t a_sequenceOrdinal, std::string a_requestId)
{
	RequestRecord record;
	record.requestId = a_requestId.empty() ? CSX::Api::ServiceFoundation::NewId() : std::move(a_requestId);
	record.kind = std::move(a_kind);
	record.state = "accepted";
	record.clientId = a_request.value("clientId", std::string("internal"));
	record.commandId = a_request.value("commandId", CSX::Api::ServiceFoundation::NewId());
	record.parentRequestId = std::move(a_parentRequestId);
	record.sequenceOrdinal = a_sequenceOrdinal;
	record.acceptedUtc = CSX::Api::ServiceFoundation::TimestampUtc();
	record.requested = a_request;
	record.effective = std::move(a_effective);
	const json* effectiveSource = nullptr;
	if (const auto source = record.effective.find("source");
		source != record.effective.end() && source->is_object()) {
		effectiveSource = &*source;
	} else if (const auto capture = record.effective.find("capture");
		capture != record.effective.end() && capture->is_object()) {
		if (const auto captureSource = capture->find("source");
			captureSource != capture->end() && captureSource->is_object()) {
			effectiveSource = &*captureSource;
		}
	}
	if (effectiveSource && effectiveSource->value("fallbackApplied", false)) {
		const auto requested = effectiveSource->value("requestedKind", std::string{});
		const auto resolved = effectiveSource->value("kind", std::string{});
		const auto reason = effectiveSource->value("fallbackReason", std::string("source fallback was applied"));
		record.warnings.push_back({ { "code", "source_fallback" }, { "message", reason } });
		record.actual["fallbacks"].push_back({ { "reason", reason } });
		record.actual["source"] = {
			{ "requested", requested },
			{ "resolved", resolved },
			{ "kind", resolved },
			{ "fallbackApplied", true },
			{ "fallbackReason", reason },
		};
	}
	if (record.kind != "sequence" && record.effective.contains("outputs") && record.effective["outputs"].is_array())
		record.expectedArtifacts = std::max(1u, static_cast<uint32_t>(record.effective["outputs"].size()));
	const auto id = record.requestId;
	auto [it, inserted] = requests.emplace(id, std::move(record));
	if (!inserted)
		throw std::runtime_error("duplicate screenshot request identity");
	requestOrder.push_back(id);
	AppendEventLocked(it->second, "request.accepted");
	if (it->second.actual.value("source", json::object()).value("fallbackApplied", false))
		AppendEventLocked(it->second, "source.fallback", it->second.actual["source"]);
	TrimLocked();
	return it->second;
}

void ScreenshotApi::AppendEventLocked(RequestRecord& a_record, std::string_view a_type, json a_payload)
{
	CSX::Screenshot::AppendRequestEvent(service, a_record, a_type, std::move(a_payload));
}

void ScreenshotApi::TransitionLocked(RequestRecord& a_record, std::string a_state, std::string_view a_eventType, json a_payload)
{
	const Util::JsonCleanupGuard payloadCleanup(a_payload);
	if (IsTerminal(a_record.state))
		return;
	if (!IsTerminal(a_state)) {
		AppendEventLocked(a_record, a_eventType, std::move(a_payload));
		a_record.state.swap(a_state);
		return;
	}
	a_record.state.swap(a_state);
	a_record.terminalAt = std::chrono::steady_clock::now();
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (a_record.referenceCompletion && a_record.referenceNotificationOrder == 0)
		a_record.referenceNotificationOrder = nextReferenceNotificationOrder++;
#endif
	try {
#ifdef DEVBENCH_BRIDGE_ENABLED
		CSX::ScreenshotPolicy::FinalizeNeuralDiagnostics(a_record.diagnosticSnapshot, a_record.actual);
#endif
		a_record.terminalUtc = CSX::Api::ServiceFoundation::TimestampUtc();
		AppendEventLocked(a_record, a_eventType, std::move(a_payload));
	} catch (...) {
		// Committed terminal state must retire its child even when reporting fails.
		if (!a_record.completionFailure)
			a_record.completionFailure = std::current_exception();
		FinishSequenceChildLocked(a_record);
		throw;
	}
	FinishSequenceChildLocked(a_record);
}

ScreenshotApi::json ScreenshotApi::MakeReceipt(const RequestRecord& a_record) const
{
	json receipt = json::object();
	const Util::JsonCleanupGuard receiptCleanup(receipt);
	receipt["requestId"] = a_record.requestId;
	receipt["kind"] = a_record.kind;
	receipt["state"] = a_record.state;
	receipt["clientId"] = a_record.clientId;
	receipt["commandId"] = a_record.commandId;
	receipt["acceptedUtc"] = a_record.acceptedUtc;
	receipt["terminalUtc"] = a_record.terminalUtc.empty() ? json(nullptr) : json(a_record.terminalUtc);
	Util::CopyJsonInto(receipt["requested"], a_record.requested);
	Util::CopyJsonInto(receipt["effective"], a_record.effective);
	Util::CopyJsonInto(receipt["actual"], a_record.actual);
	Util::CopyJsonInto(receipt["artifacts"], a_record.artifacts);
	Util::CopyJsonInto(receipt["warnings"], a_record.warnings);
	Util::CopyJsonInto(receipt["errors"], a_record.errors);
	Util::CopyJsonInto(receipt["error"], a_record.error);
	receipt["acknowledged"] = a_record.acknowledged;
	Util::PopulateJsonObject(receipt["artifactProgress"], [&](json& progress) {
		progress["expected"] = a_record.expectedArtifacts;
		progress["terminal"] = a_record.terminalArtifacts;
		progress["successful"] = a_record.successfulArtifacts;
	});
	if (!a_record.parentRequestId.empty()) {
		receipt["parentRequestId"] = a_record.parentRequestId;
		receipt["sequenceOrdinal"] = a_record.sequenceOrdinal;
	}
	auto appendFailure = [&](const std::exception_ptr& failure, std::string_view code, std::string_view phase) {
		if (!failure)
			return;
		std::string message = "unknown exception";
		try {
			std::rethrow_exception(failure);
		} catch (const std::exception& error) {
			message = error.what();
		} catch (...) {
			message = "unknown exception";
		}
		json error = json::object();
		const Util::JsonCleanupGuard errorCleanup(error);
		error["code"] = code;
		error["message"] = message;
		error["phase"] = phase;
		Util::AppendJsonCopy(receipt["errors"], error);
		if (receipt["error"].is_null())
			receipt["error"].swap(error);
	};
	appendFailure(a_record.completionFailure, "request_completion_failed", "completion");
	appendFailure(a_record.finalizationFailure, "sequence_finalization_failed", "packaging");
	appendFailure(a_record.finalizationJournalFailure, "finalization_journal_failed", "journal");
	appendFailure(a_record.referenceNotificationFailure, "reference_notification_deferred", "notification");
	return json(std::move(receipt));
}

ScreenshotApi::json ScreenshotApi::MakeSequenceReceipt(const RequestRecord& a_record, const SequenceRecord* a_sequence) const
{
	auto receipt = MakeReceipt(a_record);
	const Util::JsonCleanupGuard cleanup(receipt);
	if (!a_sequence)
		return json(std::move(receipt));
	Util::PopulateJsonObject(receipt["counts"], [&](json& counts) {
		counts["requested"] = a_sequence->frameCount;
		counts["scheduled"] = a_sequence->scheduled;
		counts["acquired"] = a_sequence->acquired;
		counts["written"] = a_sequence->written;
		counts["dropped"] = a_sequence->dropped;
		counts["failed"] = a_sequence->failed;
		counts["cancelled"] = a_sequence->cancelled;
		counts["inFlight"] = a_sequence->inFlight;
	});
	Util::PopulateJsonObject(receipt["manifest"], [&](json& manifest) {
		manifest["partialPath"] = a_sequence->frameManifest && !a_sequence->partialManifestPath.empty() ?
		                              json(Util::PathToUtf8(a_sequence->partialManifestPath)) :
		                              json(nullptr);
		manifest["finalPath"] = a_sequence->frameManifest &&
		                                a_sequence->packaging["frameManifest"].value("state", std::string{}) == "written" ?
		                            json(Util::PathToUtf8(a_sequence->finalManifestPath)) :
		                            json(nullptr);
	});
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (a_sequence->burst) {
		auto& continuity = receipt["continuity"];
		continuity = a_sequence->continuity.Receipt(a_sequence->frameCount,
			a_sequence->written == a_sequence->frameCount && a_sequence->failed == 0 && a_sequence->cancelled == 0 && !a_sequence->cancelRequested);
		receipt["bufferedPayloadBytes"] = a_sequence->burst.payloadBytes;
	}
#endif
	Util::CopyJsonInto(receipt["packaging"], a_sequence->packaging);
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (a_sequence->providerRunId != 0) {
		Util::CopyJsonInto(receipt["captureProvider"], a_sequence->providerPublication);
		receipt["captureProvider"]["runId"] = a_sequence->providerRunId;
		receipt["captureProvider"]["done"] = !HasPendingWorkLocked(a_record);
	}
#endif
	return json(std::move(receipt));
}

ScreenshotApi::json ScreenshotApi::LookupReceiptLocked(std::string_view a_requestId) const
{
	const auto found = requests.find(std::string(a_requestId));
	if (found == requests.end())
		return nullptr;
	const auto sequence = sequences.find(found->second.requestId);
	return MakeSequenceReceipt(found->second, sequence == sequences.end() ? nullptr : &sequence->second);
}

void ScreenshotApi::TrimLocked()
{
	const auto now = std::chrono::steady_clock::now();
	auto canTrim = [this](const RequestRecord& record) {
		if (HasPendingWorkLocked(record))
			return false;
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (record.referenceCompletion)
			return false;
#endif
		return true;
	};

	auto eraseRequest = [this](auto position) {
		const auto id = *position;
		requests.erase(id);
		if (auto sequence = sequences.find(id);
			sequence != sequences.end() && sequence->second.manifestChildren) {
			std::lock_guard workerLock(manifestWorkerState->mutex);
			manifestWorkerState->retiredChildren.push_back(std::move(sequence->second.manifestChildren));
			manifestWorkerState->condition.notify_one();
		}
		sequences.erase(id);
		std::erase(sequenceOrder, id);
		if (!sequenceOrder.empty())
			sequenceCursor %= sequenceOrder.size();
		else
			sequenceCursor = 0;
		service.ForgetRequest(id);
		return requestOrder.erase(position);
	};
	for (auto position = requestOrder.begin(); position != requestOrder.end();) {
		const auto found = requests.find(*position);
		if (found == requests.end()) {
			position = requestOrder.erase(position);
			continue;
		}
		const bool expired = IsTerminal(found->second.state) && found->second.terminalAt != std::chrono::steady_clock::time_point{} &&
		                     now - found->second.terminalAt >= kRetention;
		if (canTrim(found->second) && (found->second.acknowledged || expired))
			position = eraseRequest(position);
		else
			++position;
	}
	while (requestOrder.size() > kMaximumRequests) {
		auto position = std::find_if(requestOrder.begin(), requestOrder.end(), [this, &canTrim](const std::string& id) {
			const auto found = requests.find(id);
			return found == requests.end() || canTrim(found->second);
		});
		if (position == requestOrder.end())
			break;
		eraseRequest(position);
	}
	service.Trim();
}

bool ScreenshotApi::HasPendingWorkLocked(const RequestRecord& a_record) const
{
	if (!IsTerminal(a_record.state))
		return true;
	const auto sequence = sequences.find(a_record.requestId);
	return sequence != sequences.end() && sequence->second.inFlight != 0;
}

std::size_t ScreenshotApi::CountPendingOperationsLocked() const
{
	return std::ranges::count_if(requests, [this](const auto& entry) {
		return entry.second.kind != "sequence_frame" && HasPendingWorkLocked(entry.second);
	});
}

void ScreenshotApi::OnSourceWaiting(
	std::string_view a_requestId,
	std::string_view a_actualSourceKind)
{
	std::lock_guard lock(mutex);
	if (auto found = requests.find(std::string(a_requestId)); found != requests.end() && !IsTerminal(found->second.state)) {
		auto& actualSource = found->second.actual["source"];
		if (!actualSource.is_object())
			actualSource = found->second.effective.value("source", json::object());
		actualSource["kind"] = a_actualSourceKind;
		TransitionLocked(found->second, "waiting_source", "source.waiting");
	}
}

void ScreenshotApi::OnSourceAcquired(std::string_view a_requestId, json a_acquisition)
{
	const auto now = std::chrono::steady_clock::now();
	const auto monotonicUs = static_cast<uint64_t>(
		std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count());
	std::lock_guard lock(mutex);
	if (auto found = requests.find(std::string(a_requestId));
		found != requests.end() && !IsTerminal(found->second.state) && !found->second.sourceAcquired) {
		auto& record = found->second;
		record.sourceAcquired = true;
		a_acquisition["monotonicTimestampUs"] = monotonicUs;
		a_acquisition["utcTimestamp"] = CSX::Api::ServiceFoundation::TimestampUtc();
		if (record.kind == "sequence_frame") {
			a_acquisition["schedule"] = {
				{ "basis", record.scheduleBasis },
				{ "requestedEngineFrame", record.scheduledEngineFrame },
				{ "requestedMonotonicTimestampUs", record.scheduledTimestampUs },
				{ "requestedUtc", record.scheduledUtc },
				{ "latenessFrames", a_acquisition.value("engineFrame", 0ull) >= record.scheduledEngineFrame ?
										a_acquisition.value("engineFrame", 0ull) - record.scheduledEngineFrame :
										0ull },
				{ "latenessUs", monotonicUs >= record.scheduledTimestampUs ?
									monotonicUs - record.scheduledTimestampUs :
									0ull },
			};
		}
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (auto parent = sequences.find(record.parentRequestId); parent != sequences.end() && parent->second.burst) {
			auto& sequence = parent->second;
			sequence.activeChildRequestId.clear();
			const auto cycle = a_acquisition.at("compositorCycle");
			if (sequence.burstSource.is_null())
				sequence.burstSource = a_acquisition.at("planes");
			else if (sequence.burstSource != a_acquisition.at("planes"))
				sequence.continuity.Fail("source_changed_during_burst");
			if (!sequence.continuity.Observe(a_acquisition.at("engineFrame").get<uint64_t>(),
					cycle.is_null() ? std::nullopt : std::optional(cycle.get<uint64_t>())))
				sequence.stopRequested = true;
		}
#endif
		record.actual["acquisition"] = a_acquisition;
#ifdef DEVBENCH_BRIDGE_ENABLED
		const auto evidence = a_acquisition.value("nrEvidence", json::object());
		const auto transaction = evidence.is_object() && evidence.contains("sourceTransactionId") &&
		                                 evidence.at("sourceTransactionId").is_number_unsigned() ?
		                             evidence.at("sourceTransactionId").get<uint64_t>() :
		                             0;
		const auto publication = evidence.is_object() && evidence.contains("publicationSequence") &&
		                                 evidence.at("publicationSequence").is_number_unsigned() ?
		                             evidence.at("publicationSequence").get<uint64_t>() :
		                             0;
		try {
			record.diagnosticSnapshot = CSX::ScreenshotPolicy::RetainNeuralDiagnostics(evidence,
				transaction && publication ? globals::features::upscaling.PinNeuralExecutionDiagnostics(transaction, publication) : CSX::ScreenshotPolicy::DiagnosticSnapshot{});
		} catch (...) {
			record.actual["captureDiagnostics"] = { { "schemaVersion", 1 }, { "finalized", true }, { "available", false }, { "reason", "companion_retention_failed" } };
		}
#endif
		AppendEventLocked(record, "source.acquired", std::move(a_acquisition));
	}
}

void ScreenshotApi::OnSourceFallback(
	std::string_view a_requestId,
	std::string_view a_reason,
	std::string_view a_actualSourceKind)
{
	std::lock_guard lock(mutex);
	if (auto found = requests.find(std::string(a_requestId)); found != requests.end()) {
		found->second.warnings.push_back({ { "code", "source_fallback" }, { "message", a_reason } });
		found->second.actual["fallbacks"].push_back({ { "reason", a_reason } });
		found->second.actual["source"]["fallbackApplied"] = true;
		found->second.actual["source"]["fallbackReason"] = a_reason;
		if (!a_actualSourceKind.empty())
			found->second.actual["source"]["kind"] = a_actualSourceKind;
		AppendEventLocked(found->second, "source.fallback", { { "reason", a_reason } });
	}
}

void ScreenshotApi::OnArtifactQueued(std::string_view a_requestId, const std::filesystem::path& a_path)
{
	std::lock_guard lock(mutex);
	if (auto found = requests.find(std::string(a_requestId)); found != requests.end() && !IsTerminal(found->second.state)) {
		TransitionLocked(found->second, "queued", "artifact.queued", { { "path", Util::PathToUtf8(a_path) } });
	}
}

void ScreenshotApi::OnArtifactEncoding(std::string_view a_requestId)
{
	std::lock_guard lock(mutex);
	if (auto found = requests.find(std::string(a_requestId)); found != requests.end() && !IsTerminal(found->second.state))
		TransitionLocked(found->second, "encoding", "artifact.encoding");
}

void ScreenshotApi::OnArtifactTerminal(
	std::string_view a_requestId,
	bool a_success,
	const std::filesystem::path& a_path,
	std::string_view a_error,
	json a_actual,
	std::optional<CSX::ScreenshotStorage::CommittedArtifact> a_committedArtifact)
{
	const Util::JsonCleanupGuard actualCleanup(a_actual);
	bool accounted = false;
	try {
		if (a_requestId.empty())
			return;
		bool artifactSucceeded = a_success;
		std::string artifactError(a_error);
		json artifact = nullptr;
		const Util::JsonCleanupGuard artifactCleanup(artifact);
		std::shared_ptr<CSX::ScreenshotStorage::DirectoryLease> sequenceDirectoryLease;
		{
			std::lock_guard lock(mutex);
			const auto found = requests.find(std::string(a_requestId));
			if (found == requests.end() || IsTerminal(found->second.state))
				return;
			if (found->second.kind == "sequence_frame") {
				if (const auto sequence = sequences.find(found->second.parentRequestId); sequence != sequences.end())
					sequenceDirectoryLease = sequence->second.directoryLease;
			}
		}
		if (artifactSucceeded && !HasCompleteArtifactProvenance(a_actual)) {
			artifactSucceeded = false;
			artifactError = "the committed artifact is missing required actual output provenance";
		}
		if (artifactSucceeded) {
			try {
				if (sequenceDirectoryLease)
					sequenceDirectoryLease->VerifyDirectChild(a_path);
				if (!a_committedArtifact)
					throw std::runtime_error("the screenshot producer did not transfer committed-file custody");
				artifact = DescribeCommittedArtifact(a_path, *a_committedArtifact);
			} catch (const std::exception& error) {
				artifactSucceeded = false;
				artifactError = error.what();
			}
		}
		std::lock_guard lock(mutex);
		const auto found = requests.find(std::string(a_requestId));
		if (found == requests.end() || IsTerminal(found->second.state))
			return;
		auto& record = found->second;
		if (record.terminalArtifacts >= record.expectedArtifacts)
			return;
		++record.terminalArtifacts;
		accounted = true;
		std::optional<std::filesystem::path> relativeSequencePath;
		if (artifactSucceeded && record.kind == "sequence_frame") {
			if (sequenceDirectoryLease)
				relativeSequencePath = CSX::ScreenshotPolicy::RelativeContainedArtifactPath(
					sequenceDirectoryLease->Path(), std::filesystem::absolute(a_path).lexically_normal());
			if (!relativeSequencePath) {
				artifactSucceeded = false;
				artifactError = "the committed sequence artifact escaped its sequence directory";
			}
		}
		if (artifactSucceeded) {
			json committedArtifact;
			const Util::JsonCleanupGuard committedCleanup(committedArtifact);
			Util::CopyJsonInto(committedArtifact, artifact);
			if (relativeSequencePath)
				committedArtifact["path"] = Util::PathToUtf8(*relativeSequencePath);
			Util::CopyJsonInto(committedArtifact["actual"], a_actual);
			Util::AppendJsonCopy(record.artifacts, committedArtifact);
			Util::AppendJsonCopy(record.actual["artifacts"], a_actual);
			++record.successfulArtifacts;
			++completedArtifacts;
			AppendEventLocked(record, "artifact.written", std::move(committedArtifact));
		} else {
			++failedArtifacts;
			json error = json::object();
			const Util::JsonCleanupGuard errorCleanup(error);
			error["code"] = "artifact_failed";
			error["message"] = artifactError.empty() ? "screenshot artifact failed" : artifactError;
			error["phase"] = "encoding";
			error["path"] = a_path.empty() ? json(nullptr) : json(Util::PathToUtf8(a_path));
			Util::AppendJsonCopy(record.errors, error);
			if (record.error.is_null())
				Util::CopyJsonInto(record.error, error);
			AppendEventLocked(record, "artifact.failed", std::move(error));
		}
		if (record.terminalArtifacts < record.expectedArtifacts)
			return;

		if (record.completionFailure) {
			FailRequestCompletionLocked(record, record.completionFailure);
			return;
		}
		const bool allSucceeded = record.successfulArtifacts == record.expectedArtifacts;
		std::string terminal;
		if (record.cancelRequested)
			terminal = record.successfulArtifacts == 0 ? "cancelled" : "cancelled_partial";
		else if (!allSucceeded)
			terminal = record.successfulArtifacts == 0 ? "failed" : "failed_partial";
		else
			terminal = record.warnings.empty() ? "completed" : "completed_with_warnings";
		TransitionLocked(record, terminal, "request.terminal");
	} catch (...) {
		const auto failure = std::current_exception();
		std::lock_guard lock(mutex);
		const auto found = std::find_if(requests.begin(), requests.end(), [&](const auto& entry) {
			return entry.first == a_requestId;
		});
		if (found == requests.end())
			return;
		auto& record = found->second;
		if (!record.completionFailure)
			record.completionFailure = failure;
		if (!accounted && !IsTerminal(record.state) && record.terminalArtifacts < record.expectedArtifacts)
			++record.terminalArtifacts;
		if (record.terminalArtifacts >= record.expectedArtifacts || IsTerminal(record.state))
			FailRequestCompletionLocked(record, failure);
	}
}

void ScreenshotApi::OnSourceTerminal(std::string_view a_requestId, std::string_view a_state, std::string_view a_error)
{
	if (a_requestId.empty())
		return;
	std::lock_guard lock(mutex);
	const auto found = std::find_if(requests.begin(), requests.end(), [&](const auto& entry) {
		return entry.first == a_requestId;
	});
	if (found == requests.end() || IsTerminal(found->second.state))
		return;
	FinishSourceLocked(found->second, a_state, a_error);
}

void ScreenshotApi::FinishSourceLocked(RequestRecord& a_record, std::string_view a_state, std::string_view a_error)
{
	if (a_record.cancelRequested && a_state == "dropped") {
		a_state = "cancelled";
		a_error = "client_requested";
	}
	try {
		Util::CopyJsonInto(a_record.error, nullptr);
		if (!a_error.empty())
			Util::PopulateJsonObject(a_record.error, [&](json& error) {
				error["code"] = a_error;
				error["message"] = a_error;
				error["phase"] = "source";
			});
		json reason = json::object();
		const Util::JsonCleanupGuard reasonCleanup(reason);
		reason["reason"] = a_error;
		if (!a_record.error.is_null())
			Util::AppendJsonCopy(a_record.errors, a_record.error);
		if (a_error == "source_timeout") {
			json payload;
			const Util::JsonCleanupGuard cleanup(payload);
			Util::CopyJsonInto(payload, reason);
			AppendEventLocked(a_record, "source.timeout", std::move(payload));
		}
		if (a_record.kind == "sequence_frame" &&
			(a_state == "dropped" || a_error == "source_busy" || a_error == "encoder_backpressure")) {
			json payload;
			const Util::JsonCleanupGuard cleanup(payload);
			Util::CopyJsonInto(payload, reason);
			AppendEventLocked(a_record, "sequence.frame_dropped", std::move(payload));
		}
		std::string terminal(a_state);
		TransitionLocked(a_record, std::move(terminal), "request.terminal", std::move(reason));
	} catch (...) {
		FailRequestCompletionLocked(a_record, std::current_exception());
	}
}

void ScreenshotApi::FailRequestCompletionLocked(RequestRecord& a_record, std::exception_ptr a_failure) noexcept
{
	if (!a_record.completionFailure)
		a_record.completionFailure = std::move(a_failure);
	if (!IsTerminal(a_record.state))
		a_record.state.swap(a_record.successfulArtifacts == 0 ? a_record.failureState : a_record.partialFailureState);
	a_record.terminalAt = std::chrono::steady_clock::now();
	a_record.terminalArtifacts = a_record.expectedArtifacts;
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (a_record.referenceCompletion && a_record.referenceNotificationOrder == 0)
		a_record.referenceNotificationOrder = nextReferenceNotificationOrder++;
#endif
	FinishSequenceChildLocked(a_record);
}

void ScreenshotApi::FinishSequenceChildLocked(RequestRecord& a_child) noexcept
{
	if (a_child.parentRequestId.empty() || a_child.sequenceFinished)
		return;
	a_child.sequenceFinished = true;
	const auto sequenceIt = sequences.find(a_child.parentRequestId);
	if (sequenceIt == sequences.end())
		return;
	auto& sequence = sequenceIt->second;
	if (sequence.inFlight > 0)
		--sequence.inFlight;
	if (sequence.activeChildRequestId == a_child.requestId)
		sequence.activeChildRequestId.clear();
	if (a_child.sourceAcquired)
		++sequence.acquired;
	if (a_child.successfulArtifacts != 0) {
		++sequence.written;
		sequence.consecutiveSkips = 0;
	}
	std::string_view primaryErrorCode;
	if (a_child.error.is_object()) {
		const auto code = a_child.error.find("code");
		if (code != a_child.error.end() && code->is_string())
			primaryErrorCode = code->get_ref<const json::string_t&>();
	}
	if (a_child.state == "dropped" || primaryErrorCode == "source_busy" || primaryErrorCode == "encoder_backpressure") {
		++sequence.dropped;
		++sequence.consecutiveSkips;
	} else if (a_child.state == "cancelled" || a_child.state == "cancelled_partial") {
		++sequence.cancelled;
	} else if (a_child.state == "failed" || a_child.state == "failed_partial") {
		++sequence.failed;
	}
	const auto parentIt = requests.find(sequence.requestId);
	if (sequence.finalizing && (parentIt == requests.end() || IsTerminal(parentIt->second.state))) {
		ReleaseSequenceStorageLocked(sequence);
		return;
	}
	try {
		json completedChild = json::object();
		const Util::JsonCleanupGuard childCleanup(completedChild);
		completedChild["ordinal"] = a_child.sequenceOrdinal;
		completedChild["requestId"] = a_child.requestId;
		completedChild["state"] = a_child.state;
		completedChild["scheduledEngineFrame"] = a_child.scheduledEngineFrame;
		completedChild["scheduledTimestampUs"] = a_child.scheduledTimestampUs;
		Util::CopyJsonInto(completedChild["requested"], a_child.requested);
		Util::CopyJsonInto(completedChild["effective"], a_child.effective);
		Util::CopyJsonInto(completedChild["actual"], a_child.actual);
		Util::CopyJsonInto(completedChild["artifacts"], a_child.artifacts);
		Util::CopyJsonInto(completedChild["warnings"], a_child.warnings);
		Util::CopyJsonInto(completedChild["errors"], a_child.errors);
		Util::CopyJsonInto(completedChild["error"], a_child.error);
		const bool childUsedFallback = std::ranges::any_of(a_child.warnings, [](const json& warning) {
			return warning.value("code", std::string{}) == "source_fallback";
		});
		auto node = std::make_shared<ManifestChildNode>();
		node->previous = sequence.manifestChildren;
		node->fallbacksPresent = childUsedFallback || (node->previous && node->previous->fallbacksPresent);
		node->child.swap(completedChild);
		sequence.manifestChildren = std::move(node);
		++sequence.childCount;
		const bool childSucceeded = a_child.state == "completed" || a_child.state == "completed_with_warnings";
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (sequence.burst && !childSucceeded) {
			sequence.continuity.Fail(primaryErrorCode.empty() ? a_child.state : primaryErrorCode);
			sequence.stopRequested = true;
		}
#endif
		if ((sequence.failurePolicy == "abort" && !childSucceeded) ||
			(sequence.backpressurePolicy == "abort" && sequence.dropped != 0) ||
			(sequence.maximumConsecutiveSkips != 0 && sequence.consecutiveSkips >= sequence.maximumConsecutiveSkips)) {
			sequence.stopRequested = true;
		}
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (sequence.providerRunId != 0) {
			auto& parent = requests.at(sequence.requestId);
			if ((a_child.state == "failed" || a_child.state == "failed_partial") && !a_child.error.is_null()) {
				Util::AppendJsonCopy(parent.errors, a_child.error);
				if (parent.error.is_null())
					Util::CopyJsonInto(parent.error, a_child.error);
			}
			const auto now = std::chrono::steady_clock::now();
			if (parent.referenceCompletion && now - sequence.lastProviderProgress >= std::chrono::milliseconds(250)) {
				try {
					auto receipt = MakeSequenceReceipt(parent, &sequence);
					const Util::JsonCleanupGuard receiptCleanup(receipt);
					auto status = CSX::Screenshot::ProviderBurstStatus(receipt);
					const Util::JsonCleanupGuard statusCleanup(status);
					providerProgress.emplace_back();
					try {
						providerProgress.back().completion = parent.referenceCompletion;
					} catch (...) {
						providerProgress.pop_back();
						throw;
					}
					providerProgress.back().receipt.swap(status);
					sequence.lastProviderProgress = now;
				} catch (...) {
					parent.referenceNotificationFailure = std::current_exception();
				}
			}
		}
#endif
		if (sequence.childCount >= sequence.nextCheckpointChildCount) {
			QueueSequenceManifestLocked(sequence, false);
			sequence.nextCheckpointChildCount = std::min<std::size_t>(
				kMaximumSequenceFrames,
				sequence.nextCheckpointChildCount * 2);
		}
		TryFinalizeSequenceLocked(sequence);
	} catch (...) {
		if (!a_child.completionFailure)
			a_child.completionFailure = std::current_exception();
		FailSequenceFinalizationLocked(sequence, std::current_exception());
	}
}

void ScreenshotApi::TryFinalizeSequenceLocked(SequenceRecord& a_sequence)
{
	if (a_sequence.preparationPending)
		return;
	const bool schedulingComplete = a_sequence.nextOrdinal > a_sequence.frameCount;
	if (!(schedulingComplete || a_sequence.stopRequested || a_sequence.cancelRequested) || a_sequence.inFlight != 0)
		return;
	if (a_sequence.finalizing)
		return;
	try {
		const auto parent = requests.find(a_sequence.requestId);
		if (parent == requests.end() || IsTerminal(parent->second.state)) {
			a_sequence.finalizing = true;
			ReleaseSequenceStorageLocked(a_sequence);
			return;
		}
		TransitionLocked(parent->second, "finalizing", "sequence.finalizing");
		a_sequence.finalizing = true;
		if (a_sequence.frameManifest)
			QueueSequenceManifestLocked(a_sequence, true);
		else
			FinalizeSequenceLocked(a_sequence, nullptr);
	} catch (...) {
		FailSequenceFinalizationLocked(a_sequence, std::current_exception());
	}
}

void ScreenshotApi::FailSequenceFinalizationLocked(SequenceRecord& a_sequence, std::exception_ptr a_failure) noexcept
{
	a_sequence.finalizing = true;
	a_sequence.stopRequested = true;
	ReleaseSequenceStorageLocked(a_sequence);
	if (const auto parent = requests.find(a_sequence.requestId); parent != requests.end()) {
		auto& record = parent->second;
		if (!record.finalizationFailure) {
			record.finalizationFailure = std::move(a_failure);
			record.state.swap(a_sequence.written == 0 ? record.failureState : record.partialFailureState);
		}
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (record.referenceCompletion && record.referenceNotificationOrder == 0)
			record.referenceNotificationOrder = nextReferenceNotificationOrder++;
#endif
		record.terminalAt = std::chrono::steady_clock::now();
		record.terminalArtifacts = record.expectedArtifacts;
	}
}

void ScreenshotApi::ReleaseSequenceStorageLocked(SequenceRecord& a_sequence) noexcept
{
	if (a_sequence.inFlight != 0)
		return;
	a_sequence.directoryLease.reset();
#ifdef DEVBENCH_BRIDGE_ENABLED
	a_sequence.providerBurst.reset();
#endif
}

void ScreenshotApi::FinalizeSequenceLocked(
	SequenceRecord& a_sequence,
	const ManifestResult* a_manifestResult)
{
	try {
		const auto parent = requests.find(a_sequence.requestId);
		if (parent == requests.end() || IsTerminal(parent->second.state)) {
			ReleaseSequenceStorageLocked(a_sequence);
			return;
		}
		const bool manifestWritten = !a_sequence.frameManifest ||
		                             (a_manifestResult && a_manifestResult->success);
		bool frameManifestWritten = manifestWritten;
#ifdef DEVBENCH_BRIDGE_ENABLED
		const bool hasProvider = a_sequence.providerRunId != 0;
		if (hasProvider)
			frameManifestWritten = a_manifestResult && a_manifestResult->artifact.is_object();
#endif
		if (a_sequence.frameManifest) {
			parent->second.expectedArtifacts = 1;
			parent->second.terminalArtifacts = 1;
			parent->second.successfulArtifacts = 0;
			if (frameManifestWritten) {
				Util::AppendJsonCopy(parent->second.artifacts, a_manifestResult->artifact);
				++parent->second.successfulArtifacts;
			}
			if (!manifestWritten) {
				Util::PopulateJsonObject(parent->second.error, [&](json& error) {
					error["code"] = "manifest_failed";
					error["message"] = a_manifestResult ? a_manifestResult->error : "final manifest was not committed";
					error["phase"] = "packaging";
				});
				Util::AppendJsonCopy(parent->second.errors, parent->second.error);
			}
		}
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (hasProvider) {
			Util::PopulateJsonObject(a_sequence.packaging["captureManifest"], [&](json& manifest) {
				manifest["requested"] = true;
				manifest["state"] = manifestWritten ? "written" : "failed";
				if (manifestWritten)
					manifest["path"] = Util::PathToUtf8(a_sequence.providerBurst->manifestPath);
				else
					Util::CopyJsonInto(manifest["error"], parent->second.error);
			});
			parent->second.expectedArtifacts = 2;
			parent->second.terminalArtifacts = 2;
			if (manifestWritten) {
				Util::AppendJsonCopy(parent->second.artifacts, a_manifestResult->providerArtifact);
				++parent->second.successfulArtifacts;
				Util::CopyJsonInto(a_sequence.providerPublication, a_manifestResult->providerArtifact);
				a_sequence.providerPublication["manifestPath"] = Util::PathToUtf8(a_sequence.providerBurst->manifestPath);
			}
		}
#endif
		std::string terminal;
		if (!manifestWritten)
			terminal = a_sequence.written == 0 ? "failed" : "failed_partial";
		else if (a_sequence.cancelRequested)
			terminal = a_sequence.written == 0 ? "cancelled" : "cancelled_partial";
		else if (a_sequence.stopRequested)
			terminal = "stopped";
		else if (a_sequence.failed != 0)
			terminal = a_sequence.written == 0 ? "failed" : "failed_partial";
		else if (a_sequence.dropped != 0 || !parent->second.warnings.empty() ||
				 a_sequence.packaging["previewVideo"].value("state", std::string{}) == "unsupported")
			terminal = "completed_with_warnings";
		else
			terminal = "completed";
		json terminalPayload = json::object();
		const Util::JsonCleanupGuard terminalCleanup(terminalPayload);
		terminalPayload["manifestPath"] = a_sequence.frameManifest && frameManifestWritten ? json(Util::PathToUtf8(a_sequence.finalManifestPath)) : json(nullptr);
		TransitionLocked(parent->second, std::move(terminal), "request.terminal", std::move(terminalPayload));
		ReleaseSequenceStorageLocked(a_sequence);
	} catch (...) {
		FailSequenceFinalizationLocked(a_sequence, std::current_exception());
	}
}

void ScreenshotApi::QueueSequenceManifestLocked(SequenceRecord& a_sequence, bool a_final)
{
	if (!a_sequence.frameManifest)
		return;
	try {
		json packaging;
		const Util::JsonCleanupGuard packagingCleanup(packaging);
		Util::CopyJsonInto(packaging, a_sequence.packaging);
		Util::PopulateJsonObject(packaging["frameManifest"], [&](json& manifest) {
			manifest["requested"] = true;
			manifest["state"] = a_final ? "written" : "partial";
			manifest["path"] = Util::PathToUtf8(a_final ? a_sequence.finalManifestPath : a_sequence.partialManifestPath);
		});
		const auto parent = requests.find(a_sequence.requestId);
		const auto updatedUtc = CSX::Api::ServiceFoundation::TimestampUtc();
		if (parent == requests.end())
			throw std::runtime_error("manifest request is no longer retained");
		std::string terminalOutcome;
		if (a_sequence.cancelRequested)
			terminalOutcome = a_sequence.written == 0 ? "cancelled" : "cancelled_partial";
		else if (a_sequence.stopRequested)
			terminalOutcome = "stopped";
		else if (a_sequence.failed != 0)
			terminalOutcome = a_sequence.written == 0 ? "failed" : "failed_partial";
		else if (a_sequence.dropped != 0 ||
				 (parent != requests.end() && !parent->second.warnings.empty()) ||
				 a_sequence.packaging["previewVideo"].value("state", std::string{}) == "unsupported")
			terminalOutcome = "completed_with_warnings";
		else
			terminalOutcome = "completed";
		const bool fallbacksPresent = a_sequence.manifestChildren &&
		                              a_sequence.manifestChildren->fallbacksPresent;
		ManifestJob job;
		const Util::JsonCleanupGuard headerCleanup(job.header);
		job.requestId = a_sequence.requestId;
		job.generation = a_sequence.manifestGeneration + 1;
		job.final = a_final;
		job.destination = a_final ? a_sequence.finalManifestPath : a_sequence.partialManifestPath;
		job.partialPath = a_sequence.partialManifestPath;
		job.directoryLease = a_sequence.directoryLease;
		job.children = a_sequence.manifestChildren;
		Util::PopulateJsonObject(job.header["contract"], [&](json& contract) {
			contract["name"] = "csx.screenshot";
			contract["major"] = kContractMajor;
			contract["minor"] = kContractMinor;
			contract["schemaRevision"] = kSchemaRevision;
		});
		auto& producer = job.header["producer"];
		producer = BuildProvenance::GetProducer();
		job.header["sessionId"] = service.SessionId();
		job.header["requestId"] = a_sequence.requestId;
		job.header["state"] = a_final ? "final" : "partial";
		job.header["terminalOutcome"] = a_final ? json(terminalOutcome) : json(nullptr);
		Util::PopulateJsonObject(job.header["client"], [&](json& client) {
			client["clientId"] = parent->second.clientId;
			client["commandId"] = parent->second.commandId;
		});
		job.header["acceptedUtc"] = parent->second.acceptedUtc;
		job.header["completedUtc"] = a_final ? json(updatedUtc) : json(nullptr);
		Util::CopyJsonInto(job.header["requested"], a_sequence.requested);
		Util::CopyJsonInto(job.header["effective"], a_sequence.effective);
		Util::PopulateJsonObject(job.header["actual"], [&](json& actual) {
			actual["children"] = a_sequence.childCount;
			actual["fallbacksPresent"] = fallbacksPresent;
		});
		Util::PopulateJsonObject(job.header["counts"], [&](json& counts) {
			counts["requested"] = a_sequence.frameCount;
			counts["scheduled"] = a_sequence.scheduled;
			counts["acquired"] = a_sequence.acquired;
			counts["written"] = a_sequence.written;
			counts["dropped"] = a_sequence.dropped;
			counts["failed"] = a_sequence.failed;
			counts["cancelled"] = a_sequence.cancelled;
			counts["inFlight"] = a_sequence.inFlight;
		});
		Util::CopyJsonInto(job.header["warnings"], parent->second.warnings);
		Util::CopyJsonInto(job.header["errors"], parent->second.errors);
		job.header["packaging"].swap(packaging);
		job.header["updatedUtc"] = updatedUtc;
#ifdef DEVBENCH_BRIDGE_ENABLED
		job.providerBurst = a_final ? a_sequence.providerBurst : nullptr;
		if (a_sequence.burst) {
			auto& continuity = job.header["continuity"];
			continuity = a_sequence.continuity.Receipt(a_sequence.frameCount,
				a_sequence.written == a_sequence.frameCount && a_sequence.failed == 0 && a_sequence.cancelled == 0 && !a_sequence.cancelRequested);
		}
#endif
		json queuedEvent = json::object();
		const Util::JsonCleanupGuard queuedEventCleanup(queuedEvent);
		queuedEvent["generation"] = job.generation;
		queuedEvent["final"] = a_final;
		queuedEvent["path"] = Util::PathToUtf8(job.destination);
		const auto state = manifestWorkerState;
		CSX::Screenshot::AdmitManifestJob(*state, a_sequence, std::move(job), service,
			parent->second, std::move(queuedEvent));
		state->condition.notify_one();
	} catch (...) {
		const auto failure = std::current_exception();
		a_sequence.manifestAdmissionFailure = failure;
		if (a_final)
			FailSequenceFinalizationLocked(a_sequence, failure);
		try {
			std::string message = "manifest admission failed";
			try {
				std::rethrow_exception(failure);
			} catch (const std::exception& error) {
				message = error.what();
			} catch (...) {
				message = "manifest admission failed with an unknown exception";
			}
			Util::PopulateJsonObject(a_sequence.packaging["frameManifest"], [&](json& manifest) {
				manifest["requested"] = true;
				manifest["state"] = "failed";
				manifest["error"] = message;
			});
			if (auto parent = requests.find(a_sequence.requestId); parent != requests.end()) {
				json payload = json::object();
				const Util::JsonCleanupGuard payloadCleanup(payload);
				payload["generation"] = a_sequence.manifestGeneration;
				payload["final"] = a_final;
				payload["path"] = Util::PathToUtf8(a_final ? a_sequence.finalManifestPath : a_sequence.partialManifestPath);
				payload["error"] = message;
				AppendEventLocked(parent->second, "packaging.failed", std::move(payload));
			}
		} catch (...) {
			a_sequence.manifestReportingFailure = std::current_exception();
			if (auto parent = requests.find(a_sequence.requestId); parent != requests.end())
				parent->second.finalizationJournalFailure = a_sequence.manifestReportingFailure;
		}
	}
}

void ScreenshotApi::DrainWorkerResultsLocked()
{
	std::list<DirectoryPreparationJob> prepared;
	std::deque<ManifestResult> completed;
	{
		std::lock_guard workerLock(manifestWorkerState->mutex);
		completed.swap(manifestWorkerState->results);
		manifestWorkerState->outstanding -= completed.size();
	}
	{
		std::lock_guard workerLock(preparationWorkerState->mutex);
		prepared.swap(preparationWorkerState->preparationResults);
		preparationWorkerState->outstanding -= prepared.size();
	}
	for (auto& result : prepared) {
		const Util::JsonCleanupGuard captureCleanup(result.capture);
#ifdef DEVBENCH_BRIDGE_ENABLED
		std::optional<Util::JsonCleanupGuard> providerCleanup;
		if (result.requestedProvider)
			providerCleanup.emplace(result.requestedProvider->options);
#endif
		const auto sequence = sequences.find(result.requestId);
		if (sequence == sequences.end())
			continue;
		auto& record = sequence->second;
		record.preparationPending = false;
		try {
			auto parent = requests.find(result.requestId);
			if (parent == requests.end() || IsTerminal(parent->second.state))
				continue;
			if (record.cancelRequested || record.stopRequested || result.cancelled) {
#ifdef DEVBENCH_BRIDGE_ENABLED
				if (record.providerRunId != 0)
					record.packaging["captureManifest"]["state"] = "cancelled";
#endif
				record.finalizing = true;
				if (record.frameManifest) {
					Util::PopulateJsonObject(record.packaging["frameManifest"], [&](json& manifest) {
						manifest["requested"] = true;
						manifest["state"] = "cancelled";
						manifest["path"] = nullptr;
					});
					parent->second.terminalArtifacts = parent->second.expectedArtifacts;
				}
				json payload = json::object();
				const Util::JsonCleanupGuard cleanup(payload);
				payload["manifestPath"] = nullptr;
				const auto state = record.stopRequested && !record.cancelRequested ? "stopped" : "cancelled";
				TransitionLocked(parent->second, state, "request.terminal", std::move(payload));
				continue;
			}
			bool hasPreparedDestination = result.success && result.directoryLease;
#ifdef DEVBENCH_BRIDGE_ENABLED
			if (record.providerRunId != 0)
				hasPreparedDestination = hasPreparedDestination && result.provider && result.provider->manifestDirectory &&
				                         result.provider->runId == record.providerRunId;
#endif
			if (!hasPreparedDestination) {
				std::string errorMessage = "sequence destination preparation failed";
				try {
					if (result.failure)
						std::rethrow_exception(result.failure);
				} catch (const std::exception& error) {
					errorMessage = error.what();
				} catch (...) {
					errorMessage = "sequence destination preparation failed with an unknown exception";
				}
#ifdef DEVBENCH_BRIDGE_ENABLED
				if (record.providerRunId != 0)
					record.packaging["captureManifest"]["state"] = "failed";
#endif
				record.finalizing = true;
				Util::PopulateJsonObject(parent->second.error, [&](json& error) {
					error["code"] = "destination_unavailable";
					error["message"] = errorMessage;
					error["phase"] = "preparation";
					error["field"] = "sequence.capture.destination";
				});
				Util::AppendJsonCopy(parent->second.errors, parent->second.error);
				if (record.frameManifest) {
					Util::PopulateJsonObject(record.packaging["frameManifest"], [&](json& manifest) {
						manifest["requested"] = true;
						manifest["state"] = "failed";
						manifest["path"] = nullptr;
						Util::CopyJsonInto(manifest["error"], parent->second.error);
					});
					parent->second.terminalArtifacts = parent->second.expectedArtifacts;
				}
				json payload = json::object();
				const Util::JsonCleanupGuard cleanup(payload);
				payload["manifestPath"] = nullptr;
				Util::CopyJsonInto(payload["error"], parent->second.error);
				TransitionLocked(parent->second, "failed", "sequence.preparation_failed", std::move(payload));
				continue;
			}
			record.capture.swap(result.capture);
			Util::CopyJsonInto(record.effective["capture"], record.capture);
			record.directoryLease = std::move(result.directoryLease);
			record.directory = record.directoryLease->Path();
			record.partialManifestPath = record.directory / "sequence.json.partial";
			record.finalManifestPath = record.directory / "sequence.json";
#ifdef DEVBENCH_BRIDGE_ENABLED
			if (result.provider) {
				record.providerBurst = std::move(result.provider);
				const auto name = record.providerBurst->options.at("prefix").get<std::string>() + "_csx_" + record.requestId + ".json";
				record.finalManifestPath = record.directory / name;
				record.partialManifestPath = record.directory / (name + ".partial");
			}
#endif
			Util::CopyJsonInto(parent->second.effective["capture"], record.capture);
			json preparedPayload = json::object();
			const Util::JsonCleanupGuard preparedCleanup(preparedPayload);
			preparedPayload["frameCount"] = record.frameCount;
			preparedPayload["manifestPath"] = Util::PathToUtf8(record.partialManifestPath);
			if (record.stopRequested || record.cancelRequested)
				AppendEventLocked(parent->second, "sequence.prepared", std::move(preparedPayload));
			else
				TransitionLocked(parent->second, "running", "sequence.started", std::move(preparedPayload));
			if (!record.stopRequested && !record.cancelRequested)
				QueueSequenceManifestLocked(record, false);
			TryFinalizeSequenceLocked(record);
		} catch (...) {
			FailSequenceFinalizationLocked(record, std::current_exception());
		}
	}
	for (auto& result : completed) {
		const Util::JsonCleanupGuard artifactCleanup(result.artifact);
#ifdef DEVBENCH_BRIDGE_ENABLED
		const Util::JsonCleanupGuard providerArtifactCleanup(result.providerArtifact);
#endif
		const auto sequence = sequences.find(result.requestId);
		if (sequence == sequences.end())
			continue;
		auto& record = sequence->second;
		try {
			if (auto parent = requests.find(result.requestId); parent != requests.end()) {
				json payload = json::object();
				const Util::JsonCleanupGuard payloadCleanup(payload);
				payload["generation"] = result.generation;
				payload["final"] = result.final;
				payload["path"] = Util::PathToUtf8(result.destination);
				payload["error"] = result.success ? json(nullptr) : json(result.error);
				AppendEventLocked(parent->second, result.success ? "packaging.completed" : "packaging.failed", std::move(payload));
			}
		} catch (...) {
			record.manifestReportingFailure = std::current_exception();
			if (auto parent = requests.find(result.requestId); parent != requests.end())
				parent->second.finalizationJournalFailure = std::current_exception();
		}
		try {
			if (result.final && result.generation != record.finalManifestGeneration)
				continue;
			bool sequenceManifestWritten = result.success;
#ifdef DEVBENCH_BRIDGE_ENABLED
			if (result.final && record.providerRunId != 0)
				sequenceManifestWritten = result.artifact.is_object();
#endif
			if (result.final || (result.success && result.generation <= record.manifestGeneration)) {
				json packaging = json::object();
				const Util::JsonCleanupGuard packagingCleanup(packaging);
				packaging["requested"] = true;
				packaging["state"] = result.final ? (sequenceManifestWritten ? "written" : "failed") : "partial";
				if (sequenceManifestWritten)
					packaging["path"] = Util::PathToUtf8(result.destination);
				else
					packaging["error"] = result.error;
				record.packaging["frameManifest"].swap(packaging);
			} else if (!result.success) {
				logger::warn("Screenshot partial manifest checkpoint failed: {}", result.error);
			}
			if (result.final)
				FinalizeSequenceLocked(record, &result);
		} catch (...) {
			if (result.final)
				FailSequenceFinalizationLocked(record, std::current_exception());
			else
				record.manifestReportingFailure = std::current_exception();
		}
	}
}

ScreenshotApi::DueFrame ScreenshotApi::CreateSequenceFrameLocked(
	SequenceRecord& a_sequence, uint64_t a_engineFrame, std::chrono::steady_clock::time_point a_now)
{
	DueFrame dueFrame;
	dueFrame.parentRequestId = a_sequence.requestId;
	dueFrame.childRequestId = CSX::Api::ServiceFoundation::NewId();
	dueFrame.ordinal = a_sequence.nextOrdinal++;
	dueFrame.capture = a_sequence.capture;
	const auto requestedEngineFrame = a_sequence.clock.nextFrame;
	const auto requestedWallClock = a_sequence.clock.nextTime;
	dueFrame.capture["destination"] = {
		{ "policy", "absolute" },
		{ "directory", Util::PathToUtf8(a_sequence.directory) },
		{ "baseName", std::format("frame_{:06}", dueFrame.ordinal) },
		{ "overwrite", "never" },
	};
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (a_sequence.providerBurst) {
		dueFrame.capture["providerOutputPath"] = Util::PathToUtf8(a_sequence.directory /
																  CSX::Screenshot::ProviderFrameName(a_sequence.providerBurst->options.at("prefix").get<std::string>(), dueFrame.ordinal));
	}
#endif
	++a_sequence.scheduled;
	++a_sequence.inFlight;
	a_sequence.clock.Advance(a_sequence.intervalFrames, a_sequence.intervalMs);
	json childRequest = {
		{ "action", "capture" },
		{ "clientId", "sequence:" + a_sequence.requestId },
		{ "commandId", std::format("frame:{}", dueFrame.ordinal) },
		{ "contractMajor", kContractMajor },
	};
	auto& child = CreateRequestLocked("sequence_frame", childRequest, dueFrame.capture, a_sequence.requestId, dueFrame.ordinal, dueFrame.childRequestId);
	child.scheduleBasis = a_sequence.scheduleBasis;
	child.scheduledEngineFrame = a_sequence.scheduleBasis == "game_frames" ? requestedEngineFrame : a_engineFrame;
	child.scheduledTimestampUs = static_cast<uint64_t>(
		std::chrono::duration_cast<std::chrono::microseconds>(
			(a_sequence.scheduleBasis == "wall_clock" ? requestedWallClock : a_now).time_since_epoch())
			.count());
	child.scheduledUtc = a_sequence.scheduleBasis == "wall_clock" ?
	                         TimestampUtcAt(std::chrono::time_point_cast<std::chrono::system_clock::duration>(
								 std::chrono::system_clock::now() + (requestedWallClock - a_now))) :
	                         CSX::Api::ServiceFoundation::TimestampUtc();
	AppendEventLocked(child, "sequence.frame_scheduled", {
															 { "ordinal", dueFrame.ordinal },
															 { "requestedEngineFrame", child.scheduledEngineFrame },
															 { "monotonicTimestampUs", child.scheduledTimestampUs },
														 });
	return dueFrame;
}

std::optional<ScreenshotApi::DueFrame> ScreenshotApi::PrepareDueFrameLocked(
	uint64_t a_engineFrame, std::chrono::steady_clock::time_point a_now)
{
	const auto sequenceCount = sequenceOrder.size();
	uint32_t slots = 0;
	for (std::size_t checked = 0; checked < sequenceCount; ++checked) {
		if (sequenceOrder.empty() || slots >= CSX::ScreenshotPolicy::MaximumSequenceSlotsPerTick)
			break;
		sequenceCursor %= sequenceOrder.size();
		const auto sequenceId = sequenceOrder[sequenceCursor];
		sequenceCursor = (sequenceCursor + 1) % sequenceOrder.size();
		const auto found = sequences.find(sequenceId);
		if (found == sequences.end())
			continue;
		auto& sequence = found->second;
		if (sequence.preparationPending || !sequence.directoryLease)
			continue;
		const bool gameFrames = sequence.scheduleBasis == "game_frames";
		while (!sequence.finalizing && !sequence.stopRequested && !sequence.cancelRequested &&
			   sequence.nextOrdinal <= sequence.frameCount && slots < CSX::ScreenshotPolicy::MaximumSequenceSlotsPerTick &&
			   sequence.clock.Due(gameFrames, a_engineFrame, a_now)) {
			const bool missed = CSX::ScreenshotPolicy::SequenceClock::Missed(gameFrames,
				sequence.clock.nextFrame, sequence.clock.nextTime, sequence.intervalMs, a_engineFrame, a_now);
			const bool sourceBusy =
#ifdef DEVBENCH_BRIDGE_ENABLED
				sequence.burst ? !sequence.activeChildRequestId.empty() :
#endif
								 sequence.inFlight != 0;
			auto frame = CreateSequenceFrameLocked(sequence, a_engineFrame, a_now);
			++slots;
			if (missed || sourceBusy) {
				FinishSourceLocked(requests.at(frame.childRequestId), "dropped",
					missed ? "missed_cadence" : "encoder_backpressure");
				continue;
			}
			sequence.activeChildRequestId = frame.childRequestId;
			return frame;
		}
	}
	return std::nullopt;
}

std::vector<std::pair<std::string, std::string>> ScreenshotApi::UpdateSequenceClocksLocked(
	uint64_t a_engineFrame, std::chrono::steady_clock::time_point a_now)
{
	std::vector<std::pair<std::string, std::string>> interruptions;
	std::optional<bool> paused;
	for (auto& [_, sequence] : sequences) {
		if (sequence.preparationPending || !sequence.directoryLease || sequence.finalizing || sequence.stopRequested || sequence.cancelRequested ||
			(sequence.nextOrdinal > sequence.frameCount && sequence.activeChildRequestId.empty()))
			continue;
		if (!paused)
			paused = (globals::state && globals::state->isLoadingMenuOpen) ||
			         (globals::game::ui && globals::game::ui->GameIsPaused());
		std::string reason;
		if (!sequence.clock.Observe(a_engineFrame, a_now, *paused, sequence.startDelayFrames, sequence.startDelayMs)) {
			reason = "sequence_clock_regressed";
			sequence.stopRequested = true;
#ifdef DEVBENCH_BRIDGE_ENABLED
			if (sequence.burst)
				sequence.continuity.Fail(reason);
#endif
			if (auto parent = requests.find(sequence.requestId); parent != requests.end()) {
				parent->second.error = { { "code", reason }, { "message", reason }, { "phase", "schedule" } };
				parent->second.errors.push_back(parent->second.error);
				AppendEventLocked(parent->second, "sequence.clock_failed", parent->second.error);
			}
		} else if (*paused) {
			reason = "paused_during_acquisition";
		}
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (*paused && sequence.burst && sequence.continuity.acquired) {
			sequence.continuity.Fail("paused_during_burst");
			sequence.stopRequested = true;
		}
#endif
		if (reason.empty())
			continue;
		const auto child = requests.find(sequence.activeChildRequestId);
		if (child == requests.end() || IsTerminal(child->second.state) || child->second.sourceAcquired)
			continue;
		if (RemoveQueuedDispatchLocked(child->first)) {
			FinishSourceLocked(child->second, "dropped", reason);
		} else {
			interruptions.emplace_back(child->first, std::move(reason));
		}
	}
	return interruptions;
}

std::optional<ScreenshotApi::DispatchEntry> ScreenshotApi::PopDispatchLocked()
{
	auto popFront = [](std::deque<DispatchEntry>& queue) -> std::optional<DispatchEntry> {
		if (queue.empty())
			return std::nullopt;
		auto entry = std::move(queue.front());
		queue.pop_front();
		return entry;
	};
	const auto selected = dispatchArbitration.Select(
		!manualDispatchQueue.empty(),
		!sequenceDispatchQueue.empty());
	if (selected == CSX::ScreenshotPolicy::DispatchClass::Manual)
		return popFront(manualDispatchQueue);
	if (selected == CSX::ScreenshotPolicy::DispatchClass::Sequence)
		return popFront(sequenceDispatchQueue);
	return std::nullopt;
}

void ScreenshotApi::RequeueDispatchLocked(DispatchEntry a_entry, bool a_manual)
{
	(a_manual ? manualDispatchQueue : sequenceDispatchQueue).push_front(std::move(a_entry));
}

bool ScreenshotApi::RemoveQueuedDispatchLocked(std::string_view a_requestId)
{
	auto remove = [a_requestId](std::deque<DispatchEntry>& queue) {
		const auto original = queue.size();
		std::erase_if(queue, [a_requestId](const DispatchEntry& entry) {
			return entry.requestId == a_requestId;
		});
		return queue.size() != original;
	};
	return remove(manualDispatchQueue) || remove(sequenceDispatchQueue);
}

void ScreenshotApi::MarkSequenceCancellationLocked(SequenceRecord& a_sequence)
{
	a_sequence.cancelRequested = true;
	CancelQueuedPreparationLocked(a_sequence.requestId);
	if (auto child = requests.find(a_sequence.activeChildRequestId); child != requests.end())
		child->second.cancelRequested = true;
}

void ScreenshotApi::CancelQueuedPreparationLocked(std::string_view a_requestId)
{
	std::lock_guard lock(preparationWorkerState->mutex);
	for (auto& job : preparationWorkerState->preparationJobs)
		if (job.requestId == a_requestId)
			job.cancelled = true;
}

void ScreenshotApi::CancelQueuedDispatchesLocked(std::string_view a_code, std::string_view a_reason)
{
	for (auto* queue : { &manualDispatchQueue, &sequenceDispatchQueue }) {
		while (!queue->empty()) {
			const auto found = requests.find(queue->front().requestId);
			if (found != requests.end() && !IsTerminal(found->second.state)) {
				auto& record = found->second;
				record.cancelRequested = true;
				try {
					record.error = { { "code", a_code }, { "message", a_reason }, { "phase", "source" } };
					record.errors.push_back(record.error);
					TransitionLocked(record, "cancelled", "request.terminal", { { "reason", a_reason } });
				} catch (...) {
					FailRequestCompletionLocked(record, std::current_exception());
				}
			}
			Util::ClearJsonWithoutAllocation(queue->front().capture);
			queue->pop_front();
		}
	}
}

void ScreenshotApi::Tick(ScreenshotFeature& a_feature, uint64_t a_engineFrame)
{
#ifdef DEVBENCH_BRIDGE_ENABLED
	DrainReferenceNotifications();
#endif
	std::optional<DispatchEntry> dispatch;
	std::vector<std::pair<std::string, std::string>> interruptions;
	const auto now = std::chrono::steady_clock::now();
#ifdef DEVBENCH_BRIDGE_ENABLED
	bool deferEncoding = false;
#endif
	{
		std::lock_guard lock(mutex);
		DrainWorkerResultsLocked();
		if (!a_feature.IsRuntimeEnabled()) {
			for (auto& [_, sequence] : sequences) {
				if (!sequence.finalizing)
					sequence.cancelRequested = true;
			}
		}
		interruptions = UpdateSequenceClocksLocked(a_engineFrame, now);
		for (auto& [_, sequence] : sequences) {
			TryFinalizeSequenceLocked(sequence);
#ifdef DEVBENCH_BRIDGE_ENABLED
			deferEncoding |= bool(sequence.burst) && (!sequence.activeChildRequestId.empty() ||
														 (!sequence.stopRequested && !sequence.cancelRequested && sequence.nextOrdinal <= sequence.frameCount));
#endif
		}
		if (a_feature.IsRuntimeEnabled() && acceptingRequests) {
			if (auto due = PrepareDueFrameLocked(a_engineFrame, now)) {
				sequenceDispatchQueue.push_back({
					.requestId = due->childRequestId,
					.parentRequestId = due->parentRequestId,
					.sequenceOrdinal = due->ordinal,
					.sequenceFrame = true,
					.capture = std::move(due->capture),
					.expiresAt = std::chrono::steady_clock::now() + std::chrono::seconds(10),
				});
			}
			dispatch = PopDispatchLocked();
		}
	}
	for (const auto& [requestId, reason] : interruptions) {
		if (a_feature.CancelApiCapture(requestId))
			OnSourceTerminal(requestId, "dropped", reason);
	}
#ifdef DEVBENCH_BRIDGE_ENABLED
	a_feature.SetBurstDeferral(deferEncoding);
#endif
	if (!dispatch)
		return;
	const auto dispatchClass = dispatch->sequenceFrame ? CSX::ScreenshotPolicy::DispatchClass::Sequence :
	                                                     CSX::ScreenshotPolicy::DispatchClass::Manual;
	bool cancelled = false;
	bool expired = false;
	{
		std::lock_guard lock(mutex);
		const auto found = requests.find(dispatch->requestId);
		if (found == requests.end() || IsTerminal(found->second.state)) {
			dispatchArbitration.FinishAttempt(dispatchClass, false);
			return;
		}
		cancelled = found->second.cancelRequested || !acceptingRequests || !a_feature.IsRuntimeEnabled();
		if (dispatch->sequenceFrame && !cancelled) {
			const auto& record = found->second;
			const auto& sequence = sequences.at(record.parentRequestId);
			const auto targetTime = std::chrono::steady_clock::time_point(std::chrono::duration_cast<std::chrono::steady_clock::duration>(
				std::chrono::microseconds(record.scheduledTimestampUs)));
			if (sequence.clock.paused || CSX::ScreenshotPolicy::SequenceClock::Missed(record.scheduleBasis == "game_frames",
											 record.scheduledEngineFrame, targetTime, sequence.intervalMs, a_engineFrame, now)) {
				dispatchArbitration.FinishAttempt(dispatchClass, false);
				FinishSourceLocked(found->second, "dropped", sequence.clock.paused ? "paused_during_acquisition" : "missed_cadence");
				return;
			}
		}
		expired = std::chrono::steady_clock::now() >= dispatch->expiresAt;
		if (cancelled || expired)
			dispatchArbitration.FinishAttempt(dispatchClass, false);
	}
	if (cancelled || expired) {
		OnSourceTerminal(dispatch->requestId, cancelled ? "cancelled" : "failed", cancelled ? "client_requested" : "source_timeout");
		return;
	}
	ScreenshotFeature::CaptureStartResult result;
	try {
		result = a_feature.TryStartApiCapture(
			dispatch->requestId,
			dispatch->capture,
			dispatch->parentRequestId,
			dispatch->sequenceOrdinal);
	} catch (const std::exception& error) {
		logger::error("Screenshot dispatch failed: {}", error.what());
		a_feature.CancelApiCapture(dispatch->requestId);
		{
			std::lock_guard lock(mutex);
			dispatchArbitration.FinishAttempt(dispatchClass, false);
		}
		OnSourceTerminal(dispatch->requestId, "failed", "capture_start_failed");
		return;
	} catch (...) {
		logger::error("Screenshot dispatch failed with an unknown exception.");
		a_feature.CancelApiCapture(dispatch->requestId);
		{
			std::lock_guard lock(mutex);
			dispatchArbitration.FinishAttempt(dispatchClass, false);
		}
		OnSourceTerminal(dispatch->requestId, "failed", "capture_start_failed");
		return;
	}
	if (result == ScreenshotFeature::CaptureStartResult::Started) {
		bool cancelImmediately = false;
		{
			std::lock_guard lock(mutex);
			dispatchArbitration.FinishAttempt(dispatchClass, false);
			if (auto found = requests.find(dispatch->requestId); found != requests.end())
				cancelImmediately = found->second.cancelRequested || !acceptingRequests;
		}
		if (cancelImmediately && a_feature.CancelApiCapture(dispatch->requestId))
			OnSourceTerminal(dispatch->requestId, "cancelled", "client_requested");
		return;
	}

	const bool retryable = result == ScreenshotFeature::CaptureStartResult::SourceBusy ||
	                       result == ScreenshotFeature::CaptureStartResult::EncoderBackpressure;
	{
		std::lock_guard lock(mutex);
		const auto found = requests.find(dispatch->requestId);
		if (found == requests.end() || IsTerminal(found->second.state)) {
			dispatchArbitration.FinishAttempt(dispatchClass, false);
			return;
		}
		cancelled = found->second.cancelRequested || !acceptingRequests || !a_feature.IsRuntimeEnabled();
		if (retryable && CSX::ScreenshotPolicy::ResolveBusyDispatch(
							 dispatch->sequenceFrame,
							 cancelled,
							 std::chrono::steady_clock::now() >= dispatch->expiresAt) == CSX::ScreenshotPolicy::BusyDispatchDisposition::Retry) {
			const bool manual = !dispatch->sequenceFrame;
			RequeueDispatchLocked(std::move(*dispatch), manual);
			dispatchArbitration.FinishAttempt(dispatchClass, true);
			return;
		}
		dispatchArbitration.FinishAttempt(dispatchClass, false);
	}
	if (cancelled) {
		OnSourceTerminal(dispatch->requestId, "cancelled", "client_requested");
		return;
	}

	std::string_view error = "source_unavailable";
	if (result == ScreenshotFeature::CaptureStartResult::SourceBusy)
		error = "source_busy";
	else if (result == ScreenshotFeature::CaptureStartResult::EncoderBackpressure)
		error = "encoder_backpressure";
	else if (result == ScreenshotFeature::CaptureStartResult::FeatureDisabled)
		error = "feature_disabled";
	else if (result == ScreenshotFeature::CaptureStartResult::InvalidDescriptor)
		error = "invalid_capture_descriptor";
	OnSourceTerminal(
		dispatch->requestId,
		dispatch->sequenceFrame && retryable ? "dropped" : "failed",
		error);
}

void ScreenshotApi::OnFeatureDisabled(std::string_view a_reason)
{
	std::lock_guard lock(mutex);
	for (auto& [_, sequence] : sequences) {
		if (sequence.finalizing)
			continue;
		MarkSequenceCancellationLocked(sequence);
		if (auto parent = requests.find(sequence.requestId); parent != requests.end() && !IsTerminal(parent->second.state))
			TransitionLocked(parent->second, "cancel_requested", "request.cancel_requested", { { "reason", a_reason } });
	}
	CancelQueuedDispatchesLocked("feature_disabled", a_reason);
	for (auto& [_, sequence] : sequences)
		TryFinalizeSequenceLocked(sequence);
}

void ScreenshotApi::BeginShutdown(std::string_view a_reason)
{
	std::lock_guard lock(mutex);
	acceptingRequests = false;
	preparationWorker->RequestStop();
	for (auto& [_, sequence] : sequences) {
		if (sequence.finalizing)
			continue;
		MarkSequenceCancellationLocked(sequence);
		if (auto parent = requests.find(sequence.requestId); parent != requests.end() && !IsTerminal(parent->second.state)) {
			parent->second.error = { { "code", "shutdown" }, { "message", a_reason }, { "phase", "shutdown" } };
			parent->second.errors.push_back(parent->second.error);
			TransitionLocked(parent->second, "cancel_requested", "request.cancel_requested", { { "reason", a_reason } });
		}
	}
	CancelQueuedDispatchesLocked("shutdown", a_reason);
	DrainWorkerResultsLocked();
	for (auto& [_, sequence] : sequences)
		TryFinalizeSequenceLocked(sequence);
}

bool ScreenshotApi::DrainForShutdown(std::chrono::milliseconds a_timeout)
{
	const auto deadline = std::chrono::steady_clock::now() + std::max(a_timeout, std::chrono::milliseconds::zero());
	while (true) {
		{
			std::lock_guard lock(mutex);
			DrainWorkerResultsLocked();
		}
#ifdef DEVBENCH_BRIDGE_ENABLED
		DrainReferenceNotifications();
#endif
		{
			std::scoped_lock lock(manifestWorkerState->mutex, preparationWorkerState->mutex);
			if (manifestWorkerState->outstanding == 0 && preparationWorkerState->outstanding == 0)
				return true;
		}
		const auto now = std::chrono::steady_clock::now();
		if (now >= deadline)
			return false;
		std::unique_lock lock(manifestWorkerState->mutex);
		manifestWorkerState->condition.wait_until(lock, std::min(deadline, now + std::chrono::milliseconds(5)), [&] {
			return !manifestWorkerState->results.empty();
		});
	}
}

std::filesystem::path ScreenshotApi::ResolveDestinationDirectory(
	const json& a_capture,
	const std::filesystem::path& a_configuredDirectory,
	bool a_sequence,
	std::filesystem::path* a_approvedRoot)
{
	if (a_approvedRoot)
		a_approvedRoot->clear();
	const auto& destination = a_capture.at("destination");
	const auto policy = destination.value("policy", std::string("settings_default"));
	wchar_t executable[MAX_PATH]{};
	const DWORD length = GetModuleFileNameW(nullptr, executable, MAX_PATH);
	if (length == 0 || length >= MAX_PATH)
		throw std::runtime_error("game directory is unavailable");
	const auto gameDirectory = std::filesystem::weakly_canonical(std::filesystem::path(executable).parent_path());

	std::filesystem::path requested;
	if (policy == "settings_default") {
		requested = a_configuredDirectory;
		return ResolveConfiguredCaptureDirectory(requested, a_sequence, a_approvedRoot);
	}

	const auto directory = destination.value("directory", std::string{});
	if (directory.empty())
		throw std::runtime_error("destination.directory is required by the selected policy");
	requested = std::filesystem::u8path(directory);
	if (policy == "absolute") {
		if (!requested.is_absolute())
			throw std::runtime_error("absolute destination policy requires an absolute directory");
		return std::filesystem::weakly_canonical(requested);
	}
	if (requested.is_absolute())
		throw std::runtime_error("game_relative destination policy requires a relative directory");
	const auto resolved = std::filesystem::weakly_canonical(gameDirectory / requested);
	const auto relative = std::filesystem::relative(resolved, gameDirectory);
	if (relative.empty() || relative.is_absolute() || *relative.begin() == "..")
		throw std::runtime_error("game_relative destination escapes the game directory");
	if (a_approvedRoot)
		*a_approvedRoot = gameDirectory;
	return resolved;
}
