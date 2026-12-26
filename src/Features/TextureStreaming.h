#pragma once

#include "Feature.h"
#include "TextureStreaming/Settings.h"
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>

/** Configurable residency and load-time sizing for validated static DDS material textures. */
struct TextureStreaming : Feature
{
	static TextureStreaming& Instance();
	TextureStreaming();
	~TextureStreaming();
	std::string GetName() override { return "Texture Streaming"; }
	std::string GetShortName() override { return "TextureStreaming"; }
	bool SupportsVR() override { return true; }
	bool IsCore() const override { return true; }
	std::string_view GetCategory() const override { return FeatureCategories::kDisplay; }
	std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override;
	void PostPostLoad() override;
	void Reset() override;
	/** Capture world camera and material sampling before later UI passes overwrite renderer state. */
	void CaptureWorldDemand(float mipBias);
	void DrawSettings() override;
	std::vector<std::string> GetPerformancePresetNames() const override;
	std::string GetPerformancePresetName() const override;
	bool ApplyPerformancePreset(std::string_view name) override;
	json CapturePerformanceCostMeasurementState() const override;
	void RestorePerformanceToggleState(const json& settings) override;
	SettingsHeaderStatus GetSettingsHeaderStatus() const override;
	void DrawSettingsEnabledControl() override;
	bool SupportsPerformanceProfileToggle() const override { return true; }
	const char* GetPresetConflictReason() const override;
	bool IsPerformanceCostMeasurementEnabled() const override;
	void SetPerformanceCostMeasurementEnabled(bool value) override;
	const char* GetPerformanceToggleBlockReason() const override;
	void LoadSettings(nlohmann::json&) override;
	void SaveSettings(nlohmann::json&) override;
	void RestoreDefaultSettings() override;
	/** Thread-safe settings update; omitted categories and modes retain the current selection.
	 * GPU work remains owned by the completed-frame service. */
	void Configure(bool enabled, std::uint32_t maximumDrop, std::optional<StreamingTextures::Categories> categories = std::nullopt,
		std::optional<StreamingTextures::Modes> modes = std::nullopt, std::optional<StreamingTextures::Options> options = std::nullopt);
#ifdef DEVBENCH_BRIDGE_ENABLED
	/** Legacy developer API alias for the persistent continuous trigger; requires enabled streaming. */
	void SetDebugForceStreaming(bool enabled);
#endif
	/** Explicit diagnostic snapshot; counters and logical capacities do not measure physical VRAM relief. */
	nlohmann::json GetStatus() const;

private:
	/** Preserve caller-owned options while applying a preset under the settings mutex. */
	void ConfigureLocked(bool enabled, std::uint32_t maximumDrop, std::optional<StreamingTextures::Categories> categories,
		std::optional<StreamingTextures::Modes> modes, std::optional<StreamingTextures::Options> options);
	struct State;
	std::unique_ptr<State> state;
};
