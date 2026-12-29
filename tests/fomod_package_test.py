#!/usr/bin/env python3
"""Regression tests for the managed-cache release FOMOD."""

from __future__ import annotations

import importlib.util
import io
import json
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
import xml.etree.ElementTree as ET
import zipfile
from pathlib import Path
from unittest import mock

from dxbc_fixtures import make_dxbc


REPO = Path(__file__).resolve().parent.parent
BUILDER_PATH = REPO / "tools/build-fomod-package.py"
SPEC = importlib.util.spec_from_file_location("build_fomod_package", BUILDER_PATH)
if SPEC is None or SPEC.loader is None:
    raise RuntimeError(f"cannot load FOMOD builder: {BUILDER_PATH}")
BUILDER = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = BUILDER
SPEC.loader.exec_module(BUILDER)


class FomodPackageTests(unittest.TestCase):
    SHADER_CACHE_ABI = "a" * 64

    def test_removed_compatibility_flags_fail_before_staging(self) -> None:
        for flag in ("--include-horizon-fix", "--no-include-horizon-fix"):
            with self.subTest(flag=flag), tempfile.TemporaryDirectory() as temporary:
                output = Path(temporary) / "staged"
                arguments = ["--core", temporary, "--vr-cache", temporary,
                             "--output", str(output), "--version", "test", flag]
                with mock.patch("sys.stderr", new_callable=io.StringIO) as errors:
                    with self.assertRaises(SystemExit) as raised:
                        BUILDER.parse_args(arguments)
                self.assertEqual(raised.exception.code, 2)
                self.assertIn("unrecognized arguments", errors.getvalue())
                self.assertFalse(output.exists())

    @staticmethod
    def _cache_entries() -> list[dict]:
        contract = BUILDER.SHADER_CACHE_CONTRACT
        variants = contract.compatibility_variant_manifest(REPO)
        return [
            {
                **contract.shader_pack_record_identity(
                    f"Water/{index + 1}.pso", str(index + 1) * 32, variants["default"]["registrations"]
                ),
                "bytecode": make_dxbc(marker=name.encode("utf-8")),
            }
            for index, name in enumerate(("first", "second"))
        ]

    @staticmethod
    def _write_cache(
        cache_directory: Path,
        runtime: str,
        shader_cache_abi: str,
    ) -> None:
        cache_directory.mkdir(parents=True, exist_ok=True)
        pack_set_id = "0123456789abcdef0123456789abcdef"
        (cache_directory / BUILDER.CACHE_INFO_FILE).write_text(
            "[Cache]\n"
            "PluginVersion = CSX 3.18-VR\n"
            f"ShaderCacheABI = {shader_cache_abi}\n",
            encoding="utf-8",
        )
        (cache_directory / BUILDER.PACK_MANIFEST_FILE).write_text(
            json.dumps(
                {
                    "schema": "csx.shader-cache.pack-manifest",
                    "schemaVersion": 2,
                    "formatVersion": 1,
                    "fileStateSemantics": "installation-baseline-v1",
                    "hashAlgorithm": "sha256",
                    "packSetId": pack_set_id,
                    "runtime": runtime,
                    "shaderCacheABI": shader_cache_abi,
                    "optimizedRecordCount": 2,
                    "developerRecordCount": 0,
                    "compatibilityVariants": ["default"],
                    "files": {
                        "Optimized.A.csxpack": {
                            "lane": 1,
                            "generation": 1,
                            "recordCount": 2,
                        },
                        "Optimized.B.csxpack": {
                            "lane": 1,
                            "generation": 0,
                            "recordCount": 0,
                        },
                        "Developer.A.csxpack": {
                            "lane": 2,
                            "generation": 1,
                            "recordCount": 0,
                        },
                        "Developer.B.csxpack": {
                            "lane": 2,
                            "generation": 0,
                            "recordCount": 0,
                        },
                    },
                }
            ),
            encoding="utf-8",
        )
        for pack_name in BUILDER.PACK_FILES:
            BUILDER.SHADER_CACHE_CONTRACT.write_shader_pack(
                cache_directory / pack_name,
                BUILDER.PACK_LANES[pack_name],
                1 if ".A." in pack_name else 0,
                FomodPackageTests._cache_entries() if pack_name == "Optimized.A.csxpack" else [],
                pack_set_id,
            )

    def _inputs(self, root: Path) -> tuple[Path, Path]:
        core = root / "core"
        core.mkdir()
        (core / "core-file.txt").write_text("core", encoding="utf-8")
        build_manifest = core / BUILDER.CORE_BUILD_MANIFEST
        build_manifest.parent.mkdir(parents=True)
        (core / BUILDER.PLUGIN_DLL).write_bytes(b"synthetic plugin payload")
        build_manifest.write_text(
            json.dumps(
                {
                    "identity": {
                        "build": {"runtime": "VR", "options": {
                            "ENABLE_SKYRIM_SE": "OFF", "ENABLE_SKYRIM_AE": "OFF", "ENABLE_SKYRIM_VR": "ON",
                        }},
                        "shaderCache": {"abiId": self.SHADER_CACHE_ABI}
                    }
                }
            ),
            encoding="utf-8",
        )

        vr_cache = root / "vr"
        self._write_cache(
            vr_cache / BUILDER.CACHE_DIRECTORY,
            BUILDER.RUNTIME_VR,
            self.SHADER_CACHE_ABI,
        )
        return core, vr_cache

    @staticmethod
    def _read_json(path: Path) -> dict:
        return json.loads(path.read_text(encoding="utf-8"))

    @staticmethod
    def _write_json(path: Path, value: dict) -> None:
        path.write_text(json.dumps(value), encoding="utf-8")

    def test_installer_xml_survives_vortex_validation_transcoding(self) -> None:
        def vortex_stream(xml_text: str) -> bytes:
            # Match XmlScriptType.StringStream in Nexus-Mods/fomod-installer.
            normalized = re.sub(r'^([^>]*)encoding="[^"]+"', r"\1", xml_text)
            return b"\xfe\xff" + normalized.encode("utf-16-be")

        original = "<?xml version='1.0' encoding='utf-8'?>\n<config />"
        with self.assertRaises(ET.ParseError):
            ET.fromstring(vortex_stream(original))

        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, vr_cache = self._inputs(root)
            output = root / "staged"
            version = "v3.20.1-é & validation"
            BUILDER.stage_package(
                core, vr_cache,
                output, version,
            )
            for name in (BUILDER.MODULE_CONFIG_FILE, BUILDER.INFO_FILE):
                with self.subTest(file=name):
                    content = (output / BUILDER.FOMOD_DIRECTORY / name).read_bytes()
                    direct = ET.fromstring(content)
                    transcoded = ET.fromstring(vortex_stream(content.decode("utf-8")))
                    self.assertEqual(ET.tostring(direct), ET.tostring(transcoded))
                    if name == BUILDER.INFO_FILE:
                        self.assertEqual(transcoded.findtext("Version"), version)

    def test_rejects_missing_empty_or_directory_plugin_before_and_after_staging(self) -> None:
        for staged in (False, True):
            for damage in ("missing", "empty", "directory"):
                with self.subTest(staged=staged, damage=damage), tempfile.TemporaryDirectory() as temporary:
                    root = Path(temporary)
                    core, vr_cache = self._inputs(root)
                    output = root / "staged"
                    if staged:
                        BUILDER.stage_package(
                            core, vr_cache,
                            output, "v3.18.0",
                        )
                    plugin = (output / BUILDER.CORE_DIRECTORY if staged else core) / BUILDER.PLUGIN_DLL
                    plugin.unlink()
                    if damage == "empty":
                        plugin.touch()
                    elif damage == "directory":
                        plugin.mkdir()
                    with self.assertRaisesRegex(SystemExit, "missing or empty core plugin DLL"):
                        if staged:
                            BUILDER.validate_staged_package(output, "v3.18.0")
                        else:
                            BUILDER.stage_package(
                                core, vr_cache,
                                output, "v3.18.0",
                            )
                    if not staged:
                        self.assertFalse(output.exists())

    def test_cli_runtime_selection_requires_matching_cache_arguments(self) -> None:
        base = ["--core", "core", "--output", "stage", "--version", "test"]
        args = BUILDER.parse_args([*base, "--vr-cache", "vr"])
        self.assertEqual(args.vr_cache, Path("vr"))
        with mock.patch("sys.stderr", new_callable=io.StringIO) as stderr:
            with self.assertRaises(SystemExit) as caught:
                BUILDER.parse_args(base)
            self.assertEqual(caught.exception.code, 2)
            self.assertIn("--vr-cache is required", stderr.getvalue())

    def test_cli_stages_extracted_vr_archives(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, vr_cache = self._inputs(root)
            sources = {"--core": core, "--vr-cache": vr_cache}
            command = [sys.executable, str(BUILDER_PATH)]
            expected_files = {}
            for argument, source in sources.items():
                archive = shutil.make_archive(str(root / f"{source.name}-archive"), "zip", source)
                extracted = root / "extracted" / source.name
                with zipfile.ZipFile(archive) as packed:
                    packed.extractall(extracted)
                command.extend([argument, str(extracted)])
                prefix = {
                    "--core": BUILDER.CORE_DIRECTORY,
                    "--vr-cache": "ShaderCache-VR",
                }[argument]
                expected_files.update({
                    f"{prefix}/{path.relative_to(source).as_posix()}": path.read_bytes()
                    for path in source.rglob("*") if path.is_file()
                })
            output = root / "staged"
            command.extend(["--output", str(output), "--version", "v3.18.0"])
            result = subprocess.run(command, capture_output=True, text=True, check=False)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            BUILDER.validate_staged_package(output, "v3.18.0")
            archive = shutil.make_archive(str(root / "fomod"), "zip", output)
            with zipfile.ZipFile(archive) as packed:
                actual_files = {
                    item.filename: packed.read(item)
                    for item in packed.infolist() if not item.is_dir()
                }
            self.assertEqual(set(actual_files), {
                *expected_files,
                f"{BUILDER.FOMOD_DIRECTORY}/{BUILDER.MODULE_CONFIG_FILE}",
                f"{BUILDER.FOMOD_DIRECTORY}/{BUILDER.INFO_FILE}",
            })
            for name, content in expected_files.items():
                self.assertEqual(actual_files[name], content, name)

            config = ET.fromstring(actual_files[
                f"{BUILDER.FOMOD_DIRECTORY}/{BUILDER.MODULE_CONFIG_FILE}"
            ])
            choices = config.findall("./installSteps/installStep/optionalFileGroups/group/plugins/plugin")
            expected_selections = {
                BUILDER.RUNTIME_VR: {"Core", "ShaderCache-VR/ShaderCache"},
                BUILDER.RUNTIME_NONE: {"Core"},
            }
            self.assertEqual(
                {choice.findtext("./conditionFlags/flag") for choice in choices},
                set(expected_selections),
            )
            patterns = config.findall("./conditionalFileInstalls/patterns/pattern")
            for choice in choices:
                selection = choice.findtext("./conditionFlags/flag")
                folders = list(config.findall("./requiredInstallFiles/folder"))
                for pattern in patterns:
                    if BUILDER.flag_pairs(pattern.find("dependencies")) == ((BUILDER.RUNTIME_FLAG, selection),):
                        folders.extend(pattern.findall("./files/folder"))
                self.assertEqual(
                    {folder.get("source").replace("\\", "/") for folder in folders},
                    expected_selections[selection],
                )

    def test_validation_rejects_extra_choices_patterns_and_payload(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, vr_cache = self._inputs(root)
            output = root / "staged"
            BUILDER.stage_package(core, vr_cache, output, "v3.18.0")
            config_path = output / BUILDER.FOMOD_DIRECTORY / BUILDER.MODULE_CONFIG_FILE
            for selector in (
                "./installSteps/installStep/optionalFileGroups/group/plugins",
                "./conditionalFileInstalls/patterns",
            ):
                with self.subTest(selector=selector):
                    config = BUILDER.build_module_config()
                    full_config = BUILDER.build_module_config()
                    config.getroot().find(selector).append(full_config.getroot().find(selector)[0])
                    config.write(config_path, encoding="utf-8", xml_declaration=True)
                    with self.assertRaises(SystemExit):
                        BUILDER.validate_staged_package(output, "v3.18.0")
            BUILDER.build_module_config().write(config_path)
            (output / "ShaderCache-unknown").mkdir()
            with self.assertRaisesRegex(SystemExit, "excluded cache"):
                BUILDER.validate_staged_package(output, "v3.18.0")

    def test_stage_rejects_inconsistent_cache_inputs_before_creating_output(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, vr_cache = self._inputs(root)
            for cache, include in ((None, True), (vr_cache, False)):
                with self.subTest(include=include):
                    output = root / "staged"
                    with self.assertRaisesRegex(SystemExit, "cache input disagree"):
                        BUILDER.stage_package(core, cache, output, "v3.18.0", include_vr=include)
                    self.assertFalse(output.exists())

    def test_vr_only_package_still_requires_valid_vr_cache(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, vr_cache = self._inputs(root)
            path = vr_cache / BUILDER.CACHE_DIRECTORY / BUILDER.PACK_MANIFEST_FILE
            manifest = self._read_json(path)
            manifest["runtime"] = "unknown"
            self._write_json(path, manifest)
            output = root / "staged"
            with self.assertRaisesRegex(SystemExit, "expected 'VR'"):
                BUILDER.stage_package(core, vr_cache, output, "v3.18.0")
            self.assertFalse(output.exists())

    def test_patch_version_cache_labels(self) -> None:
        for label, valid in (("CSX 3.20.0-VR", True), ("CSX 3.20-VR", True),
                             ("CSX 3.20.x-VR", False), ("CSX 3.20.0.1-VR", False),
                             ("CSX 3.20.0-unknown", False)):
            with self.subTest(label=label), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                core, vr_cache = self._inputs(root)
                info = vr_cache / BUILDER.CACHE_DIRECTORY / BUILDER.CACHE_INFO_FILE
                info.write_text(info.read_text(encoding="utf-8").replace("CSX 3.18-VR", label), encoding="utf-8")
                output = root / "staged"
                if valid:
                    BUILDER.stage_package(core, vr_cache, output, "3.20.0")
                    BUILDER.validate_staged_package(output, "3.20.0")
                else:
                    with self.assertRaisesRegex(SystemExit, "invalid shader cache PluginVersion"):
                        BUILDER.stage_package(core, vr_cache, output, "3.20.0")
                    self.assertFalse(output.exists())

    def test_stages_one_optional_vr_cache_page(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, vr_cache = self._inputs(root)
            output = root / "staged"

            BUILDER.stage_package(core, vr_cache, output, "v3.18.0")
            BUILDER.validate_staged_package(output, "v3.18.0")

            config = ET.parse(
                output / BUILDER.FOMOD_DIRECTORY / BUILDER.MODULE_CONFIG_FILE
            ).getroot()
            steps = config.findall("./installSteps/installStep")
            self.assertEqual(
                [step.get("name") for step in steps],
                ["Choose the Skyrim VR shader cache"],
            )

            runtime_options = steps[0].findall(
                "./optionalFileGroups/group/plugins/plugin"
            )
            self.assertEqual(
                [option.get("name") for option in runtime_options],
                ["No prebuilt shader cache", "Skyrim VR"],
            )
            self.assertEqual(
                [
                    option.findtext("./conditionFlags/flag")
                    for option in runtime_options
                ],
                [BUILDER.RUNTIME_NONE, BUILDER.RUNTIME_VR],
            )

            mappings = config.findall(
                "./conditionalFileInstalls/patterns/pattern/files/folder"
            )
            self.assertEqual(len(mappings), 1)
            self.assertEqual(
                {folder.get("destination") for folder in mappings},
                {BUILDER.CACHE_DIRECTORY},
            )
            self.assertTrue(
                (
                    output
                    / BUILDER.CACHE_ROOT
                    / BUILDER.CACHE_DIRECTORY
                    / BUILDER.CACHE_INFO_FILE
                ).is_file()
            )

    def test_generated_config_contains_no_automatic_detection(self) -> None:
        root = BUILDER.build_module_config().getroot()
        tags = {element.tag for element in root.iter()}
        self.assertTrue(
            {
                "gameDependency",
                "fileDependency",
                "dependencyType",
                "moduleDependencies",
            }.isdisjoint(tags)
        )
        serialized = ET.tostring(root, encoding="unicode").casefold()
        for forbidden in (
            "mo2",
            "mod organizer",
            "use_any_file",
            ".dll",
            ".marker",
            "nexus",
            "discord",
            "open shaders",
        ):
            self.assertNotIn(forbidden, serialized)

    def test_runtime_choices_describe_the_selected_cache(self) -> None:
        root = BUILDER.build_module_config().getroot()
        steps = root.findall("./installSteps/installStep")
        self.assertEqual(len(steps), 1)
        plugins = steps[0].findall("./optionalFileGroups/group/plugins/plugin")
        self.assertEqual(
            {flag.get("name") for flag in steps[0].findall(".//conditionFlags/flag")},
            {BUILDER.RUNTIME_FLAG},
        )
        for plugin in plugins[1:]:
            self.assertIn("prebuilt shader cache", plugin.findtext("description"))
            self.assertIn("Reverse Z setting", plugin.findtext("description"))


    def test_rejects_retired_compatibility_records_before_publication(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, vr_cache = self._inputs(root)
            path = vr_cache / BUILDER.CACHE_DIRECTORY / BUILDER.PACK_MANIFEST_FILE
            manifest = self._read_json(path)
            manifest["compatibilityVariants"].append("legacy-horizon-fix")
            self._write_json(path, manifest)
            output = root / "staged"
            with self.assertRaisesRegex(SystemExit, "unknown"):
                BUILDER.stage_package(core, vr_cache, output, "test")
            self.assertFalse(output.exists())


    def test_rejects_declared_variants_without_complete_canonical_records(self) -> None:
        contract = BUILDER.SHADER_CACHE_CONTRACT
        first, second = self._cache_entries()
        invalid_entries = {
            "empty": [],
            "forged-key": [first, {**second, "exactKey": second["exactKey"] + "-invalid"}],
            "forged-metadata": [first, {**second, "metadata": first["metadata"]}],
            "noncanonical-metadata": [first, {**second, "metadata": json.dumps(json.loads(second["metadata"]), indent=2)}],
            "invalid-bytecode": [first, {**second, "bytecode": b"not-bytecode"}],
            "truncated-bytecode": [first, {**second, "bytecode": second["bytecode"][:-1]}],
            "wrong-shader-stage": [first, {**second, "bytecode": make_dxbc(stage=1)}],
        }
        for name, entries in invalid_entries.items():
            with self.subTest(mutation=name), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                core, vr_cache = self._inputs(root)
                cache = vr_cache / BUILDER.CACHE_DIRECTORY
                manifest_path = cache / BUILDER.PACK_MANIFEST_FILE
                manifest = self._read_json(manifest_path)
                manifest["optimizedRecordCount"] = len(entries)
                manifest["files"]["Optimized.A.csxpack"]["recordCount"] = len(entries)
                self._write_json(manifest_path, manifest)
                contract.write_shader_pack(
                    cache / "Optimized.A.csxpack", 1, 1, entries, manifest["packSetId"]
                )
                with self.assertRaises(SystemExit):
                    BUILDER.stage_package(core, vr_cache, root / "staged", "v3.18.0")
                self.assertFalse((root / "staged").exists())

    def test_updated_pack_coverage_follows_runtime_generation_visibility(self) -> None:
        contract = BUILDER.SHADER_CACHE_CONTRACT
        first, second = self._cache_entries()
        for active_generation, fallback_generation, accepted in ((2, 1, True), (4, 1, False), (1, 0, False)):
            with self.subTest(active=active_generation, fallback=fallback_generation), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                core, vr_cache = self._inputs(root)
                cache = vr_cache / BUILDER.CACHE_DIRECTORY
                manifest_path = cache / BUILDER.PACK_MANIFEST_FILE
                manifest = self._read_json(manifest_path)
                manifest["depthVariants"] = {"off": {"default": [contract.sha256_hex(item["exactKey"]) for item in (first, second)]}}
                manifest["files"]["Optimized.A.csxpack"]["recordCount"] = 1
                manifest["files"]["Optimized.B.csxpack"]["recordCount"] = 1
                self._write_json(manifest_path, manifest)
                for name, generation, entries in (
                    ("Optimized.A.csxpack", active_generation, [first]),
                    ("Optimized.B.csxpack", fallback_generation, [second]),
                ):
                    contract.write_shader_pack(cache / name, 1, generation, entries, manifest["packSetId"])
                if accepted:
                    BUILDER.stage_package(core, vr_cache, root / "staged", "v3.18.0")
                else:
                    with self.assertRaises(SystemExit):
                        BUILDER.stage_package(core, vr_cache, root / "staged", "v3.18.0")

    def test_rejects_nested_files_outside_the_managed_cache_layout(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, vr_cache = self._inputs(root)
            extra = vr_cache / BUILDER.CACHE_DIRECTORY / "old" / "PackManifest.json"
            extra.parent.mkdir()
            extra.write_text("{}", encoding="utf-8")
            with self.assertRaisesRegex(SystemExit, "unexpected entries"):
                BUILDER.stage_package(core, vr_cache, root / "staged", "v3.18.0")

    def test_rejects_cache_with_missing_managed_pack(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, vr_cache = self._inputs(root)
            (vr_cache / BUILDER.CACHE_DIRECTORY / BUILDER.PACK_FILES[0]).unlink()
            with self.assertRaises(SystemExit):
                BUILDER.stage_package(
                    core,
                    vr_cache,
                    root / "staged",
                    "v3.18.0",
                )

    def test_rejects_pack_with_only_a_plausible_filename(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, vr_cache = self._inputs(root)
            (vr_cache / BUILDER.CACHE_DIRECTORY / BUILDER.PACK_FILES[0]).write_bytes(
                b"pack"
            )
            with self.assertRaises(SystemExit):
                BUILDER.stage_package(
                    core, vr_cache, root / "staged", "v3.18.0"
                )

    def test_rejects_legacy_manifest_as_a_seventh_root_file(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, vr_cache = self._inputs(root)
            (vr_cache / BUILDER.CACHE_DIRECTORY / "Manifest.json").write_text(
                "{}", encoding="utf-8"
            )
            with self.assertRaises(SystemExit):
                BUILDER.stage_package(
                    core, vr_cache, root / "staged", "v3.18.0"
                )

    def test_rejects_info_abi_that_does_not_match_core(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, vr_cache = self._inputs(root)
            cache = vr_cache / BUILDER.CACHE_DIRECTORY
            info_path = cache / BUILDER.CACHE_INFO_FILE
            info_path.write_text(
                "[Cache]\n"
                "PluginVersion = CSX 3.18-VR\n"
                f"ShaderCacheABI = {'b' * 64}\n",
                encoding="utf-8",
            )
            output = root / "staged"
            with self.assertRaises(SystemExit) as caught:
                BUILDER.stage_package(
                    core, vr_cache, output, "v3.18.0"
                )
            message = str(caught.exception)
            self.assertIn(str(info_path), message)
            self.assertIn(self.SHADER_CACHE_ABI, message)
            self.assertIn("b" * 64, message)
            self.assertFalse(output.exists())

    def test_rejects_pack_manifest_abi_that_does_not_match_core(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, vr_cache = self._inputs(root)
            cache = vr_cache / BUILDER.CACHE_DIRECTORY
            manifest_path = cache / BUILDER.PACK_MANIFEST_FILE
            manifest = self._read_json(manifest_path)
            manifest["shaderCacheABI"] = "b" * 64
            self._write_json(manifest_path, manifest)
            output = root / "staged"
            with self.assertRaises(SystemExit) as caught:
                BUILDER.stage_package(
                    core, vr_cache, output, "v3.18.0"
                )
            message = str(caught.exception)
            self.assertIn(str(manifest_path), message)
            self.assertIn(self.SHADER_CACHE_ABI, message)
            self.assertIn("b" * 64, message)
            self.assertFalse(output.exists())

    def test_staged_validation_rejects_wrong_runtime_cache(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, vr_cache = self._inputs(root)
            output = root / "staged"
            BUILDER.stage_package(core, vr_cache, output, "v3.18.0")
            manifest_path = (
                output
                / BUILDER.CACHE_ROOT
                / BUILDER.CACHE_DIRECTORY
                / BUILDER.PACK_MANIFEST_FILE
            )
            manifest = self._read_json(manifest_path)
            manifest["runtime"] = "unknown"
            self._write_json(manifest_path, manifest)
            with self.assertRaises(SystemExit) as caught:
                BUILDER.validate_staged_package(output, "v3.18.0")
            message = str(caught.exception)
            self.assertIn(str(manifest_path), message)
            self.assertIn("expected 'VR'", message)
            self.assertIn("observed 'unknown'", message)

    def test_rejects_missing_or_malformed_core_manifest_before_staging(self) -> None:
        mutations = (
            ("missing", None),
            ("malformed", "{"),
            ("missing-abi", json.dumps({"identity": {}})),
        )
        for name, contents in mutations:
            with self.subTest(name=name), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                core, vr_cache = self._inputs(root)
                manifest_path = core / BUILDER.CORE_BUILD_MANIFEST
                if contents is None:
                    manifest_path.unlink()
                else:
                    manifest_path.write_text(contents, encoding="utf-8")
                output = root / "staged"
                with self.assertRaises(SystemExit):
                    BUILDER.stage_package(
                        core, vr_cache, output, "v3.18.0"
                    )
                self.assertFalse(output.exists())

    def test_rejects_mixed_and_unknown_core_targets(self) -> None:
        for key in ("runtime", "ENABLE_SKYRIM_SE", "ENABLE_SKYRIM_AE", "ENABLE_SKYRIM_VR"):
            with self.subTest(key=key), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                core, vr_cache = self._inputs(root)
                path = core / BUILDER.CORE_BUILD_MANIFEST
                manifest = json.loads(path.read_text(encoding="utf-8"))
                build = manifest["identity"]["build"]
                if key == "runtime":
                    build[key] = "unknown"
                else:
                    build["options"][key] = "OFF" if key == "ENABLE_SKYRIM_VR" else "ON"
                path.write_text(json.dumps(manifest), encoding="utf-8")
                with self.assertRaisesRegex(SystemExit, "must target Skyrim VR exclusively"):
                    BUILDER.stage_package(core, vr_cache, root / "staged", "test")
                self.assertFalse((root / "staged").exists())

    def test_rejects_invalid_core_abi_with_precise_diagnostic(self) -> None:
        invalid_values = (
            ("uppercase", "A" * 64),
            ("short", "a" * 63),
            ("non-hex", "g" * 64),
            ("non-string", 1),
        )
        for name, value in invalid_values:
            with self.subTest(name=name), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                core, vr_cache = self._inputs(root)
                manifest_path = core / BUILDER.CORE_BUILD_MANIFEST
                manifest_path.write_text(
                    json.dumps({"identity": {"shaderCache": {"abiId": value}}}),
                    encoding="utf-8",
                )
                output = root / "staged"
                with self.assertRaises(SystemExit) as caught:
                    BUILDER.stage_package(
                        core, vr_cache, output, "v3.18.0"
                    )
                message = str(caught.exception)
                self.assertIn(str(manifest_path), message)
                self.assertIn(type(value).__name__, message)
                self.assertIn(repr(value), message)
                self.assertIn("lowercase 64-character hexadecimal", message)
                self.assertFalse(output.exists())

    def test_removes_staging_tree_after_post_copy_validation_failure(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, vr_cache = self._inputs(root)
            output = root / "staged"
            with mock.patch.object(
                BUILDER,
                "validate_staged_package",
                side_effect=SystemExit("post-copy rejection"),
            ):
                with self.assertRaisesRegex(SystemExit, "post-copy rejection"):
                    BUILDER.stage_package(
                        core, vr_cache, output, "v3.18.0"
                    )
            self.assertFalse(output.exists())

    def test_preserves_staging_tree_when_output_acquisition_loses_race(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, vr_cache = self._inputs(root)
            output = root / "staged"
            marker = output / "other-invocation.txt"
            original_mkdir = Path.mkdir

            def racing_mkdir(path: Path, *args: object, **kwargs: object) -> None:
                if path == output:
                    original_mkdir(path)
                    marker.write_bytes(b"owned elsewhere")
                original_mkdir(path, *args, **kwargs)

            with (
                mock.patch.object(Path, "mkdir", new=racing_mkdir),
                self.assertRaises(FileExistsError),
            ):
                BUILDER.stage_package(
                    core,
                    vr_cache,
                    output,
                    "v3.18.0",
                )

            self.assertEqual(marker.read_bytes(), b"owned elsewhere")

    def test_rejects_residual_loose_compiled_shader(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, vr_cache = self._inputs(root)
            loose = vr_cache / BUILDER.CACHE_DIRECTORY / "Water" / "1.pso"
            loose.parent.mkdir()
            loose.write_bytes(b"legacy")
            with self.assertRaises(SystemExit):
                BUILDER.stage_package(
                    core, vr_cache, root / "staged", "v3.18.0"
                )

    def test_rejects_pack_manifest_for_another_runtime(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, vr_cache = self._inputs(root)
            manifest_path = (
                vr_cache / BUILDER.CACHE_DIRECTORY / BUILDER.PACK_MANIFEST_FILE
            )
            manifest = self._read_json(manifest_path)
            manifest["runtime"] = "unknown"
            self._write_json(manifest_path, manifest)
            output = root / "staged"
            with self.assertRaises(SystemExit) as caught:
                BUILDER.stage_package(
                    core, vr_cache, output, "v3.18.0"
                )
            message = str(caught.exception)
            self.assertIn(str(manifest_path), message)
            self.assertIn("expected 'VR'", message)
            self.assertIn("observed 'unknown'", message)
            self.assertFalse(output.exists())

    def test_rejects_manifest_count_not_present_in_pack(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, vr_cache = self._inputs(root)
            manifest_path = (
                vr_cache / BUILDER.CACHE_DIRECTORY / BUILDER.PACK_MANIFEST_FILE
            )
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
            manifest["optimizedRecordCount"] = 1
            manifest_path.write_text(json.dumps(manifest), encoding="utf-8")
            with self.assertRaises(SystemExit):
                BUILDER.stage_package(
                    core, vr_cache, root / "staged", "v3.18.0"
                )

    def test_rejects_pack_set_mismatch(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, vr_cache = self._inputs(root)
            pack_path = vr_cache / BUILDER.CACHE_DIRECTORY / BUILDER.PACK_FILES[0]
            BUILDER.SHADER_CACHE_CONTRACT.write_shader_pack(
                pack_path,
                BUILDER.PACK_LANES[BUILDER.PACK_FILES[0]],
                1,
                [],
                "fedcba9876543210fedcba9876543210",
            )
            with self.assertRaises(SystemExit):
                BUILDER.stage_package(
                    core, vr_cache, root / "staged", "v3.18.0"
                )

    def test_rejects_reserved_or_malformed_manifest_contract(self) -> None:
        mutations = (
            ("zero identity", lambda manifest: manifest.__setitem__("packSetId", "0" * 32)),
            ("missing hash", lambda manifest: manifest.pop("hashAlgorithm")),
            ("wrong count type", lambda manifest: manifest.__setitem__("optimizedRecordCount", "0")),
            ("boolean count", lambda manifest: manifest.__setitem__("optimizedRecordCount", False)),
            ("missing file", lambda manifest: manifest["files"].pop("Developer.B.csxpack")),
            (
                "wrong lane",
                lambda manifest: manifest["files"]["Developer.A.csxpack"].__setitem__("lane", 1),
            ),
            (
                "ambiguous generation",
                lambda manifest: manifest["files"]["Optimized.B.csxpack"].__setitem__("generation", 1),
            ),
            (
                "nonadjacent baseline generations",
                lambda manifest: manifest["files"]["Optimized.B.csxpack"].__setitem__("generation", 3),
            ),
        )
        for name, mutate in mutations:
            with self.subTest(name=name), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                _, vr_cache = self._inputs(root)
                cache = vr_cache / BUILDER.CACHE_DIRECTORY
                manifest_path = cache / BUILDER.PACK_MANIFEST_FILE
                manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
                mutate(manifest)
                manifest_path.write_text(json.dumps(manifest), encoding="utf-8")
                with self.assertRaises(SystemExit):
                    BUILDER.validate_cache_source(
                        cache,
                        BUILDER.RUNTIME_VR,
                        self.SHADER_CACHE_ABI,
                    )

    def test_refuses_to_replace_existing_staging_tree(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, vr_cache = self._inputs(root)
            output = root / "staged"
            output.mkdir()
            with self.assertRaises(SystemExit):
                BUILDER.stage_package(
                    core,
                    vr_cache,
                    output,
                    "v3.18.0",
                )

    def test_explicit_no_cache_installer_preserves_core_without_choices(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, _ = self._inputs(root)
            output = root / "staged"
            result = subprocess.run(
                [sys.executable, str(BUILDER_PATH), "--core", str(core),
                 "--output", str(output), "--version", "test", "--no-shader-cache"],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            BUILDER.validate_staged_package(output, "test", False)
            self.assertEqual({path.name for path in output.iterdir()}, {"Core", "fomod"})
            for source in core.rglob("*"):
                if source.is_file():
                    self.assertEqual(source.read_bytes(), (output / "Core" / source.relative_to(core)).read_bytes())
            config = ET.parse(output / "fomod/ModuleConfig.xml")
            self.assertEqual([item.tag for item in config.getroot()],
                             ["moduleName", "requiredInstallFiles"])
            self.assertIn("without a prebuilt shader cache",
                          ET.parse(output / "fomod/info.xml").findtext("Description"))
            for extra in ("installSteps", "conditionalFileInstalls"):
                with self.subTest(extra=extra):
                    node = ET.SubElement(config.getroot(), extra)
                    config.write(output / "fomod/ModuleConfig.xml")
                    with self.assertRaises(SystemExit):
                        BUILDER.validate_staged_package(output, "test", False)
                    config.getroot().remove(node)

    def test_no_cache_mode_rejects_cache_inputs_and_embedded_payloads(self) -> None:
        base = ["--core", "core", "--output", "output", "--version", "test", "--no-shader-cache"]
        with mock.patch("sys.stderr", new_callable=io.StringIO):
            with self.assertRaises(SystemExit):
                BUILDER.parse_args([*base, "--vr-cache", "cache"])
        for cache_path in ("ShaderCache", "nested/shadercache", "ShaderCache-VR"):
            with self.subTest(cache_path=cache_path), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                core, _ = self._inputs(root)
                (core / cache_path).mkdir(parents=True)
                with self.assertRaisesRegex(SystemExit, "no-cache FOMOD"):
                    BUILDER.stage_package(core, None, root / "staged", "test",
                                          include_vr=False)
                self.assertFalse((root / "staged").exists())

    def test_no_cache_mode_keeps_plugin_and_manifest_validation(self) -> None:
        for relative in (BUILDER.PLUGIN_DLL, BUILDER.CORE_BUILD_MANIFEST):
            with self.subTest(relative=relative), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                core, _ = self._inputs(root)
                (core / relative).unlink()
                with self.assertRaises(SystemExit):
                    BUILDER.stage_package(core, None, root / "staged", "test",
                                          include_vr=False)
                self.assertFalse((root / "staged").exists())

    def test_refuses_staging_inside_an_input_tree(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, vr_cache = self._inputs(root)
            with self.assertRaises(SystemExit):
                BUILDER.stage_package(
                    core,
                    vr_cache,
                    core / "staged",
                    "v3.18.0",
                )


    def test_cache_only_installs_vr_without_core_or_choices(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            vr = root / "vr"
            self._write_cache(vr / "ShaderCache", BUILDER.RUNTIME_VR, BUILDER.cache_shader_abi())
            output = root / "staged"
            BUILDER.stage_cache_only_package(vr, output, "test")
            BUILDER.validate_cache_only_package(output, "test")
            self.assertFalse((output / "Core").exists())
            self.assertFalse(list(output.rglob("*.dll")))
            config = ET.parse(output / "fomod/ModuleConfig.xml")
            required = config.findall("./requiredInstallFiles/folder")
            self.assertTrue(any(f.get("source") == "Licenses" for f in required))
            self.assertIsNone(config.find("installSteps"))
            self.assertTrue(any(f.get("source") == "ShaderCache-VR/ShaderCache"
                                and f.get("destination") == "ShaderCache" for f in required))

    def test_cache_only_rejects_modified_payloads_and_mappings(self) -> None:
        for change in ("Core/file.txt", "fomod/extra.exe", "ShaderCache-VR/extra.txt", "Licenses/COPYING", "mapping"):
            with self.subTest(change=change), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                vr = root / "vr"
                self._write_cache(vr / "ShaderCache", BUILDER.RUNTIME_VR, BUILDER.cache_shader_abi())
                output = root / "staged"
                BUILDER.stage_cache_only_package(vr, output, "test")
                if change == "mapping":
                    path = output / "fomod/ModuleConfig.xml"
                    tree = ET.parse(path)
                    tree.find("./requiredInstallFiles/folder").set("destination", "wrong")
                    BUILDER.write_installer_xml(tree, path)
                else:
                    path = output / change
                    path.parent.mkdir(parents=True, exist_ok=True)
                    path.write_text("unexpected", encoding="utf-8")
                with self.assertRaises(SystemExit):
                    BUILDER.validate_cache_only_package(output, "test")

    def test_cache_only_rejects_invalid_input_before_creating_output(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            vr = root / "vr"
            self._write_cache(vr / "ShaderCache", BUILDER.RUNTIME_VR, self.SHADER_CACHE_ABI)
            output = root / "staged"
            with self.assertRaises(SystemExit):
                BUILDER.stage_cache_only_package(vr, output, "test")
            self.assertFalse(output.exists())

    def test_cache_only_cleans_failed_copy_without_replacing_existing_output(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            vr = root / "vr"
            self._write_cache(vr / "ShaderCache", BUILDER.RUNTIME_VR, BUILDER.cache_shader_abi())
            output = root / "staged"
            with mock.patch.object(BUILDER.shutil, "copytree", side_effect=OSError("failed copy")):
                with self.assertRaises(OSError):
                    BUILDER.stage_cache_only_package(vr, output, "test")
            self.assertFalse(output.exists())
            output.mkdir()
            marker = output / "user-file"
            marker.write_bytes(b"preserved")
            with self.assertRaises(SystemExit):
                BUILDER.stage_cache_only_package(vr, output, "test")
            self.assertEqual(marker.read_bytes(), b"preserved")

    def test_cache_only_cli_rejects_core_and_no_cache_modes(self) -> None:
        common = ["--cache-only", "--vr-cache", "vr", "--output", "stage", "--version", "test"]
        self.assertTrue(BUILDER.parse_args(common).cache_only)
        for extra in (["--core", "core"], ["--no-shader-cache"]):
            with self.subTest(extra=extra), mock.patch("sys.stderr", new_callable=io.StringIO):
                with self.assertRaises(SystemExit) as raised:
                    BUILDER.parse_args(common + extra)
                self.assertEqual(raised.exception.code, 2)


if __name__ == "__main__":
    unittest.main()
