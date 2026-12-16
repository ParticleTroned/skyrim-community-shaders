"""Run pinned hlslkit with the runtime's production compiler policies."""

from __future__ import annotations

import inspect
import logging
from pathlib import Path
import subprocess
import time

from hlslkit import compile_shaders as compiler
from shader_compile_policy import skips_optimization

_compile_shader = compiler.compile_shader
_validate_shader_inputs = compiler.validate_shader_inputs
_process_single_warning = compiler.process_single_warning
_compile_signature = inspect.signature(_compile_shader)


def compile_runtime(values, *, skip_optimization):
    """Use runtime flags while retaining hlslkit diagnostics and cancellation ownership."""
    result = {"file": values["shader_file"], "entry": values["entry"], "type": values["shader_type"],
              "log": "", "success": False, "cmd": [], "duration_seconds": 0.0}
    if compiler.stop_event.is_set():
        return {**result, "log": "Compilation aborted."}
    error = validate_shader_inputs(values["fxc_path"], values["shader_file"], values["output_dir"],
                                   values["defines"], values["shader_dir"])
    if error:
        return {**result, "log": error}
    shader_dir = Path(values["shader_dir"])
    source = (Path(values["shader_file"]).resolve() if shader_dir.is_file()
              else shader_dir / Path(values["shader_file"]).name).resolve()
    if not source.is_file():
        return {**result, "log": f"Shader file not found: {source}"}
    descriptor = values["entry"].rsplit(":", 1)[-1]
    if not 1 <= len(descriptor) <= 8 or any(character not in "0123456789ABCDEF" for character in descriptor):
        return {**result, "log": f"Invalid shader cache descriptor: {descriptor}"}
    stages = {"PSHADER": ("ps_5_0", ".pso"), "VSHADER": ("vs_5_0", ".vso"), "CSHADER": ("cs_5_0", ".cso")}
    stage = stages.get(values["shader_type"].upper())
    if stage is None:
        return {**result, "log": f"Unsupported shader type: {values['shader_type']}"}
    destination = Path(values["output_dir"]).resolve() / source.stem / (descriptor + stage[1])
    destination.parent.mkdir(parents=True, exist_ok=True)
    command = [values["fxc_path"], "/T", stage[0], "/E", "main", "/Fo", str(destination),
               "/Od" if skip_optimization else "/O3", "/Ges", "/Vd", str(source)]
    for define in values["defines"]:
        command.extend(("/D", define))
    include_dirs = ([str(shader_dir.resolve())] if shader_dir.is_dir() else [])
    for directory in [str(Path(values["shader_file"]).resolve().parent), *(values["extra_includes"] or [])]:
        absolute = str(Path(directory).resolve())
        if absolute not in include_dirs:
            include_dirs.append(absolute)
    for directory in include_dirs:
        command.extend(("/I", directory))
    result["cmd"] = command
    logging.debug("Executing command: %s", " ".join(command))
    process = None
    started = time.perf_counter()
    try:
        process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                   text=True, cwd=shader_dir.parent if shader_dir.is_file() else shader_dir)
        with compiler.running_processes_lock:
            compiler.running_processes.add(process)
        if compiler.stop_event.is_set():
            process.terminate()
        stdout, stderr = process.communicate()
        result.update(log=stdout + stderr, success=process.returncode == 0)
    except Exception as error:
        result["log"] = str(error)
        if process is not None and process.poll() is None:
            try:
                process.kill()
                process.communicate()
            except Exception as cleanup_error:
                result["log"] += f"\nCompiler shutdown failed: {cleanup_error}"
    finally:
        with compiler.running_processes_lock:
            if process is None or process.poll() is not None:
                compiler.running_processes.discard(process)
    result["duration_seconds"] = time.perf_counter() - started
    if values["debug"]:
        logging.debug("Shader compilation success=%s: %s", result["success"], result["log"])
    return result


def compile_lighting(values):
    return compile_runtime(values, skip_optimization=True)


def process_single_warning(line, result, baseline_warnings, suppress_warnings,
                           all_warnings, new_warnings_dict, suppressed_warnings_count):
    """Accept FXC's early-return diagnostic only for successful /Od Lighting PS."""
    if (result.get("success") and "/Od" in result.get("cmd", ())
            and skips_optimization(result["file"], result["type"])):
        # Optimized validation still checks X4000; retain the raw compiler log.
        suppress_warnings = [*suppress_warnings, "x4000"]
    return _process_single_warning(line, result, baseline_warnings, suppress_warnings,
                                   all_warnings, new_warnings_dict, suppressed_warnings_count)


def validate_shader_inputs(fxc_path, shader_file, output_dir, defines, shader_dir):
    # Validate empty definitions as bare names; all other upstream checks remain.
    validation_defines = [value[:-2] if value.endswith("= ") else value for value in defines]
    return _validate_shader_inputs(fxc_path, shader_file, output_dir, validation_defines, shader_dir)


def compile_shader(fxc_path, shader_file, shader_type, entry, defines, *args, **kwargs):
    # FXC consumes the next argument for NAME=; one space is an empty replacement.
    fxc_defines = [value + " " if value.endswith("=") else value for value in defines]
    bound = _compile_signature.bind(fxc_path, shader_file, shader_type, entry, fxc_defines, *args, **kwargs)
    bound.apply_defaults()
    values = bound.arguments
    names = {value.partition("=")[0] for value in defines}
    debug_compile = bool(names & {"D3DCOMPILE_DEBUG", "D3DCOMPILE_SKIP_OPTIMIZATION"})
    partial_precision = values["force_partial_precision"] or "D3DCOMPILE_PARTIAL_PRECISION" in names
    avoid_flow_control = "D3DCOMPILE_AVOID_FLOW_CONTROL" in names
    if values["optimization_level"] == "3" and not values["strip_debug_defines"] and not (debug_compile or partial_precision or avoid_flow_control):
        if skips_optimization(shader_file, shader_type):
            return compile_lighting(values)
        return compile_runtime(values, skip_optimization=False)
    return _compile_shader(*bound.args, **bound.kwargs)


def main() -> int:
    compiler.validate_shader_inputs = validate_shader_inputs
    compiler.compile_shader = compile_shader
    compiler.process_single_warning = process_single_warning
    return compiler.main()


if __name__ == "__main__":
    raise SystemExit(main())
