"""Compile shadow ownership and group rejection arithmetic in the portable test."""

import argparse
import re
from pathlib import Path

from extract_adaptive_balance_toggle import function


def extract(root, output):
    shaders = root / "features/Screen-Space Shadows/Shaders/ScreenSpaceShadows"
    ownership = (shaders / "ShadowRayOwnership.hlsli").read_text(encoding="utf-8-sig")
    raymarch = (shaders / "bend_sss_gpu.hlsli").read_text(encoding="utf-8-sig")
    wave_size = re.search(r"#define WAVE_SIZE (\d+)", raymarch).group(1)
    source = ownership + "\n" + "\n".join(function(raymarch, signature) for signature in [
        "static uint GetShadowReadCount(",
        "static bool FoveatedGroupHasReceivers(",
        "static bool ComputeWavefrontExtents(",
    ])
    # Adapt HLSL output parameters and loop attributes; retain the production arithmetic.
    source = re.sub(r"\bout\s+(\w+)\s+(\w+)", r"\1& \2", source)
    source = source.replace("[unroll]", "").replace("[branch]", "")
    output.mkdir(parents=True, exist_ok=True)
    (output / "shadow_group_culling_under_test.h").write_text(
        f"#define WAVE_SIZE {wave_size}\n" + source, encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    extract(args.root, args.output)
