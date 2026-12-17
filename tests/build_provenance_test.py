from __future__ import annotations

import importlib.util
import itertools
import json
import os
import shutil
import subprocess
import tempfile
import sys
import unittest
from unittest.mock import patch
from pathlib import Path


ROOT = Path(__file__).resolve().parent.parent
SPEC = importlib.util.spec_from_file_location(
    "build_provenance", ROOT / "tools/build_provenance.py"
)
assert SPEC and SPEC.loader
PROVENANCE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(PROVENANCE)


class BuildProvenanceTests(unittest.TestCase):
    @unittest.skipUnless(os.name == "nt", "Windows DLL version resources")
    def test_version_resource_tracks_embedded_identity(self) -> None:
        tool_names = ("rc.exe", "link.exe", "cl.exe", "pwsh")
        if not all(shutil.which(name) for name in tool_names):
            self.skipTest("MSVC, Windows SDK and PowerShell tools are required")

        def run_tool(*args: str) -> str:
            result = subprocess.run(args, capture_output=True, text=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            return result.stdout

        template = (ROOT / "cmake/Version.rc.in").read_text(encoding="utf-8")
        with tempfile.TemporaryDirectory(prefix="csx-version-resource-") as temporary:
            root = Path(temporary)
            readback = root / "read-version.ps1"
            readback.write_text(
                'param([string] $DllPath)\n'
                '$ErrorActionPreference = "Stop"\n'
                '$version = [Diagnostics.FileVersionInfo]::GetVersionInfo($DllPath)\n'
                '$version | Select-Object FileVersion, ProductVersion | ConvertTo-Json -Compress\n',
                encoding="utf-8",
            )
            for runtime in ("SE", "VR"):
                for dirty, append_commit in itertools.product((False, True), repeat=2):
                    with self.subTest(runtime=runtime, dirty=dirty, append_commit=append_commit):
                        commit = ("b" if dirty else "a") * 40
                        build_id = PROVENANCE.sha256_bytes(f"{runtime}:{dirty}".encode())
                        manifest = {
                            "buildId": build_id,
                            "identity": {
                                "source": {"commit": commit, "dirty": dirty},
                                "shaderCache": {"abiId": "c" * 64},
                                "build": {"configuration": "Release", "options": {
                                    "CSX_APPEND_COMMIT": "1" if append_commit else "0",
                                }},
                            },
                            "sourceDisplay": {"describe": f"test-{commit}"},
                        }
                        PROVENANCE.write_if_changed(
                            root / "BuildProvenance.generated.h", PROVENANCE.render_header(manifest)
                        )
                        resource = template
                        for key, value in {
                            "PROJECT_VERSION_MAJOR": "3", "PROJECT_VERSION_MINOR": "21",
                            "PROJECT_VERSION_PATCH": "0", "PROJECT_VERSION": "3.21.0",
                            "PROJECT_NAME": "CommunityShaders", "PROJECT_DESCRIPTION": "CSX",
                            "CSX_BUILD_LABEL": f"CSX 3.21.0-{runtime}",
                        }.items():
                            resource = resource.replace(f"@{key}@", value)
                        self.assertNotIn("@", resource)
                        (root / "version.rc").write_text(resource, encoding="utf-8")
                        run_tool("rc.exe", "/nologo", "/i", str(root), "/fo", str(root / "version.res"), str(root / "version.rc"))
                        artifact = root / "version.dll"
                        run_tool("link.exe", "/nologo", "/dll", "/noentry", "/machine:x64", f"/out:{artifact}", str(root / "version.res"))

                        metadata = json.loads(run_tool("pwsh", "-NoProfile", "-File", str(readback), str(artifact)))
                        self.assertEqual(PROVENANCE.windows_file_version(artifact), "3.21.0.0")
                        suffix = f" ({commit[:11]}{'-dirty' if dirty else ''})" if append_commit else ""
                        self.assertEqual(metadata["ProductVersion"], f"CSX 3.21.0-{runtime}{suffix}")
                        self.assertEqual(
                            metadata["FileVersion"],
                            f"3.21.0.0 [CSX commit={commit}; Build ID={build_id}; "
                            f"source={'dirty' if dirty else 'clean'}]",
                        )
                        source = root / "header.cpp"
                        source.write_text(
                            '#include "BuildProvenance.generated.h"\n'
                            'using namespace std::literals;\n'
                            f'static_assert("CSX" CSX_BUILD_COMMIT_SUFFIX ""sv == "CSX{suffix}");\n'
                            f'static_assert(CSX::EmbeddedBuildProvenance::BUILD_ID == "{build_id}");\n'
                            f'static_assert(CSX::EmbeddedBuildProvenance::SOURCE_COMMIT == "{commit}");\n'
                            f'static_assert(CSX::EmbeddedBuildProvenance::SOURCE_DIRTY == {str(dirty).lower()});\n',
                            encoding="utf-8",
                        )
                        run_tool("cl.exe", "/nologo", "/std:c++20", "/WX", "/c", f"/Fo{root / 'header.obj'}", str(source))

    @unittest.skipUnless(os.name == "nt", "Windows executable version metadata")
    def test_executable_version_is_read_from_file(self) -> None:
        actual = PROVENANCE.windows_file_version(Path(sys.executable))
        self.assertEqual(tuple(map(int, actual.split('.')[:2])), sys.version_info[:2])
        with self.assertRaises(OSError):
            PROVENANCE.windows_file_version(Path(sys.executable).with_name('missing-csx-compiler.exe'))

    @unittest.skipUnless(os.name == "nt", "MSVC is a Windows toolchain")
    def test_msvc_update_replaces_stale_cmake_version_and_fails_closed(self) -> None:
        with patch.object(PROVENANCE, 'windows_file_version', return_value='19.51.36256.0'):
            self.assertEqual(PROVENANCE.compiler_version('MSVC', '19.51.36248.0', 'cl.exe'), '19.51.36256.0')
        with patch.object(PROVENANCE, 'windows_file_version', side_effect=OSError('unreadable compiler')):
            with self.assertRaisesRegex(OSError, 'unreadable compiler'):
                PROVENANCE.compiler_version('MSVC', '19.51.36248.0', 'cl.exe')

    def test_other_compilers_keep_their_configured_version(self) -> None:
        with patch.object(PROVENANCE, 'windows_file_version', side_effect=AssertionError('unexpected Windows query')):
            self.assertEqual(PROVENANCE.compiler_version('Clang', '20.1.0', 'clang++'), '20.1.0')

    def test_canonical_identity_is_order_independent(self) -> None:
        left = {"z": [3, 2, 1], "a": {"second": 2, "first": 1}}
        right = {"a": {"first": 1, "second": 2}, "z": [3, 2, 1]}
        self.assertEqual(
            PROVENANCE.sha256_bytes(PROVENANCE.canonical_bytes(left)),
            PROVENANCE.sha256_bytes(PROVENANCE.canonical_bytes(right)),
        )

    def test_shader_cache_abi_is_runtime_neutral_and_explicit(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            contract = root / "config/shader-cache-abi.json"
            contract.parent.mkdir(parents=True)
            contract.write_text('{"schemaVersion":1,"globalAbi":"one"}\n', encoding="utf-8")
            unrelated = root / "src/ShaderCache.cpp"
            unrelated.parent.mkdir(parents=True)
            unrelated.write_text("first implementation\n", encoding="utf-8")

            first = PROVENANCE.shader_contract_identity(
                root, ["config/shader-cache-abi.json"]
            )
            self.assertNotIn("runtime", first)
            unrelated.write_text("second implementation\n", encoding="utf-8")
            second = PROVENANCE.shader_contract_identity(
                root, ["config/shader-cache-abi.json"]
            )
            self.assertEqual(first, second)

            contract.write_text('{"schemaVersion":1,"globalAbi":"two"}\n', encoding="utf-8")
            third = PROVENANCE.shader_contract_identity(
                root, ["config/shader-cache-abi.json"]
            )
            self.assertNotEqual(first, third)

    def test_finalize_binds_exact_artifact_and_verify_rejects_change(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            artifact = root / "CommunityShaders.dll"
            artifact.write_bytes(b"first artifact")
            identity = {"shaderCache": {"contract": {"schemaVersion": 1}}}
            manifest = {
                "schema": PROVENANCE.SCHEMA,
                "schemaVersion": PROVENANCE.SCHEMA_VERSION,
                "buildId": PROVENANCE.sha256_bytes(
                    PROVENANCE.canonical_bytes(identity)
                ),
                "identity": identity,
            }
            manifest["identity"]["shaderCache"]["abiId"] = (
                PROVENANCE.sha256_bytes(
                    PROVENANCE.canonical_bytes(
                        manifest["identity"]["shaderCache"]["contract"]
                    )
                )
            )
            # Build ID covers the completed identity, including shader ABI.
            manifest["buildId"] = PROVENANCE.sha256_bytes(
                PROVENANCE.canonical_bytes(manifest["identity"])
            )
            base = root / "base.json"
            final = root / "CSX.BuildManifest.json"
            base.write_text(json.dumps(manifest), encoding="utf-8")

            args = type(
                "Args",
                (),
                {"base_manifest": base, "artifact": artifact, "output_manifest": final},
            )()
            self.assertEqual(PROVENANCE.finalize(args), 0)
            recorded = json.loads(final.read_text(encoding="utf-8"))
            self.assertEqual(recorded["artifact"]["sha256"], PROVENANCE.sha256_file(artifact))

            artifact.write_bytes(b"different artifact")
            verify_args = type(
                "Args", (), {"manifest": final, "artifact": artifact}
            )()
            with self.assertRaises(ValueError):
                PROVENANCE.verify(verify_args)

    def test_dirty_digest_changes_with_untracked_content(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            subprocess.run(["git", "init", "-q", str(root)], check=True)
            subprocess.run(
                ["git", "-C", str(root), "config", "user.email", "test@example.invalid"],
                check=True,
            )
            subprocess.run(
                ["git", "-C", str(root), "config", "user.name", "Test"], check=True
            )
            tracked = root / "tracked.txt"
            tracked.write_text("tracked", encoding="utf-8")
            subprocess.run(["git", "-C", str(root), "add", "tracked.txt"], check=True)
            subprocess.run(["git", "-C", str(root), "commit", "-qm", "base"], check=True)
            self.assertFalse(PROVENANCE.working_tree_state(root)[0])

            extra = root / "extra.txt"
            extra.write_text("one", encoding="utf-8")
            first = PROVENANCE.working_tree_state(root)
            extra.write_text("two", encoding="utf-8")
            second = PROVENANCE.working_tree_state(root)
            self.assertTrue(first[0])
            self.assertNotEqual(first[1], second[1])

    def test_clean_rejection_identifies_untracked_source_path(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            subprocess.run(["git", "init", "-q", str(root)], check=True)
            extra = root / "runner-generated.txt"
            extra.write_text("generated", encoding="utf-8")

            diagnostic = PROVENANCE.explain_unclean_provenance(root, True, [])

            self.assertIn("source status:", diagnostic)
            self.assertIn("?? runner-generated.txt", diagnostic)


if __name__ == "__main__":
    unittest.main()
