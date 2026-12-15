"""Exercise the production shallow-water migration and buffer sanitization."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from extract_adaptive_balance_toggle import between, function

ROOT = Path(__file__).resolve().parents[1]


class UnifiedWaterSettingsTests(unittest.TestCase):
    def test_migration_and_buffer(self):
        compiler = os.environ.get("CXX") or shutil.which("cl")
        include = os.environ.get("CSX_JSON_INCLUDE")
        self.assertTrue(compiler and include, "MSVC and CSX_JSON_INCLUDE are required")
        header = (ROOT / "src/Features/UnifiedWater.h").read_text()
        source = (ROOT / "src/Features/UnifiedWater.cpp").read_text()
        serialize = (ROOT / "src/Utils/Serialize.cpp").read_text()
        production = "\n".join([
            between(source, "NLOHMANN_DEFINE_TYPE", "namespace"),
            between(source, "\tconstexpr std::uint32_t kSurface", "\t// Increment"),
            function(source, "\tvoid SanitizeSettings("),
            function(source, "void UnifiedWater::LoadSettings("),
            function(source, "void UnifiedWater::SaveSettings("),
            function(source, "UnifiedWater::CommonBufferData UnifiedWater::GetCommonBufferData("),
        ])
        driver = r'''
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <nlohmann/json.hpp>
#include "Utils/Finite.h"
#include "Features/UnifiedWaterSettingsMigration.h"
#include "FeatureSettingsScope.h"
using json = nlohmann::json;
struct float3 { float x, y, z; };
SERIALIZE
struct UnifiedWater {
SETTINGS
    Settings settings;
    void LoadSettings(json&);
    void SaveSettings(json&);
    CommonBufferData GetCommonBufferData() const;
};
PRODUCTION
void Check(bool value) { if (!value) throw std::runtime_error("Water settings contract failed"); }
int main() {
    UnifiedWater water;
    json input = json::object();
    water.LoadSettings(input);
    Check(water.settings.ShallowWaterStrength == 1 && water.settings.SurfaceVisibilityModelVersion == 12);
    Check(water.settings.ShallowSurfaceDepthRangeUnits == 256);
    for (const auto depth : { 256.0f, 512.0f, 900.0f }) {
        input = {{"SurfaceVisibilityModelVersion",12}, {"ShallowSurfaceDepthRangeUnits",depth}};
        water.LoadSettings(input);
        Check(water.settings.ShallowSurfaceDepthRangeUnits == std::min(depth, 512.0f));
        Check(water.GetCommonBufferData().ShallowSurfaceDepthRangeUnits == std::min(depth, 512.0f));
        water.SaveSettings(input);
        water.LoadSettings(input);
        Check(water.settings.ShallowSurfaceDepthRangeUnits == std::min(depth, 512.0f));
    }
    const json pending = {{"UseOptimisedMeshes",false}, {"SurfaceVisibilityModelVersion",12},
        {"ShallowWaterStrength",0.8}, {"ShallowSurfaceDepthRangeUnits",512}};
    for (const unsigned version : { 0u, 6u, 10u, 11u, 12u }) {
        for (const auto* alias : { "ShallowFallbackStrength", "DistantDepthFadeFarStrength" }) {
            json old = {{alias,0.35}, {"ShoreDepthBlendRangeUnits",15}, {"ShoreContactMinFadePixels",3}};
            if (version) old["SurfaceVisibilityModelVersion"] = version;
            water.LoadSettings(old);
            const auto expected = water.settings;
            auto merged = FeatureSettingsScope::MergeSection("Visuals", "Unified Water", pending, old);
            water.LoadSettings(merged);
            Check(!water.settings.UseOptimisedMeshes && water.settings.ShallowWaterStrength == expected.ShallowWaterStrength &&
                water.settings.ShoreDepthBlendRangeUnits == expected.ShoreDepthBlendRangeUnits &&
                water.settings.ShoreContactMinFadePixels == expected.ShoreContactMinFadePixels &&
                water.settings.ShallowSurfaceDepthRangeUnits == 256);
        }
    }
    json oldDisabled = {{"UseOptimisedMeshes",false}, {"ShallowFallbackMaxDistance",0}};
    auto cleared = FeatureSettingsScope::MergeSection("Visuals", "Unified Water", oldDisabled, json::object());
    water.LoadSettings(cleared);
    Check(!water.settings.UseOptimisedMeshes && water.settings.ShallowWaterStrength == 1);
    input = {{"SurfaceVisibilityModelVersion",11}, {"ShallowFallbackStrength",0.35}, {"ShoreDepthBlendRangeUnits",15}};
    water.LoadSettings(input);
    Check(std::abs(water.settings.ShallowWaterStrength - 0.35f) < 0.00001f && water.settings.ShoreDepthBlendRangeUnits == 15);
    input["UseOpenShadersDepthBehaviour"] = true;
    water.LoadSettings(input);
    Check(water.settings.ShallowWaterStrength == 0);
    input["UseOpenShadersDepthBehaviour"] = false;
    input["ShallowFallbackMaxDistance"] = 0;
    water.LoadSettings(input);
    Check(water.settings.ShallowWaterStrength == 0);
    input["ShallowWaterStrength"] = 0.8;
    input["SurfaceVisibilityModelVersion"] = 12;
    water.LoadSettings(input);
    Check(water.settings.ShallowWaterStrength == 0.8f);
    input["ShallowFallbackStrength"] = "obsolete";
    input["DistantDepthFadeFarStrength"] = "obsolete";
    water.LoadSettings(input);
    Check(water.settings.ShallowWaterStrength == 0.8f);
    input["ShallowWaterStrength"] = "invalid";
    bool rejected = false;
    try { water.LoadSettings(input); } catch (const json::exception&) { rejected = true; }
    Check(rejected && water.settings.ShallowWaterStrength == 0.8f);
    json legacy = {{"ShallowFallbackStrength",0.25}, {"DeepContextDepthUnits",192}};
    Check(UnifiedWaterSettingsMigration::MigrateShallowSurface(legacy));
    Check(legacy == json{{"ShallowWaterStrength",0.25}});
    Check(!UnifiedWaterSettingsMigration::MigrateShallowSurface(legacy));
    for (const auto* key : { "ShoreConfirmationMaxDistance", "ShoreConfirmationCullDistance" }) {
        json oldest = {{"DistantDepthFadeFarStrength",0.7}, {key,0}};
        water.LoadSettings(oldest);
        Check(water.settings.ShallowWaterStrength == 0);
        Check(UnifiedWaterSettingsMigration::MigrateShallowSurface(oldest));
        Check(oldest == json{{"ShallowWaterStrength",0.0}});
    }
    json precedence = {{"ShallowFallbackStrength",0.5}, {"ShallowFallbackMaxDistance",100},
        {"ShoreConfirmationMaxDistance",0}, {"ShoreConfirmationCullDistance",0}};
    water.LoadSettings(precedence);
    Check(water.settings.ShallowWaterStrength == 0.5f);
    precedence.erase("ShallowFallbackMaxDistance");
    precedence["ShoreConfirmationMaxDistance"] = 100;
    water.LoadSettings(precedence);
    Check(water.settings.ShallowWaterStrength == 0.5f);
    precedence["ShallowWaterStrength"] = 0.9;
    precedence["ShoreConfirmationMaxDistance"] = 0;
    water.LoadSettings(precedence);
    Check(water.settings.ShallowWaterStrength == 0.9f);
    json defaults = {{"SurfaceVisibilityModelVersion",12}, {"ShallowWaterStrength",1}};
    defaults.update(legacy);
    water.LoadSettings(defaults);
    Check(water.settings.ShallowWaterStrength == 0.25f);
    water.settings.ShallowWaterStrength = std::numeric_limits<float>::quiet_NaN();
    water.settings.ShoreDepthBlendRangeUnits = -5;
    water.settings.ShoreContactMinFadePixels = 999;
    water.settings.ShallowSurfaceDepthRangeUnits = 0;
    const auto buffer = water.GetCommonBufferData();
    Check(buffer.ShallowWaterStrength == 1 && buffer.ShoreDepthBlendRangeUnits == 0 &&
        buffer.ShoreContactMinFadePixels == 4 && buffer.ShallowSurfaceDepthRangeUnits == 16);
    Check(std::isnan(water.settings.ShallowWaterStrength));
    water.SaveSettings(input);
    Check(input.at("ShallowWaterStrength") == 1 && !input.contains("ShallowFallbackStrength") &&
        !input.contains("DeepConnectionProbeReachUnits") && !input.contains("UseOpenShadersDepthBehaviour"));
    static_assert(sizeof(UnifiedWater::CommonBufferData) == 32);
    static_assert(offsetof(UnifiedWater::CommonBufferData, WaterTintColor) == 16);
}
'''
        driver = driver.replace("SETTINGS", between(header, "\tstruct Settings", "\tSettings settings;"))
        serializer = "template <size_t N>\n" + function(serialize, "\tbool ReadFloatArray(")
        serializer += "\nnamespace nlohmann {\n" + function(serialize, "\tvoid to_json(json& j, const float3& v)")
        serializer += "\n" + function(serialize, "\tvoid from_json(const json& j, float3& v)") + "\n}"
        driver = driver.replace("SERIALIZE", serializer)
        driver = driver.replace("PRODUCTION", production)
        with tempfile.TemporaryDirectory() as temp:
            cpp = Path(temp) / "water.cpp"
            exe = Path(temp) / "water.exe"
            cpp.write_text(driver)
            result = subprocess.run([compiler, "/nologo", "/std:c++20", "/EHsc", "/W4", "/WX", "/fp:fast",
                                     f"/I{ROOT / 'src'}", f"/I{include}", str(cpp), f"/Fe:{exe}"],
                                    cwd=temp, capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            result = subprocess.run([exe], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
