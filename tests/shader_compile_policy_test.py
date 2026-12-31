"""Check that optimized validation cannot inherit runtime warning allowances."""
from copy import deepcopy
from pathlib import Path
import sys
import tempfile
import unittest

import yaml

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / "tools"))
from shader_compile_policy import optimized_validation_config, stage_runtime_inputs


class RuntimeValidationTests(unittest.TestCase):
    def test_all_runtime_variants_reach_the_compiler(self):
        path = REPO / ".github/configs/runtime-foveated-compute-shaders-vr.yaml"
        config = yaml.safe_load(path.read_text(encoding="utf-8"))
        root = REPO / "features/Upscaling/Shaders/Upscaling"
        with tempfile.TemporaryDirectory() as temporary:
            stage = Path(temporary)
            stage_runtime_inputs(config, root, stage)
            for shader in config["shaders"]:
                self.assertTrue((stage / shader["file"]).is_file(), shader["file"])
            for shader in ("RCAS", "LumaSharpen"):
                name = shader + ".hlsl"
                self.assertEqual((stage / name).read_bytes(), (root / shader / name).read_bytes())
                item = next(s for s in config["shaders"] if s["file"] == name)
                self.assertEqual({"MOTION_ADAPTIVE=1" in e["defines"] for e in item["configs"]["CSHADER"]["entries"]},
                                 {False, True})

    def test_missing_and_ambiguous_inputs_fail_before_staging(self):
        with tempfile.TemporaryDirectory() as temporary:
            source = Path(temporary)
            dest = source / "output"
            config = {"shaders": [{"file": "Test.hlsl"}]}
            with self.assertRaisesRegex(ValueError, "Missing"):
                stage_runtime_inputs(config, source, dest)
            for folder in ("a", "b"):
                (source / folder).mkdir()
                (source / folder / "Test.hlsl").touch()
            with self.assertRaisesRegex(ValueError, "Ambiguous"):
                stage_runtime_inputs(config, source, dest)
            self.assertFalse(dest.exists())


class OptimizedValidationTests(unittest.TestCase):
    def test_selects_lighting_pixels_without_changing_defines_or_source_config(self):
        original = yaml.safe_load((REPO / ".github/configs" / "shader-validation-vr.yaml").read_text(encoding="utf-8"))
        before = deepcopy(original)
        selected = optimized_validation_config(original)
        self.assertEqual(original, before)
        self.assertNotIn("warnings", selected)
        self.assertEqual(len(selected["shaders"]), 1)
        lighting = selected["shaders"][0]
        self.assertEqual(lighting["file"], "Lighting.hlsl")
        self.assertEqual(set(lighting["configs"]), {"PSHADER"})
        source = next(s for s in original["shaders"] if s["file"] == "Lighting.hlsl")
        self.assertEqual(lighting["configs"]["PSHADER"], source["configs"]["PSHADER"])
        self.assertEqual(selected["common_defines"], original["common_defines"])
        self.assertEqual(selected["file_common_defines"], original["file_common_defines"])

    def test_missing_lighting_pixels_fails_instead_of_skipping_validation(self):
        for shaders in ([], [{"file": "Lighting.hlsl", "configs": {"VSHADER": {}}}],
                        [{"file": "Effect.hlsl", "configs": {"PSHADER": {}}}]):
            with self.subTest(shaders=shaders), self.assertRaises(ValueError):
                optimized_validation_config({"shaders": shaders})


if __name__ == "__main__":
    unittest.main()
