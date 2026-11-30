"""Execute the production orphan scanner with real version registrations."""

import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from skylighting_settings_test import block


ROOT = Path(__file__).resolve().parents[1]


class FeatureIssueScannerTests(unittest.TestCase):
    def test_metadata_unknown_obsolete_and_failed_features(self):
        compiler = os.environ.get("CXX") or shutil.which("cl")
        self.assertIsNotNone(compiler, "Run in the MSVC developer environment")
        source = (ROOT / "src/FeatureIssues.cpp").read_text(encoding="utf-8")
        header = (ROOT / "src/FeatureIssues.h").read_text(encoding="utf-8")
        feature = (ROOT / "src/Feature.cpp").read_text(encoding="utf-8")
        legacy_utility = (ROOT / "src/LegacyUtilityCompatibility.cpp").read_text(encoding="utf-8")
        driver = r'''
#include <cstdlib>
#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <latch>
#include <map>
#include <mutex>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>
namespace REL {
struct Version { unsigned major = 0, minor = 0, patch = 0; };
struct Module {
    static inline bool vr = false;
    static bool IsVR() { return vr; }
};
}
#include "FeatureVersions.h"
#include "LegacyUtilityCompatibility.h"
LEGACY_UTILITY_ALIAS
namespace logger {
template<class... Args> void info(Args&&...) {}
template<class... Args> void warn(Args&&...) {}
template<class... Args> void debug(Args&&...) {}
template<class... Args> void error(Args&&...) {}
}
namespace Util::FileHelpers {
unsigned deleteAttempts = 0;
struct Result { bool success; std::string deletedDescription, errorMessage; };
Result SafeDelete(const std::string&, const char*) {
    ++deleteAttempts;
    return { true, "test deletion", {} };
}
}
namespace Util::PathHelpers {
std::filesystem::path featuresPath;
std::filesystem::path GetFeaturesPath() { return featuresPath; }
}
struct CSimpleIniA {
    void SetUnicode() {}
    template<class Path> void LoadFile(Path) {}
    const char* GetValue(const char*, const char*) { return "1-0-0"; }
};
struct Feature {
    std::string name;
    bool loaded = true;
    bool supportsVR = true;
    std::string version = "1-0-0";
    std::string failedLoadedMessage;
    std::string conflictMessage;
    std::string GetShortName() const { return name; }
    std::string GetDisplayName() const { return name; }
    std::string GetFeatureModLink() const { return {}; }
    bool IsCore() const { return false; }
    void DisableForConflict(std::string_view);
    bool SupportsVR() const { return supportsVR; }
    bool hidden = false;
    bool IsHiddenFromUserView() const { return hidden; }
    static bool IsFeatureKnown(const std::string&, REL::Version* = nullptr);
    static const std::vector<Feature*>& GetFeatureList();
    static Feature* FindRegisteredFeatureByShortName(const std::string&);
};
Feature foliage{ "FoliageLighting", true, true, "1-0-0", {}, {} };
Feature flatOnly{ "LinearLighting", true, false, "1-0-0", {}, {} };
const std::vector<Feature*>& Feature::GetFeatureList() {
    static const std::vector<Feature*> vr{ &foliage };
    static const std::vector<Feature*> flat{ &foliage, &flatOnly };
    return REL::Module::IsVR() ? vr : flat;
}
Feature* Feature::FindRegisteredFeatureByShortName(const std::string& name) {
    for (auto* candidate : { &foliage, &flatOnly })
        if (candidate->name == name)
            return candidate;
    return nullptr;
}
KNOWN_FEATURE
namespace FeatureIssues {
FEATURE_FILE_INFO;
FEATURE_ISSUE_INFO;
FEATURE_ISSUE_SUMMARY;
std::vector<FeatureIssueInfo> s_featureIssues;
std::mutex s_featureIssuesMutex;
std::map<std::string, FeatureIssueInfo> s_obsoleteFeatureData{ { "WaterBlending", {} } };
FEATURE_LOOKUP_CACHE;
FeatureLookupCache s_featureLookupCache;
FeatureFileInfo GetFeatureFileInfo(const std::string&) { return {}; }
void AddFeatureIssue(const std::string&, const std::string&, const std::string&,
    FeatureIssueInfo::IssueType, const FeatureFileInfo& = {}, const std::string& = "");
ADD_FEATURE_ISSUE
GET_FEATURE_ISSUES
SUMMARIZE_FEATURE_ISSUES
CLEAR_FEATURE_ISSUES
REMOVE_FEATURE_ISSUE
HAS_FEATURE_ISSUES
COUNT_LOAD_FAILURES
HAS_OBSOLETE_SHADER_MODIFYING_FEATURES
HAS_POTENTIAL_SHADER_MODIFYING_FEATURES
DELETE_FEATURE_FILES
OBSOLETE_FEATURE
ORPHAN_SCANNER
}
DISABLE_FOR_CONFLICT
void Check(bool result, const char* message) {
    if (!result) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}
void WriteINI(const char* name) {
    std::ofstream stream(Util::PathHelpers::featuresPath / name);
    stream << "[Info]\nVersion = 1-0-0\n";
    Check(stream.good(), "Could not create test INI");
}
int main(int argc, char** argv) {
    using namespace FeatureIssues;
    using Type = FeatureIssueInfo::IssueType;
    Check(argc == 2, "Missing test directory");
    {
        std::latch start(3);
        const auto write = [&] {
            start.arrive_and_wait();
            for (unsigned i = 0; i < 1000; ++i) {
                AddFeatureIssue("FoliageLighting", "1", "failure", Type::VERSION_MISMATCH);
                AddFeatureIssue("FoliageLighting", "1", "conflict", Type::CONFLICT);
                RemoveFeatureIssue("FoliageLighting");
                if (i % 3 == 0)
                    ClearFeatureIssues();
            }
        };
        std::jthread first(write);
        std::jthread second(write);
        start.arrive_and_wait();
        for (unsigned i = 0; i < 2000; ++i) {
            const auto snapshot = GetFeatureIssues();
            const auto summary = SummarizeFeatureIssues(snapshot);
            Check(snapshot.size() <= 2 && summary.loadFailureCount <= 1,
                "Concurrent upserts created duplicate issues");
            Check(summary.loadFailureCount == static_cast<size_t>(std::ranges::count_if(
                snapshot, [](const auto& issue) { return !issue.IsConflict(); })),
                "Issue count did not describe the captured snapshot");
            (void)HasFeatureIssues();
            (void)CountLoadFailures();
            (void)HasObsoleteShaderModifyingFeatures();
            (void)HasPotentialShaderModifyingFeatures();
        }
    }
    ClearFeatureIssues();
    s_obsoleteFeatureData.at("WaterBlending").modifiedShaderDirectory = true;
    AddFeatureIssue("WaterBlending", "1", "obsolete", Type::OBSOLETE);
    AddFeatureIssue("NotAFeature", "1", "unknown", Type::UNKNOWN);
    AddFeatureIssue("NotAFeature", "1", "conflict", Type::CONFLICT);
    const auto& retained = GetFeatureIssues();
    const auto retainedSummary = SummarizeFeatureIssues(retained);
    RemoveFeatureIssue("NotAFeature");
    Check(GetFeatureIssues().size() == 2 && CountLoadFailures() == 1,
        "Removal erased a conflict or failed to remove its matching warning");
    ClearFeatureIssues();
    Check(!HasFeatureIssues() && CountLoadFailures() == 0 &&
        !HasObsoleteShaderModifyingFeatures() && !HasPotentialShaderModifyingFeatures(),
        "Cleared issue summaries retained stale state");
    Check(retained.size() == 3 && retained[0].shortName == "WaterBlending" &&
        retainedSummary.loadFailureCount == 2 && retainedSummary.hasObsoleteShaderModifyingFeatures &&
        retainedSummary.hasPotentialShaderModifyingFeatures &&
        SummarizeFeatureIssues(retained).loadFailureCount == 2,
        "Captured issues or their summaries changed after live removal/clear");
    AddFeatureIssue("NotAFeature", "2", "replacement", Type::UNKNOWN);
    Check(retained.size() == 3 && retained[1].version == "1" &&
        !HasObsoleteShaderModifyingFeatures() && HasPotentialShaderModifyingFeatures(),
        "A later update changed retained data or misclassified an unknown feature");
    ClearFeatureIssues();
    for (const auto* runtime : { "SE", "AE", "VR" }) {
        REL::Module::vr = std::string(runtime) == "VR";
        Util::PathHelpers::featuresPath = std::filesystem::path(argv[1]) / runtime;
        s_featureIssues.clear();
        ScanForOrphanedFeatureINIs(false);
        Check(s_featureIssues.empty(), "Absent feature directory must be accepted");
        std::filesystem::create_directory(Util::PathHelpers::featuresPath);
        WriteINI("PerformanceTuning.ini");
        WriteINI("ReverseZ.ini");
        WriteINI("FoliageLighting.ini");
        WriteINI("LinearLighting.ini");
        for (const auto* alias : { "CSUtility.ini", "OSUtility.ini", "CS Utility.ini", "OS Utility.ini" })
            WriteINI(alias);
        Check(!Feature::IsFeatureKnown("CSUtilityExtra"), "Legacy aliases must match exactly");
        if (!REL::Module::vr)
            WriteINI("VR.ini");
        std::filesystem::create_directory(Util::PathHelpers::featuresPath / "Ignored.ini");
        std::ofstream(Util::PathHelpers::featuresPath / "Ignored.txt") << "ignored";
        Check(Feature::IsFeatureKnown("PerformanceTuning"), "Missing real version registration");
        Check(FeatureVersions::FEATURE_CORE_NAMES.contains("PerformanceTuning"), "Missing core registration");
        REL::Version reverseZVersion{};
        Check(Feature::IsFeatureKnown("ReverseZ", &reverseZVersion), "Reverse Z must pass the production feature-load gate");
        Check(reverseZVersion.major == 1 && reverseZVersion.minor == 0 && reverseZVersion.patch == 0,
            "Reverse Z minimum version must match its core manifest");
        Check(FeatureVersions::FEATURE_CORE_NAMES.contains("ReverseZ"), "Reverse Z must be registered as core");
        Check(!Feature::FindRegisteredFeatureByShortName("PerformanceTuning"), "Fixture must model a built-in menu");
        ScanForOrphanedFeatureINIs(false);
        Check(s_featureIssues.empty(), "Known metadata-only INI was incorrectly reported");
        WriteINI("NotAFeature.ini");
        ScanForOrphanedFeatureINIs(false);
        Check(s_featureIssues.size() == 1 && s_featureIssues[0].shortName == "NotAFeature" &&
            s_featureIssues[0].issueType == Type::UNKNOWN, "Unknown INI warning was lost");
        std::filesystem::remove(Util::PathHelpers::featuresPath / "NotAFeature.ini");
        s_featureIssues.clear();
        WriteINI("WaterBlending.ini");
        ScanForOrphanedFeatureINIs(false);
        Check(s_featureIssues.size() == 1 && s_featureIssues[0].shortName == "WaterBlending" &&
            s_featureIssues[0].issueType == Type::OBSOLETE, "Obsolete INI warning was lost");
        std::filesystem::remove(Util::PathHelpers::featuresPath / "WaterBlending.ini");
        s_featureIssues.clear();
        s_obsoleteFeatureData.try_emplace("PerformanceTuning");
        ScanForOrphanedFeatureINIs(false);
        Check(s_featureIssues.size() == 1 && s_featureIssues[0].issueType == Type::OBSOLETE,
            "Obsolete classification must take precedence over a version entry");
        s_obsoleteFeatureData.erase("PerformanceTuning");
        s_featureIssues.clear();
        foliage.loaded = false;
        foliage.failedLoadedMessage = "Version mismatch";
        ScanForOrphanedFeatureINIs(false);
        Check(s_featureIssues.empty(), "Unrequested loaded-feature scan ran");
        ScanForOrphanedFeatureINIs(true);
        Check(s_featureIssues.size() == 1 && s_featureIssues[0].shortName == "FoliageLighting" &&
            s_featureIssues[0].issueType == Type::VERSION_MISMATCH, "Failed loaded-feature issue was lost");
        s_featureIssues.clear();
        foliage.hidden = true;
        foliage.conflictMessage = "Hidden conflict";
        ScanForOrphanedFeatureINIs(true);
        Check(s_featureIssues.empty(), "Hidden feature failures and conflicts must not reappear during rescans");
        foliage.hidden = false;
        foliage.conflictMessage.clear();
        foliage.loaded = true;
        foliage.failedLoadedMessage.clear();
        s_featureIssues.clear();
        foliage.DisableForConflict("EVLaS");
        Check(!foliage.loaded && foliage.failedLoadedMessage.empty(), "Conflict became a load failure");
        Check(s_featureIssues.size() == 1 && s_featureIssues[0].issueType == Type::CONFLICT &&
            CountLoadFailures() == 0, "Conflict was missing or counted as failed loading");
        foliage.DisableForConflict("DVLaSS");
        Check(s_featureIssues.size() == 1 && s_featureIssues[0].rejectionReason.find("DVLaSS") != std::string::npos,
            "Repeated conflict did not update its single record");
        foliage.failedLoadedMessage = "Real version failure";
        ScanForOrphanedFeatureINIs(true);
        Check(s_featureIssues.size() == 2 && CountLoadFailures() == 1 &&
            foliage.failedLoadedMessage == "Real version failure", "Conflict hid an independent load failure");
        foliage.DisableForConflict("EVLaS");
        Check(s_featureIssues.size() == 2 && CountLoadFailures() == 1 &&
            foliage.failedLoadedMessage == "Real version failure", "Repeated conflict erased a genuine failure");
        auto conflict = s_featureIssues[0];
        Check(conflict.IsConflict(), "Expected the conflict record first");
        conflict.fileInfo.hasINI = true;
        conflict.fileInfo.hasDeployedFolder = true;
        Check(!DeleteFeatureFiles(conflict) && Util::FileHelpers::deleteAttempts == 0,
            "Conflict deletion reached the filesystem boundary");
        s_featureIssues.clear();
        foliage.failedLoadedMessage.clear();
        auto savedPath = Util::PathHelpers::featuresPath;
        Util::PathHelpers::featuresPath /= "absent";
        ScanForOrphanedFeatureINIs(true);
        Check(s_featureIssues.size() == 1 && s_featureIssues[0].IsConflict() && CountLoadFailures() == 0,
            "Conflict rescan depended on an installed feature directory");
        Util::PathHelpers::featuresPath = savedPath;
        foliage.loaded = true;
        foliage.conflictMessage.clear();
    }
    std::cout << "Issue snapshots, concurrent mutations and SE/AE/VR feature scans passed\n";
}
'''
        for marker, value in (
            ("FEATURE_FILE_INFO", block(header, "struct FeatureFileInfo")),
            ("FEATURE_ISSUE_INFO", block(header, "struct FeatureIssueInfo")),
            ("FEATURE_ISSUE_SUMMARY", block(header, "struct FeatureIssueSummary")),
            ("FEATURE_LOOKUP_CACHE", block(source, "struct FeatureLookupCache")),
            ("ADD_FEATURE_ISSUE", block(source, "void AddFeatureIssue(")),
            ("GET_FEATURE_ISSUES", block(source, "std::vector<FeatureIssueInfo> GetFeatureIssues(")),
            ("SUMMARIZE_FEATURE_ISSUES", block(source, "FeatureIssueSummary SummarizeFeatureIssues(")),
            ("CLEAR_FEATURE_ISSUES", block(source, "void ClearFeatureIssues(")),
            ("REMOVE_FEATURE_ISSUE", block(source, "static void RemoveFeatureIssue(")),
            ("HAS_FEATURE_ISSUES", block(source, "bool HasFeatureIssues(")),
            ("COUNT_LOAD_FAILURES", block(source, "size_t CountLoadFailures(")),
            ("HAS_OBSOLETE_SHADER_MODIFYING_FEATURES", block(source, "bool HasObsoleteShaderModifyingFeatures(")),
            ("HAS_POTENTIAL_SHADER_MODIFYING_FEATURES", block(source, "bool HasPotentialShaderModifyingFeatures(")),
            ("DELETE_FEATURE_FILES", block(source, "bool DeleteFeatureFiles(")),
            ("DISABLE_FOR_CONFLICT", block(feature, "void Feature::DisableForConflict(")),
            ("LEGACY_UTILITY_ALIAS", block(legacy_utility, "bool LegacyUtilityCompatibility::IsAlias(")),
            ("KNOWN_FEATURE", block(feature, "bool Feature::IsFeatureKnown(")),
            ("OBSOLETE_FEATURE", block(source, "bool IsObsoleteFeature(")),
            ("ORPHAN_SCANNER", block(source, "void ScanForOrphanedFeatureINIs(")),
        ):
            driver = driver.replace(marker, value)
        with tempfile.TemporaryDirectory(prefix="csx-feature-scanner-") as temporary:
            directory = Path(temporary)
            cpp = directory / "scanner.cpp"
            exe = directory / "scanner.exe"
            cpp.write_text(driver, encoding="utf-8")
            command = [compiler, "/nologo", "/std:c++20", "/EHsc", "/O2", "/W4", "/WX",
                       f"/I{ROOT / 'include'}", f"/I{ROOT / 'src'}", str(cpp), f"/Fe:{exe}"]
            compiled = subprocess.run(command, cwd=directory, capture_output=True, text=True, timeout=60)
            self.assertEqual(compiled.returncode, 0, compiled.stdout + compiled.stderr)
            result = subprocess.run([str(exe), str(directory)], capture_output=True, text=True, timeout=15)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
