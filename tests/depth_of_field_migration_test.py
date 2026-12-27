"""Exercise production DOF migration and provider/user compatibility routing."""

import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from extract_adaptive_balance_toggle import between, function

ROOT = Path(__file__).resolve().parents[1]


class DepthOfFieldMigrationTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        compiler = os.environ.get("CXX") or next(
            (path for name in ("cl", "c++", "clang++", "g++") if (path := shutil.which(name))), None)
        if compiler is None:
            raise unittest.SkipTest("A C++20 compiler is required")
        include = os.environ.get("CSX_JSON_INCLUDE")
        if not include:
            raise RuntimeError("CSX_JSON_INCLUDE must identify the nlohmann JSON include directory")
        migration = (ROOT / "src/SettingsMigrations.cpp").read_text(encoding="utf-8-sig")
        overrides = (ROOT / "src/SettingsOverrideManager.cpp").read_text(encoding="utf-8-sig")
        overrides = overrides.replace('#include "FeatureIssues.h"', '').replace('#include "Util.h"', '')
        report = function(overrides, "void SettingsOverrideManager::ReportOverrideFailure(")
        overrides = overrides.replace(report, "void SettingsOverrideManager::ReportOverrideFailure(const std::string&, const std::string&, const std::string&) {}\n")
        prelude = (ROOT / "tests/depth_of_field_migration_fixture.h").read_text(encoding="utf-8-sig")
        bloom = (ROOT / "src/Features/Bloom.cpp").read_text(encoding="utf-8-sig")
        prelude += function(bloom, "Bloom::Profile Bloom::GetPresetProfile(")
        filesystem = (ROOT / "src/Utils/FileSystem.cpp").read_text(encoding="utf-8-sig")
        prelude += "namespace Util::FileHelpers {\n" + function(filesystem, "JsonFileReadResult ReadJsonFile(") + "}\n"
        pack = (ROOT / "src/Presets/LookPack.cpp").read_text(encoding="utf-8-sig")
        prelude += ('#include "Presets/LookPack.h"\nnamespace Presets {\nusing Json = json;\n'
                    + between(pack, "\t\tconstexpr std::uintmax_t kMaxDocumentBytes", "\t\tconstexpr size_t kMaxPackFiles")
                    + function(pack, "\t\tJson ReadObject(")
                    + function(pack, "\tJson ReadProfileDocument(") + "}\n")
        driver = (ROOT / "tests/depth_of_field_migration_test.cpp").read_text(encoding="utf-8-sig")
        adaptive = (ROOT / "src/Features/AdaptiveBrightness.cpp").read_text(encoding="utf-8-sig")
        preset_reader = function(adaptive, "\tbool ReadJsonPresetFile(")
        adaptive_header = (ROOT / "src/Features/AdaptiveBrightness.h").read_text(encoding="utf-8-sig")
        water = (ROOT / "src/Features/WaterAppearance.cpp").read_text(encoding="utf-8-sig")
        native_profiles = '\n'.join(f'#include "Features/{name}.h"' for name in (
            "AdaptiveBalanceAppearance", "AdaptiveBalanceGodraySettings", "GrassPlacementSettings", "ImageSpaceTint", "WaterAppearance"))
        native_profiles += ('\nnamespace {\n'
                            + between(bloom, "\tconstexpr float kEnhancementIntensityMax", "\tvoid DrawTooltip(")
                            + function(bloom, "\tvoid SanitizeProfileWithDefaults(") + '}\n'
                            + function(bloom, "void Bloom::SanitizeProfile(")
                            + function(water, "void WaterAppearance::SanitizeProfile("))
        native_profiles += ('\nnamespace LegacyVisualsFixture {\nstruct AdaptiveBrightness {\n'
                            + between(adaptive_header, "\tenum class Profile", "\tstruct LocationOverrideTarget")
                            + between(adaptive_header, "\tstruct Settings", "\tstruct alignas(16) PerFrameData")
                            + 'static json MigrateProfileSettings(const json&);\n};\n'
                            + between(adaptive, 'NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(', 'namespace\n{')
                            + between(adaptive, '\tconstexpr std::string_view kLocationOverridesFieldName', '\n\tusing ContextProfileScope'))
        for signature in ("\tbool GetOptionalBool(", "\tvoid NormalizeJsonObjectWithDefaults(",
                          "\tstd::optional<Bloom::Profile> TryGetBloomProfile(", "\tvoid SetProfileBloom(",
                          "\tstd::optional<WaterAppearance::Profile> TryGetWaterAppearanceProfile(", "\tvoid SetProfileWaterAppearance(",
                          "\tvoid MigrateLegacyProfileLighting(", "\tvoid MigrateLegacyProfileWaterAppearance(",
                          "\tBloom::Profile GetLegacyGlobalBloomProfile(", "\tvoid MigrateLegacyProfileBloom(",
                          "\tvoid NormalizeProfileArray(", "\tvoid NormalizeLocationOverrideArray(",
                          "\tvoid NormalizeAdaptiveBalanceSettings(", "\tjson MigrateLegacyProfileSettings(",
                          "json AdaptiveBrightness::MigrateProfileSettings("):
            native_profiles += function(adaptive, signature)
        native_profiles += '}\n'
        cls.temporary = tempfile.TemporaryDirectory(prefix="csx-dof-migration-")
        cls.addClassCleanup(cls.temporary.cleanup)
        cls.directory = Path(cls.temporary.name)
        source = cls.directory / "migration.cpp"
        cls.executable = cls.directory / "migration.exe"
        source.write_text(prelude + migration + overrides + preset_reader + native_profiles + driver, encoding="utf-8")
        includes = [str(ROOT / "src"), *include.split(";")]
        if Path(compiler).stem.lower() == "cl":
            command = [compiler, "/nologo", "/std:c++20", "/EHsc", "/O2", "/W4", "/WX",
                       *[f"/I{path}" for path in includes], str(source), f"/Fe:{cls.executable}"]
        else:
            command = [compiler, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror",
                       *[f"-I{path}" for path in includes], str(source), "-o", str(cls.executable)]
        result = subprocess.run(command, cwd=cls.directory, capture_output=True, text=True, timeout=120)
        if result.returncode:
            raise RuntimeError(result.stdout + result.stderr)

    def check_case(self, name):
        result = subprocess.run([str(self.executable), name, str(self.directory / name)],
                                capture_output=True, text=True, timeout=15)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_override_order_routing_and_personal_precedence(self):
        self.check_case("override-order")

    def test_wetterness_overrides_preserve_layer_precedence(self):
        self.check_case("wetterness-overrides")

    def test_user_layer_conversion_preserves_choices_and_rejected_sources(self):
        self.check_case("user-layer-conversion")

    def test_legacy_visuals_fields_migrate_before_profile_export(self):
        self.check_case("legacy-visuals-profiles")

    def test_automatic_defaults_distinguish_empty_discovery_from_failure(self):
        self.check_case("automatic-default-eligibility")

    def test_override_discovery_bounds_failure_and_recovery(self):
        self.check_case("override-discovery-boundaries")

    def test_override_initial_overflow_keeps_providers_inactive(self):
        self.check_case("override-initial-overflow")

    def test_godray_context_migration_and_precedence(self):
        self.check_case("godray-context-migration")

    def test_feature_save_preserves_other_global_user_overrides(self):
        self.check_case("feature-scoped-global-save")

    def test_godray_context_provider_routing(self):
        self.check_case("godray-context-providers")

    def test_godray_context_user_save_reload_and_reset(self):
        self.check_case("godray-context-users")

    def test_godray_context_failed_save_and_concurrent_edit(self):
        self.check_case("godray-context-failure")

    def test_godray_context_imported_settings_file(self):
        self.check_case("godray-context-import")

    def test_godray_context_renderer_reset_before_migration(self):
        self.check_case("godray-context-renderer-reset")

    def test_godray_context_disabled_provider(self):
        self.check_case("godray-context-disabled")

    def test_saved_flags_values_and_legacy_renderer_fields(self):
        self.check_case("saved-values")

    def test_source_priority_and_canonical_precedence(self):
        self.check_case("precedence")

    def test_malformed_destination_recovery(self):
        self.check_case("malformed")

    def test_legacy_boot_disable_remains_inactive(self):
        self.check_case("disabled-at-boot")

    def test_malformed_and_unknown_dof_leaves_are_retained(self):
        self.check_case("dof-retained-invalid")

    def test_reset_preserves_unsupported_data_without_replay(self):
        self.check_case("reset-preservation")

    def test_invalid_appearance_numbers_are_retained(self):
        self.check_case("appearance-invalid-numeric")

    def test_upstream_appearance_and_lock_inference(self):
        self.check_case("upstream-appearance")

    def test_global_godray_brightness_scope_values_and_precedence(self):
        self.check_case("godray-migration")

    def test_unrepresentable_godray_numbers_are_retained_and_do_not_block_recovery(self):
        self.check_case("godray-invalid-numeric")

    def test_retained_legacy_godray_sources_migrate_durably(self):
        self.check_case("godray-retained-user")

    def test_bloom_active_global_and_inactive_source_preservation(self):
        self.check_case("bloom-preservation")

    def test_cs_and_os_utility_provider_routing(self):
        self.check_case("providers")

    def test_user_values_are_durable_before_legacy_cleanup(self):
        self.check_case("user-migration")

    def test_failed_write_and_concurrent_source_edit_preserve_data(self):
        self.check_case("user-failure")

    def test_destination_provider_retains_legacy_user_choices(self):
        self.check_case("provider-rename")

    def test_disabled_provider_does_not_apply_legacy_user_choices(self):
        self.check_case("disabled-provider")


if __name__ == "__main__":
    unittest.main()
