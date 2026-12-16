"""Check folded-water depth policy and cache contracts without compiling HLSL."""

import copy
import importlib.util
import itertools
import json
from pathlib import Path
import re
import struct
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from dxbc_fixtures import make_dxbc

spec = importlib.util.spec_from_file_location("horizon_cache_builder", ROOT / "tools/build-shader-cache.py")
builder = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = builder
spec.loader.exec_module(builder)


def f32(value):
    return struct.unpack("f", struct.pack("f", value))[0]


def depth_constants():
    text = (ROOT / "package/Shaders/Common/HorizonFix.hlsli").read_text(encoding="utf-8")
    return {name: f32(eval(expression, {"__builtins__": {}}, {}))
            for name, expression in re.findall(r"static const float (\w+) = ([0-9. /+-]+);", text)}


class HorizonFixTests(unittest.TestCase):
    def setUp(self):
        self.variants = builder.compatibility_variant_manifest(ROOT)
        self.defines = builder.horizon_shader_defines(self.variants, "HORIZON_FIX")

    def test_depth_thresholds_separate_water_from_sky_in_both_formats(self):
        constants = depth_constants()
        self.assertLess(constants["EmptyDepthThreshold"], constants["FoldedDepth"])
        self.assertLess(constants["FoldedDepth"], constants["SkyDepthThreshold"])
        for reverse, d24 in itertools.product((False, True), repeat=2):
            for standard, is_sky in ((constants["FoldedDepth"], False), (1.0, True)):
                raw = 1.0 - standard if reverse else standard
                raw = round(raw * (2**24 - 1)) / (2**24 - 1) if d24 else f32(raw)
                restored = f32(1.0 - raw) if reverse else f32(raw)
                self.assertEqual(restored > constants["SkyDepthThreshold"], is_sky)

    def test_native_origin_comparison_preserves_distant_precision(self):
        threshold = depth_constants()["SkyDepthThreshold"]
        for reverse in (False, True):
            native_threshold = 1 - threshold if reverse else threshold
            for index in range(129):
                standard = 1 - index / 16777216
                raw = f32(1 - standard if reverse else standard)
                farther = raw < native_threshold if reverse else raw > native_threshold
                self.assertEqual(not farther, index >= 4)
        ssr = (ROOT / "package/Shaders/ISReflectionsRayTracing.hlsl").read_text(encoding="utf-8")
        self.assertIn("IsReflectionDepthValid(nativeDepth, HorizonFix::SkyDepthThreshold)", ssr)
        self.assertIn("FrameBuffer::ToNativeDepth(maximumDepth), rawDepth", ssr)
        self.assertIn("DepthOrder::IsSceneDepth(rawDepth)", ssr)

    def test_crossing_first_mask_preserves_coarse_candidate_selection(self):
        eager_reads = delayed_reads = 0
        for sequence in itertools.product(tuple(itertools.product((False, True), repeat=3)), repeat=4):
            eager = delayed = None
            for index, (valid, crossing, water) in enumerate(sequence):
                if valid:
                    eager_reads += 1
                    if not water and crossing:
                        eager = index
                        break
            for index, (valid, crossing, water) in enumerate(sequence):
                if valid and crossing:
                    delayed_reads += 1
                    if not water:
                        delayed = index
                        break
            self.assertEqual(eager, delayed)
        self.assertLess(delayed_reads, eager_reads)
        ssr = (ROOT / "package/Shaders/ISReflectionsRayTracing.hlsl").read_text(encoding="utf-8")
        coarse = ssr.split("for (int i =", 1)[1].split("float3 binaryMinRaySample", 1)[0]
        self.assertLess(coarse.index("IsReflectionDepthValid"), coarse.index("NormalTex.SampleLevel"))
        self.assertLess(coarse.index("IsNearerDepth"), coarse.index("NormalTex.SampleLevel"))
        self.assertIn("NormalTex.GetDimensions(normalTextureDimensions.x, normalTextureDimensions.y)", ssr)
        self.assertIn("sampleUV, hitEyeIndex, normalTextureDimensions", ssr)

    def test_binary_water_rejection_zeroes_stale_hit_weight(self):
        ssr = (ROOT / "package/Shaders/ISReflectionsRayTracing.hlsl").read_text(encoding="utf-8")
        binary = ssr.split("for (int k =", 1)[1].split("// Fade based on ray length", 1)[0]
        self.assertIn("[branch] if (validSample)", binary)
        self.assertIn("NormalTex.SampleLevel", binary)
        rejected = binary.split("if (!validSample)", 1)[1].split("continue;", 1)[0]
        self.assertIn("depthThicknessFactor = 0.0;", rejected)
        self.assertIn("binaryMaxRaySample = binaryRaySample;", rejected)
        self.assertIn("binaryMinRaySample = binaryRaySample;", rejected)

    def test_macro_consumers_match_runtime_original_source_selection(self):
        self.assertEqual(set(self.defines), {"Water.hlsl", "ISDepthOfField.hlsl", "ISReflectionsRayTracing.hlsl"})
        header = (ROOT / "src/Features/HorizonFix.h").read_text(encoding="utf-8")
        consumers = set(re.findall(r'a_source == "([^"]+)"', header))
        self.assertEqual({name + ".hlsl" for name in consumers}, set(self.defines) - {"Water.hlsl"})
        cache = (ROOT / "src/ShaderCache.cpp").read_text(encoding="utf-8")
        self.assertIn("HasImagespaceShaderDefine(isShader.originalShaderName)", cache)
        config = {"common_defines": [], "shaders": [{"file": source, "configs": {"PSHADER": {"common_defines": [], "entries": []}}}
                              for source in (*self.defines, "Lighting.hlsl", "RunGrass.hlsl", "ISTemporalAA.hlsl")]}
        result = builder.apply_cache_profile_defines(config, builder.SHIPPED_CACHE_PROFILE,
            additional_excluded_defines=frozenset({"HORIZON_FIX"}), additional_file_defines=self.defines)
        for shader in result["shaders"]:
            self.assertEqual("HORIZON_FIX" in shader["configs"]["PSHADER"]["common_defines"],
                             shader["file"] in self.defines)

    def test_old_or_unrelated_define_manifest_is_rejected(self):
        for source in self.defines:
            variants = copy.deepcopy(self.variants)
            del variants["legacy-horizon-fix"]["shaderDefinesBySource"][source]
            with self.assertRaises(SystemExit):
                builder.horizon_shader_defines(variants, "HORIZON_FIX")
        variants = copy.deepcopy(self.variants)
        variants["legacy-horizon-fix"]["shaderDefinesBySource"]["Lighting.hlsl"] = ["HORIZON_FIX"]
        with self.assertRaises(SystemExit):
            builder.horizon_shader_defines(variants, "HORIZON_FIX")

    def test_real_runtime_configs_receive_all_consumer_defines(self):
        import yaml
        for name in ("shader-validation.yaml", "shader-validation-vr.yaml"):
            config = yaml.safe_load((ROOT / ".github/configs" / name).read_text(encoding="utf-8"))
            configured = builder.apply_cache_profile_defines(config, builder.SHIPPED_CACHE_PROFILE,
                additional_excluded_defines=frozenset({"HORIZON_FIX"}), additional_file_defines=self.defines)
            found = set()
            for shader in configured["shaders"]:
                for stage in shader["configs"].values():
                    enabled = "HORIZON_FIX" in stage.get("common_defines", [])
                    self.assertEqual(enabled, shader["file"] in self.defines, shader["file"])
                    if enabled:
                        found.add(shader["file"])
            self.assertEqual(found, set(self.defines))

    def test_runtime_and_pack_scope_include_every_remapped_consumer(self):
        registration = self.variants["legacy-horizon-fix"]["registrations"][1]
        self.assertEqual(registration["identity"], "legacy.horizonfix.imagespace")
        expected = {family for source, families in builder.HORIZON_FIX_SHADER_FAMILIES.items()
                    if source != "Water.hlsl" for family in families}
        self.assertEqual({scope["value"] for scope in registration["scopes"]}, expected)
        cpp = (ROOT / "src/XSEPlugin.cpp").read_text(encoding="utf-8").split("const std::array imageScopes", 1)[1].split("imageRegistration.identity", 1)[0]
        self.assertEqual(set(re.findall(r'ScopeKind::kShaderFamily, "([^"]+)"', cpp)), expected)
        for family in expected | {"Lighting", "ISTemporalAA", "Water"}:
            relative = family + "/1.pso"
            identity = builder.shader_pack_record_identity(relative, "1" * 32, [registration])
            self.assertEqual(registration["identity"] in identity["metadata"], family in expected)
            if family in expected:
                old = builder.shader_pack_record_identity(relative, "1" * 32, [])
                self.assertNotEqual(old["logicalKey"], identity["logicalKey"])
                self.assertIn(builder.compatibility_shader_source(relative), self.defines)

    def test_delta_and_managed_pack_cover_dof_aliases_and_reflections(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            caches = [root / "standard", root / "horizon"]
            consumers = [family for families in builder.HORIZON_FIX_SHADER_FAMILIES.values() for family in families]
            for enabled, cache in enumerate(caches):
                entries = {}
                for index, family in enumerate(consumers + ["Lighting"]):
                    relative = family + "/1.pso"
                    path = cache / relative
                    path.parent.mkdir(parents=True, exist_ok=True)
                    variant = enabled if family in consumers else 0
                    path.write_bytes(make_dxbc(marker=f"{family}-{variant}".encode()))
                    entries[relative] = f"{index * 2 + variant + 1:032x}"
                (cache / builder.MANIFEST_FILE_NAME).write_text(json.dumps({"schemaVersion": builder.MANIFEST_SCHEMA_VERSION, "entries": entries}), encoding="utf-8")
            builder.validate_horizon_variant_delta(*caches, {"HorizonFix": False}, {"HorizonFix": True})
            lighting = caches[1] / "Lighting/1.pso"
            original = lighting.read_bytes()
            lighting.write_bytes(make_dxbc(marker=b"unrelated-change"))
            with self.assertRaisesRegex(SystemExit, "unrelated"):
                builder.validate_horizon_variant_delta(*caches, {"HorizonFix": False}, {"HorizonFix": True})
            lighting.write_bytes(original)
            counts = builder.build_managed_shader_packs(ROOT, *caches, "VR", "a" * 64)
            self.assertEqual(counts, {"standard": 6, "horizon-fix": 6})
            validator = builder.PackagedCompatibilityInventory(ROOT, ["default", "legacy-horizon-fix"])
            stats = {name: builder.validate_shader_pack(caches[0] / name, lane, inspect_record=validator.inspector(name))
                     for name, lane in (("Optimized.A.csxpack", 1), ("Optimized.B.csxpack", 1),
                                        ("Developer.A.csxpack", 2), ("Developer.B.csxpack", 2))}
            self.assertEqual(stats["Optimized.A.csxpack"]["recordCount"], 11)
            validator.validate(stats)
            for family in consumers[1:]:
                legacy = copy.deepcopy(validator)
                records = legacy.records["Optimized.A.csxpack"]
                for exact, (logical, metadata, _, _) in list(records.items()):
                    if logical.startswith(family + "/") and "legacy.horizonfix.imagespace" in metadata:
                        del records[exact]
                with self.assertRaisesRegex(SystemExit, "coverage"):
                    legacy.validate(stats)


if __name__ == "__main__":
    unittest.main()
