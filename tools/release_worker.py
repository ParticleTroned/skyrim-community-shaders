"""Resume selected release cache variants with the canonical compiler and packer."""

from __future__ import annotations

import argparse
import importlib.util
import importlib.metadata
import inspect
import json
import os
import sys
import threading
import traceback
import uuid
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timezone
from pathlib import Path


from release_worker_support import (
    AlreadyRunning, cache_selection, checked_path, file_inventory, own_process_job,
    package_selection, retain_interrupted, validate_config, worker_ownership,
)
from release_worker_package import finish_package, package_runtime_options
from shader_compile_checkpoints import Checkpoints, atomic_json


def load_module(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, path)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"Cannot load {path}")
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


def canonical_modules(config: dict):
    tools = Path(config["repository"]) / "tools"
    from build_provenance import sha256_file
    for name in ("build_provenance", "shader_bytecode", "shader_cache_manifest", "standalone_shader_cache", "terrain_shader_cache", "shader_compile_policy"):
        module = sys.modules.get(name)
        if module is not None and sha256_file(Path(module.__file__)) != sha256_file(tools / (name + ".py")):
            raise ValueError(f"Imported helper differs from the frozen release source: {name}")
    sys.path.insert(0, str(tools))
    return load_module("release_cache_builder", tools / "build-shader-cache.py")


def compile_mode(config: dict) -> int:
    config = validate_config(config)
    verify_compiler_pin(Path(config["repository"]))
    builder = canonical_modules(config)
    from build_provenance import sha256_file, tree_digest
    from shader_cache_manifest import compile_task_defines
    adapter = load_module("canonical_shader_adapter", Path(config["repository"]) / "tools/shader_cache_compile.py")
    native = adapter.compiler
    signature = inspect.signature(adapter._compile_shader)
    original = adapter.compile_shader
    arguments = native.parse_arguments(4)
    shader_root = checked_path(Path(arguments.shader_dir))
    output_root = checked_path(Path(arguments.output_dir))
    if arguments.extra_includes:
        raise ValueError("Release builds require includes inside the frozen shader tree")
    workspace = Path(config["workspace"])
    if (not shader_root.is_relative_to(workspace) or not output_root.is_relative_to(workspace)
            or shader_root == workspace or output_root == workspace
            or shader_root.is_relative_to(output_root) or output_root.is_relative_to(shader_root)
            or not checked_path(Path(arguments.config)).is_relative_to(workspace)
            or arguments.jobs != config["jobs"]
            or checked_path(Path(arguments.fxc)) != Path(config["fxc"])):
        raise ValueError("Compiler arguments differ from the owning worker configuration")
    file_inventory(output_root)
    store = Checkpoints(Path(config["state"]) / "objects")
    file_inventory(shader_root)
    shared = {"schema": 1, "shaderRoot": str(shader_root), "shaderTree": tree_digest(shader_root),
              "compiler": sha256_file(Path(arguments.fxc)),
              "compilerModule": sha256_file(Path(native.__file__)),
              "adapter": sha256_file(Path(adapter.__file__))}
    policy_path = Path(config["repository"]) / "tools/shader_compile_policy.py"
    if policy_path.is_file():
        shared["compilePolicy"] = sha256_file(policy_path)
    counters = {"reused": 0, "compiled": 0}
    counter_lock = threading.Lock()
    from hlslkit.compile_shaders import parse_shader_configs
    expected = compile_task_defines(parse_shader_configs(arguments.config))
    # Concurrent parent creation can change Windows resolve() namespace prefixes.
    for family in sorted({family for family, _ in expected}):
        directory = checked_path(output_root / family)
        if not directory.is_relative_to(output_root):
            raise ValueError("Compiler output escaped its cache directory")
        directory.mkdir(parents=True, exist_ok=True)
    existing = builder.cache_blob_paths(output_root)
    if len(existing) > 20000:
        raise RuntimeError("Unexpectedly large interrupted cache")
    displaced = Path(config["state"]) / "displaced" / uuid.uuid4().hex
    for blob in existing:
        if (blob.parent.name, blob.name) not in expected:
            if not blob.resolve().is_relative_to(output_root):
                raise RuntimeError("Cache contains an escaped path")
            destination = displaced / blob.relative_to(output_root)
            destination.parent.mkdir(parents=True, exist_ok=True)
            blob.replace(destination)

    def checked_compile(*args, **kwargs):
        bound = signature.bind(*args, **kwargs)
        bound.apply_defaults()
        values = bound.arguments
        (source_key, blob_name), macros = next(iter(compile_task_defines([
            (values["shader_file"], values["shader_type"], values["entry"], values["defines"])
        ]).items()))
        target = checked_path(Path(values["output_dir"]) / source_key / blob_name)
        if not target.is_relative_to(output_root):
            raise ValueError("Compiler output escaped its cache directory")
        extension = target.suffix
        options = {name: values[name] for name in ("debug", "strip_debug_defines", "optimization_level",
                   "force_partial_precision", "debug_defines", "extra_includes")}
        if options["debug_defines"] is not None:
            options["debug_defines"] = sorted(options["debug_defines"])
        inputs = {**shared, "source": values["shader_file"], "stage": values["shader_type"],
                  "entry": values["entry"], "macros": macros, "options": options}
        restored = store.restore(inputs, target, extension)
        if restored is not None and "warning " in restored["diagnostics"].lower() and not restored.get("command"):
            # Warning policy requires the producer's flags, never inferred context.
            restored = None
        if restored is not None and not native.stop_event.is_set():
            with counter_lock:
                counters["reused"] += 1
            return {"file": values["shader_file"], "entry": values["entry"], "type": values["shader_type"],
                    "log": restored["diagnostics"], "success": True,
                    "cmd": restored.get("command", []), "duration_seconds": 0.0}
        result = original(*args, **kwargs)
        if result["success"]:
            store.save(inputs, target, extension, diagnostics=result["log"], command=result["cmd"])
            with counter_lock:
                counters["compiled"] += 1
        return result

    native.validate_shader_inputs = adapter.validate_shader_inputs
    native.compile_shader = checked_compile
    if hasattr(adapter, "process_single_warning"):
        native.process_single_warning = adapter.process_single_warning
    result = native.main()
    print(f"Durable checkpoint results: {json.dumps(counters, sort_keys=True)}", flush=True)
    completed = counters["compiled"] + counters["reused"]
    if result == 0 and completed != len(expected):
        raise RuntimeError(f"Shader compilation completed only {completed}/{len(expected)} tasks")
    return result


def checkpoint_helpers(original, tasks, shader_root, cache_dir, fxc, jobs, state, implementation):
    """Checkpoint helpers individually while retaining the canonical FXC invocation."""
    from build_provenance import sha256_file, tree_digest
    import standalone_shader_cache
    if not 0 < len(tasks) <= 4096 or not 1 <= jobs <= 64:
        raise ValueError("Invalid standalone checkpoint workload")
    store = Checkpoints(state / "objects")
    shared = {"kind": "standalone", "shaderRoot": str(shader_root.resolve()),
              "shaderTree": tree_digest(shader_root), "compiler": sha256_file(Path(fxc)),
              "implementation": sha256_file(implementation)}

    def one(item, compile_one):
        relative, request = item
        destination = cache_dir / relative
        if not checked_path(destination).is_relative_to(checked_path(cache_dir)):
            raise RuntimeError("Standalone checkpoint escaped the task cache")
        inputs = {**shared, "request": {key: value for key, value in request.items() if key != "compile_digest"}}
        extension = standalone_shader_cache.STAGES[request["profile"]][1]
        record = store.restore(inputs, destination, extension)
        if record is None:
            diagnostics = compile_one()
            record = store.save(inputs, destination, extension, diagnostics=diagnostics)
        return record["diagnostics"]

    if "task_runner" in inspect.signature(original).parameters:
        original(tasks, shader_root, cache_dir, fxc, jobs, task_runner=one)
    else:
        # Older frozen compilers retain diagnostics in the append-only worker log.
        def legacy(item):
            def compile_one():
                original(dict([item]), shader_root, cache_dir, fxc, 1)
                return ""
            one(item, compile_one)

        with ThreadPoolExecutor(max_workers=jobs) as pool:
            list(pool.map(legacy, tasks.items()))


def build_selection(config: dict, builder) -> dict:
    """Validate requested capabilities against the frozen canonical builder."""
    selection = cache_selection(config)
    unknown = set(selection["runtimes"]) - builder.configs_for(Path(config["repository"])).keys()
    if unknown:
        raise ValueError(f"Unsupported cache runtimes: {', '.join(sorted(unknown))}")
    profile = builder.CACHE_PROFILES.get(selection["cacheProfile"])
    if profile is None:
        raise ValueError(f"Unsupported cache profile: {selection['cacheProfile']}")
    builder.validate_cache_profile(profile, selection["runtimes"])
    return selection


def runtime_build_options(selection: dict, builder) -> dict:
    """Translate the selected matrix to the canonical runtime builder options."""
    return {"profile": builder.CACHE_PROFILES[selection["cacheProfile"]],
            "reverse_z_enabled": selection["depthModes"] == ["on"],
            "both_depth_conventions": len(selection["depthModes"]) == 2}


def captured_build_options(config: dict, builder, expected: dict | None = None) -> dict:
    """Bind the canonical captured inventory to the worker's immutable inputs."""
    if "captureManifest" not in config:
        return {}
    if (not hasattr(builder, "captured_shader_cache")
            or "captured_inputs" not in inspect.signature(builder.build_runtime).parameters):
        raise ValueError("Frozen release builder does not support captured shader inputs")
    from build_provenance import sha256_file
    path = checked_path(Path(config["captureManifest"]))
    fingerprint = {"path": str(path), "sha256": sha256_file(path)}
    if expected is not None and fingerprint != expected:
        raise ValueError("Captured shader inputs changed before parsing")
    captured = builder.captured_shader_cache.load_manifest(path)
    if sha256_file(path) != fingerprint["sha256"]:
        raise ValueError("Captured shader inputs changed during parsing")
    if captured["runtime"] not in cache_selection(config)["runtimes"]:
        raise ValueError("Captured shader runtime is not selected for this worker")
    return {"captured_inputs": captured}


def captured_runtime_options(config: dict, builder, expected: dict | None = None) -> dict:
    """Validate every selected inventory before any runtime starts compiling."""
    expected = expected or {}
    if "captureManifests" not in config:
        options = captured_build_options(config, builder, expected.get("captureManifest"))
        return {options["captured_inputs"]["runtime"]: options} if options else {}
    result = {}
    for runtime, path in config["captureManifests"].items():
        options = captured_build_options({**config, "captureManifest": path}, builder,
                                         expected.get("captureManifests", {}).get(runtime))
        if options["captured_inputs"]["runtime"] != runtime:
            raise ValueError("Captured manifest runtime differs from its selected runtime")
        result[runtime] = options
    return result


def canonical_fomod(config: dict, selection: dict):
    """Reject unsupported installer selections before starting compilation."""
    fomod = load_module("release_fomod_validation", Path(config["repository"]) / "tools/build-fomod-package.py")
    if "package" in config:
        package_runtime_options(package_selection(config), fomod)
    return fomod


def validate_selected_cache(root: Path, runtime: str, abi: str, selection: dict, fomod) -> None:
    """Require the requested depth matrix on fresh output and completed-cache reuse."""
    fomod.validate_cache_source(root / "ShaderCache", "SE-AE" if runtime == "SE" else runtime,
                                abi)
    manifest = json.loads((root / "ShaderCache/PackManifest.json").read_bytes())
    depths = fomod.SHADER_CACHE_CONTRACT.validate_depth_variants(
        manifest.get("depthVariants"), manifest["compatibilityVariants"])
    if set(depths) != set(selection["depthModes"]):
        raise ValueError(f"Completed {runtime} cache does not match the requested depth matrix")


def prepare_shader_stage(snapshot: Path, stage: Path, state: Path, workspace: Path, builder) -> None:
    """Recreate interrupted staging from the verified immutable snapshot."""
    if stage.exists():
        expected, actual = file_inventory(snapshot), file_inventory(stage)
        if not stage.is_dir() or any(expected.get(name) != item for name, item in actual.items()):
            retain_interrupted(stage, state, workspace)
        elif actual == expected:
            return
    builder.shutil.copytree(snapshot, stage, dirs_exist_ok=True)


def prepare_runtime_publication(output: Path, runtime: str, state: Path, builder) -> None:
    """Retain incomplete publication state before the canonical publisher retries."""
    for path in (output / f".{runtime}.publishing", output / f".{runtime}.previous", output / runtime):
        checked_path(path)
        if path.exists():
            if path.name == runtime and not builder.is_replaceable_runtime_output(path):
                raise ValueError(f"Refusing to replace unrecognized runtime output: {path}")
            retain_interrupted(path, state, output)


def immutable_inputs(config: dict) -> dict:
    """Fingerprint all compiler, worker and release inputs at publication boundaries."""
    from build_provenance import sha256_file
    import hlslkit.compile_shaders
    compiler_package = Path(hlslkit.compile_shaders.__file__).parent
    identity = {
        "packages": {item.metadata["Name"]: item.version for item in importlib.metadata.distributions()},
        "compiler": sha256_file(Path(config["fxc"])),
        "compilerPackage": {name: value for name, value in file_inventory(compiler_package).items()
                            if name.endswith(".py")},
        "source": source_inventory(Path(config["repository"])), "core": file_inventory(Path(config["core"])),
        "worker": {name: sha256_file(Path(__file__).with_name(name)) for name in
                   ("release_worker.py", "release_worker_support.py", "shader_compile_checkpoints.py",
                    "release_worker_package.py", "build_provenance.py", "shader_bytecode.py")},
    }
    if "terrainPrewarm" in config:
        import terrain_shader_cache
        identity["terrainPrewarm"] = terrain_shader_cache.manifest_fingerprints(config["terrainPrewarm"])
    if "captureManifest" in config:
        path = checked_path(Path(config["captureManifest"]))
        identity["captureManifest"] = {"path": str(path), "sha256": sha256_file(path)}
    if "captureManifests" in config:
        identity["captureManifests"] = {
            runtime: {"path": str(checked_path(Path(path))), "sha256": sha256_file(Path(path))}
            for runtime, path in config["captureManifests"].items()}
    additional = config.get("package", {}).get("additionalCaches", {})
    if additional:
        identity["additionalCaches"] = {
            runtime: {"path": str(checked_path(Path(path))), "files": file_inventory(Path(path))}
            for runtime, path in additional.items()}
    return identity


def assert_inputs_unchanged(config: dict, identity: dict) -> None:
    if any(identity.get(name) != value for name, value in immutable_inputs(config).items()):
        raise ValueError("Build inputs changed during compilation; use a new task root")


def production_core_abi(config: dict) -> str:
    """Verify the universal production DLL against its exact producer manifest."""
    from build_provenance import sha256_file, validate_manifest_identity
    core = Path(config["core"])
    manifest = json.loads((core / "SKSE/Plugins/CSX.BuildManifest.json").read_bytes())
    validate_manifest_identity(manifest)
    build = manifest["identity"]["build"]
    expected_options = {"DEVBENCH_BRIDGE": "OFF", "TRACY_SUPPORT": "OFF", "NVPERF_SUPPORT": "OFF",
                        "CSX_GPU_CRASH_LOGGING": "OFF", "ENABLE_SKYRIM_SE": "ON",
                        "ENABLE_SKYRIM_AE": "ON", "ENABLE_SKYRIM_VR": "ON"}
    if (build["configuration"] != "Release" or build["pluginVersion"] != config["pluginVersion"]
            or any(build["options"].get(name) != value for name, value in expected_options.items())
            or manifest["identity"]["source"]["dirty"] is not False):
        raise ValueError("Release worker requires a clean universal production core")
    if manifest["identity"]["source"]["commit"] != config["sourceCommit"]:
        raise RuntimeError("Release core source identity changed")
    dll = core / "SKSE/Plugins/CommunityShaders.dll"
    if (sha256_file(dll) != manifest["artifact"]["sha256"]
            or dll.stat().st_size != manifest["artifact"]["sizeBytes"]):
        raise RuntimeError("Release production DLL differs from its producer manifest")
    return manifest["identity"]["shaderCache"]["abiId"]


def worker_mode(config_path: Path, config: dict) -> int:
    config = validate_config(config)
    builder = canonical_modules(config)
    selection = build_selection(config, builder)
    fomod = canonical_fomod(config, selection)
    profile = builder.CACHE_PROFILES[selection["cacheProfile"]]
    state = Path(config["state"])
    workspace = Path(config["workspace"])
    output = Path(config["output"])
    source = Path(config["repository"])
    core = Path(config["core"])
    with worker_ownership(config):
        job_handle = own_process_job()
        status_path = state / "status.json"

        def status(phase, condition="running", **details):
            atomic_json(status_path, {"state": condition, "phase": phase, "pid": os.getpid(),
                                      "updatedUtc": datetime.now(timezone.utc).isoformat(), **details})

        try:
            status("validate-inputs")
            abi = production_core_abi(config)
            verify_compiler_pin(source)
            for runtime, path in config.get("package", {}).get("additionalCaches", {}).items():
                validate_selected_cache(Path(path), runtime, abi, selection, fomod)
            input_identity = {
                "schema": 2, "sourceCommit": config["sourceCommit"],
                "python": sys.version,
                **immutable_inputs(config),
                "version": config["pluginVersion"], "abi": abi, "selection": selection,
            }
            terrain_options = {}
            captured_options = captured_runtime_options(config, builder, input_identity)
            if "terrainPrewarm" in config:
                if not hasattr(builder, "terrain_shader_cache"):
                    raise ValueError("Frozen release builder does not support terrain prewarm inputs")
                terrain_options["terrain_permutations"] = builder.terrain_shader_cache.load_manifests(
                    config["terrainPrewarm"], expected_fingerprints=input_identity["terrainPrewarm"])
            identity_path = state / "inputs-v2.json"
            if identity_path.exists() and json.loads(identity_path.read_bytes()) != input_identity:
                raise RuntimeError("Build inputs changed; use a new task root for different inputs")
            atomic_json(identity_path, input_identity)
            distribution = (builder.derive_distribution_profile(source)
                            if profile.name == builder.SHIPPED_CACHE_PROFILE.name else None)
            snapshots = {}
            for runtime in selection["runtimes"]:
                snapshot = state / f"source-{runtime}"
                exclusions = (distribution.excluded_packages if runtime == "SE" and distribution is not None
                              else frozenset(builder.NON_SHIPPED_PACKAGES))
                # Always derive and verify a fresh candidate, even after interrupted snapshot creation.
                candidate = state / f".source-{runtime}-{uuid.uuid4().hex}"
                builder.stage_merged_shaders(source, candidate, exclusions)
                for relative in file_inventory(candidate):
                    shipped = core / "Shaders" / relative
                    if (not shipped.is_file() or (candidate / relative).read_bytes().replace(b"\r\n", b"\n")
                            != shipped.read_bytes().replace(b"\r\n", b"\n")):
                        raise RuntimeError(f"Release core shader mismatch: {relative}")
                if snapshot.exists():
                    if file_inventory(snapshot) != file_inventory(candidate):
                        raise RuntimeError(f"Preserved {runtime} source differs from release inputs")
                    builder.shutil.rmtree(candidate)
                else:
                    candidate.replace(snapshot)
                snapshots[runtime] = snapshot
            os.environ["CSX_RELEASE_WORKER_CONFIG"] = str(config_path.resolve())
            compiler, yaml, write_manifest = builder.require_compile_tools()
            compiler = (sys.executable, str(Path(__file__).resolve()), "compile")
            original_helpers = builder.standalone_shader_cache.compile_tasks
            builder.standalone_shader_cache.compile_tasks = lambda tasks, stage, cache, fxc, jobs: checkpoint_helpers(
                original_helpers, tasks, stage, cache, fxc, jobs, state, source / "tools/standalone_shader_cache.py")
            for runtime in selection["runtimes"]:
                status(runtime)
                assert_inputs_unchanged(config, input_identity)
                snapshot = snapshots[runtime]
                stage = workspace / f"staged-shaders-{runtime}"
                prepare_shader_stage(snapshot, stage, state, workspace, builder)
                marker = state / f"complete-{runtime}-v2.json"
                published = output / runtime
                if marker.exists() and published.exists():
                    expected = json.loads(marker.read_bytes())
                    if (expected["inputs"] != input_identity
                            or managed_fingerprint(published, builder) != expected["files"]):
                        raise RuntimeError(f"Published {runtime} cache or build inputs changed")
                    validate_selected_cache(published, runtime, abi, selection, fomod)
                    print(f"{runtime}: preserved completed runtime verified", flush=True)
                    continue
                candidate, counts, sections = builder.build_runtime(
                    source_root=source, stage=stage, workspace=workspace, runtime=runtime,
                    config_path=builder.configs_for(source)[runtime], plugin_version=config["pluginVersion"],
                    jobs=config["jobs"], fxc=config["fxc"], compiler=compiler, yaml=yaml,
                    write_manifest=write_manifest, distribution_profile=distribution,
                    **runtime_build_options(selection, builder), **terrain_options, **captured_options.get(runtime, {}))
                if file_inventory(stage) != file_inventory(snapshot):
                    raise ValueError("Build inputs changed before cache publication")
                assert_inputs_unchanged(config, input_identity)
                validate_selected_cache(candidate, runtime, abi, selection, fomod)
                prepare_runtime_publication(output, runtime, state, builder)
                builder.publish_runtime_cache(candidate, output, runtime)
                atomic_json(marker, {"inputs": input_identity, "files": managed_fingerprint(published, builder),
                                     "blobCounts": counts, "featureSections": sections})
                print(f"{runtime}: complete and checkpointed: {counts}", flush=True)
            if "package" in config:
                status("package")
                assert_inputs_unchanged(config, input_identity)
                finish_package(config, fomod)
            status("finished", "complete")
            return 0
        except BaseException as error:
            status("stopped", "failed", error=str(error))
            traceback.print_exc()
            return 1


def source_inventory(source: Path) -> dict:
    """Freeze the canonical builder, distribution contracts and package sources."""
    result = {}
    for name in ("tools", "config", "package", "features", "src", ".github/configs"):
        result[name] = file_inventory(source / name)
    for name in ("CMakePresets.json", "CMakeLists.txt"):
        from build_provenance import sha256_file
        result[name] = sha256_file(source / name)
    return result


def verify_compiler_pin(source: Path) -> None:
    """Refuse a different hlslkit revision before accepting compiler checkpoints."""
    import re
    requirement = (source / "tools/shader-cache-requirements.txt").read_text(encoding="utf-8")
    expected = re.search(r"hlslkit\.git@([0-9a-f]{40})(?:\s|$)", requirement)
    installed = json.loads(importlib.metadata.distribution("hlslkit").read_text("direct_url.json") or "{}")
    if expected is None or installed.get("vcs_info", {}).get("commit_id") != expected[1]:
        raise ValueError("Install the frozen source's pinned shader-cache requirements before resuming")


def main() -> int:
    if len(sys.argv) > 1 and sys.argv[1] == "compile":
        del sys.argv[1]
        config = json.loads(Path(os.environ["CSX_RELEASE_WORKER_CONFIG"]).read_text(encoding="utf-8-sig"))
        return compile_mode(config)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--config", required=True, type=Path)
    parser.add_argument("--validate-config", action="store_true")
    arguments = parser.parse_args()
    config = json.loads(arguments.config.read_text(encoding="utf-8-sig"))
    if arguments.validate_config:
        config = validate_config(config)
        builder = canonical_modules(config)
        selection = build_selection(config, builder)
        captured_runtime_options(config, builder)
        canonical_fomod(config, selection)
        print(json.dumps(config))
        return 0
    try:
        return worker_mode(arguments.config, config)
    except AlreadyRunning:
        print("Another release worker is already active; no changes were made.", flush=True)
        return 75


def managed_fingerprint(runtime_root: Path, builder) -> dict:
    """Bind completed runtimes to all six exact managed-cache files."""
    cache = runtime_root / "ShaderCache"
    files = file_inventory(cache)
    names = ["Info.ini", "PackManifest.json", *builder.PACK_FILE_NAMES]
    if set(path.name for path in cache.iterdir()) != set(names):
        raise RuntimeError("Completed runtime contains unexpected cache contents")
    return files


if __name__ == "__main__":
    raise SystemExit(main())
