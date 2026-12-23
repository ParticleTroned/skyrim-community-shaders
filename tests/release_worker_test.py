"""Exercise interruption recovery and fail-closed bytecode checkpoint reuse."""

import inspect
import json
import os
import shutil
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import time
import unittest
from unittest.mock import patch
from types import SimpleNamespace

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from shader_compile_checkpoints import Checkpoints, atomic_json
from release_worker import checkpoint_helpers
from release_worker import verify_compiler_pin
from release_worker import (build_selection, runtime_build_options, validate_selected_cache,
                            prepare_shader_stage, prepare_runtime_publication, assert_inputs_unchanged, production_core_abi,
                            captured_build_options, captured_runtime_options)
from release_worker_support import (cache_selection, validate_config, checked_path, file_inventory,
                                    worker_ownership, retain_interrupted, exclusive_owner)
from release_worker_package import completed_package, finish_package, package_inputs, package_runtime_options
from build_provenance import sha256_file
import shader_cache_depth_variants_test as depth_fixtures


def bytecode(stage=0):
    return b"DXBC" + bytes(16) + struct.pack("<III", 1, 52, 1) + struct.pack("<I", 36) + b"SHDR" + struct.pack("<III", 8, (stage << 16) | 0x50, 2)


class CompilerPolicyCheckpointTests(unittest.TestCase):
    def test_compiler_checkpoints_preserve_policy_and_completion(self):
        import release_worker as worker
        from hlslkit import compile_shaders as native
        from unittest.mock import Mock
        import yaml

        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            workspace = root / "workspace"
            shaders, output = workspace / "shaders", workspace / "cache"
            shaders.mkdir(parents=True)
            output.mkdir()
            (shaders / "Lighting.hlsl").write_text("mock source")
            config_path = workspace / "inputs.yaml"
            config_path.write_text(yaml.safe_dump({"shaders": [{"file": "Lighting.hlsl", "configs": {
                "PSHADER": {"common_defines": ["PSHADER=", "VR="],
                            "entries": [{"entry": "main:A", "defines": []}]}}}]}))
            fxc = root / "fxc.exe"
            fxc.write_bytes(b"mock executable, never run")
            config = {"repository": str(ROOT), "workspace": str(workspace), "state": str(root / "state"),
                      "jobs": 1, "fxc": str(fxc)}
            arguments = SimpleNamespace(shader_dir=str(shaders), output_dir=str(output), config=str(config_path),
                                        extra_includes=None, jobs=1, fxc=str(fxc))
            calls = []
            diagnostic = "helper.hlsli(3,4): warning X4000: potentially uninitialized return\n"

            def launch(command, **kwargs):
                calls.append(command)
                Path(command[command.index("/Fo") + 1]).write_bytes(bytecode())
                process = Mock(returncode=0)
                process.poll.return_value = 0
                process.communicate.return_value = (diagnostic, "")
                return process

            def main():
                result = native.compile_shader(str(fxc), "Lighting.hlsl", "PSHADER", "main:A",
                    ["PSHADER=", "VR="], str(output), str(shaders), optimization_level="3")
                self.assertTrue(result["success"])
                self.assertEqual(result["log"], diagnostic)
                self.assertIn("/Od", result["cmd"])
                new, _, errors, count = native.process_warnings_and_errors([result], {}, [], {})
                self.assertEqual(count, int("warning " in diagnostic))
                self.assertFalse(new)
                self.assertFalse(errors)
                return 0

            def run(policy, compile_main=main):
                def digest(path):
                    return policy if path.name == "shader_compile_policy.py" else sha256_file(path)

                def resolve_during_parent_creation(path):
                    resolved = checked_path(path)
                    if sys.platform == "win32" and path.suffix == ".pso" and not path.parent.exists():
                        # ERROR_PATH_NOT_FOUND becoming ERROR_FILE_NOT_FOUND retains the prefix.
                        return Path("\\\\?\\" + str(resolved))
                    return resolved

                with patch.object(worker, "validate_config", return_value=config), \
                     patch.object(worker, "checked_path", side_effect=resolve_during_parent_creation), \
                     patch.object(worker, "canonical_modules", return_value=SimpleNamespace(cache_blob_paths=lambda _: [])), \
                     patch.object(native, "parse_arguments", return_value=arguments), \
                     patch.object(native, "compile_shader", native.compile_shader), \
                     patch.object(native, "process_single_warning", native.process_single_warning), \
                     patch.object(native, "validate_shader_inputs", return_value=None), \
                     patch.object(native.stop_event, "is_set", return_value=False), \
                     patch.object(native, "main", side_effect=compile_main), \
                     patch("build_provenance.sha256_file", side_effect=digest), \
                     patch("subprocess.Popen", side_effect=launch):
                    self.assertEqual(worker.compile_mode(config), 0)

            run("original-policy")
            self.assertEqual(len(calls), 1)
            self.assertIn("/Od", calls[0])
            run("original-policy")
            self.assertEqual(len(calls), 1)
            store = Checkpoints(root / "state/objects")
            record_path = next(store.root.glob("*.json"))
            record = json.loads(record_path.read_bytes())
            self.assertIn("/Od", record.pop("command"))
            atomic_json(record_path, record)
            run("original-policy")
            self.assertEqual(len(calls), 2)
            run("original-policy")
            self.assertEqual(len(calls), 2)
            record = json.loads(record_path.read_bytes())
            record.pop("command")
            diagnostic = "compilation object save succeeded\n"
            record["diagnostics"] = diagnostic
            atomic_json(record_path, record)

            def legacy_warning_free():
                result = native.compile_shader(str(fxc), "Lighting.hlsl", "PSHADER", "main:A",
                    ["PSHADER=", "VR="], str(output), str(shaders), optimization_level="3")
                self.assertTrue(result["success"])
                self.assertEqual(result["log"], diagnostic)
                return 0

            run("original-policy", legacy_warning_free)
            self.assertEqual(len(calls), 2)
            run("changed-policy")
            self.assertEqual(len(calls), 3)
            self.assertFalse(native.running_processes)
            with self.assertRaisesRegex(RuntimeError, "completed only 0/1 tasks"):
                run("changed-policy", lambda: 0)


class CheckpointTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.root = Path(self.temporary.name)
        self.store = Checkpoints(self.root / "state")
        self.source = self.root / "first.pso"
        self.source.write_bytes(bytecode())
        self.inputs = {"source": "abc", "macros": "def", "compiler": "ghi"}

    def tearDown(self):
        self.temporary.cleanup()

    def test_restarts_restore_completed_bytes_into_another_variant(self):
        self.store.save(self.inputs, self.source, ".pso", diagnostics="retained warning")
        restarted = Checkpoints(self.root / "state")
        destination = self.root / "another-variant" / "same.pso"
        record = restarted.restore(self.inputs, destination, ".pso")
        self.assertEqual(destination.read_bytes(), bytecode())
        self.assertEqual(record["diagnostics"], "retained warning")

    def test_changed_inputs_never_reuse_a_checkpoint(self):
        self.store.save(self.inputs, self.source, ".pso")
        for field in self.inputs:
            changed = {**self.inputs, field: "different"}
            self.assertIsNone(self.store.restore(changed, self.root / "out.pso", ".pso"))

    def test_checkpoint_commands_round_trip_and_reject_malformed_context(self):
        command = ["fxc.exe", "/Od", "/T", "ps_5_0"]
        self.store.save(self.inputs, self.source, ".pso", command=command)
        restored = self.store.restore(self.inputs, self.root / "out.pso", ".pso")
        self.assertEqual(restored["command"], command)
        record_path, _ = self.store.paths(self.inputs)
        for invalid in ("/Od", [None], ["bad\0argument"], ["x" * 32768]):
            with self.subTest(command=invalid):
                atomic_json(record_path, {**restored, "command": invalid})
                self.assertIsNone(self.store.restore(self.inputs, self.root / "out.pso", ".pso"))
                with self.assertRaises(ValueError):
                    self.store.save(self.inputs, self.source, ".pso", command=invalid)

    def test_corruption_and_truncation_force_recompilation(self):
        self.store.save(self.inputs, self.source, ".pso")
        record, blob = self.store.paths(self.inputs)
        for damaged in (b"", bytecode()[:-1], b"different"):
            blob.write_bytes(damaged)
            self.assertIsNone(self.store.restore(self.inputs, self.root / "out.pso", ".pso"))
        record.write_text("{interrupted")
        self.assertIsNone(self.store.restore(self.inputs, self.root / "out.pso", ".pso"))

    def test_missing_record_never_blesses_an_orphaned_object(self):
        self.store.save(self.inputs, self.source, ".pso")
        record, _ = self.store.paths(self.inputs)
        record.unlink()
        self.assertIsNone(self.store.restore(self.inputs, self.root / "out.pso", ".pso"))

    def test_stage_mismatch_is_rejected(self):
        with self.assertRaises(ValueError):
            self.store.save(self.inputs, self.source, ".vso")

    def test_legacy_adopted_output_is_rejected_despite_valid_bytecode(self):
        self.store.save(self.inputs, self.source, ".pso")
        record, _ = self.store.paths(self.inputs)
        metadata = json.loads(record.read_bytes())
        metadata["origin"] = "verified-interrupted-output"
        atomic_json(record, metadata)
        target = self.root / "out.pso"
        self.assertIsNone(self.store.restore(self.inputs, target, ".pso"))
        self.assertFalse(target.exists())

    def test_partial_target_is_replaced_from_verified_object(self):
        self.store.save(self.inputs, self.source, ".pso")
        target = self.root / "out.pso"
        target.write_bytes(b"DXBC")
        self.assertIsNotNone(self.store.restore(self.inputs, target, ".pso"))
        self.assertEqual(target.read_bytes(), bytecode())

    def test_atomic_status_update_is_readable(self):
        status = self.root / "status.json"
        atomic_json(status, {"phase": "SE"})
        atomic_json(status, {"phase": "VR"})
        self.assertEqual(json.loads(status.read_bytes()), {"phase": "VR"})

    def test_helper_checkpoint_reuses_identical_inputs_across_variant_names(self):
        shader_root = self.root / "Shaders"
        shader_root.mkdir()
        (shader_root / "Test.hlsl").write_text("shader source")
        compiler = self.root / "fxc.exe"
        compiler.write_bytes(b"test compiler identity")
        implementation = self.root / "implementation.py"
        implementation.write_text("implementation identity")
        cache = self.root / "helpers"
        cache.mkdir()
        calls = []

        def compile_one(tasks, stage, destination, fxc, jobs):
            calls.append(tasks)
            for relative in tasks:
                path = destination / relative
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(bytecode())

        request = {"source": "Test.hlsl", "profile": "ps_5_0", "entry": "main",
                   "defines": [("MODE", "1")], "compile_digest": 1}
        checkpoint_helpers(compile_one, {"Standalone/a.cso": request}, shader_root, cache,
                           str(compiler), 1, self.root / "helper-state", implementation)
        checkpoint_helpers(compile_one, {"Standalone/b.cso": {**request, "compile_digest": 2}}, shader_root, cache,
                           str(compiler), 1, self.root / "helper-state", implementation)
        self.assertEqual(len(calls), 1)
        self.assertEqual((cache / "Standalone/b.cso").read_bytes(), bytecode())
        checkpoint_helpers(compile_one, {"Standalone/c.cso": {**request, "defines": [("MODE", "2")]}}, shader_root, cache,
                           str(compiler), 1, self.root / "helper-state", implementation)
        self.assertEqual(len(calls), 2)

    def test_helpers_share_one_canonical_pool_and_replay_diagnostics(self):
        import standalone_shader_cache as helpers
        from concurrent.futures import ThreadPoolExecutor
        from contextlib import redirect_stdout
        from io import StringIO
        shader_root = self.root / "Shaders"
        shader_root.mkdir()
        (shader_root / "Test.hlsl").write_text("shader source")
        cache = self.root / "helpers"
        cache.mkdir()
        compiler = self.root / "fxc.exe"
        compiler.write_bytes(b"compiler")
        tasks = {f"Standalone/{index}.cso": {"source": "Test.hlsl", "profile": "ps_5_0", "entry": "main",
                                          "defines": [("MODE", str(index))]} for index in range(3)}

        def compile_shader(command, **kwargs):
            Path(command[command.index('/Fo') + 1]).write_bytes(bytecode())
            return SimpleNamespace(returncode=0, stdout="warning: retained helper diagnostic", stderr="")

        with patch.object(helpers.subprocess, "run", side_effect=compile_shader) as compiler_call, \
                patch.object(helpers, "ThreadPoolExecutor", wraps=ThreadPoolExecutor) as pools:
            for attempt in range(2):
                output = StringIO()
                with redirect_stdout(output):
                    checkpoint_helpers(helpers.compile_tasks, tasks, shader_root, cache, str(compiler), 2,
                                       self.root / "state", Path(helpers.__file__))
                self.assertEqual(output.getvalue().count("retained helper diagnostic"), 3)
                self.assertEqual(compiler_call.call_count, 3)
                self.assertEqual(pools.call_count, attempt + 1)

        for invalid in ({}, {str(index): tasks['Standalone/0.cso'] for index in range(4097)}):
            with self.assertRaises(ValueError):
                checkpoint_helpers(helpers.compile_tasks, invalid, shader_root, cache, str(compiler), 2,
                                   self.root / "state", Path(helpers.__file__))

    @unittest.skipUnless(sys.platform == "win32", "Windows ownership contract")
    def test_duplicate_owner_is_refused(self):
        with exclusive_owner(self.root / "owner.lock"):
            with self.assertRaises(OSError):
                with exclusive_owner(self.root / "owner.lock"):
                    self.fail("Second owner entered")

    @unittest.skipUnless(sys.platform == "win32", "Windows process job contract")
    def test_worker_death_terminates_only_its_child(self):
        import psutil
        child_file = self.root / "child.json"
        code = (
            "from release_worker import own_process_job; import subprocess,sys,time,json; "
            "job=own_process_job(); child=subprocess.Popen([sys.executable,'-c','import time; time.sleep(60)']); "
            f"open({str(child_file)!r},'w').write(json.dumps({{'pid':child.pid}})); time.sleep(60)"
        )
        owner = subprocess.Popen([sys.executable, "-c", code], cwd=ROOT / "tools")
        child = None
        try:
            deadline = time.monotonic() + 10
            while not child_file.exists() and time.monotonic() < deadline:
                if owner.poll() is not None:
                    self.fail("Job owner exited before starting its child")
                time.sleep(0.05)
            self.assertTrue(child_file.exists())
            child = psutil.Process(json.loads(child_file.read_text())["pid"])
            owner.kill()
            owner.wait(timeout=5)
            child.wait(timeout=5)
            self.assertFalse(child.is_running())
        finally:
            if owner.poll() is None:
                owner.kill()
                owner.wait(timeout=5)
            if child is not None and child.is_running():
                child.kill()


class WorkerBoundaryTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.root = Path(self.temporary.name)
        for name in ("source", "core"):
            (self.root / name).mkdir()
        compiler = self.root / "fxc.exe"
        compiler.write_bytes(b"compiler")
        self.config = {"repository": str(self.root / "source"), "taskRoot": str(self.root),
                       "core": str(self.root / "core"), "workspace": str(self.root / "workspace"),
                       "state": str(self.root / "state"), "output": str(self.root / "output"),
                       "fxc": str(compiler), "jobs": 2, "sourceCommit": "a" * 40,
                       "pluginVersion": "CSX 1.2.3-VR"}

    def tearDown(self):
        self.temporary.cleanup()

    def test_invalid_bounds_and_unknown_mutations_do_not_create_state(self):
        validate_config(self.config)
        for change in ({"jobs": True}, {"jobs": 0}, {"jobs": 65}, {"jobs": "2"},
                       {"workspace": self.config["core"]}, {"output": self.config["state"]},
                       {"state": str(self.root.parent)}, {"finishRelease": True},
                       {"sourceCommit": "bad"}, {"taskName": "unrelated-task"}):
            with self.subTest(change=change), self.assertRaises(ValueError):
                validate_config({**self.config, **change})
        self.assertFalse((self.root / "state").exists())
        with self.assertRaises(ValueError):
            validate_config({**self.config, "workspace": "relative/workspace"})

    def test_terrain_inputs_are_read_only_and_fingerprinted(self):
        import release_worker as worker
        manifest = self.root / "terrain.json"
        manifest.write_text('{"version":1,"permutations":[]}')
        configured = validate_config({**self.config, "terrainPrewarm": [str(manifest)]})
        self.assertEqual(configured["terrainPrewarm"], [str(manifest.resolve())])
        for paths in ([], str(manifest), ["relative.json"], [str(manifest)] * 2,
                      [str(manifest)] * 65, [str(self.root / "missing.json")]):
            with self.subTest(paths=paths), self.assertRaises(ValueError):
                validate_config({**self.config, "terrainPrewarm": paths})
        output = Path(self.config["output"])
        output.mkdir()
        mutable = output / "terrain.json"
        mutable.write_bytes(manifest.read_bytes())
        with self.assertRaises(ValueError):
            validate_config({**self.config, "terrainPrewarm": [str(mutable)]})
        with patch.object(worker, "source_inventory", return_value={}), \
             patch.object(worker, "file_inventory", return_value={}):
            identity = worker.immutable_inputs(configured)
            manifest.write_text('{"version":1,"permutations":[{}]}')
            with self.assertRaisesRegex(ValueError, "inputs changed"):
                worker.assert_inputs_unchanged(configured, identity)

    def test_selection_rejects_malformed_values_before_creating_state(self):
        for change in ({"runtimes": []}, {"runtimes": "VR"}, {"runtimes": ["VR", "VR"]},
                       {"runtimes": ["../VR"]}, {"runtimes": [False]},
                       {"depthModes": []}, {"depthModes": "on"}, {"depthModes": ["on", "on"]},
                       {"depthModes": [True]}, {"depthModes": ["automatic"]},
                       {"includeHorizonFix": True}, {"includeHorizonFix": False},
                       {"includeHorizonFix": 1}, {"includeHorizonFix": "false"}, {"cacheProfile": None},
                       {"taskName": None}, {"taskName": []}):
            with self.subTest(change=change), self.assertRaises(ValueError):
                validate_config({**self.config, **change})
        self.assertFalse((self.root / "state").exists())

    def test_captured_inventory_rejects_mutable_paths_and_changed_inputs(self):
        import release_worker as worker
        manifest = self.root / "captured.json"
        inventory = json.loads((ROOT / "config/shader-cache-captures/VR.json").read_bytes())
        inventory["engine"] = inventory["engine"][:1]
        inventory["standalone"] = []
        manifest.write_text(json.dumps(inventory))
        config = validate_config({**self.config, "runtimes": ["VR"], "captureManifest": str(manifest)})
        for value in (None, [], "relative.json", str(self.root / "missing.json")):
            with self.subTest(value=value), self.assertRaises(ValueError):
                validate_config({**self.config, "captureManifest": value})
        output = Path(self.config["output"])
        output.mkdir()
        mutable = output / "captured.json"
        mutable.write_bytes(manifest.read_bytes())
        with self.assertRaises(ValueError):
            validate_config({**self.config, "captureManifest": str(mutable)})
        with patch.object(worker, "source_inventory", return_value={}), \
                patch.object(worker, "file_inventory", return_value={}):
            identity = worker.immutable_inputs(config)
            options = captured_build_options(config, depth_fixtures.BUILDER, identity["captureManifest"])
            self.assertEqual(options["captured_inputs"], inventory)
            manifest.write_text(json.dumps({**inventory, "standalone": [{}]}))
            with self.assertRaisesRegex(ValueError, "inputs changed"):
                worker.assert_inputs_unchanged(config, identity)
            with self.assertRaisesRegex(ValueError, "changed before parsing"):
                captured_build_options(config, depth_fixtures.BUILDER, identity["captureManifest"])

    def test_combined_captured_inventories_bind_each_runtime_and_reject_changes(self):
        import release_worker as worker
        manifests = {}
        inventories = {}
        for runtime in ("SE", "VR"):
            inventory = json.loads((ROOT / f"config/shader-cache-captures/{runtime}.json").read_bytes())
            inventory["engine"] = inventory["engine"][:1]
            inventory["standalone"] = []
            path = self.root / f"{runtime}.json"
            path.write_text(json.dumps(inventory))
            manifests[runtime] = str(path)
            inventories[runtime] = inventory
        config = validate_config({**self.config, "captureManifests": manifests})
        with patch.object(worker, "source_inventory", return_value={}), \
                patch.object(worker, "file_inventory", return_value={}):
            identity = worker.immutable_inputs(config)
            options = captured_runtime_options(config, depth_fixtures.BUILDER, identity)
            self.assertEqual({runtime: value["captured_inputs"] for runtime, value in options.items()}, inventories)
            Path(manifests["SE"]).write_text(json.dumps(inventories["SE"]) + "\n")
            with self.assertRaisesRegex(ValueError, "inputs changed"):
                worker.assert_inputs_unchanged(config, identity)
            with self.assertRaisesRegex(ValueError, "changed before parsing"):
                captured_runtime_options(config, depth_fixtures.BUILDER, identity)
        with self.assertRaisesRegex(ValueError, "differs from its selected runtime"):
            captured_runtime_options({**config, "captureManifests": {"SE": manifests["VR"]}}, depth_fixtures.BUILDER)
        legacy = captured_runtime_options({**self.config, "captureManifest": manifests["VR"]}, depth_fixtures.BUILDER)
        self.assertEqual(legacy, {"VR": {"captured_inputs": inventories["VR"]}})

    def test_combined_captured_inventories_reject_invalid_ownership_and_selection(self):
        manifest = self.root / "captured.json"
        manifest.write_text("{}")
        for mapping in ({}, [], {"unknown": str(manifest)}, {"VR": "relative"},
                        {"SE": str(manifest), "VR": str(manifest)}, {"VR": self.config["output"]}):
            with self.subTest(mapping=mapping), self.assertRaises(ValueError):
                validate_config({**self.config, "captureManifests": mapping})
        with self.assertRaisesRegex(ValueError, "not both"):
            validate_config({**self.config, "captureManifest": str(manifest),
                             "captureManifests": {"VR": str(manifest)}})
        with self.assertRaisesRegex(ValueError, "built runtimes"):
            validate_config({**self.config, "runtimes": ["SE"], "captureManifests": {"VR": str(manifest)}})
        output = Path(self.config["output"])
        output.mkdir()
        mutable = output / "captured.json"
        mutable.write_text("{}")
        with self.assertRaisesRegex(ValueError, "outside worker output"):
            validate_config({**self.config, "captureManifests": {"VR": str(mutable)}})
        self.assertFalse(Path(self.config["state"]).exists())

    def test_captured_inventory_validates_runtime_parser_and_read_stability(self):
        manifest = self.root / "captured.json"
        inventory = json.loads((ROOT / "config/shader-cache-captures/VR.json").read_bytes())
        inventory["engine"] = inventory["engine"][:1]
        inventory["standalone"] = []
        manifest.write_text(json.dumps(inventory))
        config = {**self.config, "captureManifest": str(manifest), "runtimes": ["VR"]}
        with self.assertRaisesRegex(ValueError, "runtime is not selected"):
            captured_build_options({**config, "runtimes": ["SE"]}, depth_fixtures.BUILDER)
        with self.assertRaisesRegex(ValueError, "does not support"):
            captured_build_options(config, SimpleNamespace())
        parser = depth_fixtures.BUILDER.captured_shader_cache
        original = parser.load_manifest

        def changed_during_parse(path):
            result = original(path)
            manifest.write_text(json.dumps(inventory) + "\n")
            return result

        with patch.object(parser, "load_manifest", side_effect=changed_during_parse):
            with self.assertRaisesRegex(ValueError, "changed during parsing"):
                captured_build_options(config, depth_fixtures.BUILDER)
        manifest.write_text('{"version":1}')
        with self.assertRaisesRegex(ValueError, "Invalid captured"):
            captured_build_options(config, depth_fixtures.BUILDER)

    def test_distinct_workspaces_cannot_share_a_task_archive_owner(self):
        first = validate_config(self.config)
        second = validate_config({**self.config, **{name: str(self.root / (name + "-second"))
                                                  for name in ("state", "workspace", "output")}})
        with worker_ownership(first), self.assertRaises(OSError):
            with worker_ownership(second):
                self.fail("Two workers entered one archive destination")
        with worker_ownership(second):
            pass

    def test_archive_cannot_replace_an_input_or_directory(self):
        archive_name = "CSX_AIO-1.2.3-Production.7z"
        target = self.root / archive_name
        package = {"version": "csx1.2.3", "sevenZip": self.config["fxc"],
                   "pwsh": self.config["fxc"], "archiveName": archive_name}
        target.mkdir()
        with self.assertRaises(ValueError):
            validate_config({**self.config, "package": package})
        target.rmdir()
        target.write_bytes(b"protected compiler")
        with self.assertRaises(ValueError):
            validate_config({**self.config, "fxc": str(target), "package": package})
        self.assertEqual(target.read_bytes(), b"protected compiler")

    def test_partial_shader_copy_is_retained_and_rebuilt_from_snapshot(self):
        snapshot = self.root / "snapshot"
        snapshot.mkdir()
        (snapshot / "shader.hlsl").write_bytes(b"complete shader")
        stage = Path(self.config["workspace"]) / "staged-shaders-VR"
        stage.mkdir(parents=True)
        (stage / "shader.hlsl").write_bytes(b"partial")
        (stage / "unexpected.txt").write_bytes(b"retained")
        state = Path(self.config["state"])
        prepare_shader_stage(snapshot, stage, state, Path(self.config["workspace"]), depth_fixtures.BUILDER)
        self.assertEqual(file_inventory(stage), file_inventory(snapshot))
        retained = next((state / "displaced").iterdir())
        self.assertEqual((retained / "shader.hlsl").read_bytes(), b"partial")
        self.assertEqual((retained / "unexpected.txt").read_bytes(), b"retained")
        with patch.object(depth_fixtures.BUILDER.shutil, "copytree", side_effect=AssertionError("Unchanged stage recopied")):
            prepare_shader_stage(snapshot, stage, state, Path(self.config["workspace"]), depth_fixtures.BUILDER)
        with self.assertRaises(ValueError):
            retain_interrupted(snapshot, state, Path(self.config["workspace"]))

    def test_interrupted_publication_retries_without_losing_previous_output(self):
        builder = depth_fixtures.BUILDER
        output, state = Path(self.config["output"]), Path(self.config["state"])
        candidate = self.root / "candidate"
        depth_fixtures.DepthVariantTests.loose(candidate / 'ShaderCache', False)
        for interruption in (".VR.publishing", ".VR.previous"):
            with self.subTest(interruption=interruption):
                staging = output / interruption
                staging.mkdir(parents=True)
                (staging / "partial").write_bytes(b"interrupted data")
                published = output / "VR"
                published.mkdir(exist_ok=True)
                shutil.copytree(candidate, published, dirs_exist_ok=True)
                prepare_runtime_publication(output, "VR", state, builder)
                builder.publish_runtime_cache(candidate, output, "VR")
                self.assertEqual(file_inventory(published), file_inventory(candidate))
                saved = list((state / "displaced").glob(interruption + "-*"))
                self.assertEqual((saved[0] / "partial").read_bytes(), b"interrupted data")
        self.assertEqual(len(list((state / "displaced").glob("VR-*"))), 2)

    def test_changed_worker_and_compiler_inputs_block_publication(self):
        identity = {name: {"digest": "original"} for name in
                    ("source", "core", "worker", "compiler", "compilerPackage", "packages")}
        for name in identity:
            with self.subTest(name=name), patch("release_worker.immutable_inputs", return_value={**identity, name: {}}):
                with self.assertRaisesRegex(ValueError, "inputs changed"):
                    assert_inputs_unchanged(self.config, identity)

    def test_production_core_rejects_diagnostics_and_mismatched_binary(self):
        import build_provenance as provenance
        plugins = Path(self.config["core"]) / "SKSE/Plugins"
        plugins.mkdir(parents=True)
        dll = plugins / "CommunityShaders.dll"
        dll.write_bytes(b"production binary")
        abi = provenance.sha256_bytes(provenance.canonical_bytes({}))
        identity = {"shaderCache": {"contract": {}, "abiId": abi},
                    "source": {"commit": self.config["sourceCommit"], "dirty": False},
                    "build": {"configuration": "Release", "pluginVersion": self.config["pluginVersion"],
                              "options": {"TRACY_SUPPORT": "OFF", "DEVBENCH_BRIDGE": "OFF", "NVPERF_SUPPORT": "OFF",
                                          "CSX_GPU_CRASH_LOGGING": "OFF", "ENABLE_SKYRIM_SE": "ON",
                                          "ENABLE_SKYRIM_AE": "ON", "ENABLE_SKYRIM_VR": "ON"}}}

        def save():
            atomic_json(plugins / "CSX.BuildManifest.json", {
                "schema": provenance.SCHEMA, "schemaVersion": provenance.SCHEMA_VERSION,
                "identity": identity, "buildId": provenance.sha256_bytes(provenance.canonical_bytes(identity)),
                "artifact": {"sha256": sha256_file(dll), "sizeBytes": dll.stat().st_size}})

        save()
        self.assertEqual(production_core_abi(self.config), abi)
        for flag in ("TRACY_SUPPORT", "DEVBENCH_BRIDGE", "NVPERF_SUPPORT", "CSX_GPU_CRASH_LOGGING"):
            with self.subTest(flag=flag):
                identity["build"]["options"][flag] = "ON"
                save()
                with self.assertRaisesRegex(ValueError, "production core"):
                    production_core_abi(self.config)
                identity["build"]["options"][flag] = "OFF"
        for dirty in (True, None, 0, ""):
            identity["source"]["dirty"] = dirty
            save()
            with self.assertRaisesRegex(ValueError, "production core"):
                production_core_abi(self.config)
        identity["source"]["dirty"] = False
        save()
        dll.write_bytes(b"different binary")
        with self.assertRaisesRegex(RuntimeError, "producer manifest"):
            production_core_abi(self.config)

    def test_package_identity_includes_selection_and_only_selected_caches(self):
        source = Path(self.config["repository"])
        (source / "tools").mkdir()
        (source / "tools/build-fomod-package.py").write_text("installer")
        archiver = self.root / "7z.exe"
        archiver.write_bytes(b"archiver")
        config = {**self.config, "runtimes": ["VR"], "depthModes": ["off", "on"],
                  "package": {"sevenZip": str(archiver)}}
        inputs = package_inputs(config)
        self.assertEqual(set(inputs["caches"]), {"VR"})
        for change in ({"runtimes": ["SE"]}, {"depthModes": ["off"]},
                       {"cacheProfile": "patka"}):
            with self.subTest(change=change):
                self.assertNotEqual(package_inputs({**config, **change}), inputs)

    def test_descriptive_archive_names_remain_versioned_and_contained(self):
        package = {"version": "csx1.2.3", "sevenZip": self.config["fxc"],
                   "pwsh": self.config["fxc"], "archiveName": "CSX_AIO-1.2.3-VR-BothReverseZ.7z"}
        self.assertEqual(validate_config({**self.config, "package": package})["package"], package)
        for name in ("../aio.7z", "C:/aio.7z", "CSX_AIO-1.2.4-VR.7z", "CSX_AIO-1.2.3-VR.zip",
                     "CSX_AIO-1.2.3-../escape.7z", "CSX_AIO-1.2.3-VR:stream.7z", None,
                     "CSX_AIO-1.2.3-" + "x" * 182 + ".7z"):
            with self.subTest(name=name), self.assertRaises(ValueError):
                validate_config({**self.config, "package": {**package, "archiveName": name}})

    def test_preserved_cache_inputs_reject_writable_paths_and_built_runtimes(self):
        preserved = self.root / "preserved-vr"
        preserved.mkdir()
        package = {"version": "csx1.2.3", "sevenZip": self.config["fxc"],
                   "pwsh": self.config["fxc"], "archiveName": "CSX_AIO-1.2.3-Combined.7z",
                   "additionalCaches": {"VR": str(preserved)}}
        config = {**self.config, "runtimes": ["SE"], "package": package}
        self.assertEqual(validate_config(config)["package"]["additionalCaches"], {"VR": str(preserved.resolve())})
        for additional in ({}, [], {"SE": str(preserved)}, {"unknown": str(preserved)},
                           {"VR": "relative"}, {"VR": str(self.root / "missing")},
                           {"VR": self.config["output"]}, {"VR": str(self.root)}):
            with self.subTest(additional=additional), self.assertRaises(ValueError):
                validate_config({**config, "package": {**package, "additionalCaches": additional}})
        self.assertFalse(Path(config["state"]).exists())

    def test_package_identity_binds_preserved_cache_bytes(self):
        source = Path(self.config["repository"])
        (source / "tools").mkdir()
        (source / "tools/build-fomod-package.py").write_text("installer")
        preserved = self.root / "preserved-vr"
        preserved.mkdir()
        blob = preserved / "pack"
        blob.write_bytes(b"VR cache")
        config = {**self.config, "runtimes": ["SE"], "depthModes": ["off", "on"],
                  "package": {"sevenZip": self.config["fxc"], "additionalCaches": {"VR": str(preserved)}}}
        inputs = package_inputs(config)
        self.assertEqual(set(inputs["caches"]), {"SE", "VR"})
        self.assertEqual(inputs["selection"]["runtimes"], ["SE", "VR"])
        blob.write_bytes(b"changed VR cache")
        self.assertNotEqual(package_inputs(config), inputs)
        self.assertFalse((self.root / "state").exists())

    def test_compiler_revision_must_match_the_frozen_requirements(self):
        source = self.root / "source"
        (source / "tools").mkdir()
        (source / "tools/shader-cache-requirements.txt").write_text("git+https://example.test/hlslkit.git@" + "a" * 40 + "\n")
        for revision in ("a" * 40, "b" * 40, None):
            distribution = SimpleNamespace(read_text=lambda _: json.dumps({"vcs_info": {"commit_id": revision}}))
            with patch("release_worker.importlib.metadata.distribution", return_value=distribution):
                if revision == "a" * 40:
                    verify_compiler_pin(source)
                else:
                    with self.assertRaises(ValueError):
                        verify_compiler_pin(source)

    def test_worker_bundle_keeps_its_own_helpers_with_separate_frozen_source(self):
        bundle = self.root / "worker"
        bundle.mkdir()
        for name in ("release_worker.py", "release_worker_support.py", "release_worker_package.py",
                     "shader_compile_checkpoints.py", "build_provenance.py", "shader_bytecode.py"):
            shutil.copyfile(ROOT / "tools" / name, bundle / name)
        script = (
            "import sys; from pathlib import Path; "
            f"sys.path.insert(0, {str(bundle)!r}); import release_worker; "
            f"release_worker.canonical_modules({{'repository': {str(ROOT)!r}}}); "
            "import release_worker_package, shader_compile_checkpoints; "
            f"assert all(Path(module.__file__).parent == Path({str(bundle)!r}) "
            "for module in (release_worker_package, shader_compile_checkpoints))"
        )
        result = subprocess.run([sys.executable, "-B", "-c", script], capture_output=True, text=True, timeout=15)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_linked_ancestor_is_rejected_without_writing_the_target(self):
        external = self.root / "outside"
        external.mkdir()
        link = self.root / "link"
        if sys.platform == "win32":
            subprocess.run(["cmd", "/c", "mklink", "/J", str(link), str(external)], check=True, capture_output=True)
        else:
            link.symlink_to(external, target_is_directory=True)
        try:
            with self.assertRaises(ValueError):
                checked_path(link / "new-state" / "objects")
            self.assertEqual(list(external.iterdir()), [])
        finally:
            if sys.platform == "win32":
                os.rmdir(link)
            else:
                link.unlink()

    def test_inventory_detects_binary_changes_and_ignores_python_cache(self):
        tree = self.root / "source"
        (tree / "blob").write_bytes(b"a\r\nb")
        original = file_inventory(tree)
        (tree / "blob").write_bytes(b"a\nb")
        self.assertNotEqual(file_inventory(tree), original)
        (tree / "__pycache__").mkdir()
        (tree / "__pycache__/unused.pyc").write_bytes(b"ignored")
        self.assertEqual(set(file_inventory(tree)), {"blob"})

    def test_stale_archive_cannot_reuse_receipt_for_changed_inputs(self):
        archive = self.root / "aio.7z"
        archive.write_bytes(b"old archive")
        marker = self.root / "package.json"
        inputs = {"core": "old", "VR": "old", "SE": "old", "settings": {"version": "old"}}
        atomic_json(marker, {"inputs": inputs, "size": archive.stat().st_size, "sha256": sha256_file(archive)})
        self.assertTrue(completed_package(marker, archive, inputs))
        for key in inputs:
            self.assertFalse(completed_package(marker, archive, {**inputs, key: "changed"}))
        archive.write_bytes(b"new archive")
        self.assertFalse(completed_package(marker, archive, inputs))
        marker.write_bytes(b"{partial")
        self.assertFalse(completed_package(marker, archive, inputs))

    def test_package_is_extracted_compared_and_reused_after_restart(self):
        config = self.config
        source = Path(config["repository"])
        (source / "tools").mkdir()
        (source / "tools/build-fomod-package.py").write_text("canonical")
        (Path(config["core"]) / "dll").write_bytes(b"production")
        for runtime in ("SE", "VR"):
            cache = Path(config["output"]) / runtime / "ShaderCache"
            cache.mkdir(parents=True)
            (cache / "pack").write_bytes(runtime.encode())
        state = Path(config["state"])
        state.mkdir()
        archiver = self.root / "7z.exe"
        archiver.write_bytes(b"archiver")
        config["package"] = {"version": "csx1.2.3", "archiveName": "CSX_AIO-1.2.3-Production-ShaderCache-FOMOD.7z",
                             "sevenZip": str(archiver), "pwsh": "pwsh"}
        stages = []
        validations = []
        corrupt_extraction = [False]

        def stage(core, se, vr, destination, version, *, include_vr=True, **kwargs):
            shutil.copytree(core, destination / "Core")
            if se is not None:
                shutil.copytree(se, destination / "ShaderCache-SE-AE")
            if vr is not None:
                shutil.copytree(vr, destination / "ShaderCache-VR")
            (destination / "fomod").mkdir()
            (destination / "fomod/info.xml").write_text(version)
            stages.append(destination)

        def run(arguments, **kwargs):
            if arguments[1] == "a":
                Path(arguments[6]).write_bytes(b"archive")
            elif "xf" in arguments:
                shutil.copytree(stages[-1], kwargs["cwd"], dirs_exist_ok=True)
                if corrupt_extraction[0]:
                    (Path(kwargs["cwd"]) / "Core/dll").write_bytes(b"wrong extraction")
            return SimpleNamespace(returncode=0)

        def validate(output, version, include_se_ae=True, include_vr=True):
            validations.append((output, version, include_se_ae, include_vr))

        fomod = SimpleNamespace(stage_package=stage, validate_staged_package=validate,
                                selected_cache_variants=depth_fixtures.FOMOD.selected_cache_variants,
                                RUNTIME_SE_AE=depth_fixtures.FOMOD.RUNTIME_SE_AE)
        with patch("release_worker_package.subprocess.run", side_effect=run):
            archive = finish_package(config, fomod)
            self.assertTrue(archive.is_file())
            self.assertEqual(len(validations), 1)
            finish_package(config, fomod)
            self.assertEqual(len(stages), 1)
            preserved = self.root / "preserved-vr"
            shutil.copytree(Path(config["output"]) / "VR", preserved)
            expanded = {**config, "runtimes": ["SE"],
                        "package": {**config["package"], "additionalCaches": {"VR": str(preserved)}}}
            finish_package(expanded, fomod)
            self.assertEqual(validations[-1][2:], (True, True))
            self.assertEqual((stages[-1] / "ShaderCache-VR/ShaderCache/pack").read_bytes(), b"VR")
            previous_stages = len(stages)
            finish_package(expanded, fomod)
            self.assertEqual(len(stages), previous_stages)
            for runtimes in (["VR"], ["SE"]):
                scoped = {**config, "runtimes": runtimes, "depthModes": ["off", "on"]}
                finish_package(scoped, fomod)
                self.assertEqual({path.name for path in stages[-1].iterdir()},
                                 {"Core", "fomod", "ShaderCache-VR" if runtimes == ["VR"] else "ShaderCache-SE-AE"})
                self.assertEqual(validations[-1][2:], ("SE" in runtimes, "VR" in runtimes))
                finish_package(scoped, fomod)
            previous_stages = len(stages)
            (Path(config["core"]) / "dll").write_bytes(b"changed production")
            finish_package(config, fomod)
            self.assertEqual(len(stages), previous_stages + 1)
            self.assertEqual(len(list((state / "displaced").glob("*.7z"))), previous_stages)
            receipt = (state / "package-complete-v2.json").read_bytes()
            (Path(config["core"]) / "dll").write_bytes(b"third production")
            corrupt_extraction[0] = True
            with self.assertRaises(RuntimeError):
                finish_package(config, fomod)
            self.assertEqual((state / "package-complete-v2.json").read_bytes(), receipt)


class CacheSelectionTests(unittest.TestCase):
    def test_older_frozen_assembler_keeps_supported_runtime_selections(self):
        def old_stage(core, se, vr, destination, version, *, include_se_ae=True):
            pass

        fomod = SimpleNamespace(stage_package=old_stage)
        for runtimes in (["SE", "VR"], ["VR"]):
            options = package_runtime_options(cache_selection({"runtimes": runtimes}), fomod)
            inspect.signature(old_stage).bind(None, None, None, None, "test", **options)
            self.assertEqual(options, {"include_se_ae": "SE" in runtimes})
        with self.assertRaisesRegex(ValueError, "frozen FOMOD"):
            package_runtime_options(cache_selection({"runtimes": ["SE"]}), fomod)

    def test_legacy_defaults_and_canonical_profile_validation(self):
        self.assertEqual(cache_selection({}), {"runtimes": ["SE", "VR"], "depthModes": ["off"],
                                               "cacheProfile": "shipped"})
        config = {"repository": str(ROOT), "runtimes": ["VR"], "cacheProfile": "patka"}
        self.assertEqual(build_selection(config, depth_fixtures.BUILDER)["cacheProfile"], "patka")
        for change in ({"runtimes": ["unknown"]}, {"cacheProfile": "unknown"},
                       {"runtimes": ["SE"]}):
            with self.subTest(change=change), self.assertRaises((ValueError, SystemExit)):
                build_selection({**config, **change}, depth_fixtures.BUILDER)

    def test_selected_matrix_builds_and_validates_actual_managed_packs(self):
        builder = depth_fixtures.BUILDER
        signature = inspect.signature(builder.compile_runtime_depth)
        abi = builder.sha256_bytes(builder.canonical_bytes(
            builder.shader_contract_identity(ROOT, builder.DEFAULT_SHADER_CONTRACT_FILES)))
        for runtime in ("SE", "VR"):
            for depths in (["off"], ["on"], ["on", "off"]):
                with self.subTest(runtime=runtime, depths=depths), tempfile.TemporaryDirectory() as temporary:
                    root = Path(temporary)
                    selection = build_selection({"repository": str(ROOT), "runtimes": [runtime],
                                                 "depthModes": depths}, builder)
                    observed = []

                    def compile_depth(*args, **kwargs):
                        request = signature.bind(*args, **kwargs).arguments
                        observed.append((request["runtime"], request["reverse_z_enabled"]))
                        result = {}
                        for variant in builder.cache_variants_for(request["profile"]):
                            cache = root / runtime / (variant.directory + request["cache_suffix"])
                            depth_fixtures.DepthVariantTests.loose(cache, request["reverse_z_enabled"])
                            info = cache / builder.INFO_FILE_NAME
                            info.write_text(info.read_text().replace(depth_fixtures.DepthVariantTests.ABI, abi))
                            result[variant.name] = (cache, 4, 3, {"ReverseZ": True})
                        return result

                    with patch.object(builder, "compile_runtime_depth", side_effect=compile_depth):
                        result, counts, _ = builder.build_runtime(
                            source_root=ROOT, stage=root, workspace=root, runtime=runtime,
                            config_path=builder.configs_for(ROOT)[runtime], plugin_version="test",
                            jobs=1, fxc="fxc", compiler=("compiler",), yaml=None, write_manifest=lambda: None,
                            **runtime_build_options(selection, builder))
                    self.assertEqual(set(observed), {(runtime, mode == "on") for mode in depths})
                    self.assertEqual(len(counts), len(depths))
                    validate_selected_cache(result, runtime, abi, selection, depth_fixtures.FOMOD)
                    wrong = ["off", "on"] if len(depths) == 1 else ["off"]
                    with self.assertRaises(ValueError):
                        validate_selected_cache(result, runtime, abi,
                                                {**selection, "depthModes": wrong}, depth_fixtures.FOMOD)



if __name__ == "__main__":
    unittest.main()
