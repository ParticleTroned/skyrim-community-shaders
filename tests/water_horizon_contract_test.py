"""Check built-in water horizon depth policy without compiling HLSL."""

import itertools
from pathlib import Path
import re
import struct
import unittest

ROOT = Path(__file__).resolve().parents[1]


def f32(value):
    return struct.unpack("f", struct.pack("f", value))[0]


def depth_constants():
    text = (ROOT / "package/Shaders/Common/WaterHorizonDepth.hlsli").read_text()
    return {name: f32(eval(expression, {"__builtins__": {}}, {}))
            for name, expression in re.findall(r"static const float (\w+) = ([0-9. /+-]+);", text)}


class WaterHorizonTests(unittest.TestCase):

    def test_depth_thresholds_separate_water_from_sky_in_both_formats(self):
        constants = depth_constants()
        self.assertLess(constants["FoldedDepth"], constants["SkyDepthThreshold"])
        for reverse, d24 in itertools.product((False, True), repeat=2):
            for standard, is_sky in ((constants["FoldedDepth"], False), (1.0, True)):
                raw = 1.0 - standard if reverse else standard
                raw = round(raw * (2**24 - 1)) / (2**24 - 1) if d24 else f32(raw)
                restored = f32(1.0 - raw) if reverse else f32(raw)
                self.assertEqual(restored > constants["SkyDepthThreshold"], is_sky)

    def test_synthetic_water_cannot_start_reflection_searches(self):
        folded = depth_constants()["FoldedDepth"]
        for reverse, d24, unified in itertools.product((False, True), repeat=3):
            threshold = f32(1 - 1e-6 if unified else 0.9999)
            native_threshold = 1 - threshold if reverse else threshold
            for standard in (folded, 1.0):
                raw = 1 - standard if reverse else standard
                raw = round(raw * (2**24 - 1)) / (2**24 - 1) if d24 else f32(raw)
                self.assertTrue(raw < native_threshold if reverse else raw > native_threshold)
        ssr = (ROOT / "package/Shaders/ISReflectionsRayTracing.hlsl").read_text()
        self.assertIn("[branch] if (!IsReflectionDepthValid(nativeDepth))", ssr)
        self.assertNotIn("WaterHorizonDepth::SkyDepthThreshold", ssr)
        self.assertIn("FrameBuffer::ToNativeDepth(maximumDepth), rawDepth", ssr)
        self.assertIn("DepthOrder::IsSceneDepth(rawDepth)", ssr)

    def test_reflection_mask_is_checked_only_after_a_resolved_hit(self):
        ssr = (ROOT / "package/Shaders/ISReflectionsRayTracing.hlsl").read_text()
        search = ssr.split("for (int i =", 1)[1].split("// Fade based on ray length", 1)[0]
        self.assertNotIn("NormalTex.SampleLevel", search)
        self.assertIn("IsReflectionDepthValid(iterationRawDepth)", search)
        self.assertIn("depthThicknessFactor = 0.0;", search)
        final = ssr.split("// The pre-water color buffer", 1)[1]
        self.assertLess(final.index("NormalTex.SampleLevel"), final.index("ColorTex.SampleLevel"))
        self.assertNotIn("HORIZON_FIX", ssr)

if __name__ == "__main__":
    unittest.main()
