"""Extract FOV production settings and UI paths for integration tests."""

import argparse
import re
from pathlib import Path

from extract_adaptive_balance_toggle import between, function


def extract(root, output):
    output.mkdir(parents=True, exist_ok=True)
    sources = {
        name: (root / "src" / name).read_text(encoding="utf-8-sig")
        for name in ["Features/Upscaling/FoveationHost.cpp", "Features/Upscaling/Detail/Foveation.h",
                     "Features/Upscaling/Foveation/SettingsUI.cpp", "Features/ScreenSpaceGI.cpp",
                     "Features/ScreenSpaceShadows.cpp", "Features/VR.cpp",
                     "MenuDevBenchBridge.cpp", "State.cpp"]
    }
    upscaling_source = sources["Features/Upscaling/Detail/Foveation.h"]
    bodies = [function(upscaling_source, "\tstruct FoveatedMaskProfileParams") + ";"]
    bodies.append("namespace ScreenSpaceGIDetail {\n" +
                  function(sources["Features/ScreenSpaceGI.cpp"], "\tstruct FoveatedMask") +
                  ";\n}\nusing ScreenSpaceGIDetail::FoveatedMask;\n")
    bodies.extend(function(sources["Features/Upscaling/FoveationHost.cpp"], sig) for sig in [
            "\tfloat ClampFoveatedCenterScale(",
            "\tfloat ClampFoveatedCenterHorizontalScale(",
            "\tfloat ClampFoveatedMaskOffsetAdjustment(",
    ])
    for name, signatures in {
        "Features/Upscaling/Detail/Foveation.h": [
            "\tinline FoveatedMaskProfileParams GetFoveatedMaskProfileParams("],
        "Features/Upscaling/FoveationHost.cpp": [
            "bool Upscaling::IsSharedFoveatedMaskActive()",
            "bool Upscaling::SetFoveatedUpscalingEnabled(",
            "float Upscaling::GetFoveatedBlendFalloff()",
            "bool Upscaling::SetFoveatedBlendCurve(",
        ],
        "Features/Upscaling/Foveation/SettingsUI.cpp": [
            "void Upscaling::DrawFoveatedBlendSettings()",
            "void Upscaling::DrawFoveatedCalibration()"],
        "Features/ScreenSpaceGI.cpp": [
            "\tFoveatedMask ResolveSharedMask(const ScreenSpaceGI::Settings& a_settings,\n",
            "\tFoveatedMask ResolveSharedMask(const ScreenSpaceGI::Settings& a_settings, bool",
            "\tFoveatedMask ResolveActiveSharedMask(",
            "\tvoid SyncResolvedSharedMaskScale(",
            "void ScreenSpaceGI::SetOCUEffectFoveationEnabled(",
            "void ScreenSpaceGI::DrawOCUEffectFoveationSettings()",
            "bool ScreenSpaceGI::IsRuntimeEnabled()",
            "ScreenSpaceGIFoveation::Status ScreenSpaceGI::GetFoveationStatus() const",
            "void ScreenSpaceGI::SetFoveationEnabled(",
            "void ScreenSpaceGI::DrawFoveationSettings()"],
        "Features/ScreenSpaceShadows.cpp": [
            "bool ScreenSpaceShadows::IsRuntimeEnabled()",
            "void ScreenSpaceShadows::DrawFoveationSettings()"],
        "MenuDevBenchBridge.cpp": ["\tstd::string ValidateFovBlendCurve(", "\tjson FovSettingsStatus()"],
    }.items():
        bodies.extend(function(sources[name], sig) for sig in signatures)
    gi = sources["Features/ScreenSpaceGI.cpp"]
    shadows = sources["Features/ScreenSpaceShadows.cpp"]
    bodies.append(function(shadows, "\tstruct FoveatedShadowState") + ";")
    bodies.extend(function(shadows, sig) for sig in [
        "\tFoveatedShadowState ResolveFoveatedShadowState(",
        "\tFoveatedCommon::DispatchBounds BuildFoveatedBounds("])
    bodies.append(function(shadows, "bool ScreenSpaceShadows::IsFoveationActive() const"))
    bodies.append("void ScreenSpaceGI::UpdateFoveatedBounds() {\n"
                  "const bool isVR = REL::Module::IsVR();\n"
                  "const auto mask = ResolveActiveSharedMask(settings);\n"
                  "const float centerScale = mask.scale;\n"
                  "const std::array<uint, 2> resolution{2000, 1000};\n"
                  + between(gi, "\tusing DispatchRect = CenterDispatchRect;",
                            "\tauto forEachCenterRect") + "}\n")
    gi_header = (root / "src/Features/ScreenSpaceGI.h").read_text(encoding="utf-8-sig")
    (output / "fov_ssgi_cache_types.h").write_text(
        between(gi_header, "\tstruct CenterDispatchRect", "\tstatic constexpr int kResourceProfileFullGI"),
        encoding="utf-8")

    def assignment(source, pattern):
        matches = re.findall(pattern, source)
        if len(matches) != 1:
            raise ValueError(f"Expected one production assignment: {pattern}")
        return matches[0] + "\n"

    bodies.append("float ShaderDetailFeather(const Upscaling::Profile& profile) {\n"
                  "const float centerScale = profile.sharedVisibleScale;\n"
                  "const float centerHorizontalScale = profile.centerHorizontalScale;\n"
                  "const float activeLightingMode = 1.0f;\n"
                  "struct { std::array<float, 4> VRFoveationData0{}; } data;\n"
                  + assignment(sources["State.cpp"],
                               r"data\.VRFoveationData0\s*=\s*\{\s*centerScale[^;]+;")
                  + "return data.VRFoveationData0[1]; }\n")
    bodies.append("float SsgiBufferFeather() {\n"
                  "const auto a_mask = ResolveActiveSharedMask(globals::features::screenSpaceGI.settings);\n"
                  "struct { float CenterFullResMaskFeather = 0.0f; } data;\n"
                  + assignment(gi, r"data\.CenterFullResMaskFeather\s*=[^;]+;")
                  + "return data.CenterFullResMaskFeather; }\n")
    bodies.append("bool SsgiBufferResolved(const ScreenSpaceGI::Settings& settings) {\n"
                  "const auto a_mask = ResolveActiveSharedMask(settings);\n"
                  "struct { bool AOOutputResolved = false; } data;\n"
                  + assignment(gi, r"data\.AOOutputResolved\s*=[^;]+;")
                  + "return data.AOOutputResolved; }\n")
    bodies.append("float ShadowRaymarchFeather(const FoveatedShadowState& foveatedState) {\n"
                  "struct { float FoveatedData0[4]{}; } data;\n"
                  + assignment(shadows, r"\bdata\.FoveatedData0\[1\]\s*=[^;]+;")
                  + "return data.FoveatedData0[1]; }\n")
    bodies.append("float ShadowRaymarchMode(const FoveatedShadowState& foveatedState) {\n"
                  "struct { float FoveatedData0[4]{}; } data;\n"
                  + assignment(shadows, r"\bdata\.FoveatedData0\[3\]\s*=[^;]+;")
                  + "return data.FoveatedData0[3]; }\n")
    bodies.append("FoveatedShadowState ShadowRaymarchCoverage(const ScreenSpaceShadows& shadows) {\n"
                  "const auto& bendSettings = shadows.bendSettings;\n"
                  "const bool enableStereoSync = shadows.enableStereoSync;\n"
                  + assignment(function(shadows, "ScreenSpaceShadows::StereoPass ScreenSpaceShadows::DrawShadows()"),
                               r"const FoveatedShadowState foveatedState\s*=[^;]+;")
                  + "return foveatedState; }\n")
    shadow_header = (root / "src/Features/ScreenSpaceShadows.h").read_text(encoding="utf-8-sig")
    bodies.append(function(shadow_header, "\tstruct alignas(16) StereoSyncCB") + ";")
    stereo_sync = function(shadows, "void ScreenSpaceShadows::DrawStereoSync(")
    bodies.append("StereoSyncCB ShadowStereoConstants(float2 resolution) {\n"
                  + between(stereo_sync, "StereoSyncCB cbData{};", "stereoSyncCB->Update(cbData);")
                  + "return cbData; }\n")
    bodies.append("std::array<uint32_t, 2> ShadowStereoDispatch(float2 resolution) {\n"
                  + assignment(stereo_sync, r"const uint32_t frameWidth\s*=[^;]+;")
                  + assignment(stereo_sync, r"const uint32_t frameHeight\s*=[^;]+;")
                  + assignment(stereo_sync, r"const uint32_t groupsX\s*=[^;]+;")
                  + assignment(stereo_sync, r"const uint32_t groupsY\s*=[^;]+;")
                  + "return { groupsX, groupsY }; }\n")
    vr = sources["Features/VR.cpp"]
    start = vr.index('\t\tdrawSection("Screen-Space Effects");')
    end = vr.index('\t\tdrawSection("Shader FOV");', start)
    bodies.append("void DrawScreenSpaceControls() {\n"
                  "auto& screenSpaceGI = globals::features::screenSpaceGI;\n"
                  "auto& screenSpaceShadows = globals::features::screenSpaceShadows;\n"
                  "const bool screenSpaceShadowsRuntimeActive = screenSpaceShadows.IsRuntimeEnabled();\n"
                  "const bool foveatedProfileActive = globals::features::upscaling.IsSharedFoveatedMaskActive();\n"
                  + vr[start:end] + "}\n")
    (output / "fov_under_test.h").write_text("\n".join(bodies), encoding="utf-8")
    defaults = []
    for feature, result_type in [("ScreenSpaceGI", "bool"), ("ScreenSpaceShadows", "unsigned")]:
        source = (root / "src/Features" / (feature + ".h")).read_text(encoding="utf-8-sig")
        expression = re.search(r"\bEnableFoveated\s*=\s*([^;]+);", source).group(1)
        defaults.append(f"{result_type} {feature}FovDefault() {{ return {expression}; }}")
    upscaling = (root / "src/Features/Upscaling.h").read_text(encoding="utf-8-sig")
    for field, result_type in [("foveatedBlendCurveEnabled", "bool"), ("foveatedBlendFalloff", "float")]:
        expression = re.search(r"\b" + field + r"\s*=\s*([^;]+);", upscaling).group(1)
        defaults.append(f"{result_type} {field}Default() {{ return {expression}; }}")
    (output / "fov_defaults.h").write_text("\n".join(defaults), encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source-dir", type=Path, required=True)
    parser.add_argument("--output-dir", type=Path, required=True)
    args = parser.parse_args()
    extract(args.source_dir, args.output_dir)
