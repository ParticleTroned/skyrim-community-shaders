#include "ABTesting.h"
#include "Features/PerformanceOverlay.h"
#include "Menu.h"
#include "Menu/PerformanceTuningRenderer.h"
#include "Menu/ProfilerRecordingUI.h"
#include "Menu/SettingsPage.h"
#include "Menu/ThemeManager.h"
#include "State.h"
#include "Utils/FileSystem.h"
#include "Utils/UI.h"
#include <algorithm>
#include <cmath>
#include <fmt/format.h>
#include <fstream>
#include <imgui.h>

ABTestingManager* ABTestingManager::GetSingleton()
{
	static ABTestingManager singleton;
	return &singleton;
}

void ABTestingManager::SetTestInterval(uint32_t interval)
{
	testInterval = std::min(interval, kMaxTestInterval);
	if (testInterval == 0)
		Disable();
}

void ABTestingManager::Enable()
{
	if (PerformanceTuningRenderer::HasActiveMeasurements() || MenuUI::ProfilerRecordingUI::HasPendingStart()) {
		logger::warn("A/B testing refused while another measurement owns settings");
		return;
	}
	if (!abTestingEnabled && testInterval > 0) {
		if (globals::menu && !globals::menu->SaveUIPreferences())
			return;
		auto* state = globals::state;
		auto& performanceOverlay = globals::features::performanceOverlay;

		logger::info("Starting A/B testing with current settings as Variant B (TEST), interval {} seconds.", testInterval);

		// Preserve overlay enabled state before config operations
		bool overlayWasEnabled = performanceOverlay.settings.ShowInOverlay;

		// Save current settings as TEST variant (Variant B) in memory
		testConfigSnapshot = nlohmann::json::object();
		state->SaveToJson(testConfigSnapshot);
		hasTestSnapshot = true;

		// Load and cache USER settings in memory (to avoid disk I/O during swaps)
		userConfigSnapshot = nlohmann::json::object();
		state->Load(State::ConfigMode::USER);
		state->SaveToJson(userConfigSnapshot);
		hasUserSnapshot = true;

		// Load TEST variant to start with (user's configured test settings)
		state->LoadFromJson(testConfigSnapshot);
		usingTestConfig = true;

		abTestingEnabled = true;

		// Initialize QueryPerformanceCounter timing
		if (timingFrequency.QuadPart == 0) {
			QueryPerformanceFrequency(&timingFrequency);
		}
		QueryPerformanceCounter(&lastTestSwitch);

		// Restore overlay enabled state after config operations
		performanceOverlay.settings.ShowInOverlay = overlayWasEnabled;

		aggregator.Clear();
		aggregator.SetSettleFrames(kABSwitchSettleFrames);
		performanceOverlay.ClearABTestSettingsDiff();
		aggregator.OnABSwitch(ABVariant::B);

		logger::info("A/B Testing enabled - starting with Variant B (TEST). Both variants cached in memory for unbiased swapping.");
	}
}

void ABTestingManager::Disable()
{
	if (abTestingEnabled) {
		aggregator.OnTestEnd();
		auto* state = globals::state;
		auto& performanceOverlay = globals::features::performanceOverlay;

		// Preserve overlay enabled state
		bool overlayWasEnabled = performanceOverlay.settings.ShowInOverlay;

		logger::info("Disabling A/B testing. Restoring to Variant B (TEST) config from memory.");

		// Restore TEST config from memory snapshot (no disk read)
		if (hasTestSnapshot) {
			state->LoadFromJson(testConfigSnapshot);
			usingTestConfig = true;
		} else {
			logger::warn("No TEST snapshot available, staying with current config.");
		}

		abTestingEnabled = false;

		performanceOverlay.settings.ShowInOverlay = overlayWasEnabled;
	}
}

void ABTestingManager::Update()
{
	if (!abTestingEnabled)
		return;

	auto* state = globals::state;
	auto& performanceOverlay = globals::features::performanceOverlay;

	// Check if it's time to swap
	LARGE_INTEGER currentTime;
	QueryPerformanceCounter(&currentTime);
	float seconds = (currentTime.QuadPart - lastTestSwitch.QuadPart) / static_cast<float>(timingFrequency.QuadPart);
	auto remaining = static_cast<float>(testInterval) - seconds;

	if (remaining < 0.0f) {
		bool overlayWasEnabled = performanceOverlay.settings.ShowInOverlay;

		// Swap between variants
		usingTestConfig = !usingTestConfig;
		logger::info("A/B Test swap to {} (from memory snapshot)",
			usingTestConfig ? "Variant B (TEST)" : "Variant A (USER)");

		if (usingTestConfig) {
			// Swap to TEST - load from memory snapshot (no disk I/O)
			if (hasTestSnapshot) {
				state->LoadFromJson(testConfigSnapshot);
			} else {
				logger::error("TEST snapshot missing! Cannot swap to Variant B.");
				usingTestConfig = false;  // Stay on USER
			}
		} else {
			// Swap to USER - load from memory snapshot (no disk I/O)
			if (hasUserSnapshot) {
				state->LoadFromJson(userConfigSnapshot);
			} else {
				logger::error("USER snapshot missing! Cannot swap to Variant A.");
				usingTestConfig = true;  // Stay on TEST
			}
		}

		performanceOverlay.settings.ShowInOverlay = overlayWasEnabled;
		QueryPerformanceCounter(&lastTestSwitch);

		// Notify the A/B test aggregator of the variant switch
		aggregator.OnABSwitch(usingTestConfig ? ABVariant::B : ABVariant::A);
	}
}

void ABTestingManager::DrawSettingsUI()
{
	auto& performanceOverlay = globals::features::performanceOverlay;

	MenuUI::SectionPanelScope sectionPanels;
	MenuUI::SectionHeading("A/B Testing", "Compare two CSX configurations, including loaded feature and shader settings, by switching between them and collecting performance results. This is separate from stutter recording.");
	ImGui::Spacing();

	if (abTestingEnabled) {
		ImGui::Text("%s : %.1fs left",
			GetVariantLabel(),
			GetRemainingSeconds());

		auto differences = GetConfigDifferencesForDisplay();
		if (!differences.empty()) {
			ImGui::TextDisabled("%zu setting%s changed from USER.",
				differences.size(),
				differences.size() == 1 ? "" : "s");
		}
		ImGui::Spacing();
	}

	const float availableWidth = std::max(0.0f, ImGui::GetContentRegionAvail().x);
	const float minSliderWidth = std::min(160.0f, availableWidth);
	ImGui::SetNextItemWidth(std::clamp(availableWidth * 0.55f, minSliderWidth, availableWidth));
	const bool measurementActive = !abTestingEnabled && (PerformanceTuningRenderer::HasActiveMeasurements() || MenuUI::ProfilerRecordingUI::HasPendingStart());
	{
		auto disabled = Util::DisableGuard(measurementActive);
		int interval = static_cast<int>(testInterval);
		if (Util::Widgets::SliderInt("A/B Test Interval", &interval, 0, static_cast<int>(kMaxTestInterval))) {
			bool overlayWasEnabled = performanceOverlay.settings.ShowInOverlay;
			SetTestInterval(static_cast<uint32_t>(std::max(interval, 0)));
			if (testInterval > 0 && !abTestingEnabled) {
				Enable();
			} else {
				logger::info("Setting new A/B test interval {}.", testInterval);
			}
			performanceOverlay.settings.ShowInOverlay = overlayWasEnabled;
		}
	}

	Util::AddTooltip(measurementActive ?
						 "Stop the active measurement, including stutter recording, before starting A/B testing." :
						 "Compare CSX settings, including settings for loaded features and shaders. First save configuration A using Save settings, then change the CSX controls you want to test without saving; those current values become B. Set an interval above 0 seconds to start. CSX alternates between A and B; the first B interval is warm-up and transition frames are excluded. View results and setting differences in the performance overlay. Set the interval to 0 to stop and restore B. Settings that require a restart cannot be compared live. This does not record stutters.");
}

const char* ABTestingManager::GetVariantLabel() const
{
	if (aggregator.IsWarmingUp())
		return "Variant B (TEST) warm-up";
	return usingTestConfig ? "Variant B (TEST)" : "Variant A (USER)";
}

float ABTestingManager::GetRemainingSeconds() const
{
	if (!abTestingEnabled || timingFrequency.QuadPart == 0) {
		return static_cast<float>(testInterval);
	}

	LARGE_INTEGER currentTime;
	QueryPerformanceCounter(&currentTime);
	const float seconds = (currentTime.QuadPart - lastTestSwitch.QuadPart) / static_cast<float>(timingFrequency.QuadPart);
	return std::max(0.0f, static_cast<float>(testInterval) - seconds);
}

std::vector<std::string> ABTestingManager::GetConfigDifferencesForDisplay() const
{
	std::vector<std::string> differences;

	if (!hasTestSnapshot || !hasUserSnapshot)
		return differences;

	auto diffEntries = Util::FileSystem::DiffJson(userConfigSnapshot, testConfigSnapshot, 0.0001f);

	// Format diff entries for display
	for (const auto& entry : diffEntries) {
		std::string path = entry.path;
		std::string aVal = entry.aValue;
		std::string bVal = entry.bValue;

		// Clean up JSON path (remove leading slash and simplify)
		if (!path.empty() && path[0] == '/') {
			path = path.substr(1);
			// Replace slashes with dots for readability
			std::replace(path.begin(), path.end(), '/', '.');
		}

		// Skip version changes (not relevant to user)
		if (path == "Version")
			continue;

		// Truncate long values
		if (aVal.length() > 30)
			aVal = aVal.substr(0, 27) + "...";
		if (bVal.length() > 30)
			bVal = bVal.substr(0, 27) + "...";

		// Format: "path: oldValue -> newValue"
		differences.push_back(fmt::format("{}: {} -> {}", path, aVal, bVal));
	}

	return differences;
}

std::vector<SettingsDiffEntry> ABTestingManager::GetConfigDiffEntries(float epsilon) const
{
	if (!hasTestSnapshot || !hasUserSnapshot)
		return {};

	return Util::FileSystem::DiffJson(userConfigSnapshot, testConfigSnapshot, epsilon);
}

void ABTestingManager::ClearCachedSnapshots()
{
	if (abTestingEnabled) {
		logger::warn("Cannot clear A/B configuration snapshots while a test is active.");
		return;
	}
	testConfigSnapshot.clear();
	userConfigSnapshot.clear();
	hasTestSnapshot = false;
	hasUserSnapshot = false;
}

std::vector<std::string> ABTestingManager::GetConfigDifferences() const
{
	// Keep this for DrawOverlayUI to avoid circular dependencies
	return GetConfigDifferencesForDisplay();
}

void ABTestingManager::DrawOverlayUI()
{
	if (!abTestingEnabled)
		return;
	if (globals::menu && globals::menu->IsEnabled)
		return;

	// Scale position for resolution
	const float pos = ThemeManager::Constants::OVERLAY_WINDOW_POSITION * Util::GetUIScale();
	ImGui::SetNextWindowBgAlpha(0.85f);
	ImGui::SetNextWindowPos(ImVec2(pos, pos));
	if (!ImGui::Begin("A/B Testing", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings)) {
		ImGui::End();
		return;
	}

	// Show current variant and time
	ImGui::Text(fmt::format("{} : {:.1f}s left",
		GetVariantLabel(), GetRemainingSeconds())
			.c_str());

	// Show what changed (for both variants)
	if (hasTestSnapshot) {
		auto differences = GetConfigDifferences();

		if (!differences.empty()) {
			ImGui::Separator();

			constexpr size_t MAX_CHANGES_DISPLAYED = 10;  // Show max 10 individual changes, otherwise show count
			if (differences.size() <= MAX_CHANGES_DISPLAYED) {
				ImGui::TextUnformatted("Changes from USER:");
				for (const auto& diff : differences) {
					ImGui::BulletText("%s", diff.c_str());
				}
			} else {
				ImGui::Text("%zu settings changed", differences.size());
			}
		}
	}

	ImGui::End();
}
