"""Engine Lighting policy shared by offline compilation and cache identities."""

from pathlib import Path
from copy import deepcopy


def skips_optimization(source: str, stage: str, *, debug_compile: bool = False,
                       partial_precision: bool = False, avoid_flow_control: bool = False) -> bool:
    """Mirror Util::ShaderCompileFlags without applying this policy to helpers."""
    return (Path(source).name.casefold() == "lighting.hlsl" and stage.upper() == "PSHADER"
            and not debug_compile and not partial_precision and not avoid_flow_control)


def digest_tag(source: str, stage: str, global_state: str) -> str:
    """Keep the old digest for every unaffected compiler configuration."""
    state = set(global_state.split(";"))
    return "opt=skip;" if skips_optimization(
        source, stage,
        debug_compile=bool(state & {"D3DCOMPILE_DEBUG", "D3DCOMPILE_SKIP_OPTIMIZATION"}),
        partial_precision="D3DCOMPILE_PARTIAL_PRECISION" in state,
        avoid_flow_control="D3DCOMPILE_AVOID_FLOW_CONTROL" in state,
    ) else ""


def optimized_validation_config(config: dict) -> dict:
    """Select /Od runtime stages for strict /O3 validation without warning waivers."""
    selected = deepcopy(config)
    selected.pop("warnings", None)
    selected["shaders"] = []
    for shader in config["shaders"]:
        stages = {stage: entries for stage, entries in shader["configs"].items()
                  if skips_optimization(shader["file"], stage)}
        if stages:
            selected["shaders"].append(deepcopy({**shader, "configs": stages}))
    if not selected["shaders"]:
        raise ValueError("No unoptimized runtime shader stages found for /O3 validation")
    return selected


if __name__ == "__main__":
    import argparse
    import yaml

    parser = argparse.ArgumentParser(description="Prepare strict optimized validation for /Od runtime stages.")
    parser.add_argument("--optimized-validation-config", required=True, type=Path)
    parser.add_argument("--output-config", required=True, type=Path)
    args = parser.parse_args()
    config = yaml.safe_load(args.optimized_validation_config.read_text(encoding="utf-8"))
    args.output_config.parent.mkdir(parents=True, exist_ok=True)
    args.output_config.write_text(yaml.safe_dump(optimized_validation_config(config), sort_keys=False), encoding="utf-8")
