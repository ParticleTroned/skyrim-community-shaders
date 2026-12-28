"""Exercise compiled-input cache contracts against the runtime implementation."""

from __future__ import annotations

import importlib.util
import json
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from itertools import product
from unittest import mock

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / "tools"))
from shader_cache_manifest import compile_task_defines, prepare_fxc_defines, write_manifest
from hlslkit.compile_shaders import parse_shader_configs
from hlslkit.shader_digest import combine_hashes, compute_shader_content_digest, hash_string, to_hex
import yaml
import standalone_shader_cache as standalone
import terrain_shader_cache as terrain
import shader_cache_compile as compiler_adapter
from shader_compile_policy import digest_tag, skips_optimization
from dxbc_fixtures import make_dxbc

spec = importlib.util.spec_from_file_location("cache_builder", REPO / "tools/build-shader-cache.py")
BUILDER = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = BUILDER
spec.loader.exec_module(BUILDER)
RUNTIME_TEST = Path(sys.argv.pop(1)).resolve() if len(sys.argv) > 1 and not sys.argv[1].startswith("-") else None


class ShaderCompileIdentityTests(unittest.TestCase):
    def test_warning_policy_is_limited_to_successful_unoptimized_lighting_pixels(self) -> None:
        log = "helper.hlsli(3,4): warning X4000: potentially uninitialized return\n"
        for source, stage, flags, success, suppressed in (
            ("Lighting.hlsl", "PSHADER", ["/Od"], True, 1),
            ("Lighting.hlsl", "PSHADER", ["/O3"], True, 0),
            ("Lighting.hlsl", "PSHADER", [], True, 0),
            ("Lighting.hlsl", "PSHADER", ["/Od"], False, 0),
            ("Lighting.hlsl", "VSHADER", ["/Od"], True, 0),
            ("Effect.hlsl", "PSHADER", ["/Od"], True, 0),
        ):
            result = dict(file=source, type=stage, entry="main:1", cmd=flags, success=success, log=log)
            with self.subTest(source=source, stage=stage, flags=flags, success=success), \
                 mock.patch.object(compiler_adapter.compiler, "process_single_warning", compiler_adapter.process_single_warning):
                new, all_warnings, errors, count = compiler_adapter.compiler.process_warnings_and_errors([result], {}, [], {})
                self.assertEqual(count, suppressed)
                self.assertEqual(len(new), 1 - suppressed)
                self.assertEqual(len(all_warnings), 1 - suppressed)
                self.assertFalse(errors)
                self.assertEqual(result["log"], log)

    def test_warning_policy_retains_errors_and_unexpected_warnings(self) -> None:
        log = ("helper.hlsli(3,4): warning X4000: potentially uninitialized return\n"
               "helper.hlsli(4,4): warning X3206: implicit truncation\n"
               "helper.hlsli(5,4): error X3000: syntax error\n")
        result = dict(file="Lighting.hlsl", type="PSHADER", entry="main:1", cmd=["/Od"], success=False, log=log)
        with mock.patch.object(compiler_adapter.compiler, "process_single_warning", compiler_adapter.process_single_warning):
            new, _, errors, count = compiler_adapter.compiler.process_warnings_and_errors([result], {}, [], {})
        self.assertEqual({warning["code"] for warning in new}, {"X4000", "X3206"})
        self.assertTrue(errors)
        self.assertEqual(count, 0)
        self.assertFalse(result["success"])
        self.assertEqual(result["log"], log)
        result.update(success=True, log=log.split("helper.hlsli(5,4)")[0])
        with mock.patch.object(compiler_adapter.compiler, "process_single_warning", compiler_adapter.process_single_warning):
            new, _, errors, count = compiler_adapter.compiler.process_warnings_and_errors([result], {}, [], {})
        self.assertEqual({warning["code"] for warning in new}, {"X3206"})
        self.assertFalse(errors)
        self.assertEqual(count, 1)

    def test_lighting_policy_preserves_other_families_and_overrides(self) -> None:
        for source in ("Lighting.hlsl", "Effect.hlsl", "Grass.hlsl", "LightingExtra.hlsl"):
            for stage in ("PSHADER", "VSHADER", "CSHADER"):
                for combination in range(8):
                    debug, partial, avoid = (bool(combination & bit) for bit in (1, 2, 4))
                    expected = source == "Lighting.hlsl" and stage == "PSHADER" and combination == 0
                    self.assertEqual(skips_optimization(source, stage, debug_compile=debug,
                        partial_precision=partial, avoid_flow_control=avoid), expected)
                    state = "VR;ABI=test;" + ";".join(name for name, enabled in (
                        ("D3DCOMPILE_DEBUG", debug), ("D3DCOMPILE_PARTIAL_PRECISION", partial),
                        ("D3DCOMPILE_AVOID_FLOW_CONTROL", avoid)) if enabled)
                    self.assertEqual(digest_tag(source, stage, state), "opt=skip;" if expected else "")
        self.assertEqual(digest_tag("Lighting.hlsl", "PSHADER", "D3DCOMPILE_SKIP_OPTIMIZATION;"), "")

    def test_lighting_compiles_once_with_exact_flags_and_failure_tracking(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "Lighting.hlsl").write_text("mock source", encoding="utf-8")
            defines = ["PSHADER=", "VR=", "VALUE=2"]
            process = mock.Mock()
            process.returncode = 0
            process.poll.return_value = 0
            process.communicate.return_value = ("warning retained", "")
            with mock.patch.object(compiler_adapter.compiler.stop_event, "is_set", return_value=False), \
                 mock.patch.object(compiler_adapter, "_validate_shader_inputs", return_value=None) as validate, \
                 mock.patch.object(compiler_adapter.subprocess, "Popen", return_value=process) as launch, \
                 mock.patch.object(compiler_adapter, "_compile_shader", side_effect=AssertionError("duplicate compile")):
                result = compiler_adapter.compile_shader("fxc", "Lighting.hlsl", "PSHADER", "Lighting:Pixel:A",
                    defines, str(root), str(root), False, False, "3")
                self.assertTrue(result["success"])
                self.assertEqual(result["log"], "warning retained")
                command = launch.call_args.args[0]
                self.assertEqual(result["cmd"], command)
                self.assertTrue({"/Od", "/Ges", "/Vd", "PSHADER= ", "VR= ", "VALUE=2"} <= set(command))
                self.assertFalse({"/O3", "/Zi", "D3DCOMPILE_SKIP_OPTIMIZATION"} & set(command))
                self.assertEqual(command[command.index("/T") + 1], "ps_5_0")
                self.assertEqual(command[command.index("/Fo") + 1], str(root / "Lighting/A.pso"))
                self.assertEqual(validate.call_args.args[3], ["PSHADER", "VR", "VALUE=2"])
                launch.assert_called_once()
                self.assertNotIn(process, compiler_adapter.compiler.running_processes)
                self.assertEqual(defines, ["PSHADER=", "VR=", "VALUE=2"])
                process.returncode = 1
                process.poll.return_value = 1
                process.communicate.return_value = ("", "injected compiler error")
                result = compiler_adapter.compile_shader("fxc", "Lighting.hlsl", "PSHADER", "main:A",
                    defines, str(root), str(root), optimization_level="3")
                self.assertFalse(result["success"])
                self.assertIn("injected compiler error", result["log"])
                process.returncode = -1
                process.poll.side_effect = [None, -1]
                process.communicate.side_effect = [OSError("lost compiler pipe"), ("", "")]
                result = compiler_adapter.compile_shader("fxc", "Lighting.hlsl", "PSHADER", "main:A",
                    defines, str(root), str(root), optimization_level="3")
                self.assertFalse(result["success"])
                process.kill.assert_called_once()
                self.assertNotIn(process, compiler_adapter.compiler.running_processes)

    def test_lighting_adapter_retains_overrides_and_cancellation(self) -> None:
        with mock.patch.object(compiler_adapter, "_compile_shader", return_value="unchanged") as original, \
             mock.patch.object(compiler_adapter, "compile_lighting", side_effect=AssertionError("unexpected policy")):
            for source, stage, defines, options in (
                ("Lighting.hlsl", "PSHADER", ["D3DCOMPILE_DEBUG="], {}),
                ("Lighting.hlsl", "PSHADER", ["D3DCOMPILE_SKIP_OPTIMIZATION="], {}),
                ("Lighting.hlsl", "PSHADER", ["D3DCOMPILE_AVOID_FLOW_CONTROL="], {}),
                ("Lighting.hlsl", "PSHADER", [], {"force_partial_precision": True}),
                ("Lighting.hlsl", "PSHADER", [], {"strip_debug_defines": True}),
                ("Lighting.hlsl", "PSHADER", [], {"optimization_level": "1"}),
            ):
                result = compiler_adapter.compile_shader("fxc", source, stage, "main:A", defines,
                    "output", "shaders", **{"optimization_level": "3", **options})
                self.assertEqual(result, "unchanged")
            self.assertEqual(original.call_count, 6)
        with mock.patch.object(compiler_adapter.compiler.stop_event, "is_set", return_value=True), \
             mock.patch.object(compiler_adapter.subprocess, "Popen", side_effect=AssertionError("cancelled launch")):
            result = compiler_adapter.compile_shader("fxc", "Lighting.hlsl", "PSHADER", "main:A", [],
                "output", "shaders", optimization_level="3")
            self.assertFalse(result["success"])
            self.assertEqual(result["log"], "Compilation aborted.")

    def test_optimized_engine_shaders_use_runtime_flags(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            for source in ("Effect.hlsl", "Utility.hlsl", "Imagespace.hlsl"):
                (root / source).write_text("mock source", encoding="utf-8")
            process = mock.Mock(returncode=0)
            process.poll.return_value = 0
            process.communicate.return_value = ("", "")
            with mock.patch.object(compiler_adapter.compiler.stop_event, "is_set", return_value=False), \
                 mock.patch.object(compiler_adapter, "_validate_shader_inputs", return_value=None), \
                 mock.patch.object(compiler_adapter.subprocess, "Popen", return_value=process) as launch:
                for source, stage, model, extension in (("Effect.hlsl", "PSHADER", "ps_5_0", ".pso"),
                        ("Utility.hlsl", "VSHADER", "vs_5_0", ".vso"),
                        ("Imagespace.hlsl", "CSHADER", "cs_5_0", ".cso")):
                    result = compiler_adapter.compile_shader("fxc", source, stage, "main:A", ["VR="],
                        str(root), str(root), optimization_level="3")
                    self.assertTrue(result["success"])
                    command = launch.call_args.args[0]
                    self.assertTrue({"/O3", "/Ges", "/Vd", "VR= "} <= set(command))
                    self.assertEqual(command[command.index("/T") + 1], model)
                    self.assertEqual(Path(command[command.index("/Fo") + 1]).suffix, extension)

    def test_lighting_policy_invalidates_only_matching_loose_and_pack_records(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            tasks = [("Lighting.hlsl", "PSHADER", "main:A", ["PSHADER=", "VR="]),
                     ("Lighting.hlsl", "VSHADER", "main:B", ["VSHADER=", "VR="]),
                     ("Effect.hlsl", "PSHADER", "main:C", ["PSHADER=", "VR="])]
            for source, stage, entry, _ in tasks:
                (root / source).write_bytes(b"mock source")
                family = root / Path(source).stem
                family.mkdir(exist_ok=True)
                (family / (entry[-1] + (".pso" if stage == "PSHADER" else ".vso"))).write_bytes(b"DXBC")
            manifest = root / "Manifest.json"
            for state in ("ABI=test;", "VR;ABI=test;", "D3DCOMPILE_DEBUG;ABI=test;",
                          "D3DCOMPILE_PARTIAL_PRECISION;ABI=test;", "D3DCOMPILE_AVOID_FLOW_CONTROL;ABI=test;"):
                with mock.patch("shader_cache_manifest.digest_tag", return_value=""):
                    write_manifest(root, root, state, manifest, compile_tasks=tasks)
                previous = json.loads(manifest.read_text())["entries"]
                write_manifest(root, root, state, manifest, compile_tasks=tasks)
                current = json.loads(manifest.read_text())["entries"]
                for name, old in previous.items():
                    changed = name == "Lighting/A.pso" and "D3DCOMPILE" not in state
                    self.assertEqual(old != current[name], changed)
                    old_key = BUILDER.shader_pack_record_identity(name, old, [])
                    new_key = BUILDER.shader_pack_record_identity(name, current[name], [])
                    self.assertEqual(old_key["logicalKey"], new_key["logicalKey"])
                    self.assertEqual(old_key["exactKey"] != new_key["exactKey"], changed)

    def test_geometry_bytecode_requires_its_recorded_stage(self) -> None:
        BUILDER.validate_dxbc(make_dxbc(stage=2), ".gso")
        for stage in (0, 1, 3, 4, 5):
            with self.subTest(stage=stage), self.assertRaises(ValueError):
                BUILDER.validate_dxbc(make_dxbc(stage=stage), ".gso")

    def test_startup_helpers_and_eye_pixel_are_in_inventory(self) -> None:
        features = {"GrassOptimizations": True, "Upscaling": True}
        vr = standalone.release_requests("VR", features)
        sources = {request["source"] for request in vr}
        self.assertTrue({"GrassOptimizations/GrassCullingBatchCS.hlsl", "Upscaling/UpscaleVS.hlsl",
            "Upscaling/UnderwaterMaskUpscalePS.hlsl", "Upscaling/ClearHMDMaskCS.hlsl",
            "Upscaling/FoveatedPeripheryCS.hlsl", "Upscaling/SubmitStageStretchCS.hlsl"} <= sources)
        self.assertTrue(any(request["source"] == "Upscaling/EncodeTexturesCS.hlsl" and
            ("DLSS", "") in request["defines"] and ("DEPTH_OUTPUT", "") in request["defines"] for request in vr))
        with tempfile.TemporaryDirectory() as temporary:
            for runtime in ("SE", "VR"):
                config = BUILDER.filter_profile_defines(BUILDER.configs_for(REPO)[runtime],
                    Path(temporary) / "inputs.yaml", yaml, BUILDER.SHIPPED_CACHE_PROFILE,
                    feature_states={"ReverseZ": False})
                tasks = parse_shader_configs(str(config))
                eye = next(task for task in tasks if task[0] == "Lighting.hlsl" and task[1] == "PSHADER"
                    and task[2] == "Lighting:Pixel:10000001")
                self.assertIn("EYE=", eye[3])
                self.assertIn("VC=", eye[3])
                self.assertNotIn("SKINNED=", eye[3])

    def test_standalone_key_matches_runtime_fixture(self) -> None:
        request = {"source": "test.hlsl", "profile": "ps_5_0", "entry": "main",
                   "defines": [("EXTRA", "1"), ("PSHADER", ""), ("WINPC", ""), ("DX11", "")]}
        digest = to_hex(standalone.compile_digest(request, "test-abi"))
        self.assertEqual(digest, "86afdff32904f1c54f253703a78b0748")
        self.assertEqual(standalone.serialize_defines([("B", None), ("A", "1"), ("B", "")]), "1:A1:11:B0:")
        self.assertNotEqual(standalone.serialize_defines([("A", "0"), ("A", "1")]),
                            standalone.serialize_defines([("A", "1"), ("A", "0")]))
        for changes in ({"entry": "alternate"}, {"profile": "vs_5_0"}, {"source": "other.hlsl"}):
            self.assertNotEqual(digest, to_hex(standalone.compile_digest({**request, **changes}, "test-abi")))
        self.assertNotEqual(digest, to_hex(standalone.compile_digest(request, "VR;test-abi")))

    def test_standalone_inventory_sources_and_runtime_gates(self) -> None:
        roots = BUILDER.shader_source_roots(REPO)
        features = {name: True for name in BUILDER.packaged_feature_directories(REPO)}
        for runtime in ("SE", "VR"):
            tasks = standalone.resolve_tasks(runtime, features, runtime + ";test-abi")
            grass_batch = [task for task in tasks.values() if task["source"] == "GrassOptimizations/GrassCullingBatchCS.hlsl"]
            self.assertEqual(len(grass_batch), 1)
            self.assertIn(("GRASS_SHARED_CULL_VIEW", "1"), grass_batch[0]["defines"])
            self.assertGreater(len(tasks), 30)
            self.assertLessEqual(len(tasks), 4096)
            for task in tasks.values():
                self.assertTrue(any((root / task["source"]).is_file() for root in roots), task["source"])
                if task.get("input_contract"):
                    self.assertEqual(task["defines"], [])
                else:
                    self.assertEqual(any(name == "VR" for name, _ in task["defines"]), runtime == "VR")
        disabled = standalone.release_requests("SE", {})
        self.assertFalse(any(task["source"].startswith("DynamicCubemaps/") for task in disabled))
        self.assertFalse(any(task["source"].startswith("ScreenSpaceGI/") for task in disabled))

    def test_ssgi_cache_covers_runtime_shader_requests(self) -> None:
        source = (REPO / "src/Features/ScreenSpaceGI.cpp").read_text(encoding="utf-8")
        source = source.split("bool ScreenSpaceGI::CompileComputeShaders(", 1)[1].split("const auto compileShader", 1)[0]
        # Read the actual compile descriptors, including defaulted flags, so a
        # runtime pass or macro change cannot silently escape the packaged cache.
        lines = [line for line in source.splitlines() if "{ &" in line and "optionalShaderInfos" not in line]
        defaults = [value == "true" for value in re.findall(r'bool include\w+Defines = (true|false);', source)]
        self.assertEqual(len(defaults), 4, "Update cache coverage for new runtime descriptor flags")
        recipes = []
        for line in lines:
            match = re.search(r'\{\s*&\w+,\s*"([^"]+)",\s*(\{(?:[^{}]|\{[^{}]*\})*\})([^}]*)}', line)
            self.assertIsNotNone(match, line)
            filename, defines, flags = match.groups()
            macros = re.findall(r'"([^"]+)"\s*,\s*"([^"]*)"', defines)
            values = [token.strip() for token in flags.split(",") if token.strip()]
            self.assertTrue(all(value in {"true", "false"} for value in values), line)
            flags = defaults.copy()
            flags[:len(values)] = [value == "true" for value in values]
            recipes.append((filename, macros, flags))
        self.assertTrue(recipes, "No native SSGI shader descriptors were extracted")
        for runtime in ("SE", "VR"):
            inventory = {(task["source"], standalone.serialize_defines(task["defines"]))
                         for task in standalone.release_requests(runtime, {"ScreenSpaceGI": True})}
            runtime_inventory = set()
            for resolution, temporal, adaptive, gi in product((None, "HALF_RES", "QUARTER_RES"), (False, True), (False, True), (False, True)):
                for filename, macros, flags in recipes:
                    if runtime == "SE" and ("FRAMEBUFFER", "") in macros:
                        continue
                    defines = list(macros) + [("COMPUTESHADER", ""), ("WINPC", ""), ("DX11", "")]
                    if runtime == "VR":
                        defines.append(("VR", ""))
                    for enabled, flag, macro in zip((resolution is not None, temporal, gi, adaptive), flags,
                                                   (resolution, "TEMPORAL_DENOISER", "GI", "ADAPTIVE_SAMPLING")):
                        if enabled and flag:
                            defines.append((macro, ""))
                    expected = ("ScreenSpaceGI/" + filename, standalone.serialize_defines(defines))
                    runtime_inventory.add(expected)
                    self.assertIn(expected, inventory, (runtime, resolution, temporal, adaptive, gi))
            # Coverage in both directions also rejects obsolete center-GI and
            # center-stereo recipes, rather than only testing cache misses.
            self.assertEqual({request for request in inventory if request[0].startswith("ScreenSpaceGI/")},
                             runtime_inventory)
            for ao_only, interior in product((False, True), (False, True)):
                macros = [("SSGI", ""), ("COMPUTESHADER", ""), ("WINPC", ""), ("DX11", "")]
                if runtime == "VR":
                    macros += [("VR", ""), ("FRAMEBUFFER", "")]
                if ao_only:
                    macros.append(("SSGI_AO_ONLY", ""))
                if interior:
                    macros.append(("INTERIOR", ""))
                self.assertIn(("DeferredCompositeCS.hlsl", standalone.serialize_defines(macros)), inventory)

    def test_standalone_depth_conventions_have_disjoint_cache_keys(self) -> None:
        for runtime in ("SE", "VR"):
            standard = standalone.resolve_tasks(runtime, {"ReverseZ": True}, "test-abi")
            reversed_tasks = standalone.resolve_tasks(runtime, {"ReverseZ": True}, "test-abi", reverse_z_enabled=True)
            unloaded = standalone.resolve_tasks(runtime, {"ReverseZ": False}, "test-abi")
            self.assertEqual(unloaded, standalone.resolve_tasks(runtime, {"ReverseZ": False}, "test-abi", reverse_z_enabled=True))
            self.assertEqual({key: task for key, task in standard.items() if not task["source"].startswith("ReverseZ/")}, unloaded)
            self.assertTrue(standard.keys().isdisjoint(reversed_tasks))
            self.assertTrue(all(("REVERSE_Z", "1") in task["defines"] for task in reversed_tasks.values()))
            self.assertFalse(any(name == "REVERSE_Z" for task in standard.values() for name, _ in task["defines"]))
            adapters = {task["source"]: task["profile"] for task in reversed_tasks.values() if task["source"].startswith("ReverseZ/")}
            self.assertEqual(adapters, {
                "ReverseZ/OccluderDepthDownscalePS.hlsl": "ps_5_0",
                "ReverseZ/OccluderBoxVS.hlsl": "vs_5_0",
                "ReverseZ/HiddenAreaMeshVS.hlsl": "vs_5_0",
            } if runtime == "VR" else {})

    def test_engine_depth_macros_match_runtime_factories(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            for runtime, name in (("SE", "shader-validation.yaml"), ("VR", "shader-validation-vr.yaml")):
                for enabled in (True, False):
                    profile = BUILDER.SHIPPED_CACHE_PROFILE
                    filtered = BUILDER.filter_profile_defines(
                        REPO / ".github/configs" / name,
                        Path(temporary) / f"{runtime}-{enabled}.yaml", yaml, profile,
                        feature_states={"ReverseZ": True},
                        reverse_z_enabled=enabled,
                    )
                    for source, _, _, defines in parse_shader_configs(str(filtered)):
                        depth = [value for value in defines if value.partition("=")[0] == "REVERSE_Z"]
                        expected = ["REVERSE_Z=1" if source == "Utility.hlsl" else "REVERSE_Z="] if enabled else []
                        self.assertEqual(depth, expected, source)

    def test_standalone_pack_paths_fail_closed(self) -> None:
        path = "Standalone/" + "a" * 32 + ".cso"
        for source in ("../evil.hlsl", "/evil.hlsl", "C:/evil.hlsl", "folder/../evil.hlsl", "folder\\evil.hlsl", "./evil.hlsl"):
            with self.assertRaises(ValueError):
                standalone.validate_pack_inputs({path: {"source": source, "profile": "cs_5_0"}})
        for relative in ("Standalone/1.cso", "Standalone/" + "a" * 32 + ".pso"):
            with self.assertRaises(ValueError):
                standalone.validate_pack_inputs({relative: {"source": "test.hlsl", "profile": "cs_5_0"}})

    def test_standalone_source_compatibility_keeps_pack_scope_restrictions(self) -> None:
        registration = {"identity": "example.source", "owner": "test", "displayVersion": "1",
                        "contractMajor": 1, "currentMinor": 0, "minimumCompatibleMinor": 0,
                        "maximumCompatibleMinor": 0, "resourceFingerprint": ""}
        registration["scopes"] = [{"kind": "shader-source", "value": "DynamicCubemaps/UpdateCubemapCS.hlsl"}]
        relative = "Standalone/" + "a" * 32 + ".cso"
        content = "b" * 32
        self.assertTrue(BUILDER.compatibility_registration_applies(registration, "Standalone", "Shaders/DynamicCubemaps/UpdateCubemapCS.hlsl", set()))
        self.assertFalse(BUILDER.compatibility_registration_applies(registration, "Standalone", "Shaders/DynamicCubemaps/InferCubemapCS.hlsl", set()))
        with self.assertRaisesRegex(SystemExit, "unsupported compatibility scope"):
            BUILDER.shader_pack_record_identity(relative, content, [registration], "DynamicCubemaps/UpdateCubemapCS.hlsl")
        other = BUILDER.shader_pack_record_identity(relative, content, [registration], "DynamicCubemaps/InferCubemapCS.hlsl")
        self.assertNotIn(registration["identity"], other["metadata"])

    def test_standalone_compiler_flags_macros_and_failure(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "helper.hlsl").write_text("float4 main() : SV_Target { return 1; }", encoding="utf-8")
            task = {"source": "helper.hlsl", "profile": "ps_5_0", "entry": "main", "defines": [("EMPTY", ""), ("BARE", None), ("VALUE", "2")]}
            relative = "Standalone/" + "a" * 32 + ".cso"

            def fake_compile(command, **kwargs):
                self.assertEqual(command[:9], ["fake-fxc", "/nologo", "/T", "ps_5_0", "/E", "main", "/O3", "/Ges", "/Vd"])
                self.assertIn("EMPTY= ", command)
                self.assertIn("BARE", command)
                self.assertIn("VALUE=2", command)
                Path(command[command.index("/Fo") + 1]).write_bytes(make_dxbc(stage=0))
                return subprocess.CompletedProcess(command, 0, "", "")

            with mock.patch.object(standalone.subprocess, "run", side_effect=fake_compile):
                standalone.compile_tasks({relative: task}, root, root, "fake-fxc", 1)
            failure = subprocess.CompletedProcess([], 1, "", "compile failed")
            with mock.patch.object(standalone.subprocess, "run", return_value=failure), self.assertRaisesRegex(RuntimeError, "compile failed"):
                standalone.compile_tasks({relative: task}, root, root, "fake-fxc", 1)

    def test_standalone_manifest_and_pack_preserve_sources_and_stages(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = root / "Shaders"
            source.mkdir()
            (source / "helper.hlsl").write_text("float4 main() : SV_Target { return 1; }", encoding="utf-8")
            cache = root / "ShaderCache"
            (cache / "Standalone").mkdir(parents=True)
            tasks = {}
            for profile, stage in (("cs_5_0", 5), ("ps_5_0", 0), ("vs_5_0", 1), ("gs_5_0", 2), ("hs_5_0", 3), ("ds_5_0", 4)):
                request = {"source": "helper.hlsl", "profile": profile, "entry": "main", "defines": [(standalone.STAGES[profile][0], "")]}
                digest = standalone.compile_digest(request, "test-abi")
                relative = f"Standalone/{to_hex(digest)}.cso"
                tasks[relative] = {**request, "compile_digest": digest}
                (cache / relative).write_bytes(make_dxbc(stage=stage))
            manifest_path = cache / "Manifest.json"
            self.assertEqual(write_manifest(cache, source, "test-abi", manifest_path, compile_tasks=[], standalone_tasks=tasks), 6)
            manifest = json.loads(manifest_path.read_text())
            self.assertEqual(len(manifest["standaloneInputs"]), 6)
            BUILDER.build_managed_shader_packs(REPO, cache, "SE", "test")
            packed = json.loads((cache / "PackManifest.json").read_text())
            self.assertEqual(packed["standaloneInputs"], manifest["standaloneInputs"])
            inventory = BUILDER.PackagedCompatibilityInventory(REPO, ["default"], packed["standaloneInputs"])
            stats = {name: BUILDER.validate_shader_pack(cache / name, lane, packed["packSetId"], inspect_record=inventory.inspector(name))
                     for name, lane in BUILDER.PACK_LANES.items()}
            inventory.validate(stats)
            BUILDER.validate_pack_manifest_contract(packed, "SE", stats)
            relative, task = next(iter(tasks.items()))
            identity = BUILDER.shader_pack_record_identity(relative, manifest["entries"][relative], [], task["source"])
            with self.assertRaises(SystemExit):
                BUILDER.PackagedCompatibilityInventory(REPO, ["default"]).identify(identity["logicalKey"], identity["exactKey"], identity["metadata"], None)
            bad = BUILDER.PackagedCompatibilityInventory(REPO, ["default"], packed["standaloneInputs"])
            bad.inspector("Optimized.A.csxpack")(identity["logicalKey"], identity["exactKey"], identity["metadata"], make_dxbc(stage=1))
            with self.assertRaises(SystemExit):
                bad.validate(stats)

    def test_standalone_manifest_requires_every_output(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            task = {"source": "missing.hlsl", "profile": "cs_5_0", "entry": "main", "defines": [], "compile_digest": 0}
            with self.assertRaisesRegex(ValueError, "no output blobs"):
                write_manifest(root, root, "test", root / "Manifest.json", compile_tasks=[], standalone_tasks={"Standalone/" + "0" * 32 + ".cso": task})

    def test_se_release_macros_preserve_requests_with_current_grass_features(self) -> None:
        fixture = json.loads((REPO / "tests/data/shader_cache_se_runtime_trace.json").read_text(encoding="utf-8"))
        distribution = BUILDER.derive_distribution_profile(REPO)
        stages = {"Pixel": "PSHADER", "Vertex": "VSHADER", "Compute": "CSHADER"}
        pattern = re.compile(r"Compiling Data/Shaders/(\S+) (\S+):(Pixel|Vertex|Compute):([0-9A-F]+) to (.*)")
        with tempfile.TemporaryDirectory() as temporary:
            config = BUILDER.filter_profile_defines(
                REPO / ".github/configs/shader-validation.yaml",
                Path(temporary) / "SE.yaml", yaml, BUILDER.SHIPPED_CACHE_PROFILE,
                feature_states={},
                additional_excluded_defines=distribution.excluded_defines,
                add_cross_modlist_variants=True,
            )
            generated = compile_task_defines(parse_shader_configs(str(config)))
            for line in fixture["compileLines"]:
                match = pattern.search(line)
                self.assertIsNotNone(match, line)
                source, family, stage, descriptor, macros = match.groups()
                # Runtime diagnostic bare names are empty D3D macros, not FXC's 1.
                defines = [
                    token if "=" in token else token + "="
                    for token in macros.split()
                    if token not in {"D3DCOMPILE_DEBUG", "D3DCOMPILE_SKIP_OPTIMIZATION"}
                ]
                if source == "RunGrass.hlsl":
                    # This SE trace predates grass features; fresh VR requests cover them.
                    defines.extend(
                        token if "=" in token else token + "="
                        for token in BUILDER.SHIPPED_CACHE_PROFILE.file_defines[source]
                    )
                # The preserved capture predates SnowCover's three shader families.
                if source in {"Lighting.hlsl", "RunGrass.hlsl", "DistantTree.hlsl"}:
                    defines.append("SNOW_COVER=")
                if source == "Lighting.hlsl":
                    defines.append("CS_SKIN=")
                captured_config = {"shaders": [{"file": source, "configs": {stages[stage]: {
                    "entries": [{"entry": f"{family}:{stage}:{descriptor}", "defines": defines}],
                }}}]}
                # Historical Effect requests use material bits now ignored by stage lookup.
                BUILDER.normalize_effect_stage_variants(captured_config, REPO)
                request = captured_config["shaders"][0]["configs"][stages[stage]]["entries"][0]
                captured = compile_task_defines([(source, stages[stage], request["entry"], request["defines"])])
                for key, expected in captured.items():
                    with self.subTest(source=source, stage=stage, descriptor=descriptor):
                        self.assertIn(key, generated)
                        self.assertEqual(generated[key], expected)

    def test_vr_grass_macros_match_completed_runtime_requests(self) -> None:
        fixture = json.loads((REPO / "tests/data/shader_cache_vr_grass_runtime_trace.json").read_text(encoding="utf-8"))
        self.assertTrue(fixture["grassHooksInstalled"])
        self.assertEqual(fixture["failedTasks"], 0)
        self.assertGreater(fixture["completedTasks"], 0)
        pattern = re.compile(r"Compiling Data/Shaders/(\S+) (\S+):(Pixel|Vertex):([0-9A-F]+) to (.*)")
        stages = {"Pixel": "PSHADER", "Vertex": "VSHADER"}
        with tempfile.TemporaryDirectory() as temporary:
            filtered = BUILDER.filter_profile_defines(
                REPO / ".github/configs/shader-validation-vr.yaml",
                Path(temporary) / "VR.yaml", yaml, BUILDER.SHIPPED_CACHE_PROFILE,
                feature_states={"ReverseZ": False},
            )
            generated = compile_task_defines(parse_shader_configs(str(filtered)))
            self.assertEqual(len(fixture["compileLines"]), 8)
            for line in fixture["compileLines"]:
                match = pattern.search(line)
                self.assertIsNotNone(match, line)
                source, family, stage, descriptor, macros = match.groups()
                defines = [
                    token if "=" in token else token + "="
                    for token in macros.split()
                    if token not in {"D3DCOMPILE_DEBUG", "D3DCOMPILE_SKIP_OPTIMIZATION"}
                ]
                # This capture predates the runtime's grass wetness integration.
                defines.append("WETTERNESS=")
                captured = compile_task_defines([(source, stages[stage], f"{family}:{stage}:{descriptor}", defines)])
                for key, expected in captured.items():
                    with self.subTest(stage=stage, descriptor=descriptor):
                        self.assertEqual(generated[key], expected)

    def test_wetterness_is_the_only_staged_wetness_provider(self) -> None:
        distribution = BUILDER.derive_distribution_profile(REPO)
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            for runtime in ("SE", "VR"):
                with self.subTest(runtime=runtime):
                    stage = root / runtime
                    flat = runtime == "SE"
                    BUILDER.stage_merged_shaders(
                        REPO, stage, distribution.excluded_packages if flat else None,
                    )
                    cache = root / f"{runtime}-cache"
                    cache.mkdir()
                    BUILDER.write_info_ini(
                        cache, stage, REPO, "CSX 3.19-VR", runtime,
                        BUILDER.SHIPPED_CACHE_PROFILE, "test-abi",
                        excluded_features=distribution.excluded_short_names if flat else None,
                    )
                    states = BUILDER.read_feature_states(cache)
                    self.assertTrue(states["Wetterness"])
                    self.assertNotIn("WetnessEffects", states)
                    self.assertFalse((stage / "WetnessEffects").exists())
                    shaders = [stage / name for name in ("Lighting.hlsl", "Water.hlsl")]
                    before = [compute_shader_content_digest(path, stage, {}) for path in shaders]
                    self.assertNotIn(None, before)
                    # Both shaders must track the same raindrop implementation.
                    rain = stage / "Wetterness/WetternessLighting.hlsli"
                    self.assertTrue(rain.is_file())
                    with rain.open("a", encoding="utf-8") as file:
                        file.write("// changed rain logic\n")
                    for path, digest in zip(shaders, before):
                        changed = compute_shader_content_digest(path, stage, {})
                        self.assertIsNotNone(changed)
                        self.assertNotEqual(digest, changed)

    def test_shipped_inventories_resolve_unique_macro_tasks(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            for runtime, name in (("SE", "shader-validation.yaml"), ("VR", "shader-validation-vr.yaml")):
                filtered = BUILDER.filter_profile_defines(
                    REPO / ".github/configs" / name,
                    Path(temporary) / f"{runtime}.yaml", yaml,
                    BUILDER.SHIPPED_CACHE_PROFILE,
                    feature_states={"ReverseZ": runtime == "VR"},
                )
                tasks = parse_shader_configs(str(filtered))
                self.assertGreater(len(tasks), 1000)
                self.assertEqual(len(compile_task_defines(tasks)), len(tasks))

    def test_vr_lighting_cache_covers_detail_and_hair_decal_runtime_requests(self) -> None:
        fixture = json.loads((REPO / "tests/data/shader_cache_vr_lighting_runtime_requests.json").read_text(encoding="utf-8"))
        states = {"DetailMaps": True, "Wetterness": True, "SnowCover": True, "LightLimitFix": True,
                  "AdaptiveBrightness": True, "ImageBasedLighting": True, "DynamicCubemaps": True}
        with tempfile.TemporaryDirectory() as temporary:
            filtered = BUILDER.filter_profile_defines(
                BUILDER.configs_for(REPO)["VR"], Path(temporary) / "VR.yaml", yaml,
                BUILDER.SHIPPED_CACHE_PROFILE, feature_states=states,
            )
            generated = compile_task_defines(parse_shader_configs(str(filtered)))
            self.assertEqual(len(fixture["requests"]), 98)
            for request in fixture["requests"]:
                descriptor = request["descriptor"]
                expected = compile_task_defines([(
                    "Lighting.hlsl", "PSHADER", "Lighting:Pixel:" + descriptor,
                    [*fixture["commonDefines"], *request["defines"], "PSHADER=", "VR=", "CS_SKIN="],
                )])
                with self.subTest(descriptor=descriptor):
                    for key, macros in expected.items():
                        self.assertIn(key, generated)
                        self.assertEqual(generated[key], macros)

    def test_category_cache_covers_both_runtime_layouts(self) -> None:
        flags = BUILDER.character_category_flags(REPO)
        self.assertEqual(flags, {
            "Lighting": 1 << 5, "Grass": 1 << 9, "DistantTree": 1 << 9,
            "Sky": 1 << 9, "Effect": 1 << 9,
        })
        with tempfile.TemporaryDirectory() as temporary:
            for runtime, name in (("SE", "shader-validation.yaml"), ("VR", "shader-validation-vr.yaml")):
                filtered = BUILDER.filter_profile_defines(
                    REPO / ".github/configs" / name,
                    Path(temporary) / f"{runtime}.yaml", yaml,
                    BUILDER.SHIPPED_CACHE_PROFILE,
                    feature_states={"ReverseZ": runtime == "VR"},
                )
                tasks = parse_shader_configs(str(filtered))
                canonical = compile_task_defines(tasks)
                pairs = 0
                families = set()
                for source, stage, entry, defines in tasks:
                    names = {value.partition("=")[0] for value in defines}
                    if "CHARACTER_CATEGORY" not in names:
                        continue
                    self.assertEqual(stage, "PSHADER")
                    family, label, descriptor = entry.split(":")
                    if family != "Grass":
                        self.assertIn("DEFERRED", names)
                    flag = flags[family]
                    self.assertTrue(int(descriptor, 16) & flag)
                    base_descriptor = int(descriptor, 16) & ~flag
                    base_key = (Path(source).stem, f"{base_descriptor:X}.pso")
                    self.assertIn(base_key, canonical)
                    base = compile_task_defines([(
                        source, stage, f"{family}:{label}:{base_descriptor:X}",
                        [value for value in defines if value.partition("=")[0] != "CHARACTER_CATEGORY"],
                    )])
                    self.assertEqual(base[base_key], canonical[base_key])
                    families.add(family)
                    pairs += 1
                self.assertEqual(families, set(flags))
                self.assertGreater(pairs, 500)

    def test_category_overlay_is_idempotent_and_retains_captured_entries(self) -> None:
        config = {
            "captured_shader_variants": 2,
            "shaders": [{"file": "Lighting.hlsl", "configs": {
                "PSHADER": {"common_defines": [], "entries": [
                    {"entry": "Lighting:Pixel:1", "defines": ["DEFERRED", "VC"]},
                    {"entry": "Lighting:Pixel:2", "defines": ["VC"]},
                ]},
                "VSHADER": {"common_defines": [], "entries": [
                    {"entry": "Lighting:Vertex:1", "defines": ["DEFERRED"]},
                ]},
            }}],
        }
        self.assertEqual(BUILDER.append_character_category_variants(config, REPO), 1)
        entries = config["shaders"][0]["configs"]["PSHADER"]["entries"]
        self.assertEqual(entries[2], {
            "entry": "Lighting:Pixel:21",
            "defines": ["DEFERRED", "VC", "CHARACTER_CATEGORY"],
        })
        self.assertEqual(BUILDER.append_character_category_variants(config, REPO), 0)
        self.assertEqual(len(entries), 3)
        self.assertEqual(config["captured_shader_variants"], 2)
        self.assertEqual(len(config["shaders"][0]["configs"]["VSHADER"]["entries"]), 1)

    def test_category_overlay_rejects_conflicting_inputs(self) -> None:
        from copy import deepcopy
        config = {"shaders": [{"file": "Lighting.hlsl", "configs": {
            "PSHADER": {"common_defines": [], "entries": [
                {"entry": "Lighting:Pixel:1", "defines": ["DEFERRED"]},
                {"entry": "Lighting:Pixel:21", "defines": ["DEFERRED", "CHARACTER_CATEGORY", "VC"]},
            ]},
        }}]}
        with self.assertRaisesRegex(SystemExit, "conflicting category"):
            BUILDER.append_character_category_variants(deepcopy(config), REPO)
        pair = config["shaders"][0]["configs"]["PSHADER"]["entries"]
        pair[0]["defines"] = ["DEFERRED", "VALUE=1", "VALUE=2"]
        pair[1]["defines"] = ["DEFERRED", "CHARACTER_CATEGORY", "VALUE=2", "VALUE=1"]
        with self.assertRaisesRegex(SystemExit, "conflicting category"):
            BUILDER.append_character_category_variants(deepcopy(config), REPO)
        config["shaders"][0]["configs"]["PSHADER"]["entries"].pop()
        config["shaders"][0]["configs"]["PSHADER"]["entries"][0]["entry"] = "Lighting:Pixel:21"
        with self.assertRaisesRegex(SystemExit, "flag/macros disagree"):
            BUILDER.append_character_category_variants(config, REPO)

    def test_category_flags_fail_closed_on_unknown_runtime_layout(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "src").mkdir()
            (root / "src/ShaderCache.h").write_text(
                "static unsigned GetCharacterCategoryFlag(int type) {\n"
                "case RE::BSShader::Type::Lighting: return ChangedFlag;\n\t\t}",
                encoding="utf-8",
            )
            with self.assertRaisesRegex(SystemExit, "unsupported runtime"):
                BUILDER.character_category_flags(root)

    def test_lighting_inventory_keys_match_runtime_flag_mask(self) -> None:
        flags = {"SPECULAR", "SOFT_LIGHTING", "RIM_LIGHTING", "BACK_LIGHTING"}
        mask = sum(1 << bit for bit in (9, 10, 11, 12))
        unmasked_techniques = {9, 18, 13, 15}
        for name in ("shader-validation.yaml", "shader-validation-vr.yaml"):
            path = REPO / ".github/configs" / name
            config = yaml.safe_load(path.read_text(encoding="utf-8"))
            BUILDER.validate_captured_variant_count(config, path)
            lighting = next(shader for shader in config["shaders"] if shader["file"] == "Lighting.hlsl")
            entries = lighting["configs"]["PSHADER"]["entries"]
            keys = set()
            techniques = set()
            for entry in entries:
                descriptor = int(entry["entry"].rsplit(":", 1)[1], 16)
                self.assertNotIn(descriptor, keys)
                keys.add(descriptor)
                technique = (descriptor >> 24) & 0x3f
                techniques.add(technique)
                if technique not in unmasked_techniques:
                    self.assertEqual(descriptor & mask, 0)
                    self.assertFalse(flags.intersection(entry["defines"]))
            self.assertTrue(unmasked_techniques.issubset(techniques))
            self.assertTrue(techniques - unmasked_techniques)

    def test_water_pixel_keys_share_wading_without_changing_vertices(self) -> None:
        config = {"captured_shader_variants": 3, "shaders": [{"file": "Water.hlsl", "configs": {
            "PSHADER": {"entries": [
                {"entry": "Water:Pixel:1", "defines": ["VC", "SPECULAR"]},
                {"entry": "Water:Pixel:41", "defines": ["VC", "SPECULAR", "WADING"]},
            ]},
            "VSHADER": {"entries": [{"entry": "Water:Vertex:41", "defines": ["WADING"]}]},
        }}]}
        BUILDER.normalize_water_pixel_variants(config)
        stages = config["shaders"][0]["configs"]
        self.assertEqual(stages["PSHADER"]["entries"], [
            {"entry": "Water:Pixel:1", "defines": ["VC", "SPECULAR"]},
        ])
        self.assertEqual(stages["VSHADER"]["entries"], [
            {"entry": "Water:Vertex:41", "defines": ["WADING"]},
        ])
        self.assertEqual(config["captured_shader_variants"], 3)
        stages["PSHADER"]["entries"] = [
            {"entry": "Water:Pixel:1", "defines": ["MODE=1", "MODE=2"]},
            {"entry": "Water:Pixel:41", "defines": ["MODE=2", "MODE=1", "WADING"]},
        ]
        with self.assertRaisesRegex(SystemExit, "conflicting water pixel"):
            BUILDER.normalize_water_pixel_variants(config)

    def test_normalized_inventory_retains_capture_count_and_fails_closed(self) -> None:
        from copy import deepcopy
        config = {
            "captured_shader_variants": 3,
            "normalized_shader_variants": 2,
            "shaders": [{"file": "Lighting.hlsl", "configs": {"PSHADER": {
                "entries": [{"entry": "Lighting:Pixel:0"}, {"entry": "Lighting:Pixel:1"}],
            }}}],
        }
        before = deepcopy(config)
        BUILDER.validate_captured_variant_count(config, Path("normalized.yaml"))
        self.assertEqual(config, before)
        for invalid in (None, True, 0, -1, 4, "2", 2.5, 1):
            with self.subTest(normalized=invalid):
                candidate = dict(config, normalized_shader_variants=invalid)
                with self.assertRaises(SystemExit):
                    BUILDER.validate_captured_variant_count(candidate, Path("invalid.yaml"))
        for missing in ("captured_shader_variants", "normalized_shader_variants"):
            candidate = dict(config)
            del candidate[missing]
            with self.assertRaises(SystemExit):
                BUILDER.validate_captured_variant_count(candidate, Path("incomplete.yaml"))

    def test_macro_encoding_preserves_boundaries_and_fxc_defaults(self) -> None:
        def encoded(defines):
            return compile_task_defines([("Test.hlsl", "PSHADER", "main:1", defines)])[("Test", "1.pso")]
        self.assertNotEqual(encoded(["A=1 B=2"]), encoded(["A=1", "B=2"]))
        self.assertNotEqual(encoded(["A"]), encoded(["A="]))
        self.assertEqual(encoded(["A"]), encoded(["A=1"]))
        self.assertEqual(encoded(["A=", "A="]), encoded(["A="]))
        self.assertNotEqual(encoded(["A=1", "A=2"]), encoded(["A=2", "A=1"]))

    def test_incomplete_outputs_and_replace_failure_preserve_manifest(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "Grass").mkdir()
            (root / "Grass/7.pso").write_bytes(b"DXBC")
            (root / "Grass.hlsl").write_text("float4 main() : SV_Target { return 0; }")
            manifest = root / "Manifest.json"
            manifest.write_text("previous manifest")
            tasks = [("Grass.hlsl", "PSHADER", "main:7", ["PSHADER="])]
            missing_task = ("Grass.hlsl", "PSHADER", "main:8", ["PSHADER="])
            with self.assertRaisesRegex(ValueError, "no output blobs"):
                write_manifest(root, root, "", manifest, compile_tasks=[*tasks, missing_task])
            self.assertEqual(manifest.read_text(), "previous manifest")
            with mock.patch("pathlib.Path.replace", side_effect=OSError("injected replace failure")):
                with self.assertRaisesRegex(OSError, "injected replace"):
                    write_manifest(root, root, "", manifest, compile_tasks=tasks)
            self.assertEqual(manifest.read_text(), "previous manifest")
            self.assertEqual({path.name for path in root.iterdir()}, {"Grass", "Grass.hlsl", "Manifest.json"})

    @unittest.skipUnless(RUNTIME_TEST, "pass shader_compile_identity_test.exe for compiler parity")
    def test_lighting_helpers_validate_with_runtime_and_optimized_flags(self) -> None:
        # These material paths exercise early-return helpers under Lighting's /Od policy.
        descriptors = {"13000001", "13000019", "4000001", "6000001", "C000019", "41000011"}
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            stage = root / "Shaders"
            BUILDER.stage_merged_shaders(REPO, stage)
            filtered = BUILDER.filter_profile_defines(
                BUILDER.configs_for(REPO)["VR"], root / "VR.yaml", yaml,
                BUILDER.SHIPPED_CACHE_PROFILE, feature_states={"DetailMaps": True},
            )
            tasks = [task for task in parse_shader_configs(str(filtered))
                     if task[0] == "Lighting.hlsl" and task[1] == "PSHADER"
                     and task[2].rsplit(":", 1)[-1] in descriptors]
            self.assertEqual({task[2].rsplit(":", 1)[-1] for task in tasks}, descriptors)
            fxc = BUILDER.locate_fxc(None)
            for vr, reverse_z in product((False, True), repeat=2):
                output = root / f"output-{vr}-{reverse_z}"
                output.mkdir()
                for source, kind, entry, defines in tasks:
                    macros = [define for define in defines if vr or define.partition("=")[0] != "VR"]
                    if reverse_z:
                        macros.append("REVERSE_Z=")
                    with self.subTest(vr=vr, reverse_z=reverse_z, entry=entry):
                        result = compiler_adapter.compile_shader(
                            fxc, source, kind, entry, macros, str(output), str(stage), optimization_level="3")
                        self.assertTrue(result["success"], result["log"])
                        self.assertIn("/Od", result["cmd"])
                        with mock.patch.object(compiler_adapter.compiler, "process_single_warning", compiler_adapter.process_single_warning):
                            new, _, errors, _ = compiler_adapter.compiler.process_warnings_and_errors([result], {}, ["X1519"], {})
                        self.assertFalse(new, result["log"])
                        self.assertFalse(errors, result["log"])
                        with mock.patch.object(compiler_adapter.compiler, "validate_shader_inputs", compiler_adapter.validate_shader_inputs):
                            optimized = compiler_adapter.compile_shader(
                                fxc, source, kind, entry, macros, str(output), str(stage),
                                optimization_level="3", strip_debug_defines=True)
                        self.assertTrue(optimized["success"], optimized["log"])
                        self.assertIn("/O3", optimized["cmd"])
                        self.assertNotIn("/Od", optimized["cmd"])
                        new, _, errors, _ = compiler_adapter.compiler.process_warnings_and_errors([optimized], {}, ["X1519"], {})
                        self.assertFalse(new, optimized["log"])
                        self.assertFalse(errors, optimized["log"])

    @unittest.skipUnless(RUNTIME_TEST, "pass shader_compile_identity_test.exe for compiler parity")
    def test_fxc_empty_macros_match_runtime_bytecode(self) -> None:
        for family in ("Test", "Lighting"):
            with tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                config = {"shaders": [{"file": family + ".hlsl", "configs": {"PSHADER": {
                    "common_defines": [["PSHADER", "A"]], "entries": [{"entry": "main:1", "defines": []}]
                }}}]}
                prepare_fxc_defines(config)
                config_path = root / "config.yaml"
                config_path.write_text(yaml.safe_dump(config), encoding="utf-8")
                tasks = parse_shader_configs(str(config_path))
                self.assertIn("A=", tasks[0][3])
                source = root / (family + ".hlsl")
                source.write_text("float4 main() : SV_Target { return A + 1; }", encoding="utf-8")
                blob = root / family / "1.pso"
                blob.parent.mkdir()
                command = [
                    sys.executable, str(REPO / "tools/shader_cache_compile.py"),
                    "--fxc", BUILDER.locate_fxc(None), "--config", str(config_path),
                    "--shader-dir", str(root), "--output-dir", str(root),
                    "--optimization-level", "3", "--jobs", "1",
                ]
                compiled = subprocess.run(command, capture_output=True, text=True)
                self.assertEqual(compiled.returncode, 0, compiled.stdout + compiled.stderr)
                manifest = root / "Manifest.json"
                write_manifest(root, root, "", manifest, compile_tasks=tasks)
                legacy = root / "Legacy.json"
                legacy.write_text('{"schemaVersion":1,"entries":{}}')
                fixture = root / "fixture.json"
                fixture.write_text(json.dumps({"global": "", "manifest": str(manifest), "legacyManifest": str(legacy), "entries": [{"source": str(source), "path": family + "/1.pso", "defines": tasks[0][3], "bytecode": str(blob)}]}), encoding="utf-8")
                subprocess.run([str(RUNTIME_TEST), str(fixture)], check=True)

    def test_unknown_duplicate_and_invalid_tasks_fail_closed(self) -> None:
        task = ("Grass.hlsl", "PSHADER", "main:7", ["PSHADER"])
        with self.assertRaisesRegex(ValueError, "duplicate"):
            compile_task_defines([task, task])
        for stage, descriptor in (("INVALID", "7"), ("PSHADER", "../7")):
            with self.assertRaisesRegex(ValueError, "invalid"):
                compile_task_defines([("Grass.hlsl", stage, descriptor, [])])
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "Grass").mkdir()
            (root / "Grass/7.pso").write_bytes(b"DXBC")
            manifest = root / "Manifest.json"
            with self.assertRaisesRegex(ValueError, "no matching macro task"):
                write_manifest(root, root, "", manifest, compile_tasks=[])
            self.assertFalse(manifest.exists())
            with self.assertRaisesRegex(ValueError, "cannot verify"):
                write_manifest(root, root, "", manifest, compile_tasks=[task])
            self.assertFalse(manifest.exists())

    def test_macro_only_change_invalidates_loose_and_managed_entries(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "Grass").mkdir()
            (root / "Grass/7.pso").write_bytes(b"DXBC")
            source = "float4 main() : SV_Target { return 0; }"
            (root / "Grass.hlsl").write_text(source, encoding="utf-8")
            manifest = root / "Manifest.json"
            entries = []
            for defines in (["PSHADER"], ["PSHADER", "RENDER_DEPTH"], ["RENDER_DEPTH", "PSHADER", "PSHADER"]):
                write_manifest(root, root, "ABI=test;", manifest, compile_tasks=[("Grass.hlsl", "PSHADER", "main:7", defines)])
                entries.append(json.loads(manifest.read_text())["entries"]["Grass/7.pso"])
            self.assertNotEqual(entries[0], entries[1])
            self.assertEqual(entries[1], entries[2])
            self.assertNotEqual(entries[0], to_hex(combine_hashes(hash_string(source), hash_string("ABI=test;"))))
            original = BUILDER.shader_pack_record_identity("Grass/7.pso", entries[0], [])
            updated = BUILDER.shader_pack_record_identity("Grass/7.pso", entries[1], [])
            self.assertEqual(original["logicalKey"], updated["logicalKey"])
            self.assertNotEqual(original["exactKey"], updated["exactKey"])
            self.assertNotEqual(original["metadata"], updated["metadata"])

    @unittest.skipUnless(RUNTIME_TEST, "pass shader_compile_identity_test.exe for cross-language verification")
    def test_runtime_manifest_parity_for_stages_runtimes_and_imagespace(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            for runtime in ("SE", "VR"):
                cache = root / runtime
                cache.mkdir()
                source = root / "Shaders"
                source.mkdir(exist_ok=True)
                tasks = [
                    ("Lighting.hlsl", "PSHADER", "main:A", ["PSHADER", "CS_SKIN"]),
                    ("Lighting.hlsl", "VSHADER", "main:B", ["VSHADER", "CS_SKIN"]),
                    ("Grass.hlsl", "PSHADER", "main:7", ["PSHADER", "DO_ALPHA_TEST"]),
                    ("Grass.hlsl", "VSHADER", "main:8", ["VSHADER", "RENDER_DEPTH"]),
                    ("Water.hlsl", "PSHADER", "main:1", ["PSHADER", "UNIFIED_WATER"]),
                    ("Utility.hlsl", "PSHADER", "main:2", ["PSHADER", "SHADOWFILTER=4", "SHADOWSPLITCOUNT=3", "FLAG1", "FLAG=1", "DUP=2", "DUP=1", "DUP=2"]),
                    ("ISReflectionsRayTracing.hlsl", "CSHADER", "main:A", ["CSHADER", "RAY_COUNT=3", "EMPTY=", "TEXT=café : B=2"]),
                ]
                remap = {"ReflectionsRayTracing": "ISReflectionsRayTracing"}
                fixture_entries = []
                for name, stage, entry, defines in tasks:
                    if runtime == "VR":
                        defines.append("VR")
                    defines[:] = [value if "=" in value else value + "=" for value in defines]
                    path = source / name
                    path.write_bytes(b"float4 main() : SV_Target { return 0; }\r\n")
                    family = "ReflectionsRayTracing" if name.startswith("IS") else path.stem
                    extension = {"PSHADER": ".pso", "VSHADER": ".vso", "CSHADER": ".cso"}[stage]
                    relative = f"{family}/{entry.rsplit(':', 1)[-1]}{extension}"
                    blob = cache / relative
                    blob.parent.mkdir(exist_ok=True)
                    blob.write_bytes(b"DXBC")
                    fixture_entries.append({"source": str(path), "path": relative, "defines": defines})
                global_state = ("VR;" if runtime == "VR" else "") + "ShaderCacheABI=test;"
                manifest = cache / "Manifest.json"
                self.assertEqual(write_manifest(cache, source, global_state, manifest, lambda name: remap.get(name, name), compile_tasks=tasks), len(tasks))
                legacy = cache / "Legacy.json"
                old = json.loads(manifest.read_text())
                old["schemaVersion"] = 1
                legacy.write_text(json.dumps(old), encoding="utf-8")
                fixture = cache / "fixture.json"
                fixture.write_text(json.dumps({"global": global_state, "manifest": str(manifest), "legacyManifest": str(legacy), "entries": fixture_entries}), encoding="utf-8")
                subprocess.run([str(RUNTIME_TEST), str(fixture)], check=True)


class TerrainReleaseTests(unittest.TestCase):
    @staticmethod
    def record(profile="hs_5_0", runtime="VR", reverse=False):
        defines = [[standalone.STAGES[profile][0], ""], ["WINPC", ""], ["DX11", ""],
                   ["RENDER_DEPTH", ""], ["CUSTOM", "first"], ["CUSTOM", "second"]]
        if runtime == "VR":
            defines.append(["VR", ""])
        if reverse:
            defines.append(["REVERSE_Z", "1"])
        return {"shader": "TerrainUtility.hlsl", "profile": profile,
                "entryPoint": terrain.STAGES[profile], "flags": standalone.RELEASE_FLAGS, "defines": defines}

    def test_exports_merge_without_mutation_and_keep_runtime_and_depth_identity(self):
        records = [self.record(profile, runtime, reverse)
                   for profile, runtime, reverse in product(terrain.STAGES, ("SE", "VR"), (False, True))]
        manifest = {"version": 1, "permutations": records}
        with tempfile.TemporaryDirectory() as temporary:
            paths = [Path(temporary) / f"export-{index}.json" for index in range(2)]
            original = json.dumps(manifest).encode()
            for path in paths:
                path.write_bytes(original)
            loaded = terrain.load_manifests(paths)
            self.assertEqual(len(loaded), len(records))
            features = {"TerrainTessellation": True, "ReverseZ": True}
            for runtime in ("SE", "VR"):
                keys = []
                for reverse in (False, True):
                    tasks = standalone.resolve_tasks(runtime, features, "test-abi", reverse_z_enabled=reverse,
                                                     additional_requests=terrain.release_requests(
                                                         loaded, runtime, features, reverse_z_enabled=reverse))
                    tasks = {key: value for key, value in tasks.items() if value["source"].startswith("TerrainTessellation/")}
                    self.assertEqual(len(tasks), 3)
                    keys.append(set(tasks))
                    for request in tasks.values():
                        self.assertEqual(request["entry"], terrain.STAGES[request["profile"]])
                        self.assertEqual(request["flags"], standalone.RELEASE_FLAGS)
                        self.assertEqual([value for name, value in request["defines"] if name == "CUSTOM"], ["first", "second"])
                        self.assertEqual(any(name == "VR" for name, _ in request["defines"]), runtime == "VR")
                        self.assertEqual([value for name, value in request["defines"] if name == "REVERSE_Z"], ["1"] if reverse else [])
                        self.assertTrue(all(key.endswith(".cso") for key in tasks))
                self.assertTrue(keys[0].isdisjoint(keys[1]))
            self.assertEqual(terrain.release_requests(loaded, "VR", {}, reverse_z_enabled=False), [])
            self.assertEqual(loaded, records)
            self.assertTrue(all(path.read_bytes() == original for path in paths))

    def test_invalid_export_fields_flags_macros_and_bounds_fail_closed(self):
        for change in (
            {"shader": "../TerrainUtility.hlsl"}, {"shader": []}, {"profile": "cs_5_0"},
            {"profile": []}, {"entryPoint": "main"}, {"flags": True}, {"flags": 1},
            {"flags": standalone.RELEASE_FLAGS | 512}, {"extra": 1}, {"defines": []},
            {"defines": [["HULLSHADER", "\0"]]}, {"defines": [["X", ""]] * 257},
            {"defines": [["X", "a" * 4097]]}, {"defines": [["../X", ""]]},
        ):
            with self.subTest(change=change), self.assertRaises(ValueError):
                terrain.parse_manifest({"version": 1, "permutations": [{**self.record(), **change}]})
        for extra in ([["DOMAINSHADER", ""]], [["D3DCOMPILE_DEBUG", ""]], [["REVERSE_Z", "0"]],
                      [["VR", "1"]], [["X", "a" * 4096]] * 17):
            record = self.record()
            record["defines"].extend(extra)
            with self.subTest(extra=extra[:1]), self.assertRaises(ValueError):
                terrain.parse_manifest({"version": 1, "permutations": [record]})
        for manifest in ({"version": True, "permutations": [self.record()]},
                         {"version": 1, "permutations": []},
                         {"version": 1, "permutations": [self.record()] * 257}):
            with self.assertRaises(ValueError):
                terrain.parse_manifest(manifest)
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "large.json"
            path.write_bytes(b" " * (terrain.MAX_BYTES + 1))
            with self.assertRaisesRegex(ValueError, "1 MiB"):
                terrain.load_manifests([path])
            with self.assertRaisesRegex(ValueError, "Too many"):
                terrain.load_manifests([path] * 65)

    def test_hull_domain_compiler_commands_and_checkpoints_use_recorded_stage(self):
        from release_worker import checkpoint_helpers
        from shader_bytecode import validate_dxbc
        for profile, stage, extension in (("hs_5_0", 3, ".hso"), ("ds_5_0", 4, ".dso")):
            for flags in (standalone.RELEASE_FLAGS, standalone.EXACT_INPUT_FLAGS):
                with self.subTest(profile=profile, flags=flags), tempfile.TemporaryDirectory() as temporary:
                    root = Path(temporary)
                    shader_root, cache = root / "Shaders", root / "cache"
                    (shader_root / "TerrainTessellation").mkdir(parents=True)
                    cache.mkdir()
                    record = self.record(profile)
                    record["flags"] = flags
                    request = terrain.release_requests([record], "VR", {"TerrainTessellation": True}, reverse_z_enabled=False)[0]
                    (shader_root / request["source"]).write_text("mock compiler input")
                    key = f"Standalone/{to_hex(standalone.compile_digest(request, 'test-abi'))}.cso"

                    def compile_mock(command, **kwargs):
                        self.assertEqual(command[command.index("/T") + 1], profile)
                        self.assertEqual(command[command.index("/E") + 1], terrain.STAGES[profile])
                        self.assertEqual("/Vd" in command, bool(flags & 2))
                        self.assertIn("/Ges", command)
                        self.assertIn("/O3", command)
                        self.assertIn(standalone.STAGES[profile][0] + "= ", command)
                        Path(command[command.index("/Fo") + 1]).write_bytes(make_dxbc(stage=stage))
                        return subprocess.CompletedProcess(command, 0, "", "")

                    with mock.patch.object(standalone.subprocess, "run", side_effect=compile_mock) as compiler:
                        for _ in range(2):
                            checkpoint_helpers(standalone.compile_tasks, {key: request}, shader_root, cache,
                                               str(Path(standalone.__file__)), 1, root / "state", Path(standalone.__file__))
                        self.assertEqual(compiler.call_count, 1)
                    validate_dxbc((cache / key).read_bytes(), extension)
                    with self.assertRaisesRegex(ValueError, "stage does not match"):
                        validate_dxbc((cache / key).read_bytes(), ".dso" if stage == 3 else ".hso")

    def test_manifest_fingerprint_binds_the_parsed_bytes_and_rejects_duplicate_fields(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "terrain.json"
            record = self.record()
            original = json.dumps({"version": 1, "permutations": [record]}).encode()
            path.write_bytes(original)
            expected = terrain.manifest_fingerprints([path])
            self.assertEqual(terrain.load_manifests([path], expected_fingerprints=expected), [record])
            record["defines"].append(["CHANGED", ""])
            changed = json.dumps({"version": 1, "permutations": [record]}).encode()
            with mock.patch.object(terrain, "read_manifest", return_value=changed), \
                    self.assertRaisesRegex(ValueError, "changed before parsing"):
                terrain.load_manifests([path], expected_fingerprints=expected)
            self.assertEqual(path.read_bytes(), original)
            path.write_bytes(original.replace(b'"version": 1', b'"version": 0, "version": 1'))
            with self.assertRaisesRegex(ValueError, "Duplicate terrain manifest field"):
                terrain.load_manifests([path])
            path.write_bytes(b" " * (terrain.MAX_BYTES + 1))
            with self.assertRaisesRegex(ValueError, "1 MiB"):
                terrain.manifest_fingerprints([path])

    def test_deduplication_uses_runtime_macro_identity_without_reordering_duplicates(self):
        record = self.record()
        reordered = {**record, "defines": sorted(record["defines"], key=lambda pair: pair[0])}
        changed = {**record, "defines": list(reversed(reordered["defines"]))}
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "terrain.json"
            path.write_text(json.dumps({"version": 1, "permutations": [record, reordered, changed]}))
            self.assertEqual(terrain.load_manifests([path]), [record, changed])

    def test_combined_depth_limits_and_source_failures_precede_engine_compilation(self):
        features = {"TerrainTessellation": True, "ReverseZ": True}
        records = [self.record(profile) for profile in terrain.STAGES]
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source = root / "TerrainTessellation/TerrainUtility.hlsl"
            source.parent.mkdir()
            source.write_text("mock compiler input")
            with mock.patch.object(standalone, "release_requests", return_value=[]), \
                    mock.patch.object(BUILDER, "write_info_ini", return_value=1), \
                    mock.patch.object(BUILDER, "read_feature_states", return_value=features), \
                    mock.patch.object(BUILDER, "filter_profile_defines", return_value=root / "config.yaml"), \
                    mock.patch.object(BUILDER, "shader_cache_global_state", return_value="test-abi"), \
                    mock.patch("hlslkit.compile_shaders.parse_shader_configs", return_value=[]), \
                    mock.patch.object(BUILDER.subprocess, "run", side_effect=AssertionError("Compiler invoked")) as compiler:
                selected = BUILDER.prepare_standalone_tasks("VR", features, "test-abi", root, [], records,
                                                            False, root / "cache", "fxc", (True,))
                self.assertEqual(len(selected), 3)
                with mock.patch.object(standalone, "MAX_TASKS", 4), self.assertRaisesRegex(ValueError, "pack inventory"):
                    BUILDER.compile_runtime_depth(REPO, root, root, "VR", root / "config.yaml", "test",
                                                  1, "fxc", ("compiler",), None, None, BUILDER.SHIPPED_CACHE_PROFILE,
                                                  "abi", terrain_permutations=records, additional_depth_modes=(True,))
                source.unlink()
                with self.assertRaisesRegex(ValueError, "missing or escaped"):
                    BUILDER.compile_runtime_depth(REPO, root, root, "VR", root / "config.yaml", "test",
                                                  1, "fxc", ("compiler",), None, None, BUILDER.SHIPPED_CACHE_PROFILE,
                                                  "abi", terrain_permutations=records)
                compiler.assert_not_called()

    def test_whole_workload_is_validated_before_any_helper_is_dispatched(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "helper.hlsl").write_text("mock compiler input")
            task = {"source": "helper.hlsl", "profile": "hs_5_0", "entry": "TerrainHS", "defines": []}
            for bad in ({**task, "flags": 1}, {**task, "profile": "hs_4_0"},
                        {**task, "source": "../missing.hlsl"},
                        {**task, "defines": [("X", "a" * 4096)] * 9}):
                with self.subTest(bad=bad.keys()), \
                        mock.patch.object(standalone.subprocess, "run", side_effect=AssertionError("Compiler invoked")) as compiler, \
                        self.assertRaises(ValueError):
                    standalone.compile_tasks({"Standalone/1.cso": task, "Standalone/2.cso": bad}, root, root, "fxc", 1)
                compiler.assert_not_called()
                self.assertFalse((root / "Standalone").exists())
            with self.assertRaisesRegex(ValueError, "escaped standalone output"):
                standalone.prepare_commands({"../escape.cso": task}, root, root, "fxc")

    def test_hull_domain_reject_wrong_shader_models(self):
        import struct
        from shader_bytecode import validate_dxbc
        for stage, extension in ((3, ".hso"), (4, ".dso")):
            for version in (0x40, 0x41, 0x51, 0x60):
                data = bytearray(make_dxbc(stage=stage))
                offset, = struct.unpack_from("<I", data, 32)
                struct.pack_into("<I", data, offset + 8, stage << 16 | version)
                with self.subTest(stage=stage, version=version), self.assertRaisesRegex(ValueError, "shader model"):
                    validate_dxbc(data, extension)


if __name__ == "__main__":
    unittest.main()
