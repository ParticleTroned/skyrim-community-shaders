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
                             "--no-include-se-ae", "--output", str(output), "--version", "test", flag]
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
        contract_runtime = "SE" if runtime == BUILDER.RUNTIME_SE_AE else "VR"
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
                    "runtime": contract_runtime,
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

    def _inputs(self, root: Path) -> tuple[Path, Path, Path]:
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
                        "shaderCache": {"abiId": self.SHADER_CACHE_ABI}
                    }
                }
            ),
            encoding="utf-8",
        )

        se_cache = root / "se"
        vr_cache = root / "vr"
        self._write_cache(
            se_cache / BUILDER.CACHE_DIRECTORY,
            BUILDER.RUNTIME_SE_AE,
            self.SHADER_CACHE_ABI,
        )
        self._write_cache(
            vr_cache / BUILDER.CACHE_DIRECTORY,
            BUILDER.RUNTIME_VR,
            self.SHADER_CACHE_ABI,
        )
        return core, se_cache, vr_cache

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

        for include_se_ae in (True, False):
            with self.subTest(include_se_ae=include_se_ae), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                core, se_cache, vr_cache = self._inputs(root)
                output = root / "staged"
                version = "v3.20.1-é & validation"
                BUILDER.stage_package(
                    core, se_cache if include_se_ae else None, vr_cache,
                    output, version, include_se_ae=include_se_ae,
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
        for include_se_ae in (True, False):
            for staged in (False, True):
                for damage in ("missing", "empty", "directory"):
                    with self.subTest(include_se_ae=include_se_ae, staged=staged, damage=damage), tempfile.TemporaryDirectory() as temporary:
                        root = Path(temporary)
                        core, se_cache, vr_cache = self._inputs(root)
                        output = root / "staged"
                        if staged:
                            BUILDER.stage_package(
                                core, se_cache if include_se_ae else None, vr_cache,
                                output, "v3.18.0", include_se_ae=include_se_ae,
                            )
                        plugin = (output / BUILDER.CORE_DIRECTORY if staged else core) / BUILDER.PLUGIN_DLL
                        plugin.unlink()
                        if damage == "empty":
                            plugin.touch()
                        elif damage == "directory":
                            plugin.mkdir()
                        with self.assertRaisesRegex(SystemExit, "missing or empty core plugin DLL"):
                            if staged:
                                BUILDER.validate_staged_package(output, "v3.18.0", include_se_ae)
                            else:
                                BUILDER.stage_package(
                                    core, se_cache if include_se_ae else None, vr_cache,
                                    output, "v3.18.0", include_se_ae=include_se_ae,
                                )
                        if not staged:
                            self.assertFalse(output.exists())

    def test_cli_runtime_selection_requires_matching_cache_arguments(self) -> None:
        common = [
            "--core", "core", "--vr-cache", "vr", "--output", "staged",
            "--version", "v3.18.0",
        ]
        for flags in ([], ["--include-se-ae"]):
            with self.subTest(flags=flags):
                args = BUILDER.parse_args([*common, "--se-cache", "se", *flags])
                self.assertTrue(args.include_se_ae)
                self.assertEqual(args.se_cache, Path("se"))
        args = BUILDER.parse_args([*common, "--no-include-se-ae"])
        self.assertFalse(args.include_se_ae)
        self.assertIsNone(args.se_cache)

        for flags, diagnostic in (
            ([], "--se-cache is required"),
            (["--include-se-ae"], "--se-cache is required"),
            (
                ["--no-include-se-ae", "--se-cache", "se"],
                "--se-cache cannot be used with --no-include-se-ae",
            ),
        ):
            with self.subTest(flags=flags), mock.patch("sys.stderr", new_callable=io.StringIO) as stderr:
                with self.assertRaises(SystemExit) as caught:
                    BUILDER.parse_args([*common, *flags])
                self.assertEqual(caught.exception.code, 2)
                self.assertIn(diagnostic, stderr.getvalue())

    def test_cli_stages_extracted_archives_for_full_and_vr_only_packages(self) -> None:
        for flags, include_se_ae in (
            ([], True),
            (["--include-se-ae"], True),
            (["--no-include-se-ae"], False),
        ):
            with self.subTest(flags=flags), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                core, se_cache, vr_cache = self._inputs(root)
                sources = {"--core": core, "--vr-cache": vr_cache}
                if include_se_ae:
                    sources["--se-cache"] = se_cache
                command = [sys.executable, str(BUILDER_PATH), *flags]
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
                        "--se-cache": "ShaderCache-SE-AE",
                    }[argument]
                    expected_files.update({
                        f"{prefix}/{path.relative_to(source).as_posix()}": path.read_bytes()
                        for path in source.rglob("*") if path.is_file()
                    })
                output = root / "staged"
                command.extend(["--output", str(output), "--version", "v3.18.0"])
                result = subprocess.run(command, capture_output=True, text=True, check=False)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                BUILDER.validate_staged_package(output, "v3.18.0", include_se_ae)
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
                if include_se_ae:
                    expected_selections[BUILDER.RUNTIME_SE_AE] = {"Core", "ShaderCache-SE-AE/ShaderCache"}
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
                if not include_se_ae:
                    serialized = ET.tostring(config, encoding="unicode")
                    self.assertNotIn("SE/AE", serialized)
                    self.assertNotIn(BUILDER.RUNTIME_SE_AE, serialized)

    def test_vr_only_validation_rejects_se_ae_choices_patterns_and_payload(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, _, vr_cache = self._inputs(root)
            output = root / "staged"
            BUILDER.stage_package(core, None, vr_cache, output, "v3.18.0", include_se_ae=False)
            config_path = output / BUILDER.FOMOD_DIRECTORY / BUILDER.MODULE_CONFIG_FILE
            for selector in (
                "./installSteps/installStep/optionalFileGroups/group/plugins",
                "./conditionalFileInstalls/patterns",
            ):
                with self.subTest(selector=selector):
                    config = BUILDER.build_module_config(include_se_ae=False)
                    full_config = BUILDER.build_module_config()
                    config.getroot().find(selector).append(full_config.getroot().find(selector)[1])
                    config.write(config_path, encoding="utf-8", xml_declaration=True)
                    with self.assertRaises(SystemExit):
                        BUILDER.validate_staged_package(output, "v3.18.0", include_se_ae=False)
            BUILDER.build_module_config(include_se_ae=False).write(config_path)
            (output / "ShaderCache-SE-AE").mkdir()
            with self.assertRaisesRegex(SystemExit, "excluded cache"):
                BUILDER.validate_staged_package(output, "v3.18.0", include_se_ae=False)

    def test_stage_rejects_conflicting_se_ae_inclusion_before_creating_output(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, se_cache, vr_cache = self._inputs(root)
            for se_input, include_se_ae, diagnostic in (
                (None, True, "--se-cache is required"),
                (se_cache, False, "--se-cache cannot be used"),
            ):
                with self.subTest(include_se_ae=include_se_ae):
                    output = root / "staged"
                    with self.assertRaisesRegex(SystemExit, diagnostic):
                        BUILDER.stage_package(core, se_input, vr_cache, output, "v3.18.0", include_se_ae=include_se_ae)
                    self.assertFalse(output.exists())

    def test_vr_only_package_still_requires_valid_vr_cache(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, _, vr_cache = self._inputs(root)
            path = vr_cache / BUILDER.CACHE_DIRECTORY / BUILDER.PACK_MANIFEST_FILE
            manifest = self._read_json(path)
            manifest["runtime"] = "SE"
            self._write_json(path, manifest)
            output = root / "staged"
            with self.assertRaisesRegex(SystemExit, "expected 'VR'"):
                BUILDER.stage_package(core, None, vr_cache, output, "v3.18.0", include_se_ae=False)
            self.assertFalse(output.exists())

    def test_patch_version_cache_labels(self) -> None:
        for label, valid in (("CSX 3.20.0-VR", True), ("CSX 3.20-VR", True),
                             ("CSX 3.20.x-VR", False), ("CSX 3.20.0.1-VR", False),
                             ("CSX 3.20.0-unknown", False)):
            with self.subTest(label=label), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                core, se_cache, vr_cache = self._inputs(root)
                for cache in (se_cache, vr_cache):
                    info = cache / BUILDER.CACHE_DIRECTORY / BUILDER.CACHE_INFO_FILE
                    info.write_text(info.read_text(encoding="utf-8").replace("CSX 3.18-VR", label), encoding="utf-8")
                output = root / "staged"
                if valid:
                    BUILDER.stage_package(core, se_cache, vr_cache, output, "3.20.0")
                    BUILDER.validate_staged_package(output, "3.20.0")
                else:
                    with self.assertRaisesRegex(SystemExit, "invalid shader cache PluginVersion"):
                        BUILDER.stage_package(core, se_cache, vr_cache, output, "3.20.0")
                    self.assertFalse(output.exists())

    def test_stages_one_page_two_managed_cache_fomod(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, se_cache, vr_cache = self._inputs(root)
            output = root / "staged"

            BUILDER.stage_package(core, se_cache, vr_cache, output, "v3.18.0")
            BUILDER.validate_staged_package(output, "v3.18.0")

            config = ET.parse(
                output / BUILDER.FOMOD_DIRECTORY / BUILDER.MODULE_CONFIG_FILE
            ).getroot()
            steps = config.findall("./installSteps/installStep")
            self.assertEqual(
                [step.get("name") for step in steps],
                ["Choose the Skyrim runtime"],
            )

            runtime_options = steps[0].findall(
                "./optionalFileGroups/group/plugins/plugin"
            )
            self.assertEqual(
                [option.get("name") for option in runtime_options],
                ["No prebuilt shader cache", "Skyrim SE/AE", "Skyrim VR"],
            )
            self.assertEqual(
                [
                    option.findtext("./conditionFlags/flag")
                    for option in runtime_options
                ],
                [BUILDER.RUNTIME_NONE, BUILDER.RUNTIME_SE_AE, BUILDER.RUNTIME_VR],
            )

            mappings = config.findall(
                "./conditionalFileInstalls/patterns/pattern/files/folder"
            )
            self.assertEqual(len(mappings), 2)
            self.assertEqual(
                {folder.get("destination") for folder in mappings},
                {BUILDER.CACHE_DIRECTORY},
            )
            for variant in BUILDER.CACHE_VARIANTS:
                self.assertTrue(
                    (
                        output
                        / variant.staging_directory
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

    def test_accepts_se_cache_with_the_universal_core_version(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, se_cache, vr_cache = self._inputs(root)
            cache = se_cache / BUILDER.CACHE_DIRECTORY
            self.assertIn(
                "PluginVersion = CSX 3.18-VR",
                (cache / BUILDER.CACHE_INFO_FILE).read_text(encoding="utf-8"),
            )
            self.assertEqual(
                self._read_json(cache / BUILDER.PACK_MANIFEST_FILE)["runtime"],
                "SE",
            )
            BUILDER.stage_package(core, se_cache, vr_cache, root / "staged", "v3.18.0")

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

    def test_cli_stages_each_runtime_selection(self) -> None:
        for include_se_ae in (False, True):
            with self.subTest(include_se_ae=include_se_ae), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                core, se_cache, vr_cache = self._inputs(root)
                output = root / "staged"
                args = [sys.executable, str(BUILDER_PATH), "--core", str(core), "--vr-cache", str(vr_cache),
                        "--output", str(output), "--version", "test"]
                args += ["--se-cache", str(se_cache)] if include_se_ae else ["--no-include-se-ae"]
                result = subprocess.run(args, capture_output=True, text=True)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                BUILDER.validate_staged_package(output, "test", include_se_ae)

    def test_rejects_retired_compatibility_records_before_publication(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, _, vr_cache = self._inputs(root)
            path = vr_cache / BUILDER.CACHE_DIRECTORY / BUILDER.PACK_MANIFEST_FILE
            manifest = self._read_json(path)
            manifest["compatibilityVariants"].append("legacy-horizon-fix")
            self._write_json(path, manifest)
            output = root / "staged"
            with self.assertRaisesRegex(SystemExit, "unknown"):
                BUILDER.stage_package(core, None, vr_cache, output, "test", include_se_ae=False)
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
        for runtime in (BUILDER.RUNTIME_SE_AE, BUILDER.RUNTIME_VR):
            for name, entries in invalid_entries.items():
                with self.subTest(runtime=runtime, mutation=name), tempfile.TemporaryDirectory() as temporary:
                    root = Path(temporary)
                    core, se_cache, vr_cache = self._inputs(root)
                    cache = (se_cache if runtime == BUILDER.RUNTIME_SE_AE else vr_cache) / BUILDER.CACHE_DIRECTORY
                    manifest_path = cache / BUILDER.PACK_MANIFEST_FILE
                    manifest = self._read_json(manifest_path)
                    manifest["optimizedRecordCount"] = len(entries)
                    manifest["files"]["Optimized.A.csxpack"]["recordCount"] = len(entries)
                    self._write_json(manifest_path, manifest)
                    contract.write_shader_pack(
                        cache / "Optimized.A.csxpack", 1, 1, entries, manifest["packSetId"]
                    )
                    with self.assertRaises(SystemExit):
                        BUILDER.stage_package(core, se_cache, vr_cache, root / "staged", "v3.18.0")
                    self.assertFalse((root / "staged").exists())

    def test_updated_pack_coverage_follows_runtime_generation_visibility(self) -> None:
        contract = BUILDER.SHADER_CACHE_CONTRACT
        first, second = self._cache_entries()
        for active_generation, fallback_generation, accepted in ((2, 1, True), (4, 1, False), (1, 0, False)):
            with self.subTest(active=active_generation, fallback=fallback_generation), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                core, se_cache, vr_cache = self._inputs(root)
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
                    BUILDER.stage_package(core, se_cache, vr_cache, root / "staged", "v3.18.0")
                else:
                    with self.assertRaises(SystemExit):
                        BUILDER.stage_package(core, se_cache, vr_cache, root / "staged", "v3.18.0")

    def test_rejects_nested_files_outside_the_managed_cache_layout(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, se_cache, vr_cache = self._inputs(root)
            extra = vr_cache / BUILDER.CACHE_DIRECTORY / "old" / "PackManifest.json"
            extra.parent.mkdir()
            extra.write_text("{}", encoding="utf-8")
            with self.assertRaisesRegex(SystemExit, "unexpected entries"):
                BUILDER.stage_package(core, se_cache, vr_cache, root / "staged", "v3.18.0")

    def test_rejects_cache_with_missing_managed_pack(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, se_cache, vr_cache = self._inputs(root)
            (vr_cache / BUILDER.CACHE_DIRECTORY / BUILDER.PACK_FILES[0]).unlink()
            with self.assertRaises(SystemExit):
                BUILDER.stage_package(
                    core,
                    se_cache,
                    vr_cache,
                    root / "staged",
                    "v3.18.0",
                )

    def test_rejects_pack_with_only_a_plausible_filename(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, se_cache, vr_cache = self._inputs(root)
            (vr_cache / BUILDER.CACHE_DIRECTORY / BUILDER.PACK_FILES[0]).write_bytes(
                b"pack"
            )
            with self.assertRaises(SystemExit):
                BUILDER.stage_package(
                    core, se_cache, vr_cache, root / "staged", "v3.18.0"
                )

    def test_rejects_legacy_manifest_as_a_seventh_root_file(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, se_cache, vr_cache = self._inputs(root)
            (vr_cache / BUILDER.CACHE_DIRECTORY / "Manifest.json").write_text(
                "{}", encoding="utf-8"
            )
            with self.assertRaises(SystemExit):
                BUILDER.stage_package(
                    core, se_cache, vr_cache, root / "staged", "v3.18.0"
                )

    def test_rejects_info_abi_that_does_not_match_core(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, se_cache, vr_cache = self._inputs(root)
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
                    core, se_cache, vr_cache, output, "v3.18.0"
                )
            message = str(caught.exception)
            self.assertIn(str(info_path), message)
            self.assertIn(self.SHADER_CACHE_ABI, message)
            self.assertIn("b" * 64, message)
            self.assertFalse(output.exists())

    def test_rejects_pack_manifest_abi_that_does_not_match_core(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, se_cache, vr_cache = self._inputs(root)
            cache = vr_cache / BUILDER.CACHE_DIRECTORY
            manifest_path = cache / BUILDER.PACK_MANIFEST_FILE
            manifest = self._read_json(manifest_path)
            manifest["shaderCacheABI"] = "b" * 64
            self._write_json(manifest_path, manifest)
            output = root / "staged"
            with self.assertRaises(SystemExit) as caught:
                BUILDER.stage_package(
                    core, se_cache, vr_cache, output, "v3.18.0"
                )
            message = str(caught.exception)
            self.assertIn(str(manifest_path), message)
            self.assertIn(self.SHADER_CACHE_ABI, message)
            self.assertIn("b" * 64, message)
            self.assertFalse(output.exists())

    def test_rejects_runtime_cache_roots_in_the_wrong_slots(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, se_cache, vr_cache = self._inputs(root)
            cases = (
                ("swapped", vr_cache, se_cache),
                ("both-se", se_cache, se_cache),
                ("both-vr", vr_cache, vr_cache),
            )
            for name, se_input, vr_input in cases:
                with self.subTest(name=name):
                    output = root / f"staged-{name}"
                    with self.assertRaises(SystemExit) as caught:
                        BUILDER.stage_package(
                            core, se_input, vr_input, output, "v3.18.0"
                        )
                    message = str(caught.exception)
                    self.assertIn("expected", message)
                    self.assertIn("observed", message)
                    self.assertFalse(output.exists())

    def test_staged_validation_rejects_wrong_runtime_cache(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, se_cache, vr_cache = self._inputs(root)
            output = root / "staged"
            BUILDER.stage_package(core, se_cache, vr_cache, output, "v3.18.0")
            manifest_path = (
                output
                / BUILDER.CACHE_VARIANTS[0].staging_directory
                / BUILDER.CACHE_DIRECTORY
                / BUILDER.PACK_MANIFEST_FILE
            )
            manifest = self._read_json(manifest_path)
            manifest["runtime"] = "SE"
            self._write_json(manifest_path, manifest)
            with self.assertRaises(SystemExit) as caught:
                BUILDER.validate_staged_package(output, "v3.18.0")
            message = str(caught.exception)
            self.assertIn(str(manifest_path), message)
            self.assertIn("expected 'VR'", message)
            self.assertIn("observed 'SE'", message)

    def test_rejects_missing_or_malformed_core_manifest_before_staging(self) -> None:
        mutations = (
            ("missing", None),
            ("malformed", "{"),
            ("missing-abi", json.dumps({"identity": {}})),
        )
        for name, contents in mutations:
            with self.subTest(name=name), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                core, se_cache, vr_cache = self._inputs(root)
                manifest_path = core / BUILDER.CORE_BUILD_MANIFEST
                if contents is None:
                    manifest_path.unlink()
                else:
                    manifest_path.write_text(contents, encoding="utf-8")
                output = root / "staged"
                with self.assertRaises(SystemExit):
                    BUILDER.stage_package(
                        core, se_cache, vr_cache, output, "v3.18.0"
                    )
                self.assertFalse(output.exists())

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
                core, se_cache, vr_cache = self._inputs(root)
                manifest_path = core / BUILDER.CORE_BUILD_MANIFEST
                manifest_path.write_text(
                    json.dumps({"identity": {"shaderCache": {"abiId": value}}}),
                    encoding="utf-8",
                )
                output = root / "staged"
                with self.assertRaises(SystemExit) as caught:
                    BUILDER.stage_package(
                        core, se_cache, vr_cache, output, "v3.18.0"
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
            core, se_cache, vr_cache = self._inputs(root)
            output = root / "staged"
            with mock.patch.object(
                BUILDER,
                "validate_staged_package",
                side_effect=SystemExit("post-copy rejection"),
            ):
                with self.assertRaisesRegex(SystemExit, "post-copy rejection"):
                    BUILDER.stage_package(
                        core, se_cache, vr_cache, output, "v3.18.0"
                    )
            self.assertFalse(output.exists())

    def test_preserves_staging_tree_when_output_acquisition_loses_race(self) -> None:
        for include_se_ae in (False, True):
            with self.subTest(include_se_ae=include_se_ae), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                core, se_cache, vr_cache = self._inputs(root)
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
                        se_cache if include_se_ae else None,
                        vr_cache,
                        output,
                        "v3.18.0",
                        include_se_ae=include_se_ae,
                    )

                self.assertEqual(marker.read_bytes(), b"owned elsewhere")

    def test_rejects_residual_loose_compiled_shader(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, se_cache, vr_cache = self._inputs(root)
            loose = vr_cache / BUILDER.CACHE_DIRECTORY / "Water" / "1.pso"
            loose.parent.mkdir()
            loose.write_bytes(b"legacy")
            with self.assertRaises(SystemExit):
                BUILDER.stage_package(
                    core, se_cache, vr_cache, root / "staged", "v3.18.0"
                )

    def test_rejects_pack_manifest_for_another_runtime(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, se_cache, vr_cache = self._inputs(root)
            manifest_path = (
                vr_cache / BUILDER.CACHE_DIRECTORY / BUILDER.PACK_MANIFEST_FILE
            )
            manifest = self._read_json(manifest_path)
            manifest["runtime"] = "SE"
            self._write_json(manifest_path, manifest)
            output = root / "staged"
            with self.assertRaises(SystemExit) as caught:
                BUILDER.stage_package(
                    core, se_cache, vr_cache, output, "v3.18.0"
                )
            message = str(caught.exception)
            self.assertIn(str(manifest_path), message)
            self.assertIn("expected 'VR'", message)
            self.assertIn("observed 'SE'", message)
            self.assertFalse(output.exists())

    def test_rejects_manifest_count_not_present_in_pack(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, se_cache, vr_cache = self._inputs(root)
            manifest_path = (
                vr_cache / BUILDER.CACHE_DIRECTORY / BUILDER.PACK_MANIFEST_FILE
            )
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
            manifest["optimizedRecordCount"] = 1
            manifest_path.write_text(json.dumps(manifest), encoding="utf-8")
            with self.assertRaises(SystemExit):
                BUILDER.stage_package(
                    core, se_cache, vr_cache, root / "staged", "v3.18.0"
                )

    def test_rejects_pack_set_mismatch(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, se_cache, vr_cache = self._inputs(root)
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
                    core, se_cache, vr_cache, root / "staged", "v3.18.0"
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
                _, _, vr_cache = self._inputs(root)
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
            core, se_cache, vr_cache = self._inputs(root)
            output = root / "staged"
            output.mkdir()
            with self.assertRaises(SystemExit):
                BUILDER.stage_package(
                    core,
                    se_cache,
                    vr_cache,
                    output,
                    "v3.18.0",
                )

    def test_se_only_installer_excludes_vr(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, se_cache, _ = self._inputs(root)
            self._write_cache(se_cache / BUILDER.CACHE_DIRECTORY, BUILDER.RUNTIME_SE_AE,
                              self.SHADER_CACHE_ABI)
            output = root / "staged"
            BUILDER.stage_package(core, se_cache, None, output, "v3.18.0",
                                  include_vr=False)
            BUILDER.validate_staged_package(output, "v3.18.0", True, False)
            self.assertFalse((output / "ShaderCache-VR").exists())
            config = ET.parse(output / "fomod/ModuleConfig.xml")
            self.assertEqual([item.get("name") for item in config.findall(".//plugin")],
                             ["No prebuilt shader cache", "Skyrim SE/AE"])

    def test_cli_rejects_empty_or_inconsistent_runtime_selection(self) -> None:
        base = ["--core", "core", "--output", "output", "--version", "test"]
        with self.assertRaises(SystemExit):
            BUILDER.parse_args([*base, "--no-include-vr", "--no-include-se-ae"])
        with self.assertRaises(SystemExit):
            BUILDER.parse_args([*base, "--se-cache", "se", "--vr-cache", "vr", "--no-include-vr"])
        args = BUILDER.parse_args([*base, "--se-cache", "se", "--no-include-vr"])
        self.assertIsNone(args.vr_cache)

    def test_explicit_no_cache_installer_preserves_core_without_choices(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, _, _ = self._inputs(root)
            output = root / "staged"
            result = subprocess.run(
                [sys.executable, str(BUILDER_PATH), "--core", str(core),
                 "--output", str(output), "--version", "test", "--no-shader-cache"],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            BUILDER.validate_staged_package(output, "test", False, False)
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
                        BUILDER.validate_staged_package(output, "test", False, False)
                    config.getroot().remove(node)

    def test_no_cache_mode_rejects_cache_inputs_and_embedded_payloads(self) -> None:
        base = ["--core", "core", "--output", "output", "--version", "test", "--no-shader-cache"]
        for flag in ("--se-cache", "--vr-cache"):
            with self.subTest(flag=flag), mock.patch("sys.stderr", new_callable=io.StringIO):
                with self.assertRaises(SystemExit):
                    BUILDER.parse_args([*base, flag, "cache"])
        for cache_path in ("ShaderCache", "nested/shadercache", "ShaderCache-VR"):
            with self.subTest(cache_path=cache_path), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                core, _, _ = self._inputs(root)
                (core / cache_path).mkdir(parents=True)
                with self.assertRaisesRegex(SystemExit, "no-cache FOMOD"):
                    BUILDER.stage_package(core, None, None, root / "staged", "test",
                                          include_se_ae=False, include_vr=False)
                self.assertFalse((root / "staged").exists())

    def test_no_cache_mode_keeps_plugin_and_manifest_validation(self) -> None:
        for relative in (BUILDER.PLUGIN_DLL, BUILDER.CORE_BUILD_MANIFEST):
            with self.subTest(relative=relative), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                core, _, _ = self._inputs(root)
                (core / relative).unlink()
                with self.assertRaises(SystemExit):
                    BUILDER.stage_package(core, None, None, root / "staged", "test",
                                          include_se_ae=False, include_vr=False)
                self.assertFalse((root / "staged").exists())

    def test_refuses_staging_inside_an_input_tree(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            core, se_cache, vr_cache = self._inputs(root)
            with self.assertRaises(SystemExit):
                BUILDER.stage_package(
                    core,
                    se_cache,
                    vr_cache,
                    core / "staged",
                    "v3.18.0",
                )


    def test_cache_only_stages_each_runtime_without_core(self) -> None:
        for include_se, include_vr in ((False, True), (True, False), (True, True)):
            with self.subTest(se=include_se, vr=include_vr), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                se = root / "se" if include_se else None
                vr = root / "vr" if include_vr else None
                for cache, runtime in ((se, BUILDER.RUNTIME_SE_AE), (vr, BUILDER.RUNTIME_VR)):
                    if cache is not None:
                        self._write_cache(cache / "ShaderCache", runtime, BUILDER.cache_shader_abi())
                output = root / "staged"
                BUILDER.stage_cache_only_package(se, vr, output, "test", include_se_ae=include_se, include_vr=include_vr)
                BUILDER.validate_cache_only_package(output, "test", include_se, include_vr)
                self.assertFalse((output / "Core").exists())
                self.assertFalse(list(output.rglob("*.dll")))
                config = ET.parse(output / "fomod/ModuleConfig.xml")
                required = config.findall("./requiredInstallFiles/folder")
                self.assertTrue(any(f.get("source") == "Licenses" for f in required))
                if include_vr != include_se:
                    self.assertIsNone(config.find("installSteps"))
                    runtime = "VR" if include_vr else "SE-AE"
                    self.assertTrue(any(f.get("source") == f"ShaderCache-{runtime}/ShaderCache" and f.get("destination") == "ShaderCache" for f in required))
                else:
                    choices = config.findall("./installSteps/installStep/optionalFileGroups/group/plugins/plugin")
                    self.assertEqual(len(choices), 2)
                    self.assertTrue(all(c.findtext("./conditionFlags/flag") != "None" for c in choices))

    def test_cache_only_rejects_modified_payloads_and_mappings(self) -> None:
        for change in ("Core/file.txt", "fomod/extra.exe", "ShaderCache-VR/extra.txt", "Licenses/COPYING", "mapping"):
            with self.subTest(change=change), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                vr = root / "vr"
                self._write_cache(vr / "ShaderCache", BUILDER.RUNTIME_VR, BUILDER.cache_shader_abi())
                output = root / "staged"
                BUILDER.stage_cache_only_package(None, vr, output, "test", include_se_ae=False, include_vr=True)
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
                    BUILDER.validate_cache_only_package(output, "test", False, True)

    def test_cache_only_rejects_invalid_input_before_creating_output(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            vr = root / "vr"
            self._write_cache(vr / "ShaderCache", BUILDER.RUNTIME_VR, self.SHADER_CACHE_ABI)
            output = root / "staged"
            with self.assertRaises(SystemExit):
                BUILDER.stage_cache_only_package(None, vr, output, "test", include_se_ae=False, include_vr=True)
            self.assertFalse(output.exists())

    def test_cache_only_cleans_failed_copy_without_replacing_existing_output(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            vr = root / "vr"
            self._write_cache(vr / "ShaderCache", BUILDER.RUNTIME_VR, BUILDER.cache_shader_abi())
            output = root / "staged"
            with mock.patch.object(BUILDER.shutil, "copytree", side_effect=OSError("failed copy")):
                with self.assertRaises(OSError):
                    BUILDER.stage_cache_only_package(None, vr, output, "test", include_se_ae=False, include_vr=True)
            self.assertFalse(output.exists())
            output.mkdir()
            marker = output / "user-file"
            marker.write_bytes(b"preserved")
            with self.assertRaises(SystemExit):
                BUILDER.stage_cache_only_package(None, vr, output, "test", include_se_ae=False, include_vr=True)
            self.assertEqual(marker.read_bytes(), b"preserved")

    def test_cache_only_cli_rejects_core_and_no_cache_modes(self) -> None:
        common = ["--cache-only", "--vr-cache", "vr", "--no-include-se-ae", "--output", "stage", "--version", "test"]
        self.assertTrue(BUILDER.parse_args(common).cache_only)
        for extra in (["--core", "core"], ["--no-shader-cache"]):
            with self.subTest(extra=extra), mock.patch("sys.stderr", new_callable=io.StringIO):
                with self.assertRaises(SystemExit) as raised:
                    BUILDER.parse_args(common + extra)
                self.assertEqual(raised.exception.code, 2)


if __name__ == "__main__":
    unittest.main()
