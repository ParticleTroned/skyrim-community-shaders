"""Exercise production Stabilizer queries during target recreation and recovery."""

from pathlib import Path
import re
import unittest

from grass_draw_lifecycle_test import compile_fixture
from skylighting_settings_test import block


ROOT = Path(__file__).resolve().parents[1]


def definition(source: str, signature: str) -> str:
    match = re.search(re.escape(signature) + r"[^;{]*\{", source)
    if match is None:
        raise ValueError(f"Missing definition: {signature}")
    return block(source[match.start():], signature)


def renderdoc_check(source):
    header = (ROOT / "src/Features/Upscaling/Detail/RenderDoc.h").read_text(encoding="utf-8")
    declaration = next(line for line in header.splitlines() if "bool IsRenderDocUpscalingBlocked(" in line)
    return declaration + "\n" + definition(source, "bool IsRenderDocUpscalingBlocked(")


def build_fixture(source: str) -> str:
    def host(unit):
        return (ROOT / "src/Features/Upscaling" / unit).read_text(encoding="utf-8")

    declarations = ""
    renderdoc = (ROOT / "src/Features/RenderDoc.h").read_text(encoding="utf-8")
    compatibility = ("namespace globals::features { struct RenderDoc {\n"
                     "bool enableRenderDocCapture = false, renderDocModule = false, upscalingCompatible = false;\n" +
                     definition(renderdoc, "bool ShouldBlockUpscaling()") + "\n" +
                     definition(renderdoc, "bool IsUpscalingCompatible()") +
                     "\n} renderDoc; }\n" +
                     renderdoc_check(source))
    queries = "\n".join(definition(host(unit), signature) for unit, signature in (
        ("VRStabilizer.cpp", "bool Upscaling::IsVRFpsStabilizerSyncActive()"),
        ("VRMenuPresentation.cpp", "bool IsLoadingMenuPhysicallyOpen("),
        ("VRMenuPresentation.cpp", "bool IsLoadingTransitionTailActive("),
        ("VRMenuPresentation.cpp", "bool HasStableVRStartupDestination("),
        ("VRMenuPresentation.cpp", "bool IsVRLoadingPresentationTailActive("),
        ("VRMenuPresentation.cpp", "bool IsFrameTailActive("),
        ("VRMenuPresentation.cpp", "bool HasPendingVRLoadingMenuTail("),
        ("VRMenuPresentation.cpp", "bool IsVRMenuPresentationTailActive("),
        ("VRMenuPresentation.cpp", "bool HasCompletedVRWorldFrameAfterLatestLoad("),
        ("VRMenuPresentation.cpp", "bool IsExplicitSettingsVRRenderScaleTransitionOrigin("),
        ("VRMenuPresentation.cpp", "bool IsVRRenderScaleRelatchSensitiveContextActive("),
        ("VRMenuPresentation.cpp", "bool ShouldDeferExplicitVRRenderScaleRelatch("),
        ("VRMenuPresentation.cpp", "VRVendorRelatchPolicy::StabilizerSyncOwner GetVRFpsStabilizerSyncOwnerLocked("),
        ("VRMenuPresentation.cpp", "std::optional<VRVendorRelatchPolicy::StabilizerSyncOwner> GetReadyVRFpsStabilizerSyncOwner("),
        ("VRMenuPresentation.cpp", "std::optional<VRVendorRelatchPolicy::StabilizerSyncOutcome> GetVRFpsStabilizerSyncOutcomeLocked("),
        ("VRMenuPresentation.cpp", "bool HasTerminalVRFpsStabilizerFallbackForCurrentLoad("),
        ("VRMenuPresentation.cpp", "bool HasUnresolvedVRFpsStabilizerSyncForCurrentLoad("),
        ("VRCompositor.cpp", "bool Upscaling::IsVRPostLoadCompositorHoldOwnedByLoadingSerial("),
        ("VRMenuPresentation.cpp", "bool Upscaling::IsVRStartupRenderScaleRequest("),
        ("VRMenuPresentation.cpp", "uint64_t Upscaling::GetVRStartupActivationBudgetMs("),
        ("VRMenuPresentation.cpp", "bool Upscaling::IsVRStartupWorldReady("),
        ("VRMenuPresentation.cpp", "bool Upscaling::IsVRStartupActivationSafe("),
        ("VRMenuPresentation.cpp", "bool Upscaling::CanContinueVRStartupSubmitMasks("),
        ("VRMenuPresentation.cpp", "void Upscaling::ObserveVRStartupDestination("),
        ("VRMenuPresentation.cpp", "bool Upscaling::CanActivateVRRenderScaleDuringStartupGrace("),
        ("VRRenderScaleTransitions.cpp", "bool IsBufferedVRFpsStabilizerDoorHandoff("),
        ("VRRenderScaleTransitions.cpp", "bool Upscaling::CanCorrectVRStabilizerTarget("),
        ("VRMenuPresentation.cpp", "bool UsesVRRenderScaleStartupActivationProtection("),
        ("VRMenuPresentation.cpp", "bool CanActivateVRRenderScaleRuntime("),
        ("VRRenderScalePolicy.cpp", "bool IsVendorUpscalingMethod("),
        ("VRRenderScalePolicy.cpp", "bool Upscaling::IsVRRenderScaleDesiredProfilePhysicallyConverged("),
        ("VRRenderScalePolicy.cpp", "bool Upscaling::IsPerfModeActive()"),
        ("VRMenuPresentation.cpp", "bool CanStartVRRenderScaleRuntime("),
        ("VRMenuPresentation.cpp", "bool ShouldBlockVRRenderScaleBootLatchForPendingWork("),
        ("VRRenderScalePolicy.cpp", "bool Upscaling::TryGetPerfModeOpenVRRenderTargetSize(")))
    preparation = definition(host("Detail/VRTargets.h"), "struct VREngineTargetRecreateCheckpointContext") + ";\n"
    preparation += definition(host("VRRenderScaleResources.cpp"), "bool Upscaling::OwnsVRRecreationCheckpoint(")
    preparation += definition(host("VRRenderScaleResources.cpp"), "void Upscaling::CaptureVREngineTargetGenerationPreparation(")
    recovery = definition(host("VRRenderScaleRecovery.cpp"), "void Upscaling::PrepareVRRenderScalePostLoadRecovery(")
    recovery += definition(host("VRRenderScaleRecovery.cpp"), "bool Upscaling::TryResumeVRRenderScalePresentationLocked(")
    recovery += definition(host("VRVendorLifecycle.cpp"), "VRVendorRelatchPolicy::SaveLoadRetention Upscaling::TryRetainVendorForCompletedSaveLoad(")
    callback = definition(source, "struct BSOpenVR_GetRenderTargetSize") + ";\n"
    return (PRELUDE + declarations + compatibility + FIXTURE + queries + preparation + callback +
            RECOVERY_DEPENDENCIES + recovery + CHECKS)


PRELUDE = r'''
#include <atomic>
#include <chrono>
#include <cstdint>
#include <future>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>
#include "Features/Upscaling/VRStartupRenderTargetSize.h"
#include "Features/Upscaling/VRLoadingState.cpp"
using UpscalingDetail::VRLoadingState;
bool injectedRenderDoc = false;
bool IsRenderDocDllLoaded(bool) { return injectedRenderDoc; }
'''

FIXTURE = r'''
using namespace std::chrono_literals;
struct State {
    uint32_t frameCount = 200, lastCompletedWorldRenderFrame = 199, lastWorldRenderFrame = 199;
    bool pendingPostLoadRuntimeReset = false, safeMode = false, isLoadingMenuOpen = false;
    static constexpr uint32_t kSaveLoadSafeModeGraceFrames = 30;
    std::atomic_uint32_t saveLoadSafeModeEndFrame{0}, worldLoadTransitionEndFrame{0};
    bool IsEngineSaveLoadActivityActive() const { return false; }
    bool engineIdle = true, worldLoad = false;
    bool IsEngineSaveLoadKnownIdle() const { return engineIdle; }
    bool IsWorldLoadTransitionActive() const { return worldLoad; }
    bool IsSaveLoadSafeModeActive() const { return safeMode; }
    void ExtendSaveLoadSafeMode(uint32_t frame, uint32_t grace) { saveLoadSafeModeEndFrame = frame + grace; }
} fixtureState;
namespace globals {
State* state = &fixtureState;
namespace game {
    struct UI { bool IsMenuOpen(int) const { return fixtureState.isLoadingMenuOpen; } };
    UI* ui = nullptr;
}
}
namespace magic_enum { constexpr std::string_view enum_name(auto) { return {}; } }
namespace logger {
template<class... T> void debug(const char*, T...) {}
template<class... T> void info(const char*, T...) {}
}
namespace VRFpsStabilizer { bool loaded = true; bool IsLoaded() { return loaded; } }
namespace RE { struct BSOpenVR {}; struct LoadingMenu { static constexpr int MENU_NAME = 1; }; }
namespace REL {
template<class F> struct Relocation {
    F* target = nullptr;
    template<class... Args> auto operator()(Args... args) { return target(args...); }
};
}
std::optional<VRLoadingState> fixtureLoading(std::in_place);
VRLoadingState& GetVRLoadingState() { return *fixtureLoading; }
void RebuildLoading(uint32_t closeFrame = 100) {
    fixtureLoading.emplace();
    const auto owner = GetVRLoadingState().LockSerial();
    (void)GetVRLoadingState().BeginLoad(owner, 1, VRLoadingState::OpenEvidence::MenuEvent);
    (void)GetVRLoadingState().CloseLoad(owner, closeFrame, 1000, true);
}
void OpenFixtureLoading() {
    const auto owner = GetVRLoadingState().LockForQuery();
    (void)GetVRLoadingState().BeginLoad(owner, 1, VRLoadingState::OpenEvidence::MenuEvent);
}
void AdvanceFixtureLoading() {
    const auto owner = GetVRLoadingState().LockForQuery();
    const auto close = GetVRLoadingState().CloseFrame();
    (void)GetVRLoadingState().BeginLoad(owner, 1, VRLoadingState::OpenEvidence::MenuEvent);
    (void)GetVRLoadingState().CloseLoad(owner, close, 1000, true);
}
void StampFixtureLoadingClose(uint32_t frame) {
    const auto owner = GetVRLoadingState().LockForQuery();
    (void)GetVRLoadingState().CloseLoad(owner, frame, 1000, true);
}
uint64_t g_vrLoadingMenuEdgeGeneration = 1;
constexpr uint32_t kVRFpsStabilizerIdentitySyncFallbackFrames = 30;
thread_local bool g_vrNativeRenderTargetRecreateOverrideActive = false;
bool physicalMenuOpen = false, replaceOwnerDuringSample = false, throwDuringPreparation = false;
bool throwDuringProviderCheck = false;
bool enableSyncDuringSnapshot = false;
bool raceMenuOpen = false, raceMenuTail = false, otherMenu = false, doorHandoff = false;
std::function<void()> duringProviderCheck;
std::function<void()> duringHistoryReset;
uint32_t playerCell = 1;
struct VRStabilizerSyncCompletion {
    VRVendorRelatchPolicy::StabilizerSyncOwner owner;
    VRVendorRelatchPolicy::StabilizerSyncOutcome outcome;
};
std::optional<VRStabilizerSyncCompletion> g_vrStabilizerSyncCompletion;
bool IsLoadingMenuContextActive() { return physicalMenuOpen; }
std::atomic_uint64_t g_vrStableStartupLoadingSerial{0};
std::atomic_uint32_t g_vrLoadingTransitionTailEndFrame{0}, g_vrMenuPresentationTailEndFrame{0};
std::atomic_uint32_t g_vrLoadingMenuPresentationTailEndFrame{0};
constexpr uint32_t kVRCellTransitionPresentationTailFrames = 4;
bool IsCellTransitionTailActive(const State*, uint32_t) { return false; }
bool IsSaveLoadTransitionContextActive(const State* state) { return state && state->worldLoad; }
bool IsMainOrLoadingMenuContextActive() { return physicalMenuOpen; }
bool IsVRLoadingPresentationContextActive(const State*) { return physicalMenuOpen; }
bool IsMainMenuContextActive() { return false; }
bool IsNonLoadingVRMenuPresentationContextActive() { return otherMenu; }
bool IsVRMenuPresentationContextActive() { return otherMenu; }
bool IsRaceSexMenuContextActive(void*) { return raceMenuOpen; }
bool IsVRRaceSexMenuEventContextActive(const State*) { return raceMenuTail; }
uint64_t tickMs = 0;
uint64_t GetTickCount64() { return tickMs; }
bool IsSaveLoadMutationContextActive(const State* state) {
    return state->pendingPostLoadRuntimeReset || state->safeMode || state->worldLoad;
}
bool HasCompletedVRWorldFrameAfterLatestLoad(const State*);
uint32_t GetVRPlayerCellFormID() {
    if (replaceOwnerDuringSample) {
        const auto lock = GetVRLoadingState().LockSerial();
        ++g_vrLoadingMenuEdgeGeneration;
        (void)GetVRLoadingState().BeginLoad(lock, 1, VRLoadingState::OpenEvidence::MenuEvent);
        (void)GetVRLoadingState().CloseLoad(lock, 180, 1000, true);
    }
    return playerCell;
}
enum class DynamicResolutionOverride { ForceDisabled };
bool dynamicResolutionDisabled = false;
bool SetDynamicResolutionOverrideForUpscaling(DynamicResolutionOverride) {
    dynamicResolutionDisabled = true;
    return true;
}
struct VREngineTargetGenerationSnapshot;
struct Upscaling {
    VREngineTargetGenerationSnapshot CaptureVREngineTargetGeneration();
    void NeutralizeReleasedDeferredTargetSnapshots(VREngineTargetGenerationSnapshot&);
    static void CaptureVREngineTargetGenerationPreparation(void*);
    enum class UpscaleMethod { kNONE, kTAA, kDLSS, kFSR };
    enum class VRRenderScaleMemoryTrimReason { None, PostLoad };
    enum class VRRenderScaleTransitionState { Active, Stabilizing };
    enum class VRUpscalingTransitionOrigin { CSMenu, VRAPI, PostLoadSync, RecoveryRelatch };
    enum class VRPostLoadCompositorHoldState { Idle, Armed, Holding };
    enum class VRPostLoadCompositorHoldRoute { None, MainMenuLoad, InGameLoad, RenderTransition };
    struct VRRenderScaleDesiredProfile {
        VRUpscalingTransitionOrigin origin = VRUpscalingTransitionOrigin::CSMenu;
        uint64_t transitionEpoch = 4, stabilizerDoorHandoffSerial = 0;
        bool directMenuEdit = false, stabilizerDoorHandoff = false;
        UpscaleMethod method = UpscaleMethod::kDLSS;
        uint32_t qualityMode = 3, dlssPreset = 2;
        bool pending = true, perfModeEnabled = true, fsr4RuntimeEnabled = false;
        bool HasPendingSettings() const { return pending; }
    };
    bool CanCorrectVRStabilizerTarget(const VRRenderScaleDesiredProfile&, VRUpscalingTransitionOrigin) const;
    struct VRRenderScaleCommonTargetOffer {};
    struct VRRenderScaleProfileSnapshot {
        uint64_t transitionEpoch = 4;
        UpscaleMethod method = UpscaleMethod::kDLSS;
        uint32_t qualityMode = 3, contractGeneration = 1, resources = 1;
        bool fsr4RuntimeEnabled = false;
    };
    struct Recovery {
        bool active = true;
        uint64_t recoveryEpoch = 3, transitionEpoch = 4, loadingSerial = 1;
        bool cleanupArmed = false, trimArmed = false, trimCompleted = false;
        bool trimSucceeded = false, cleanupDrained = false;
        uint32_t admissionWaitStartFrame = 0;
        uint32_t startFrame = 100;
        bool engineTargetCreateEntered = false;
    };
    struct MemoryTrim {
        bool pending = false, lastSucceeded = true;
        VRRenderScaleMemoryTrimReason reason = VRRenderScaleMemoryTrimReason::None;
        uint64_t ownerEpoch = 0;
    };
    struct {
        Recovery postLoadRecovery;
        VRRenderScaleProfileSnapshot stable, applied;
        MemoryTrim memoryTrim;
        uint32_t revision = 0;
        VRRenderScaleTransitionState state = VRRenderScaleTransitionState::Active;
    } vrRenderScaleTransitionController;
    std::recursive_mutex perfModeRenderTargetRecreateQueueMutex;
    mutable std::mutex vrRenderScaleTransitionControllerMutex;
    std::atomic_uint32_t vrRenderScaleMemoryReliefEndFrame{0}, vrRenderScaleMemoryReliefCleanEyeMask{0};
    std::atomic_bool vrRenderScaleMemoryReliefLogged{false};
    unsigned providerChecks = 0, cleanupCalls = 0;
    bool preservedIntermediates = false, providerReady = true;
    bool resumeArmed = false, protectionReset = false, deferLifecycle = false;
    std::atomic_uint64_t vrRenderScalePostMutationSerializationEpoch{4};
    std::atomic_uint64_t vrRenderScaleUnresolvedPhysicalMutationEpoch{0};
    std::atomic_bool perfModeRenderTargetRecreateInProgress{false};
    bool TryResumeVRRenderScalePresentationLocked(uint64_t);
    auto GetVRRenderScaleTransitionSnapshot() const {
        if (enableSyncDuringSnapshot) {
            const std::scoped_lock lock(vrFpsStabilizerSessionConfigMutex);
            vrFpsStabilizerSessionConfig.upscalingSwitchingEnabled = true;
        }
        return vrRenderScaleTransitionController;
    }
    bool IsSubmitStageDeviceLost() const { return false; }
    template<class Controller, class Boot>
    bool IsVRRenderScalePhysicalVendorContractExact(const Controller&, const Boot&, UpscaleMethod) const { return true; }
    bool IsVRRenderScalePhysicalContractConverged(UpscaleMethod method, uint32_t quality, bool = false) const {
        return perfMode.boot.method == method && perfMode.boot.qualityMode == quality;
    }
    bool IsVRRenderScaleDesiredProfilePhysicallyConverged(const VRRenderScaleDesiredProfile&) const;
    static uint32_t ClampDLSSPresetUInt(uint32_t preset) { return preset; }
    struct Comparison { bool exact; };
    static Comparison CompareVRRenderScaleResourceKeys(unsigned a, unsigned b) { return {a == b}; }
    unsigned BuildVRRenderScaleResourceKey(const VRRenderScaleProfileSnapshot&) const { return liveKey; }
    unsigned liveKey = 1;
    VRRenderScaleDesiredProfile desiredProfile;
    VRRenderScaleDesiredProfile GetPendingVRRenderScaleDesiredProfile() const { return desiredProfile; }
    bool ShouldDeferVRVendorLifecycleMutation() const { return deferLifecycle; }
    void SetVRRenderScaleTransitionState(VRRenderScaleTransitionState state, const char*) {
        vrRenderScaleTransitionController.state = state;
    }
    void ArmSubmitStageVendorResumeCooldown(uint32_t) { resumeArmed = true; }
    void ResetVRPostLoadPresentationProtectionLocked() { protectionReset = true; }
    void PrepareVRRenderScalePostLoadRecovery(uint64_t);
    bool HasTruthfulStableVRVendorResources(const VRRenderScaleProfileSnapshot&, bool = true);
    bool IsVRRenderScaleMemoryReliefActive() const { return false; }
    bool CanAdmitVRIntermediateRetirement(uint64_t) const { return true; }
    void ApplyVRRenderScaleMemoryReliefTransitionCleanup(const char*, bool preserve) {
        ++cleanupCalls;
        preservedIntermediates = preserve;
    }
    void ServiceVRIntermediateTextureCleanup(bool) {}
    bool ArmVRRenderScaleMemoryTrim(uint64_t epoch, VRRenderScaleMemoryTrimReason reason) {
        vrRenderScaleTransitionController.memoryTrim = {false, true, reason, epoch};
        return true;
    }
    bool HasPendingVRRenderScaleMemoryTrim() const { return false; }
    void ServiceVRRenderScaleMemoryTrim(const char*) {}
    void SampleVRRenderScaleMemory(bool, const char*) {}
    bool HasPendingVRIntermediateTextureCleanup() const { return false; }
    struct Boot {
        bool valid = true;
        uint32_t renderEyeWidth = 500, renderEyeHeight = 600, qualityMode = 3, generation = 1, dlssPreset = 2;
        bool submitStageVendorAllowed = true;
        UpscaleMethod method = UpscaleMethod::kDLSS;
    };
    struct Settings { bool fsr4RuntimeEnable = false; } settings;
    struct PerfMode {
        Boot boot;
        const Boot& GetBootSnapshot() const { return boot; }
        bool IsActive(const Settings&, UpscaleMethod) const { return true; }
        bool HasRestartRequiredChange() const { return false; }
        bool TryGetOpenVRRenderTargetSize(const Settings&, UpscaleMethod, uint32_t& width, uint32_t& height, bool, uint32_t) {
            width = boot.renderEyeWidth;
            height = boot.renderEyeHeight;
            return true;
        }
    } perfMode;
    bool loaded = true, latched = true;
    struct Config {
        bool fileReadable = true, upscalingSwitchingEnabled = true, hasProfiles = true;
        bool HasAnyUpscalingProfile() const { return hasProfiles; }
    };
    mutable Config vrFpsStabilizerSessionConfig;
    mutable std::mutex vrFpsStabilizerSessionConfigMutex;
    void InitializeVRFpsStabilizerSessionConfig() const {}
    bool IsVRFpsStabilizerSyncActive() const;
    bool HasVRNativeRestoreGuardEpoch() const { return vrNativeRestorePresentationGuardEpoch.load() != 0; }
    bool IsVRRelatchQueued() const { return pendingPerfModeRenderTargetRecreate.load(); }
    bool IsPerfModeRenderTargetRecreateInProgress() const { return perfModeRenderTargetRecreateInProgress.load(); }
    bool OwnsVRRecreationCheckpoint(uint64_t recoveryEpoch, uint64_t transitionEpoch, uint64_t loadingSerial) const;
    bool IsPerfModeActive() const;
    UpscaleMethod configuredMethod = UpscaleMethod::kDLSS;
    std::atomic_uint32_t submitStageVendorResumeFrame{0};
    std::atomic<VRPostLoadCompositorHoldState> vrPostLoadCompositorHoldState{VRPostLoadCompositorHoldState::Holding};
    std::atomic<VRPostLoadCompositorHoldRoute> vrPostLoadCompositorHoldRoute{VRPostLoadCompositorHoldRoute::InGameLoad};
    std::atomic_uint64_t vrPostLoadCompositorHoldLoadingSerial{1};
    std::atomic_bool vrPostLoadCompositorHoldLoadingMenuClosed{true};
    std::atomic_uint64_t vrPostLoadCompositorHoldStartTickMs{0}, vrStartupRenderScaleActivationEpoch{0};
    uint64_t targetEpoch = 4;
    bool IsVRRenderScaleTransitionEpochCurrent(uint64_t epoch) const { return targetEpoch == epoch; }
    bool IsVRInitialLoadPresentationProtectionActive() const { return !protectionReset; }
    bool IsVRPostLoadCompositorHoldActive() const { return vrPostLoadCompositorHoldState != VRPostLoadCompositorHoldState::Idle; }
    uint32_t vrIntermediateTextureGeneration = 1;
    bool IsVRPostLoadCompositorHoldOwnedByLoadingSerial(uint64_t) const noexcept;
    static uint64_t GetVRPostLoadCompositorHoldHardDeadlineMilliseconds(VRPostLoadCompositorHoldRoute) { return 6500; }
    bool IsVRStartupRenderScaleRequest(uint64_t) const noexcept;
    uint64_t GetVRStartupActivationBudgetMs(uint64_t) const noexcept;
    struct ReleasedStartupMask { uint64_t transitionEpoch, loadingSerial; uint32_t generation; } vrReleasedStartupMask{};
    mutable std::mutex vrPostLoadCompositorHoldMutex;
    VRRenderScaleTransitionState ReadVRRenderScaleState() const { return vrRenderScaleTransitionController.state; }
    bool IsVRStartupWorldReady(uint64_t, uint64_t) const;
    bool CanContinueVRStartupSubmitMasks() const;
    VRVendorRelatchPolicy::StartupDestination vrStartupDestination;
    void ObserveVRStartupDestination();
    bool IsVRStartupActivationSafe(uint64_t) const;
    bool CanActivateVRRenderScaleDuringStartupGrace(uint64_t = 0) const;
    VRVendorRelatchPolicy::SaveLoadRetention TryRetainVendorForCompletedSaveLoad(UpscaleMethod, uint64_t);
    bool IsRenderScaleModeRequested() const { return true; }
    bool GetVRRenderScaleModeRequested() const { return true; }
    uint32_t GetEffectiveUpscalingQualityMode() const { return 3; }
    bool dispatchReady = true;
    bool CanDispatchExistingVRVendorEvaluation(UpscaleMethod) const { return dispatchReady; }
    void RequestHistoryReset() { if (duringHistoryReset) duringHistoryReset(); }
    std::atomic_uint32_t pendingVRFpsStabilizerSyncFrame{0};
    std::atomic_bool pendingPerfModeRenderTargetRecreate{false};
    std::atomic_bool postLoadRuntimeResetPending{false};
    std::atomic_bool perfModeAllowBootLatchCreate{false};
    std::atomic_uint32_t vrRenderScaleNextContractGeneration{1};
    std::atomic_uint64_t vrNativeRestorePresentationGuardEpoch{0};
    bool IsVRRenderScaleModeLatched() const { return latched; }
    bool HasPendingVRUpscalingTransition() const { return false; }
    bool IsVRNativeRestorePresentationGuardActive() const { return false; }
    bool IsOpenCompositeUpscalingBlocked() const { return false; }
    bool IsVRStartupNativeFallbackRestartRequired() const { return false; }
    UpscaleMethod GetConfiguredUpscaleMethodForTransition() const { return configuredMethod; }
    UpscaleMethod GetUpscaleMethod() const { return configuredMethod; }
    void RecordTrueHMDRenderTargetSize(uint32_t, uint32_t) {}
    bool ConsumePerfModeBootLatchCreate() { return perfModeAllowBootLatchCreate.exchange(false); }
    bool TryGetPerfModeOpenVRRenderTargetSize(uint32_t&, uint32_t&, bool);
    void DecideStartupRenderTargetSize(uint32_t w, uint32_t h) {
        startupRenderTargetSize.Decide(startupTargets, w, h, w / 2, h / 2);
    }
    bool startupTargets = false;
    VRStartupRenderTargetSize startupRenderTargetSize;
};
bool DeferVRPerfModeBootLatchForPendingDLSS(const Upscaling&) { return false; }
bool IsCurrentVRFpsStabilizerDoorHandoff(const Upscaling&, uint64_t) { return doorHandoff; }
bool IsVRRenderScaleAppliedVendorContractExact(const auto& controller, const auto& boot, Upscaling::UpscaleMethod method) {
    return controller.applied.method == method && boot.method == method && boot.submitStageVendorAllowed;
}
namespace globals::features { Upscaling upscaling; }
struct VREngineTargetGenerationSnapshot {};
struct VREngineTargetGenerationDelta {};
struct VRRenderScaleCommonTargetReclaimResult {};
VREngineTargetGenerationSnapshot Upscaling::CaptureVREngineTargetGeneration() {
    if (throwDuringPreparation) throw std::runtime_error("snapshot failed");
    return {};
}
void Upscaling::NeutralizeReleasedDeferredTargetSnapshots(VREngineTargetGenerationSnapshot&) {}
VREngineTargetGenerationDelta PrepareVREngineTargetGenerationDelta(const VREngineTargetGenerationSnapshot&) { return {}; }
constexpr uint32_t kVRRenderScaleMemoryReliefFrames = 60;
bool HasPendingVRVendorRuntimeReset(const Upscaling&, Upscaling::UpscaleMethod) { return false; }
'''

RECOVERY_DEPENDENCIES = r'''
bool Upscaling::HasTruthfulStableVRVendorResources(const VRRenderScaleProfileSnapshot&, bool) {
    ++providerChecks;
    // Provider texture validation queries presentation eligibility on the same thread.
    const bool presentationActive = IsPerfModeActive();
    if (duringProviderCheck) duringProviderCheck();
    if (throwDuringProviderCheck) throw std::runtime_error("provider validation failed");
    return providerReady && presentationActive;
}
'''

CHECKS = r'''
void Require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
void Reset() {
    physicalMenuOpen = replaceOwnerDuringSample = throwDuringPreparation = false;
    throwDuringProviderCheck = false;
    enableSyncDuringSnapshot = false;
    raceMenuOpen = raceMenuTail = otherMenu = doorHandoff = false;
    injectedRenderDoc = false;
    globals::features::renderDoc = {};
    VRFpsStabilizer::loaded = true;
    duringProviderCheck = {};
    duringHistoryReset = {};
    playerCell = 1;
    fixtureState.frameCount = 200;
    fixtureState.lastCompletedWorldRenderFrame = fixtureState.lastWorldRenderFrame = 199;
    fixtureState.pendingPostLoadRuntimeReset = fixtureState.safeMode = false;
    fixtureState.saveLoadSafeModeEndFrame = fixtureState.worldLoadTransitionEndFrame = 0;
    g_vrStableStartupLoadingSerial = 0;
    g_vrLoadingTransitionTailEndFrame = g_vrLoadingMenuPresentationTailEndFrame = g_vrMenuPresentationTailEndFrame = 0;
    fixtureState.isLoadingMenuOpen = false;
    fixtureState.engineIdle = true;
    fixtureState.worldLoad = false;
    globals::state = &fixtureState;
    RebuildLoading();
    g_vrLoadingMenuEdgeGeneration = 1;
    g_vrStabilizerSyncCompletion = VRStabilizerSyncCompletion{
        {{1,100},1}, VRVendorRelatchPolicy::StabilizerSyncOutcome::Resolved};
    auto& u = globals::features::upscaling;
    u.latched = u.loaded = true;
    u.vrFpsStabilizerSessionConfig = {};
    u.configuredMethod = Upscaling::UpscaleMethod::kDLSS;
    u.perfModeAllowBootLatchCreate = false;
    u.pendingPerfModeRenderTargetRecreate = u.postLoadRuntimeResetPending = false;
    u.submitStageVendorResumeFrame = 0;
    u.vrPostLoadCompositorHoldLoadingSerial = 1;
    u.vrPostLoadCompositorHoldLoadingMenuClosed = true;
    u.vrPostLoadCompositorHoldRoute = Upscaling::VRPostLoadCompositorHoldRoute::InGameLoad;
    u.vrStartupRenderScaleActivationEpoch = u.vrPostLoadCompositorHoldStartTickMs = 0;
    u.vrReleasedStartupMask = {};
    u.vrPostLoadCompositorHoldState = Upscaling::VRPostLoadCompositorHoldState::Holding;
    u.vrIntermediateTextureGeneration = 1;
    u.perfMode.boot = {};
    u.targetEpoch = 4;
    u.vrStartupDestination = {};
    u.pendingVRFpsStabilizerSyncFrame = 0;
    u.vrRenderScaleTransitionController = {};
    u.providerChecks = u.cleanupCalls = 0;
    u.preservedIntermediates = false;
    u.providerReady = u.dispatchReady = true;
    u.desiredProfile = {};
    u.desiredProfile.pending = false;
    u.liveKey = 1;
    u.resumeArmed = u.protectionReset = u.deferLifecycle = false;
    u.vrRenderScalePostMutationSerializationEpoch = 4;
    u.vrRenderScaleUnresolvedPhysicalMutationEpoch = 0;
    u.perfModeRenderTargetRecreateInProgress = false;
    dynamicResolutionDisabled = false;
}
void RequireReleased() {
    auto query = GetVRLoadingState().LockForQuery();
    Require(query.owns_lock(), "A stale recreation owner bypassed normal locking");
    query.unlock();
    const auto boundary = GetVRLoadingState().LockBoundary();
    Require(boundary.owns_lock(), "Recreation retained the loading gate");
}
void NativeRenderSizeCallback(bool reduced = true) {
    BSOpenVR_GetRenderTargetSize::func.target = [](RE::BSOpenVR*, uint32_t* width, uint32_t* height) {
        *width = 1000; *height = 1200;
    };
    uint32_t width = 0, height = 0;
    BSOpenVR_GetRenderTargetSize::thunk(nullptr, &width, &height);
    Require(width == (reduced ? 500u : 1000u) && height == (reduced ? 600u : 1200u) &&
            dynamicResolutionDisabled == reduced,
        "Reentrant render-size callback violated render-scale admission");
}
void CheckStartupRenderTargetSize() {
    auto& u = globals::features::upscaling;
    const auto restart = [&](bool enabled) {
        Reset();
        u.latched = false;
        fixtureState.lastCompletedWorldRenderFrame = 0;  // no world frame yet
        u.startupTargets = enabled;
        std::destroy_at(&u.startupRenderTargetSize);
        std::construct_at(&u.startupRenderTargetSize);
    };
    restart(false);
    NativeRenderSizeCallback(false);
    u.startupTargets = true;
    NativeRenderSizeCallback(false);
    restart(true);
    NativeRenderSizeCallback();
    u.latched = true;
    u.perfMode.boot.renderEyeWidth = 400;
    u.perfMode.boot.renderEyeHeight = 480;
    dynamicResolutionDisabled = false;
    NativeRenderSizeCallback();
    u.latched = false;
    u.startupRenderTargetSize.Retire();
    dynamicResolutionDisabled = false;
    NativeRenderSizeCallback(false);
    u.startupTargets = false;
}
void CheckRecreationCallbacks() {
    for (bool sync : {false, true}) {
        Reset();
        auto& u = globals::features::upscaling;
        u.vrFpsStabilizerSessionConfig.upscalingSwitchingEnabled = sync;
        VREngineTargetGenerationSnapshot snapshot;
        VREngineTargetGenerationDelta delta;
        VREngineTargetRecreateCheckpointContext context{
            .upscaling=&u, .snapshot=&snapshot, .delta=&delta, .transitionEpoch=4, .recoveryEpoch=3};
        Upscaling::CaptureVREngineTargetGenerationPreparation(&context);
        Require(context.captured && context.loadingBoundary && context.loadingBoundary->owns_lock(),
            "Recreation did not retain load ownership");
        NativeRenderSizeCallback();
        Require(!HasUnresolvedVRFpsStabilizerSyncForCurrentLoad(u), "Resolved sync was lost during setup");
        Require(!HasTerminalVRFpsStabilizerFallbackForCurrentLoad(), "Resolved sync became terminal");
        Require(context.loadingBoundary && context.loadingBoundary->owns_lock(), "Readiness query released the recreation lock");
        context.ReleaseLoadingBoundaryOwnership();
        context.ReleaseLoadingBoundaryOwnership();
        RequireReleased();
    }
}
void CheckReadinessOwnership() {
    Reset();
    auto& u = globals::features::upscaling;
    VREngineTargetGenerationSnapshot snapshot;
    VREngineTargetGenerationDelta delta;
    VREngineTargetRecreateCheckpointContext context{.upscaling=&u, .snapshot=&snapshot, .delta=&delta};
    Upscaling::CaptureVREngineTargetGenerationPreparation(&context);
    g_vrStabilizerSyncCompletion.reset();
    Require(HasUnresolvedVRFpsStabilizerSyncForCurrentLoad(u), "Borrowed ownership skipped unresolved sync");
    u.pendingVRFpsStabilizerSyncFrame = 100;
    Require(HasUnresolvedVRFpsStabilizerSyncForCurrentLoad(u), "Borrowed ownership skipped pending sync");
    u.pendingVRFpsStabilizerSyncFrame = 0;
    g_vrStabilizerSyncCompletion = VRStabilizerSyncCompletion{
        {{1,100},1}, VRVendorRelatchPolicy::StabilizerSyncOutcome::Refused};
    Require(HasTerminalVRFpsStabilizerFallbackForCurrentLoad(), "Refused sync lost its fallback");
    playerCell = 2;
    for (auto invalid : {UINT32_MAX, 201u}) {
        fixtureState.lastCompletedWorldRenderFrame = invalid;
        Require(!GetReadyVRFpsStabilizerSyncOwner(&fixtureState) &&
            !GetVRLoadingState().ReadDestination().destinationCell && !GetVRLoadingState().ReadDestination().observationWorldFrame,
            "Missing or future world frame poisoned destination readiness");
    }
    fixtureState.lastCompletedWorldRenderFrame = 199;
    Require(!GetReadyVRFpsStabilizerSyncOwner(&fixtureState), "First destination sample became ready");
    Require(GetVRLoadingState().ReadDestination().destinationCell == 2 &&
        GetVRLoadingState().ReadDestination().observationWorldFrame == 199, "Destination observation was not published");
    fixtureState.lastCompletedWorldRenderFrame = 200;
    Require(GetReadyVRFpsStabilizerSyncOwner(&fixtureState).has_value(), "Fresh destination frame was not admitted");
    playerCell = 0;
    Require(GetReadyVRFpsStabilizerSyncOwner(&fixtureState).has_value(), "Lost bounded identity fallback");
    playerCell = 2;
    Require(!GetReadyVRFpsStabilizerSyncOwner(&fixtureState), "Returning cell inherited stale observation");
    context.ReleaseLoadingBoundaryOwnership();
    RequireReleased();

    Reset();
    replaceOwnerDuringSample = true;
    Require(!GetReadyVRFpsStabilizerSyncOwner(&fixtureState), "A superseded load was accepted");
    Require(GetVRLoadingState().ReadDestination().destinationCell == 0, "Stale sampling replaced destination ownership");
    Reset();
    OpenFixtureLoading();
    Require(!GetReadyVRFpsStabilizerSyncOwner(&fixtureState), "An open load was accepted");
    Require(!HasTerminalVRFpsStabilizerFallbackForCurrentLoad(), "An open load inherited old fallback");
    Reset();
    physicalMenuOpen = true;
    Require(!GetReadyVRFpsStabilizerSyncOwner(&fixtureState), "An open physical menu was accepted");
    Require(!GetReadyVRFpsStabilizerSyncOwner(nullptr), "Missing state was accepted");
    RequireReleased();
}
void CheckExceptionCleanup() {
    constexpr const char* expectedFailures[] = {
        "LoadingMenu ownership changed before VR render-target recreation",
        "snapshot failed",
        "native creator failed",
        "Post-load recovery ownership changed before VR render-target recreation"
    };
    for (int failure = 0; failure != 4; ++failure) {
        Reset();
        bool threw = false;
        try {
            auto& u = globals::features::upscaling;
            VREngineTargetGenerationSnapshot snapshot;
            VREngineTargetGenerationDelta delta;
            VREngineTargetRecreateCheckpointContext context{.upscaling=&u, .snapshot=&snapshot, .delta=&delta};
            context.recoveryEpoch = failure == 3 ? 9 : 0;
            physicalMenuOpen = failure == 0;
            throwDuringPreparation = failure == 1;
            Upscaling::CaptureVREngineTargetGenerationPreparation(&context);
            NativeRenderSizeCallback();
            throw std::runtime_error("native creator failed");
        } catch (const std::runtime_error& error) {
            Require(std::string_view(error.what()) == expectedFailures[failure],
                "The expected preparation or native failure was not exercised");
            threw = true;
        }
        Require(threw, "The failure fixture did not throw");
        RequireReleased();
    }
}
void CheckBorrowedOwnerBounds() {
    Reset();
    {
        VRLoadingState unrelated;
        const auto owner = unrelated.LockSerial();
        auto query = GetVRLoadingState().LockForQuery();
        Require(query.owns_lock(), "An unrelated owner bypassed serial locking");
    }
    {
        auto owner = GetVRLoadingState().DeferSerialLock();
        auto query = GetVRLoadingState().LockForQuery();
        Require(query.owns_lock(), "An unowned lock bypassed serial locking");
    }
    {
        const auto owner = GetVRLoadingState().LockSerial();
        {
            const auto inner = GetVRLoadingState().LockForQuery();
            const auto query = GetVRLoadingState().LockForQuery();
            Require(!query.owns_lock(), "A nested query reacquired the recreation lock");
        }
        const auto query = GetVRLoadingState().LockForQuery();
        Require(!query.owns_lock() && owner.owns_lock(), "Nested cleanup lost the enclosing owner");
    }
    RequireReleased();
}
void CheckThreadIsolation() {
    Reset();
    auto& u = globals::features::upscaling;
    VREngineTargetGenerationSnapshot snapshot;
    VREngineTargetGenerationDelta delta;
    VREngineTargetRecreateCheckpointContext context{.upscaling=&u, .snapshot=&snapshot, .delta=&delta};
    Upscaling::CaptureVREngineTargetGenerationPreparation(&context);
    std::promise<void> started;
    auto startedFuture = started.get_future();
    auto other = std::async(std::launch::async, [&] {
        started.set_value();
        return HasUnresolvedVRFpsStabilizerSyncForCurrentLoad(u);
    });
    startedFuture.wait();
    const bool blocked = other.wait_for(50ms) == std::future_status::timeout;
    context.ReleaseLoadingBoundaryOwnership();
    const bool unresolved = other.get();
    Require(blocked && !unresolved, "Another thread bypassed recreation ownership");
    RequireReleased();
}
void RequireRecoveryReleased() {
    RequireReleased();
    auto& u = globals::features::upscaling;
    auto other = std::async(std::launch::async, [&] {
        std::unique_lock queue(u.perfModeRenderTargetRecreateQueueMutex, std::try_to_lock);
        std::unique_lock controller(u.vrRenderScaleTransitionControllerMutex, std::try_to_lock);
        std::unique_lock hold(u.vrPostLoadCompositorHoldMutex, std::try_to_lock);
        return queue.owns_lock() && controller.owns_lock() && hold.owns_lock();
    });
    Require(other.get(), "Recovery retained queue, controller or hold ownership");
}
void CheckPostLoadRecovery() {
    for (bool sync : {false, true}) for (bool ready : {false, true}) {
        Reset();
        auto& u = globals::features::upscaling;
        u.vrFpsStabilizerSessionConfig.upscalingSwitchingEnabled = sync;
        u.providerReady = ready;
        u.PrepareVRRenderScalePostLoadRecovery(3);
        const auto& recovery = u.vrRenderScaleTransitionController.postLoadRecovery;
        Require(u.providerChecks == 1 && u.cleanupCalls == 1 && u.preservedIntermediates == ready,
            "Recovery changed provider retention or failed its reentrant readiness query");
        Require(recovery.cleanupDrained && recovery.trimSucceeded && recovery.admissionWaitStartFrame == 200,
            "Recovery failed to publish cleanup and trim completion");
        u.PrepareVRRenderScalePostLoadRecovery(3);
        Require(u.providerChecks == 2 && u.cleanupCalls == 1,
            "Repeated recovery must revalidate without repeating destructive cleanup");
        RequireRecoveryReleased();
    }
    for (int stale = 0; stale != 5; ++stale) {
        Reset();
        auto& u = globals::features::upscaling;
        if (stale == 1) physicalMenuOpen = true;
        if (stale == 2) OpenFixtureLoading();
        if (stale == 3) u.vrRenderScaleTransitionController.postLoadRecovery.recoveryEpoch = 9;
        if (stale == 4) u.vrRenderScaleTransitionController.postLoadRecovery.loadingSerial = 2;
        u.PrepareVRRenderScalePostLoadRecovery(stale == 0 ? 0 : 3);
        Require(u.providerChecks == 0 && u.cleanupCalls == 0 &&
                u.vrRenderScaleTransitionController.revision == 0,
            "Recovery admitted a missing, open or superseded loading owner");
        RequireRecoveryReleased();
    }
    Reset();
    auto& u = globals::features::upscaling;
    throwDuringProviderCheck = true;
    bool threw = false;
    try { u.PrepareVRRenderScalePostLoadRecovery(3); }
    catch (const std::runtime_error& error) {
        Require(std::string_view(error.what()) == "provider validation failed",
            "Recovery threw before reaching provider validation");
        threw = true;
    }
    Require(threw && u.cleanupCalls == 0, "Failed validation entered destructive cleanup");
    RequireRecoveryReleased();
}
void CheckPresentationResume() {
    for (bool sync : {false, true}) for (bool ready : {false, true}) {
        Reset();
        auto& u = globals::features::upscaling;
        u.vrFpsStabilizerSessionConfig.upscalingSwitchingEnabled = sync;
        u.providerReady = ready;
        fixtureState.lastCompletedWorldRenderFrame = fixtureState.lastWorldRenderFrame = 200;
        Require(u.TryResumeVRRenderScalePresentationLocked(4) == ready,
            "Presentation resume lost provider readiness during reentry");
        Require(u.providerChecks == 1 && u.resumeArmed == ready && u.protectionReset == ready,
            "Resume must retain presentation protection until resources qualify");
        RequireRecoveryReleased();
    }
    for (int gate = 0; gate != 6; ++gate) {
        Reset();
        auto& u = globals::features::upscaling;
        fixtureState.lastCompletedWorldRenderFrame = fixtureState.lastWorldRenderFrame = 200;
        if (gate == 0) OpenFixtureLoading();
        if (gate == 1) u.vrRenderScaleUnresolvedPhysicalMutationEpoch = 4;
        if (gate == 2) u.vrRenderScalePostMutationSerializationEpoch = 5;
        if (gate == 3) fixtureState.lastCompletedWorldRenderFrame = 199;
        if (gate == 4) fixtureState.safeMode = true;
        if (gate == 5) u.deferLifecycle = true;
        Require(!u.TryResumeVRRenderScalePresentationLocked(4) && !u.resumeArmed && !u.protectionReset,
            "Presentation resumed across a loading, mutation, frame or lifecycle gate");
        if (gate == 4) Require(fixtureState.saveLoadSafeModeEndFrame == 230,
            "Resume discarded the safe-mode grace period");
        RequireRecoveryReleased();
    }
    Reset();
    auto& u = globals::features::upscaling;
    fixtureState.lastCompletedWorldRenderFrame = fixtureState.lastWorldRenderFrame = 200;
    throwDuringProviderCheck = true;
    bool threw = false;
    try { u.TryResumeVRRenderScalePresentationLocked(4); }
    catch (const std::runtime_error& error) {
        Require(std::string_view(error.what()) == "provider validation failed",
            "Resume threw before reaching provider validation");
        threw = true;
    }
    Require(threw && !u.resumeArmed && !u.protectionReset, "Failed validation released presentation protection");
    RequireRecoveryReleased();
}
void CheckRecoveryThreadIsolation(bool resume) {
    Reset();
    auto& u = globals::features::upscaling;
    std::future<bool> other;
    bool blocked = false;
    duringProviderCheck = [&] {
        std::promise<void> started;
        auto startedFuture = started.get_future();
        other = std::async(std::launch::async, [&] {
            started.set_value();
            return HasUnresolvedVRFpsStabilizerSyncForCurrentLoad(u);
        });
        startedFuture.wait();
        blocked = other.wait_for(50ms) == std::future_status::timeout;
    };
    if (resume) {
        fixtureState.lastCompletedWorldRenderFrame = fixtureState.lastWorldRenderFrame = 200;
        Require(u.TryResumeVRRenderScalePresentationLocked(4), "Isolated resume was rejected");
    } else {
        u.PrepareVRRenderScalePostLoadRecovery(3);
    }
    Require(blocked && !other.get(), "Another thread bypassed recovery load ownership");
    RequireRecoveryReleased();
}
void CheckRenderDocRecovery() {
    for (unsigned flags = 0; flags != 16; ++flags) for (unsigned route = 0; route != 3; ++route) {
        Reset();
        auto& u = globals::features::upscaling;
        auto& renderDoc = globals::features::renderDoc;
        renderDoc.enableRenderDocCapture = (flags & 1) != 0;
        renderDoc.renderDocModule = (flags & 2) != 0;
        injectedRenderDoc = (flags & 4) != 0;
        renderDoc.upscalingCompatible = (flags & 8) != 0;
        const bool allowed = (flags & 6) == 0 || renderDoc.upscalingCompatible;
        Require(u.IsVRFpsStabilizerSyncActive() == allowed,
            "Stabilizer ignored RenderDoc compatibility");
        if (route == 0) {
            VREngineTargetGenerationSnapshot snapshot;
            VREngineTargetGenerationDelta delta;
            VREngineTargetRecreateCheckpointContext context{
                .upscaling=&u, .snapshot=&snapshot, .delta=&delta, .transitionEpoch=4, .recoveryEpoch=3};
            Upscaling::CaptureVREngineTargetGenerationPreparation(&context);
            NativeRenderSizeCallback(allowed);
            context.ReleaseLoadingBoundaryOwnership();
        } else if (route == 1) {
            u.PrepareVRRenderScalePostLoadRecovery(3);
            Require(u.preservedIntermediates == allowed, "Recovery bypassed RenderDoc protection");
        } else {
            fixtureState.lastCompletedWorldRenderFrame = fixtureState.lastWorldRenderFrame = 200;
            Require(u.TryResumeVRRenderScalePresentationLocked(4) == allowed && u.protectionReset == allowed,
                "Presentation resumed through incompatible RenderDoc");
        }
        RequireRecoveryReleased();
    }
    for (unsigned blocker = 1; blocker != 4; ++blocker) {
        Reset();
        auto& u = globals::features::upscaling;
        if (blocker == 1) VRFpsStabilizer::loaded = false;
        if (blocker == 2) u.vrFpsStabilizerSessionConfig.fileReadable = false;
        if (blocker == 3) u.vrFpsStabilizerSessionConfig.hasProfiles = false;
        Require(!u.IsVRFpsStabilizerSyncActive(), "Unavailable Stabilizer became active");
    }
}
void CheckStartupGraceAdmission() {
    using Origin = Upscaling::VRUpscalingTransitionOrigin;
    auto& u = globals::features::upscaling;
    auto& s = fixtureState;
    const auto start = [&] {
        Reset();
        s.worldLoad = s.safeMode = true;
        s.saveLoadSafeModeEndFrame = s.worldLoadTransitionEndFrame = 220;
        u.vrStartupRenderScaleActivationEpoch = 4;
        u.vrPostLoadCompositorHoldRoute = Upscaling::VRPostLoadCompositorHoldRoute::MainMenuLoad;
        u.vrPostLoadCompositorHoldStartTickMs = 100;
        tickMs = 5100;
    };
    start();
    Require(u.GetVRStartupActivationBudgetMs(4) == 1500 && !u.GetVRStartupActivationBudgetMs(5),
            "Startup clock crossed request ownership");
    Require(!ShouldDeferExplicitVRRenderScaleRelatch(u, Origin::CSMenu, &s, 4) &&
            s.safeMode && s.worldLoad && s.saveLoadSafeModeEndFrame == 220,
            "Stable startup failed or changed the persistence guard");
    Require(ShouldDeferExplicitVRRenderScaleRelatch(u, Origin::VRAPI, &s, 4) &&
            ShouldDeferExplicitVRRenderScaleRelatch(u, Origin::CSMenu, &s, 5) &&
            ShouldDeferExplicitVRRenderScaleRelatch(u, Origin::CSMenu, &s, 0),
            "Unrelated request borrowed startup admission");
    s.lastWorldRenderFrame = s.lastCompletedWorldRenderFrame = s.frameCount;
    tickMs = 6599;
    Require(u.CanActivateVRRenderScaleDuringStartupGrace() && u.GetVRStartupActivationBudgetMs(4) == 1,
            "Fresh current frame could not complete within the remaining budget");
    tickMs = 6600;
    Require(!u.GetVRStartupActivationBudgetMs(4) && !u.CanActivateVRRenderScaleDuringStartupGrace(),
            "Hard deadline allowed further early activation");

    const auto reject = [&](auto invalidate, const char* reason) {
        start();
        invalidate();
        Require(ShouldDeferExplicitVRRenderScaleRelatch(u, Origin::CSMenu, &s, 4), reason);
    };
    reject([&] { s.engineIdle = false; }, "Busy or unknown engine accepted");
    reject([&] { s.worldLoad = false; }, "Ordinary save accepted");
    reject([&] { s.pendingPostLoadRuntimeReset = true; }, "State reset pending");
    reject([&] { s.saveLoadSafeModeEndFrame = 0; }, "Incomplete load accepted");
    reject([&] { ++s.saveLoadSafeModeEndFrame; }, "Overlapping save accepted");
    reject([&] { s.lastCompletedWorldRenderFrame = 198; }, "Stale destination accepted");
    reject([&] { s.lastCompletedWorldRenderFrame = UINT32_MAX; }, "Missing destination accepted");
    reject([&] { s.lastCompletedWorldRenderFrame = 201; }, "Future destination accepted");
    reject([] { StampFixtureLoadingClose(199); }, "Pre-close frame accepted");
    reject([] { RebuildLoading(0); }, "Missing close accepted");
    reject([] { OpenFixtureLoading(); }, "Reopened load accepted");
    reject([] { AdvanceFixtureLoading(); }, "Different load accepted");
    reject([] { physicalMenuOpen = true; }, "Loading menu accepted");
    reject([] { raceMenuTail = true; }, "Race menu tail accepted");
    reject([] { otherMenu = true; }, "Other menu accepted");
    reject([&] { u.pendingVRFpsStabilizerSyncFrame = 100; }, "Unresolved Stabilizer accepted");
    reject([] { g_vrStabilizerSyncCompletion.reset(); }, "Missing destination decision accepted");
    reject([] { ++g_vrLoadingMenuEdgeGeneration; }, "Stale Stabilizer decision accepted");
    reject([&] { s.isLoadingMenuOpen = true; }, "Open physical menu accepted");
    reject([&] { u.vrPostLoadCompositorHoldLoadingMenuClosed = false; }, "Open hold accepted");
    reject([&] { u.vrPostLoadCompositorHoldStartTickMs = 0; }, "Missing clock accepted");
    reject([&] { u.vrStartupRenderScaleActivationEpoch = 0; }, "Unarmed startup accepted");
    reject([&] { u.targetEpoch = 5; }, "Superseded startup accepted");
}
void CheckReleasedStartupMasks() {
    auto& u = globals::features::upscaling;
    auto& s = fixtureState;
    const auto release = [&] {
        Reset();
        s.worldLoad = s.safeMode = true;
        s.lastWorldRenderFrame = s.lastCompletedWorldRenderFrame = s.frameCount;
        s.saveLoadSafeModeEndFrame = s.worldLoadTransitionEndFrame = 220;
        u.protectionReset = true;
        u.vrPostLoadCompositorHoldState = Upscaling::VRPostLoadCompositorHoldState::Idle;
        u.vrReleasedStartupMask = {4, 1, 1};
    };
    release();
    Require(u.CanContinueVRStartupSubmitMasks() && !u.CanActivateVRRenderScaleDuringStartupGrace() &&
            s.worldLoad && s.safeMode && s.saveLoadSafeModeEndFrame == 220,
            "Released stereo must keep its masks without reopening activation or persistence");
    const auto reject = [&](auto invalidate, const char* reason) {
        release();
        invalidate();
        Require(!u.CanContinueVRStartupSubmitMasks(), reason);
    };
    reject([&] { u.vrReleasedStartupMask = {}; }, "Missing stereo release");
    reject([&] { u.protectionReset = false; }, "New compositor hold");
    reject([&] { u.vrPostLoadCompositorHoldState = Upscaling::VRPostLoadCompositorHoldState::Armed; }, "Rearmed hold");
    reject([&] { ++u.vrIntermediateTextureGeneration; }, "Replaced intermediate textures");
    reject([&] { u.submitStageVendorResumeFrame = s.frameCount + 1; }, "Physical handoff");
    reject([&] { ++u.targetEpoch; }, "Superseding profile");
    reject([&] { ++u.perfMode.boot.generation; }, "Superseding generation");
    reject([&] { u.perfMode.boot.submitStageVendorAllowed = false; }, "Vendor cooldown");
    reject([&] { u.vrRenderScaleTransitionController.state = Upscaling::VRRenderScaleTransitionState::Stabilizing; },
           "Unproven stereo generation");
    reject([&] { u.pendingPerfModeRenderTargetRecreate = true; }, "Pending relatch");
    reject([&] { u.postLoadRuntimeResetPending = true; }, "Pending reset");
    reject([&] { ++s.frameCount; }, "Previous world frame");
    reject([&] { s.engineIdle = false; }, "Engine activity");
    reject([&] { ++s.saveLoadSafeModeEndFrame; }, "Overlapping save");
    reject([&] { s.worldLoad = false; }, "Ordinary save");
    reject([] { AdvanceFixtureLoading(); }, "New load");
    reject([] { OpenFixtureLoading(); }, "Reopened loading menu");
    reject([] { otherMenu = true; }, "Menu presentation");
    reject([] { g_vrStabilizerSyncCompletion.reset(); }, "Unresolved Stabilizer");
}
void CheckStartupDestination() {
    using Origin = Upscaling::VRUpscalingTransitionOrigin;
    Reset();
    auto& u = globals::features::upscaling;
    auto& s = fixtureState;
    s.worldLoad = s.safeMode = true;
    s.saveLoadSafeModeEndFrame = s.worldLoadTransitionEndFrame = 220;
    g_vrLoadingTransitionTailEndFrame = g_vrLoadingMenuPresentationTailEndFrame = 130;
    u.vrStartupRenderScaleActivationEpoch = 4;
    u.vrPostLoadCompositorHoldRoute = Upscaling::VRPostLoadCompositorHoldRoute::MainMenuLoad;
    u.vrPostLoadCompositorHoldStartTickMs = 100;
    tickMs = 200;
    Upscaling::VRRenderScaleDesiredProfile profile;
    Require(!u.CanCorrectVRStabilizerTarget(profile, Origin::PostLoadSync), "Unclaimed correction");
    u.pendingVRFpsStabilizerSyncFrame = 100;
    Require(u.CanCorrectVRStabilizerTarget(profile, Origin::PostLoadSync), "Saved profile blocked Stabilizer");
    profile.directMenuEdit = true;
    Require(!u.CanCorrectVRStabilizerTarget(profile, Origin::PostLoadSync), "Explicit edit lost priority");
    profile.directMenuEdit = false;
    profile.origin = Origin::VRAPI;
    Require(!u.CanCorrectVRStabilizerTarget(profile, Origin::PostLoadSync), "Ordinary API lost priority");
    profile.stabilizerDoorHandoff = true;
    profile.stabilizerDoorHandoffSerial = 1;
    Require(u.CanCorrectVRStabilizerTarget(profile, Origin::PostLoadSync), "Buffered handoff blocked");
    const auto observe = [&](uint32_t frame) {
        s.frameCount = frame + 1;
        s.lastWorldRenderFrame = s.lastCompletedWorldRenderFrame = frame;
        u.ObserveVRStartupDestination();
        return u.CanActivateVRRenderScaleDuringStartupGrace();
    };
    doorHandoff = true;
    Require(!observe(101) && !observe(102) &&
            ShouldDeferExplicitVRRenderScaleRelatch(u, Origin::PostLoadSync, &s, 4) &&
            ShouldDeferExplicitVRRenderScaleRelatch(u, Origin::VRAPI, &s, 4), "Activation before profile sync");
    u.pendingVRFpsStabilizerSyncFrame = 0;
    playerCell = 0;
    Require(!observe(103) && !observe(104), "Unknown cell ended presentation early");
    playerCell = 2;
    Require(!observe(105) && !observe(105), "Repeated callback counted twice");
    playerCell = 3;
    Require(!observe(106) && !observe(108), "Changed cell or missing frame accepted");
    s.engineIdle = false;
    Require(!observe(109), "Busy engine advanced proof");
    s.engineIdle = true;
    Require(!observe(110), "Interrupted proof was retained");
    {
        const auto lock = GetVRLoadingState().LockSerial();
        Require(observe(111) && lock.owns_lock(), "Stable destination failed under borrowed lock");
    }
    Require(!ShouldDeferExplicitVRRenderScaleRelatch(u, Origin::PostLoadSync, &s, 4) &&
            !ShouldDeferExplicitVRRenderScaleRelatch(u, Origin::VRAPI, &s, 4), "Resolved startup remained blocked");
    Require(!IsVRLoadingPresentationTailActive(&s) && !IsVRMenuPresentationTailActive(&s) &&
            IsLoadingTransitionTailActive(&s), "Loading tail release changed the raw protection window");
    Require(observe(111), "Repeated callback revoked a confirmed destination");
    playerCell = 4;
    Require(!observe(112) && observe(113), "A different cell reused earlier proof or failed to recover");
    u.vrStartupRenderScaleActivationEpoch = u.targetEpoch = 5;
    Require(!observe(114) && !observe(114), "New profile or duplicate observation reused old cell proof");
    VRFpsStabilizer::loaded = false;
    g_vrStabilizerSyncCompletion.reset();
    Require(observe(115), "Absent Stabilizer delayed startup");
    s.engineIdle = false;
    Require(!observe(116), "Busy engine retained earlier proof");
    s.engineIdle = true;
    Require(!observe(117) && observe(118), "World failed to recover safely during the loading tail");
    g_vrMenuPresentationTailEndFrame = 125;
    Require(!observe(119) && IsVRMenuPresentationTailActive(&s), "Unrelated menu tail lost protection");
    AdvanceFixtureLoading();
    Require(IsVRLoadingPresentationTailActive(&s) && !observe(120), "New loading serial inherited proof");
}
void CheckNewGameAndRaceMenuAdmission() {
    Reset();
    auto& u = globals::features::upscaling;
    fixtureLoading.emplace();
    g_vrLoadingMenuEdgeGeneration = 0;
    g_vrStabilizerSyncCompletion.reset();
    fixtureState.lastCompletedWorldRenderFrame = UINT32_MAX;
    u.latched = false;
    {
        const auto serial = GetVRLoadingState().LockSerial();
        Require(UsesVRRenderScaleStartupActivationProtection(u, &fixtureState, true) &&
                !CanActivateVRRenderScaleRuntime(u), "New game activated before a completed world frame");
        fixtureState.lastCompletedWorldRenderFrame = 199;
        Require(HasUnresolvedVRFpsStabilizerSyncForCurrentLoad(u) &&
                UsesVRRenderScaleStartupActivationProtection(u, &fixtureState, true) &&
                !CanActivateVRRenderScaleRuntime(u), "New game bypassed its pending Stabilizer profile");
        g_vrStabilizerSyncCompletion = VRStabilizerSyncCompletion{
            {{0,0},0}, VRVendorRelatchPolicy::StabilizerSyncOutcome::Resolved};
        Require(!UsesVRRenderScaleStartupActivationProtection(u, &fixtureState, true) &&
                CanActivateVRRenderScaleRuntime(u), "Resolved new-game startup stayed blocked");
        for (bool handoff : {false, true}) for (bool tail : {false, true}) {
            doorHandoff = handoff;
            raceMenuOpen = !tail;
            raceMenuTail = tail;
            for (auto origin : {Upscaling::VRUpscalingTransitionOrigin::CSMenu, Upscaling::VRUpscalingTransitionOrigin::VRAPI})
                Require(ShouldDeferExplicitVRRenderScaleRelatch(u, origin, &fixtureState, 4),
                    "Settings or Stabilizer handoff bypassed RaceMenu/close-tail ownership");
        }
        raceMenuOpen = raceMenuTail = false;
        Require(!ShouldDeferExplicitVRRenderScaleRelatch(u, Upscaling::VRUpscalingTransitionOrigin::VRAPI, &fixtureState, 4),
            "Closed RaceMenu kept a resolved handoff blocked");
        Require(serial.owns_lock(), "Startup checks released borrowed ownership");
    }
    RequireRecoveryReleased();
}
using Retention = VRVendorRelatchPolicy::SaveLoadRetention;
using Method = Upscaling::UpscaleMethod;
Upscaling& PrepareRetention(Method method) {
    Reset();
    auto& u = globals::features::upscaling;
    u.vrFpsStabilizerSessionConfig.upscalingSwitchingEnabled = false;
    u.configuredMethod = u.desiredProfile.method = u.perfMode.boot.method = method;
    u.vrRenderScaleTransitionController.applied.method = u.vrRenderScaleTransitionController.stable.method = method;
    u.vrRenderScalePostMutationSerializationEpoch = 0;
    u.postLoadRuntimeResetPending = true;
    return u;
}
void CheckVendorRetentionConfigReload() {
    for (auto method : {Method::kFSR, Method::kDLSS}) for (bool reload : {false, true}) {
        auto& u = PrepareRetention(method);
        // A config reload can publish after inactive-sync admission without owning the serial mutex.
        enableSyncDuringSnapshot = reload;
        const auto checkHold = [&] {
            auto other = std::async(std::launch::async, [&] {
                std::unique_lock hold(u.vrPostLoadCompositorHoldMutex, std::try_to_lock);
                return hold.owns_lock();
            });
            Require(!other.get(), "Compositor hold could change during retention");
        };
        duringProviderCheck = checkHold;
        uint32_t historyResets = 0;
        duringHistoryReset = [&] {
            ++historyResets;
            checkHold();
            Require(!GetVRLoadingState().RetainsPresentation({1, 100}),
                "Retained presentation was published before history reset");
            Require(u.postLoadRuntimeResetPending,
                "Pending recovery was cleared before history reset");
        };
        Require(u.TryRetainVendorForCompletedSaveLoad(method, 3) == Retention::Retained &&
                GetVRLoadingState().RetainsPresentation({1, 100}),
            "Vendor retention failed when Stabilizer was enabled after admission");
        Require(historyResets == 1 && !u.postLoadRuntimeResetPending,
            "Retained presentation did not commit its host reset work");
        duringHistoryReset = {};
        Require(u.providerChecks == 1, "Vendor retention skipped resource validation");
        RequireRecoveryReleased();
    }
}
void CheckVendorRetentionRoutes() {
    using Route = Upscaling::VRPostLoadCompositorHoldRoute;
    using State_ = Upscaling::VRRenderScaleTransitionState;
    for (auto method : {Method::kFSR, Method::kDLSS}) {
        for (auto state : {State_::Active, State_::Stabilizing})
            for (auto route : {Route::None, Route::MainMenuLoad, Route::InGameLoad, Route::RenderTransition}) {
                auto& u = PrepareRetention(method);
                u.vrRenderScaleTransitionController.state = state;
                u.vrPostLoadCompositorHoldRoute = route;
                if (method == Method::kDLSS) u.desiredProfile.fsr4RuntimeEnabled = true;
                else ++u.desiredProfile.dlssPreset;
                const bool loadRoute = route == Route::MainMenuLoad || route == Route::InGameLoad;
                const bool retained = u.TryRetainVendorForCompletedSaveLoad(method, 3) == Retention::Retained;
                Require(retained == (loadRoute && state == State_::Active),
                    "Vendor retention accepted the wrong route or an unproven state");
                RequireRecoveryReleased();
            }
        const auto refuse = [&](Retention reason, auto invalidate) {
            auto& u = PrepareRetention(method);
            invalidate(u);
            duringHistoryReset = [] { throw std::runtime_error("Rejected retention reset history"); };
            Require(u.TryRetainVendorForCompletedSaveLoad(method, 3) == reason, "Unexpected retention decision");
            Require(u.postLoadRuntimeResetPending && !GetVRLoadingState().RetainsPresentation({1, 100}),
                "Rejected retention consumed the fallback");
            RequireRecoveryReleased();
        };
        refuse(Retention::TransitionBlocked, [](auto& u) { u.pendingPerfModeRenderTargetRecreate = true; });
        refuse(Retention::DestinationNotReady, [](auto& u) { u.vrPostLoadCompositorHoldLoadingSerial = 2; });
        refuse(Retention::RecoveryChanged, [](auto& u) { ++u.vrRenderScaleTransitionController.postLoadRecovery.recoveryEpoch; });
        refuse(Retention::ProfileChanged, [](auto& u) { u.desiredProfile.pending = true; });
        refuse(Retention::ProfileChanged, [](auto& u) { u.desiredProfile.perfModeEnabled = false; });
        refuse(Retention::ProfileChanged, [](auto& u) { u.desiredProfile.method = Method::kTAA; });
        refuse(Retention::ContractMismatch, [](auto& u) { ++u.desiredProfile.qualityMode; });
        refuse(Retention::ContractMismatch, [](auto& u) { ++u.vrRenderScaleTransitionController.stable.transitionEpoch; });
        refuse(Retention::ContractMismatch, [](auto& u) { ++u.vrRenderScaleTransitionController.stable.resources; });
        refuse(Retention::ContractMismatch, [](auto& u) { ++u.liveKey; });
        refuse(Retention::ResourcesUnavailable, [](auto& u) { u.providerReady = false; });
        refuse(Retention::DispatchUnavailable, [](auto& u) { u.dispatchReady = false; });
        if (method == Method::kDLSS)
            refuse(Retention::ContractMismatch, [](auto& u) { ++u.desiredProfile.dlssPreset; });
        else
            refuse(Retention::ProfileChanged, [](auto& u) { u.desiredProfile.fsr4RuntimeEnabled = true; });
    }
    for (auto method : {Method::kNONE, Method::kTAA}) {
        auto& u = PrepareRetention(method);
        Require(u.TryRetainVendorForCompletedSaveLoad(method, 3) == Retention::TransitionBlocked && u.providerChecks == 0,
            "Non-vendor modes must skip provider retention");
    }
    Reset();
}
int main() {
    try {
        CheckStartupRenderTargetSize();
        CheckVendorRetentionRoutes();
        CheckRecreationCallbacks();
        CheckReadinessOwnership();
        CheckExceptionCleanup();
        CheckBorrowedOwnerBounds();
        CheckThreadIsolation();
        CheckPostLoadRecovery();
        CheckPresentationResume();
        CheckRecoveryThreadIsolation(false);
        CheckRecoveryThreadIsolation(true);
        CheckRenderDocRecovery();
        CheckStartupGraceAdmission();
        CheckReleasedStartupMasks();
        CheckStartupDestination();
        CheckNewGameAndRaceMenuAdmission();
        CheckVendorRetentionConfigReload();
        std::cout << "Recreation and recovery reentry, readiness ownership, exception cleanup, owner bounds and thread isolation passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
'''


class VRStabilizerReentryTests(unittest.TestCase):
    def test_renderdoc_preference_does_not_change_live_upscaling(self):
        source = (ROOT / "src/Features/Upscaling.cpp").read_text(encoding="utf-8")
        renderdoc = (ROOT / "src/Features/RenderDoc.h").read_text(encoding="utf-8")
        driver = r'''
#include <cstdint>
#include <iostream>
namespace globals::features { struct RenderDoc {
    bool enableRenderDocCapture = false, renderDocModule = false, upscalingCompatible = false;
    BLOCK_POLICY
    COMPATIBILITY
} renderDoc; }
bool injected = false;
bool IsRenderDocDllLoaded(bool) { return injected; }
BLOCK_CHECK
bool IsOpenCompositeUpscalingBlocked(bool = false) { return false; }
bool g_vrNativeRenderTargetRecreateOverrideActive = false;
struct Upscaling {
    enum class UpscaleMethod { kNONE, kDLSS, kFSR, kTAA };
    struct { bool featureDLSS = true; } streamline;
    struct { int upscaleMethod = 1, upscaleMethodNoDLSS = 0; } settings;
    struct Boot { bool valid = true, active = true, renderScaleEnabled = true, perfModeEnabled = true;
        unsigned renderEyeWidth = 100, renderEyeHeight = 100;
        UpscaleMethod method = UpscaleMethod::kDLSS; unsigned qualityMode = 1; };
    struct { Boot boot; const Boot& GetBootSnapshot() const { return boot; } } perfMode;
    bool IsSubmitStageDeviceLost() const { return false; }
    bool IsRenderScaleMethodEligible(UpscaleMethod method) const { return method == UpscaleMethod::kDLSS; }
    bool IsRenderScaleQualityMode(unsigned quality) const { return quality != 0; }
    UpscaleMethod GetUpscaleMethod() const;
    bool IsVRRenderScaleModeLatched() const;
    bool SupportsPerformanceCostMeasurement() const;
};
METHODS
int main() {
    Upscaling upscaling;
    for (unsigned flags = 0; flags != 16; ++flags) {
        auto& capture = globals::features::renderDoc;
        capture.enableRenderDocCapture = (flags & 1) != 0;
        capture.renderDocModule = (flags & 2) != 0;
        injected = (flags & 4) != 0;
        capture.upscalingCompatible = (flags & 8) != 0;
        const bool loaded = capture.renderDocModule || injected;
        const bool allowed = !loaded || capture.upscalingCompatible;
        for (auto method : { Upscaling::UpscaleMethod::kDLSS, Upscaling::UpscaleMethod::kFSR, Upscaling::UpscaleMethod::kTAA }) {
            upscaling.settings.upscaleMethod = static_cast<int>(method);
            const auto expected = allowed ? method : Upscaling::UpscaleMethod::kNONE;
            if (upscaling.GetUpscaleMethod() != expected) {
                std::cerr << "Upscaler changed: flags=" << flags << '\n';
                return 1;
            }
        }
        if (upscaling.IsVRRenderScaleModeLatched() != allowed ||
            upscaling.SupportsPerformanceCostMeasurement() == loaded) {
            std::cerr << "Latch or availability changed: flags=" << flags << '\n';
            return 1;
        }
    }
}
'''
        policy = (ROOT / "src/Features/Upscaling/VRRenderScalePolicy.cpp").read_text(encoding="utf-8")
        methods = "\n".join(definition(policy if signature in policy else source, signature) for signature in (
            "Upscaling::UpscaleMethod Upscaling::GetUpscaleMethod()",
            "bool Upscaling::IsVRRenderScaleModeLatched()",
            "bool Upscaling::SupportsPerformanceCostMeasurement()"))
        driver = (driver.replace("BLOCK_POLICY", definition(renderdoc, "bool ShouldBlockUpscaling()"))
                  .replace("COMPATIBILITY", definition(renderdoc, "bool IsUpscalingCompatible()"))
                  .replace("BLOCK_CHECK", renderdoc_check(source))
                  .replace("METHODS", methods))
        result = compile_fixture(driver)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_recreation_and_post_load_recovery_queries(self):
        source = (ROOT / "src/Features/Upscaling.cpp").read_text(encoding="utf-8")
        for devbench in (False, True):
            with self.subTest(devbench=devbench):
                result = compile_fixture(build_fixture(source), devbench=devbench)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
