#include "Features/Upscaling.h"
#include "Deferred.h"
#include "Features/FoveatedCommon.h"
#include "Features/RenderDoc.h"
#include "Features/ReverseZ.h"
#include "Features/ScreenshotFeature.h"
#include "Features/Upscaling/Detail/DeviceLoss.h"
#include "Features/Upscaling/Detail/Diagnostics.h"
#include "Features/Upscaling/Detail/Foveation.h"
#include "Features/Upscaling/Detail/OpenComposite.h"
#include "Features/Upscaling/Detail/ProviderSelection.h"
#include "Features/Upscaling/Detail/RenderDoc.h"
#include "Features/Upscaling/Detail/ResourceKey.h"
#include "Features/Upscaling/Detail/ScopeExit.h"
#include "Features/Upscaling/Detail/Settings.h"
#include "Features/Upscaling/Detail/Sharpening.h"
#include "Features/Upscaling/Detail/Texture.h"
#include "Features/Upscaling/Detail/VRLoadProbe.h"
#include "Features/Upscaling/Detail/VRLoading.h"
#include "Features/Upscaling/Detail/VRMenu.h"
#include "Features/Upscaling/Detail/VRPolicy.h"
#include "Features/Upscaling/Detail/VRPreparation.h"
#include "Features/Upscaling/Detail/VRRelatch.h"
#include "Features/Upscaling/Detail/VRSubmit.h"
#include "Features/Upscaling/Detail/VRTargets.h"
#include "Features/Upscaling/Detail/VRTransition.h"
#include "Features/Upscaling/Detail/VendorResources.h"
#include "Features/Upscaling/Detail/WorkFrame.h"
#include "Features/Upscaling/FSRColorContractDevBenchBridge.h"
#include "Features/Upscaling/FSRTemporalTuningDevBenchBridge.h"
#include "Features/Upscaling/FaceGenCopy.h"
#include "Features/Upscaling/FoveatedBlendPolicy.h"
#include "Features/Upscaling/MotionSharpeningSettings.h"
#include "Features/Upscaling/NeuralRendering/ConfigurationSerialization.h"
#include "Features/Upscaling/NeuralRendering/Renderer.h"
#include "Features/Upscaling/NvidiaComIdentity.h"
#include "Features/Upscaling/ReflexPolicy.h"
#include "Features/Upscaling/UpscalingProviderSelectionPolicy.h"
#include "Features/Upscaling/VRRenderScaleDevBenchBridge.h"
#include "Features/Upscaling/VRRenderScaleModePolicy.h"
#include "Features/VR.h"
#include "Features/VR/StabilizerIntegration.h"
#include "GpuPass.h"
#include "Hooks.h"
#include "Menu.h"
#include "RE/B/BSOpenVR.h"
#include "RE/B/BarterMenu.h"
#include "RE/D/DialogueMenu.h"
#include "RE/M/MapMenu.h"
#include "RE/R/RaceSexMenu.h"
#include "RE/S/StatsMenu.h"
#include "ShaderCache.h"
#include "State.h"
#include "Utils/ComIdentity.h"
#include "Utils/D3D.h"
#include "Utils/D3DContextProtection.h"
#include "Utils/FileSystem.h"
#include "Utils/FullscreenPassState.h"
#include "Utils/Game.h"
#include "Utils/ImportThunk.h"
#include "Utils/MenuLookup.h"
#include "Utils/NormalizedCoordinates.h"
#include "Utils/OpenCompositeInterop.h"
#ifdef DEVBENCH_BRIDGE_ENABLED
#	include "Diagnostics/GpuCrashDiagnostics.h"
#	include "Features/Upscaling/ColourPipelineProbe.h"
#endif
#include <Windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cwctype>
#include <dxgi1_5.h>
#include <exception>
#include <filesystem>
#include <limits>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

using namespace UpscalingDetail;

namespace UpscalingDetail
{
	constexpr UINT kNvidiaVendorId = 0x10DE;

	UpscalingProviderSelectionPolicy::Selection GetProviderSelection(
		Upscaling::UpscaleMethod a_primaryMethod)
	{
		return UpscalingProviderSelectionPolicy::SelectWithAdapterQuery(
			{
				.primaryRequestsDLSS = a_primaryMethod == Upscaling::UpscaleMethod::kDLSS,
				.providerCheckComplete = Upscaling::streamline.featureCheckComplete,
				.dlssAvailable = Upscaling::streamline.featureDLSS,
			},
			[] { return Upscaling::fidelityFX.GetCurrentAdapterVendorID(); });
	}

	VRRenderScalePreparationPolicy::Key BuildVRRenderScalePreparationKey(
		const Upscaling& a_upscaling,
		const Upscaling::VRRenderScaleDesiredProfile& a_request)
	{
		const uint32_t displayEyeWidth = a_upscaling.perfMode.trueHMDEyeWidth;
		const uint32_t displayEyeHeight = a_upscaling.perfMode.trueHMDEyeHeight;
		const float renderScale = Upscaling::GetQualityModeResolutionScale(
			std::min(a_request.qualityMode, Upscaling::kQualityModeMaxIndex));
		return {
			.vrRuntime = globals::game::isVR,
			.requestID = a_request.requestID,
			.transitionEpoch = a_request.transitionEpoch,
			.optionsGeneration = a_request.preparationOptionsGeneration,
			.shaderDefinesGeneration = globals::state ?
			                               globals::state->GetShaderDefinesGeneration() :
			                               0,
			.deviceIdentity = reinterpret_cast<uintptr_t>(globals::d3d::device),
			.method = static_cast<uint32_t>(a_request.method),
			.qualityMode = a_request.qualityMode,
			.dlssPreset = a_request.dlssPreset,
			.renderEyeWidth = Upscaling::ScaleVRRenderDimension(
				displayEyeWidth,
				renderScale),
			.renderEyeHeight = Upscaling::ScaleVRRenderDimension(
				displayEyeHeight,
				renderScale),
			.displayEyeWidth = displayEyeWidth,
			.displayEyeHeight = displayEyeHeight,
			.renderScaleEnabled = a_request.renderScaleModeEnabled,
			.fsr4RuntimeEnabled = a_request.fsr4RuntimeEnabled,
		};
	}

	constexpr float kDLSSRCASSharpnessOverdrive = MotionSharpening::kMaximumRCASGain;
	constexpr float kDLSSLumaSharpnessOverdrive = MotionSharpening::kMaximumLumaGain;

	// The route-owned wall clock begins when the source LoadingMenu closes. The
	// soft deadline starts a bounded grace in which the existing black keepalive
	// continues while an exact vendor stereo release can still qualify. The hard
	// deadline bounds only CS's black presentation extension, never Skyrim's own
	// load.
	// Preserve the validated 6 s main-load, 3 s in-game, and 1 s transition fade
	// windows. The common grace bounds pre-mutation cancellation at 6.5 s, 3.5 s,
	// and 1.5 s respectively without exposing a partially mutated generation.
	// Make unusually long protected recovery visible without sampling or
	// publishing an incoherent game target. Ordinary holds remain opaque black;
	// only a live recovery owner beyond 6.5 seconds receives the low-intensity cue.
	// Normal recovery retains every conservative memory gate. After mutation has
	// remained unresolved for two seconds, one exact-owner attempt may use the
	// deliberately relaxed emergency commit policy below. Stalled ownership or
	// provider paths retain the 15-second ceiling; one-way evidence that recovery
	// has claimed the exact one-shot creator, or reached a later irreversible
	// reconciliation/publication milestone, extends the immutable chain ceiling to
	// 60 seconds. Reversible memory/resource readiness remains on 15 seconds.
	// An attached debugger receives 120 seconds because wall time is then weak
	// liveness evidence. These timings are suggested starting values, not values
	// established by live qualification.
	constexpr uint64_t kVRRenderScalePostMutationProgressingDeadlineMilliseconds = 60000u;
	// Emergency recovery keeps the target-specific 4x/8x projection, applies a
	// fixed floor for creator/system transients not modeled by the resource key,
	// and relaxes only the normal dynamic 8-16 GiB reserve. The final 2 GiB commit
	// reserve remains mandatory.
	// Application-defined noncontinuable exception: "RSC" (Render Scale
	// Catastrophe). This intentionally reaches Crash Logger's exception path;
	// report_and_fail/TerminateProcess alone would not provide that context.
	[[noreturn]] void RaiseVRRenderScaleTerminalFailure(std::span<const ULONG_PTR> a_arguments) noexcept
	{
		::RaiseException(kVRRenderScaleTerminalFailureExceptionCode, EXCEPTION_NONCONTINUABLE,
			static_cast<DWORD>(a_arguments.size()), a_arguments.data());
		::TerminateProcess(::GetCurrentProcess(), static_cast<UINT>(kVRRenderScaleTerminalFailureExceptionCode));
		std::terminate();
	}

	const char* GetVRRenderScalePostMutationProgressPhaseName(
		VRVendorRelatchPolicy::PostMutationProgressPhase a_phase) noexcept
	{
		using Phase = VRVendorRelatchPolicy::PostMutationProgressPhase;
		switch (a_phase) {
		case Phase::None:
			return "none";
		case Phase::MutationEntered:
			return "mutation_entered";
		case Phase::TableChanged:
			return "table_changed";
		case Phase::EmergencyRecoveryRequested:
			return "emergency_recovery_requested";
		case Phase::RecoveryResourcesReady:
			return "recovery_resources_ready";
		case Phase::EmergencyCreatorClaimed:
			return "emergency_creator_claimed";
		case Phase::EngineTargetsReconciled:
			return "engine_targets_reconciled";
		case Phase::ContractPublished:
			return "contract_published";
		case Phase::PresentationStabilizing:
			return "presentation_stabilizing";
		default:
			return "unknown";
		}
	}

	uint64_t GetVRRenderScalePostMutationTerminalDeadlineMilliseconds(
		VRVendorRelatchPolicy::PostMutationProgressPhase a_phase) noexcept
	{
		return VRVendorRelatchPolicy::SelectPostMutationTerminalDeadline({
			.progressPhase = a_phase,
			.debuggerAttached = ::IsDebuggerPresent() != FALSE,
			.stalledDeadlineMs =
				kVRRenderScalePostMutationStalledDeadlineMilliseconds,
			.progressingDeadlineMs =
				kVRRenderScalePostMutationProgressingDeadlineMilliseconds,
			.debuggerDeadlineMs =
				kVRRenderScaleRecoverableDebuggerDeadlineMilliseconds,
		});
	}

	uint64_t GetVRRenderScaleRecoverableFallbackDeadlineMilliseconds() noexcept
	{
		return ::IsDebuggerPresent() != FALSE ?
		           kVRRenderScaleRecoverableDebuggerDeadlineMilliseconds :
		           kVRRenderScalePreMutationNativeFallbackAbsoluteDeadlineMilliseconds;
	}

	std::atomic_bool g_renderDocDllDetected{ false };
	std::atomic_bool g_renderDocUpscalingD3DHookBypassLogged{ false };

	bool ShouldEmitUpscalingDiagLogs()
	{
		auto* state = globals::state;
		return state && state->IsDeveloperMode();
	}

	std::uintptr_t GetCOMIdentityAddress(IUnknown* a_object)
	{
		if (!a_object)
			return 0;

		IUnknown* identity = nullptr;
		if (FAILED(a_object->QueryInterface(__uuidof(IUnknown), reinterpret_cast<void**>(&identity))) || !identity)
			return reinterpret_cast<std::uintptr_t>(a_object);

		auto identityRelease = ScopeExit([&]() {
			identity->Release();
		});
		return reinterpret_cast<std::uintptr_t>(identity);
	}

	bool IsRenderDocDllLoaded(bool a_probeProcess)
	{
		if (g_renderDocDllDetected.load(std::memory_order_acquire))
			return true;
		if (!a_probeProcess)
			return false;
		if (GetModuleHandleW(L"renderdoc.dll") == nullptr)
			return false;

		g_renderDocDllDetected.store(true, std::memory_order_release);
		return true;
	}

	bool IsRenderDocUpscalingBlocked(bool a_probeProcessForDll)
	{
		const auto& renderDoc = globals::features::renderDoc;
		return renderDoc.ShouldBlockUpscaling() ||
		       (IsRenderDocDllLoaded(a_probeProcessForDll) && !renderDoc.IsUpscalingCompatible());
	}

	const char* GetRenderDocUpscalingBlockReason()
	{
		const auto& renderDoc = globals::features::renderDoc;
		if (renderDoc.IsAvailable())
			return "RenderDoc VR compatibility requirements are not satisfied";
		return "renderdoc.dll is loaded";
	}

	void CopyResourceIfNonAliased(ID3D11DeviceContext* a_context, ID3D11Resource* a_dst, ID3D11Resource* a_src)
	{
		if (a_context && a_dst && a_src && a_dst != a_src) {
			a_context->CopyResource(a_dst, a_src);
		}
	}

	uint ClampToggleUInt(uint value)
	{
		return std::min<uint>(value, 1u);
	}

	uint ClampQualityModeUInt(uint value)
	{
		return std::min<uint>(value, Upscaling::kQualityModeMaxIndex);
	}

	uint ClampDLSSSharpenerModeUInt(uint value)
	{
		return std::min<uint>(value, Upscaling::kDLSSSharpenerModeMaxIndex);
	}

	Upscaling::UpscaleMethod ClampUpscaleMethod(uint value, Upscaling::UpscaleMethod maxMethod)
	{
		return static_cast<Upscaling::UpscaleMethod>(std::clamp(
			static_cast<int>(value),
			static_cast<int>(Upscaling::UpscaleMethod::kNONE),
			static_cast<int>(maxMethod)));
	}

	uint MigrateLegacyQualityModeUInt(uint value)
	{
		switch (value) {
		case 0:
			return 0u;
		case 1:
			return 3u;
		case 2:
			return 4u;
		case 3:
			return 5u;
		case 4:
			return 6u;
		// Preserve values written by transitional builds that introduced 0-6 modes
		// before `qualityModeSchemaVersion` existed.
		case 5:
		case 6:
			return value;
		default:
			return 6u;
		}
	}

	uint ClampStreamlineLogLevelUInt(uint value)
	{
		return std::min<uint>(value, 2u);
	}

	void DestroyTexture(Texture2D*& texture)
	{
		if (!texture)
			return;

		texture->srv = nullptr;
		texture->uav = nullptr;
		texture->rtv = nullptr;
		texture->dsv = nullptr;
		texture->resource = nullptr;
		delete texture;
		texture = nullptr;
	}

	float GetDLSSRCASSharpness(float a_sharpness)
	{
		const float clampedSharpness = std::clamp(a_sharpness, 0.0f, 1.0f);
		return exp2((2.0f * clampedSharpness) - 2.0f) * kDLSSRCASSharpnessOverdrive;
	}

	float GetDLSSLumaSharpness(float a_sharpness)
	{
		const float clampedSharpness = std::clamp(a_sharpness, 0.0f, 1.0f);
		return exp2((2.0f * clampedSharpness) - 2.0f) * kDLSSLumaSharpnessOverdrive;
	}

	const char* GetDLSSSharpenerModeName(Upscaling::DLSSSharpenerMode a_mode)
	{
		const uint index = static_cast<uint>(a_mode);
		if (index >= kDLSSSharpenerModeNames.size())
			return "RCAS";
		return kDLSSSharpenerModeNames[index];
	}

	bool DispatchDLSSSharpener(Upscaling& a_upscaling, ID3D11ShaderResourceView* a_inputSRV, ID3D11UnorderedAccessView* a_outputUAV,
		ID3D11ShaderResourceView* a_motionVectors, std::span<const MotionSharpening::Region> a_regions)
	{
		const MotionSharpening::Settings motionSettings{ a_upscaling.settings.motionAdaptiveRCAS,
			a_upscaling.settings.motionSharpnessAdjustment, a_upscaling.settings.motionSharpnessThreshold,
			a_upscaling.settings.motionSharpnessCap };
		const bool motionResourcesRequired = motionSettings.enabled && a_motionVectors && !a_regions.empty();
		const auto canDispatch = [&](const auto& a_sharpener) {
			return !a_upscaling.ShouldReuseOrdinarySaveResources() ||
			       a_sharpener.CanApplyWithoutResourceCreation(motionResourcesRequired);
		};
		switch (a_upscaling.GetDLSSSharpenerMode()) {
		case Upscaling::DLSSSharpenerMode::RCAS:
			if (!canDispatch(Upscaling::rcas))
				return false;
			return Upscaling::rcas.ApplyMotionAdaptiveSharpen(a_inputSRV, a_outputUAV,
				GetDLSSRCASSharpness(a_upscaling.settings.sharpnessDLSS), a_upscaling.settings.sharpnessDLSS,
				motionSettings,
				a_motionVectors, a_regions);
		case Upscaling::DLSSSharpenerMode::LumaUnsharp:
			if (!canDispatch(Upscaling::lumaSharpen))
				return false;
			return Upscaling::lumaSharpen.ApplyMotionAdaptiveSharpen(a_inputSRV, a_outputUAV,
				GetDLSSLumaSharpness(a_upscaling.settings.sharpnessDLSS), a_upscaling.settings.sharpnessDLSS,
				motionSettings, a_motionVectors, a_regions);
		case Upscaling::DLSSSharpenerMode::Off:
		default:
			return true;
		}
	}

	struct OpenCompositeSettingValue
	{
		bool value = false;
		std::string configPath;
	};

	struct OpenCompositeUpscalingSettings
	{
		OpenCompositeSettingValue dlssEnabled;
		OpenCompositeSettingValue fsrEnabled;
		OpenCompositeSettingValue dlaaEnabled;
		OpenCompositeSettingValue fsrNativeAA;
		OpenCompositeSettingValue fsr3PostAAEnabled;
	};

	struct DetectedOpenCompositeUpscalingBlocker
	{
		bool sessionResolved = false;
		bool active = false;
		std::string settingName;
		std::string configPath;
	};

	bool IsOpenCompositeExternalUpscalerActive(const Util::OCUExternalUpscalerState& a_state)
	{
		constexpr float kNativeRenderScaleEpsilon = 0.001f;
		const bool externalMethodSelected = a_state.method != 0;
		const bool externalRenderScaleActive =
			std::isfinite(a_state.renderScale) &&
			a_state.renderScale > 0.0f &&
			std::abs(a_state.renderScale - 1.0f) > kNativeRenderScaleEpsilon;

		return externalMethodSelected || externalRenderScaleActive;
	}

	void TraceOCUExternalMipBiasState(const Util::OCUExternalUpscalerState& a_state)
	{
		static bool logged = false;
		static float previousMipBias = std::numeric_limits<float>::quiet_NaN();
		static float previousRenderScale = std::numeric_limits<float>::quiet_NaN();
		static uint32_t previousMethod = std::numeric_limits<uint32_t>::max();
		static uint32_t previousFlags = std::numeric_limits<uint32_t>::max();

		const bool changed =
			!logged ||
			std::abs(previousMipBias - a_state.mipBias) > 0.0005f ||
			std::abs(previousRenderScale - a_state.renderScale) > 0.0005f ||
			previousMethod != a_state.method ||
			previousFlags != a_state.flags;

		if (!changed)
			return;

		logger::debug(
			"[MipBiasTrace] source=OpenCompositeUnleashedSharedState renderScale={:.3f} mipBias={:.3f} method={} flags=0x{:X}",
			a_state.renderScale,
			a_state.mipBias,
			a_state.method,
			a_state.flags);

		logged = true;
		previousMipBias = a_state.mipBias;
		previousRenderScale = a_state.renderScale;
		previousMethod = a_state.method;
		previousFlags = a_state.flags;
	}

	std::string_view TrimAsciiWhitespace(std::string_view value)
	{
		while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front())))
			value.remove_prefix(1);
		while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back())))
			value.remove_suffix(1);
		return value;
	}

	std::string ToLowerAscii(std::string_view value)
	{
		std::string result(value);
		std::ranges::transform(result, result.begin(), [](unsigned char c) {
			return static_cast<char>(std::tolower(c));
		});
		return result;
	}

	bool TryParseAsciiBoolSetting(std::string value, bool& outValue)
	{
		value = ToLowerAscii(TrimAsciiWhitespace(value));
		if (value == "true" || value == "yes" || value == "on" || value == "enabled" || value == "1") {
			outValue = true;
			return true;
		}
		if (value == "false" || value == "no" || value == "off" || value == "disabled" || value == "0") {
			outValue = false;
			return true;
		}
		return false;
	}

	std::string PathToDisplayString(const std::filesystem::path& path)
	{
		return path.string();
	}

	void AddUniquePath(std::vector<std::filesystem::path>& paths, const std::filesystem::path& path)
	{
		if (path.empty())
			return;

		auto normalized = path.lexically_normal().wstring();
		std::ranges::transform(normalized, normalized.begin(), [](wchar_t c) {
			return static_cast<wchar_t>(std::towlower(c));
		});

		const bool alreadyAdded = std::ranges::any_of(paths, [&](const std::filesystem::path& existing) {
			auto existingNormalized = existing.lexically_normal().wstring();
			std::ranges::transform(existingNormalized, existingNormalized.begin(), [](wchar_t c) {
				return static_cast<wchar_t>(std::towlower(c));
			});
			return existingNormalized == normalized;
		});
		if (!alreadyAdded)
			paths.push_back(path);
	}

	std::filesystem::path GetCurrentDirectoryPath()
	{
		std::wstring buffer(MAX_PATH, L'\0');
		const DWORD length = GetCurrentDirectoryW(static_cast<DWORD>(buffer.size()), buffer.data());
		if (length == 0)
			return {};

		if (length >= buffer.size()) {
			buffer.resize(length + 1);
			const DWORD retryLength = GetCurrentDirectoryW(static_cast<DWORD>(buffer.size()), buffer.data());
			if (retryLength == 0 || retryLength >= buffer.size())
				return {};
			buffer.resize(retryLength);
		} else {
			buffer.resize(length);
		}

		return std::filesystem::path(buffer);
	}

	std::filesystem::path GetLoadedOpenVRDirectory()
	{
		HMODULE openVRModule = GetModuleHandleW(L"openvr_api.dll");
		if (!openVRModule)
			return {};

		std::wstring buffer(MAX_PATH, L'\0');
		const DWORD length = GetModuleFileNameW(openVRModule, buffer.data(), static_cast<DWORD>(buffer.size()));
		if (length == 0 || length >= buffer.size())
			return {};

		buffer.resize(length);
		return std::filesystem::path(buffer).parent_path();
	}

	std::optional<bool> DetectOpenCompositeRuntime()
	{
		if (!globals::game::isVR)
			return false;

		const auto& cachedInfo = globals::features::vr.openVRInfo;
		if (cachedInfo.isAvailable)
			return cachedInfo.runtimeType == VRDetection::RuntimeType::OpenComposite;

		const auto detectedInfo = VRDetection::Detect();
		if (!detectedInfo.isAvailable)
			return std::nullopt;

		return detectedInfo.runtimeType == VRDetection::RuntimeType::OpenComposite;
	}

	std::vector<std::filesystem::path> GetOpenCompositeConfigCandidates()
	{
		std::vector<std::filesystem::path> candidates;

		const auto loadedOpenVRDirectory = GetLoadedOpenVRDirectory();
		if (!loadedOpenVRDirectory.empty())
			AddUniquePath(candidates, loadedOpenVRDirectory / L"opencomposite.ini");

		const auto currentDirectory = GetCurrentDirectoryPath();
		if (!currentDirectory.empty()) {
			AddUniquePath(candidates, currentDirectory / L"opencomposite.ini");
			AddUniquePath(candidates, currentDirectory / L"opencomposite_ext.ini");
		}

		return candidates;
	}

	bool TryReadIniBoolSetting(const CSimpleIniA& ini, const char* key, bool& outValue)
	{
		auto tryReadSection = [&](const char* section) {
			const char* rawValue = ini.GetValue(section, key, nullptr);
			return rawValue && TryParseAsciiBoolSetting(rawValue, outValue);
		};

		if (tryReadSection(""))
			return true;

		CSimpleIniA::TNamesDepend sections;
		ini.GetAllSections(sections);
		for (const auto& section : sections) {
			if (section.pItem && tryReadSection(section.pItem))
				return true;
		}

		return false;
	}

	void AccumulateOpenCompositeSettingValue(OpenCompositeSettingValue& setting, const CSimpleIniA& ini, const char* key, const std::filesystem::path& path)
	{
		bool parsedValue = false;
		if (!TryReadIniBoolSetting(ini, key, parsedValue))
			return;

		// This is conflict detection, not last-writer-wins configuration merging.
		if (!parsedValue || setting.value)
			return;

		setting.value = true;
		setting.configPath = PathToDisplayString(path);
	}

	OpenCompositeUpscalingSettings ReadOpenCompositeUpscalingSettings()
	{
		OpenCompositeUpscalingSettings settings;

		std::error_code ec;
		for (const auto& path : GetOpenCompositeConfigCandidates()) {
			if (!std::filesystem::exists(path, ec))
				continue;
			ec.clear();

			CSimpleIniA ini;
			ini.SetUnicode();
			const SI_Error rc = ini.LoadFile(path.c_str());
			if (rc < 0) {
				logger::warn("[Upscaling] Failed to read Open Composite config '{}': {}", PathToDisplayString(path), rc);
				continue;
			}

			AccumulateOpenCompositeSettingValue(settings.dlssEnabled, ini, "dlssEnabled", path);
			AccumulateOpenCompositeSettingValue(settings.fsrEnabled, ini, "fsrEnabled", path);
			AccumulateOpenCompositeSettingValue(settings.dlaaEnabled, ini, "dlaaEnabled", path);
			AccumulateOpenCompositeSettingValue(settings.fsrNativeAA, ini, "fsrNativeAA", path);
			AccumulateOpenCompositeSettingValue(settings.fsr3PostAAEnabled, ini, "fsr3PostAAEnabled", path);
		}

		return settings;
	}

	DetectedOpenCompositeUpscalingBlocker FindOpenCompositeUpscalingBlocker()
	{
		DetectedOpenCompositeUpscalingBlocker blocker;
		if (!globals::game::isVR) {
			blocker.sessionResolved = true;
			return blocker;
		}

		Util::OCUExternalUpscalerState externalState{};
		if (Util::TryReadOCUExternalUpscalerState(externalState) &&
			IsOpenCompositeExternalUpscalerActive(externalState)) {
			blocker.sessionResolved = true;
			blocker.active = true;
			blocker.settingName = "OpenCompositeUnleashedSharedState";
			blocker.configPath = "Local\\OpenCompositeUnleashedUpscalingState";
			return blocker;
		}

		const auto openCompositeRuntime = DetectOpenCompositeRuntime();
		if (!openCompositeRuntime.has_value())
			return blocker;

		blocker.sessionResolved = true;
		if (!*openCompositeRuntime)
			return blocker;

		const auto settings = ReadOpenCompositeUpscalingSettings();
		auto setBlocker = [&](const char* settingName, const OpenCompositeSettingValue& setting) {
			blocker.active = true;
			blocker.settingName = settingName;
			blocker.configPath = setting.configPath;
		};

		if (settings.dlaaEnabled.value)
			setBlocker("dlaaEnabled", settings.dlaaEnabled);
		else if (settings.fsrNativeAA.value)
			setBlocker("fsrNativeAA", settings.fsrNativeAA);
		else if (settings.fsr3PostAAEnabled.value)
			setBlocker("fsr3PostAAEnabled", settings.fsr3PostAAEnabled);
		else if (settings.dlssEnabled.value)
			setBlocker("dlssEnabled", settings.dlssEnabled);
		else if (settings.fsrEnabled.value)
			setBlocker("fsrEnabled", settings.fsrEnabled);

		return blocker;
	}

	enum class OpenCompositeUpscalingOwnership : uint8_t
	{
		Unresolved,
		Inactive,
		Active
	};

	struct OpenCompositeUpscalingBlockerCache
	{
		std::mutex lock;
		DetectedOpenCompositeUpscalingBlocker blocker;
		bool valid = false;
		std::atomic<OpenCompositeUpscalingOwnership> ownership = OpenCompositeUpscalingOwnership::Unresolved;
	};

	OpenCompositeUpscalingBlockerCache& GetOpenCompositeUpscalingBlockerCache()
	{
		static OpenCompositeUpscalingBlockerCache cache;
		return cache;
	}

	template <class TAccessor>
	auto AccessOpenCompositeUpscalingBlockerCache(bool a_forceRefresh, TAccessor&& a_accessor)
	{
		auto& cache = GetOpenCompositeUpscalingBlockerCache();
		std::lock_guard<std::mutex> lock(cache.lock);
		// Resolve startup ownership once; hook/backend ownership cannot change safely mid-session.
		if ((a_forceRefresh || !cache.valid) && !cache.blocker.sessionResolved) {
			cache.blocker = FindOpenCompositeUpscalingBlocker();
			cache.valid = true;
			if (cache.blocker.sessionResolved) {
				cache.ownership.store(
					cache.blocker.active ? OpenCompositeUpscalingOwnership::Active : OpenCompositeUpscalingOwnership::Inactive,
					std::memory_order_release);
			}
		}

		return std::forward<TAccessor>(a_accessor)(cache.blocker);
	}

	void SanitizeFrameGenerationSettings(Upscaling::Settings& settings)
	{
		// VR has no frame-generation path; saved requests must not gate other features.
		const bool isVR = REL::Module::IsVR();
		settings.frameGenerationMode = isVR ? 0u : ClampToggleUInt(settings.frameGenerationMode);
		settings.frameGenerationForceEnable = isVR ? 0u : ClampToggleUInt(settings.frameGenerationForceEnable);
	}

	void SanitizeUpscalingSettings(Upscaling::Settings& settings)
	{
		const Upscaling::Settings defaults{};
		settings.upscaleMethod = std::min<uint>(settings.upscaleMethod, static_cast<uint>(Upscaling::UpscaleMethod::kDLSS));
		settings.upscaleMethodNoDLSS = std::min<uint>(settings.upscaleMethodNoDLSS, static_cast<uint>(Upscaling::UpscaleMethod::kFSR));
		settings.qualityMode = ClampQualityModeUInt(settings.qualityMode);
		settings.dlssPreset = Upscaling::ClampDLSSPresetUInt(settings.dlssPreset);
		settings.renderScaleMode = ClampToggleUInt(settings.renderScaleMode);
		settings.perfMode = ClampToggleUInt(settings.perfMode);
		if (REL::Module::IsVR() && !IsRenderScaleQualityMode(settings.qualityMode)) {
			settings.perfMode = 0;
		} else if (REL::Module::IsVR() && settings.renderScaleMode) {
			settings.perfMode = 1;
		} else if (REL::Module::IsVR()) {
			settings.perfMode = 0;
		}
		settings.frameLimitMode = ClampToggleUInt(settings.frameLimitMode);
		SanitizeFrameGenerationSettings(settings);
		settings.streamlineLogLevel = ClampStreamlineLogLevelUInt(settings.streamlineLogLevel);
		settings.sharpnessFSR = ClampFiniteUnitRange(settings.sharpnessFSR, defaults.sharpnessFSR);
		if (!FSRTemporalTuningPolicy::IsValid(settings.fsrTemporalTuning)) {
			logger::warn("[Upscaling] Invalid FSR temporal tuning settings; restoring vendor defaults.");
			settings.fsrTemporalTuning = {};
		}
		settings.sharpnessDLSS = ClampFiniteUnitRange(settings.sharpnessDLSS, defaults.sharpnessDLSS);
		settings.dlssSharpener = ClampDLSSSharpenerModeUInt(settings.dlssSharpener);
		const auto motionSharpening = MotionSharpening::Sanitize({ settings.motionAdaptiveRCAS, settings.motionSharpnessAdjustment,
			settings.motionSharpnessThreshold, settings.motionSharpnessCap });
		settings.motionSharpnessAdjustment = motionSharpening.adjustment;
		settings.motionSharpnessThreshold = motionSharpening.thresholdPixels;
		settings.motionSharpnessCap = motionSharpening.strengthCap;
		settings.periphery_taa_center_blend_feather = ClampPeripheryTAACenterBlendFeather(settings.periphery_taa_center_blend_feather);
		SanitizeFoveatedSettings(settings);
		settings.periphery_taa_outer_scale = ClampPeripheryTAAOuterScaleForCenter(
			settings.periphery_taa_outer_scale,
			settings.periphery_taa_center_area);
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (settings.pipelineDiagnosticsStructured)
			settings.pipelineDiagnostics = true;
#endif
	}

	void ApplyLegacyFsr4RuntimeSelectionMigration(Upscaling::Settings& settings)
	{
		// The saved boolean is an explicit preference on every adapter family.
		settings.fsr4RuntimeSelectionSchemaVersion = std::max(
			settings.fsr4RuntimeSelectionSchemaVersion, Upscaling::kFsr4RuntimeSelectionSchemaVersion);
	}

	void ResetVRSpecificUpscalingSettings(Upscaling::Settings& settings)
	{
		settings.fsrSharedGuideInputs = true;
		settings.renderScaleMode = 0;
		settings.renderScaleLinkedToUpscaling = false;
		settings.perfMode = 0;
#ifdef DEVBENCH_BRIDGE_ENABLED
		settings.pipelineDiagnostics = false;
		settings.pipelineDiagnosticsStructured = false;
#endif
		settings.foveatedVendorDispatch = false;
		settings.neuralRenderingEnabled = false;
		settings.neuralRenderingInsertionPoint = static_cast<uint>(NeuralRendering::ResolveInsertionPoint(
			NeuralRendering::ClampRenderingMode(settings.neuralRenderingMode)));
		settings.neuralRenderingBatchedStereo = true;
		settings.neuralRenderingDirectCommit = true;
		const Upscaling::Settings defaults;
		settings.neuralRenderingPreset = defaults.neuralRenderingPreset;
		settings.neuralRenderingIntensity = defaults.neuralRenderingIntensity;
		settings.neuralRenderingLocalTone = defaults.neuralRenderingLocalTone;
		settings.neuralRenderingLocalStructure = defaults.neuralRenderingLocalStructure;
		settings.neuralRenderingSkinStructure = defaults.neuralRenderingSkinStructure;
		settings.neuralRenderingStyle = NeuralRendering::kDefaultStyle;
		settings.neuralRenderingNetwork = NeuralRendering::kNetworkDefault;
		settings.neuralRenderingAutoMask = true;
		settings.neuralRenderingUICorrection = false;
		settings.neuralRenderingCentralAreaPercent = NeuralRendering::kMaximumCentralAreaPercent;
		settings.neuralRenderingCentralFeatherPixels = NeuralRendering::kDefaultCentralFeatherPixels;
		settings.neuralRenderingSingleSubrectScale = 1.0f;
		settings.neuralRenderingBlendFeather = FoveatedCommon::kCenterFeather;
		settings.neuralCharacterSceneStrengthsEnabled = false;
		settings.neuralCharacterRenderingEnabled =
			NeuralRendering::CharacterPolicy::kDefaultEnabled;
		settings.neuralCharacterVisualIsolationEnabled =
			NeuralRendering::CharacterPolicy::kDefaultVisualIsolation;
		settings.neuralCharacterFacesEnabled =
			NeuralRendering::CharacterPolicy::kDefaultFaces;
		settings.neuralCharacterSkinEnabled =
			NeuralRendering::CharacterPolicy::kDefaultSkin;
		settings.neuralCharacterHairEnabled =
			NeuralRendering::CharacterPolicy::kDefaultHair;
		settings.neuralCharacterHumansEnabled = true;
		settings.neuralCharacterOtherHumanoidsEnabled = true;
		settings.neuralCharacterCreaturesEnabled = NeuralRendering::CharacterPolicy::kDefaultCreatures;
		settings.neuralCharacterAnimalsEnabled = NeuralRendering::CharacterPolicy::kDefaultAnimals;
		settings.neuralCharacterOtherActorsEnabled = NeuralRendering::CharacterPolicy::kDefaultOtherActors;
		settings.neuralCharacterProviderBlending = false;
		settings.neuralCharacterArmorEnabled = NeuralRendering::CharacterPolicy::kDefaultArmor;
		settings.neuralCharacterWeaponsEnabled = NeuralRendering::CharacterPolicy::kDefaultWeapons;
		settings.neuralCharacterFaceStrength =
			NeuralRendering::CharacterPolicy::kDefaultFaceStrength;
		settings.neuralCharacterSkinStrength =
			NeuralRendering::CharacterPolicy::kDefaultSkinStrength;
		settings.neuralCharacterHairStrength =
			NeuralRendering::CharacterPolicy::kDefaultHairStrength;
		settings.neuralCharacterArmorStrength =
			NeuralRendering::CharacterPolicy::kDefaultArmorStrength;
		settings.neuralCharacterWeaponsStrength =
			NeuralRendering::CharacterPolicy::kDefaultWeaponsStrength;
		settings.neuralCharacterMaximumDistanceMeters =
			NeuralRendering::CharacterPolicy::kDefaultMaximumDistanceMeters;
		settings.neuralCharacterFocusScale = NeuralRendering::CharacterPolicy::kDefaultFocusScale;
		settings.neuralCharacterAdaptiveRoiSelectionEnabled =
			NeuralRendering::CharacterPolicy::kDefaultAdaptiveRoiSelection;
		settings.neuralCharacterMinimumFacePixelSize =
			NeuralRendering::CharacterPolicy::kDefaultMinimumFacePixelSize;
		settings.neuralCharacterCropMode = NeuralRendering::CharacterPolicy::kDefaultCropMode;
		settings.neuralCharacterRoiMargin =
			NeuralRendering::CharacterPolicy::kDefaultRoiMargin;
		settings.neuralCharacterRoiHoldFrames =
			NeuralRendering::CharacterPolicy::kDefaultRoiHoldFrames;
		settings.neuralCharacterDepthAwareFeatherEnabled =
			NeuralRendering::CharacterPolicy::kDefaultDepthAwareFeather;
		settings.neuralCharacterVisibilityDepthTestEnabled =
			NeuralRendering::CharacterPolicy::kDefaultVisibilityDepthTest;
		settings.neuralCharacterFeatherRadius =
			NeuralRendering::CharacterPolicy::kDefaultFeatherRadius;
		settings.neuralCharacterDepthThreshold =
			NeuralRendering::CharacterPolicy::kDefaultFeatherDepthThreshold;
		settings.neuralCharacterDebugView = static_cast<uint>(
			NeuralRendering::CharacterDebugView::Off);
		settings.neuralCharacterMaskTestMode = static_cast<uint>(
			NeuralRendering::CharacterMaskTestMode::Authored);
		settings.foveatedCenterArea = 0.3f;
		settings.foveatedOuterBlendFeather = FoveatedCommon::kCenterFeather;
		settings.foveatedDisableOuterFeather = false;
		settings.foveatedCenterHorizontalScale = 1.0f;
		settings.foveatedBlendCurveEnabled = false;
		settings.foveatedBlendFalloff = FoveatedBlendPolicy::NeutralFalloff;
		settings.foveatedLeftEyeMaskOffsetX = 0.0f;
		settings.foveatedLeftEyeMaskOffsetY = 0.0f;
		settings.foveatedRightEyeMaskOffsetX = 0.0f;
		settings.foveatedRightEyeMaskOffsetY = 0.0f;
		settings.periphery_taa_center_area = 0.3f;
		settings.foveatedPeripheryMaskVisualization = false;
		settings.foveatedCalibrationReference = {};
		settings.foveatedMaskSetup = {};
		settings.foveatedAutomaticMaskScaling = 100.0f;
		settings.periphery_taa_enable = false;
		settings.periphery_taa_outer_scale = 0.80f;
		settings.periphery_taa_center_blend_feather = FoveatedCommon::kCenterFeather;
	}

	void StripVRSpecificUpscalingSettings(json& o_json)
	{
		o_json.erase("fsrSharedGuideInputs");
		o_json.erase("renderScaleMode");
		o_json.erase("renderScaleLinkedToUpscaling");
		o_json.erase("perfMode");
		o_json.erase("vrMenuBridgeDebugMode");
		o_json.erase("pipelineDiagnostics");
		o_json.erase("pipelineDiagnosticsStructured");
		o_json.erase("foveatedVendorDispatch");
		o_json.erase("neuralRenderingEnabled");
		o_json.erase("neuralRenderingInsertionPoint");
		o_json.erase("neuralRenderingOptimizedStereoPath");
		o_json.erase("neuralRenderingBatchedStereo");
		o_json.erase("neuralRenderingDirectCommit");
		o_json.erase("neuralRenderingPreset");
		o_json.erase("neuralRenderingIntensity");
		o_json.erase("neuralRenderingLocalTone");
		o_json.erase("neuralRenderingLocalStructure");
		o_json.erase("neuralRenderingSkinStructure");
		o_json.erase("neuralRenderingStyle");
		o_json.erase("neuralRenderingNetwork");
		o_json.erase("neuralRenderingAutoMask");
		o_json.erase("neuralRenderingUICorrection");
		o_json.erase("neuralRenderingSingleSubrectScale");
		o_json.erase("neuralRenderingBlendFeather");
		o_json.erase("neuralCharacterRenderingEnabled");
		o_json.erase("neuralCharacterSceneStrengthsEnabled");
		o_json.erase("neuralCharacterVisualIsolationEnabled");
		o_json.erase("neuralCharacterFacesEnabled");
		o_json.erase("neuralCharacterSkinEnabled");
		o_json.erase("neuralCharacterHairEnabled");
		o_json.erase("neuralCharacterHumansEnabled");
		o_json.erase("neuralCharacterOtherHumanoidsEnabled");
		o_json.erase("neuralCharacterCreaturesEnabled");
		o_json.erase("neuralCharacterAnimalsEnabled");
		o_json.erase("neuralCharacterOtherActorsEnabled");
		o_json.erase("neuralCharacterProviderBlending");
		o_json.erase("neuralCharacterArmorEnabled");
		o_json.erase("neuralCharacterWeaponsEnabled");
		o_json.erase("neuralCharacterFaceStrength");
		o_json.erase("neuralCharacterSkinStrength");
		o_json.erase("neuralCharacterHairStrength");
		o_json.erase("neuralCharacterArmorStrength");
		o_json.erase("neuralCharacterWeaponsStrength");
		o_json.erase("neuralCharacterMaximumDistanceMeters");
		o_json.erase("neuralCharacterAdaptiveRoiSelectionEnabled");
		o_json.erase("neuralCharacterFocusScale");
		o_json.erase("neuralCharacterMinimumFacePixelSize");
		o_json.erase("neuralCharacterCropMode");
		o_json.erase("neuralCharacterRoiMargin");
		o_json.erase("neuralCharacterRoiHoldFrames");
		o_json.erase("neuralCharacterDepthAwareFeatherEnabled");
		o_json.erase("neuralCharacterVisibilityDepthTestEnabled");
		o_json.erase("neuralCharacterFeatherRadius");
		o_json.erase("neuralCharacterDepthThreshold");
		o_json.erase("neuralCharacterDebugView");
		o_json.erase("neuralCharacterMaskTestMode");
		o_json.erase("foveatedCenterArea");
		o_json.erase("foveatedOuterBlendFeather");
		o_json.erase("foveatedDisableOuterFeather");
		o_json.erase("foveatedCenterHorizontalScale");
		o_json.erase("foveatedBlendCurveEnabled");
		o_json.erase("foveatedBlendFalloff");
		o_json.erase("foveatedLeftEyeMaskOffsetX");
		o_json.erase("foveatedLeftEyeMaskOffsetY");
		o_json.erase("foveatedRightEyeMaskOffsetX");
		o_json.erase("foveatedRightEyeMaskOffsetY");
		o_json.erase("periphery_taa_center_area");
		o_json.erase("foveatedPeripheryMaskVisualization");
		o_json.erase("foveatedCalibrationReference");
		o_json.erase("foveatedMaskSetup");
		o_json.erase("foveatedAutomaticMaskScaling");
		o_json.erase("periphery_taa_enable");
		o_json.erase("periphery_taa_outer_scale");
		o_json.erase("periphery_taa_center_blend_feather");
	}

	bool ShouldUseReducedResolutionForUpscaling(Upscaling::UpscaleMethod a_upscaleMethod, const float2& a_resolutionScale)
	{
		return IsVendorUpscalingMethod(a_upscaleMethod) &&
		       (a_resolutionScale.x < kDynamicResolutionUpscalingScaleThreshold ||
				   a_resolutionScale.y < kDynamicResolutionUpscalingScaleThreshold);
	}

	enum class DynamicResolutionOverride : uint8_t
	{
		RestoreOriginal,
		ForceDisabled
	};

	// Own the runtime flag only while CSX needs an explicit state. Reacquiring
	// ownership snapshots the latest external value so RestoreOriginal never
	// writes a process-startup value that has since gone stale.
	bool SetDynamicResolutionOverrideForUpscaling(DynamicResolutionOverride a_override)
	{
		if (!globals::game::isVR)
			return false;

		static bool originalEnabled = false;
		static bool overrideActive = false;

		const static auto address = REL::RelocationID{ 508794, 380760 }.address();
		auto* enabled = reinterpret_cast<bool*>(address);
		const bool targetOverrideActive = a_override != DynamicResolutionOverride::RestoreOriginal;
		if (targetOverrideActive && !overrideActive)
			originalEnabled = *enabled;

		bool targetEnabled = *enabled;
		switch (a_override) {
		case DynamicResolutionOverride::RestoreOriginal:
			if (overrideActive)
				targetEnabled = originalEnabled;
			break;
		case DynamicResolutionOverride::ForceDisabled:
			targetEnabled = false;
			break;
		}
		bool changed = false;
		if (*enabled != targetEnabled) {
			*enabled = targetEnabled;
			changed = true;
		}

		if (overrideActive != targetOverrideActive)
			changed = true;
		overrideActive = targetOverrideActive;
		return changed;
	}

	template <class Fn>
	void RunWithDynamicResolutionLocked(Fn&& a_fn)
	{
		auto* graphicsState = globals::game::graphicsState;
		if (!graphicsState) {
			std::forward<Fn>(a_fn)();
			return;
		}

		auto& runtimeData = graphicsState->GetRuntimeData();
		const auto previousLock = std::exchange(runtimeData.dynamicResolutionLock, 1);
		auto restoreLock = ScopeExit([&]() {
			runtimeData.dynamicResolutionLock = previousLock;
		});
		std::forward<Fn>(a_fn)();
	}

	bool HasPendingVRVendorRuntimeReset(const Upscaling& a_upscaling, Upscaling::UpscaleMethod a_upscaleMethod)
	{
		const bool includeInactiveVendorReset = ShouldIncludeInactiveVRVendorReset(a_upscaling, a_upscaleMethod);
		const bool activeRuntimeGenerationMismatch = !a_upscaling.IsVendorRuntimeReadyForActiveContract(a_upscaleMethod);
		const bool terminalInactiveFSRReset =
			ShouldRetainInactiveFSROwnership(a_upscaling, a_upscaleMethod);
		switch (a_upscaleMethod) {
		case Upscaling::UpscaleMethod::kDLSS:
			return activeRuntimeGenerationMismatch ||
			       a_upscaling.pendingDLSSReset.load(std::memory_order_acquire) ||
			       (includeInactiveVendorReset &&
					   !terminalInactiveFSRReset &&
					   a_upscaling.pendingFSRReset.load(std::memory_order_acquire));
		case Upscaling::UpscaleMethod::kFSR:
			return activeRuntimeGenerationMismatch ||
			       a_upscaling.pendingFSRReset.load(std::memory_order_acquire) ||
			       (includeInactiveVendorReset && a_upscaling.pendingDLSSReset.load(std::memory_order_acquire));
		default:
			return false;
		}
	}

	bool ShouldDeferHMDClearMask()
	{
		return ShouldDeferVRTransitionMaskRepair(globals::features::upscaling, globals::state);
	}

	uint32_t ReadFrameEyeMaskState(
		const std::atomic<uint64_t>& a_state,
		uint32_t a_frame)
	{
		const uint64_t value = a_state.load(std::memory_order_acquire);
		return static_cast<uint32_t>(value >> 32) == a_frame ?
		           static_cast<uint32_t>(value) & 0x3u :
		           0u;
	}

	uint32_t RecordFrameEyeMaskState(
		std::atomic<uint64_t>& a_state,
		uint32_t a_frame,
		uint32_t a_eyeIndex)
	{
		const uint64_t frameState = static_cast<uint64_t>(a_frame) << 32;
		const uint64_t eyeBit = 1ull << std::min(a_eyeIndex, 1u);
		uint64_t value = a_state.load(std::memory_order_acquire);
		while (true) {
			const bool sameFrame = static_cast<uint32_t>(value >> 32) == a_frame;
			const uint64_t desired = (sameFrame ? value : frameState) | eyeBit;
			if (a_state.compare_exchange_weak(
					value,
					desired,
					std::memory_order_acq_rel,
					std::memory_order_acquire)) {
				return static_cast<uint32_t>(desired) & 0x3u;
			}
		}
	}

	bool TryRecordFrameEyeMaskState(
		std::atomic<uint64_t>& a_state,
		uint32_t a_frame,
		uint32_t a_eyeIndex)
	{
		const uint64_t frameState = static_cast<uint64_t>(a_frame) << 32;
		const uint64_t eyeBit = 1ull << std::min(a_eyeIndex, 1u);
		uint64_t value = a_state.load(std::memory_order_acquire);
		while (true) {
			const bool sameFrame = static_cast<uint32_t>(value >> 32) == a_frame;
			if (sameFrame && (value & eyeBit) != 0)
				return false;

			const uint64_t desired = (sameFrame ? value : frameState) | eyeBit;
			if (a_state.compare_exchange_weak(
					value,
					desired,
					std::memory_order_acq_rel,
					std::memory_order_acquire)) {
				return true;
			}
		}
	}

	const char* BoolText(bool a_value)
	{
		return a_value ? "yes" : "no";
	}

	static_assert(
		GetNativeRestoreTeardownDisposition(Upscaling::VRVendorResourceResetResult::Ready) ==
		VRVendorRelatchPolicy::NativeRestoreTeardownDisposition::Complete);
	static_assert(
		GetNativeRestoreTeardownDisposition(Upscaling::VRVendorResourceResetResult::Pending) ==
		VRVendorRelatchPolicy::NativeRestoreTeardownDisposition::Retry);
	static_assert(
		GetNativeRestoreTeardownDisposition(Upscaling::VRVendorResourceResetResult::Failed) ==
		VRVendorRelatchPolicy::NativeRestoreTeardownDisposition::Abort);
	static_assert(
		GetNativeRestoreTeardownDisposition(Upscaling::VRVendorResourceResetResult::FailedAfterMutation) ==
		VRVendorRelatchPolicy::NativeRestoreTeardownDisposition::Abort);

	bool IsOutOfMemoryResult(HRESULT a_result)
	{
		return a_result == E_OUTOFMEMORY ||
		       a_result == HRESULT_FROM_WIN32(ERROR_NOT_ENOUGH_MEMORY);
	}

	bool IsOutOfMemoryException(const std::exception& a_exception)
	{
		const auto* comException = dynamic_cast<const DX::com_exception*>(&a_exception);
		return comException && IsOutOfMemoryResult(comException->Error());
	}

	void QueueVendorRuntimeResetAfterLoadingMenu(Upscaling& a_upscaling)
	{
		if (!IsVRRenderScalePostLoadResetRelevant(a_upscaling))
			return;

		const auto upscaleMethod = a_upscaling.GetRuntimeUpscaleMethod();
		const bool preserveInactiveVendorReset = ShouldIncludeInactiveVRVendorReset(a_upscaling, upscaleMethod);
		if (upscaleMethod == Upscaling::UpscaleMethod::kDLSS) {
			a_upscaling.pendingDLSSHistoryReset.store(true, std::memory_order_relaxed);
			a_upscaling.MarkVendorRuntimeResourcesDirty(Upscaling::UpscaleMethod::kDLSS);
			if (!preserveInactiveVendorReset)
				a_upscaling.ClearVendorRuntimeResourcesDirty(Upscaling::UpscaleMethod::kFSR);
		} else if (upscaleMethod == Upscaling::UpscaleMethod::kFSR) {
			a_upscaling.MarkVendorRuntimeResourcesDirty(Upscaling::UpscaleMethod::kFSR);
			a_upscaling.pendingDLSSHistoryReset.store(false, std::memory_order_relaxed);
			if (!preserveInactiveVendorReset)
				a_upscaling.ClearVendorRuntimeResourcesDirty(Upscaling::UpscaleMethod::kDLSS);
		} else {
			a_upscaling.ClearVendorRuntimeResourcesDirty(Upscaling::UpscaleMethod::kDLSS);
			a_upscaling.pendingDLSSHistoryReset.store(false, std::memory_order_relaxed);
			a_upscaling.ClearVendorRuntimeResourcesDirty(Upscaling::UpscaleMethod::kFSR);
		}
	}

	bool IsVRHAMDynamicPathActive(const Upscaling& a_upscaling)
	{
		const auto upscaleMethod = a_upscaling.GetRuntimeUpscaleMethod();
		const auto& plan = a_upscaling.GetRuntimeResolutionPlan();
		return IsVendorUpscalingMethod(upscaleMethod) &&
		       !a_upscaling.IsPresentationUpscalingActive() &&
		       plan.owner == Upscaling::ResolutionOwner::VendorDynamicResolution;
	}

	bool UnderwaterMaskUpscaleVariantUsesNoHMDStencil(Upscaling::UnderwaterMaskUpscaleVariant a_variant)
	{
		return a_variant != Upscaling::UnderwaterMaskUpscaleVariant::Default;
	}

	bool UnderwaterMaskUpscaleVariantUsesRawSceneDepth(Upscaling::UnderwaterMaskUpscaleVariant a_variant)
	{
		return a_variant == Upscaling::UnderwaterMaskUpscaleVariant::RawDepthNoStencil;
	}

	bool UnderwaterMaskUpscaleVariantUsesDynamicSceneDepth(Upscaling::UnderwaterMaskUpscaleVariant a_variant)
	{
		return a_variant == Upscaling::UnderwaterMaskUpscaleVariant::DynamicDepthNoStencil;
	}

	bool ShouldUseVRDynamicDepthNoStencilUnderwaterMask(const Upscaling& a_upscaling, bool a_depthUpscaleActive)
	{
		return a_depthUpscaleActive &&
		       globals::game::isVR &&
		       IsVRHAMDynamicPathActive(a_upscaling);
	}

	bool BindUnderwaterMaskPassResources(
		ID3D11DeviceContext* a_context,
		ID3D11Resource* a_underwaterMaskCopyTexture,
		ID3D11Resource* a_underwaterMaskTexture,
		ID3D11RenderTargetView* a_underwaterMaskRTV,
		ID3D11ShaderResourceView* a_underwaterMaskCopySRV,
		ID3D11ShaderResourceView* a_depthSRV,
		ID3D11ShaderResourceView* a_stencilSRV,
		Upscaling::UnderwaterMaskUpscaleVariant a_variant)
	{
		const bool needsPreviousMask = !UnderwaterMaskUpscaleVariantUsesRawSceneDepth(a_variant);
		if (!a_context ||
			!a_underwaterMaskRTV ||
			!a_depthSRV ||
			(needsPreviousMask && (!a_underwaterMaskCopyTexture || !a_underwaterMaskTexture || !a_underwaterMaskCopySRV))) {
			return false;
		}

		// Raw-depth repair reconstructs the mask without sampling its previous contents.
		if (needsPreviousMask)
			CopyResourceIfNonAliased(a_context, a_underwaterMaskCopyTexture, a_underwaterMaskTexture);
		a_context->OMSetDepthStencilState(nullptr, 0x00);

		ID3D11ShaderResourceView* srvs[] = { needsPreviousMask ? a_underwaterMaskCopySRV : nullptr, a_depthSRV, a_stencilSRV };
		a_context->PSSetShaderResources(0, ARRAYSIZE(srvs), srvs);

		ID3D11RenderTargetView* rtvs[] = { a_underwaterMaskRTV };
		a_context->OMSetRenderTargets(ARRAYSIZE(rtvs), rtvs, nullptr);
		return true;
	}

	void UnbindUnderwaterMaskPassResources(ID3D11DeviceContext* a_context)
	{
		if (!a_context)
			return;

		ID3D11ShaderResourceView* nullPSResources[3] = { nullptr, nullptr, nullptr };
		a_context->PSSetShaderResources(0, ARRAYSIZE(nullPSResources), nullPSResources);
	}

	bool IsD3DDeviceRemovedResult(HRESULT a_result)
	{
		return a_result == DXGI_ERROR_DEVICE_REMOVED ||
		       a_result == DXGI_ERROR_DEVICE_RESET ||
		       a_result == DXGI_ERROR_DEVICE_HUNG ||
		       a_result == DXGI_ERROR_DRIVER_INTERNAL_ERROR;
	}

	bool IsD3DDeviceRemovedReason(HRESULT a_result)
	{
		// DXGI_ERROR_INVALID_CALL is terminal only when the device itself reports
		// it as its removal reason. An arbitrary API call may use the same HRESULT
		// for an ordinary bad argument or invalid state.
		return IsD3DDeviceRemovedResult(a_result) ||
		       a_result == DXGI_ERROR_INVALID_CALL;
	}

	HRESULT GetD3DDeviceRemovedReason()
	{
		auto* device = globals::d3d::device;
		return device ? device->GetDeviceRemovedReason() : S_OK;
	}

	void LogWarnOnce(bool& logged, std::string_view message)
	{
		if (logged)
			return;

		logger::warn("{}", message);
		logged = true;
	}

	void LogWarnOnce(bool& logged, std::string_view message, const std::exception& e)
	{
		if (logged)
			return;

		logger::warn("{}: {}", message, e.what());
		logged = true;
	}
}

decltype(&D3D11CreateDeviceAndSwapChain) ptrD3D11CreateDeviceAndSwapChainUpscaling;

/**
 * @brief Creates a Direct3D 11 device and swap chain, with support for advanced upscaling and frame generation features.
 *
 * This function preserves the caller's D3D11 contract while activating optional
 * Streamline integration or an isolated FidelityFX D3D12 proxy. Backend failure
 * always falls back to the original D3D11 creation path.
 *
 * @return HRESULT indicating the success or failure of device and swap chain creation.
 */
namespace
{
	winrt::com_ptr<IDXGIAdapter> ResolveCreatedAdapter(
		ID3D11Device* a_device,
		IDXGIAdapter* a_requestedAdapter)
	{
		winrt::com_ptr<IDXGIAdapter> adapter;
		winrt::com_ptr<IDXGIDevice> dxgiDevice;
		if (a_device &&
			SUCCEEDED(a_device->QueryInterface(IID_PPV_ARGS(dxgiDevice.put()))) &&
			SUCCEEDED(dxgiDevice->GetAdapter(adapter.put()))) {
			return adapter;
		}
		if (a_requestedAdapter)
			adapter.copy_from(a_requestedAdapter);
		return adapter;
	}

	bool IsFrameGenerationProxyContractSupported(const DXGI_SWAP_CHAIN_DESC& a_desc) noexcept
	{
		return CSX::NvidiaPipelinePolicy::IsPublicSwapChainContractSupported({
			.bufferCount = a_desc.BufferCount,
			.sampleCount = a_desc.SampleDesc.Count,
			.sampleQuality = a_desc.SampleDesc.Quality,
			.format = static_cast<std::uint32_t>(a_desc.BufferDesc.Format),
			.windowed = a_desc.Windowed != FALSE,
			.hasOutputWindow = a_desc.OutputWindow != nullptr,
			.usage = a_desc.BufferUsage,
		});
	}

	bool ActivateStreamlineBackend(
		Upscaling& a_upscaling,
		IDXGIAdapter* a_adapter,
		ID3D11Device** a_device,
		IDXGISwapChain** a_swapChain,
		bool a_upgradeSwapChain,
		bool a_requireSameDeviceIdentity)
	{
		if (!a_adapter || !a_device || !*a_device) {
			a_upscaling.streamline.MarkAdapterUnavailable("created device adapter could not be resolved");
			return false;
		}

		DXGI_ADAPTER_DESC adapterDesc{};
		if (FAILED(a_adapter->GetDesc(&adapterDesc))) {
			a_upscaling.streamline.MarkAdapterUnavailable("created device adapter description is unavailable");
			return false;
		}
		if (globals::state)
			globals::state->SetAdapterDescription(adapterDesc.Description);
		ApplyLegacyFsr4RuntimeSelectionMigration(a_upscaling.settings);
		if (adapterDesc.VendorId != kNvidiaVendorId) {
			a_upscaling.streamline.MarkAdapterUnavailable("created device is not on an NVIDIA adapter");
			return false;
		}
		if (!a_upscaling.IsBackendInitialized())
			return false;

		void* const originalDevice = *a_device;
		void* const originalSwapChain = a_swapChain ? *a_swapChain : nullptr;
		auto releaseReplacement = [](void* a_candidate, void* a_original) {
			if (a_candidate && a_candidate != a_original)
				static_cast<IUnknown*>(a_candidate)->Release();
		};
		void* upgradedDevice = *a_device;
		if (!a_upscaling.UpgradeBackendInterface(&upgradedDevice)) {
			releaseReplacement(upgradedDevice, originalDevice);
			a_upscaling.streamline.MarkAdapterUnavailable("D3D device interface upgrade failed");
			return false;
		}
		if (a_requireSameDeviceIdentity &&
			!CSX::NvidiaComIdentity::IsSame(
				static_cast<IUnknown*>(originalDevice), static_cast<IUnknown*>(upgradedDevice))) {
			releaseReplacement(upgradedDevice, originalDevice);
			a_upscaling.streamline.MarkAdapterUnavailable(
				"D3D device interface upgrade changed caller-visible COM identity");
			return false;
		}
		void* upgradedSwapChain = a_swapChain ? *a_swapChain : nullptr;
		if (a_upgradeSwapChain &&
			(!upgradedSwapChain || !a_upscaling.UpgradeBackendInterface(&upgradedSwapChain))) {
			releaseReplacement(upgradedDevice, originalDevice);
			a_upscaling.streamline.MarkAdapterUnavailable("DXGI swap-chain interface upgrade failed");
			return false;
		}

		if (!a_upscaling.SetBackendD3DDevice(static_cast<ID3D11Device*>(upgradedDevice)) ||
			!a_upscaling.CheckBackendFeatures(a_adapter) ||
			!a_upscaling.PostBackendDevice()) {
			releaseReplacement(upgradedSwapChain, originalSwapChain);
			releaseReplacement(upgradedDevice, originalDevice);
			a_upscaling.streamline.MarkAdapterUnavailable("backend activation did not complete");
			return false;
		}

		*a_device = static_cast<ID3D11Device*>(upgradedDevice);
		if (a_upgradeSwapChain)
			*a_swapChain = static_cast<IDXGISwapChain*>(upgradedSwapChain);
		if (upgradedDevice != originalDevice)
			static_cast<IUnknown*>(originalDevice)->Release();
		if (a_upgradeSwapChain && upgradedSwapChain != originalSwapChain)
			static_cast<IUnknown*>(originalSwapChain)->Release();
		return true;
	}
}

HRESULT WINAPI hk_D3D11CreateDeviceAndSwapChainUpscaling(
	IDXGIAdapter* pAdapter,
	D3D_DRIVER_TYPE DriverType,
	HMODULE Software,
	UINT Flags,
	[[maybe_unused]] const D3D_FEATURE_LEVEL* pFeatureLevels,
	[[maybe_unused]] UINT FeatureLevels,
	UINT SDKVersion,
	DXGI_SWAP_CHAIN_DESC* pSwapChainDesc,
	IDXGISwapChain** ppSwapChain,
	ID3D11Device** ppDevice,
	D3D_FEATURE_LEVEL* pFeatureLevel,
	ID3D11DeviceContext** ppImmediateContext)
{
	Flags = Util::ThreadSafeDeviceFlags(Flags);
	auto& upscaling = globals::features::upscaling;
	if (IsRenderDocUpscalingBlocked(true)) {
		if (!g_renderDocUpscalingD3DHookBypassLogged.exchange(true, std::memory_order_acq_rel)) {
			logger::warn(
				"[Upscaling] Bypassing D3D11 upscaling device hook because {}.",
				GetRenderDocUpscalingBlockReason());
		}
		const auto result = ptrD3D11CreateDeviceAndSwapChainUpscaling(pAdapter,
			DriverType,
			Software,
			Flags,
			pFeatureLevels,
			FeatureLevels,
			SDKVersion,
			pSwapChainDesc,
			ppSwapChain,
			ppDevice,
			pFeatureLevel,
			ppImmediateContext);
		return Util::ValidateDeviceCreation(result, ppDevice, ppImmediateContext, ppSwapChain);
	}

	try {
		upscaling.LoadUpscalingSDKs();
	} catch (const std::exception& error) {
		logger::error("[Upscaling] Backend initialization failed before D3D creation: {}", error.what());
		upscaling.streamline.MarkAdapterUnavailable("backend initialization threw an exception");
	} catch (...) {
		logger::error("[Upscaling] Backend initialization failed before D3D creation");
		upscaling.streamline.MarkAdapterUnavailable("backend initialization threw an unknown exception");
	}

	const bool isVR = REL::Module::IsVR();
	bool shouldProxy = !isVR && pSwapChainDesc && ppSwapChain && ppDevice && ppImmediateContext;
	if (shouldProxy)
		if (!pSwapChainDesc->Windowed)
			shouldProxy = false;

	auto refreshRate = pSwapChainDesc ? Upscaling::GetRefreshRate(pSwapChainDesc->OutputWindow) : 60.0;
	upscaling.refreshRate = refreshRate;

	if (shouldProxy) {
		if (upscaling.settings.frameGenerationMode)
			if (refreshRate >= 120)
				shouldProxy = true;
			else if (upscaling.settings.frameGenerationForceEnable)
				shouldProxy = true;
			else
				shouldProxy = false;
		else
			shouldProxy = false;
	}

	upscaling.lowRefreshRate = refreshRate < 120;
	upscaling.isWindowed = pSwapChainDesc && pSwapChainDesc->Windowed;

	if (shouldProxy) {
		logger::info("[Frame Generation] Frame Generation enabled, using D3D12 proxy");

		const bool hasFrameGenModule = upscaling.HasFrameGenModule();
		if (hasFrameGenModule) {
			if (!IsFrameGenerationProxyContractSupported(*pSwapChainDesc)) {
				logger::warn(
					"[Frame Generation] Caller-visible swap-chain contract cannot be represented coherently; using the original D3D path");
				shouldProxy = false;
			}
		}
		if (hasFrameGenModule && shouldProxy && !upscaling.TryBeginProxyCreation()) {
			logger::warn("[Frame Generation] Proxy owner is not available; using the original D3D path");
			shouldProxy = false;
		}
		if (hasFrameGenModule && shouldProxy) {
			winrt::com_ptr<ID3D11Device> candidateDevice;
			winrt::com_ptr<ID3D11DeviceContext> candidateContext;
			D3D_FEATURE_LEVEL candidateFeatureLevel{};
			const HRESULT proxyDeviceResult = D3D11CreateDevice(
				pAdapter,
				DriverType,
				Software,
				Flags,
				pFeatureLevels,
				FeatureLevels,
				SDKVersion,
				candidateDevice.put(),
				&candidateFeatureLevel,
				candidateContext.put());

			if (SUCCEEDED(proxyDeviceResult) && candidateDevice && candidateContext) {
				try {
					if (FAILED(Util::ValidateImmediateContext(candidateContext.get())))
						throw std::runtime_error("proxy immediate-context validation failed");
					DXGI_SWAP_CHAIN_DESC proxyDesc = *pSwapChainDesc;
					proxyDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
					proxyDesc.BufferCount = std::max(proxyDesc.BufferCount, 2u);
					if (proxyDesc.BufferDesc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB)
						proxyDesc.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
					else if (proxyDesc.BufferDesc.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB)
						proxyDesc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;

					auto resolvedAdapter = ResolveCreatedAdapter(candidateDevice.get(), pAdapter);
					if (!resolvedAdapter)
						throw std::runtime_error("proxy device adapter resolution failed");
					upscaling.SetProxyD3D11Device(candidateDevice.get());
					upscaling.SetProxyD3D11DeviceContext(candidateContext.get());
					upscaling.CreateProxySwapChain(
						resolvedAdapter.get(), proxyDesc, *pSwapChainDesc);
					upscaling.CreateProxyInterop();

					auto* activatedDevice = candidateDevice.detach();
					try {
						(void)ActivateStreamlineBackend(
							upscaling,
							resolvedAdapter.get(),
							&activatedDevice,
							nullptr,
							false,
							true);
					} catch (...) {
						if (activatedDevice)
							activatedDevice->Release();
						throw;
					}
					auto* proxySwapChain = upscaling.GetProxySwapChain();
					if (!proxySwapChain)
						throw std::runtime_error("proxy swap chain was not published");

					*ppDevice = activatedDevice;
					*ppImmediateContext = candidateContext.detach();
					*ppSwapChain = proxySwapChain;
					if (pFeatureLevel)
						*pFeatureLevel = candidateFeatureLevel;
					return S_OK;
				} catch (const std::exception& error) {
					logger::error("[Frame Generation] Proxy creation failed; using the original D3D path: {}", error.what());
					upscaling.ResetProxyCreationState();
				} catch (...) {
					logger::error("[Frame Generation] Proxy creation failed; using the original D3D path");
					upscaling.ResetProxyCreationState();
				}
			} else {
				logger::warn(
					"[Frame Generation] Proxy D3D11 device creation failed with 0x{:08X}; using the original D3D path",
					static_cast<uint32_t>(proxyDeviceResult));
				upscaling.ResetProxyCreationState();
			}
		} else if (!hasFrameGenModule) {
			logger::warn("[Frame Generation] FidelityFX DLLs are not loaded, skipping proxy");
		}
	}

	auto ret = ptrD3D11CreateDeviceAndSwapChainUpscaling(pAdapter,
		DriverType,
		Software,
		Flags,
		pFeatureLevels,
		FeatureLevels,
		SDKVersion,
		pSwapChainDesc,
		ppSwapChain,
		ppDevice,
		pFeatureLevel,
		ppImmediateContext);
	ret = Util::ValidateDeviceCreation(ret, ppDevice, ppImmediateContext, ppSwapChain);

	if (FAILED(ret) || !ppDevice || !*ppDevice) {
		return ret;
	}
	if (!ppSwapChain || !*ppSwapChain) {
		upscaling.streamline.MarkAdapterUnavailable("D3D creation returned no swap chain");
		return ret;
	}

	try {
		auto resolvedAdapter = ResolveCreatedAdapter(*ppDevice, pAdapter);
		ActivateStreamlineBackend(upscaling, resolvedAdapter.get(), ppDevice, ppSwapChain, true, false);
	} catch (const std::exception& error) {
		logger::error("[Streamline] Device activation failed without affecting D3D creation: {}", error.what());
		upscaling.streamline.MarkAdapterUnavailable("device activation threw an exception");
	} catch (...) {
		logger::error("[Streamline] Device activation failed without affecting D3D creation");
		upscaling.streamline.MarkAdapterUnavailable("device activation threw an unknown exception");
	}

	return ret;
}

bool Upscaling::SetRenderScaleLinkedToUpscaling(bool a_enabled)
{
	if (!globals::game::isVR)
		return false;
	if (a_enabled) {
		if (IsOpenCompositeUpscalingBlocked() || IsRenderDocUpscalingBlocked() ||
			IsSubmitStageDeviceLost() || IsVRStartupNativeFallbackRestartRequired())
			return false;
		// Link changes preserve the complete queued selection so the old method
		// cannot replace the user's pending method with its new quality/preset.
		const auto queuedSelection = [&] {
			std::scoped_lock lock(pendingVRRenderScaleRequestMutex);
			auto selected = pendingVRRenderScaleRequest;
			if (deferredVRRenderScaleRequestAfterPhysicalRecovery &&
				(!selected || IsVRRenderScaleRecoveryOrigin(selected->origin) ||
					deferredVRRenderScaleRequestAfterPhysicalRecovery->requestID > selected->requestID)) {
				selected = deferredVRRenderScaleRequestAfterPhysicalRecovery;
			}
			return selected;
		}();
		const auto desiredProfile = queuedSelection ? *queuedSelection : GetPendingVRRenderScaleDesiredProfile();
		if (IsRenderScaleMethodEligible(desiredProfile.method)) {
			const auto result = ApplyCSMenuUpscalingTransition(
				desiredProfile.method, true, desiredProfile.qualityMode, desiredProfile.dlssPreset,
				"render-scale link enabled", VRUpscalingTransitionOrigin::CSMenu,
				0, desiredProfile.fsr4RuntimeEnabled, VRVendorRelatchPolicy::StartupNativeFallbackControl::None, true);
			if (result.disposition == UpscalingTransitionApplyDisposition::Rejected)
				return false;
		}
	}
	settings.renderScaleLinkedToUpscaling = a_enabled;
	return true;
}

Upscaling::OpenCompositeUpscalingBlocker Upscaling::GetOpenCompositeUpscalingBlocker(bool a_forceRefresh) const
{
	return AccessOpenCompositeUpscalingBlockerCache(a_forceRefresh, [](const DetectedOpenCompositeUpscalingBlocker& a_detectedBlocker) {
		Upscaling::OpenCompositeUpscalingBlocker blocker;
		blocker.active = a_detectedBlocker.active;
		blocker.settingName = a_detectedBlocker.settingName;
		blocker.configPath = a_detectedBlocker.configPath;
		return blocker;
	});
}

bool Upscaling::ApplyOpenCompositeUpscalingBlocker(bool a_forceRefresh)
{
	const auto blocker = GetOpenCompositeUpscalingBlocker(a_forceRefresh);
	if (!blocker.active)
		return false;

	if (settings.upscaleMethod != static_cast<uint>(UpscaleMethod::kNONE) ||
		settings.upscaleMethodNoDLSS != static_cast<uint>(UpscaleMethod::kNONE)) {
		if (blocker.configPath.empty()) {
			logger::warn(
				"[Upscaling] Forcing CSX Upscaling to None because Open Composite has {}=true.",
				blocker.settingName);
		} else {
			logger::warn(
				"[Upscaling] Forcing CSX Upscaling to None because Open Composite has {}=true in {}.",
				blocker.settingName,
				blocker.configPath);
		}
	}

	const bool changedUpscaleMode =
		settings.upscaleMethod != static_cast<uint>(UpscaleMethod::kNONE) ||
		settings.upscaleMethodNoDLSS != static_cast<uint>(UpscaleMethod::kNONE);
	const bool hasPendingVRTransition = HasPendingVRUpscalingTransition();
	const bool changedVRRenderScaleState =
		settings.renderScaleMode != 0 ||
		settings.perfMode != 0 ||
		hasPendingVRTransition ||
		pendingVRFpsStabilizerSyncFrame.load(std::memory_order_acquire) != 0 ||
		pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire) ||
		pendingPerfModeRenderTargetRecreateFrame.load(std::memory_order_acquire) != 0 ||
		pendingPerfModeRenderTargetRecreateDelayFrames.load(std::memory_order_acquire) != 0 ||
		pendingPerfModeRenderTargetRecreatePostLoadSettle.load(std::memory_order_acquire) ||
		postLoadRuntimeResetPending.load(std::memory_order_acquire) ||
		pendingVRRenderScaleContractGeneration.load(std::memory_order_acquire) != 0 ||
		perfMode.GetBootSnapshot().valid ||
		perfMode.HasRestartRequiredChange();
	settings.upscaleMethod = static_cast<uint>(UpscaleMethod::kNONE);
	settings.upscaleMethodNoDLSS = static_cast<uint>(UpscaleMethod::kNONE);
	settings.renderScaleMode = 0;
	settings.perfMode = 0;
	{
		const std::scoped_lock serialLock(g_vrLoadingTransitionSerialMutex);
		ClearVRFpsStabilizerPendingSyncLocked(*this);
	}
	const auto hasProviderNeutralRecoveryOwner = [&]() {
		return HasLiveVRRenderScaleProviderNeutralRecoveryWorker() &&
		       pendingPerfModeRenderTargetRecreateForcePhysical.load(
				   std::memory_order_acquire);
	};
	bool mandatoryPostMutationOwner =
		vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
			std::memory_order_acquire) != 0 ||
		vrRenderScalePostMutationSerializationEpoch.load(
			std::memory_order_acquire) != 0;
	const auto preserveMandatoryPostMutationOwner = [&]() {
		{
			std::scoped_lock requestLock(pendingVRRenderScaleRequestMutex);
			if (pendingVRRenderScaleRequest &&
				!IsVRRenderScaleRecoveryOrigin(
					pendingVRRenderScaleRequest->origin)) {
				pendingVRRenderScaleRequest.reset();
			}
			deferredVRRenderScaleRequestAfterPhysicalRecovery.reset();
			deferredVRRenderScaleRequestPending.store(
				false,
				std::memory_order_release);
		}
		const bool nativeRecoveryQueued =
			hasProviderNeutralRecoveryOwner() ||
			EnsureVRRenderScaleProviderNeutralNativeRecovery(
				"Open Composite provider-neutral recovery",
				false);
		if (changedVRRenderScaleState) {
			if (nativeRecoveryQueued) {
				logger::warn(
					"[Upscaling] {} Preserving post-mutation ownership for provider-neutral native recovery.",
					kOpenCompositeRenderScaleBlockWarning);
			} else {
				logger::error(
					"[Upscaling] {} Provider-neutral native recovery could not be queued yet; bounded recovery ownership remains active.",
					kOpenCompositeRenderScaleBlockWarning);
			}
		}
		InvalidateFrameScopedUpscalingState();
		return false;
	};
	if (mandatoryPostMutationOwner || hasProviderNeutralRecoveryOwner())
		return preserveMandatoryPostMutationOwner();

	// The tuple, global post-load owner, and controller reset are one destructive
	// transaction. A new load may publish either before this lock or after it,
	// but cannot be partially erased by the blocker reset.
	const std::scoped_lock queueLock(
		perfModeRenderTargetRecreateQueueMutex);
	const bool ownerAppearedBeforeDestructiveReset =
		vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
			std::memory_order_acquire) != 0 ||
		vrRenderScalePostMutationSerializationEpoch.load(
			std::memory_order_acquire) != 0 ||
		hasProviderNeutralRecoveryOwner();
	if (!ownerAppearedBeforeDestructiveReset) {
		ClearVRRenderScalePreMutationNativeFallback();
		vrRenderScaleProviderNeutralNativeRecoveryEpoch.store(
			0,
			std::memory_order_release);
		pendingPerfModeRenderTargetRecreate.store(false, std::memory_order_release);
		pendingPerfModeRenderTargetRecreateForcePhysical.store(false, std::memory_order_release);
		pendingPerfModeRenderTargetRecreateFrame.store(0, std::memory_order_release);
		pendingPerfModeRenderTargetRecreateDelayFrames.store(0, std::memory_order_release);
		pendingPerfModeRenderTargetRecreateNativeRestoreRetirementSerial.store(
			0,
			std::memory_order_release);
		pendingPerfModeRenderTargetRecreatePostLoadSettle.store(false, std::memory_order_release);
		pendingPerfModeRenderTargetRecreateOrigin.store(static_cast<uint32_t>(VRUpscalingTransitionOrigin::CSMenu), std::memory_order_release);
		pendingPerfModeRenderTargetRecreateEpoch.store(0, std::memory_order_release);
		pendingPerfModeRenderTargetRecreateRecoveryEpoch.store(0, std::memory_order_release);
		pendingVRRenderScaleContractGeneration.store(0, std::memory_order_release);
		pendingVRRenderScaleRecoverySnapshot = {};
	}
	if (ownerAppearedBeforeDestructiveReset)
		return preserveMandatoryPostMutationOwner();
	postLoadRuntimeResetPending.store(false, std::memory_order_release);
	ClearVRVendorWorkGates("upscaling reset");
	pendingPostLoadRuntimeResetEpoch.store(0, std::memory_order_release);
	ClearAllVRLowPeakNativeRestoreProgress();
	vrNativeRestorePresentationGuardEpoch.store(
		0,
		std::memory_order_release);
	ClearVRNativeRestorePresentationWatchdog();
	ClearVRRenderScaleInfoTransition();
	if (hasPendingVRTransition)
		ClearPendingVRUpscalingTransition();
	else
		ResetVRRenderScaleTransitionController("Open Composite blocker");
	perfMode.ResetBootLatch();
	if (changedVRRenderScaleState)
		logger::warn("[Upscaling] {}", kOpenCompositeRenderScaleBlockWarning);
	if (changedUpscaleMode || changedVRRenderScaleState)
		InvalidateFrameScopedUpscalingState();
	return true;
}

void Upscaling::SaveSettings(json& o_json)
{
	ApplyOpenCompositeUpscalingBlocker(true);
	if (globals::game::isVR && HasPendingVRUpscalingTransition()) {
		Settings persistedSettings = CaptureEffectiveVRUpscalingSettings(*this);
		SanitizeUpscalingSettings(persistedSettings);
		o_json = persistedSettings;
	} else {
		SanitizeUpscalingSettings(settings);
		o_json = settings;
	}
#ifdef DEVBENCH_BRIDGE_ENABLED
	o_json["pipelineDiagnostics"] = settings.pipelineDiagnostics || settings.pipelineDiagnosticsStructured;
	o_json["pipelineDiagnosticsStructured"] = settings.pipelineDiagnosticsStructured;
#endif
	for (auto it = o_json.begin(); it != o_json.end();) {
		if (it.key().starts_with("neural"))
			it = o_json.erase(it);
		else
			++it;
	}
	o_json["qualityModeSchemaVersion"] = 2;
	if (IsVRRuntimeActive()) {
		// Menu-triggered relatches may wait until after this settings save. Persist
		// the accepted selection, not the old quality/preference still in use.
		const auto desiredProfile = GetPendingVRRenderScaleDesiredProfile();
		if (desiredProfile.pending) {
			o_json["renderScaleMode"] = desiredProfile.renderScaleModePreference ? 1u : 0u;
			o_json["qualityMode"] = desiredProfile.qualityMode;
			o_json["dlssPreset"] = desiredProfile.dlssPreset;
		}
		o_json.erase("perfMode");
	}
	if (!IsVRRuntimeActive()) {
		StripVRSpecificUpscalingSettings(o_json);
	}
}

void Upscaling::OnSettingsSaved()
{
	// Native TAA initialization follows startup compilation; configuration saves need no INI write before then.
	if (!globals::state->IsStartupMenuInitializationComplete())
		return;
	auto iniSettingCollection = globals::game::iniPrefSettingCollection;
	if (iniSettingCollection) {
		if (auto setting = iniSettingCollection->GetSetting("bUseTAA:Display"))
			iniSettingCollection->WriteSetting(setting);
	}
}

namespace
{
	void ApplyLoadedVRUpscalingTransition(
		Upscaling& a_upscaling,
		const Upscaling::Settings& a_previousSettings,
		const Upscaling::VRRenderScaleDesiredProfile& a_currentDesiredProfile,
		const char* a_reason)
	{
		if (!globals::game::isVR ||
			!globals::d3d::device ||
			!globals::game::renderer ||
			!globals::state ||
			a_upscaling.IsOpenCompositeUpscalingBlocked() ||
			IsRenderDocUpscalingBlocked()) {
			return;
		}

		const Upscaling::Settings targetSettings = a_upscaling.settings;
		const auto targetMethod =
			a_upscaling.GetConfiguredUpscaleMethodForTransition();
		const uint32_t targetQualityMode =
			ClampQualityModeUInt(targetSettings.qualityMode);
		const uint32_t targetDLSSPreset =
			Upscaling::ClampDLSSPresetUInt(targetSettings.dlssPreset);
		const auto targetRenderScale = VRRenderScaleModePolicy::Resolve(
			IsRenderScaleMethodEligible(targetMethod),
			IsRenderScaleQualityMode(targetQualityMode),
			ClampToggleUInt(targetSettings.renderScaleMode) != 0);
		const bool targetRenderScaleMode = targetRenderScale.enabled;
		const bool methodChanged =
			a_currentDesiredProfile.method != targetMethod;
		const bool qualityChanged =
			a_currentDesiredProfile.qualityMode != targetQualityMode;
		const bool renderScaleModeChanged =
			a_currentDesiredProfile.renderScaleModeEnabled !=
			targetRenderScaleMode;
		const bool dlssPresetChanged =
			a_currentDesiredProfile.dlssPreset != targetDLSSPreset;
		const bool fsr4RuntimeSelectionChanged =
			a_currentDesiredProfile.fsr4RuntimeEnabled !=
			targetSettings.fsr4RuntimeEnable;
		const bool targetChanged =
			methodChanged ||
			qualityChanged ||
			a_currentDesiredProfile.renderScaleModePreference != targetRenderScale.preference ||
			renderScaleModeChanged ||
			dlssPresetChanged ||
			fsr4RuntimeSelectionChanged;

		// Keep the currently applied settings authoritative until the immutable
		// replacement request is consumed. Non-transition settings from the load
		// remain installed immediately.
		if (targetChanged || a_currentDesiredProfile.HasPendingSettings()) {
			auto& configuredMethod =
				(Upscaling::streamline.featureDLSS ||
					targetMethod == Upscaling::UpscaleMethod::kDLSS) ?
					a_upscaling.settings.upscaleMethod :
					a_upscaling.settings.upscaleMethodNoDLSS;
			configuredMethod =
				(Upscaling::streamline.featureDLSS ||
					targetMethod == Upscaling::UpscaleMethod::kDLSS) ?
					a_previousSettings.upscaleMethod :
					a_previousSettings.upscaleMethodNoDLSS;
			a_upscaling.settings.qualityMode =
				a_previousSettings.qualityMode;
			a_upscaling.settings.dlssPreset =
				a_previousSettings.dlssPreset;
			a_upscaling.settings.renderScaleMode =
				a_previousSettings.renderScaleMode;
			a_upscaling.settings.perfMode = a_previousSettings.perfMode;
			a_upscaling.settings.fsr4RuntimeEnable =
				a_previousSettings.fsr4RuntimeEnable;
		}

		if (!targetChanged)
			return;

		a_upscaling.ApplyCSMenuUpscalingTransition(
			targetMethod,
			targetRenderScale.preference,
			targetQualityMode,
			targetDLSSPreset,
			a_reason,
			Upscaling::VRUpscalingTransitionOrigin::CSMenu,
			0,
			targetSettings.fsr4RuntimeEnable);
	}
}

void Upscaling::LoadSettings(json& o_json)
{
	pendingFoveatedMaskScaling.reset();
	foveatedCalibrationMessage.clear();
	foveatedCalibrationWarning = false;
	const Settings previousSettings = settings;
	const bool hasLegacyNeuralSettings = !NeuralRendering::RenderingSettings(o_json).empty();
	const VRRenderScaleDesiredProfile currentDesiredProfile =
		GetPendingVRRenderScaleDesiredProfile();
	const bool hasLegacyOptimizedStereoPath =
		o_json.contains("neuralRenderingOptimizedStereoPath");
	const bool hasBatchedStereoSetting =
		o_json.contains("neuralRenderingBatchedStereo");
	const bool hasDirectCommitSetting =
		o_json.contains("neuralRenderingDirectCommit");
	const bool hasQualityModeSchemaVersion = o_json.contains("qualityModeSchemaVersion");
	const bool hasFsr4RuntimeSelectionSchemaVersion = o_json.contains("fsr4RuntimeSelectionSchemaVersion");
	const bool hasRenderScaleModeSetting = o_json.contains("renderScaleMode");
	const bool hasLegacyPerfModeSetting = o_json.contains("perfMode");
	const bool hasLegacySettings = o_json.is_object() && !o_json.empty();
	if (MotionSharpening::NormalizeLoadedSettings(o_json))
		logger::warn("[Upscaling] Malformed optional motion sharpening settings were reset to defaults.");
	settings = o_json;
#ifdef DEVBENCH_BRIDGE_ENABLED
	settings.pipelineDiagnostics = o_json.value("pipelineDiagnostics", false);
	settings.pipelineDiagnosticsStructured = o_json.value("pipelineDiagnosticsStructured", false);
#endif
	if (hasLegacyOptimizedStereoPath &&
		(!hasBatchedStereoSetting || !hasDirectCommitSetting)) {
		try {
			const bool optimizedStereoPath =
				o_json.at("neuralRenderingOptimizedStereoPath").get<bool>();
			if (!hasBatchedStereoSetting)
				settings.neuralRenderingBatchedStereo = optimizedStereoPath;
			if (!hasDirectCommitSetting)
				settings.neuralRenderingDirectCommit = optimizedStereoPath;
		} catch (...) {
			logger::warn(
				"[Upscaling] Legacy neuralRenderingOptimizedStereoPath could not be migrated; missing pipeline axes retain their defaults.");
		}
	}
	if (!hasFsr4RuntimeSelectionSchemaVersion)
		settings.fsr4RuntimeSelectionSchemaVersion = 0;
	ApplyLegacyFsr4RuntimeSelectionMigration(settings);
	if (!hasRenderScaleModeSetting && hasLegacyPerfModeSetting) {
		try {
			settings.renderScaleMode = o_json.at("perfMode").get<uint>();
		} catch (...) {
			logger::warn("[Upscaling] Loaded legacy perfMode setting could not be migrated; using VR Render Scale Mode default.");
		}
	} else if (!hasRenderScaleModeSetting && hasLegacySettings) {
		// Pre-render-scale configs may still carry non-native quality presets for
		// regular vendor upscaling. Do not infer VR Render Scale Mode from quality alone.
		settings.renderScaleMode = 0u;
	}
	if (!hasQualityModeSchemaVersion) {
		settings.qualityMode = MigrateLegacyQualityModeUInt(settings.qualityMode);
	}
	if (!IsVRRuntimeActive()) {
		ResetVRSpecificUpscalingSettings(settings);
	}
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (IsVRRuntimeActive() &&
		o_json.is_object() &&
		!o_json.contains("pipelineDiagnostics") &&
		o_json.value("vrSubmitStageLogDiagnostics", false)) {
		settings.pipelineDiagnostics = true;
	}
#endif
	settings.neuralCharacterDebugView = static_cast<uint>(
		NeuralRendering::CharacterDebugView::Off);
	settings.neuralCharacterMaskTestMode = static_cast<uint>(
		NeuralRendering::CharacterMaskTestMode::Authored);
	if (!hasLegacyNeuralSettings)
		NeuralRendering::CopyRenderingSettings(settings, previousSettings);

	if (settings.upscaleMethod > static_cast<uint>(UpscaleMethod::kDLSS)) {
		logger::warn("[Upscaling] Loaded upscaleMethod {} out of range, clamping to {}", settings.upscaleMethod, static_cast<uint>(UpscaleMethod::kDLSS));
	}
	if (settings.upscaleMethodNoDLSS > static_cast<uint>(UpscaleMethod::kFSR)) {
		logger::warn("[Upscaling] Loaded upscaleMethodNoDLSS {} out of range, clamping to {}", settings.upscaleMethodNoDLSS, static_cast<uint>(UpscaleMethod::kFSR));
	}
	SanitizeUpscalingSettings(settings);
	SetFSRTemporalTuningSettings(settings.fsrTemporalTuning);
	ApplyOpenCompositeUpscalingBlocker(true);
	const float originalReflexFPSLimit = settings.reflexFPSLimit;
	if (!std::isfinite(settings.reflexFPSLimit)) {
		settings.reflexFPSLimit = 60.0f;
		logger::warn(
			"[Upscaling] Loaded reflexFPSLimit {} is not finite, resetting to {}",
			originalReflexFPSLimit,
			settings.reflexFPSLimit);
	}
	const float clampedReflexFPSLimit = std::clamp(settings.reflexFPSLimit, 20.0f, 240.0f);
	if (clampedReflexFPSLimit != settings.reflexFPSLimit) {
		logger::warn(
			"[Upscaling] Loaded reflexFPSLimit {} out of range, clamping to {}",
			settings.reflexFPSLimit,
			clampedReflexFPSLimit);
	}
	settings.reflexFPSLimit = clampedReflexFPSLimit;

	if (!SetFSRSharedGuideInputsEnabled(settings.fsrSharedGuideInputs))
		settings.fsrSharedGuideInputs = previousSettings.fsrSharedGuideInputs;

	ApplyLoadedVRUpscalingTransition(
		*this,
		previousSettings,
		currentDesiredProfile,
		"upscaling settings reload");
	dx12SwapChain.RequestAntiLag2(settings.antiLag2Enabled);
	if (!HandleNeuralRenderingSettingsTransition(previousSettings, "upscaling settings reload"))
		NeuralRendering::CopyRenderingSettings(settings, previousSettings);
	InvalidateFrameScopedUpscalingState();

	auto iniSettingCollection = globals::game::iniPrefSettingCollection;
	if (iniSettingCollection) {
		if (auto setting = iniSettingCollection->GetSetting("bUseTAA:Display"))
			iniSettingCollection->ReadSetting(setting);
	}
}

void Upscaling::RestoreDefaultSettings()
{
	pendingFoveatedMaskScaling.reset();
	foveatedCalibrationMessage.clear();
	foveatedCalibrationWarning = false;
	const Settings previousSettings = settings;
	const VRRenderScaleDesiredProfile currentDesiredProfile =
		GetPendingVRRenderScaleDesiredProfile();
	auto resetSettings = Settings{};
	NeuralRendering::CopyRenderingSettings(resetSettings, previousSettings);
	settings = std::move(resetSettings);
	settings.foveatedVendorDispatch = false;
	settings.foveatedPeripheryMaskVisualization = false;
	settings.reflexLowLatencyMode = true;
	settings.reflexUseMarkersToOptimize = true;
	settings.reflexLowLatencyBoost = false;
	settings.reflexUseFPSLimit = false;
	dx12SwapChain.RequestAntiLag2(settings.antiLag2Enabled);
	SanitizeUpscalingSettings(settings);
	if (!SetFSRSharedGuideInputsEnabled(settings.fsrSharedGuideInputs))
		settings.fsrSharedGuideInputs = previousSettings.fsrSharedGuideInputs;
	SetFSRTemporalTuningSettings(settings.fsrTemporalTuning);
	ApplyOpenCompositeUpscalingBlocker(true);
	ApplyLoadedVRUpscalingTransition(
		*this,
		previousSettings,
		currentDesiredProfile,
		"restore default upscaling settings");
	InvalidateFrameScopedUpscalingState();
	RequestHistoryReset();
	(void)HandleNeuralRenderingSettingsTransition(previousSettings, "restore default upscaling settings");
}

bool Upscaling::IsTextureStreamingTransitionActive() const noexcept
{
	const auto transition = vrRenderScaleTransitionState.load(std::memory_order_acquire);
	return postLoadRuntimeResetPending.load(std::memory_order_acquire) ||
	       pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire) ||
	       perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire) ||
	       (globals::game::isVR && (IsVRRenderScaleTransitionPending(transition) ||
									   deferredVRRenderScalePostLoadRecoveryEpoch.load(std::memory_order_acquire) != 0 ||
									   vrRenderScaleMemoryTrimPending.load(std::memory_order_acquire))) ||
	       IsNeuralRenderingInsertionTransitionBlocked();
}

struct BSOpenVR_GetRenderTargetSize
{
	static void thunk(RE::BSOpenVR* a_this, std::uint32_t* a_width, std::uint32_t* a_height)
	{
		func(a_this, a_width, a_height);

		if (!a_width || !a_height || !*a_width || !*a_height)
			return;

		const uint32_t trueEyeWidth = *a_width;
		const uint32_t trueEyeHeight = *a_height;

		auto& upscaling = globals::features::upscaling;
		upscaling.RecordTrueHMDRenderTargetSize(trueEyeWidth, trueEyeHeight);
		if (g_vrNativeRenderTargetRecreateOverrideActive)
			return;

		uint32_t perfModeWidth = trueEyeWidth;
		uint32_t perfModeHeight = trueEyeHeight;
		const bool allowPerfModeBootLatchCreate =
			CanStartVRRenderScaleRuntime(upscaling) &&
			!ShouldBlockVRRenderScaleBootLatchForPendingWork(upscaling) &&
			upscaling.ConsumePerfModeBootLatchCreate();
		if (upscaling.TryGetPerfModeOpenVRRenderTargetSize(perfModeWidth, perfModeHeight, allowPerfModeBootLatchCreate)) {
			// A reduced physical target must never inherit Skyrim's automatic
			// controller. Acquire ownership before exposing the Render Scale size.
			(void)SetDynamicResolutionOverrideForUpscaling(DynamicResolutionOverride::ForceDisabled);
			*a_width = perfModeWidth;
			*a_height = perfModeHeight;
		}
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

void Upscaling::DataLoaded()
{
	VRRenderScaleDevBenchBridge::Install();
	FSRColorContractDevBenchBridge::Install();
	FSRTemporalTuningDevBenchBridge::Install();
	ApplyOpenCompositeUpscalingBlocker(true);
	const auto blocker = GetOpenCompositeUpscalingBlocker();
	if (blocker.active) {
		logger::warn("[Upscaling] Skipping data-loaded upscaling adjustments because Open Composite has {}=true.", blocker.settingName);
		return;
	}
	if (IsRenderDocUpscalingBlocked(true)) {
		logger::warn(
			"[Upscaling] Skipping data-loaded upscaling adjustments because {}.",
			GetRenderDocUpscalingBlockReason());
		return;
	}

	// Fix screenshots fix from Engine Fixes
	RE::GetINISetting("bUseTAA:Display")->data.b = false;

	// The game defaults this to a non-zero value
	static auto fDRClampOffset = RE::GetINISetting("fDRClampOffset:Display");
	fDRClampOffset->data.f = 0.0f;

	if (auto* imageSpaceManager = RE::ImageSpaceManager::GetSingleton()) {
		const auto visibilityIndex = RE::ImageSpaceManager::GetCurrentIndex(RE::ImageSpaceManager::ISLensFlareVisibility);
		const auto& effects = imageSpaceManager->effects;
		if (visibilityIndex < effects.size() && effects[visibilityIndex]) {
			// The one-pixel-high visibility target must keep its full viewport under upscaling.
			effects[visibilityIndex]->unk88 = false;
		}
	}

	// VR + DLSS workaround: loading transitions need a temporal reset, but full
	// DLSS resource rebuilds on every door load can flicker and stress the driver.
	if (globals::game::isVR)
		MenuOpenCloseEventHandler::Register();
}

Upscaling::VRPostLoadCompositorHoldRoute
Upscaling::ResolveVRPostLoadCompositorHoldRoute(
	bool a_initialProcessSaveLoad) const
{
	const auto workGate = GetVRVendorWorkGateSnapshot(false);
	const bool mainMenuLoad =
		a_initialProcessSaveLoad ||
		workGate.processStartup ||
		workGate.mainMenu ||
		IsMainMenuContextActive() ||
		IsBeforeFirstCompletedVRWorldFrame(globals::state);
	return mainMenuLoad ?
	           VRPostLoadCompositorHoldRoute::MainMenuLoad :
	           VRPostLoadCompositorHoldRoute::InGameLoad;
}

bool Upscaling::InstallRenderDocDeviceCreationBridge()
{
	constexpr std::uintptr_t kVRD3D11CreationImportThunkRva = 0x13B6DA2;
	constexpr std::size_t kImportJumpBytes = 6;
	const auto& module = REL::Module::get();
	const auto thunk = module.base() + kVRD3D11CreationImportThunkRva;
	const auto import = SKSE::GetIATAddr("d3d11.dll", "D3D11CreateDeviceAndSwapChain");
	const auto text = module.segment(REL::Segment::textx);
	if (!REL::Module::IsVR() || module.version() != REL::Version(1, 4, 15, 0) || !import || thunk < text.address() ||
		text.size() < kImportJumpBytes || thunk - text.address() > text.size() - kImportJumpBytes ||
		!Util::IsImportJumpThunk({ reinterpret_cast<const std::uint8_t*>(thunk), kImportJumpBytes }, thunk, import)) {
		logger::error("[Upscaling] RenderDoc bridge rejected an unsupported runtime or D3D11 import thunk");
		return false;
	}
	const auto onward = *reinterpret_cast<std::uintptr_t*>(import);
	if (!onward || onward == reinterpret_cast<std::uintptr_t>(&hk_D3D11CreateDeviceAndSwapChainUpscaling)) {
		logger::error("[Upscaling] RenderDoc bridge rejected an invalid onward target");
		return false;
	}
	// A private call slot survives capture-library import refreshes and retains their wrapping.
	ptrD3D11CreateDeviceAndSwapChainUpscaling = reinterpret_cast<decltype(ptrD3D11CreateDeviceAndSwapChainUpscaling)>(onward);
	(void)SKSE::GetTrampoline().write_branch<6>(thunk, hk_D3D11CreateDeviceAndSwapChainUpscaling);
	logger::info("[Upscaling] RenderDoc VR device-creation bridge installed");
	return true;
}

void Upscaling::Load()
{
	if (REL::Module::IsVR()) {
		ArmVRVendorWorkGate(
			VRVendorWorkGateSource::ProcessStartup,
			"VR process startup");
		logger::debug("[VRRenderScale] Vendor work gated before initial game entry.");
		(void)GetVRFpsStabilizerSessionConfig();
	}

	ApplyOpenCompositeUpscalingBlocker(true);
	const auto blocker = GetOpenCompositeUpscalingBlocker();
	if (blocker.active) {
		logger::warn("[Upscaling] Skipping D3D11 device hook because Open Composite has {}=true.", blocker.settingName);
		return;
	}
	auto& renderDoc = globals::features::renderDoc;
	if (renderDoc.HasVendorPassthrough() && renderDoc.HasSafeStateRestoration() && REL::Module::IsVR())
		renderDoc.SetUpscalingCompatible(InstallRenderDocDeviceCreationBridge());
	if (IsRenderDocUpscalingBlocked(true)) {
		logger::warn(
			"[Upscaling] Skipping D3D11 device hook because {}.",
			GetRenderDocUpscalingBlockReason());
		return;
	}

	if (REL::Module::IsVR()) {
		stl::write_vfunc<0x12, BSOpenVR_GetRenderTargetSize>(RE::VTABLE_BSOpenVR[0]);
		stl::detour_thunk<RaceSexMenu_ChangeName>(REL::RelocationID(51540, 52415));
	}

	if (renderDoc.IsUpscalingCompatible())
		return;

	*(uintptr_t*)&ptrD3D11CreateDeviceAndSwapChainUpscaling = SKSE::PatchIAT(hk_D3D11CreateDeviceAndSwapChainUpscaling, "d3d11.dll", "D3D11CreateDeviceAndSwapChain");
}

struct BSImageSpace_Init_FXAA
{
	static void thunk()
	{
		func();

		// Force FXAA off safely
		auto fxaaEnabled = reinterpret_cast<bool*>(REL::RelocationID(513281, 391028).address());
		*fxaaEnabled = false;
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

#ifdef TRACY_ENABLE
namespace
{
	constexpr tracy::SourceLocationData kSSRReflectionsRayTracingZone{
		"SSR ReflectionsRayTracing",
		"ISReflectionsRayTracing::Render",
		__FILE__,
		static_cast<uint32_t>(__LINE__),
		0
	};

	alignas(tracy::D3D11ZoneScope) unsigned char g_ssrReflectionsRayTracingZoneStorage[sizeof(tracy::D3D11ZoneScope)];
	bool g_ssrReflectionsRayTracingZoneOpen = false;

	tracy::D3D11ZoneScope* GetSSRReflectionsRayTracingZone()
	{
		return reinterpret_cast<tracy::D3D11ZoneScope*>(&g_ssrReflectionsRayTracingZoneStorage);
	}

	void CloseSSRReflectionsRayTracingZone()
	{
		if (!g_ssrReflectionsRayTracingZoneOpen)
			return;

		GetSSRReflectionsRayTracingZone()->~D3D11ZoneScope();
		g_ssrReflectionsRayTracingZoneOpen = false;
	}

	void OpenSSRReflectionsRayTracingZone()
	{
		auto state = globals::state;
		if (!state || !state->tracyCtx)
			return;

		CloseSSRReflectionsRayTracingZone();
		new (GetSSRReflectionsRayTracingZone()) tracy::D3D11ZoneScope(state->tracyCtx, &kSSRReflectionsRayTracingZone, true);
		g_ssrReflectionsRayTracingZoneOpen = true;
	}
}

struct SSRReflectionsRayTracingPreRenderHook
{
	static void thunk(void* a_this)
	{
		func(a_this);
		OpenSSRReflectionsRayTracingZone();
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

struct SSRReflectionsRayTracingPostRenderHook
{
	static void thunk(void* a_this)
	{
		CloseSSRReflectionsRayTracingZone();
		func(a_this);
	}
	static inline REL::Relocation<decltype(thunk)> func;
};
#endif

struct VRFinalLdrPresentationHook
{
	static void thunk(RE::UI* a_ui, uint32_t a_target, const RE::BSFixedString& a_menu, uint32_t a_width, uint32_t a_height)
	{
		auto& upscaling = globals::features::upscaling;
		const bool headsetTarget = a_target == RE::RENDER_TARGETS::kVR_FRAMEBUFFER;
		if (headsetTarget)
			upscaling.ApplyMainFinalLdrNeuralStereo();
		auto finishPresentation = ScopeExit([&]() {
			if (headsetTarget)
				upscaling.FinalizeMainFinalLdrNeuralPresentation();
		});
		func(a_ui, a_target, a_menu, a_width, a_height);
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

void Upscaling::PostPostLoad()
{
	ApplyOpenCompositeUpscalingBlocker(true);
	const auto blocker = GetOpenCompositeUpscalingBlocker();
	if (blocker.active) {
		logger::warn("[Upscaling] Skipping upscaling render hooks because Open Composite has {}=true.", blocker.settingName);
		return;
	}
	if (IsRenderDocUpscalingBlocked(true)) {
		logger::warn(
			"[Upscaling] Skipping upscaling render hooks because {}.",
			GetRenderDocUpscalingBlockReason());
		return;
	}

	if (globals::game::isVR) {
		// The native scene is complete here, before its final fade and HMD submission.
		const auto callsite = REL::RelocationID(35560, 36559).address() + 0x894;
		constexpr std::array<uint8_t, 5> expectedCall{ 0xE8, 0x27, 0x2A, 0x96, 0x00 };
		if (std::memcmp(reinterpret_cast<const void*>(callsite), expectedCall.data(), expectedCall.size()) == 0) {
			stl::write_thunk_call<VRFinalLdrPresentationHook>(callsite);
		} else {
			logger::error("[NeuralRendering] VR final scene hook signature mismatch; native final-LDR NR is unavailable.");
		}
		if (TryInstallVRMenuBridgeHigherCallHook())
			TryInstallVRMenuBridgeDirectDrawHook();
		stl::write_vfunc<0x1, VRMapMenuCopyRenderHook>(RE::VTABLE_BSImagespaceShaderCopy[3]);
		stl::write_vfunc<0x6, VRMapMenuPostDisplayHook>(RE::VTABLE_MapMenu[0]);
		stl::write_vfunc<0x4, FaderMenuProcessMessageHook>(RE::VTABLE_FaderMenu[0]);
		stl::write_vfunc<0x5, FaderMenuAdvanceMovieHook>(RE::VTABLE_FaderMenu[0]);
	}

	bool isGOG = !GetModuleHandle(L"steam_api64.dll");
	menuInterfaceHookInstalled =
		stl::detour_thunk<MenuManagerDrawInterfaceStartHook>(REL::RelocationID(79947, 82084)) == NO_ERROR;

	// Calculates resolution and jitter
	stl::write_thunk_call<Main_UpdateJitter>(REL::RelocationID(75460, 77245).address() + REL::Relocate(0xE5, isGOG ? 0x133 : 0xE2, 0x104));

	// Performs upscaling in between volumetric lighting and post processing
	stl::write_thunk_call<Main_PostProcessing>(REL::RelocationID(100430, 107148).address() + REL::Relocate(0x1F0, 0x1E7, 0x206));

	// Patches RSSetScissorRect calls to use dynamic resolution
	// This is a PC-specific function hence it was missing
	if (!globals::game::isVR)
		stl::detour_thunk<SetScissorRect>(REL::RelocationID(75564, 77365));

	// Patches facegen texture generation to not use dynamic resolution
	const auto faceGenUpdate = REL::RelocationID(26455, 27041).address();
	UpscalingFaceGen::Install(faceGenUpdate);
	stl::detour_thunk<BSFaceGenManager_UpdatePendingCustomizationTextures>(faceGenUpdate);

	// Patches precipitation camera to not use dynamic resolution
	stl::write_thunk_call<Main_RenderPrecipitation>(REL::RelocationID(35560, 36559).address() + REL::Relocate(0x3A1, 0x3A1, 0x2FA));

	// Forces FXAA off
	stl::detour_thunk<BSImageSpace_Init_FXAA>(REL::RelocationID(98974, 105626));

#ifdef TRACY_ENABLE
	// ReflectionsRayTracing renders through BSImagespaceShader::Render, so PreRender/PostRender
	// bracket the SSR draw on SE/AE/VR without per-version callsite addresses.
	stl::write_vfunc<0x0A, SSRReflectionsRayTracingPreRenderHook>(RE::VTABLE_BSImagespaceShaderReflectionsRayTracing[0]);
	stl::write_vfunc<0x0B, SSRReflectionsRayTracingPostRenderHook>(RE::VTABLE_BSImagespaceShaderReflectionsRayTracing[0]);
	logger::info("[Upscaling] Installed SSR ReflectionsRayTracing Tracy zone");
#endif

	logger::info("[Upscaling] Installed hooks");
}

void Upscaling::UpdateVRStartupMainMenuRenderState()
{
	if (!globals::game::isVR)
		return;

	const auto* state = globals::state;
	const bool completedWorldFrame =
		state &&
		state->lastCompletedWorldRenderFrame != std::numeric_limits<uint32_t>::max();
	if (vrStartupRenderScaleDirectHandoffActive.load(std::memory_order_acquire)) {
		const auto desiredProfile = GetPendingVRRenderScaleDesiredProfile();
		const bool targetActive = IsVRRenderScaleDesiredProfileActive(
			desiredProfile,
			GetConfiguredUpscaleMethodForTransition());
		const bool bootSizingContractExact =
			targetActive &&
			IsVRStartupRenderScaleBootSizingContractExact(*this, desiredProfile);
		const bool physicalContractConverged =
			bootSizingContractExact &&
			IsVRRenderScaleDesiredProfilePhysicallyConverged(desiredProfile);
		const auto handoffAction =
			VRVendorRelatchPolicy::SelectStartupRenderScaleDirectHandoffAction({
				.active = true,
				.targetActive = targetActive,
				.bootSizingContractExact = bootSizingContractExact,
				.physicalContractConverged = physicalContractConverged,
				.physicalRelatchPending =
					pendingPerfModeRenderTargetRecreate.load(
						std::memory_order_acquire),
				.physicalRelatchInProgress =
					perfModeRenderTargetRecreateInProgress.load(
						std::memory_order_acquire),
			});
		const auto recognizeBootSizing = [&]() {
			if (!vrStartupRenderScaleBootSizingRecognized.exchange(
					true,
					std::memory_order_acq_rel)) {
				logger::debug(
					"[Upscaling] Recognized the startup Render Scale boot sizing contract; retaining vendor suppression while one planned physical relatch publishes the matching scene targets.");
			}
		};
		switch (handoffAction) {
		case VRVendorRelatchPolicy::StartupRenderScaleDirectHandoffAction::QueuePhysicalContract:
			RequestPerfModeRenderTargetRecreate(
				"startup Render Scale physical handoff",
				VRUpscalingTransitionOrigin::PostLoadSync);
			if (pendingPerfModeRenderTargetRecreate.load(
					std::memory_order_acquire) ||
				perfModeRenderTargetRecreateInProgress.load(
					std::memory_order_acquire)) {
				recognizeBootSizing();
			}
			break;
		case VRVendorRelatchPolicy::StartupRenderScaleDirectHandoffAction::WaitForPhysicalContract:
			recognizeBootSizing();
			break;
		case VRVendorRelatchPolicy::StartupRenderScaleDirectHandoffAction::Complete:
			if (vrStartupRenderScaleDirectHandoffActive.exchange(
					false,
					std::memory_order_acq_rel)) {
				vrStartupRenderScaleBootSizingRecognized.store(
					false,
					std::memory_order_release);
				logger::debug(
					"[Upscaling] Observed the initial physical Render Scale contract; completed startup direct handoff while the compositor hold continues through coherent stereo presentation.");
			}
			break;
		case VRVendorRelatchPolicy::StartupRenderScaleDirectHandoffAction::Cancel:
			if (vrStartupRenderScaleDirectHandoffActive.exchange(
					false,
					std::memory_order_acq_rel)) {
				vrStartupRenderScaleBootSizingRecognized.store(
					false,
					std::memory_order_release);
				InvalidateFrameScopedUpscalingState();
				RequestHistoryReset();
				logger::debug(
					"[Upscaling] Cancelled the startup Render Scale direct handoff because the requested profile is no longer physically active.");
			}
			break;
		default:
			break;
		}
	}
	if (vrStartupMainMenuRenderStateActive.load(std::memory_order_acquire)) {
		if (!completedWorldFrame)
			return;

		const auto desiredProfile = GetPendingVRRenderScaleDesiredProfile();
		const bool directRenderScaleHandoff =
			IsVRRenderScaleDesiredProfileActive(
				desiredProfile,
				GetConfiguredUpscaleMethodForTransition()) &&
			!IsVRRenderScaleDesiredProfilePhysicallyConverged(desiredProfile);
		vrStartupRenderScaleDirectHandoffActive.store(
			directRenderScaleHandoff,
			std::memory_order_release);
		vrStartupRenderScaleBootSizingRecognized.store(
			false,
			std::memory_order_release);
		vrStartupMainMenuRenderStateActive.store(false, std::memory_order_release);
		InvalidateFrameScopedUpscalingState();
		RequestHistoryReset();
		if (directRenderScaleHandoff) {
			logger::debug(
				"[Upscaling] Released the startup MainMenu render state after the first completed world frame; native presentation remains authoritative until the requested physical Render Scale contract commits.");
		} else {
			logger::debug(
				"[Upscaling] Released the startup MainMenu render state after the first completed world frame; configured upscaling may now activate.");
		}
		return;
	}

	if (IsMainMenuContextActive() && !completedWorldFrame)
		vrStartupMainMenuObserved.store(true, std::memory_order_release);

	const bool shaderCompilationComplete =
		globals::shaderCache && !globals::shaderCache->IsCompiling();
	const bool alreadyDefined =
		vrStartupMainMenuRenderStateDefined.load(std::memory_order_acquire);
	if (!VRVendorRelatchPolicy::ShouldDefineStartupMainMenuState({
			.isVR = true,
			.startupMainMenuObserved =
				vrStartupMainMenuObserved.load(std::memory_order_acquire),
			.shaderCompilationComplete = shaderCompilationComplete,
			.completedWorldFrame = completedWorldFrame,
			.alreadyDefined = alreadyDefined,
		})) {
		return;
	}

	bool expected = false;
	if (!vrStartupMainMenuRenderStateDefined.compare_exchange_strong(
			expected,
			true,
			std::memory_order_acq_rel,
			std::memory_order_acquire)) {
		return;
	}

	// This is a runtime presentation definition, not a settings mutation. Keep
	// the configured gameplay profile intact so it can activate after the first
	// completed world frame. Before that point no physical Render Scale contract
	// can exist, so None also defines Render Scale as off without a relatch.
	vrStartupMainMenuRenderStateActive.store(true, std::memory_order_release);
	InvalidateFrameScopedUpscalingState();
	RequestHistoryReset();
	logger::debug(
		"[Upscaling] Defined the post-compilation startup MainMenu render state: method=None, Render Scale=off.");
}

bool Upscaling::SupportsPerformanceCostMeasurement() const
{
	return !IsOpenCompositeUpscalingBlocked(true) && !globals::features::renderDoc.renderDocModule && !IsRenderDocDllLoaded(true);
}

bool Upscaling::IsPerformanceCostMeasurementEnabled() const
{
	return GetUpscaleMethod() != UpscaleMethod::kNONE;
}

Upscaling::UpscaleMethod Upscaling::ResolvePerformanceCostMeasurementMethod(
	uint32_t a_primaryMethod,
	uint32_t a_fallbackMethod)
{
	const auto primaryMethod = ClampUpscaleMethod(a_primaryMethod, UpscaleMethod::kDLSS);
	if (primaryMethod != UpscaleMethod::kDLSS)
		return primaryMethod;

	if (streamline.featureDLSS || !streamline.featureCheckComplete)
		return UpscaleMethod::kDLSS;

	return ClampUpscaleMethod(a_fallbackMethod, UpscaleMethod::kFSR);
}

namespace
{
	bool IsVRRenderScalePerformanceCostMeasurement(const Upscaling& a_upscaling)
	{
		if (!REL::Module::IsVR())
			return false;

		if (!IsRenderScaleMethodEligible(a_upscaling.GetConfiguredUpscaleMethodForTransition()))
			return false;

		const auto status = a_upscaling.GetVRRenderScaleModeStatus();
		return status == Upscaling::VRRenderScaleStatus::Active ||
		       status == Upscaling::VRRenderScaleStatus::PendingRelatch;
	}

	Upscaling::UpscaleMethod GetDefaultPerformanceCostMeasurementMethod(const Upscaling& a_upscaling)
	{
		const Upscaling::Settings defaults{};
		if (a_upscaling.IsOpenCompositeUpscalingBlocked())
			return Upscaling::UpscaleMethod::kNONE;
		if (IsRenderDocUpscalingBlocked())
			return Upscaling::UpscaleMethod::kNONE;

		return Upscaling::ResolvePerformanceCostMeasurementMethod(
			defaults.upscaleMethod,
			defaults.upscaleMethodNoDLSS);
	}

	bool IsTargetVRRenderScalePerformanceCostMeasurement(const Upscaling& a_upscaling, bool a_targetEnabled)
	{
		if (!REL::Module::IsVR())
			return false;

		if (!a_targetEnabled)
			return IsVRRenderScalePerformanceCostMeasurement(a_upscaling);

		const Upscaling::Settings defaults{};
		const auto targetMethod = GetDefaultPerformanceCostMeasurementMethod(a_upscaling);
		return IsRenderScaleMethodEligible(targetMethod) &&
		       ClampToggleUInt(defaults.renderScaleMode) != 0 &&
		       IsRenderScaleQualityMode(ClampQualityModeUInt(defaults.qualityMode));
	}

	bool IsVRRenderScalePerformanceCostMeasurementState(const Upscaling& a_upscaling, const json& a_state)
	{
		if (!REL::Module::IsVR() || !a_state.is_object())
			return false;

		const uint32_t primaryMethod = a_state.value("upscaleMethod", a_upscaling.settings.upscaleMethod);
		const uint32_t fallbackMethod = a_state.value("upscaleMethodNoDLSS", a_upscaling.settings.upscaleMethodNoDLSS);
		const Upscaling::UpscaleMethod targetMethod =
			Upscaling::ResolvePerformanceCostMeasurementMethod(
				primaryMethod,
				fallbackMethod);
		const uint32_t qualityMode = ClampQualityModeUInt(a_state.value("qualityMode", a_upscaling.settings.qualityMode));
		const bool renderScaleMode = ClampToggleUInt(a_state.value("renderScaleMode", a_upscaling.settings.renderScaleMode)) != 0;

		return IsRenderScaleMethodEligible(targetMethod) &&
		       renderScaleMode &&
		       IsRenderScaleQualityMode(qualityMode);
	}
}

const char* Upscaling::GetPerformanceToggleBlockReason() const
{
	return IsNeuralRenderingUpscalingProfileAllowed(UpscaleMethod::kNONE, 0, false) ? nullptr :
	                                                                                  "Disable Neural Rendering before switching Upscaling off or measuring it against None.";
}

void Upscaling::SetPerformanceToggleEnabled(bool a_enabled)
{
	if (!a_enabled) {
		SetPerformanceCostMeasurementEnabled(false);
		return;
	}
	if (ApplyOpenCompositeUpscalingBlocker(true))
		return;
	const auto method = GetDefaultPerformanceCostMeasurementMethod(*this);
	const auto quality = ClampQualityModeUInt(settings.qualityMode);
	ApplyCSMenuUpscalingTransition(method,
		ClampToggleUInt(settings.renderScaleMode) != 0 && IsRenderScaleMethodEligible(method) && IsRenderScaleQualityMode(quality),
		quality, ClampDLSSPresetUInt(settings.dlssPreset), "performance overview on",
		VRUpscalingTransitionOrigin::CSMenu, 0, settings.fsr4RuntimeEnable);
}

void Upscaling::SetPerformanceCostMeasurementEnabled(bool a_enabled)
{
	if (ApplyOpenCompositeUpscalingBlocker(true))
		return;

	if (a_enabled) {
		const Settings defaults{};
		const UpscaleMethod targetMethod = GetDefaultPerformanceCostMeasurementMethod(*this);
		const uint32_t qualityMode = ClampQualityModeUInt(defaults.qualityMode);
		const uint32_t dlssPreset = ClampDLSSPresetUInt(defaults.dlssPreset);
		const bool renderScaleModeEnabled =
			ClampToggleUInt(defaults.renderScaleMode) != 0 &&
			IsRenderScaleMethodEligible(targetMethod) &&
			IsRenderScaleQualityMode(qualityMode);

		ApplyCSMenuUpscalingTransition(
			targetMethod,
			renderScaleModeEnabled,
			qualityMode,
			dlssPreset,
			"performance cost measurement on",
			VRUpscalingTransitionOrigin::CSMenu,
			0,
			defaults.fsr4RuntimeEnable);
		settings.foveatedVendorDispatch = defaults.foveatedVendorDispatch;
		settings.periphery_taa_enable = defaults.periphery_taa_enable;
		SanitizeFoveatedSettings(settings);
		InvalidateFrameScopedUpscalingState();
		return;
	}

	ApplyCSMenuUpscalingTransition(
		UpscaleMethod::kNONE,
		false,
		ClampQualityModeUInt(settings.qualityMode),
		ClampDLSSPresetUInt(settings.dlssPreset),
		"performance cost measurement off");
	settings.foveatedVendorDispatch = false;
	settings.periphery_taa_enable = false;
	SanitizeFoveatedSettings(settings);
	InvalidateFrameScopedUpscalingState();
}

bool Upscaling::IsPerformanceCostMeasurementReady() const
{
	if (!REL::Module::IsVR())
		return true;

	const auto status = GetVRRenderScaleModeStatus();
	if (status == VRRenderScaleStatus::PendingRelatch)
		return false;

	if (status == VRRenderScaleStatus::Active) {
		const bool activeStateRequested = GetVRRenderScaleModeRequested() && CanUseVRRenderScaleMode();
		return activeStateRequested &&
		       CanDispatchExistingVRVendorEvaluation(GetRuntimeUpscaleMethod());
	}
	if (IsVRRenderScaleModeLatched())
		return false;

	return true;
}

const char* Upscaling::GetPerformanceCostMeasurementWaitText() const
{
	return "Waiting for VR Render Scale to finish switching";
}

bool Upscaling::RequiresMenuCloseForPerformanceCostMeasurement(bool a_targetEnabled) const
{
	return IsTargetVRRenderScalePerformanceCostMeasurement(*this, a_targetEnabled);
}

bool Upscaling::RequiresMenuCloseForPerformanceCostMeasurementRestore(const json& a_state) const
{
	return IsVRRenderScalePerformanceCostMeasurement(*this) ||
	       IsVRRenderScalePerformanceCostMeasurementState(*this, a_state);
}

json Upscaling::CapturePerformanceCostMeasurementState() const
{
	const Settings capturedSettings =
		CaptureEffectiveVRUpscalingSettings(*this);
	return {
		{ "upscaleMethod", capturedSettings.upscaleMethod },
		{ "upscaleMethodNoDLSS", capturedSettings.upscaleMethodNoDLSS },
		{ "qualityMode", capturedSettings.qualityMode },
		{ "dlssPreset", capturedSettings.dlssPreset },
		{ "renderScaleMode", capturedSettings.renderScaleMode },
		{ "renderScaleLinkedToUpscaling", capturedSettings.renderScaleLinkedToUpscaling },
		{ "perfMode", capturedSettings.perfMode },
		{ "fsr4RuntimeEnable", capturedSettings.fsr4RuntimeEnable },
		{ "foveatedVendorDispatch", capturedSettings.foveatedVendorDispatch },
		{ "periphery_taa_enable", capturedSettings.periphery_taa_enable }
	};
}

void Upscaling::RestorePerformanceCostMeasurementState(const json& a_state)
{
	if (!a_state.is_object())
		return;

	const uint32_t primaryMethod = a_state.value("upscaleMethod", settings.upscaleMethod);
	const uint32_t fallbackMethod = a_state.value("upscaleMethodNoDLSS", settings.upscaleMethodNoDLSS);
	const uint32_t qualityMode = ClampQualityModeUInt(a_state.value("qualityMode", settings.qualityMode));
	const uint32_t dlssPreset = ClampDLSSPresetUInt(a_state.value("dlssPreset", settings.dlssPreset));
	const bool renderScaleMode = ClampToggleUInt(a_state.value("renderScaleMode", settings.renderScaleMode)) != 0;
	const bool fsr4RuntimeEnable =
		a_state.value("fsr4RuntimeEnable", settings.fsr4RuntimeEnable);

	const UpscaleMethod targetMethod =
		ResolvePerformanceCostMeasurementMethod(
			primaryMethod,
			fallbackMethod);

	const auto restored = ApplyCSMenuUpscalingTransition(
		targetMethod,
		renderScaleMode,
		qualityMode,
		dlssPreset,
		"performance cost measurement restore",
		VRUpscalingTransitionOrigin::CSMenu,
		0,
		fsr4RuntimeEnable);
	if (restored.disposition == UpscalingTransitionApplyDisposition::Rejected) {
		logger::warn(
			"[Upscaling] Performance cost measurement transition restore rejected: {}. Restoring independent saved preferences.",
			magic_enum::enum_name(restored.rejection));
	}
	settings.renderScaleLinkedToUpscaling = a_state.value("renderScaleLinkedToUpscaling", settings.renderScaleLinkedToUpscaling);
	settings.foveatedVendorDispatch = a_state.value("foveatedVendorDispatch", settings.foveatedVendorDispatch);
	settings.periphery_taa_enable = a_state.value("periphery_taa_enable", settings.periphery_taa_enable);
	SanitizeFoveatedSettings(settings);
	InvalidateFrameScopedUpscalingState();
}

Upscaling::DLSSSharpenerMode Upscaling::GetDLSSSharpenerMode() const
{
	return static_cast<DLSSSharpenerMode>(ClampDLSSSharpenerModeUInt(settings.dlssSharpener));
}

bool Upscaling::ShouldApplyDLSSSharpening() const
{
	return settings.sharpnessDLSS > 0.0f && GetDLSSSharpenerMode() != DLSSSharpenerMode::Off;
}

bool Upscaling::ShouldRouteDLSSMainPassThroughSharpener() const
{
	return !globals::game::isVR || ShouldApplyDLSSSharpening();
}

bool Upscaling::CanChangeFSRSharedGuideInputs() const noexcept
{
#ifdef DEVBENCH_BRIDGE_ENABLED
	return globals::game::isVR && !IsVRRenderScaleGPUPerformanceTelemetryActive();
#else
	return globals::game::isVR;
#endif
}

bool Upscaling::SetFSRSharedGuideInputsEnabled(bool a_enabled) noexcept
{
	if (!CanChangeFSRSharedGuideInputs())
		return false;
	fidelityFX.SetRuntimeSharedGuideInputsEnabled(a_enabled);
	settings.fsrSharedGuideInputs = a_enabled;
	return true;
}

bool Upscaling::SetFSRTemporalTuningSettings(const FSRTemporalTuningPolicy::Settings& a_settings)
{
	if (!fidelityFX.RequestTemporalTuning(a_settings))
		return false;
	settings.fsrTemporalTuning = a_settings;
	InvalidateFrameScopedUpscalingState();
	return true;
}

void Upscaling::InvalidateFrameScopedUpscalingState()
{
	InvalidatePreparedEyeInputs();
	runtimeResolutionStateLastRefreshFrame = std::numeric_limits<uint32_t>::max();
	resourceCheckLastCompletedFrame = std::numeric_limits<uint32_t>::max();
	resourceCheckLastCompletedMethod = UpscaleMethod::kNONE;
	resourceCheckLastCompletedGateState = GetVRVendorEffectiveWorkGateState();
	resourceCheckStable = false;
	resourceCheckStableMethod = UpscaleMethod::kNONE;
	resourceCheckStableKey = 0;
	vrMainPassVendorDispatchCompletedFrame.store(
		0,
		std::memory_order_release);
}

int32_t GetJitterPhaseCount(int32_t renderWidth, int32_t displayWidth)
{
	const float basePhaseCount = 8.0f;
	const int32_t jitterPhaseCount = int32_t(basePhaseCount * pow((float(displayWidth) / renderWidth), 2.0f));
	return jitterPhaseCount;
}

// Calculate halton number for index and base.
static float Halton(int32_t index, int32_t base)
{
	float f = 1.0f, result = 0.0f;

	for (int32_t currentIndex = index; currentIndex > 0;) {
		f /= (float)base;
		result = result + f * (float)(currentIndex % base);
		currentIndex = (uint32_t)(floorf((float)(currentIndex) / (float)(base)));
	}

	return result;
}

void GetJitterOffset(float* outX, float* outY, int32_t index, int32_t phaseCount)
{
	const float x = Halton((index % phaseCount) + 1, 2) - 0.5f;
	const float y = Halton((index % phaseCount) + 1, 3) - 0.5f;

	*outX = x;
	*outY = y;
}

void UpdateCameraData();

void Upscaling::ConfigureTAA()
{
	const auto upscaleMethod = GetRuntimeUpscaleMethod();
	// Vanilla owns TAA state when CSX is not replacing the temporal pass.
	if (upscaleMethod == UpscaleMethod::kNONE)
		return;

	auto imageSpaceManager = RE::ImageSpaceManager::GetSingleton();
	if (!imageSpaceManager)
		return;
	GET_INSTANCE_MEMBER(BSImagespaceShaderISTemporalAA, imageSpaceManager);
	if (!BSImagespaceShaderISTemporalAA)
		return;

	bool* enableWaterTAA = reinterpret_cast<bool*>(reinterpret_cast<uintptr_t>(BSImagespaceShaderISTemporalAA) + 0x38LL);
	bool useWaterTAA = upscaleMethod == UpscaleMethod::kFSR || upscaleMethod == UpscaleMethod::kDLSS;
	if (useWaterTAA) {
		static RE::Setting* waterTAASetting = nullptr;
		if (!waterTAASetting)
			waterTAASetting = RE::GetINISetting("bTAAWater:Display");
		const auto renderer = globals::game::renderer;
		useWaterTAA = waterTAASetting && waterTAASetting->data.b && renderer;
		if (useWaterTAA) {
			// Skyrim can omit or recreate these targets independently of the upscaler.
			const auto& targets = renderer->GetRuntimeData().renderTargets;
			for (const auto target : { RE::RENDER_TARGETS::kTEMPORAL_AA_WATER_1, RE::RENDER_TARGETS::kTEMPORAL_AA_WATER_2 }) {
				const auto& history = targets[target];
				useWaterTAA &= history.texture && history.RTV && history.SRV;
			}
		}
	}
	*enableWaterTAA = useWaterTAA;

	BSImagespaceShaderISTemporalAA->taaEnabled = true;
}

void Upscaling::ConfigureUpscaling(RE::BSGraphics::State* a_viewport)
{
	if (globals::game::isVR) {
		const std::scoped_lock lock(submitTemporalInputsMutex);
		vrViewportResolutionPlan = {};
	}
	if (const auto reconciledClose = TryReconcileMissedVRLoadingMenuClose(*this);
		reconciledClose.serial != 0) {
		NotifyVRMenuPresentationContextChange("reconciled-loading-menu-close");
		// The synthetic close transaction has released gate+serial ownership. Run
		// compositor/controller work only now, matching the authoritative event path.
		logger::warn(
			"[VRRenderScale][PostLoad] Reconciled a missed LoadingMenu close after two closed completed-world-frame samples. loadingSerial={}.",
			reconciledClose.serial);
		CompleteVRLoadingMenuCloseOutsideLocks(reconciledClose);
	}
	UpdateVRStartupMainMenuRenderState();

	// Deferred recovery owns only its immediately published stable contract. Let
	// it complete or be superseded before unrelated maintenance, independently of
	// the Stabilizer's broader post-close bookkeeping. Its direct LoadingMenu gate
	// prevents any physical work during a new load.
	ServiceDeferredVRRenderScalePostLoadRecovery();
	const bool stabilizerDoorHandoffPending = IsVRFpsStabilizerDoorHandoffPending(*this);
	const bool loadingMenuOwnsMutation =
		g_vrLoadingTransitionSerialOpen.load(std::memory_order_acquire) ||
		IsLoadingMenuContextActive() ||
		IsLoadingMenuPhysicallyOpen();
	const bool emitUpscalingDiagLogs = ShouldEmitUpscalingDiagLogs();
	if (!stabilizerDoorHandoffPending && !loadingMenuOwnsMutation) {
		if (HasPendingVREngineTargetRetirement()) {
#ifdef DEVBENCH_BRIDGE_ENABLED
			RecordVRRenderScaleCPUPerformanceCounter(
				VRRenderScaleCPUPerformanceCounter::RetirementServices);
#endif
			ServiceVREngineTargetRetirement("configure");
		} else {
#ifdef DEVBENCH_BRIDGE_ENABLED
			RecordVRRenderScaleCPUPerformanceCounter(
				VRRenderScaleCPUPerformanceCounter::RetirementFastSkips);
#endif
		}
		if (HasPendingVRRenderScaleMemoryTrim()) {
#ifdef DEVBENCH_BRIDGE_ENABLED
			RecordVRRenderScaleCPUPerformanceCounter(
				VRRenderScaleCPUPerformanceCounter::TrimServices);
#endif
			ServiceVRRenderScaleMemoryTrim("configure");
		} else {
#ifdef DEVBENCH_BRIDGE_ENABLED
			RecordVRRenderScaleCPUPerformanceCounter(
				VRRenderScaleCPUPerformanceCounter::TrimFastSkips);
#endif
		}
		const bool memoryTelemetryRequired =
			vrRenderScaleTransitionState.load(std::memory_order_acquire) !=
				VRRenderScaleTransitionState::Idle ||
			postLoadRuntimeResetPending.load(std::memory_order_acquire) ||
			pendingPerfModeRenderTargetRecreate.load(
				std::memory_order_acquire) ||
			perfModeRenderTargetRecreateInProgress.load(
				std::memory_order_acquire) ||
			deferredVRRenderScalePostLoadRecoveryEpoch.load(
				std::memory_order_acquire) != 0 ||
			vrRenderScaleMemoryReliefEndFrame.load(
				std::memory_order_acquire) != 0 ||
#ifdef DEVBENCH_BRIDGE_ENABLED
			vrRenderScaleStressSessionActive.load(
				std::memory_order_acquire) ||
#endif
			emitUpscalingDiagLogs;
		if (memoryTelemetryRequired) {
#ifdef DEVBENCH_BRIDGE_ENABLED
			RecordVRRenderScaleCPUPerformanceCounter(
				VRRenderScaleCPUPerformanceCounter::MemoryTelemetryCandidates);
#endif
			SampleVRRenderScaleMemory();
		} else {
#ifdef DEVBENCH_BRIDGE_ENABLED
			RecordVRRenderScaleCPUPerformanceCounter(
				VRRenderScaleCPUPerformanceCounter::MemoryTelemetryFastSkips);
#endif
		}
	}
	if (emitUpscalingDiagLogs) {
		ServiceVRMenuPresentationTraceRaceSexPreRoll();
		TraceVRRaceSexStartupSignal("configure-poll");
	}
	// Preserve RC94 ordering for the legacy intermediate retirement queue. Its
	// fence-based cleanup is safe during a door handoff and must remain serviceable
	// before the first destination world frame; otherwise the handoff and cleanup
	// can each wait for the other. Newer target retirement and trimming remain
	// deferred by the handoff above; recovery uses its narrower stable-owner gate.
	if (HasPendingVRIntermediateTextureCleanup())
		ServiceVRIntermediateTextureCleanup();
	QueueVRFpsStabilizerSyncForCurrentLoadIfNeeded(*this);
	ApplyPendingVRFpsStabilizerLoadSync();
	ServiceDeferredVRRenderScaleRequestAfterPhysicalRecovery();
	ApplyPendingVRUpscalingTransition();
	QueueDeferredVRRenderScaleActivationIfReady(*this);
	ServiceSubmitStageBoundsFallbackWatchdog();
	if (pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire)) {
		if (ApplyPendingPerfModeRenderTargetRecreate("ConfigureUpscaling"))
			return;
	}
	// Cache original TAA values for UI
	projectionPosScaleX = a_viewport->projectionPosScaleX;
	projectionPosScaleY = a_viewport->projectionPosScaleY;

	// Get full screen size
	auto state = globals::state;
	auto screenSize = state->screenSize;

	auto screenWidth = static_cast<int>(screenSize.x);
	auto screenHeight = static_cast<int>(screenSize.y);

	EnsureRuntimeResolutionStateCurrent();
	if (globals::game::isVR) {
		const std::scoped_lock lock(submitTemporalInputsMutex);
		vrViewportResolutionPlan = { state->frameCount, runtimeResolutionPlan.nativeStabilization };
	}
	const auto upscaleMethod = runtimeResolutionPlan.upscaleMethod;
	const bool vendorUpscalingMethod = runtimeResolutionPlan.vendorMethod;
	auto applyFullResolutionPresentation = [&](UpscaleMethod a_upscaleMethod, const char* a_context, bool a_serviceResources = true) {
		float2 presentationDisplaySize = runtimeResolutionPlan.trueHMDDisplaySize;
		if (presentationDisplaySize.x <= 0.0f || presentationDisplaySize.y <= 0.0f)
			presentationDisplaySize = screenSize;
		PrepareFullResolutionPostProcessing(a_viewport, true);
		LogVRRenderScalePresentationPlanIfChanged(a_upscaleMethod, a_context, presentationDisplaySize, screenSize);
		if (a_serviceResources)
			EnsureResourcesCurrent(a_upscaleMethod);
	};

	if (runtimeResolutionPlan.owner == ResolutionOwner::VRRenderScaleMode) {
		const int renderWidth = std::max(1, static_cast<int>(runtimeResolutionPlan.engineRenderSize.x));
		const int renderHeight = std::max(1, static_cast<int>(runtimeResolutionPlan.engineRenderSize.y));
		const int outputWidth = std::max(renderWidth, static_cast<int>(runtimeResolutionPlan.finalOutputSize.x));

		resolutionScale = { 1.0f, 1.0f };
		auto phaseCount = GetJitterPhaseCount(renderWidth, outputWidth);
		GetJitterOffset(&jitter.x, &jitter.y, state->frameCount, phaseCount);
		// Loading screens reset vendor history every frame; unintegrated jitter only vibrates the image.
		if (IsLoadingMenuContextActive())
			jitter = { 0.0f, 0.0f };

		const float targetProjectionPosScaleX = -jitter.x / renderWidth;
		const float targetProjectionPosScaleY = 2.0f * jitter.y / renderHeight;
		const bool projectionDirty =
			a_viewport->projectionPosScaleX != targetProjectionPosScaleX ||
			a_viewport->projectionPosScaleY != targetProjectionPosScaleY;
		a_viewport->projectionPosScaleX = targetProjectionPosScaleX;
		a_viewport->projectionPosScaleY = targetProjectionPosScaleY;

		const bool dynamicResolutionDirty = ApplyLockedFullResolutionDynamicResolutionState(a_viewport);
		if (projectionDirty && !dynamicResolutionDirty)
			UpdateCameraData();

		EnsureResourcesCurrent(runtimeResolutionPlan.upscaleMethod);
		return;
	}
	if (globals::game::isVR &&
		vendorUpscalingMethod &&
		IsVRLoadingPresentationTailActive(state)) {
		applyFullResolutionPresentation(
			upscaleMethod,
			"vr-transition/full-resolution");
		return;
	}
	if (globals::game::isVR &&
		vendorUpscalingMethod &&
		IsVRTransitionPresentationProtectionActive(*this, state) &&
		IsVRLoadingPresentationContextActive(state)) {
		applyFullResolutionPresentation(upscaleMethod, "loading/full-resolution");
		return;
	}
	if (globals::game::isVR &&
		vendorUpscalingMethod &&
		runtimeResolutionPlan.owner == ResolutionOwner::VendorDynamicResolution &&
		!EnsureResourcesCurrent(upscaleMethod)) {
		// Provider teardown/recreation may span frames. Do not reduce the engine
		// viewport until the exact backend and common resources can service it.
		applyFullResolutionPresentation(
			upscaleMethod,
			"vendor-lifecycle/full-resolution",
			false);
		return;
	}

	bool vendorProjectionDirty = false;
	if (vendorUpscalingMethod) {
		float resolutionScaleBase = GetQualityModeResolutionScale(GetRuntimeQualityMode());

		auto renderWidth = static_cast<int>(screenWidth * resolutionScaleBase);
		auto renderHeight = static_cast<int>(screenHeight * resolutionScaleBase);

		resolutionScale.x = static_cast<float>(renderWidth) / static_cast<float>(screenWidth);
		resolutionScale.y = static_cast<float>(renderHeight) / static_cast<float>(screenHeight);

		auto phaseCount = GetJitterPhaseCount(renderWidth, screenWidth);

		GetJitterOffset(&jitter.x, &jitter.y, state->frameCount, phaseCount);
		// Loading screens reset vendor history every frame; unintegrated jitter only vibrates the image.
		if (IsLoadingMenuContextActive())
			jitter = { 0.0f, 0.0f };

		const float targetProjectionPosScaleX =
			globals::game::isVR ?
				-jitter.x / renderWidth :
				-2.0f * jitter.x / renderWidth;
		const float targetProjectionPosScaleY = 2.0f * jitter.y / renderHeight;
		vendorProjectionDirty =
			a_viewport->projectionPosScaleX != targetProjectionPosScaleX ||
			a_viewport->projectionPosScaleY != targetProjectionPosScaleY;
		a_viewport->projectionPosScaleX = targetProjectionPosScaleX;
		a_viewport->projectionPosScaleY = targetProjectionPosScaleY;
	} else {
		resolutionScale = { 1.0f, 1.0f };

		if (globals::game::isVR)
			jitter.x = -a_viewport->projectionPosScaleX * screenWidth;
		else
			jitter.x = -a_viewport->projectionPosScaleX * screenWidth / 2.0f;

		jitter.y = a_viewport->projectionPosScaleY * screenHeight / 2.0f;
	}

	auto& runtimeData = a_viewport->GetRuntimeData();

	if (!vendorUpscalingMethod) {
		bool cameraDataDirty =
			globals::game::isVR &&
			SetDynamicResolutionOverrideForUpscaling(DynamicResolutionOverride::RestoreOriginal);
		if (dynamicResolutionWidthRatio != 1.0f || dynamicResolutionHeightRatio != 1.0f) {
			if (globals::game::isVR) {
				runtimeData.dynamicResolutionPreviousWidthRatio = 1.0f;
				runtimeData.dynamicResolutionPreviousHeightRatio = 1.0f;
				runtimeData.dynamicResolutionWidthRatio = 1.0f;
				runtimeData.dynamicResolutionHeightRatio = 1.0f;
				runtimeData.dynamicResolutionLock = 1;
			} else {
				runtimeData.dynamicResolutionPreviousWidthRatio = runtimeData.dynamicResolutionWidthRatio;
				runtimeData.dynamicResolutionPreviousHeightRatio = runtimeData.dynamicResolutionHeightRatio;
				runtimeData.dynamicResolutionWidthRatio = 1.0f;
				runtimeData.dynamicResolutionHeightRatio = 1.0f;
				runtimeData.dynamicResolutionLock = 1;
			}
			dynamicResolutionWidthRatio = runtimeData.dynamicResolutionWidthRatio;
			dynamicResolutionHeightRatio = runtimeData.dynamicResolutionHeightRatio;
			cameraDataDirty = true;
		}
		if (cameraDataDirty)
			UpdateCameraData();
		EnsureResourcesCurrent(upscaleMethod);
		return;
	}

	const bool dynamicResolutionDirty = ApplyDynamicResolutionState(a_viewport);
	if (globals::game::isVR && vendorProjectionDirty && !dynamicResolutionDirty)
		UpdateCameraData();
	EnsureResourcesCurrent(upscaleMethod);

	// Disable dynamic resolution unless the game explicitly enables it.
	if (!globals::game::isVR)
		runtimeData.dynamicResolutionLock = 1;
}

bool Upscaling::ApplyLockedFullResolutionDynamicResolutionState(RE::BSGraphics::State* a_viewport)
{
	if (!a_viewport)
		return false;

	auto& runtimeData = a_viewport->GetRuntimeData();
	bool cameraDataDirty =
		globals::game::isVR &&
		SetDynamicResolutionOverrideForUpscaling(DynamicResolutionOverride::ForceDisabled);
	if (runtimeData.dynamicResolutionPreviousWidthRatio != 1.0f ||
		runtimeData.dynamicResolutionPreviousHeightRatio != 1.0f ||
		runtimeData.dynamicResolutionWidthRatio != 1.0f ||
		runtimeData.dynamicResolutionHeightRatio != 1.0f ||
		runtimeData.dynamicResolutionLock != 1 ||
		dynamicResolutionWidthRatio != 1.0f ||
		dynamicResolutionHeightRatio != 1.0f) {
		runtimeData.dynamicResolutionPreviousWidthRatio = 1.0f;
		runtimeData.dynamicResolutionPreviousHeightRatio = 1.0f;
		runtimeData.dynamicResolutionWidthRatio = 1.0f;
		runtimeData.dynamicResolutionHeightRatio = 1.0f;
		runtimeData.dynamicResolutionLock = 1;
		dynamicResolutionWidthRatio = 1.0f;
		dynamicResolutionHeightRatio = 1.0f;
		cameraDataDirty = true;
	}

	if (cameraDataDirty)
		UpdateCameraData();

	return cameraDataDirty;
}

bool Upscaling::ApplyDynamicResolutionState(RE::BSGraphics::State* a_viewport)
{
	if (!a_viewport)
		return false;

	if (IsVRRenderScaleModeLatched()) {
		return ApplyLockedFullResolutionDynamicResolutionState(a_viewport);
	}

	auto& runtimeData = a_viewport->GetRuntimeData();
	auto upscaleMethod = GetRuntimeUpscaleMethod();
	if (!IsVendorUpscalingMethod(upscaleMethod))
		return false;

	const bool shouldUseReducedResolution = globals::game::isVR && ShouldUseReducedResolutionForUpscaling(upscaleMethod, resolutionScale);

	if (globals::game::isVR) {
		// CSX owns the VR vendor-resolution contract in this branch. Keep Skyrim's
		// automatic controller off so it cannot mutate the fixed ratios below.
		bool cameraDataDirty = SetDynamicResolutionOverrideForUpscaling(DynamicResolutionOverride::ForceDisabled);
		if (shouldUseReducedResolution) {
			if (runtimeData.dynamicResolutionPreviousWidthRatio != runtimeData.dynamicResolutionWidthRatio ||
				runtimeData.dynamicResolutionPreviousHeightRatio != runtimeData.dynamicResolutionHeightRatio ||
				runtimeData.dynamicResolutionWidthRatio != resolutionScale.x ||
				runtimeData.dynamicResolutionHeightRatio != resolutionScale.y ||
				runtimeData.dynamicResolutionLock != 0 ||
				dynamicResolutionWidthRatio != resolutionScale.x ||
				dynamicResolutionHeightRatio != resolutionScale.y) {
				runtimeData.dynamicResolutionPreviousWidthRatio = runtimeData.dynamicResolutionWidthRatio;
				runtimeData.dynamicResolutionPreviousHeightRatio = runtimeData.dynamicResolutionHeightRatio;
				runtimeData.dynamicResolutionWidthRatio = resolutionScale.x;
				runtimeData.dynamicResolutionHeightRatio = resolutionScale.y;
				runtimeData.dynamicResolutionLock = 0;
				dynamicResolutionWidthRatio = resolutionScale.x;
				dynamicResolutionHeightRatio = resolutionScale.y;
				cameraDataDirty = true;
			}
		} else {
			if (runtimeData.dynamicResolutionPreviousWidthRatio != 1.0f ||
				runtimeData.dynamicResolutionPreviousHeightRatio != 1.0f ||
				runtimeData.dynamicResolutionWidthRatio != 1.0f ||
				runtimeData.dynamicResolutionHeightRatio != 1.0f ||
				runtimeData.dynamicResolutionLock != 1 ||
				dynamicResolutionWidthRatio != 1.0f ||
				dynamicResolutionHeightRatio != 1.0f) {
				runtimeData.dynamicResolutionPreviousWidthRatio = 1.0f;
				runtimeData.dynamicResolutionPreviousHeightRatio = 1.0f;
				runtimeData.dynamicResolutionWidthRatio = 1.0f;
				runtimeData.dynamicResolutionHeightRatio = 1.0f;
				runtimeData.dynamicResolutionLock = 1;
				dynamicResolutionWidthRatio = 1.0f;
				dynamicResolutionHeightRatio = 1.0f;
				cameraDataDirty = true;
			}
		}
		if (cameraDataDirty)
			UpdateCameraData();
		return cameraDataDirty;
	}

	runtimeData.dynamicResolutionPreviousWidthRatio = dynamicResolutionWidthRatio;
	runtimeData.dynamicResolutionPreviousHeightRatio = dynamicResolutionHeightRatio;
	runtimeData.dynamicResolutionWidthRatio = resolutionScale.x;
	runtimeData.dynamicResolutionHeightRatio = resolutionScale.y;
	runtimeData.dynamicResolutionLock = 1;

	dynamicResolutionWidthRatio = resolutionScale.x;
	dynamicResolutionHeightRatio = resolutionScale.y;
	return false;
}

void Upscaling::PrepareFullResolutionPostProcessing(RE::BSGraphics::State* a_viewport, bool a_resetProjection)
{
	auto* viewport = a_viewport ? a_viewport : globals::game::graphicsState;
	if (!viewport)
		return;

	bool cameraDataDirty = false;
	if (a_resetProjection) {
		cameraDataDirty =
			resolutionScale.x != 1.0f ||
			resolutionScale.y != 1.0f ||
			jitter.x != 0.0f ||
			jitter.y != 0.0f ||
			viewport->projectionPosScaleX != 0.0f ||
			viewport->projectionPosScaleY != 0.0f;
		if (cameraDataDirty) {
			resolutionScale = { 1.0f, 1.0f };
			jitter = { 0.0f, 0.0f };
			viewport->projectionPosScaleX = 0.0f;
			viewport->projectionPosScaleY = 0.0f;
		}
	}

	const bool dynamicResolutionDirty = ApplyLockedFullResolutionDynamicResolutionState(viewport);
	if (cameraDataDirty && !dynamicResolutionDirty)
		UpdateCameraData();
}

void Upscaling::SetupResources()
{
	ApplyOpenCompositeUpscalingBlocker(true);
	const auto blocker = GetOpenCompositeUpscalingBlocker();
	if (blocker.active) {
		logger::warn("[Upscaling] Skipping upscaling resource setup because Open Composite has {}=true.", blocker.settingName);
		return;
	}
	if (IsRenderDocUpscalingBlocked(true)) {
		logger::warn(
			"[Upscaling] Skipping upscaling resource setup because {}.",
			GetRenderDocUpscalingBlockReason());
		return;
	}
	auto device = globals::d3d::device;
	static ID3D11Device* shaderDevice = nullptr;
	if (shaderDevice != device) {
		ClearShaderCache();
		ResetHMDMaskClearResources();
		ResetVRMenuFinalCompositeLayer();
		shaderDevice = device;
	}
	QueryPerformanceFrequency(&qpf);

	auto renderer = globals::game::renderer;
	auto& main = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN];

	D3D11_TEXTURE2D_DESC texDesc{};
	D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
	D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc = {};

	REX::W32::AsReal(main.texture)->GetDesc(&texDesc);
	REX::W32::AsReal(main.SRV)->GetDesc(&srvDesc);
	REX::W32::AsReal(main.UAV)->GetDesc(&uavDesc);

	texDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;

	texDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	srvDesc.Format = texDesc.Format;
	uavDesc.Format = texDesc.Format;

	D3D11_DEPTH_STENCIL_DESC depthStencilDesc = {};
	depthStencilDesc.DepthEnable = true;                           // Enable depth testing
	depthStencilDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;  // Write to all depth bits
	depthStencilDesc.DepthFunc = D3D11_COMPARISON_ALWAYS;          // Always pass depth test (write all depths)

	if (globals::game::isVR) {
		depthStencilDesc.StencilEnable = true;     // Enable stencil testing
		depthStencilDesc.StencilReadMask = 0xFF;   // Read all stencil bits
		depthStencilDesc.StencilWriteMask = 0xFF;  // Write to all stencil bits

		// Configure front-facing stencil operations
		depthStencilDesc.FrontFace.StencilFailOp = D3D11_STENCIL_OP_KEEP;       // Replace on stencil fail
		depthStencilDesc.FrontFace.StencilDepthFailOp = D3D11_STENCIL_OP_KEEP;  // Replace on depth fail
		depthStencilDesc.FrontFace.StencilPassOp = D3D11_STENCIL_OP_REPLACE;    // Replace on pass
		depthStencilDesc.FrontFace.StencilFunc = D3D11_COMPARISON_ALWAYS;       // Always pass stencil test

		// Configure back-facing stencil operations (same as front)
		depthStencilDesc.BackFace.StencilFailOp = depthStencilDesc.FrontFace.StencilFailOp;
		depthStencilDesc.BackFace.StencilDepthFailOp = depthStencilDesc.FrontFace.StencilDepthFailOp;
		depthStencilDesc.BackFace.StencilPassOp = depthStencilDesc.FrontFace.StencilPassOp;
		depthStencilDesc.BackFace.StencilFunc = depthStencilDesc.FrontFace.StencilFunc;
	} else {
		depthStencilDesc.StencilEnable = false;  // Disable stencil testing
	}

	DX::ThrowIfFailed(device->CreateDepthStencilState(&depthStencilDesc, upscaleDepthStencilState.put()));
	Util::SetResourceName(upscaleDepthStencilState.get(), "Upscaling::DepthUpscaleDepthStencilState");
	D3D11_DEPTH_STENCIL_DESC menuCaptureDepthDesc{};
	menuCaptureDepthDesc.DepthEnable = false;
	menuCaptureDepthDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
	menuCaptureDepthDesc.DepthFunc = D3D11_COMPARISON_ALWAYS;
	menuCaptureDepthDesc.StencilEnable = false;
	DX::ThrowIfFailed(device->CreateDepthStencilState(&menuCaptureDepthDesc, vrMenuCaptureDepthDisabledState.put()));
	Util::SetResourceName(vrMenuCaptureDepthDisabledState.get(), "Upscaling::VRMenuCaptureDepthDisabledState");

	// Create jitter offset constant buffer for depth upscaling
	delete jitterCB;
	jitterCB = new ConstantBuffer(ConstantBufferDesc<JitterCB>(), "Upscaling::JitterCB");

	// Create upscaling data constant buffer for encode textures compute shader
	delete upscalingDataCB;
	upscalingDataCB = new ConstantBuffer(ConstantBufferDesc<UpscalingDataCB>(), "Upscaling::UpscalingDataCB");
	delete cameraMotionVectorsCB;
	cameraMotionVectorsCB = new ConstantBuffer(ConstantBufferDesc<CameraMotionVectorsCB>(), "Upscaling::CameraMotionVectorsCB");
	menuCameraMVsValid = false;
	menuCameraMVsPreparedFrame = std::numeric_limits<uint32_t>::max();
	delete dynamicResolutionStretchCB;
	dynamicResolutionStretchCB = new ConstantBuffer(ConstantBufferDesc<DynamicResolutionStretchCB>(), "Upscaling::DynamicResolutionStretchCB");
	delete vrMenuLayerCompositeCB;
	vrMenuLayerCompositeCB = new ConstantBuffer(ConstantBufferDesc<VRMenuLayerCompositeCB>(), "Upscaling::VRMenuLayerCompositeCB");
	foveatedPeripheryCB = eastl::make_unique<ConstantBuffer>(ConstantBufferDesc<FoveatedPeripheryCB>(), "Upscaling::FoveatedPeripheryCB");
	// Warm the preview before save protection can prohibit shader creation.
	if (globals::game::isVR)
		EnsureFoveatedDispatchShaders(false, true, "Mask preview ", "keeping normal presentation");
	delete foveatedCenterBlendCB;
	foveatedCenterBlendCB = new ConstantBuffer(ConstantBufferDesc<FoveatedCenterBlendCB>());
	delete foveatedSpatialCompositeCB;
	foveatedSpatialCompositeCB = new ConstantBuffer(ConstantBufferDesc<FoveatedSpatialCompositeCB>());
	delete peripheryTAACB;
	peripheryTAACB = new ConstantBuffer(ConstantBufferDesc<PeripheryTAACB>());

	// Create blend state for depth upscaling
	D3D11_BLEND_DESC blendDesc = {};
	blendDesc.AlphaToCoverageEnable = false;
	blendDesc.IndependentBlendEnable = false;
	blendDesc.RenderTarget[0].BlendEnable = false;
	blendDesc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
	DX::ThrowIfFailed(device->CreateBlendState(&blendDesc, upscaleBlendState.put()));
	Util::SetResourceName(upscaleBlendState.get(), "Upscaling::DepthUpscaleBlendState");

	D3D11_BLEND_DESC menuLayerCaptureBlendDesc{};
	menuLayerCaptureBlendDesc.AlphaToCoverageEnable = false;
	menuLayerCaptureBlendDesc.IndependentBlendEnable = false;
	menuLayerCaptureBlendDesc.RenderTarget[0].BlendEnable = true;
	menuLayerCaptureBlendDesc.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
	menuLayerCaptureBlendDesc.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
	menuLayerCaptureBlendDesc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
	menuLayerCaptureBlendDesc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
	menuLayerCaptureBlendDesc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
	menuLayerCaptureBlendDesc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
	menuLayerCaptureBlendDesc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
	DX::ThrowIfFailed(device->CreateBlendState(&menuLayerCaptureBlendDesc, vrMenuLayerCaptureBlendState.put()));
	Util::SetResourceName(vrMenuLayerCaptureBlendState.get(), "Upscaling::VRMenuLayerCaptureBlendState");

	D3D11_BLEND_DESC menuCompositeBlendDesc = menuLayerCaptureBlendDesc;
	menuCompositeBlendDesc.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
	DX::ThrowIfFailed(device->CreateBlendState(&menuCompositeBlendDesc, vrMenuCompositeBlendState.put()));
	Util::SetResourceName(vrMenuCompositeBlendState.get(), "Upscaling::VRMenuCompositeBlendState");

	// Create rasterizer state for fullscreen rendering
	D3D11_RASTERIZER_DESC rasterizerDesc = {};
	rasterizerDesc.FillMode = D3D11_FILL_SOLID;
	rasterizerDesc.CullMode = D3D11_CULL_NONE;
	rasterizerDesc.FrontCounterClockwise = false;
	rasterizerDesc.DepthBias = 0;
	rasterizerDesc.DepthBiasClamp = 0.0f;
	rasterizerDesc.SlopeScaledDepthBias = 0.0f;
	rasterizerDesc.DepthClipEnable = false;
	rasterizerDesc.ScissorEnable = false;
	rasterizerDesc.MultisampleEnable = false;
	rasterizerDesc.AntialiasedLineEnable = false;
	DX::ThrowIfFailed(device->CreateRasterizerState(&rasterizerDesc, upscaleRasterizerState.put()));
	Util::SetResourceName(upscaleRasterizerState.get(), "Upscaling::DepthUpscaleRasterizerState");

	CheckResources(GetRuntimeUpscaleMethod());
	RefreshRuntimeResolutionState();
	if (IsVRMenuTransportContractPresent())
		vrMenuShaders.RequestPreparation();

	if (GetDLSSSharpenerMode() == DLSSSharpenerMode::RCAS)
		rcas.Initialize(settings.motionAdaptiveRCAS);
	else if (GetDLSSSharpenerMode() == DLSSSharpenerMode::LumaUnsharp)
		lumaSharpen.Initialize(settings.motionAdaptiveRCAS);

	if (d3d12SwapChainActive)
		dx12SwapChain.CreateSharedResources();
}

void Upscaling::SetupRenderTargetResources()
{
	SetupResources();
}

void Upscaling::Reset()
{
	(void)ResolveNeuralCombatPause();
	NeuralRendering::Renderer::Instance().ServiceBackendMaintenance(settings.neuralRenderingEnabled);
	ServiceNeuralRenderingPrewarm();
	if (!globals::game::isVR)
		return;

	ServiceVRMenuShaders();

	// Watchdog deadlines are measured in seconds; the end-of-frame boundary
	// observes all mutation progress without polling on every dirty-state draw.
	ServiceVRRenderScalePreMutationNativeFallbackWatchdog("end of frame");
	ServiceVRRenderScalePostMutationWatchdog("end of frame");
}

void Upscaling::ClearShaderCache()
{
	vrMenuShaders.Clear();
	ClearUpscalingShaderCache();
}

void Upscaling::ClearShaderCacheScoped()
{
	if (globals::game::isVR && globals::state && globals::shaderCache)
		vrMenuShaders.PreserveOrClear(Util::CaptureShaderCompileContext());
	ClearUpscalingShaderCache();
}

void Upscaling::ClearUpscalingShaderCache()
{
	for (int i = 0; i < 5; ++i) {
		encodeTexturesCS[i].Reset();
	}
	encodeTexturesCSDepthOutput.Reset();

	depthRefractionUpscalePS.Reset();
	underwaterMaskUpscalePS.Reset();
	underwaterMaskUpscaleDynamicDepthNoStencilPS.Reset();
	underwaterMaskUpscaleRawDepthNoStencilPS.Reset();
	cameraMotionVectorsPS.Reset();
	upscaleVS.Reset();
	foveatedPeripheryCS.Reset();
	foveatedCenterBlendCS.Reset();
	foveatedCenterBlendUnormCS.Reset();
	foveatedSpatialCompositeCS.Reset();
	peripheryTAACS.Reset();
	submitStageStretchCS.Reset();
	vrDesktopMirrorBlitPS.Reset();
	vrDesktopMirrorBlitRTV = nullptr;  // com_ptr automatically releases
	vrDesktopMirrorBlitTarget = nullptr;
	vrClearHMDMaskCS.Reset();
#ifdef DEVBENCH_BRIDGE_ENABLED
	ResetVRLoadPresentationHAMProbeShaderResources();
#endif
	copyDepthToSharedBufferPS.Reset();
	copyRawDepthRegionCS = nullptr;
	copyRawDepthRegionCB = nullptr;
	copyRawDepthRegionSourceSRV = nullptr;
	rcas.ClearShaderCache();
	lumaSharpen.ClearShaderCache();
	NeuralRendering::Renderer::Instance().ResetShaderCache();
}

void Upscaling::PrepareFrameGenerationInputs()
{
	InvalidateFrameGenerationInputs();
	if (ShouldPrepareFrameGeneration())
		frameGenerationPrepared.store(CopySharedD3D12Resources(), std::memory_order_release);
}

bool Upscaling::CopySharedD3D12Resources()
{
	CS_GPU_PASS("Upscaling::CopySharedD3D12Resources");

	auto renderer = globals::game::renderer;
	auto context = globals::d3d::context;
	if (!renderer || !context || !globals::state ||
		!dx12SwapChain.motionVectorBufferShared12 || !dx12SwapChain.depthBufferShared12 ||
		!dx12SwapChain.motionVectorBufferShared12->resource11 || !dx12SwapChain.depthBufferShared12->rtv ||
		!upscaleRasterizerState || !upscaleBlendState)
		return false;

	auto& motionVector = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMOTION_VECTOR];
	auto& depth = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
	if (!motionVector.texture || !depth.depthSRV)
		return false;

	auto* vertexShader = GetUpscaleVS();
	auto* pixelShader = copyDepthToSharedBufferPS.Get(
		L"Data\\Shaders\\Upscaling\\CopyDepthToSharedBufferPS.hlsl",
		{ { "PSHADER", "" } }, "ps_5_0", "main",
		"Upscaling::CopyDepthToSharedBufferPS");
	if (!vertexShader || !pixelShader)
		return false;

	context->CopyResource(dx12SwapChain.motionVectorBufferShared12->resource11.get(), REX::W32::AsReal(motionVector.texture));

	{
		// Set up viewport for fullscreen rendering
		auto screenSize = globals::state->screenSize;

		D3D11_VIEWPORT viewport = {};
		viewport.TopLeftX = 0.0f;
		viewport.TopLeftY = 0.0f;
		viewport.Width = screenSize.x;
		viewport.Height = screenSize.y;
		viewport.MinDepth = 0.0f;
		viewport.MaxDepth = 1.0f;
		context->RSSetViewports(1, &viewport);

		// Set up Input Assembler for fullscreen triangle
		context->IASetInputLayout(nullptr);
		context->IASetVertexBuffers(0, 0, nullptr, nullptr, nullptr);
		context->IASetIndexBuffer(nullptr, DXGI_FORMAT_UNKNOWN, 0);
		context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

		// Set up vertex shader
		context->VSSetShader(vertexShader, nullptr, 0);

		// Set up rasterizer and blend states
		context->RSSetState(upscaleRasterizerState.get());
		context->OMSetBlendState(upscaleBlendState.get(), nullptr, 0xffffffff);

		// Set up pixel shader resources
		ID3D11ShaderResourceView* views[1] = { REX::W32::AsReal(depth.depthSRV) };
		context->PSSetShaderResources(0, ARRAYSIZE(views), views);

		// Set render target view for pixel shader output
		ID3D11RenderTargetView* rtvs[1] = { dx12SwapChain.depthBufferShared12->rtv.get() };
		context->OMSetRenderTargets(ARRAYSIZE(rtvs), rtvs, nullptr);

		context->PSSetShader(pixelShader, nullptr, 0);

		{
			CS_GPU_PASS("Upscaling::CopyDepthD3D12");
			context->Draw(3, 0);
		}
	}

	// Clean up
	ID3D11ShaderResourceView* views[1] = { nullptr };
	context->PSSetShaderResources(0, ARRAYSIZE(views), views);

	context->OMSetRenderTargets(0, nullptr, nullptr);
	context->PSSetShader(nullptr, nullptr, 0);
	context->VSSetShader(nullptr, nullptr, 0);
	return true;
}

void UpdateCameraData()
{
	using func_t = void (*)(RE::BSGraphics::Renderer*, std::uint32_t);
	static REL::Relocation<func_t> func{ RELOCATION_ID(75472, 77258) };
	// Match the engine render path so optional camera updates use deterministic flags.
	constexpr std::uint32_t kEngineRenderCameraFlags = 0;
	func(globals::game::renderer, kEngineRenderCameraFlags);
}

void Upscaling::PostDisplay()
{
	auto viewport = globals::game::graphicsState;

	const bool projectionChanged =
		viewport->projectionPosScaleX != projectionPosScaleX ||
		viewport->projectionPosScaleY != projectionPosScaleY;
	viewport->projectionPosScaleX = projectionPosScaleX;
	viewport->projectionPosScaleY = projectionPosScaleY;

	// Flat rendering can re-latch reduced scene ratios after post-processing for
	// the next frame. Restore only the engine's interface-facing state here, while
	// retaining the internal reduced-resolution contract for ConfigureUpscaling().
	if (!globals::game::isVR) {
		auto& runtimeData = viewport->GetRuntimeData();
		const bool interfaceStateChanged =
			projectionChanged ||
			runtimeData.dynamicResolutionPreviousWidthRatio != 1.0f ||
			runtimeData.dynamicResolutionPreviousHeightRatio != 1.0f ||
			runtimeData.dynamicResolutionWidthRatio != 1.0f ||
			runtimeData.dynamicResolutionHeightRatio != 1.0f ||
			runtimeData.dynamicResolutionLock != 1;
		runtimeData.dynamicResolutionPreviousWidthRatio = 1.0f;
		runtimeData.dynamicResolutionPreviousHeightRatio = 1.0f;
		runtimeData.dynamicResolutionWidthRatio = 1.0f;
		runtimeData.dynamicResolutionHeightRatio = 1.0f;
		runtimeData.dynamicResolutionLock = 1;

		if (interfaceStateChanged) {
			globals::game::renderer->UpdateViewPort(0, 0, 1);
			UpdateCameraData();
		}
	}

	const bool vrNativeVendorDirectMenu =
		IsVRNativeVendorDirectMenuPresentationContextActive(*this, globals::state);
	const bool vrRenderScaleMenu =
		IsVRRenderScaleTransitionSafetyRelevant(*this) &&
		(IsVRMenuPresentationContextActive() || IsVRActivationPromptContextActive());
	const bool vrVendorMethod =
		globals::game::isVR &&
		IsVendorUpscalingMethod(GetRuntimeUpscaleMethod());
	if (vrVendorMethod && vrRenderScaleMenu) {
		PrepareFullResolutionPostProcessing(viewport, true);
	} else if (vrVendorMethod && vrNativeVendorDirectMenu) {
		// The CSX interface must draw against the full native target, but this is
		// only a temporary engine viewport state. Retain resolutionScale/jitter
		// as the persistent vendor contract; resetting them here makes the
		// runtime plan alternate Native <-> VendorDynamicResolution while the
		// menu is open and submits the reduced scene as an inset.
		PrepareFullResolutionPostProcessing(viewport, false);
	}

	RefreshVRMenuBridgeTraceState(globals::state);

	if (d3d12SwapChainActive)
		SetUIBuffer();

	globals::state->UpdateSharedData(false, false);
}

void Upscaling::TimerSleepQPC(int64_t targetQPC, int64_t frequency)
{
	if (frequency <= 0)
		return;
	static thread_local winrt::handle timer{ [] {
		auto handle = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
		return handle ? handle : CreateWaitableTimerW(nullptr, FALSE, nullptr);
	}() };
	LARGE_INTEGER currentQPC;
	QueryPerformanceCounter(&currentQPC);
	const int64_t duration = targetQPC - currentQPC.QuadPart;
	if (duration <= 0)
		return;
	const int64_t spinTicks = frequency / 500 + duration / 6;
	while (targetQPC - currentQPC.QuadPart > spinTicks) {
		const auto sleepTicks = targetQPC - currentQPC.QuadPart - spinTicks;
		LARGE_INTEGER due;
		due.QuadPart = -static_cast<int64_t>(static_cast<double>(sleepTicks) * 10000000.0 / frequency);
		if (timer && due.QuadPart < 0 && SetWaitableTimerEx(timer.get(), &due, 0, nullptr, nullptr, nullptr, 0)) {
			if (WaitForSingleObject(timer.get(), 100) == WAIT_FAILED)
				Sleep(1);
		} else {
			Sleep(1);
		}
		QueryPerformanceCounter(&currentQPC);
	}
	while (currentQPC.QuadPart < targetQPC) {
		YieldProcessor();
		QueryPerformanceCounter(&currentQPC);
	}
}

void Upscaling::FrameLimiter()
{
	if (!d3d12SwapChainActive || !settings.frameLimitMode) {
		frameLimitDeadline = 0;
		frameLimitInterval = 0;
	}
	if (d3d12SwapChainActive) {
		// Use frame latency waitable object if available for better frame pacing
		HANDLE waitableObject = GetFrameLatencyWaitableObject();

		// A lost presentation signal must not block the render thread indefinitely.
		static constexpr DWORD kFrameLatencyWaitTimeoutMs = 1000;
		DWORD waitResult = WAIT_FAILED;
		DWORD waitError = ERROR_INVALID_HANDLE;
		if (waitableObject && waitableObject != INVALID_HANDLE_VALUE) {
			waitResult = WaitForSingleObject(waitableObject, kFrameLatencyWaitTimeoutMs);
			waitError = waitResult == WAIT_FAILED ? GetLastError() : ERROR_SUCCESS;
		}
		static std::atomic_bool waitFailureLogged{ false };
		if (waitResult != WAIT_OBJECT_0 && !waitFailureLogged.exchange(true, std::memory_order_relaxed)) {
			logger::warn("[Frame Generation] Frame latency wait {} (limit {} ms, result {}, error {}); continuing frame pacing",
				waitResult == WAIT_TIMEOUT ? "timed out" : "failed", kFrameLatencyWaitTimeoutMs, waitResult, waitError);
		}

		if (settings.frameLimitMode) {
			static constexpr double kFrameGenerationRateScale = 0.5;
			const double frameRateScale = ShouldUseFrameGenerationThisFrame() ? kFrameGenerationRateScale : 1.0;
			const double interval = static_cast<double>(qpf.QuadPart) / (refreshRate * frameRateScale);
			if (qpf.QuadPart <= 0 || !std::isfinite(interval) || interval < 1.0 || interval > qpf.QuadPart) {
				frameLimitDeadline = 0;
				frameLimitInterval = 0;
				return;
			}
			const auto targetFrameTicks = static_cast<int64_t>(interval);
			LARGE_INTEGER timeNow;
			QueryPerformanceCounter(&timeNow);
			if (frameLimitDeadline == 0)
				frameLimitDeadline = timeNow.QuadPart + targetFrameTicks;
			else
				frameLimitDeadline += targetFrameTicks - frameLimitInterval;
			frameLimitInterval = targetFrameTicks;
			if (timeNow.QuadPart < frameLimitDeadline)
				TimerSleepQPC(frameLimitDeadline, qpf.QuadPart);
			QueryPerformanceCounter(&timeNow);
			// Keep cadence across small overshoots; rebase after a full missed interval.
			frameLimitDeadline = timeNow.QuadPart < frameLimitDeadline + targetFrameTicks ?
			                         frameLimitDeadline + targetFrameTicks :
			                         timeNow.QuadPart + targetFrameTicks;
		}
	}
}

/*
* Copyright (c) 2022-2023 NVIDIA CORPORATION. All rights reserved
*
* Permission is hereby granted, free of charge, to any person obtaining a copy
* of this software and associated documentation files (the "Software"), to deal
* in the Software without restriction, including without limitation the rights
* to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
* copies of the Software, and to permit persons to whom the Software is
* furnished to do so, subject to the following conditions:
*
* The above copyright notice and this permission notice shall be included in all
* copies or substantial portions of the Software.
*
* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
* IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
* FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
* AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
* LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
* OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
* SOFTWARE.
*/

double Upscaling::GetRefreshRate(HWND a_window)
{
	HMONITOR monitor = MonitorFromWindow(a_window, MONITOR_DEFAULTTONEAREST);
	MONITORINFOEXW info;
	info.cbSize = sizeof(info);
	if (GetMonitorInfoW(monitor, &info) != 0) {
		// using the CCD get the associated path and display configuration
		UINT32 requiredPaths, requiredModes;
		if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &requiredPaths, &requiredModes) == ERROR_SUCCESS) {
			std::vector<DISPLAYCONFIG_PATH_INFO> paths(requiredPaths);
			std::vector<DISPLAYCONFIG_MODE_INFO> modes2(requiredModes);
			if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &requiredPaths, paths.data(), &requiredModes, modes2.data(), nullptr) == ERROR_SUCCESS) {
				// iterate through all the paths until find the exact source to match
				for (auto& p : paths) {
					DISPLAYCONFIG_SOURCE_DEVICE_NAME sourceName;
					sourceName.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
					sourceName.header.size = sizeof(sourceName);
					sourceName.header.adapterId = p.sourceInfo.adapterId;
					sourceName.header.id = p.sourceInfo.id;
					if (DisplayConfigGetDeviceInfo(&sourceName.header) == ERROR_SUCCESS && wcscmp(info.szDevice, sourceName.viewGdiDeviceName) == 0) {
						// find the matched device which is associated with current device
						// there may be the possibility that display may be duplicated and windows may be one of them in such scenario
						// there may be two callback because source is same target will be different
						// as window is on both the display so either selecting either one is ok
						// get the refresh rate
						UINT numerator = p.targetInfo.refreshRate.Numerator;
						UINT denominator = p.targetInfo.refreshRate.Denominator;
						return (double)numerator / (double)denominator;
					}
				}
			}
		}
	}
	logger::error("Failed to retrieve refresh rate from swap chain");
	return 60;
}

bool Upscaling::IsFrameGenerationActive() const
{
	return IsFrameGenerationDx12PathActive() &&
	       settings.frameGenerationMode &&
	       fidelityFX.isFrameGenActive &&
	       !streamline.IsFrameGenerationQuarantinedByReflex();
}

bool Upscaling::IsFrameGenerationDx12PathActive() const
{
	// Frame generation in this implementation runs via the DX12 swap-chain proxy path.
	return d3d12SwapChainActive && !globals::game::isVR;
}

bool Upscaling::ShouldPrepareFrameGeneration() const
{
	if (!IsFrameGenerationDx12PathActive() || !settings.frameGenerationMode ||
		!fidelityFX.IsFrameGenerationRuntimeReady() || streamline.IsFrameGenerationQuarantinedByReflex())
		return false;
	if (settings.frameGenerationAllowInMenus)
		return true;

	auto* ui = globals::game::ui;
	auto* state = globals::state;
	const bool pausedMenuOpen = ui && ui->GameIsPaused();
	const bool mainOrLoadingMenuOpen = state && state->IsMainOrLoadingMenuOpen(ui);
	return !pausedMenuOpen && !mainOrLoadingMenuOpen &&
	       !(IsCommunityShadersMenuOpen() && !globals::menu->IsPreviewFlying());
}

bool Upscaling::ShouldUseFrameGenerationThisFrame() const
{
	// Menu transitions must not enable generation without this frame's inputs.
	return frameGenerationPrepared.load(std::memory_order_acquire) &&
	       IsFrameGenerationDx12PathActive() &&
	       settings.frameGenerationMode &&
	       fidelityFX.IsFrameGenerationRuntimeReady() &&
	       !streamline.IsFrameGenerationQuarantinedByReflex();
}

void Upscaling::InvalidateFrameGenerationInputs() noexcept
{
	frameGenerationPrepared.store(false, std::memory_order_release);
}

bool Upscaling::IsUpscalingActive() const
{
	auto method = GetRuntimeUpscaleMethod();

	// Only consider vendor upscalers (FSR/DLSS) as "active" when the
	// selected method actually produces a downscale. If the renderer is
	// currently running at 1:1 (no downscale), treat upscaling as inactive.
	if (!IsVendorUpscalingMethod(method)) {
		return false;
	}

	return resolutionScale.x < kDynamicResolutionUpscalingScaleThreshold ||
	       resolutionScale.y < kDynamicResolutionUpscalingScaleThreshold;
}

bool Upscaling::IsSubmitStageUpscalingActive() const
{
	if (IsSubmitStageDeviceLost()) {
		return false;
	}

	const bool submitStageSceneActive = IsPerfModePresentationActive();

	const bool menuBlocksSubmitStage = !globals::game::isVR && IsGameMenuContextActive();
	return submitStageSceneActive && !menuBlocksSubmitStage;
}

bool Upscaling::IsPerfModeRenderTargetRecreateInProgress() const
{
	return perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire);
}

bool Upscaling::IsSubmitStageDeviceLost() const
{
	return submitStageDeviceLost.load(std::memory_order_acquire);
}

void Upscaling::MarkSubmitStageDeviceLost(HRESULT a_result, const char* a_context)
{
	const HRESULT deviceReason = GetD3DDeviceRemovedReason();
	const bool deviceReportedLoss = IsD3DDeviceRemovedReason(deviceReason);
	const HRESULT loggedResult = deviceReportedLoss ? deviceReason : a_result;
	if (!deviceReportedLoss && !IsD3DDeviceRemovedResult(a_result))
		return;

#ifdef DEVBENCH_BRIDGE_ENABLED
	CSX::Diagnostics::GpuCrash::ReportFailure(loggedResult,
		a_context && *a_context ? a_context : "submit-stage device loss");
#endif
	if (globals::game::isVR && deviceReportedLoss)
		TerminateVRSubmitStageDeviceLoss(a_result, deviceReason, a_context);

	VRVendorRelatchPolicy::InvalidateStartupNativeFallbackRetry(
		vrStartupRenderScaleNativeFallbackState);
	const bool alreadyMarked = submitStageDeviceLost.exchange(true, std::memory_order_acq_rel);
	RecordVRRenderScaleTransitionFailure(VRRenderScaleFailureKind::DeviceLost);
	// Claim the current serialization owner under its mutex. Sampling the owner
	// first would let a creator publish 0 -> nonzero between the check and claim.
	SignalVRRenderScaleTerminalFailure(
		loggedResult,
		deviceReason,
		0,
		"confirmed D3D11 device loss",
		a_context,
		true);
	vrNativeRestorePresentationGuardEpoch.store(
		0,
		std::memory_order_release);
	ClearVRNativeRestorePresentationWatchdog();
	ResetVRPostLoadCompositorHold();
	InvalidateFrameScopedUpscalingState();
	submitStagePreparedFrame = std::numeric_limits<uint32_t>::max();
	submitStagePreparedGeneration = 0;
	submitStagePreparedFramePresentationOnly = false;
	submitStagePreparedFrameFoveatedRegionEncode = false;
	submitStagePreparedEyeMask = 0;
	submitStagePreparedInputProof = {};
	submitStageCurrentEyePreparedInputs = {};
	submitStageCurrentEyeSourceOwners = {};
	submitStagePreparedColorSourceOwner = nullptr;
	submitStagePreparedDepthSourceOwner = nullptr;
	submitStagePreparedMotionVectorSourceOwner = nullptr;
	submitStageVendorAdmissionCycle = 0;
	submitStageVendorAdmissionGeneration = 0;
	submitStageVendorAdmissionMethod = static_cast<uint32_t>(UpscaleMethod::kNONE);
	submitStageVendorAdmissionPresentationOnly = true;
	submitStageVendorAdmissionExactProviderReady = false;
	submitStageVendorAdmissionAuthoritativeDLSSProfile = false;
	submitStageVendorAdmissionDLSSQualityMode = 0;
	submitStageVendorAdmissionDLSSPreset = kDLSSPresetK;
	submitStageVendorAdmissionFrame = std::numeric_limits<uint32_t>::max();
	submitStageVendorAdmissionEyeMask = 0;
	submitStageHotPresentationContract = {};
	submitStageVendorOutputFrame = std::numeric_limits<uint32_t>::max();
	submitStageVendorOutputGeneration = 0;
	submitStageVendorOutputCompositorCycle = 0;
	submitStageVendorOutputPairProducerToken = 0;
	submitStageVendorOutputSourceWorldFrame =
		std::numeric_limits<uint32_t>::max();
	submitStageVendorOutputSourceTexture = nullptr;
	submitStageVendorOutputSourceOwner = nullptr;
	submitStageVendorEyeState = {};
	submitStageFoveatedCenterState = {};
	submitStageRuntimeFSRStereoState = {};
	if (!submitStageNeuralStereoState.IsCycleLatched())
		submitStageNeuralStereoState = {};
	submitStageForceFullEyeVendorFallback = false;
	ClearSubmitStageVendorResumeCooldown();
	ClearSubmitStageBoundsFallbackWatchdog();
	ClearSubmitStageFoveatedVendorRetryBackoff();
	submitStageMirrorFrame = std::numeric_limits<uint32_t>::max();
	submitStageMirrorEyeReady = {};
	submitStageMirrorSourceTexture = nullptr;
	submitStageFoveatedPeripheryTAAFrame = std::numeric_limits<uint32_t>::max();
	submitStageFoveatedPeripheryTAAEyeReady = {};
	ResetVRMenuFinalCompositeLayer();
	ClearVendorRuntimeResourcesDirty(UpscaleMethod::kDLSS, true);
	ClearVendorRuntimeResourcesDirty(UpscaleMethod::kFSR, true);
	{
		const std::scoped_lock queueLock(
			perfModeRenderTargetRecreateQueueMutex);
		pendingPerfModeRenderTargetRecreate.store(false, std::memory_order_release);
		pendingPerfModeRenderTargetRecreateForcePhysical.store(false, std::memory_order_release);
		pendingPerfModeRenderTargetRecreateFrame.store(0, std::memory_order_release);
		pendingPerfModeRenderTargetRecreateDelayFrames.store(0, std::memory_order_release);
		pendingPerfModeRenderTargetRecreateNativeRestoreRetirementSerial.store(
			0,
			std::memory_order_release);
		pendingPerfModeRenderTargetRecreatePostLoadSettle.store(false, std::memory_order_release);
		pendingPerfModeRenderTargetRecreateOrigin.store(static_cast<uint32_t>(VRUpscalingTransitionOrigin::CSMenu), std::memory_order_release);
		pendingPerfModeRenderTargetRecreateEpoch.store(0, std::memory_order_release);
		pendingPerfModeRenderTargetRecreateRecoveryEpoch.store(0, std::memory_order_release);
		pendingVRRenderScaleContractGeneration.store(0, std::memory_order_release);
		pendingVRRenderScaleRecoverySnapshot = {};
	}
	ClearVRRenderScalePreMutationNativeFallback();
	vrRenderScaleProviderNeutralNativeRecoveryEpoch.store(
		0,
		std::memory_order_release);
	postLoadRuntimeResetPending.store(false, std::memory_order_release);
	ClearVRVendorWorkGates("submit-stage device loss");
	pendingPostLoadRuntimeResetEpoch.store(0, std::memory_order_release);
	vrRenderScaleResourceTrackingSyncPending.store(false, std::memory_order_release);
	vrRenderScaleMemoryLastSampleFrame = 0;
	vrRenderScaleMemorySnapshotValid.store(false, std::memory_order_release);
	ClearAllVRLowPeakNativeRestoreProgress();
	ClearVRRenderScaleInfoTransition();
	ClearPendingVRUpscalingTransition();
	streamline.ResetDLSSIdleFences();
	streamline.InvalidateDLSSOptionsCache();
	streamline.ResetFrameTracking();
	RequestHistoryReset();

	if (!alreadyMarked) {
		logger::error(
			"[Upscaling] Submit-stage D3D device removal detected during {}; disabling submit-stage upscaling for this device. result=0x{:08X} deviceReason=0x{:08X}",
			a_context && *a_context ? a_context : "submit-stage work",
			static_cast<uint32_t>(loggedResult),
			static_cast<uint32_t>(deviceReason));
	}
}

bool Upscaling::MarkSubmitStageDeviceLostIfNeeded(const std::exception& a_exception, const char* a_context)
{
	// An exception can originate from the optional D3D12 runtime provider. Do
	// not poison Skyrim's D3D11 submit-stage state from that HRESULT alone;
	// require the primary device to report removal itself.
	(void)a_exception;
	return MarkSubmitStageDeviceLostIfDeviceRemoved(a_context);
}

bool Upscaling::MarkSubmitStageDeviceLostIfDeviceRemoved(const char* a_context)
{
	const HRESULT deviceReason = GetD3DDeviceRemovedReason();
	if (!IsD3DDeviceRemovedReason(deviceReason))
		return false;

	MarkSubmitStageDeviceLost(deviceReason, a_context);
	return true;
}

void Upscaling::RequestHistoryReset() noexcept
{
	historyResetRequested = true;
	if (IsNeuralRenderingEnabled())
		NeuralRendering::CharacterRendering::Instance().Invalidate(globals::state ?
																	   globals::state->frameCount :
																	   std::numeric_limits<uint32_t>::max());
	if (auto* state = globals::state; state && historyResetLatchedFrame == state->frameCount)
		historyResetThisFrame = true;
}

uint32_t Upscaling::GetEffectiveUpscalingQualityMode() const
{
	return GetPendingVRRenderScaleDesiredProfile().qualityMode;
}

uint32_t Upscaling::GetEffectiveDLSSQualityMode() const
{
	return GetEffectiveUpscalingQualityMode();
}

uint32_t Upscaling::GetEffectiveDLSSPreset() const
{
	return GetPendingVRRenderScaleDesiredProfile().dlssPreset;
}

void Upscaling::FillMenuCameraMotionVectors()
{
	menuCameraMVsValid = false;

	auto renderer = globals::game::renderer;
	auto context = globals::d3d::context;
	if (!renderer || !context || !cameraMotionVectorsCB)
		return;

	auto& motionVector = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMOTION_VECTOR];
	auto& depth = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];

	auto* pixelShader = GetCameraMotionVectorsPS();
	auto* vertexShader = GetUpscaleVS();
	if (!pixelShader || !vertexShader || !motionVector.RTV || !motionVector.texture || !depth.depthSRV)
		return;

	CS_GPU_PASS("Upscaling::MenuCameraMotionVectors");

	CameraMotionVectorsCB cbData{};
	const uint32_t numEyes = globals::game::isVR ? 2u : 1u;
	for (uint32_t eyeIndex = 0; eyeIndex < numEyes; ++eyeIndex) {
		// Inversion is convention-safe on the raw cb12 bytes; composition with the previous
		// view-proj stays in the shader so the mul() convention matches FrameBuffer usage.
		cbData.curViewProjUnjitteredInverse[eyeIndex] =
			globals::game::frameBufferCached.GetCameraViewProjUnjittered(eyeIndex).Invert();
		cbData.prevViewProjUnjittered[eyeIndex] =
			globals::game::frameBufferCached.GetCameraPreviousViewProjUnjittered(eyeIndex);
	}
	cameraMotionVectorsCB->Update(cbData);

	Util::FullscreenPassState<1, 1, false> restore(context);

	context->IASetInputLayout(nullptr);
	ID3D11Buffer* nullVertexBuffer = nullptr;
	UINT nullVertexStride = 0;
	UINT nullVertexOffset = 0;
	context->IASetVertexBuffers(0, 1, &nullVertexBuffer, &nullVertexStride, &nullVertexOffset);
	context->IASetIndexBuffer(nullptr, DXGI_FORMAT_UNKNOWN, 0);
	context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

	context->VSSetShader(vertexShader, nullptr, 0);
	context->PSSetShader(pixelShader, nullptr, 0);
	context->GSSetShader(nullptr, nullptr, 0);
	context->HSSetShader(nullptr, nullptr, 0);
	context->DSSetShader(nullptr, nullptr, 0);

	context->OMSetRenderTargets(0, nullptr, nullptr);

	ID3D11ShaderResourceView* srvs[] = { REX::W32::AsReal(depth.depthSRV) };
	context->PSSetShaderResources(0, 1, srvs);

	// b1 is restored by the local state scope above.
	auto* constantBuffer = cameraMotionVectorsCB->CB();
	context->PSSetConstantBuffers(1, 1, &constantBuffer);

	context->OMSetBlendState(nullptr, nullptr, 0xffffffff);
	context->OMSetDepthStencilState(nullptr, 0);
	context->RSSetState(nullptr);

	D3D11_TEXTURE2D_DESC motionVectorDesc{};
	static_cast<ID3D11Texture2D*>(REX::W32::AsReal(motionVector.texture))->GetDesc(&motionVectorDesc);
	D3D11_VIEWPORT viewport{};
	viewport.Width = static_cast<float>(motionVectorDesc.Width);
	viewport.Height = static_cast<float>(motionVectorDesc.Height);
	viewport.MaxDepth = 1.0f;
	context->RSSetViewports(1, &viewport);

	ID3D11RenderTargetView* rtv = REX::W32::AsReal(motionVector.RTV);
	context->OMSetRenderTargets(1, &rtv, nullptr);
	context->Draw(3, 0);

	menuCameraMVsValid = true;
}

void Upscaling::PrepareMenuCameraMotionVectors()
{
	auto state = globals::state;
	if (!state) {
		menuCameraMVsValid = false;
		menuCameraMVsPreparedFrame = std::numeric_limits<uint32_t>::max();
		return;
	}

	const uint32_t frame = state->frameCount;
	if (menuCameraMVsPreparedFrame == frame)
		return;

	menuCameraMVsPreparedFrame = frame;
	menuCameraMVsValid = false;

	// Camera-only motion vectors are valid for a flat menu backdrop, but not when
	// a real scene rendered behind the menu (such as the VR Playroom). Preserve
	// that scene's motion vectors so head movement is not reconstructed as a
	// frozen, head-locked background.
	if (!IsMainMenuContextActive() ||
		IsLoadingMenuContextActive() ||
		state->lastWorldRenderFrame == frame)
		return;

	FillMenuCameraMotionVectors();
}

bool Upscaling::ShouldResetHistoryThisFrame() const
{
	if (const auto* snapshot = GetSubmitTemporalSnapshotForDispatch())
		return VRSubmitTemporalSnapshot::ResolveHistoryReset(snapshot->scalars.historyReset, historyResetThisFrame, historyResetRequested);
	return historyResetThisFrame;
}

void Upscaling::LatchHistoryResetForCurrentFrame()
{
	const uint32_t frame = globals::state ? globals::state->frameCount : 0;
	if (historyResetLatchedFrame == frame)
		return;

	historyResetLatchedFrame = frame;
	historyResetThisFrame = historyResetRequested;
	historyResetRequested = false;
}

void Upscaling::UpdateHistoryResetState(UpscaleMethod a_upscaleMethod)
{
	auto state = globals::state;
	if (!state)
		return;

	PrepareMenuCameraMotionVectors();

	const bool inWorld = state->inWorld;
	const bool inMapMenu = globals::game::ui ? globals::game::ui->IsMenuOpen(RE::MapMenu::MENU_NAME) : false;
	const bool mainMenuOpen = IsMainMenuContextActive();
	const bool loadingMenuOpen = IsLoadingMenuContextActive();
	const float2 screenSize = state->screenSize;
	EnsureRuntimeResolutionStateCurrent();
	float2 engineRenderSize = runtimeResolutionPlan.engineRenderSize;
	float2 finalOutputSize = runtimeResolutionPlan.finalOutputSize;
	if (engineRenderSize.x <= 0.0f || engineRenderSize.y <= 0.0f)
		engineRenderSize = Util::ConvertToDynamic(screenSize);
	if (finalOutputSize.x <= 0.0f || finalOutputSize.y <= 0.0f)
		finalOutputSize = screenSize;
	const auto resolutionOwner = runtimeResolutionPlan.owner;
	const bool foveatedDispatchEnabled = IsFoveatedVendorDispatchEnabled(a_upscaleMethod);
	const bool peripheryTAAEnabled = IsPeripheryTAAEnabled(a_upscaleMethod);
	const bool peripheryTAAPathActive = IsPeripheryTAAPathActive(a_upscaleMethod);
	const bool foveatedMaskVisualization =
		settings.foveatedPeripheryMaskVisualization;
	const bool fsrRuntimePathActive = IsFSRRuntimePathActive(a_upscaleMethod);
	const bool fsrRuntimeFsr4Active = IsFSRRuntimeFsr4PathActive(a_upscaleMethod);
	const uint32_t qualityMode = GetRuntimeQualityMode();
	const auto foveatedProfile = GetFoveatedMaskProfileParams(settings, peripheryTAAEnabled);
	const float foveatedCenterScale = foveatedProfile.centerScale;
	const float foveatedCenterHorizontalScale = foveatedProfile.centerHorizontalScale;
	const float foveatedCenterBlendFeather = GetNormalFoveatedBlendFeather(
		settings,
		peripheryTAAPathActive);
	const float neuralBlendFeather =
		ClampFoveatedBlendFeather(settings.neuralRenderingBlendFeather);
	const bool finalLdrNeuralLayout =
		foveatedDispatchEnabled && a_upscaleMethod == UpscaleMethod::kDLSS &&
		UsesFinalLdrNeuralBlend(settings);
	const float foveatedBlendFalloff = GetFoveatedBlendFalloff();
	const float peripheryTAACenterBlendFeather = GetNormalFoveatedBlendFeather(settings, true);
	const float peripheryTAAOuterScale = ClampPeripheryTAAOuterScaleForCenter(
		settings.periphery_taa_outer_scale,
		foveatedCenterScale);
	const auto foveatedCenterOffsets = GetResolvedFoveatedMaskCenterOffsets(peripheryTAAEnabled);

	auto cameraCutDetected = []() {
		constexpr float kCameraCutDistanceThreshold = 2500.0f;  // ~35m teleport/cut in Skyrim units
		const float cutDistanceSq = kCameraCutDistanceThreshold * kCameraCutDistanceThreshold;

		auto exceededThreshold = [&](uint32_t eyeIndex) {
			const auto& currentPos = globals::game::frameBufferCached.GetCameraPosAdjust(eyeIndex);
			const auto& previousPos = globals::game::frameBufferCached.GetCameraPreviousPosAdjust(eyeIndex);
			const float dx = currentPos.x - previousPos.x;
			const float dy = currentPos.y - previousPos.y;
			const float dz = currentPos.z - previousPos.z;
			return (dx * dx + dy * dy + dz * dz) > cutDistanceSq;
		};

		if (globals::game::isVR)
			return exceededThreshold(0) || exceededThreshold(1);
		return exceededThreshold(0);
	};

	bool shouldReset = false;
	if (!historyResetTrackingInitialized) {
		shouldReset = true;
		historyResetTrackingInitialized = true;
	} else {
		const bool screenSizeChanged =
			std::abs(screenSize.x - previousHistoryScreenSize.x) > 0.5f ||
			std::abs(screenSize.y - previousHistoryScreenSize.y) > 0.5f;
		const bool scaleChanged =
			std::abs(resolutionScale.x - previousHistoryResolutionScale.x) > 1e-4f ||
			std::abs(resolutionScale.y - previousHistoryResolutionScale.y) > 1e-4f;
		const bool engineRenderSizeChanged =
			std::abs(engineRenderSize.x - previousHistoryEngineRenderSize.x) > 0.5f ||
			std::abs(engineRenderSize.y - previousHistoryEngineRenderSize.y) > 0.5f;
		const bool finalOutputSizeChanged =
			std::abs(finalOutputSize.x - previousHistoryFinalOutputSize.x) > 0.5f ||
			std::abs(finalOutputSize.y - previousHistoryFinalOutputSize.y) > 0.5f;
		const bool resolutionOwnerChanged = resolutionOwner != previousHistoryResolutionOwner;
		const bool qualityModeChanged = qualityMode != previousHistoryQualityMode;
		const bool worldStateChanged =
			inWorld != previousHistoryInWorld ||
			inMapMenu != previousHistoryInMapMenu;
		const bool methodChanged = a_upscaleMethod != previousHistoryUpscaleMethod;
		const bool fsrRuntimePathChanged = fsrRuntimePathActive != previousHistoryFSRRuntimePathActive;
		const bool fsrRuntimeVersionChanged =
			(fsrRuntimePathActive || previousHistoryFSRRuntimePathActive) &&
			fsrRuntimeFsr4Active != previousHistoryFSRRuntimeFsr4Active;
		const bool compareFoveatedScale = foveatedDispatchEnabled || previousHistoryFoveatedDispatch;
		const bool fovOnlyBlendActive =
			foveatedDispatchEnabled && !peripheryTAAPathActive;
		const bool previousFovOnlyBlendActive =
			previousHistoryFoveatedDispatch &&
			!previousHistoryPeripheryTAAPathActive;
		const bool foveatedBlendFeatherChanged =
			(fovOnlyBlendActive || previousFovOnlyBlendActive) &&
			std::abs(foveatedCenterBlendFeather -
					 previousHistoryFoveatedCenterBlendFeather) > 1e-4f;
		const bool finalLdrNeuralLayoutChanged =
			finalLdrNeuralLayout != previousHistoryFinalLdrNeuralLayout ||
			((finalLdrNeuralLayout || previousHistoryFinalLdrNeuralLayout) &&
				std::abs(neuralBlendFeather -
						 previousHistoryNeuralBlendFeather) > 1e-4f);
		const bool foveatedOffsetsChanged =
			compareFoveatedScale &&
			(std::abs(foveatedCenterOffsets[0].x - previousHistoryFoveatedCenterOffsets[0].x) > 1e-4f ||
				std::abs(foveatedCenterOffsets[0].y - previousHistoryFoveatedCenterOffsets[0].y) > 1e-4f ||
				std::abs(foveatedCenterOffsets[1].x - previousHistoryFoveatedCenterOffsets[1].x) > 1e-4f ||
				std::abs(foveatedCenterOffsets[1].y - previousHistoryFoveatedCenterOffsets[1].y) > 1e-4f);
		const bool foveatedChanged =
			foveatedDispatchEnabled != previousHistoryFoveatedDispatch ||
			(compareFoveatedScale && foveatedMaskVisualization !=
										 previousHistoryFoveatedMaskVisualization) ||
			(compareFoveatedScale && std::abs(foveatedCenterScale - previousHistoryFoveatedCenterScale) > 1e-4f) ||
			foveatedBlendFeatherChanged ||
			finalLdrNeuralLayoutChanged ||
			(compareFoveatedScale && std::abs(foveatedCenterHorizontalScale - previousHistoryFoveatedCenterHorizontalScale) > 1e-4f) ||
			(compareFoveatedScale && foveatedBlendFalloff != previousHistoryFoveatedBlendFalloff) ||
			foveatedOffsetsChanged;
		const bool longFrameGap = globals::game::deltaTime &&
		                          std::isfinite(*globals::game::deltaTime) &&
		                          *globals::game::deltaTime > 0.20f;
		const bool cameraCut = inWorld && cameraCutDetected();

		const bool effectivePeripheryTAAChanged =
			peripheryTAAEnabled != previousHistoryPeripheryTAA ||
			peripheryTAAPathActive != previousHistoryPeripheryTAAPathActive ||
			(peripheryTAAPathActive && (std::abs(peripheryTAAOuterScale - previousHistoryPeripheryTAAOuterScale) > 1e-4f ||
										   std::abs(peripheryTAACenterBlendFeather - previousHistoryPeripheryTAACenterBlendFeather) > 1e-4f));

		shouldReset =
			screenSizeChanged ||
			scaleChanged ||
			engineRenderSizeChanged ||
			finalOutputSizeChanged ||
			resolutionOwnerChanged ||
			qualityModeChanged ||
			worldStateChanged ||
			methodChanged ||
			fsrRuntimePathChanged ||
			fsrRuntimeVersionChanged ||
			foveatedChanged ||
			effectivePeripheryTAAChanged ||
			longFrameGap ||
			cameraCut;
	}

	if (state->pendingPostLoadRuntimeReset)
		shouldReset = true;
	// Loading screens animate geometry that camera-derived motion vectors cannot represent.
	if (loadingMenuOpen)
		shouldReset = true;
	// The main menu has camera-only motion, so synthesized motion vectors can preserve
	// temporal history there once the reprojection pass has run successfully.
	if (mainMenuOpen && !menuCameraMVsValid)
		shouldReset = true;

	if (shouldReset)
		RequestHistoryReset();

	previousHistoryScreenSize = screenSize;
	previousHistoryResolutionScale = resolutionScale;
	previousHistoryEngineRenderSize = engineRenderSize;
	previousHistoryFinalOutputSize = finalOutputSize;
	previousHistoryResolutionOwner = resolutionOwner;
	previousHistoryQualityMode = qualityMode;
	previousHistoryInWorld = inWorld;
	previousHistoryInMapMenu = inMapMenu;
	previousHistoryUpscaleMethod = a_upscaleMethod;
	previousHistoryFoveatedDispatch = foveatedDispatchEnabled;
	previousHistoryFoveatedCenterScale = foveatedCenterScale;
	previousHistoryFoveatedCenterBlendFeather = foveatedCenterBlendFeather;
	previousHistoryNeuralBlendFeather = neuralBlendFeather;
	previousHistoryFinalLdrNeuralLayout = finalLdrNeuralLayout;
	previousHistoryFoveatedMaskVisualization = foveatedMaskVisualization;
	previousHistoryFoveatedCenterHorizontalScale = foveatedCenterHorizontalScale;
	previousHistoryFoveatedBlendFalloff = foveatedBlendFalloff;
	previousHistoryFoveatedCenterOffsets = foveatedCenterOffsets;
	previousHistoryPeripheryTAA = peripheryTAAEnabled;
	previousHistoryPeripheryTAAPathActive = peripheryTAAPathActive;
	previousHistoryPeripheryTAAOuterScale = peripheryTAAOuterScale;
	previousHistoryPeripheryTAACenterBlendFeather = peripheryTAACenterBlendFeather;
	previousHistoryFSRRuntimePathActive = fsrRuntimePathActive;
	previousHistoryFSRRuntimeFsr4Active = fsrRuntimeFsr4Active;
}

// Unified interface methods
void Upscaling::LoadUpscalingSDKs()
{
	std::call_once(upscalingSDKLoadOnce, [this] {
		ApplyOpenCompositeUpscalingBlocker(true);
		const auto blocker = GetOpenCompositeUpscalingBlocker();
		if (blocker.active) {
			if (!openCompositeUpscalingBackendSkipLogged) {
				if (blocker.configPath.empty()) {
					logger::warn(
						"[Upscaling] Skipping CSX Streamline/FidelityFX backend initialization because Open Composite has {}=true.",
						blocker.settingName);
				} else {
					logger::warn(
						"[Upscaling] Skipping CSX Streamline/FidelityFX backend initialization because Open Composite has {}=true in {}.",
						blocker.settingName,
						blocker.configPath);
				}
				openCompositeUpscalingBackendSkipLogged = true;
			}
			streamline.MarkAdapterUnavailable("Open Composite owns upscaling");
			return;
		}
		if (IsRenderDocUpscalingBlocked(true)) {
			if (!renderDocUpscalingBackendSkipLogged) {
				logger::warn(
					"[Upscaling] Skipping CSX Streamline/FidelityFX backend initialization because {}.",
					GetRenderDocUpscalingBlockReason());
				renderDocUpscalingBackendSkipLogged = true;
			}
			streamline.MarkAdapterUnavailable("RenderDoc capture is active");
			return;
		}

		try {
			streamline.LoadInterposer();
			fidelityFX.LoadFFX();
			if (streamline.featureCheckComplete)
				CompleteDelayedVRPerfModeBootLatchForDLSSAvailability(*this, "Streamline DLSS availability resolved after deferred VR boot latch");
		} catch (const std::exception& error) {
			logger::error("[Upscaling] Optional backend initialization failed: {}", error.what());
			streamline.MarkAdapterUnavailable("optional backend initialization threw an exception");
		} catch (...) {
			logger::error("[Upscaling] Optional backend initialization failed");
			streamline.MarkAdapterUnavailable("optional backend initialization threw an unknown exception");
		}
	});
}

void Upscaling::SetUIBuffer()
{
	dx12SwapChain.SetUIBuffer();
}

HANDLE Upscaling::GetFrameLatencyWaitableObject() const
{
	return dx12SwapChain.GetFrameLatencyWaitableObject();
}

// Backend interface methods
bool Upscaling::IsBackendInitialized() const
{
	if (IsRenderDocUpscalingBlocked())
		return false;

	return streamline.initialized;
}

bool Upscaling::CheckBackendFeatures(IDXGIAdapter* adapter)
{
	if (IsRenderDocUpscalingBlocked())
		return false;

	return streamline.CheckFeatures(adapter);
}

bool Upscaling::UpgradeBackendInterface(void** ppInterface)
{
	if (IsRenderDocUpscalingBlocked())
		return false;

	return streamline.TryUpgradeInterface(ppInterface);
}

bool Upscaling::SetBackendD3DDevice(ID3D11Device* device)
{
	if (IsRenderDocUpscalingBlocked())
		return false;

	submitStageDeviceLost.store(false, std::memory_order_release);
	ClearSubmitStageVendorResumeCooldown();
	ClearSubmitStageBoundsFallbackWatchdog();
	ClearSubmitStageFoveatedVendorRetryBackoff();
	streamline.ResetDLSSIdleFences();
	return streamline.TrySetD3DDevice(device);
}

bool Upscaling::PostBackendDevice()
{
	if (IsRenderDocUpscalingBlocked())
		return false;

	const bool ready = streamline.PostDevice();
	CompleteDelayedVRPerfModeBootLatchForDLSSAvailability(*this, "Streamline DLSS availability resolved after device activation");
	return ready;
}

// Module availability methods
bool Upscaling::HasFrameGenModule() const
{
	if (globals::features::renderDoc.renderDocModule || IsRenderDocDllLoaded(false))
		return false;

	return fidelityFX.IsFrameGenerationRuntimeReady();
}

// Proxy interface methods
void Upscaling::SetProxyD3D11Device(ID3D11Device* device)
{
	dx12SwapChain.SetD3D11Device(device);
}

void Upscaling::SetProxyD3D11DeviceContext(ID3D11DeviceContext* context)
{
	dx12SwapChain.SetD3D11DeviceContext(context);
}

bool Upscaling::TryBeginProxyCreation() noexcept
{
	return dx12SwapChain.TryBeginConstruction();
}

void Upscaling::CreateProxySwapChain(
	IDXGIAdapter* adapter,
	DXGI_SWAP_CHAIN_DESC backendSwapChainDesc,
	DXGI_SWAP_CHAIN_DESC publicSwapChainDesc)
{
	dx12SwapChain.CreateSwapChain(adapter, backendSwapChainDesc, publicSwapChainDesc);
}

void Upscaling::CreateProxyInterop()
{
	dx12SwapChain.CreateInterop();
}

IDXGISwapChain* Upscaling::GetProxySwapChain()
{
	return dx12SwapChain.TakeSwapChainProxy();
}

bool Upscaling::ResetProxyCreationState() noexcept
{
	return dx12SwapChain.ResetUnpublished();
}

bool Upscaling::IsOpenCompositeUpscalingBlocked(bool a_forceRefresh) const
{
	auto& cache = GetOpenCompositeUpscalingBlockerCache();
	const auto ownership = cache.ownership.load(std::memory_order_acquire);
	if (!a_forceRefresh && ownership != OpenCompositeUpscalingOwnership::Unresolved)
		return ownership == OpenCompositeUpscalingOwnership::Active;

	return AccessOpenCompositeUpscalingBlockerCache(a_forceRefresh, [](const DetectedOpenCompositeUpscalingBlocker& a_blocker) {
		return a_blocker.active;
	});
}

void Upscaling::Upscale()
{
	ZoneScoped;
	dlssUpscaleOutputInSharpenerTexture = false;

	auto state = globals::state;
	auto context = globals::d3d::context;
	auto renderer = globals::game::renderer;
	auto deferred = globals::deferred;

#ifdef DEVBENCH_BRIDGE_ENABLED
	const auto recordMainPassStage = [&](VRMainPassDispatchStage a_stage) {
		RecordVRMainPassDispatchStage(a_stage, state ? state->frameCount : 0u);
	};
	recordMainPassStage(VRMainPassDispatchStage::Entered);
#endif
	if (!state || !context || !renderer || !deferred) {
#ifdef DEVBENCH_BRIDGE_ENABLED
		recordMainPassStage(VRMainPassDispatchStage::MissingGlobals);
#endif
		return;
	}
	EnsureRuntimeResolutionStateCurrent();
	// Settings can change from the CS menu after ConfigureUpscaling has latched
	// this frame. Dispatch only the method whose dimensions/resources it planned.
	const auto upscaleMethod = runtimeResolutionPlan.upscaleMethod;
	bool vendorLifecycleMutationDeferred = false;
	bool quiesceMainPassProvider = false;
	if (globals::game::isVR) {
		vrMainPassVendorDispatchCompletedFrame.store(
			0,
			std::memory_order_release);
		vendorLifecycleMutationDeferred = ShouldDeferVRVendorLifecycleMutation();
		const bool relatchPending =
			pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire) ||
			pendingPerfModeRenderTargetRecreateFrame.load(std::memory_order_acquire) != 0 ||
			pendingPerfModeRenderTargetRecreatePostLoadSettle.load(std::memory_order_acquire) ||
			perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire);
		if (relatchPending) {
			const auto transition = GetVRRenderScaleTransitionSnapshot();
			const auto& relatchPlan = transition.relatchPlan;
			const bool destroysCurrentProvider =
				(upscaleMethod == UpscaleMethod::kDLSS && relatchPlan.destroyDLSSResources) ||
				(upscaleMethod == UpscaleMethod::kFSR && relatchPlan.destroyFSRResources);
			quiesceMainPassProvider =
				VRVendorRelatchPolicy::ShouldQuiesceMainPassProvider({
					.isVR = true,
					.relatchPending = true,
					.relatchPlanValid = relatchPlan.valid,
					.relatchPlanOwnsTargetEpoch =
						relatchPlan.transitionEpoch != 0 &&
						relatchPlan.transitionEpoch == transition.targetEpoch,
					.vendorEvaluationSelected = IsVendorUpscalingMethod(upscaleMethod),
					.previousProviderMatches =
						relatchPlan.previousVendorMethod == upscaleMethod,
					.destroysProviderResources = destroysCurrentProvider,
				});
		}
	}
	if (quiesceMainPassProvider) {
#ifdef DEVBENCH_BRIDGE_ENABLED
		recordMainPassStage(VRMainPassDispatchStage::LifecycleDeferred);
#endif
		return;
	}
	const bool vrRenderScaleSubmitStageOwnsOutput =
		globals::game::isVR &&
		runtimeResolutionPlan.owner == ResolutionOwner::VRRenderScaleMode &&
		runtimeResolutionPlan.outputTarget == UpscalingOutputTarget::SubmitStageIntermediate;
	if (vrRenderScaleSubmitStageOwnsOutput) {
		// Render-scale mode owns a reduced kMAIN and resolves only at OpenVR submit.
		// Never let a transient runtime gate route vendor work through the
		// main-target path while the physical contract is submit-stage-owned:
		// its full-sized output cannot be finalized into the reduced engine target.
		static std::atomic_bool loggedSubmitStageOwnershipGuard{ false };
		if (!loggedSubmitStageOwnershipGuard.exchange(true, std::memory_order_relaxed)) {
			logger::warn(
				"[VRRenderScale] Blocked main-pass vendor dispatch because the active resolution plan is submit-stage-owned.");
		}
#ifdef DEVBENCH_BRIDGE_ENABLED
		recordMainPassStage(VRMainPassDispatchStage::SubmitStageOwned);
#endif
		return;
	}

	if (IsFoveatedMaskVisualizationEnabled(upscaleMethod)) {
		RequestHistoryReset();
		if (TryDrawMainFoveatedMaskVisualization(!vendorLifecycleMutationDeferred) || IsSubmitStageDeviceLost())
			return;
	}

	// A failed preview must still prove that the retained vendor can service the frame.
	if (vendorLifecycleMutationDeferred && !CanDispatchExistingVRVendorEvaluation(upscaleMethod)) {
#ifdef DEVBENCH_BRIDGE_ENABLED
		recordMainPassStage(VRMainPassDispatchStage::LifecycleDeferred);
#endif
		return;
	}

	if (globals::game::isVR && upscaleMethod == UpscaleMethod::kDLSS && pendingDLSSHistoryReset.exchange(false, std::memory_order_relaxed)) {
		logger::debug("[Upscaling] Resetting DLSS history after VR option/load transition");
		RequestHistoryReset();
	}

	UpdateHistoryResetState(upscaleMethod);
	LatchHistoryResetForCurrentFrame();

	context->OMSetRenderTargets(0, nullptr, nullptr);  // Unbind all bound render targets

	auto& main = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN];
	auto& motionVector = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMOTION_VECTOR];
	const bool requiresEncodedMotionVectors = upscaleMethod == UpscaleMethod::kDLSS || upscaleMethod == UpscaleMethod::kFSR;
	const bool requiresCombinedEncodedMotionVectors = requiresEncodedMotionVectors && !globals::game::isVR;
	if (requiresCombinedEncodedMotionVectors && (!motionVectorCopyTexture || !motionVectorCopyTexture->uav || !motionVectorCopyTexture->resource)) {
		logger::error("[Upscaling] Missing encoded motion-vector resources for method {}", magic_enum::enum_name(upscaleMethod));
#ifdef DEVBENCH_BRIDGE_ENABLED
		recordMainPassStage(VRMainPassDispatchStage::MissingMotionVectors);
#endif
		return;
	}

	auto dispatchCount = Util::GetScreenDispatchCount(true);
	const bool dlssRapidTransitionBypass =
		upscaleMethod == UpscaleMethod::kDLSS &&
		ShouldBypassVRDLSSFoveatedForRapidTransition();
	const bool memoryReliefFoveatedBypass = IsVRRenderScaleMemoryReliefActive();
	const bool foveatedTransitionBypass =
		ShouldBypassVRFoveatedVendorDispatchForTransition(*this, state) ||
		dlssRapidTransitionBypass ||
		memoryReliefFoveatedBypass;
	const bool foveatedDispatchRequested =
		!vendorLifecycleMutationDeferred &&
		IsFoveatedVendorDispatchEnabled(upscaleMethod) && !foveatedTransitionBypass;
	bool encodedVRFoveatedRegions = false;
	UpscalingTextures::VRInputSourceDescriptions sourceDescriptions;

	auto encodeUpscalingTextures = [&](bool forceFullVREncode) -> bool {
		encodedVRFoveatedRegions = false;
		CS_GPU_PASS_SELECT(forceFullVREncode, "Upscaling::EncodeTexturesFallbackFull", "Upscaling::EncodeTextures");
#ifdef DEVBENCH_BRIDGE_ENABLED
		recordMainPassStage(VRMainPassDispatchStage::EncodingStarted);
#endif

		auto& temporalAAMask = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kTEMPORAL_AA_MASK];
		auto& normals = renderer->GetRuntimeData().renderTargets[deferred->forwardRenderTargets[2]];
		auto& depth = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
		auto* encodeShader = GetEncodeTexturesCS();
		const bool requiresFlatRuntimeFsrDepth =
			!globals::game::isVR &&
			upscaleMethod == UpscaleMethod::kFSR &&
			fidelityFX.ShouldUseRuntimeUpscalerForFSR();
		if (!temporalAAMask.SRV || !normals.SRV || !motionVector.SRV || !motionVector.texture || !depth.depthSRV || !encodeShader ||
			!upscalingDataCB || !main.texture || !reactiveMaskTexture || !reactiveMaskTexture->resource || !reactiveMaskTexture->uav ||
			!transparencyCompositionMaskTexture || !transparencyCompositionMaskTexture->resource || !transparencyCompositionMaskTexture->uav ||
			(requiresFlatRuntimeFsrDepth &&
				(!runtimeFsrDepthTexture || !runtimeFsrDepthTexture->resource || !runtimeFsrDepthTexture->uav))) {
#ifdef DEVBENCH_BRIDGE_ENABLED
			recordMainPassStage(VRMainPassDispatchStage::EncodePrerequisitesMissing);
#endif
			return false;
		}

		auto outputSize = runtimeResolutionPlan.finalOutputSize;
		auto renderSize = runtimeResolutionPlan.engineRenderSize;
		if (outputSize.x <= 0.0f || outputSize.y <= 0.0f)
			outputSize = state->screenSize;
		if (renderSize.x <= 0.0f || renderSize.y <= 0.0f)
			renderSize = Util::ConvertToDynamic(state->screenSize);
		if (outputSize.x <= 0.0f || outputSize.y <= 0.0f || renderSize.x <= 0.0f || renderSize.y <= 0.0f) {
#ifdef DEVBENCH_BRIDGE_ENABLED
			recordMainPassStage(VRMainPassDispatchStage::EncodeResolutionInvalid);
#endif
			return false;
		}

		ID3D11ShaderResourceView* views[4] = { REX::W32::AsReal(temporalAAMask.SRV), REX::W32::AsReal(normals.SRV), REX::W32::AsReal(motionVector.SRV), REX::W32::AsReal(depth.depthSRV) };
		context->CSSetShaderResources(0, ARRAYSIZE(views), views);

		auto upscalingBuffer = upscalingDataCB->CB();
		context->CSSetConstantBuffers(0, 1, &upscalingBuffer);
		context->CSSetShader(encodeShader, nullptr, 0);
		auto cleanupEncodeState = ScopeExit([&]() {
			ID3D11ShaderResourceView* nullSRV[4] = { nullptr, nullptr, nullptr, nullptr };
			context->CSSetShaderResources(0, ARRAYSIZE(nullSRV), nullSRV);

			ID3D11UnorderedAccessView* nullUAV[4] = { nullptr, nullptr, nullptr, nullptr };
			context->CSSetUnorderedAccessViews(0, ARRAYSIZE(nullUAV), nullUAV, nullptr);

			ID3D11Buffer* nullBuffer = nullptr;
			context->CSSetConstantBuffers(0, 1, &nullBuffer);
			context->CSSetShader(nullptr, nullptr, 0);
		});

		if (globals::game::isVR) {
			const uint32_t eyeWidthOut = static_cast<uint32_t>(outputSize.x / 2);
			const uint32_t eyeHeightOut = static_cast<uint32_t>(outputSize.y);
			const uint32_t eyeWidthIn = static_cast<uint32_t>(renderSize.x / 2);
			const uint32_t eyeHeightIn = static_cast<uint32_t>(renderSize.y);
			if (!eyeWidthIn || !eyeHeightIn || !eyeWidthOut || !eyeHeightOut) {
#ifdef DEVBENCH_BRIDGE_ENABLED
				recordMainPassStage(VRMainPassDispatchStage::EncodeResolutionInvalid);
#endif
				return false;
			}
			const auto inputStereoLayout = ResolveVRSideBySideStereoLayout(eyeWidthIn, eyeHeightIn);
			if (!inputStereoLayout.IsValid()) {
#ifdef DEVBENCH_BRIDGE_ENABLED
				recordMainPassStage(VRMainPassDispatchStage::EncodeStereoLayoutInvalid);
#endif
				return false;
			}
			if (!IsVRDepthEncodeSourceValid(REX::W32::AsReal(depth.depthSRV), REX::W32::AsReal(depth.texture), inputStereoLayout.width, inputStereoLayout.height)) {
#ifdef DEVBENCH_BRIDGE_ENABLED
				recordMainPassStage(VRMainPassDispatchStage::EncodePrerequisitesMissing);
#endif
				return false;
			}
			const uint32_t contractGeneration =
				GetVRVendorEvaluationContractGeneration(upscaleMethod);
			if (!sourceDescriptions.Capture(REX::W32::AsReal(main.texture), REX::W32::AsReal(motionVector.texture),
					reactiveMaskTexture->resource.get(), transparencyCompositionMaskTexture->resource.get())) {
#ifdef DEVBENCH_BRIDGE_ENABLED
				recordMainPassStage(VRMainPassDispatchStage::EncodePrerequisitesMissing);
#endif
				return false;
			}
			if (vendorLifecycleMutationDeferred &&
				!AreActiveVRIntermediateTexturesCompatible(
					upscaleMethod,
					eyeWidthIn,
					eyeHeightIn,
					eyeWidthOut,
					eyeHeightOut,
					REX::W32::AsReal(main.texture),
					REX::W32::AsReal(motionVector.texture),
					reactiveMaskTexture->resource.get(),
					transparencyCompositionMaskTexture->resource.get(),
					contractGeneration, &sourceDescriptions)) {
#ifdef DEVBENCH_BRIDGE_ENABLED
				recordMainPassStage(VRMainPassDispatchStage::EncodeActiveIntermediatesIncompatible);
#endif
				return false;
			}

			try {
				EnsureVRIntermediateTextures(eyeWidthIn, eyeHeightIn, eyeWidthOut, eyeHeightOut,
					REX::W32::AsReal(main.texture), REX::W32::AsReal(motionVector.texture), reactiveMaskTexture->resource.get(), transparencyCompositionMaskTexture->resource.get(), contractGeneration, &sourceDescriptions);
			} catch (const std::exception& e) {
				logger::warn("[Upscaling] Failed to create VR encode intermediates: {}", e.what());
#ifdef DEVBENCH_BRIDGE_ENABLED
				recordMainPassStage(VRMainPassDispatchStage::EncodeIntermediateCreationFailed);
#endif
				return false;
			} catch (...) {
				logger::warn("[Upscaling] Failed to create VR encode intermediates.");
#ifdef DEVBENCH_BRIDGE_ENABLED
				recordMainPassStage(VRMainPassDispatchStage::EncodeIntermediateCreationFailed);
#endif
				return false;
			}

			if (HasQuarantinedVRGuideInputs())
				return false;

			for (uint32_t eye = 0; eye < 2; ++eye) {
				if (!vrIntermediateMotionVectors[eye] || !vrIntermediateMotionVectors[eye]->uav ||
					!vrIntermediateReactiveMask[eye] || !vrIntermediateReactiveMask[eye]->uav ||
					!vrIntermediateTransparencyMask[eye] || !vrIntermediateTransparencyMask[eye]->uav ||
					(upscaleMethod == UpscaleMethod::kFSR && !IsVRDepthEncodeTargetValid(vrIntermediateLinearDepth[eye].get(), eyeWidthIn, eyeHeightIn)) ||
					(upscaleMethod == UpscaleMethod::kDLSS && !IsVRDepthEncodeTargetValid(vrIntermediateDepth[eye].get(), eyeWidthIn, eyeHeightIn))) {
#ifdef DEVBENCH_BRIDGE_ENABLED
					recordMainPassStage(VRMainPassDispatchStage::EncodeIntermediateResourcesMissing);
#endif
					return false;
				}
			}

			InvalidatePreparedEyeInputs();
			auto dispatchEyeEncode = [&](uint32_t eye, uint32_t inputMinX, uint32_t inputMinY, uint32_t inputMaxX, uint32_t inputMaxY) {
				if (eye >= 2 || inputMaxX <= inputMinX || inputMaxY <= inputMinY)
					return;
				const auto& sourceEyeRegion = inputStereoLayout.eyes[eye];

				inputMinX = std::min(inputMinX, eyeWidthIn);
				inputMinY = std::min(inputMinY, eyeHeightIn);
				inputMaxX = std::min(inputMaxX, eyeWidthIn);
				inputMaxY = std::min(inputMaxY, eyeHeightIn);
				if (inputMaxX <= inputMinX || inputMaxY <= inputMinY)
					return;

				const uint32_t dispatchWidth = inputMaxX - inputMinX;
				const uint32_t dispatchHeight = inputMaxY - inputMinY;
				UpscalingDataCB upscalingData{};
				upscalingData.dispatchDim = { static_cast<float>(dispatchWidth), static_cast<float>(dispatchHeight) };
				upscalingData.trueSamplingDim = renderSize;
				upscalingData.invTrueSamplingDim = { renderSize.x > 0.0f ? 1.0f / renderSize.x : 0.0f, renderSize.y > 0.0f ? 1.0f / renderSize.y : 0.0f };
				upscalingData.seamCenterX = renderSize.x * 0.5f;
				upscalingData.seamHalfWidthPx = 2.0f;
				upscalingData.maskDepthThreshold = 1e-6f;
				upscalingData.vrSeamHardening = 1.0f;
				upscalingData.sourceOffset = { static_cast<float>(sourceEyeRegion.minX + inputMinX), static_cast<float>(inputMinY) };
				upscalingData.outputOffset = { static_cast<float>(inputMinX), static_cast<float>(inputMinY) };
				upscalingData.sourceSamplingXBounds = { static_cast<float>(sourceEyeRegion.minX), static_cast<float>(sourceEyeRegion.MaxX()) };
				upscalingDataCB->Update(upscalingData);

				ID3D11UnorderedAccessView* uavs[4] = {
					vrIntermediateReactiveMask[eye]->uav.get(),
					vrIntermediateTransparencyMask[eye]->uav.get(),
					vrIntermediateMotionVectors[eye]->uav.get(),
					upscaleMethod == UpscaleMethod::kFSR  ? vrIntermediateLinearDepth[eye]->uav.get() :
					upscaleMethod == UpscaleMethod::kDLSS ? vrIntermediateDepth[eye]->uav.get() :
															nullptr
				};
				context->CSSetUnorderedAccessViews(0, ARRAYSIZE(uavs), uavs, nullptr);
				context->Dispatch((dispatchWidth + 7u) >> 3, (dispatchHeight + 7u) >> 3, 1);
			};

			auto dispatchFullEyes = [&]() {
				for (uint32_t eye = 0; eye < 2; ++eye) {
					dispatchEyeEncode(eye, 0, 0, eyeWidthIn, eyeHeightIn);
				}
			};

			const bool useRegionEncode = !forceFullVREncode && foveatedDispatchRequested;
			bool dispatchedRegionEncode = false;
			if (useRegionEncode) {
				const bool usePeripheryTAAProfile = IsPeripheryTAAEnabled(upscaleMethod);
				const bool usePeripheryTAAPath = IsPeripheryTAAPathActive(upscaleMethod);
				std::array<FoveatedEncodeRegion, 2> regions{};
				if (GetFoveatedEncodeRegions(eyeWidthIn, eyeHeightIn, eyeWidthOut, eyeHeightOut, upscaleMethod, usePeripheryTAAProfile, usePeripheryTAAPath, regions)) {
					CS_GPU_PASS("FoveatedRender::EncodeUpscalingTextures");
					for (uint32_t eye = 0; eye < 2; ++eye) {
						dispatchEyeEncode(eye, regions[eye].minX, regions[eye].minY, regions[eye].maxX, regions[eye].maxY);
					}
					dispatchedRegionEncode = true;
					encodedVRFoveatedRegions = true;
				}
			}

			if (!dispatchedRegionEncode) {
				dispatchFullEyes();
			}
		} else {
			UpscalingDataCB upscalingData{};
			upscalingData.dispatchDim = renderSize;
			upscalingData.trueSamplingDim = renderSize;
			upscalingData.invTrueSamplingDim = { renderSize.x > 0.0f ? 1.0f / renderSize.x : 0.0f, renderSize.y > 0.0f ? 1.0f / renderSize.y : 0.0f };
			upscalingData.seamCenterX = renderSize.x * 0.5f;
			upscalingData.seamHalfWidthPx = 2.0f;
			upscalingData.maskDepthThreshold = 1e-6f;
			upscalingData.vrSeamHardening = 0.0f;
			upscalingData.sourceOffset = { 0.0f, 0.0f };
			upscalingData.outputOffset = { 0.0f, 0.0f };
			upscalingData.sourceSamplingXBounds = { 0.0f, renderSize.x };
			upscalingDataCB->Update(upscalingData);

			ID3D11UnorderedAccessView* uavs[4] = {
				reactiveMaskTexture->uav.get(),
				transparencyCompositionMaskTexture->uav.get(),
				requiresCombinedEncodedMotionVectors ? motionVectorCopyTexture->uav.get() : nullptr,
				runtimeFsrDepthTexture ? runtimeFsrDepthTexture->uav.get() : nullptr
			};
			context->CSSetUnorderedAccessViews(0, ARRAYSIZE(uavs), uavs, nullptr);
			context->Dispatch(dispatchCount.x, dispatchCount.y, 1);
		}

#ifdef DEVBENCH_BRIDGE_ENABLED
		recordMainPassStage(VRMainPassDispatchStage::EncodeCompleted);
#endif
		return true;
	};

	if (!encodeUpscalingTextures(false))
		return;

	{
		ID3D11Resource* motionVectorResource = globals::game::isVR ? REX::W32::AsReal(motionVector.texture) : motionVectorCopyTexture->resource.get();
		bool dispatched = false;
		bool vendorDispatchCompleted = false;
		static bool loggedFoveatedFallback = false;
		// VR-only resets can leave vendor upscalers with stale viewport state.
		if (!vendorLifecycleMutationDeferred &&
			!ApplyPendingVendorRuntimeReset(upscaleMethod, "")) {
#ifdef DEVBENCH_BRIDGE_ENABLED
			recordMainPassStage(VRMainPassDispatchStage::VendorResetBlocked);
#endif
			return;
		}

		if (foveatedDispatchRequested) {
			auto& depth = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
			const bool foveatedOutputToSharpener =
				upscaleMethod == UpscaleMethod::kDLSS &&
				ShouldRouteDLSSMainPassThroughSharpener() &&
				sharpenerTexture &&
				sharpenerTexture->resource &&
				sharpenerTexture->srv &&
				main.UAV;
			ID3D11Resource* foveatedOutput = foveatedOutputToSharpener ? sharpenerTexture->resource.get() : REX::W32::AsReal(main.texture);
			{
				CS_GPU_PASS("Upscaling::Upscale");
				const auto foveatedResult = DispatchFoveatedVendorUpscaling(
					upscaleMethod,
					REX::W32::AsReal(main.texture),
					REX::W32::AsReal(depth.texture),
					motionVectorResource,
					reactiveMaskTexture->resource.get(),
					transparencyCompositionMaskTexture->resource.get(),
					foveatedOutput, &sourceDescriptions);
				if (foveatedResult == FidelityFX::UpscaleResult::Deferred) {
					RequestHistoryReset();
#ifdef DEVBENCH_BRIDGE_ENABLED
					recordMainPassStage(VRMainPassDispatchStage::LifecycleDeferred);
#endif
					return;
				}
				dispatched = foveatedResult == FidelityFX::UpscaleResult::Ready;
			}
			if (dispatched && upscaleMethod == UpscaleMethod::kDLSS)
				dlssUpscaleOutputInSharpenerTexture = foveatedOutputToSharpener;
			vendorDispatchCompleted = dispatched;
			if (!dispatched) {
				RequestHistoryReset();
				if (!loggedFoveatedFallback) {
					logger::warn("[Upscaling] Foveated vendor dispatch failed; falling back to full-frame {} dispatch.",
						magic_enum::enum_name(upscaleMethod));
					loggedFoveatedFallback = true;
				}
			} else {
				loggedFoveatedFallback = false;
			}
		} else {
			loggedFoveatedFallback = false;
		}

		if (!dispatched) {
			bool fallbackEncodeOk = true;
			if (encodedVRFoveatedRegions) {
				fallbackEncodeOk = encodeUpscalingTextures(true);
			}
			if (!fallbackEncodeOk) {
				logger::warn("[Upscaling] Full-frame {} fallback skipped because input encoding failed.", magic_enum::enum_name(upscaleMethod));
			} else if (upscaleMethod == UpscaleMethod::kDLSS) {
				NeuralStereoRouteSnapshot flatNeuralRoute{};
				const bool flatNeuralInput = !globals::game::isVR && PrepareFlatReducedResolutionNeuralInput(
																		 REX::W32::AsReal(main.texture), REX::W32::AsReal(renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN].texture),
																		 motionVectorResource, flatNeuralRoute);
				if (!globals::game::isVR && flatDlssInputHistory.NeedsReset(flatNeuralInput))
					historyResetThisFrame = true;
				{
					CS_GPU_PASS("Upscaling::Upscale");
					vendorDispatchCompleted = streamline.Upscale(
						flatNeuralInput ? foveatedCenterNeuralSelected[0]->resource.get() : REX::W32::AsReal(main.texture),
						reactiveMaskTexture->resource.get(),
						transparencyCompositionMaskTexture->resource.get(),
						motionVectorResource, globals::game::isVR ? &sourceDescriptions : nullptr);
				}
				if (!globals::game::isVR)
					flatDlssInputHistory.Complete(flatNeuralInput, vendorDispatchCompleted);
				if (flatNeuralRoute.valid) {
					flatNeuralRoute.dlssEyeMask = vendorDispatchCompleted ? 1u : 0u;
					flatNeuralRoute.pairComplete = vendorDispatchCompleted;
					flatNeuralRoute.committedEyeMask = flatNeuralInput && vendorDispatchCompleted ? 1u : 0u;
					flatNeuralRoute.disposition = flatNeuralRoute.committedEyeMask ?
					                                  NeuralStereoPairDisposition::NeuralPair :
					                                  NeuralStereoPairDisposition::NormalDLSSPair;
					if (!vendorDispatchCompleted)
						flatNeuralRoute.fallbackReason = NeuralStereoFallbackReason::StereoDispatchFailed;
					PublishNeuralStereoRouteSnapshot(flatNeuralRoute);
				}
			} else if (upscaleMethod == UpscaleMethod::kFSR) {
				CS_GPU_PASS("Upscaling::Upscale");
				auto& depth = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
				ID3D11Resource* fsrDepth =
					!globals::game::isVR && runtimeFsrDepthTexture ?
						runtimeFsrDepthTexture->resource.get() :
						REX::W32::AsReal(depth.texture);
#ifdef DEVBENCH_BRIDGE_ENABLED
				recordMainPassStage(VRMainPassDispatchStage::FidelityDispatchStarted);
#endif
				const auto fsrResult = fidelityFX.Upscale(
					REX::W32::AsReal(main.texture),
					fsrDepth,
					reactiveMaskTexture->resource.get(),
					transparencyCompositionMaskTexture->resource.get(),
					motionVectorResource,
					settings.sharpnessFSR, globals::game::isVR ? &sourceDescriptions : nullptr);
				vendorDispatchCompleted =
					fsrResult == FidelityFX::UpscaleResult::Ready;
#ifdef DEVBENCH_BRIDGE_ENABLED
				recordMainPassStage(
					fsrResult == FidelityFX::UpscaleResult::Deferred ?
						VRMainPassDispatchStage::LifecycleDeferred :
					vendorDispatchCompleted ?
						VRMainPassDispatchStage::FidelityDispatchSucceeded :
						VRMainPassDispatchStage::FidelityDispatchFailed);
#endif
				if (fsrResult == FidelityFX::UpscaleResult::Deferred) {
					RequestHistoryReset();
				} else if (fsrResult == FidelityFX::UpscaleResult::Failed) {
					HandleFSRLifecycleDeviceLoss(
						fidelityFX.ProbeFSRDeviceStatus(),
						"FSR main-pass dispatch");
				}
			}
		}

		if (globals::game::isVR && vendorDispatchCompleted) {
			vrMainPassVendorDispatchCompletedFrame.store(
				std::max(state->frameCount, 1u),
				std::memory_order_release);
		}
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (upscaleMethod != UpscaleMethod::kFSR) {
			recordMainPassStage(VRMainPassDispatchStage::Completed);
		}
#endif
	}
}

void Upscaling::PerformUpscaling()
{
	CS_GPU_PASS("Upscaling::PerformUpscaling");
	Upscale();
	PrepareMainFullResolutionNeuralFrame();
	UpscaleDepth();

	auto& runtimeData = globals::game::graphicsState->GetRuntimeData();

	// Disable dynamic resolution past this point
	runtimeData.dynamicResolutionLock = 1;

	// Updates the PerFrame constant buffer so that dynamic resolution settings are disabled
	UpdateCameraData();
}

void Upscaling::UpdateDepthUpscaleKernelState(JitterCB& a_jitterData, bool a_enableWideKernelLogic)
{
	if (!a_enableWideKernelLogic)
		return;

	constexpr float kEnterWideKernelRatio = 1.55f;
	constexpr float kExitWideKernelRatio = 1.45f;
	const float minScale = std::max(std::min(resolutionScale.x, resolutionScale.y), FLT_EPSILON);
	const float upscaleRatio = 1.0f / minScale;

	if (depthUpscaleUseWideKernel) {
		if (upscaleRatio < kExitWideKernelRatio) {
			depthUpscaleUseWideKernel = false;
		}
	} else {
		if (upscaleRatio > kEnterWideKernelRatio) {
			depthUpscaleUseWideKernel = true;
		}
	}

	a_jitterData.useWideKernel = depthUpscaleUseWideKernel ? 1.0f : 0.0f;
}

void Upscaling::UpscaleDepth()
{
	const bool neuralDepthProofRequested = globals::game::isVR && IsNeuralRenderingRequested();
	if (neuralDepthProofRequested)
		mainFinalLdrDepthProof = {};
	// Optimization overview:
	// 1) Early validation exits before issuing GPU work.
	// 2) Wide-kernel depth mode uses hysteresis to avoid frequent toggles.
	// 3) Resource copies are skipped for aliased src/dst to reduce copy churn.

	// (1) Early validation exits
	const bool depthUpscaleActive = IsUpscalingActive();
	const auto upscaleMethod = GetRuntimeUpscaleMethod();
	const uint32_t runtimeQualityMode = GetRuntimeQualityMode();
	const bool isVR = globals::game::isVR;
	const bool vendorUpscaler = upscaleMethod == UpscaleMethod::kDLSS || upscaleMethod == UpscaleMethod::kFSR;
	const bool fullResolutionMaskPath =
		upscaleMethod == UpscaleMethod::kNONE ||
		upscaleMethod == UpscaleMethod::kTAA ||
		(vendorUpscaler && runtimeQualityMode == 0);
	const bool repairVRFullResolutionMask =
		isVR &&
		fullResolutionMaskPath &&
		!depthUpscaleActive;

	if (!depthUpscaleActive && !repairVRFullResolutionMask) {
		return;
	}

	CS_GPU_PASS("Upscaling::UpscaleDepth");

	auto state = globals::state;
	auto renderer = globals::game::renderer;
	auto context = globals::d3d::context;
	auto deferred = globals::deferred;
	if (!state || !renderer || !context || !deferred || !deferred->linearSampler || !jitterCB || !upscaleRasterizerState || !upscaleBlendState ||
		(depthUpscaleActive && !upscaleDepthStencilState)) {
		return;
	}

	auto screenSize = state->screenSize;
	if (screenSize.x <= 0.0f || screenSize.y <= 0.0f) {
		return;
	}

	auto& depth = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
	auto& depthCopy = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN_COPY];
	auto& refractionNormals = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGET::kREFRACTION_NORMALS];
	auto& saoCameraZ = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGET::kSAO_CAMERAZ];
	auto& underwaterMask = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGET::kUNDERWATER_MASK];

	if (!depth.texture || !depthCopy.texture || !depthCopy.depthSRV ||
		!underwaterMask.texture || !underwaterMask.textureCopy || !underwaterMask.SRVCopy || !underwaterMask.RTV) {
		return;
	}
	if (depthUpscaleActive &&
		(!depth.views[0] || !refractionNormals.texture || !refractionNormals.textureCopy || !refractionNormals.SRVCopy || !refractionNormals.RTV || !saoCameraZ.RTV)) {
		return;
	}
	if (depthUpscaleActive && isVR && (!depthCopy.stencilSRV || depth.texture == depthCopy.texture)) {
		return;
	}

	const bool useVRDynamicDepthNoStencilUnderwaterMask = ShouldUseVRDynamicDepthNoStencilUnderwaterMask(*this, depthUpscaleActive);
	const bool deferVRDynamicDepthCopyPropagationForUnderwaterMask = useVRDynamicDepthNoStencilUnderwaterMask;
	auto* fullscreenVS = GetUpscaleVS();
	auto* depthUpscalePS = depthUpscaleActive ? GetDepthRefractionUpscalePS() : nullptr;
	const auto underwaterMaskVariant = useVRDynamicDepthNoStencilUnderwaterMask ?
	                                       UnderwaterMaskUpscaleVariant::DynamicDepthNoStencil :
	                                       UnderwaterMaskUpscaleVariant::Default;
	auto* underwaterMaskPS = GetUnderwaterMaskUpscalePS(underwaterMaskVariant);
	if (!fullscreenVS || !underwaterMaskPS || (depthUpscaleActive && !depthUpscalePS)) {
		return;
	}

	Util::FullscreenPassState<0, 3> restore(context);

	// UpscaleDepth can run without the main upscale pass on VR full-resolution
	// mask paths. Unbind current outputs before copying depth/depthCopy.
	context->OMSetRenderTargets(0, nullptr, nullptr);

	// Set up Input Assembler for fullscreen triangle (no vertex/index buffers needed)
	context->IASetInputLayout(nullptr);
	context->IASetVertexBuffers(0, 0, nullptr, nullptr, nullptr);
	context->IASetIndexBuffer(nullptr, DXGI_FORMAT_UNKNOWN, 0);
	context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

	// Set up vertex shader that generates fullscreen triangle using SV_VertexID
	context->GSSetShader(nullptr, nullptr, 0);
	context->HSSetShader(nullptr, nullptr, 0);
	context->DSSetShader(nullptr, nullptr, 0);
	context->VSSetShader(fullscreenVS, nullptr, 0);

	// Set up viewport for fullscreen rendering
	D3D11_VIEWPORT viewport = {};
	viewport.TopLeftX = 0.0f;
	viewport.TopLeftY = 0.0f;
	viewport.Width = screenSize.x;
	viewport.Height = screenSize.y;
	viewport.MinDepth = 0.0f;
	viewport.MaxDepth = 1.0f;
	context->RSSetViewports(1, &viewport);

	// Set rasterizer and blend state
	context->RSSetState(upscaleRasterizerState.get());
	context->OMSetBlendState(upscaleBlendState.get(), nullptr, 0xffffffff);

	ID3D11SamplerState* samplers[] = { deferred->linearSampler };
	context->PSSetSamplers(0, ARRAYSIZE(samplers), samplers);

	// Set up jitter/depth-kernel constant buffer for upscaling
	JitterCB jitterData{};
	jitterData.jitter = jitter;
	UpdateDepthUpscaleKernelState(jitterData, depthUpscaleActive);

	jitterCB->Update(jitterData);
	auto bufferArray = jitterCB->CB();
	context->PSSetConstantBuffers(0, 1, &bufferArray);

	if (depthUpscaleActive) {
		CS_GPU_PASS("Upscaling::DepthUpscale");

		// Keep kMAIN_COPY on the pre-upscale depth until the dynamic VR underwater
		// repair has consumed it.
		const bool refreshDepthCopyBeforeDepthUpscale =
			IsKnownGameMenuContextActive() ||
			deferVRDynamicDepthCopyPropagationForUnderwaterMask;
		if (refreshDepthCopyBeforeDepthUpscale) {
			CopyResourceIfNonAliased(context, REX::W32::AsReal(depthCopy.texture), REX::W32::AsReal(depth.texture));
		}

		// Preserve the input stencil while initializing the destination as hidden.
		if (isVR) {
			context->ClearDepthStencilView(REX::W32::AsReal(depth.views[0]), D3D11_CLEAR_STENCIL, 1.0f, 0xFF);
		}

		// Set depth stencil state to write 0x00
		context->OMSetDepthStencilState(upscaleDepthStencilState.get(), 0x00);

		CopyResourceIfNonAliased(context, REX::W32::AsReal(refractionNormals.textureCopy), REX::W32::AsReal(refractionNormals.texture));

		ID3D11ShaderResourceView* srvs[] = { REX::W32::AsReal(refractionNormals.SRVCopy), REX::W32::AsReal(depthCopy.depthSRV), REX::W32::AsReal(depthCopy.stencilSRV) };
		context->PSSetShaderResources(0, ARRAYSIZE(srvs), srvs);

		// kSAO_CAMERAZ is at quarter-stereo resolution in VR; the full-stereo viewport would
		// corrupt only the top-left quarter. The engine's ISSAOCameraZ pass populates it correctly.
		ID3D11RenderTargetView* rtvs[] = { REX::W32::AsReal(refractionNormals.RTV),
			isVR ? nullptr : REX::W32::AsReal(saoCameraZ.RTV) };
		context->OMSetRenderTargets(2, rtvs, REX::W32::AsReal(depth.views[0]));

		context->PSSetShader(depthUpscalePS, nullptr, 0);
		context->Draw(3, 0);
		if (neuralDepthProofRequested)
			mainFinalLdrDepthProof = { state->frameCount, GetCOMIdentityAddress(REX::W32::AsReal(depth.texture)), globals::features::reverseZ.GetConvention(), globals::features::reverseZ.GetGeneration() };

		// Depth copy is also used on VR. The dynamic no-render-scale underwater
		// repair needs the original dynamic depth until the mask pass completes.
		if (isVR && !deferVRDynamicDepthCopyPropagationForUnderwaterMask) {
			CS_GPU_PASS("Upscaling::DepthVRPropagate");
			CopyResourceIfNonAliased(context, REX::W32::AsReal(depthCopy.texture), REX::W32::AsReal(depth.texture));
		}
	} else {
		CS_GPU_PASS("Upscaling::FullResolutionUnderwaterMaskDepthCopy");

		// Full-resolution paths only need to refresh the underwater mask depth source.
		CopyResourceIfNonAliased(context, REX::W32::AsReal(depthCopy.texture), REX::W32::AsReal(depth.texture));
	}

	if (!(isVR && ShouldDeferVRProjectedMaskRepair(*this, state))) {
		CS_GPU_PASS("Upscaling::UnderwaterMaskUpscale");

		viewport.Width = screenSize.x * 0.5f;
		viewport.Height = screenSize.y * 0.5f;
		context->RSSetViewports(1, &viewport);

		// Dynamic VR no-render-scale keeps t1 on the original dynamic depth and
		// intentionally disables stencil-based HAM carving for this classification.
		const bool underwaterMaskPassBound = BindUnderwaterMaskPassResources(
			context,
			REX::W32::AsReal(underwaterMask.textureCopy),
			REX::W32::AsReal(underwaterMask.texture),
			REX::W32::AsReal(underwaterMask.RTV),
			REX::W32::AsReal(underwaterMask.SRVCopy),
			REX::W32::AsReal(depthCopy.depthSRV),
			useVRDynamicDepthNoStencilUnderwaterMask ? nullptr : REX::W32::AsReal(depthCopy.stencilSRV),
			underwaterMaskVariant);

		if (underwaterMaskPassBound) {
			context->PSSetShader(underwaterMaskPS, nullptr, 0);
			context->Draw(3, 0);
		}
	}

	UnbindUnderwaterMaskPassResources(context);

	if (deferVRDynamicDepthCopyPropagationForUnderwaterMask) {
		CS_GPU_PASS("Upscaling::DepthVRPropagate");
		CopyResourceIfNonAliased(context, REX::W32::AsReal(depthCopy.texture), REX::W32::AsReal(depth.texture));
	}
}

void Upscaling::RefreshSubmitStageUnderwaterMask()
{
	ZoneScoped;

	auto state = globals::state;
	auto renderer = globals::game::renderer;
	auto context = globals::d3d::context;
	auto deferred = globals::deferred;
	if (!state || !renderer || !context || !deferred || !deferred->linearSampler || !jitterCB || !upscaleRasterizerState || !upscaleBlendState) {
		return;
	}
	if (!IsVRSubmitStageUnderwaterMaskRefreshRelevant(state)) {
		return;
	}
	if (ShouldDeferVRProjectedMaskRepair(*this, state)) {
		return;
	}

	auto screenSize = state->screenSize;
	if (screenSize.x <= 0.0f || screenSize.y <= 0.0f) {
		return;
	}
	EnsureRuntimeResolutionStateCurrent();
	const bool vrRenderScaleActive = runtimeResolutionPlan.owner == ResolutionOwner::VRRenderScaleMode;
	if (!vrRenderScaleActive) {
		return;
	}
	const uint32_t inputEyeWidth = std::max<uint32_t>(1u, ClampPositiveDimension(runtimeResolutionPlan.engineRenderSize.x) / 2u);
	const uint32_t inputHeight = ClampPositiveDimension(runtimeResolutionPlan.engineRenderSize.y);
	if (!inputEyeWidth || !inputHeight) {
		return;
	}

	auto& depth = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
	auto& depthCopy = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN_COPY];
	auto& underwaterMask = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGET::kUNDERWATER_MASK];
	if (!depth.texture || !depthCopy.texture || !depthCopy.depthSRV ||
		!underwaterMask.texture || !underwaterMask.RTV) {
		return;
	}
	D3D11_TEXTURE2D_DESC underwaterMaskDesc{};
	if (!TryGetTexture2DDesc(REX::W32::AsReal(underwaterMask.texture), underwaterMaskDesc) || !underwaterMaskDesc.Width || !underwaterMaskDesc.Height) {
		return;
	}

	ID3D11VertexShader* fullscreenVS = nullptr;
	ID3D11PixelShader* underwaterMaskPS = nullptr;
	constexpr auto underwaterMaskVariant = UnderwaterMaskUpscaleVariant::RawDepthNoStencil;
	static bool loggedSubmitStageUnderwaterShaderFailure = false;
	try {
		fullscreenVS = GetUpscaleVS();
		underwaterMaskPS = GetUnderwaterMaskUpscalePS(underwaterMaskVariant);
	} catch (const std::exception& e) {
		LogWarnOnce(
			loggedSubmitStageUnderwaterShaderFailure,
			"[Upscaling] Submit-stage underwater mask refresh shader unavailable; skipping mask refresh",
			e);
		return;
	} catch (...) {
		LogWarnOnce(
			loggedSubmitStageUnderwaterShaderFailure,
			"[Upscaling] Submit-stage underwater mask refresh shader unavailable; skipping mask refresh");
		return;
	}
	if (!fullscreenVS || !underwaterMaskPS) {
		return;
	}

	CS_GPU_PASS("Upscaling::UnderwaterMaskRepairStandalone");

	context->IASetInputLayout(nullptr);
	context->IASetVertexBuffers(0, 0, nullptr, nullptr, nullptr);
	context->IASetIndexBuffer(nullptr, DXGI_FORMAT_UNKNOWN, 0);
	context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	context->VSSetShader(fullscreenVS, nullptr, 0);

	D3D11_VIEWPORT viewport = {};
	viewport.TopLeftX = 0.0f;
	viewport.TopLeftY = 0.0f;
	const float repairWidth = static_cast<float>(std::min<uint32_t>(underwaterMaskDesc.Width, inputEyeWidth));
	const float repairHeight = static_cast<float>(std::min<uint32_t>(underwaterMaskDesc.Height, inputHeight));
	viewport.Width = repairWidth;
	viewport.Height = repairHeight;
	viewport.MinDepth = 0.0f;
	viewport.MaxDepth = 1.0f;
	context->RSSetViewports(1, &viewport);

	context->RSSetState(upscaleRasterizerState.get());
	context->OMSetBlendState(upscaleBlendState.get(), nullptr, 0xffffffff);

	ID3D11SamplerState* samplers[] = { deferred->linearSampler };
	context->PSSetSamplers(0, ARRAYSIZE(samplers), samplers);

	JitterCB jitterData{};
	jitterData.jitter = jitter;
	UpdateDepthUpscaleKernelState(jitterData, IsUpscalingActive());
	jitterCB->Update(jitterData);
	auto bufferArray = jitterCB->CB();
	context->PSSetConstantBuffers(0, 1, &bufferArray);

	// The native pass can leave depth bound; release it before copying the depth source.
	context->OMSetRenderTargets(0, nullptr, nullptr);

	CopyResourceIfNonAliased(context, REX::W32::AsReal(depthCopy.texture), REX::W32::AsReal(depth.texture));
	const bool underwaterMaskPassBound = BindUnderwaterMaskPassResources(
		context,
		nullptr,
		nullptr,
		REX::W32::AsReal(underwaterMask.RTV),
		nullptr,
		REX::W32::AsReal(depthCopy.depthSRV),
		nullptr,
		underwaterMaskVariant);

	if (underwaterMaskPassBound) {
		context->PSSetShader(underwaterMaskPS, nullptr, 0);
		{
			CS_GPU_PASS("Upscaling::SubmitStageUnderwaterMask");
			context->Draw(3, 0);
		}
	}

	UnbindUnderwaterMaskPassResources(context);
}

void Upscaling::ApplySharpening()
{
	auto state = globals::state;
	if (!state)
		return;

	// A successful main-pass DLSS dispatch publishes this flag only when its
	// coherent output is in sharpenerTexture. If submit-stage DLSS owns output or
	// evaluation failed, there is nothing truthful to sharpen here. The old
	// main->intermediate->main fallback added a full compute pass and copy in those
	// cases and could mutate a non-DLSS/stale frame.
	if (!dlssUpscaleOutputInSharpenerTexture)
		return;

	CS_GPU_PASS("Upscaling::Sharpening");

	auto context = globals::d3d::context;
	auto renderer = globals::game::renderer;
	if (!context || !renderer || !sharpenerTexture)
		return;

	auto& main = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN];
	if (!main.texture || !sharpenerTexture->resource)
		return;

	// kMAIN may still be bound as an RTV. Validate first, then unbind only when a
	// finalized DLSS output is ready to be copied or sharpened into it.
	context->OMSetRenderTargets(0, nullptr, nullptr);

	const bool shouldApplySharpening = ShouldApplyDLSSSharpening();
	std::array<MotionSharpening::Region, 2> motionRegions{};
	uint32_t motionRegionCount = 0;
	ID3D11ShaderResourceView* motionSRV = nullptr;
	const uint32_t eyeCount = globals::game::isVR ? 2u : 1u;
	const uint32_t outputWidth = sharpenerTexture->desc.Width;
	const uint32_t outputHeight = sharpenerTexture->desc.Height;
	// This main-pass target is packed stereo; output ownership survives every motion fallback.
	if (outputWidth && outputHeight && outputWidth % eyeCount == 0) {
		const uint32_t outputEyeWidth = outputWidth / eyeCount;
		for (uint32_t eye = 0; eye < eyeCount; ++eye)
			motionRegions[eye].output = { eye * outputEyeWidth, 0, outputEyeWidth, outputHeight };
		motionRegionCount = eyeCount;
	}
	if (motionRegionCount && settings.motionAdaptiveRCAS && !ShouldResetHistoryThisFrame() &&
		!runtimeResolutionPlan.menuContextActive && !runtimeResolutionPlan.loadingMenuActive) {
		const auto renderSize = runtimeResolutionPlan.engineRenderSize;
		if (std::isfinite(renderSize.x) && std::isfinite(renderSize.y) &&
			renderSize.x >= eyeCount && renderSize.y >= 1.0f &&
			renderSize.x <= D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION && renderSize.y <= D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION) {
			const uint32_t inputEyeWidth = static_cast<uint32_t>(renderSize.x / eyeCount);
			const uint32_t inputHeight = static_cast<uint32_t>(renderSize.y);
			for (uint32_t eye = 0; eye < eyeCount; ++eye) {
				motionRegions[eye].source = { eye * inputEyeWidth, 0, inputEyeWidth, inputHeight };
				motionRegions[eye].sourceEye = motionRegions[eye].source;
			}
			motionSRV = REX::W32::AsReal(renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMOTION_VECTOR].SRV);
		}
	}
	if (!shouldApplySharpening ||
		!motionRegionCount ||
		!REX::W32::AsReal(main.UAV) ||
		!sharpenerTexture->srv ||
		!DispatchDLSSSharpener(*this, sharpenerTexture->srv.get(), REX::W32::AsReal(main.UAV), motionSRV,
			std::span<const MotionSharpening::Region>(motionRegions.data(), motionRegionCount))) {
		// Preserve DLSS output if the optional external sharpener is disabled or
		// unavailable. This copy is the required non-aliasing finalization path,
		// not an additional sharpening round trip.
		context->CopyResource(REX::W32::AsReal(main.texture), sharpenerTexture->resource.get());
	}

	if (globals::game::stateUpdateFlags)
		globals::game::stateUpdateFlags->set(RE::BSGraphics::ShaderFlags::DIRTY_RENDERTARGET);
}

void Upscaling::Main_UpdateJitter::thunk(RE::BSGraphics::State* a_state)
{
	globals::features::upscaling.ConfigureTAA();
	func(a_state);
	globals::features::upscaling.ConfigureUpscaling(a_state);
}

void Upscaling::Main_PostProcessing::thunk(RE::ImageSpaceManager* a_this, uint32_t a3, RE::RENDER_TARGET a_target, void* a_4, bool a_5)
{
	auto& upscaling = globals::features::upscaling;
#ifdef DEVBENCH_BRIDGE_ENABLED
	CSX::Diagnostics::ColourPipelineProbe::ServiceReadbacks(
		globals::d3d::context, globals::state ? globals::state->frameCount : 0);
	const auto captureStage = [&](CSX::Diagnostics::ColourPipelineProbe::Stage a_stage) {
		if (!CSX::Diagnostics::ColourPipelineProbe::WantsVendorCapture() ||
			a_target != RE::RENDER_TARGETS::kVR_FRAMEBUFFER || upscaling.GetRuntimeUpscaleMethod() != UpscaleMethod::kFSR)
			return;
		auto* renderer = globals::game::renderer;
		if (!renderer)
			return;
		const auto& target = renderer->GetRuntimeData().renderTargets[static_cast<std::uint32_t>(a_target)];
		const bool matchesMain = target.texture == renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN].texture;
		CSX::Diagnostics::ColourPipelineProbe::CaptureImageSpaceStage(a_stage,
			REX::W32::AsReal(target.texture), REX::W32::AsReal(target.SRV),
			REX::W32::AsReal(target.RTV), REX::W32::AsReal(target.UAV),
			static_cast<std::uint32_t>(a_target), matchesMain,
			"Upscaling::Main_PostProcessing::thunk", "at the original ImageSpace call boundary");
	};
#endif
	const auto runOriginal = [&] {
#ifdef DEVBENCH_BRIDGE_ENABLED
		auto& runtime = CSX::RenderMap::GetRuntime();
		auto* renderer = globals::game::renderer;
		const auto publication = globals::state ? globals::state->GetRenderTargetResourcePublicationGeneration() : 0;
		const bool activated = runtime.ActivatePostProcessingWindow(
			static_cast<std::uint32_t>(a_target), globals::state ? globals::state->frameCount : 0, publication);
		const auto source = renderer && runtime.IsCapturing() ? CSX::RenderMap::DescribeResource(
																	REX::W32::AsReal(renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN].texture)) :
		                                                        CSX::RenderMap::ResourceObservationInput{};
		const auto targetIndex = static_cast<std::uint32_t>(a_target);
		const auto destination = renderer && runtime.IsCapturing() && targetIndex < std::size(renderer->GetRuntimeData().renderTargets) ?
		                             CSX::RenderMap::DescribeResource(REX::W32::AsReal(renderer->GetRuntimeData().renderTargets[targetIndex].texture)) :
		                             CSX::RenderMap::ResourceObservationInput{};
		const auto transferScope = runtime.EnterPostProcessing(source, destination, targetIndex, publication);
		if (activated)
			runtime.CompleteWindowBootstrap(CSX::RenderMap::CapturePostProcessingBootstrap(globals::d3d::context));
#endif
#ifdef DEVBENCH_BRIDGE_ENABLED
		captureStage(CSX::Diagnostics::ColourPipelineProbe::Stage::ImageSpaceInput);
#endif
		func(a_this, a3, a_target, a_4, a_5);
#ifdef DEVBENCH_BRIDGE_ENABLED
		captureStage(CSX::Diagnostics::ColourPipelineProbe::Stage::ImageSpaceOutput);
#endif
	};

	upscaling.InvalidateFrameGenerationInputs();
	if (globals::game::isVR)
		upscaling.ReleaseVRGameEntryVendorWorkGatesIfConverged();
	auto upscaleMethod = upscaling.GetRuntimeUpscaleMethod();

	if (!upscaling.ApplyPendingPostLoadRuntimeReset(upscaleMethod)) {
		runOriginal();
		return;
	}

	const bool vendorMethodSelected = IsVendorUpscalingMethod(upscaleMethod);
	const bool loadingPresentationContextActive =
		globals::game::isVR &&
		IsVRLoadingPresentationContextActive(globals::state);
	const bool vrRenderScaleVisuallyActive = upscaling.IsVRRenderScaleModeLatched();
	const bool renderScalePresentationProtection =
		globals::game::isVR &&
		IsVRTransitionPresentationProtectionActive(upscaling, globals::state);
	// LoadingMenu opening intentionally suspends IsPerfModeActive. Treat both the
	// open menu and its post-close tail as presentation-only before evaluating the
	// generic vendor fallback; otherwise render-scale can dispatch a full-sized
	// DLSS/FSR output through its reduced kMAIN during the first loading frame.
	const bool menuPresentationContext =
		vendorMethodSelected &&
		globals::game::isVR &&
		(vrRenderScaleVisuallyActive || renderScalePresentationProtection) &&
		loadingPresentationContextActive;
	const bool vendorDynamicResolutionActive =
		vendorMethodSelected &&
		upscaling.IsUpscalingActive() &&
		!vrRenderScaleVisuallyActive;
	const bool presentationUpscalingActive = upscaling.IsPresentationUpscalingActive();
	const bool submitPathDisabledForVendor =
		vendorMethodSelected &&
		globals::game::isVR &&
		!menuPresentationContext &&
		!upscaling.IsPerfModeActive() &&
		!IsVRRenderScaleSubmitPathEnabled();
	if (submitPathDisabledForVendor) {
		// Fixed-resolution vendor transitions still require submit-time stereo
		// validation before their native physical contract can become stable.
		if (upscaling.GetVRNativeRestorePresentationGuardActiveEpoch() != 0 &&
			!globals::features::vr.InstallSubmitHook()) {
			runOriginal();
			return;
		}

		upscaling.PrepareFrameGenerationInputs();

		upscaling.PerformUpscaling();

		const uint32_t currentFrame = globals::state ? globals::state->frameCount : 0u;
		const bool vendorDispatchCompleted =
			currentFrame != 0 &&
			upscaling.vrMainPassVendorDispatchCompletedFrame.load(
				std::memory_order_acquire) == currentFrame;
		if (!vendorDispatchCompleted) {
			// A fixed DLAA/FSR-AA frame without a ready provider must retain
			// Skyrim's temporal fallback. Disabling it here exposes the raw frame
			// that users report as persistent shimmer/flicker during gated loads.
			runOriginal();
			return;
		}

		if (upscaleMethod == UpscaleMethod::kDLSS)
			upscaling.ApplySharpening();

		auto imageSpaceManager = RE::ImageSpaceManager::GetSingleton();
		GET_INSTANCE_MEMBER(BSImagespaceShaderISTemporalAA, imageSpaceManager);

		BSImagespaceShaderISTemporalAA->taaEnabled = false;
		runOriginal();
		BSImagespaceShaderISTemporalAA->taaEnabled = false;
		return;
	}

	if (menuPresentationContext && !presentationUpscalingActive) {
		// The submit hook supplies a full-size stretch target while the existing
		// direct-layer transaction keeps recognized LoadingMenu text at final HMD
		// resolution and retains the complete framebuffer as its safe fallback.
		// IsPerfModeActive is false by design here, so key installation to the
		// latched render-scale contract as well.
		if (vrRenderScaleVisuallyActive || upscaling.IsPerfModeActive())
			globals::features::vr.InstallSubmitHook();

		upscaling.PrepareFrameGenerationInputs();

		auto imageSpaceManager = RE::ImageSpaceManager::GetSingleton();
		GET_INSTANCE_MEMBER(BSImagespaceShaderISTemporalAA, imageSpaceManager);

		upscaling.PrepareFullResolutionPostProcessing();
		BSImagespaceShaderISTemporalAA->taaEnabled = false;
		runOriginal();
		BSImagespaceShaderISTemporalAA->taaEnabled = false;
		upscaling.PrepareFullResolutionPostProcessing();
		return;
	}

	if (presentationUpscalingActive) {
		globals::features::vr.InstallSubmitHook();

		upscaling.PrepareFrameGenerationInputs();

		upscaling.UpdateHistoryResetState(upscaleMethod);
		upscaling.LatchHistoryResetForCurrentFrame();
		upscaling.CaptureSubmitTemporalSnapshot();

		auto imageSpaceManager = RE::ImageSpaceManager::GetSingleton();
		GET_INSTANCE_MEMBER(BSImagespaceShaderISTemporalAA, imageSpaceManager);

		static bool loggedSubmitStageUnderwaterRefreshException = false;
		try {
			upscaling.RefreshSubmitStageUnderwaterMask();
		} catch (const std::exception& e) {
			upscaling.UnbindUpscalingResources();
			LogWarnOnce(
				loggedSubmitStageUnderwaterRefreshException,
				"[Upscaling] Submit-stage underwater mask refresh threw; skipping mask refresh",
				e);
		} catch (...) {
			upscaling.UnbindUpscalingResources();
			LogWarnOnce(
				loggedSubmitStageUnderwaterRefreshException,
				"[Upscaling] Submit-stage underwater mask refresh threw; skipping mask refresh");
		}

		BSImagespaceShaderISTemporalAA->taaEnabled = false;
		runOriginal();
		BSImagespaceShaderISTemporalAA->taaEnabled = false;

		upscaling.ApplyDynamicResolutionState(globals::game::graphicsState);
		return;
	}

	upscaling.PrepareFrameGenerationInputs();

	// Preserve the normal full color-upscaling path in VR even when submit-stage
	// presentation is inactive. A former depth-only early return here skipped
	// the vendor dispatch and produced periodic lighting/shadow corruption with
	// OCU ASW.
	if (upscaleMethod != UpscaleMethod::kNONE && upscaleMethod != UpscaleMethod::kTAA) {
		upscaling.PerformUpscaling();
	} else {
		upscaling.PrepareMainFullResolutionNeuralFrame();
		if (globals::game::isVR)
			upscaling.UpscaleDepth();
	}

	if (upscaleMethod == UpscaleMethod::kDLSS)
		upscaling.ApplySharpening();

	auto imageSpaceManager = RE::ImageSpaceManager::GetSingleton();
	GET_INSTANCE_MEMBER(BSImagespaceShaderISTemporalAA, imageSpaceManager);

	if (upscaleMethod == UpscaleMethod::kNONE) {
		// Keep vanilla TAA/water stabilization state untouched when no upscaler is active.
		runOriginal();
		return;
	}

	const bool restoreDynamicResolution = vendorDynamicResolutionActive;
	if (restoreDynamicResolution)
		upscaling.PrepareFullResolutionPostProcessing();

	BSImagespaceShaderISTemporalAA->taaEnabled = upscaleMethod == UpscaleMethod::kTAA;
	runOriginal();

	BSImagespaceShaderISTemporalAA->taaEnabled = false;

	if (restoreDynamicResolution)
		upscaling.ApplyDynamicResolutionState(globals::game::graphicsState);
}

void Upscaling::SetScissorRect::thunk(RE::BSGraphics::Renderer* This, int a_left, int a_top, int a_right, int a_bottom)
{
	auto viewport = globals::game::graphicsState;
	auto& runtimeData = viewport->GetRuntimeData();

	const bool vrNativeLayoutSubmitProtectedTarget = globals::game::isVR && IsCurrentRenderTargetVRNativeLayoutSubmitProtectedTexture();
	if (!runtimeData.dynamicResolutionLock && !vrNativeLayoutSubmitProtectedTarget) {
		a_left = static_cast<int>(a_left * runtimeData.dynamicResolutionWidthRatio);
		a_right = static_cast<int>(a_right * runtimeData.dynamicResolutionWidthRatio);

		a_top = static_cast<int>(a_top * runtimeData.dynamicResolutionHeightRatio);
		a_bottom = static_cast<int>(a_bottom * runtimeData.dynamicResolutionHeightRatio);
	}

	func(This, a_left, a_top, a_right, a_bottom);
}

void Upscaling::Main_RenderPrecipitation::thunk()
{
	RunWithDynamicResolutionLocked([&]() {
		func();
	});
}

void Upscaling::BSFaceGenManager_UpdatePendingCustomizationTextures::thunk()
{
	// Native rendering has no dynamic-resolution transform to suppress. Avoid
	// perturbing FaceGen's texture update state when upscaling is disabled.
	if (globals::features::upscaling.GetUpscaleMethod() == UpscaleMethod::kNONE) {
		func();
		return;
	}

	RunWithDynamicResolutionLocked([&]() {
		func();
	});
}
