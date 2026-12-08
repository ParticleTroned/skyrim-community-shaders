"""Engine Lighting policy shared by offline compilation and cache identities."""

from pathlib import Path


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
