"""Exercise release allocation refusals and the CMake version handshake."""

import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import csx_release as release


class ReleaseTests(unittest.TestCase):
    def planned(self, expected="3.19.2", tags=None, dirty=False, core=(3, 19)):
        existing = tags or ["csx3.19.1"]

        def git(*args):
            if args[0] == "status":
                return " M changed" if dirty else ""
            if args[0] == "tag":
                return "\n".join(existing)
            if args == ("rev-parse", "HEAD"):
                return "a" * 40
            self.fail(f"Unexpected git request: {args}")

        with patch.object(release, "git", side_effect=git), patch.object(release, "core_line", return_value=core):
            return release.plan(expected)

    def test_next_patch(self):
        self.assertEqual(self.planned(), {"version": "3.19.2", "tag": "csx3.19.2",
                                        "base": "csx3.19.1", "source": "a" * 40})

    def test_refuse_dirty_missing_baseline_or_existing_release(self):
        for options in ({"dirty": True}, {"tags": ["csx3.18.9"]},
                        {"tags": ["csx3.19.1", "csx3.19.2"]},
                        {"tags": ["csx3.19.1", "csx3.19.3"]}):
            with self.subTest(options=options), self.assertRaises(ValueError):
                self.planned(**options)

    def test_refuse_version_injection_skipped_patch_and_line_change(self):
        for value in ("", "3.19.02", "3.19.2\ntag=bad", "3.19.2-rc.1",
                      "3.19.4", "3.20.0", "3.19.65536"):
            with self.subTest(value=value), self.assertRaises(ValueError):
                self.planned(value)

    def test_numeric_baseline_order(self):
        result = self.planned("3.19.11", tags=["csx3.19.9", "csx3.19.10", "csx3.19-PR16"])
        self.assertEqual(result["base"], "csx3.19.10")

    def test_first_release_on_next_minor_line(self):
        for expected, baseline, core in (
            ("3.20.0", "csx3.19.2", (3, 20)),
            ("3.21.0", "csx3.20.1", (3, 21)),
            ("3.22.0", "csx3.21.3", (3, 22)),
        ):
            with self.subTest(expected=expected):
                result = self.planned(expected, tags=["csx3.18.9", baseline], core=core)
                self.assertEqual(result["base"], baseline)
                self.assertEqual(result["tag"], f"csx{expected}")
        for value, core in (("3.20.1", (3, 20)), ("3.21.0", (3, 21)), ("4.0.0", (4, 0))):
            with self.subTest(value=value), self.assertRaises(ValueError):
                self.planned(value, tags=["csx3.19.2"], core=core)
        with self.assertRaises(ValueError):
            self.planned("3.20.0", tags=["csx3.19.2", "csx3.20.0"], core=(3, 20))

    def test_cmake_versions_and_refusals(self):
        with tempfile.TemporaryDirectory() as temporary:
            script = Path(temporary) / "version.cmake"
            script.write_text(
                f'include("{(ROOT / "cmake/ReleaseVersion.cmake").as_posix()}")\n'
                'csx_resolve_release_version("${RELEASE}" "${CORE}" version label)\n'
                'if(NOT version STREQUAL RELEASE OR NOT label STREQUAL EXPECTED_LABEL)\n'
                '  message(FATAL_ERROR "Version or display label mismatch")\nendif()\n',
                encoding="utf-8",
            )
            for value, core, valid in (
                ("3.19.2", "3.19-VR", True), ("3.15.7", "3.15-SE", True),
                ("3.20.0", "3.20-VR", True), ("3.21.0", "3.21-VR", True),
                ("3.21.1", "3.21-VR", True),
                ("3.22.0", "3.22-VR", True), ("3.21.3", "3.22-VR", False),
                ("3.20.1", "3.21-VR", False),
                ("3.19.2", "3.15-SE", False), ("03.19.2", "3.19-VR", False),
                ("3.19.2-rc.1", "3.19-VR", False), ("3.19.65536", "3.19-VR", False),
            ):
                with self.subTest(value=value, core=core):
                    result = subprocess.run(
                        ["cmake", f"-DRELEASE={value}", f"-DCORE={core}",
                         f"-DEXPECTED_LABEL={value}-{core.rsplit('-', 1)[-1]}", "-P", str(script)],
                        text=True, capture_output=True,
                    )
                    self.assertEqual(result.returncode == 0, valid, result.stdout + result.stderr)

    def test_vr_presets_share_the_release_line(self):
        presets = json.loads((ROOT / "CMakePresets.json").read_text(encoding="utf-8"))
        variables = {p["name"]: p.get("cacheVariables", {}) for p in presets["configurePresets"]}
        versions = json.loads((ROOT / "version/local-build.json").read_text(encoding="utf-8"))
        line = variables["ALL"]["CSX_VERSION"]
        self.assertEqual(versions[line], "3.22.0")
        for name in ("VR", "PRE-AE", "ALL-VS2022"):
            with self.subTest(preset=name):
                self.assertEqual(variables[name]["CSX_VERSION"], line)

    def test_local_versions_metadata_and_reconfiguration(self):
        version_setup = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8").split("\nproject(", 1)[0]
        # Metadata-only probes do not need the compiler/toolchain's CMake minimum.
        version_setup = "cmake_minimum_required(VERSION 3.20)\n" + version_setup.split("\n", 1)[1]
        version_setup = version_setup.replace("${CMAKE_CURRENT_LIST_DIR}/cmake/", f"{ROOT.as_posix()}/cmake/")
        with tempfile.TemporaryDirectory() as temporary:
            source = Path(temporary) / "source"
            build = Path(temporary) / "build"
            (source / "version").mkdir(parents=True)
            manifest = source / "version/local-build.json"
            manifest.write_bytes((ROOT / "version/local-build.json").read_bytes())

            def configure(*arguments):
                return subprocess.run(
                    ["cmake", "-G", "Ninja", "-S", str(source), "-B", str(build),
                     "-DCSX_RELEASE_VERSION=", "-DCSX_TEST_BUILD=", *arguments],
                    text=True, capture_output=True,
                )

            # Start with the cache of a previously configured local VR build.
            (source / "CMakeLists.txt").write_text(
                'cmake_minimum_required(VERSION 3.20)\nproject(VersionProbe VERSION 3.21.3 LANGUAGES NONE)\n',
                encoding="utf-8",
            )
            result = configure("-DCSX_VERSION:STRING=3.21-VR")
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            (source / "CMakeLists.txt").write_text(
                version_setup + '\nproject(VersionProbe VERSION "${_CSX_PROJECT_VERSION}" LANGUAGES NONE)\n'
                'file(WRITE "${CMAKE_BINARY_DIR}/labels.txt" "${PROJECT_VERSION}|${CSX_PLUGIN_VERSION}|${CSX_BUILD_LABEL}")\n'
                f'configure_file("{ROOT.as_posix()}/cmake/Plugin.h.in" "${{CMAKE_BINARY_DIR}}/Plugin.h" @ONLY)\n'
                f'configure_file("{ROOT.as_posix()}/cmake/Version.rc.in" "${{CMAKE_BINARY_DIR}}/Version.rc" @ONLY)\n',
                encoding="utf-8",
            )

            local = "3.22.0|CSX 3.22.0-VR|CSX 3.22.0-VR"
            custom = "3.23.0|CSX 3.23.0-VR|CSX 3.23.0-VR"
            for arguments, expected in (
                ([], local),
                (["-DCSX_VERSION=3.15-SE"], "3.15.0|CSX 3.15.0-SE|CSX 3.15.0-SE"),
                (["-UCSX_VERSION"], local),
                (["-DCSX_VERSION=3.23-VR"], custom),
                ([], custom),
                (["-DCSX_VERSION=3.22-VR", "-DCSX_RELEASE_VERSION=3.22.2"], "3.22.2|CSX 3.22.2-VR|CSX 3.22.2-VR"),
                (["-DCSX_TEST_BUILD=RC218-2026-09-07"], "3.22.0|CSX 3.22.0-VR|CSX 3.22-VR RC218 (2026-09-07)"),
                ([], local),
            ):
                with self.subTest(arguments=arguments):
                    result = configure(*arguments)
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                    self.assertEqual((build / "labels.txt").read_text(encoding="utf-8"), expected)
                    numeric, plugin, label = expected.split("|")
                    header = (build / "Plugin.h").read_text(encoding="utf-8")
                    self.assertIn(f'FORK_VERSION = "{label}" CSX_BUILD_COMMIT_SUFFIX', header)
                    self.assertIn('BUILD_LABEL = FORK_VERSION;', header)
                    self.assertIn('MENU_TITLE = BUILD_LABEL;', header)
                    self.assertIn(f'VERSION_LABEL = "{plugin}"', header)
                    resource = (build / "Version.rc").read_text(encoding="utf-8")
                    self.assertIn(f'FILEVERSION {numeric.replace(".", ", ")}, 0', resource)
                    self.assertIn(f'"FileVersion", "{numeric}.0"', resource)
                    self.assertIn(f'"ProductVersion", "{label}"', resource)

            manifest.write_text(json.dumps({"3.22-VR": "3.22.1"}), encoding="utf-8")
            result = subprocess.run(["cmake", "--build", str(build)], text=True, capture_output=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertEqual((build / "labels.txt").read_text(encoding="utf-8"),
                             "3.22.1|CSX 3.22.1-VR|CSX 3.22.1-VR")

            for content in ('{', '[]', *(
                json.dumps({"3.22-VR": value})
                for value in ("", "3.22.01", "3.22.1-rc.1", "3.22.65536", "3.21.3", 1, None)
            )):
                with self.subTest(manifest=content):
                    manifest.write_text(content, encoding="utf-8")
                    result = configure()
                    self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
            manifest.unlink()
            result = configure()
            self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
