#include "NeuralRenderingFeature.h"
#include "BuildProvenance.h"
#include "Menu/SettingsPage.h"
#include "State.h"
#include "Upscaling.h"
#include "Upscaling/NeuralRendering/CaptureEvidence.h"
#include "Upscaling/NeuralRendering/ConfigurationSerialization.h"
#include "Upscaling/NeuralRendering/Renderer.h"
#include "Upscaling/NeuralRendering/Runtime.h"
#include "Upscaling/VRRenderScaleDevBenchBridge.h"
#include "Utils/CharacterCategoryAuthoring.h"
#include "Utils/UI.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <format>
#include <imgui.h>
#include <stdexcept>
#include <string_view>
#ifdef DEVBENCH_BRIDGE_ENABLED
#	include "Api/DevBenchJson.h"
#	include <DevBenchAPI.h>
#	include "Upscaling/NeuralRendering/ExecutionEvidenceJson.h"
#endif

namespace
{
	using namespace NeuralRendering::Color;
	using Json = nlohmann::json;
	constexpr std::array<const char*, 4> modes{ "legacy_raw", "managed", "preserve_source", "neural_lighting" };
	static_assert(modes.size() == static_cast<std::size_t>(Mode::Count));
	constexpr std::array<const char*, 3> domains{ "unknown", "linear", "srgb" };
	constexpr std::array<const char*, 4> transforms{ "identity", "linear_to_srgb", "reversible_proxy", "nvidia_reference" };
	constexpr std::array<const char*, 3> exposureSources{ "manual", "captured_hdr", "captured_hdr_previous" };

	template <class T, std::size_t N>
	T Parse(const Json& value, const std::array<const char*, N>& names)
	{
		const auto text = value.get<std::string>();
		for (std::size_t i = 0; i < names.size(); ++i)
			if (text == names[i])
				return static_cast<T>(i);
		throw std::invalid_argument("unknown enum value: " + text);
	}
	template <class T, std::size_t N>
	const char* Name(T value, const std::array<const char*, N>& names)
	{
		const auto index = static_cast<std::size_t>(value);
		return index < names.size() ? names[index] : "invalid";
	}
	void Keys(const Json& object, std::initializer_list<std::string_view> allowed)
	{
		if (!object.is_object())
			throw std::invalid_argument("expected an object");
		for (const auto& [key, value] : object.items()) {
			(void)value;
			if (std::find(allowed.begin(), allowed.end(), key) == allowed.end())
				throw std::invalid_argument("unknown field: " + key);
		}
	}
	float Number(const Json& value)
	{
		if (!value.is_number())
			throw std::invalid_argument("expected a number");
		const auto number = value.get<float>();
		if (!Finite(number))
			throw std::invalid_argument("expected a finite number");
		return number;
	}
	void ReadSettings(const Json& object, Settings& settings, bool persisted = false)
	{
		Keys(object, { "schemaVersion", "enabled", "mode", "detailStrength", "appearanceMix", "maximumDetailStops", "lightingPreservation" });
		if (object.contains("schemaVersion") && (!object.at("schemaVersion").is_number_integer() || object.at("schemaVersion") != 1))
			throw std::invalid_argument("unsupported colour-settings schema");
		if (object.contains("enabled"))
			settings.enabled = object.at("enabled").get<bool>();
		if (object.contains("mode"))
			settings.mode = Parse<Mode>(object.at("mode"), modes);
		// A saved experiment must not discard independent production preferences.
		if (persisted && !NeuralRendering::kDevelopmentDiagnostics && settings.mode == Mode::Managed)
			settings.mode = Mode::LegacyRaw;
		if (object.contains("detailStrength"))
			settings.detailStrength = Number(object.at("detailStrength"));
		if (object.contains("appearanceMix"))
			settings.appearanceMix = Number(object.at("appearanceMix"));
		if (object.contains("maximumDetailStops"))
			settings.maximumDetailStops = Number(object.at("maximumDetailStops"));
		if (object.contains("lightingPreservation")) {
			const auto& value = object.at("lightingPreservation");
			const float number = Number(value);
			// Check the JSON value before float rounding can hide an out-of-range input.
			if (value < 0.0 || value > 1.0)
				throw std::invalid_argument("lighting preservation outside supported range");
			settings.lightingPreservation = number;
		}
		if (!Valid(settings))
			throw std::invalid_argument("colour settings outside supported ranges");
	}
	Json SettingsJson(const Settings& settings)
	{
		return { { "schemaVersion", 1 }, { "enabled", settings.enabled }, { "mode", Name(settings.mode, modes) },
			{ "detailStrength", settings.detailStrength }, { "appearanceMix", settings.appearanceMix },
			{ "maximumDetailStops", settings.maximumDetailStops }, { "lightingPreservation", settings.lightingPreservation } };
	}
#ifdef DEVBENCH_BRIDGE_ENABLED
	Json ProfileJson(const Profile& profile)
	{
		return { { "domain", Name(profile.domain, domains) }, { "transform", Name(profile.transform, transforms) },
			{ "exposureMultiplier", profile.exposureMultiplier }, { "exposureSource", Name(profile.exposureSource, exposureSources) },
			{ "domainOrigin", profile.domain == Domain::Unknown ? "unknown" : "explicit_candidate" },
			{ "exposureOrigin", profile.exposureSource == ExposureSource::CapturedHDR         ? "frame_matched_engine_hdr_capture_required" :
								profile.exposureSource == ExposureSource::CapturedHDRPrevious ? "previous_source_frame_hdr_capture_required" :
																								(profile.transform == Transform::Identity ? "not_applied" : "manual_calibration") },
			{ "nrModelDomainVerified", false }, { "srInternalExposureAvailable", false } };
	}
	Json ExperimentsJson(const Experiments& experiments)
	{
		Json result{ { "upscaled_center", ProfileJson(experiments.profiles[0]) },
			{ "final_ldr_pre_ui", ProfileJson(experiments.profiles[1]) },
			{ "transportBypass", experiments.transportBypass },
			{ "nativeJitter", experiments.NativeJitterEnabled() },
			{ "nativeControlMask", experiments.NativeControlMaskEnabled() },
			{ "compactInputs", experiments.CompactInputsEnabled() }, { "diagnostics", experiments.diagnostics },
			{ "captureEngineExposure", experiments.captureEngineExposure },
			{ "captureFrameEvidence", experiments.captureFrameEvidence }, { "applyModelEdit", experiments.applyModelEdit } };
		return result;
	}
	Json SdkDiagnosticsJson()
	{
		auto& runtime = NeuralRendering::Runtime::Instance();
		const auto driver = runtime.DriverRequirements();
		const auto statistics = runtime.QueryAllocationStatistics();
		const bool queryPerformed = statistics.callbackQuery.has_value() || statistics.queryThrew;
		using NeuralRendering::Evidence::OptionalJson;
		return { { "ok", true }, { "apiVersion", 3 }, { "mutationApplied", false },
			{ "runtimeBundled", false }, { "installationNotice", NeuralRendering::Runtime::kUserRuntimeNotice },
			{ "driverRequirements", NeuralRendering::Evidence::DriverRequirementsJson(driver) },
			{ "driverSupport", NeuralRendering::Evidence::DriverSupportJson(NeuralRendering::Runtime::GetDriverSupport()) },
			{ "providerStatistics", { { "scope", "provider_aggregate" }, { "queryPerformed", queryPerformed },
										{ "allocatedBytes", OptionalJson(statistics.allocatedBytes) }, { "callbackQuery", OptionalJson(statistics.callbackQuery) },
										{ "callbackResult", OptionalJson(statistics.callbackResult) }, { "sizeQuery", OptionalJson(statistics.sizeQuery) },
										{ "queryCpuMicroseconds", queryPerformed ? Json(statistics.queryMicroseconds) : Json(nullptr) }, { "queryThrew", statistics.queryThrew },
										{ "usedForAdmission", false }, { "exactPerEyeCost", false } } } };
	}
	void ReadProfile(const Json& object, Profile& profile)
	{
		Keys(object, { "domain", "transform", "exposureMultiplier", "exposureSource" });
		if (object.contains("domain"))
			profile.domain = Parse<Domain>(object.at("domain"), domains);
		if (object.contains("transform"))
			profile.transform = Parse<Transform>(object.at("transform"), transforms);
		if (object.contains("exposureMultiplier"))
			profile.exposureMultiplier = Number(object.at("exposureMultiplier"));
		if (object.contains("exposureSource"))
			profile.exposureSource = Parse<ExposureSource>(object.at("exposureSource"), exposureSources);
		if (!Valid(profile))
			throw std::invalid_argument("codec requires explicit linear source; identity requires manual multiplier one");
	}
	Json EvidenceJson(const ExposureEvidence& e)
	{
		const bool spatialUnit = e.values[3] == 1.0f && e.values[2] == 1.0f &&
		                         std::any_of(e.texels.begin(), e.texels.begin() + std::min<std::size_t>(e.sourceWidth * e.sourceHeight, e.texels.size()),
									 [&](const auto& texel) { return texel[0] != e.values[0] || texel[1] != e.values[1]; });
		const auto scalarStatus = !e.readbackComplete ? "pending" :
		                          spatialUnit         ? "measured_unit_ratio" :
		                          e.values[3] == 1.0f ? "measured_uniform_ratio" :
		                          e.values[3] == 2.0f ? "unmeasured_unit_fallback" :
		                          e.values[3] == 3.0f ? "non_uniform_avgtex" :
		                                                "invalid_values";
		return { { "frame", e.stamp.frame }, { "epoch", e.stamp.epoch }, { "sequence", e.stamp.sequence },
			{ "ambiguous", e.stamp.ambiguous }, { "sourceFormat", e.sourceFormat }, { "sourceViewFormat", e.sourceViewFormat },
			{ "outputViewFormat", e.outputViewFormat }, { "sourceIdentity", e.sourceIdentity }, { "shaderIdentity", e.shaderIdentity },
			{ "sourceViewIdentity", e.sourceViewIdentity }, { "samplerIdentity", e.samplerIdentity },
			{ "sourceWidth", e.sourceWidth }, { "sourceHeight", e.sourceHeight }, { "sourceMip", e.sourceMip },
			{ "texels", e.texels }, { "scalarStatus", scalarStatus },
			{ "producer", e.producer }, { "readbackComplete", e.readbackComplete }, { "rawValues", e.values },
			{ "engineRatioValid", e.readbackComplete && !e.stamp.ambiguous && e.values[3] == 1.0f },
			{ "frameGammaExponent", e.gammaKnown ? Json(e.frameGammaExponent) : Json(nullptr) },
			{ "gammaInterpretation", "FrameParams.x power exponent; not proof of IEC sRGB or NR model input domain" } };
	}
	Json CaptureJson()
	{
		const auto capture = ExposureCapture::Instance().GetStatus();
		Json samples = Json::array();
		for (const auto& e : capture.samples)
			if (e.stamp.sequence)
				samples.push_back(EvidenceJson(e));
		const auto& b = capture.lastBinding;
		return { { "requested", capture.requested }, { "hooksInstalled", 0 }, { "producersRegistered", capture.producersRegistered }, { "epoch", capture.epoch },
			{ "captures", capture.captures }, { "rejected", capture.rejected }, { "droppedReadbacks", capture.dropped },
			{ "producerScopes", capture.producerScopes }, { "lastProducerFrame", capture.lastProducerFrame },
			{ "graphicsStateFlushes", capture.graphicsStateFlushes }, { "lastGraphicsStateFlushFrame", capture.lastGraphicsStateFlushFrame },
			{ "drawCounts", capture.drawCounts },
			{ "drawKinds", { "DrawIndexed", "Draw", "DrawIndexedInstanced", "DrawInstanced", "DrawAuto", "DrawIndexedInstancedIndirect", "DrawInstancedIndirect" } },
			{ "lastReason", capture.lastReason }, { "samples", samples },
			{ "captureBoundary", "scoped_HDR_finalized_graphics_bindings_or_D3D11_draw_entry" },
			{ "lastBinding", { { "frame", b.frame }, { "width", b.width }, { "height", b.height },
								 { "viewWidth", b.viewWidth }, { "viewHeight", b.viewHeight }, { "visibleMips", b.visibleMips },
								 { "samplerIdentity", b.samplerIdentity }, { "samplerFilter", b.samplerFilter },
								 { "samplerAddressU", b.samplerAddressU }, { "samplerAddressV", b.samplerAddressV },
								 { "mip", b.mip }, { "mipLevels", b.mipLevels }, { "arraySize", b.arraySize }, { "samples", b.samples },
								 { "sourceFormat", b.sourceFormat }, { "viewFormat", b.viewFormat }, { "viewDimension", b.viewDimension },
								 { "sourceIdentity", b.sourceIdentity }, { "shaderIdentity", b.shaderIdentity },
								 { "expectedShaderIdentity", b.expectedShaderIdentity }, { "viewIdentity", b.viewIdentity } } },
			{ "formula", "ISHDR BLEND AvgTex.y / AvgTex.x; zero input has a distinct unmeasured unit fallback" } };
	}
	Json ObservationJson(const Observation& o)
	{
		Json regions = Json::array();
		for (std::uint32_t i = 0; i < std::min<std::uint32_t>(o.reconstructionRegions.count, NeuralRendering::kMaximumPackedCrops); ++i) {
			const auto& rect = o.reconstructionRegions.regions[i];
			regions.push_back({ { "x", rect.baseX }, { "y", rect.baseY }, { "width", rect.width }, { "height", rect.height } });
		}
		return { { "frame", o.frame }, { "sourceWorldFrame", o.sourceWorldFrame }, { "physicalSlot", o.slot },
			{ "insertionPoint", o.insertion }, { "generation", o.generation }, { "revision", o.revision },
			{ "measurementBatchId", o.measurementBatchId }, { "expectedMeasurementSlotMask", o.expectedMeasurementSlotMask },
			{ "rect", { o.rect.baseX, o.rect.baseY, o.rect.width, o.rect.height } },
			{ "sourceFormat", o.sourceFormat }, { "outputFormat", o.outputFormat }, { "effectiveMode", Name(o.mode, modes) },
			{ "profile", ProfileJson(o.profile) }, { "transportBypass", o.bypass }, { "modelEditShown", o.modelEditShown },
			{ "lightingPreservation", o.lightingPreservation }, { "reconstructionRegions", regions }, { "atomicColourBatch", o.atomicStereo }, { "processed", o.processed }, { "retainedColourTextureBytes", o.retainedBytes },
			{ "exposureAgeFrames", o.exposureState == ExposureBindingState::SnapshotQueued && o.exposure.stamp.frame <= o.sourceWorldFrame ?
									   Json(o.sourceWorldFrame - o.exposure.stamp.frame) :
									   Json(nullptr) },
			{ "preparationCpuMicroseconds", o.preparationCpuMicroseconds }, { "reconstructionCpuMicroseconds", o.reconstructionCpuMicroseconds },
			{ "exposureBinding", ExposureBindingName(o.exposureState) }, { "exposure", EvidenceJson(o.exposure) }, { "failure", o.failure } };
	}
	Json MeasurementJson(const Measurement& m)
	{
		return { { "source", ObservationJson(m.source) }, { "values", m.data }, { "measurementVersion", 2 },
			{ "invalidForwardSamples", m.data[16] }, { "invalidInverseSamples", m.data[17] },
			{ "effectiveExposure", m.data[18] }, { "effectiveExposureValid", m.data[19] == 1.0f },
			{ "capturedAverage", m.data[20] }, { "capturedTarget", m.data[21] }, { "capturedRatio", m.data[22] },
			{ "capturedRatioValid", m.source.exposureState == ExposureBindingState::SnapshotQueued && m.data[23] == 1.0f } };
	}
	Json StatusJson()
	{
		const auto config = Registry::Instance().Snapshot();
		const auto status = Registry::Instance().GetStatus();
		Json slots = Json::array(), measurements = Json::array(), batches = Json::array();
		for (const auto& o : status.slots)
			if (o.revision)
				slots.push_back(ObservationJson(o));
		for (const auto& m : status.measurements) {
			if (!m.source.revision)
				continue;
			measurements.push_back(MeasurementJson(m));
		}
		for (const auto& batch : status.measurementBatches) {
			if (!batch.Complete())
				continue;
			batches.push_back(MeasurementBatchEvidenceJson(batch));
		}
		return { { "ok", true }, { "apiVersion", 3 }, { "revision", config.revision }, { "settings", SettingsJson(config.settings) },
			{ "effectiveMode", Name(config.EffectiveMode(), modes) },
			{ "experiments", ExperimentsJson(config.experiments) },
			{ "captureEvidenceSchemaVersion", 1 },
			{ "inputEpoch", config.inputEpoch }, { "slots", slots }, { "measurements", measurements }, { "engineCapture", CaptureJson() },
			{ "measurementBatches", std::move(batches) },
			{ "counts", { { "prepared", status.prepared }, { "reconstructed", status.reconstructed }, { "failed", status.failed },
							{ "bypassed", status.bypassed }, { "samples", status.samples }, { "dropped", status.dropped },
							{ "evictedIncompleteBatches", status.evictedIncompleteBatches } } },
			{ "note", "Configuration acceptance is not render success. Require fresh matching-eye measurements. Capture is engine evidence, not a verified NR colour-space contract. CPU enqueue times are not GPU timings." } };
	}
	Json AssetsJson()
	{
		const std::array<const char*, 7> paths{
			"Data/Shaders/Features/NeuralRendering.ini",
			"Data/Shaders/Upscaling/NeuralRendering/ColorCommon.hlsli",
			"Data/Shaders/Upscaling/NeuralRendering/NvidiaReferenceColor.hlsli",
			"Data/Shaders/Upscaling/NeuralRendering/ColorPrepareCS.hlsl",
			"Data/Shaders/Upscaling/NeuralRendering/ColorReconstructCS.hlsl",
			"Data/Shaders/Upscaling/NeuralRendering/ColorMeasureCS.hlsl",
			"Data/Shaders/Upscaling/NeuralRendering/ColorExposureCS.hlsl"
		};
		Json assets = Json::array();
		bool complete = true;
		for (const auto* path : paths) {
			std::error_code error;
			const bool present = std::filesystem::is_regular_file(path, error);
			complete = complete && present && !error;
			assets.push_back({ { "path", path }, { "present", present }, { "error", error.message() } });
		}
		return { { "ok", true }, { "action", "assets" }, { "allPresent", complete }, { "assets", assets },
			{ "hashVerified", false }, { "note", "Presence only. Run tools/nr-color/verify_assets.py against staged/deployed Data for exact source hash parity." } };
	}
	void Handler(void*, const char* arguments, void* sink, DevBenchAPI::WriteFn write)
	{
		if (!write)
			return;
		Json response;
		std::string errorCode = "nr_color_invalid_request";
		bool commandRequested = false;
		try {
			const auto request = Json::parse(arguments ? arguments : "{}");
			const auto action = request.at("action").get<std::string>();
			if (action == "status" || action == "assets") {
				Keys(request, { "action" });
			} else if (action == "sdk_diagnostics") {
				Keys(request, { "action" });
				commandRequested = true;
				response = VRRenderScaleDevBenchBridge::RunRendererCommand([] { return SdkDiagnosticsJson(); });
			} else if (action == "capture_diagnostics") {
				Keys(request, { "action", "stamps" });
				const auto& stamps = request.at("stamps");
				if (!stamps.is_array() || stamps.empty() || stamps.size() > 64)
					throw std::invalid_argument("stamps requires one to 64 exact exposure identities");
				Json exposures = Json::array();
				for (const auto& key : stamps) {
					Keys(key, { "frame", "epoch", "sequence" });
					for (const auto* field : { "frame", "epoch", "sequence" })
						if (!key.at(field).is_number_unsigned() || key.at(field) == 0)
							throw std::invalid_argument("exposure identities must be positive unsigned integers");
					if (key.at("frame").get<uint64_t>() > UINT32_MAX)
						throw std::invalid_argument("exposure frame exceeds uint32");
					ExposureStamp stamp{};
					stamp.frame = key.at("frame").get<uint32_t>();
					stamp.epoch = key.at("epoch").get<uint64_t>();
					stamp.sequence = key.at("sequence").get<uint64_t>();
					const auto found = ExposureCapture::Instance().GetEvidence(stamp);
					exposures.push_back(ExposureLookupEvidenceJson(found));
				}
				response = { { "ok", true }, { "apiVersion", 3 }, { "captureEvidenceSchemaVersion", 1 }, { "exposures", std::move(exposures) } };
			} else if (action == "configure" || action == "reset_experiments") {
				Keys(request, { "action", "settings", "experiments", "expectedRevision" });
				commandRequested = true;
				response = VRRenderScaleDevBenchBridge::RunRendererCommand([request, action]() -> Json {
					std::string errorCode = "nr_color_invalid_request";
					bool mutationApplied = false;
					try {
						const auto previous = Registry::Instance().Snapshot();
						auto config = previous;
						if (request.contains("expectedRevision")) {
							const auto& expected = request.at("expectedRevision");
							if (!expected.is_number_integer() || expected <= 0)
								throw std::invalid_argument("invalid revision");
							if (expected.get<std::uint64_t>() != config.revision) {
								errorCode = "nr_color_revision_conflict";
								throw std::invalid_argument("configuration changed; read status again");
							}
						}
						if (action == "reset_experiments") {
							if (request.contains("settings") || request.contains("experiments"))
								throw std::invalid_argument("reset_experiments does not accept settings");
							config.experiments = {};
						} else {
							if (!request.contains("settings") && !request.contains("experiments"))
								throw std::invalid_argument("configure requires settings or experiments");
							if (request.contains("settings"))
								ReadSettings(request.at("settings"), config.settings);
							if (request.contains("experiments")) {
								const auto& e = request.at("experiments");
								Keys(e, { "upscaled_center", "final_ldr_pre_ui", "compactInputs", "nativeControlMask", "nativeJitter", "transportBypass", "diagnostics", "captureEngineExposure", "captureFrameEvidence", "applyModelEdit" });
								if (e.contains("upscaled_center"))
									ReadProfile(e.at("upscaled_center"), config.experiments.profiles[0]);
								if (e.contains("final_ldr_pre_ui"))
									ReadProfile(e.at("final_ldr_pre_ui"), config.experiments.profiles[1]);
								if (e.contains("nativeJitter"))
									config.experiments.nativeJitter = e.at("nativeJitter").get<bool>();
								if (e.contains("nativeControlMask"))
									config.experiments.nativeControlMask = e.at("nativeControlMask").get<bool>();
								if (e.contains("compactInputs"))
									config.experiments.compactInputs = e.at("compactInputs").get<bool>();
								if (e.contains("transportBypass"))
									config.experiments.transportBypass = e.at("transportBypass").get<bool>();
								if (e.contains("diagnostics"))
									config.experiments.diagnostics = e.at("diagnostics").get<bool>();
								if (e.contains("captureEngineExposure"))
									config.experiments.captureEngineExposure = e.at("captureEngineExposure").get<bool>();
								if (e.contains("captureFrameEvidence"))
									config.experiments.captureFrameEvidence = e.at("captureFrameEvidence").get<bool>();
								if (e.contains("applyModelEdit"))
									config.experiments.applyModelEdit = e.at("applyModelEdit").get<bool>();
							}
						}
						if (!Valid(config.experiments))
							throw std::invalid_argument("invalid experiments");
						if (!Registry::Instance().Configure(config.settings, config.experiments, config.revision)) {
							errorCode = "nr_color_revision_conflict";
							throw std::invalid_argument("invalid or concurrently changed configuration");
						}
						mutationApplied = config.settings != previous.settings || config.experiments != previous.experiments;
						auto result = StatusJson();
						result["mutationApplied"] = mutationApplied;
						return result;
					} catch (const std::exception& error) {
						return { { "ok", false }, { "error", error.what() },
							{ "errorCode", mutationApplied ? "nr_color_handler_failed" : errorCode }, { "mutationApplied", mutationApplied } };
					}
				});
			} else
				throw std::invalid_argument("unknown action");
			if (action == "status" || action == "assets")
				response = action == "assets" ? AssetsJson() : StatusJson();
			response["action"] = action;
		} catch (const std::exception& error) {
			response = { { "ok", false }, { "error", error.what() }, { "errorCode", errorCode }, { "mutationApplied", commandRequested ? Json(nullptr) : Json(false) } };
		} catch (...) {
			response = { { "ok", false }, { "error", "colour handler failed" }, { "errorCode", "nr_color_handler_failed" }, { "mutationApplied", nullptr } };
		}
		try {
			BuildProvenance::AttachProducer(response);
			const auto text = CSX::Api::DumpForDevBench(response);
			write(sink, text.c_str());
		} catch (...) {
			write(sink, R"({"ok":false,"error":"colour status serialization failed","mutationApplied":null})");
		}
	}
	Json Descriptor()
	{
		return Json::parse(R"schema({
  "description": "Reply and event strings replace invalid UTF-8 with U+FFFD; request validation remains strict. NR colour v3: configure/reset_experiments reserve one command at the completed render-frame boundary. Concurrent or expired unclaimed requests return mutationApplied=false; cancelled commands cannot run later. An admitted command returns its actual result; unexpected command failure reports mutationApplied=null and transport timeouts remain ambiguous. status/assets/capture_diagnostics read frozen data without the command queue; sdk_diagnostics uses the render boundary to serialize its SDK query. compactInputs is a default-off stateless equal-grid C compact-storage experiment; unsupported configurations preserve full-coordinate coverage. It requires live quality/cost qualification before promotion. Managed is experimental and selectable in the menu only in Developer Mode (Debug/Trace). Existing saved managed selections remain visible and unchanged outside Developer Mode; automation retains the managed value. opt-in captureFrameEvidence freezes CPU configuration and outer stereo outcomes for accepted HMD screenshots without enabling colour passes or changing input epochs. Shared live controls, display-only A/B, engine HDR exposure capture and asynchronous measurements. Accepted screenshots additionally retain exact CPU companions in terminal actual.captureDiagnostics; callers need not poll rolling status to recover those captures. measurementBatches retains up to four complete private-reconstruction batches, each with an immutable batch ID, expected physical-slot mask and matching frame/revision/generation. Pending readbacks drain even when a region becomes inactive; latest-per-slot measurements remain diagnostic compatibility fields. Complete batches do not prove outer stereo commit or headset presentation. status also reports registered HDR producers and rejected draw bindings. expectedShaderIdentity is the exact shader recorded by the engine/replacement binding hook for this context, producer, engine selection, frame and capture epoch, or the original engine shader when no matching association exists; the live draw must still match it. Capture accepts one visible mip of a 1x1 or 2x2 AvgTex with ordinary non-border sampling. Capture observes finalized engine graphics bindings after BSGraphics_SetDirtyStates and CS state updates, before the HDR draw, as well as all seven D3D11 draw forms inside the exact HDR effect scope. The engine boundary remains valid when D3D11 replaces its per-context draw method entries. Compute flushes and unrelated effects are excluded. producerScopes, lastProducerFrame, graphicsStateFlushes, lastGraphicsStateFlushFrame and drawCounts expose the reached boundaries. Each snapshot producer identifies its actual capture boundary. captured_hdr requires the exact source frame. captured_hdr_previous explicitly requires sourceWorldFrame minus one for pre-HDR experiments; the producer stamp is unchanged and exposureAgeFrames reports the real age. Older, ambiguous and cross-epoch captures are rejected. GPU scalar validity requires identical raw pairs or finite positive x == y in every texel (measured_unit_ratio); texels retain row-major per-texel average, target, ratio and validity, while scalarStatus distinguishes non_uniform_avgtex from a measured_uniform_ratio or an unmeasured_unit_fallback. Other differing fields are observed but never averaged into a correction. Capture alone does not enable reconstruction. configure/reset change only the registry. assets checks presence, not compilation. sdk_diagnostics explicitly queries aggregate NR allocation statistics and cached driver requirements through the public SDK, without loading or initializing NR. driverSupport independently reports the rendering adapter release and pinned RTX Remix Windows minimum, nullable needsUpdate, detection HRESULT queryResult and user-facing update instructions; it is available before NGX initialization. Unknown values remain null and this diagnostic query leaves estimates/admission unchanged. queryCpuMicroseconds reports the bounded query duration; queryThrew records an unavailable optional query. Separate startup lifecycle observations may raise conservative future-capacity estimates. nativeControlMask is a default-off comparison on the existing provider-blending route. nvidia_reference is a default-off filmic SDR/gamma comparison requiring an explicit linear source and one frozen exposure for preparation and HDR reconstruction, with highlight recovery; it is not a calibrated Skyrim preset. No game/profile mutations.",
  "outputSchema": {"description":"Invalid UTF-8 in output strings is replaced with U+FFFD; valid UTF-8 output is unchanged.",
    "type": "object",
    "properties": {
      "apiVersion": { "const": 3 },
      "captureEvidenceSchemaVersion": { "const": 1 },
      "runtimeBundled": { "const": false },
      "installationNotice": { "type": "string" },
      "driverRequirements": { "type": "object", "properties": {
        "needsUpdate": { "type": ["boolean", "null"] },
        "minimumMajor": { "type": ["integer", "null"] }, "minimumMinor": { "type": ["integer", "null"] },
        "updateQuery": { "type": ["integer", "null"] }, "majorQuery": { "type": ["integer", "null"] }, "minorQuery": { "type": ["integer", "null"] }
      } },
      "driverSupport": { "type": "object", "description": "Rendering-adapter detection before NGX initialization. Versions use major * 100 + minor. Unknown detection does not reject NR.", "properties": {
        "installedRelease": { "type": ["integer", "null"] }, "minimumRelease": { "type": "integer" },
        "needsUpdate": { "type": ["boolean", "null"] }, "queryResult": { "type": "integer" }, "message": { "type": "string" }
      } },
      "providerStatistics": { "type": "object", "properties": {
        "scope": { "const": "provider_aggregate" }, "queryPerformed": { "type": "boolean" },
        "allocatedBytes": { "type": ["integer", "null"], "minimum": 0 },
        "callbackQuery": { "type": ["integer", "null"] }, "callbackResult": { "type": ["integer", "null"] }, "sizeQuery": { "type": ["integer", "null"] },
        "queryCpuMicroseconds": { "type": ["integer", "null"], "minimum": 0 }, "queryThrew": { "type": "boolean" },
        "usedForAdmission": { "const": false }, "exactPerEyeCost": { "const": false }
      } },
      "exposures": { "type": "array", "maxItems": 64, "items": { "type": "object" } },
      "engineCapture": {
        "type": "object",
        "properties": {
          "producerScopes": { "type": "integer", "minimum": 0 },
          "lastProducerFrame": { "type": "integer", "minimum": 0 },
          "drawCounts": { "type": "array", "minItems": 7, "maxItems": 7, "items": { "type": "integer", "minimum": 0 } },
          "drawKinds": { "type": "array", "minItems": 7, "maxItems": 7 },
          "samples": {
            "type": "array", "maxItems": 8,
            "items": {
              "type": "object",
              "properties": {
                "sourceWidth": { "type": "integer", "minimum": 1, "maximum": 2 },
                "sourceHeight": { "type": "integer", "minimum": 1, "maximum": 2 },
                "sourceMip": { "type": "integer", "minimum": 0 },
                "sourceViewIdentity": { "type": "integer", "minimum": 0 },
                "samplerIdentity": { "type": "integer", "minimum": 0 },
                "scalarStatus": { "enum": ["pending", "measured_uniform_ratio", "measured_unit_ratio", "unmeasured_unit_fallback", "non_uniform_avgtex", "invalid_values"] },
                "texels": {
                  "type": "array", "minItems": 4, "maxItems": 4,
                  "description": "Row-major average, target, ratio, validity for sourceWidth*sourceHeight texels; unused entries are invalid. Validity 0=invalid, 1=measured, 2=unit fallback. The scalar summary also uses 3=non-uniform.",
                  "items": { "type": "array", "minItems": 4, "maxItems": 4, "items": { "type": ["number", "null"] } }
                }
              }
            }
          },
          "lastBinding": {
            "type": "object",
            "properties": {
              "viewWidth": { "type": "integer", "minimum": 0 },
              "viewHeight": { "type": "integer", "minimum": 0 },
              "visibleMips": { "type": "integer", "minimum": 0 },
              "samplerIdentity": { "type": "integer", "minimum": 0 },
              "samplerFilter": { "type": "integer", "minimum": 0 },
              "samplerAddressU": { "type": "integer", "minimum": 0 },
              "samplerAddressV": { "type": "integer", "minimum": 0 },
              "expectedShaderIdentity": {
                "type": "integer", "minimum": 0,
                "description": "Exact recorded engine/replacement selection for this context, HDR producer, engine selection, frame and capture epoch; otherwise the original engine shader."
              }
            }
          }
        }
      },
      "measurementBatches": {
        "type": "array", "maxItems": 4,
        "items": {
          "type": "object",
          "required": ["measurementBatchId", "expectedMeasurementSlotMask", "frame", "sourceWorldFrame", "generation", "revision", "insertionPoint", "atomicColourBatch", "measurements"],
          "properties": {
            "measurementBatchId": { "type": "integer", "minimum": 1 },
            "expectedMeasurementSlotMask": { "type": "integer", "minimum": 1, "maximum": 255 },
            "frame": { "type": "integer", "minimum": 0, "maximum": 4294967295 },
            "sourceWorldFrame": { "type": "integer", "minimum": 0, "maximum": 4294967294 },
            "generation": { "type": "integer", "minimum": 0 },
            "revision": { "type": "integer", "minimum": 1 },
            "insertionPoint": { "enum": [0, 1] },
            "atomicColourBatch": { "type": "boolean" },
            "measurements": { "type": "array", "minItems": 1, "maxItems": 4, "items": { "type": "object" } }
          }
        }
      }
    }
  },
  "inputSchema": {
    "type": "object",
    "additionalProperties": false,
    "required": [
      "action"
    ],
    "properties": {
      "action": {
        "type": "string",
        "enum": [
          "status",
          "configure",
          "reset_experiments",
          "capture_diagnostics",
          "sdk_diagnostics",
          "assets"
        ]
      },
      "expectedRevision": {
        "type": "integer",
        "minimum": 1
      },
      "stamps": {
        "type": "array", "minItems": 1, "maxItems": 64,
        "items": { "type": "object", "additionalProperties": false,
          "required": ["frame", "epoch", "sequence"],
          "properties": {
            "frame": { "type": "integer", "minimum": 1, "maximum": 4294967295 },
            "epoch": { "type": "integer", "minimum": 1 },
            "sequence": { "type": "integer", "minimum": 1 }
          }
        }
      },
      "settings": {
        "type": "object",
        "additionalProperties": false,
        "properties": {
          "schemaVersion": {
            "const": 1
          },
          "enabled": {
            "type": "boolean"
          },
          "mode": {
            "type": "string",
            "description": "managed is experimental colour/exposure reconstruction, not a calibrated production preset. Its menu entry requires Developer Mode; API and saved enum values remain supported. preserve_source suppresses broad lighting according to lightingPreservation; neural_lighting retains source colour while admitting the full bounded neural brightness field.",
            "enum": [
              "legacy_raw",
              "managed",
              "preserve_source",
              "neural_lighting"
            ]
          },
          "detailStrength": {
            "type": "number",
            "minimum": 0,
            "maximum": 2
          },
          "appearanceMix": {
            "type": "number",
            "minimum": 0,
            "maximum": 1
          },
          "lightingPreservation": {
            "type": "number",
            "minimum": 0,
            "maximum": 1,
            "description": "Fraction of the existing smooth luminance residual removed in Preserve Source; default 1. Multi-Crop clamps reconstruction to each crop, excluding neighbouring tiles and padding. Observations expose reconstructionRegions in model-input coordinates; an empty list means one ROI. Use appearanceMix=0 for full lighting preservation. Does not change Legacy Raw or Managed modes, add a pass, or reset inference history."
          },
          "maximumDetailStops": {
            "type": "number",
            "minimum": 0,
            "maximum": 2
          }
        }
      },
      "experiments": {
        "type": "object",
        "additionalProperties": false,
        "properties": {
          "upscaled_center": {
            "type": "object",
            "description": "Reduced-resolution input profile. Nonidentity transforms use private floating-point processing and preserve the caller output format. Raw colour ignores this profile. reversible_proxy uses ratio-preserving log2(1+maximum)/32 compression before sRGB encoding. nvidia_reference uses filmic SDR and gamma 2.2 with source-based HDR restoration and highlight recovery; linear source declaration and frozen exposure are required.",
            "additionalProperties": false,
            "properties": {
              "domain": {
                "type": "string",
                "enum": [
                  "unknown",
                  "linear",
                  "srgb"
                ]
              },
              "transform": {
                "type": "string",
                "enum": [
                  "identity",
                  "linear_to_srgb",
                  "reversible_proxy",
                  "nvidia_reference"
                ]
              },
              "exposureMultiplier": {
                "type": "number",
                "minimum": 0.00390625,
                "maximum": 256
              },
              "exposureSource": {
                "type": "string",
                "enum": [
                  "manual",
                  "captured_hdr",
                  "captured_hdr_previous"
                ]
              }
            }
          },
          "final_ldr_pre_ui": {
            "type": "object",
            "description": "Final-resolution input profile. Nonidentity transforms use private floating-point processing and preserve the caller output format. Raw colour ignores this profile. reversible_proxy uses ratio-preserving log2(1+maximum)/32 compression before sRGB encoding. nvidia_reference uses filmic SDR and gamma 2.2 with source-based HDR restoration and highlight recovery; linear source declaration and frozen exposure are required.",
            "additionalProperties": false,
            "properties": {
              "domain": {
                "type": "string",
                "enum": [
                  "unknown",
                  "linear",
                  "srgb"
                ]
              },
              "transform": {
                "type": "string",
                "enum": [
                  "identity",
                  "linear_to_srgb",
                  "reversible_proxy",
                  "nvidia_reference"
                ]
              },
              "exposureMultiplier": {
                "type": "number",
                "minimum": 0.00390625,
                "maximum": 256
              },
              "exposureSource": {
                "type": "string",
                "enum": [
                  "manual",
                  "captured_hdr",
                  "captured_hdr_previous"
                ]
              }
            }
          },
          "nativeJitter": {
            "type": "boolean", "default": false,
            "description": "Session-only generic NGX jitter comparison for affine Before-DLSS inputs. Jitter uses the same sign as Streamline NGX and is mapped to native guide pixels. Compressed, face-mapped and packed stateless inputs supply zero because no global offset represents their spatially varying map. Does not enable temporal NR or alter downstream DLSS reset policy."
          },
          "nativeControlMask": {
            "type": "boolean", "default": false,
            "description": "Session-only SDK RGB strength-mask comparison on the existing actor provider-blending route. Uses the existing protection pass and a named RGBA8 mask, combined with the skin automask using Min. Other routes, including compressed Scene Before DLSS and face-detail mapping, retain their current compositor. Does not enlarge model or guide grids."
          },
          "compactInputs": {
            "type": "boolean",
            "description": "Default-off session-only compact C adapter. Requires stateless equal-grid character NR with legacy raw colour and no control mask; unsupported cases keep full coordinates. Uses measured 256/512/768 square capacities, initializes and evaluates the entire bucket at unchanged density, preserves full-eye normalized motion scaling and commits only owned output. Allocated compact buckets do not shrink. An allocated full-coordinate fallback is retained per physical slot until successful explicit nr_reset, including when current GPU bounds are pending, so readiness changes cannot oscillate allocation. Source-transport slot telemetry reports compactStorage, compactMinimumSide and compactFullCoordinateFallback. Histories and outputs remain private; creation pressure/unsupported failure retires safely and latches full-coordinate fallback until successful nr_reset. The 128 bucket failed captured-output equivalence and is excluded. No quality or net performance promotion."
          },
          "transportBypass": {
            "type": "boolean"
          },
          "diagnostics": {
            "type": "boolean"
          },
          "captureEngineExposure": {
            "type": "boolean",
            "description": "Development builds only; HDR observation is suspended while the NR master toggle is off."
          },
          "captureFrameEvidence": {
            "type": "boolean",
            "description": "Development builds only; recording is suspended while the NR master toggle is off. Arm frozen NR configuration/outcome evidence and CPU diagnostic timings for HMD screenshots. With GPU profiling enabled, the armed scopes also issue GPU detail timestamps. Does not enable colour passes or change input epochs; disable for performance baselines."
          },
          "applyModelEdit": {
            "type": "boolean"
          }
        }
      }
    }
  }
})schema");
	}

#endif
}

#ifdef DEVBENCH_BRIDGE_ENABLED
namespace NeuralRendering::Color
{
	nlohmann::json ConfigurationEvidenceJson(const Configuration& config)
	{
		return { { "settings", SettingsJson(config.settings) },
			{ "experiments", ExperimentsJson(config.experiments) } };
	}
	nlohmann::json ObservationEvidenceJson(const Observation& observation) { return ObservationJson(observation); }
	nlohmann::json ExposureEvidenceJson(const ExposureEvidence& evidence) { return EvidenceJson(evidence); }
	nlohmann::json ExposureLookupEvidenceJson(const ExposureEvidenceLookup& lookup)
	{
		const auto& k = lookup.key;
		return { { "key", { { "frame", k.frame }, { "epoch", k.epoch }, { "sequence", k.sequence } } },
			{ "available", lookup.evidence && lookup.evidence->readbackComplete },
			{ "reason", lookup.reason }, { "evidence", lookup.evidence ? EvidenceJson(*lookup.evidence) : Json(nullptr) } };
	}
	nlohmann::json MeasurementBatchEvidenceJson(const MeasurementBatch<Measurement>& batch)
	{
		Json samples = Json::array();
		for (std::uint32_t slot = 0; slot < batch.samples.size(); ++slot)
			if ((batch.receivedSlotMask & (1u << slot)) != 0)
				samples.push_back(MeasurementJson(batch.samples[slot]));
		const auto& k = batch.key;
		return { { "measurementBatchId", k.id }, { "expectedMeasurementSlotMask", k.expectedSlotMask },
			{ "frame", k.frame }, { "sourceWorldFrame", k.sourceWorldFrame }, { "generation", k.generation },
			{ "revision", k.revision }, { "insertionPoint", k.insertion }, { "atomicColourBatch", k.atomicStereo },
			{ "measurements", std::move(samples) } };
	}
}

#endif
NeuralRenderingFeature& NeuralRenderingFeature::Instance()
{
	static NeuralRenderingFeature instance;
	return instance;
}
void NeuralRenderingFeature::LoadSettings(nlohmann::json& object)
{
	try {
		LoadSettingsChecked(object);
	} catch (const std::exception& error) {
		logger::warn("[NeuralRendering] Invalid saved settings: {}", error.what());
	}
}
void NeuralRenderingFeature::LoadSettingsChecked(const nlohmann::json& object)
{
	Settings colour;
	if (object.contains("rendering") || object.contains("colour")) {
		Keys(object, { "schemaVersion", "rendering", "colour" });
		const auto schema = object.find("schemaVersion");
		if (schema == object.end() || !schema->is_number_integer() || *schema != 1)
			throw std::invalid_argument("unsupported neural-rendering settings schema");
		if (object.contains("colour"))
			ReadSettings(object.at("colour"), colour, true);
	} else {
		ReadSettings(object, colour, true);
	}
	if (object.contains("rendering")) {
		std::string error;
		if (!globals::features::upscaling.ApplyNeuralRenderingConfiguration(NeuralRendering::PersistentRenderingSettings(object.at("rendering")), error))
			throw std::invalid_argument(error);
	}
	if (!Registry::Instance().Configure(colour, {}))
		throw std::runtime_error("colour configuration was not accepted");
}
void NeuralRenderingFeature::SaveSettings(nlohmann::json& object)
{
	auto rendering = NeuralRendering::PersistentRenderingSettings(globals::features::upscaling.GetNeuralRenderingConfiguration());
	object = { { "schemaVersion", 1 },
		{ "rendering", std::move(rendering) },
		{ "colour", SettingsJson(Registry::Instance().Snapshot().settings) } };
}
void NeuralRenderingFeature::RestoreDefaultSettings()
{
	if (!globals::features::upscaling.ResetNeuralRenderingConfiguration()) {
		logger::warn("[NeuralRendering] Backend reset remains pending");
		return;
	}
	if (!Registry::Instance().Configure({}, {}))
		logger::warn("[NeuralRendering] Colour defaults could not be applied");
}
void NeuralRenderingFeature::EarlyPrepass()
{
	globals::features::upscaling.SetNeuralRenderingFeatureAvailable(loaded);
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (globals::features::upscaling.IsNeuralRenderingEnabled())
		ExposureCapture::Instance().RefreshProducers();
#endif
}
bool NeuralRenderingFeature::SupportsPerformanceCostMeasurement() const
{
	return NeuralRendering::Runtime::IsInstalled() && globals::features::upscaling.IsNeuralRenderingHardwareSupported() &&
	       !NeuralRendering::Runtime::GetDriverSupport().RequiresUpdate();
}

bool NeuralRenderingFeature::IsPerformanceToggleEnabled() const
{
	return globals::features::upscaling.settings.neuralRenderingEnabled;
}

bool NeuralRenderingFeature::IsPerformanceCostMeasurementEnabled() const
{
	const auto status = NeuralRendering::Renderer::Instance().GetSnapshot();
	return !status.failureLatched && !status.quarantined &&
	       globals::features::upscaling.IsNeuralRenderingRequested();
}

bool NeuralRenderingFeature::IsPerformanceCostMeasurementReady() const
{
	const auto status = NeuralRendering::Renderer::Instance().GetSnapshot();
	return !status.failureLatched && !status.quarantined &&
	       globals::features::upscaling.IsPerformanceCostMeasurementReady();
}

void NeuralRenderingFeature::SetPerformanceCostMeasurementEnabled(bool a_enabled)
{
	if (IsPerformanceToggleEnabled() == a_enabled)
		return;
	std::string error;
	if (!globals::features::upscaling.ToggleNeuralRendering(&error))
		logger::warn("[NeuralRendering] Performance toggle rejected: {}", error);
}

Feature::SettingsHeaderStatus NeuralRenderingFeature::GetSettingsHeaderStatus() const
{
	const auto& upscaling = globals::features::upscaling;
	if (!NeuralRendering::Runtime::IsInstalled())
		return { "Missing DLL", true, "Install the bundled NR component (Shaders/Upscaling/Streamline/nvngx_dlssnr.dll), then restart the game." };
	if (!upscaling.IsNeuralRenderingHardwareSupported())
		return { "Unavailable", true, "Neural Rendering is not supported by the current graphics hardware." };
	if (NeuralRendering::Runtime::GetDriverSupport().RequiresUpdate())
		return { "Update driver", true, "Neural Rendering requires a newer NVIDIA graphics driver. Update the driver and restart the game." };
	const auto status = NeuralRendering::Renderer::Instance().GetSnapshot();
	if (status.runtimeNeedsUpdatedDriver == true)
		return { "Update driver", true, "Neural Rendering requires a newer NVIDIA graphics driver. Update the driver and restart the game." };
	if (status.runtimeStatus == NeuralRendering::RuntimeStatus::VersionRejected)
		return { "Unsupported DLL", true, "The installed Neural Rendering runtime version is unsupported. Install the compatible bundled DLL and restart." };
	const bool failed = status.failureLatched || status.quarantined;
	if (failed) {
		const char* recovery = status.quarantined           ? "Restart the game; NR cannot recover safely in this session." :
		                       status.stallRecovery.pending ? "Wait for GPU recovery; NR retries automatically." :
		                                                      "Open Mode and use Reset Neural Rendering Runtime to retry.";
		return { "Paused", true, std::format("{} {}", status.detail.empty() ? "NR stopped after a runtime failure." : status.detail, recovery) };
	}
	if (!upscaling.IsNeuralRenderingUpscalingAvailable())
		return { "Waiting", true, upscaling.GetNeuralRenderingUpscalingWaitMessage() };
	if (!upscaling.settings.neuralRenderingEnabled)
		return { "Off", true, "Neural Rendering is turned off. Use Enabled to turn it on; your settings are preserved." };
	if (upscaling.settings.neuralRenderingPauseInCombat) {
		const auto pause = upscaling.GetNeuralCombatPauseSnapshot();
		if (pause.IsPaused()) {
			if (pause.phase == NeuralRendering::CombatPausePhase::Combat)
				return { "Paused", true, "NR is paused during combat. Normal upscaling continues." };
			if (pause.phase == NeuralRendering::CombatPausePhase::Cooldown)
				return { "Paused", true, std::format("NR resumes in {:.1f} seconds of active gameplay.", static_cast<double>(pause.remainingMs) / 1000.0) };
			return { "Paused", true, "NR combat pause is waiting for active gameplay." };
		}
	}
	const bool recovering = upscaling.IsNeuralRenderingRequested() && status.memoryRecovery.phase != NeuralRendering::MemoryRecoveryPhase::Ready &&
	                        status.memoryRecovery.phase != NeuralRendering::MemoryRecoveryPhase::Probation;
	const bool needsFov = NeuralRendering::RequiresFoveatedMask(upscaling.GetNeuralRenderingMode(), upscaling.settings.neuralRenderingFovOnly,
		globals::game::isVR, upscaling.settings.neuralRenderingRenderscaleFov);
	const bool waiting = needsFov && !upscaling.IsNeuralRenderingFovConfigurationAvailable();
	if (recovering) {
		const char* stage = status.memoryRecovery.phase == NeuralRendering::MemoryRecoveryPhase::Retiring ? "releasing graphics resources" :
		                    status.memoryRecovery.phase == NeuralRendering::MemoryRecoveryPhase::Waiting  ? "waiting for GPU memory" :
		                                                                                                    "rebuilding graphics resources";
		return { "Recovering", true, std::format("NR is {} and will resume automatically. Normal rendering continues; settings are kept.", stage) };
	}
	if (waiting)
		return { "Waiting", true, "This NR mode requires a configured FOV mask. Complete Display > VR > FOV setup." };
	std::string runtimeInfo;
	if (status.memoryRecovery.phase == NeuralRendering::MemoryRecoveryPhase::Probation)
		runtimeInfo = "NR is active while memory stability is checked.";
	else if (status.memoryConservation.active)
		runtimeInfo = "NR is releasing unused buffers to save GPU memory without changing image quality.";
	if (status.pressureResolutionEnabled && status.effectiveModelResolutionPercent < upscaling.settings.neuralRenderingModelResolutionPercent)
		runtimeInfo += std::format(" NR resolution is {}% (requested {}%) while GPU memory is under pressure.", status.effectiveModelResolutionPercent, upscaling.settings.neuralRenderingModelResolutionPercent);
	switch (status.runtimeStatus) {
	case NeuralRendering::RuntimeStatus::NotProbed:
		return { "Not started", true, "Resume gameplay with game menus closed.", true };
	case NeuralRendering::RuntimeStatus::Ready:
		return { "DLL checked", false, runtimeInfo };
	case NeuralRendering::RuntimeStatus::Initialized:
		if (status.outputCommitted && status.pressureResolutionEnabled &&
			status.effectiveModelResolutionPercent < upscaling.settings.neuralRenderingModelResolutionPercent)
			return { "Memory limited", true, runtimeInfo };
		return { status.outputCommitted ? "Evaluated" : "Initialized", false, runtimeInfo };
	default:
		return { "Unavailable", true, status.detail.empty() ? "Neural Rendering could not initialize or evaluate. Check CSX.log for the failure reason." : status.detail };
	}
}

void NeuralRenderingFeature::DrawSettingsEnabledControl()
{
	globals::features::upscaling.DrawNeuralRenderingEnableControl();
}

std::string_view NeuralRenderingFeature::GetSettingsFooterText() const
{
	const auto& upscaling = globals::features::upscaling;
	if (upscaling.GetNeuralRenderingMode() == NeuralRendering::RenderingMode::ReducedResolution)
		return globals::game::isVR ? "Requires scaled DLSS. In VR, turn Render Scale on." : "Requires scaled DLSS.";
	return globals::game::isVR ? "Runs after upscaling. Coverage follows VR > FOV." : "Runs after upscaling at output resolution.";
}

void NeuralRenderingFeature::DrawSettings()
{
	globals::features::upscaling.DrawNeuralRenderingSettings(
		globals::features::upscaling.GetUpscaleMethod(), [this](bool diagnosticsOnly) { DrawColourSettings(diagnosticsOnly); });
}
void NeuralRenderingFeature::DrawColourSettings(bool a_diagnosticsOnly)
{
	auto settingsAvailabilityGuard = Util::DisableGuard(!globals::features::upscaling.IsNeuralRenderingEnabled());
	const auto& upscaling = globals::features::upscaling;
	auto fovAvailabilityGuard = Util::DisableGuard(
		NeuralRendering::RequiresFoveatedMask(upscaling.GetNeuralRenderingMode(), upscaling.settings.neuralRenderingFovOnly, globals::game::isVR, upscaling.settings.neuralRenderingRenderscaleFov) &&
		!upscaling.IsNeuralRenderingFovConfigurationAvailable(upscaling.GetUpscaleMethod()));
	const bool showDiagnostics = NeuralRendering::kDevelopmentDiagnostics && globals::state && globals::state->IsDeveloperMode();
	auto config = Registry::Instance().Snapshot();
	bool changed = false;
	if (!a_diagnosticsOnly) {
		changed |= Util::Widgets::Checkbox("Enable colour processing", &config.settings.enabled);
		if (auto tooltip = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted("Applies your colour choices below. Off keeps NR on and uses its original colours.");
		const auto colourDisabled = Util::DisableGuard(!config.settings.enabled);
		const std::array<MenuUI::Choice, 4> colourModes{ { { "original", "Original", "Use the model's colours", "Keeps the colours produced by NR without correcting them to match the game." },
			{ "managed", "Managed (experimental)", "Session calibration", "Tests an alternative colour correction. Adjustments last only for this game session." },
			{ "preserve", "Preserve source", "Keep the game's lighting", "Keeps the game's colours while adding NR detail. Use the sliders below to control the changes." },
			{ "lighting", "Neural lighting", "Allow lighting changes", "Keeps the game's colours while allowing NR to change lighting and brightness detail." } } };
		static_assert(colourModes.size() == static_cast<std::size_t>(Mode::Count));
		std::vector<MenuUI::Choice> visibleModes;
		std::vector<Mode> modeValues;
		int selected = -1;
		for (std::size_t index = 0; index < colourModes.size(); ++index) {
			const auto mode = static_cast<Mode>(index);
			if (mode == Mode::Managed && !showDiagnostics)
				continue;
			if (config.settings.mode == mode)
				selected = static_cast<int>(visibleModes.size());
			visibleModes.push_back(colourModes[index]);
			modeValues.push_back(mode);
		}
		const int choice = MenuUI::ChoiceCards("Colour mode", selected, visibleModes);
		if (choice >= 0) {
			config.settings.mode = modeValues[choice];
			changed = true;
		}

		if (config.settings.mode == Mode::Managed) {
			ImGui::TextDisabled("Managed calibration active");
			if (auto tooltip = Util::HoverTooltipWrapper()) {
				ImGui::TextWrapped("Managed is experimental colour/exposure reconstruction with no validated production calibration. Preservation sliders do not apply.");
#ifdef DEVBENCH_BRIDGE_ENABLED
				ImGui::TextWrapped(showDiagnostics ?
									   "Adjust its session-only calibration under Colour experiments and diagnostics. Identity calibration can look like Original." :
									   "Your saved mode is retained. Choose Original or Preserve source, or set Log Level to Debug to inspect its calibration.");
#else
				ImGui::TextWrapped("Your saved mode is retained. Choose Original or Preserve source.");
#endif
			}
		}
		const bool usesSourceColourReconstruction =
			config.settings.mode == Mode::PreserveSource || config.settings.mode == Mode::NeuralLighting;
		{
			const bool preservationActive = config.EffectiveMode() == Mode::PreserveSource && config.settings.appearanceMix < 1.0f &&
			                                config.settings.detailStrength > 0.0f && config.settings.maximumDetailStops > 0.0f;
			auto preservationGuard = Util::DisableGuard(!preservationActive);
			float preservationPercent = config.settings.lightingPreservation * 100.0f;
			if (Util::Widgets::SliderFloat("Lighting preservation", &preservationPercent, 0, 100, "%.0f%%", ImGuiSliderFlags_AlwaysClamp)) {
				config.settings.lightingPreservation = preservationPercent / 100.0f;
				changed = true;
			}
			if (auto tooltip = Util::HoverTooltipWrapper())
				ImGui::TextUnformatted("100% keeps the game's overall lighting; 0% allows NR to change it. Fine detail can remain. Available with Preserve source.");
		}
		if (config.settings.mode == Mode::NeuralLighting)
			ImGui::TextWrapped("Neural lighting allows lighting changes. Lighting preservation and Neural appearance mix do not apply.");
		else if (config.settings.mode != Mode::PreserveSource)
			ImGui::TextWrapped("Choose Preserve source to adjust lighting preservation.");
		else if (!config.settings.enabled)
			ImGui::TextWrapped("Enable colour processing to apply lighting preservation. Your settings are retained.");
		else if (config.settings.appearanceMix == 1.0f)
			ImGui::TextWrapped("Lower Neural appearance mix below 1 to use lighting preservation.");
		else if (config.settings.detailStrength == 0.0f || config.settings.maximumDetailStops == 0.0f)
			ImGui::TextWrapped("Raise Detail contribution and Maximum detail gain above zero to use lighting preservation.");
		if (usesSourceColourReconstruction) {
			changed |= Util::Widgets::SliderFloat("Detail contribution", &config.settings.detailStrength, 0, 2, "%.3f", ImGuiSliderFlags_AlwaysClamp);
			if (auto tooltip = Util::HoverTooltipWrapper())
				ImGui::TextUnformatted("Sets how much NR brightness detail is added to the game's colours: 0 removes it, 1 is normal, and 2 doubles it.");
		}
		if (config.settings.mode == Mode::PreserveSource) {
			changed |= Util::Widgets::SliderFloat("Neural appearance mix", &config.settings.appearanceMix, 0, 1, "%.3f", ImGuiSliderFlags_AlwaysClamp);
			if (auto tooltip = Util::HoverTooltipWrapper())
				ImGui::TextUnformatted("Blends from the game's colours with NR detail at 0 to the full NR appearance at 1.");
		}
		if (usesSourceColourReconstruction) {
			changed |= Util::Widgets::SliderFloat("Maximum detail gain (stops)", &config.settings.maximumDetailStops, 0, 2, "%.3f", ImGuiSliderFlags_AlwaysClamp);
			if (auto tooltip = Util::HoverTooltipWrapper())
				ImGui::TextUnformatted("Limits added brightness changes. 1 stop allows up to twice or half the original brightness. Neural appearance mix is applied separately.");
		}
	}
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (a_diagnosticsOnly && showDiagnostics && ImGui::TreeNode("Colour experiments and diagnostics")) {
		if (config.experiments.captureEngineExposure || config.experiments.captureFrameEvidence || config.experiments.diagnostics) {
			ImGui::TextWrapped("Diagnostic captures are active and add overhead.");
			if (ImGui::Button("Stop diagnostic captures")) {
				config.experiments.captureEngineExposure = false;
				config.experiments.captureFrameEvidence = false;
				config.experiments.diagnostics = false;
				changed = true;
			}
			if (auto tooltip = Util::HoverTooltipWrapper())
				ImGui::TextUnformatted("Stops manual captures and samples without changing the image. Exposure experiments may still require capture.");
		}
		changed |= Util::Widgets::Checkbox("Apply neural edit (A/B; inference stays running)", &config.experiments.applyModelEdit);
		if (auto tooltip = Util::HoverTooltipWrapper()) {
			ImGui::TextUnformatted("Show/hide the edit while inference runs for matched-scene comparisons. Use the main NR switch to measure NR-off cost.");
			ImGui::TextWrapped("Save Settings stores colour mode and sliders. Experiments are session-only. Defaults: Apply neural edit on; capture, samples and bypass off; Identity input transform.");
		}
		MenuUI::SectionPanelScope sectionPanels;
		MenuUI::SectionHeading("Exposure and assessment", "Capture HDR AvgTex.y/x and frame gamma from the matching source frame. If capture arrives after early NR, evidence is unavailable; no previous-frame substitution. This does not establish NR's expected colour space.");
		changed |= Util::Widgets::Checkbox("Capture engine HDR exposure", &config.experiments.captureEngineExposure);
		if (auto tooltip = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted("Record HDR exposure for diagnostics and experiments. Recording alone does not change NR colour or select exposure correction.");
		changed |= Util::Widgets::Checkbox("Capture HMD frame provenance", &config.experiments.captureFrameEvidence);
		if (auto tooltip = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted("Attach source-frame and NR settings evidence to HMD captures without changing the image. Identifies the exact comparison settings.");
		for (std::size_t i = 0; i < config.experiments.profiles.size(); ++i) {
			ImGui::PushID(static_cast<int>(i));
			ImGui::Separator();
			ImGui::TextUnformatted(i ? "Final LDR pre-UI" : "Upscaled Centre");
			auto& p = config.experiments.profiles[i];
			int domain = static_cast<int>(p.domain), transform = static_cast<int>(p.transform);
			changed |= Util::Widgets::Combo("Source-domain candidate", &domain, "Unknown/native\0Linear RGB\0sRGB encoded\0");
			if (auto tooltip = Util::HoverTooltipWrapper())
				ImGui::TextUnformatted("Declare input colour interpretation for experiments. Non-identity transforms require Linear RGB; other choices restore Identity.");
			p.domain = static_cast<Domain>(domain);
			if (p.domain != Domain::Linear && p.transform != Transform::Identity) {
				p.transform = Transform::Identity;
				changed = true;
			}
			if (p.domain == Domain::Linear) {
				transform = static_cast<int>(p.transform);
				changed |= Util::Widgets::Combo("Model input transform", &transform, "Identity\0Linear to sRGB\0Reversible proxy + sRGB\0NVIDIA reference SDR + highlights\0");
				if (auto tooltip = Util::HoverTooltipWrapper())
					ImGui::TextUnformatted("Identity keeps input colour. The NVIDIA reference comparison applies filmic SDR with gamma 2.2 and restores HDR using the same exposure, while preserving highlights. It is not an invertible codec or a calibrated Skyrim preset.");
				p.transform = static_cast<Transform>(transform);
			}
			if (p.transform == Transform::Identity) {
				p.exposureMultiplier = 1;
				p.exposureSource = ExposureSource::Manual;
			} else {
				int source = static_cast<int>(p.exposureSource);
				changed |= Util::Widgets::Combo("Exposure source", &source, "Manual calibration\0Captured engine HDR (current frame)\0Captured engine HDR (previous frame)\0");
				if (auto tooltip = Util::HoverTooltipWrapper())
					ImGui::TextUnformatted("Use manual calibration or HDR exposure captured from the matching current/previous source frame. Previous-frame capture supports early-route experiments; missing evidence cannot provide correction.");
				p.exposureSource = static_cast<ExposureSource>(source);
				float stops = std::log2(p.exposureMultiplier);
				if (Util::Widgets::SliderFloat("Calibration multiplier (EV)", &stops, -8, 8, "%.3f", ImGuiSliderFlags_AlwaysClamp)) {
					p.exposureMultiplier = std::exp2(stops);
					changed = true;
				}
				if (auto tooltip = Util::HoverTooltipWrapper())
					ImGui::TextUnformatted("Adjust exposure before the model and undo it in reconstruction. +1 EV doubles it; -1 EV halves it. Multiplies the selected exposure source.");
			}
			ImGui::PopID();
		}
		changed |= Util::Widgets::Checkbox("Native jitter (affine inputs only)", &config.experiments.nativeJitter);
		if (auto tooltip = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted("Compare generic NGX jitter offsets on affine Before-DLSS inputs. Compressed face mapping retains stateless NR with zero global jitter; downstream DLSS history policy is unchanged.");
		changed |= Util::Widgets::Checkbox("Native RGB control mask (provider blending)", &config.experiments.nativeControlMask);
		if (auto tooltip = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted("Compare the SDK RGB strength mask with the skin automask. Applies only when actor provider blending is selected; compressed Scene NR keeps the existing compositor and fixed sampling grid.");
		changed |= Util::Widgets::Checkbox("Transport bypass (skip neural evaluation)", &config.experiments.transportBypass);
		if (auto tooltip = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted("Skip model evaluation to inspect colour transport. Diagnostic only; not a valid NR performance result.");
		changed |= Util::Widgets::Checkbox("Bounded asynchronous colour samples", &config.experiments.diagnostics);
		if (auto tooltip = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted("Collect small asynchronous input/output colour samples. Off stops new samples without changing colour mode.");
		if (ImGui::Button("Reset assessment overrides")) {
			config.experiments = {};
			changed = true;
		}
		if (auto tooltip = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted("Reset session-only colour experiments, calibration, captures and bypasses. Keep saved colour mode and preservation sliders.");
		MenuUI::SectionPanelScope::CloseCurrent();
		if (ImGui::TreeNode("Colour diagnostics")) {
			const auto text = StatusJson().dump(2);
			ImGui::TextUnformatted(text.c_str());
			ImGui::TreePop();
		}
		static std::string assets;
		if (ImGui::Button("Check installed colour shaders"))
			assets = AssetsJson().dump(2);
		if (auto tooltip = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted("Check required colour shader files and report their identities. Does not compile them or validate rendered output.");
		if (!assets.empty())
			ImGui::TextUnformatted(assets.c_str());
		ImGui::TreePop();
	}
#endif
	if (changed && !Registry::Instance().Configure(config.settings, config.experiments, config.revision))
		ImGui::TextWrapped("Settings changed concurrently; retry after the next UI refresh.");
}
void NeuralRenderingFeature::DataLoaded()
{
	CharacterCategoryAuthoring::DataLoaded();
	globals::features::upscaling.SetNeuralRenderingFeatureAvailable(loaded);
	BuildProvenance::InstallDevBench();
	VRRenderScaleDevBenchBridge::RegisterNeuralRenderingTool();
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (auto* host = DevBenchAPI::GetDevBenchInterface001()) {
		static const std::string descriptor = Descriptor().dump();
		host->RegisterTool("communityshaders.nr_color", descriptor.c_str(), &Handler, nullptr);
		logger::info("[NRColor] Registered communityshaders.nr_color v3");
	}
#endif
}
