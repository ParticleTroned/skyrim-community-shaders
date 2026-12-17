import importlib.util
import json
from pathlib import Path
import tempfile
import sys
import unittest

MODULE = Path(__file__).resolve().parents[1] / "tools/export-terrain-prewarm.py"
sys.path.insert(0, str(MODULE.parent))
SPEC = importlib.util.spec_from_file_location("terrain_prewarm", MODULE)
EXPORT = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(EXPORT)


def encode(defines):
    return "".join(f"{len(text.encode('utf-8'))}:{text}" for pair in defines for text in pair)


class ExportTests(unittest.TestCase):
    def test_exact_sync_and_async_identity(self):
        defines = [("VR", ""), ("X", "first"), ("X", "second"), ("TEXT", "é")]
        work = {"source": "Data\\Shaders\\TerrainTessellation\\TerrainUtility.hlsl",
                "profile": "hs_5_0", "entryPoint": "TerrainHS", "flags": 32768,
                "defines": encode(defines), "inputContract": "", "metadataFailed": False}
        rows = [{"runtimeDetail": {"shaderPreparation": {"requestsDetail": [work]}}},
                {"kind": "shader_job", "preparation": work}]
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "recording.jsonl"
            path.write_text("\n".join(json.dumps(row) for row in rows), encoding="utf-8")
            result, incomplete = EXPORT.export_recording(path)
            self.assertEqual(incomplete, 0)
            self.assertEqual(len(result["permutations"]), 1)
            self.assertEqual(result["permutations"][0]["defines"], defines)
            self.assertEqual(path.read_text(encoding="utf-8"), "\n".join(json.dumps(row) for row in rows))

    def test_malformed_and_bounded_macros(self):
        for data in ["1:X", "999:X0:", "-1:X0:", "1:!0:", "1:X2:\0a", "x:X0:", "0:0:"]:
            with self.subTest(data=data), self.assertRaises(ValueError):
                EXPORT.decode_defines(data)
        with self.assertRaises(ValueError):
            EXPORT.decode_defines(encode([("X", "")] * 257))

    def test_non_terrain_and_incomplete_inputs(self):
        work = {"source": "Data/Shaders/TerrainTessellation/TerrainLighting.hlsl", "metadataFailed": True}
        traversal = {"source": "Data/Shaders/TerrainTessellation/../TerrainLighting.hlsl"}
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "recording.jsonl"
            path.write_text("\n".join(json.dumps({"kind": "shader_job", "preparation": item})
                                      for item in [work, traversal]), encoding="utf-8")
            result, incomplete = EXPORT.export_recording(path)
            self.assertEqual(result["permutations"], [])
            self.assertEqual(incomplete, 1)


if __name__ == "__main__":
    unittest.main()
