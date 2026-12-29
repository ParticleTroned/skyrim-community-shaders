"""Captured compiler inputs retain runtime identity and descriptor aliases."""
import copy
import json
from pathlib import Path
import sys
import tempfile
import unittest
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import captured_shader_cache as captures
import standalone_shader_cache as standalone
import terrain_shader_cache as terrain

class CaptureTests(unittest.TestCase):
    def data(self):
        return {"version": 1, "runtime": "VR", "engine": [{"source": "Lighting.hlsl", "profile": "ps_5_0",
                "entry": "Lighting:Pixel:1", "defines": [["VR", ""], ["PSHADER", ""], ["A", ""]]}], "standalone": []}

    def load(self, value):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "capture.json"
            path.write_text(json.dumps(value), encoding="utf-8")
            return captures.load_manifest(path)

    def test_depth_values_match_runtime_factories_and_helper_fallback(self):
        for source in ("TerrainLighting.hlsl", "TerrainDecalLighting.hlsl", "TerrainUtility.hlsl", "TerrainDecalUtility.hlsl"):
            value = "1" if "Utility" in source else ""
            projected = captures.depth_defines("TerrainTessellation/" + source, [("VR", ""), ("REVERSE_Z", value)], True)
            self.assertEqual(projected[-1], ("REVERSE_Z", value))
            record = {"shader": source, "profile": "hs_5_0", "entryPoint": "TerrainHS", "flags": standalone.RELEASE_FLAGS,
                      "defines": [["VR", ""], ["HULLSHADER", ""], ["WINPC", ""], ["DX11", ""], ["REVERSE_Z", value]]}
            terrain.parse_manifest({"version": 1, "permutations": [record]})
            task = terrain.release_requests([record], "VR", {"TerrainTessellation": True, "ReverseZ": True}, reverse_z_enabled=True)[0]
            self.assertEqual(task["defines"][-1], ("REVERSE_Z", value))
        self.assertEqual(captures.depth_defines("Lighting.hlsl", [], True, engine=True), [("REVERSE_Z", "")])
        self.assertEqual(captures.depth_defines("Utility.hlsl", [], True, engine=True), [("REVERSE_Z", "1")])

    def test_colliding_descriptors_are_separate_and_duplicates_are_reused(self):
        data = self.data()
        other = copy.deepcopy(data["engine"][0]);other["defines"].append(["B", ""])
        data["engine"].extend([other, copy.deepcopy(other)])
        batches = captures.engine_batches(self.load(data), "VR", [], reverse_z_enabled=False)
        self.assertEqual(len(batches), 2)
        self.assertEqual(len(captures.engine_batches(self.load(data), "VR", [("Lighting.hlsl", "PSHADER", "Lighting:Pixel:1", ["VR=", "PSHADER=", "A="])], reverse_z_enabled=False)), 1)

    def test_invalid_or_developer_inputs_fail_before_compilation(self):
        for field, value in (("source", "../Lighting.hlsl"), ("profile", "hs_5_0"), ("entry", "Lighting:Pixel:INVALID"),
                             ("defines", [["VR", ""], ["PSHADER", ""], ["D3DCOMPILE_DEBUG", ""]]),
                             ("defines", [["PSHADER", ""]]), ("defines", [["VR", ""], ["VSHADER", ""]])):
            with self.subTest(field=field, value=value):
                data = self.data();data["engine"][0][field] = value
                with self.assertRaises(ValueError):self.load(data)

    def test_explicit_default_flags_reuse_the_declared_helper(self):
        features = {"VR": True}
        requests = standalone.release_requests("VR", features)
        request = next(r for r in requests if r["source"] == "CopyShadowDataCS.hlsl")
        before = standalone.resolve_tasks("VR", features, "state")
        after = standalone.resolve_tasks("VR", features, "state", additional_requests=[{**request, "flags": standalone.RELEASE_FLAGS}])
        self.assertEqual(before, after)

    def test_ordered_duplicate_values_survive_projection(self):
        data = self.data();data["engine"][0]["defines"].extend([["DUP", "first"], ["DUP", "second"]])
        loaded = self.load(data)
        batch = captures.engine_batches(loaded, "VR", [], reverse_z_enabled=True)[0]
        defines = batch["shaders"][0]["configs"]["PSHADER"]["entries"][0]["defines"]
        self.assertLess(defines.index("DUP=first"), defines.index("DUP=second"))
        self.assertEqual(captures.engine_batches(loaded, "unknown", [], reverse_z_enabled=False), [])

if __name__ == "__main__":unittest.main()
