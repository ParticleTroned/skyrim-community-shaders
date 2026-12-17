"""Verify stored units, scope isolation and conflict rejection without game execution."""
import importlib.util
from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import scene_settings_catalog as source
spec = importlib.util.spec_from_file_location("numeric", ROOT / "tools/generate-scene-numeric-ranges.py")
numeric = importlib.util.module_from_spec(spec)
spec.loader.exec_module(numeric)


class SceneNumericCatalogTests(unittest.TestCase):
    def test_native_dropdowns_preserve_control_discovery(self):
        for kind in ("Combo", "BeginCombo"):
            call = f'Util::Widgets::Native::{kind}("Category", &settings.category, choices)'
            matches = list(source.DIRECT_UI_CONTROL_RE.finditer(call))
            self.assertEqual([match.group(1) for match in matches], [kind])

    def test_stored_units(self):
        self.assertEqual(source.get_control_numeric_metadata("SliderFloat", ['"X"', "&settings.x", "0.f", "1.f"], {}), (0., 1., 1.))
        percent = source.get_control_numeric_metadata("PercentageSlider", ['"X"', "&settings.x", "0.f", "100.f"], {})
        self.assertEqual(percent[:2], (0., 1.))
        angle = source.get_control_numeric_metadata("SliderAngle", ['"X"', "&settings.x", "0.f", "90.f"], {})
        self.assertAlmostEqual(angle[1], 1.5707963267948966)

    def test_dynamic_bounds_are_not_guessed(self):
        self.assertIsNone(source.get_control_numeric_metadata("SliderFloat", ['"X"', "&settings.x", "0", "settings.maximum"], {}))

    def test_namespace_serializer_isolation(self):
        text = "namespace A { struct Settings { float a; }; NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Settings, a) } namespace B { struct Settings { float b; }; NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Settings, b) }"
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "fixture.h"
            path.write_text(text)
            self.assertEqual(source.collect_nlohmann_macros([path]), {"A::Settings": ["a"], "B::Settings": ["b"]})
            self.assertEqual(set(source.collect_struct_bodies([path])), {"A::Settings", "B::Settings"})

    def test_qualified_nested_types(self):
        text = "struct Outer { struct Profile { float value; }; };"
        self.assertEqual(source.qualify_type(text, text.index("Profile"), "Profile"), "Outer::Profile")

    def test_serialized_component_and_conflicts(self):
        entry = dict(hasNumericBounds=True, editorSemantic="Numeric", feature="F", serializedPath="settings", serializedKey="color", serializedComponent=2, minimum=0., maximum=1.)
        self.assertEqual(numeric.numeric_ranges([entry]), {"/F/settings/color/2": (0., 1.)})
        with self.assertRaises(ValueError):
            numeric.numeric_ranges([entry, dict(entry, maximum=2.)])
        with self.assertRaises(ValueError):
            numeric.numeric_ranges([dict(entry, minimum=float("nan"))])

    def test_existing_csx_descriptor_tables(self):
        ranges = {}
        numeric.add_descriptor_ranges(ROOT, ranges)
        self.assertEqual(ranges["/Skin/FuzzRoughness"], (.1, 1.))
        self.assertEqual(ranges["/DetailMaps/Tiling"], (.1, 8.))
        self.assertEqual(ranges["/AdaptiveBrightness/globalProfile/water/WaterBrightness"], (0., 2.))
        self.assertNotIn("/AdaptiveBrightness/globalProfile/water/FresnelMin", ranges)
        path = "/AdaptiveBrightness/globalProfile/appearance/cloudShadowStrength"
        self.assertIn(path, ranges)
        self.assertEqual(ranges[path], ranges["/AdaptiveBrightness/profiles/4/appearance/cloudShadowStrength"])

    def test_generated_bound_representation(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "ranges.cpp"
            for bounds in [(0., 2**63), (1., 1. + 1.e-10), (float("nan"), 1.)]:
                with self.assertRaises(ValueError):
                    numeric.write_cpp({"/F/x": bounds}, path)
            numeric.write_cpp({"/F/x": (.1, 1.)}, path)
            self.assertIn("static_cast<float>(0.1)", path.read_text())


if __name__ == "__main__":
    unittest.main()
