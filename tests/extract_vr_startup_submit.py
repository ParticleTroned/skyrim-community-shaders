"""Compile startup admission, mask proof and stereo publication from production bodies."""

import argparse
from pathlib import Path
import re

from skylighting_settings_test import block


def definition(source: str, signature: str) -> str:
    matches = list(re.finditer(re.escape(signature) + r"[^;{]*\{", source))
    if len(matches) != 1:
        raise ValueError(f"Expected one production definition of {signature}, found {len(matches)}")
    return block(source[matches[0].start():], signature)


def extract(root: Path, output: Path) -> None:
    units = {path.name: path.read_text(encoding="utf-8")
             for path in (root / "src/Features/Upscaling").glob("*.cpp")}
    units["Upscaling.cpp"] = (root / "src/Features/Upscaling.cpp").read_text(encoding="utf-8")
    header = (root / "src/Features/Upscaling.h").read_text(encoding="utf-8")
    proof = (root / "src/Features/Upscaling/Detail/VRProof.h").read_text(encoding="utf-8")
    output.mkdir(parents=True, exist_ok=True)

    def production(signature: str) -> str:
        matches = [definition(source, signature) for source in units.values()
                   if re.search(re.escape(signature) + r"[^;{]*\{", source)]
        if len(matches) != 1:
            raise ValueError(f"Expected one production definition of {signature}, found {len(matches)}")
        return matches[0]

    members = "\n".join(definition(header, name) + ";" for name in (
        "enum class ResolutionOwner", "enum class UpscalingOutputTarget", "struct RuntimeResolutionPlan",
        "enum class HMDMaskClearPhase", "enum class VRPostLoadCompositorHoldState",
        "enum class VRPostLoadCompositorHoldRoute", "struct VRPostLoadHMDMaskRepairEvidence",
        "struct ReleasedStartupMask", "struct VRPostLoadCompositorKeepaliveSubmission",
        "enum class VRPostLoadCompositorKeepaliveDisposition"))
    members += "\n" + definition(header, "static constexpr float GetQualityModeResolutionScale(")
    (output / "vr_startup_submit_types.h").write_text(members + "\n", encoding="utf-8")

    helpers = "\n".join(production(signature) for signature in (
        "uint32_t ReadFrameEyeMaskState(", "uint32_t RecordFrameEyeMaskState(",
        "bool TryRecordFrameEyeMaskState(", "bool IsVRRenderScaleResolutionPlanExact(",
        "bool TryGetNormalizedVRBounds(", "bool InputBoundsMatchCombinedStereoEye(",
        "bool InputBoundsMatchFullTexture("))
    start = proof.index("\ttemplate <class Transition>")
    end = proof.index("\tbool IsVRFixedVendorResolutionPlanOwnerExact(")
    helpers += "\n" + proof[start:end]
    (output / "vr_startup_submit_helpers.h").write_text(helpers + "\n", encoding="utf-8")

    methods = "std::optional<VRSubmitStageMaskRepairProof>\n" + production("ValidateVRSubmitStageMaskRepairContract(")
    methods += "\n" + "\n".join(production(signature) for signature in (
        "bool IsRenderScaleMethodEligible(",
        "bool IsVRRenderScaleDesiredProfileActive(\n",
        "uint32_t Upscaling::ScaleVRRenderDimension(",
        "bool IsVRStartupRenderScaleBootSizingContractExact(",
        "bool CanQueueVRRenderScaleActivation(",
        "void Upscaling::DecideStartupRenderTargetSize(",
        "void Upscaling::ServiceVRPreLoadRenderScaleReadiness(",
        "bool ShouldBlockVRRenderScaleBootLatchForPendingWork(",
        "void Upscaling::BindVRInitialSaveLoadProfile(",
        "bool Upscaling::IsVRStartupRenderScaleRequest(",
        "uint64_t Upscaling::GetVRStartupActivationBudgetMs(",
        "bool Upscaling::IsVRStartupWorldReady(",
        "bool Upscaling::IsVRStartupActivationSafe(",
        "bool Upscaling::CanActivateVRRenderScaleDuringStartupGrace(",
        "bool Upscaling::CanContinueVRStartupSubmitMasks(",
        "bool Upscaling::IsVRPostLoadCompositorHoldOwnedByLoadingSerial(",
        "bool Upscaling::IsVRInitialLoadPresentationProtectionActive(",
        "uint64_t Upscaling::BeginVRPostLoadCompositorSubmitScope(",
        "void Upscaling::EndVRPostLoadCompositorSubmitScope(",
        "bool Upscaling::IsVRPostLoadCompositorHoldActive(",
        "bool Upscaling::ShouldClearHMDMaskInPhase(",
        "void Upscaling::RecordVRPostLoadHMDMaskRepair(",
        "void Upscaling::ResetVRPostLoadCompositorHoldLocked(",
        "void Upscaling::FinishVRInitialLoadPresentationProtectionLocked(",
        "void Upscaling::FinishVRInitialLoadPresentationProtectionPhysicalLocked(",
        "void Upscaling::QuarantineVRPostLoadCompositorCycleLocked(",
        "bool Upscaling::ShouldSuppressVRPostLoadCompositorSubmit("))
    methods += "\nUpscaling::VRPostLoadCompositorKeepaliveDisposition\n" + production("Upscaling::CompleteVRPostLoadCompositorSubmit(")
    (output / "vr_startup_submit_methods.h").write_text(methods + "\n", encoding="utf-8")

    submit = units["VRSubmit.cpp"]
    first = submit.index("\tconst auto canClearStartupInput =")
    last = submit.index("\tif (!presentationOnly && !reuseRuntimeFSRStereoOutput)", first)
    (output / "vr_startup_input_sanitation.h").write_text(submit[first:last], encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project-root", type=Path, required=True)
    parser.add_argument("--output-directory", type=Path, required=True)
    args = parser.parse_args()
    extract(args.project_root, args.output_directory)
