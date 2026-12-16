"""Check that optimized validation cannot inherit runtime warning allowances."""
from copy import deepcopy
from pathlib import Path
import sys
import unittest

import yaml

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / "tools"))
from shader_compile_policy import optimized_validation_config


class OptimizedValidationTests(unittest.TestCase):
    def test_selects_lighting_pixels_without_changing_defines_or_source_config(self):
        for name in ("shader-validation.yaml", "shader-validation-vr.yaml"):
            with self.subTest(config=name):
                original = yaml.safe_load((REPO / ".github/configs" / name).read_text(encoding="utf-8"))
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
