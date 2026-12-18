#pragma once

#include "TerrainTessellation/TerrainTessellationDecalDiagnostics.h"
#include "TerrainTessellationSettings.h"

#include <atomic>
#include <memory>
#include <mutex>

/** @brief Smooths native landscape patches with shared fixed or adaptive quad tessellation. */
struct TerrainTessellation : Feature
{
	using Settings = TerrainTessellationPolicy::Settings;

	TerrainTessellation();
	~TerrainTessellation();
	std::string GetName() override { return "Terrain Tessellation"; }
	std::string GetShortName() override { return "TerrainTessellation"; }
	std::string_view GetCategory() const override { return FeatureCategories::kLandscapeAndTextures; }
	bool SupportsVR() override { return true; }
	std::string_view GetShaderCacheAbiVersion() override { return "7"; }
	std::string_view GetShaderDefineName() override { return "TERRAIN_TESSELLATION"; }
	bool HasShaderDefine(RE::BSShader::Type type) override { return type == RE::BSShader::Type::Lighting; }
	std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return { "Smooths the shape of loaded landscape with GPU tessellation.",
			{ "Fixed and adaptive detail can be compared while playing",
				"Adjustable curvature, broad smoothing and surface lighting",
				"Optional material displacement with conservative and aggressive parallax replacement",
				"Preserves landscape materials and terrain collision" } };
	}

	/** Returns one coherent requested configuration without exposing mutable state. */
	Settings GetSettings() const;
	/** Validates the entire configuration before staging it for the next render frame. */
	void SetSettings(const Settings& settings);
	/** Applies only supplied fields while holding the configuration lock, preserving concurrent edits. */
	void ApplySettingsPatch(const json& patch);
	void DrawSettings() override;
	void DrawSettingsEnabledControl() override;
	void LoadSettings(json&) override;
	void SaveSettings(json&) override;
	void RestoreDefaultSettings() override;
	void ValidateSettingsForSave(const json&) const override;
	SettingsHeaderStatus GetSettingsHeaderStatus() const override;
	bool SupportsPerformanceCostMeasurement() const override { return true; }
	bool IsPerformanceCostMeasurementEnabled() const override { return GetSettings().Enabled; }
	bool IsPerformanceCostMeasurementReady() const override;
	const char* GetPerformanceCostMeasurementWaitText() const override { return "Waiting for terrain resources and frame settings"; }
	void SetPerformanceCostMeasurementEnabled(bool enabled) override;
	json CapturePerformanceCostMeasurementState() const override { return GetSettings(); }
	void RestorePerformanceCostMeasurementState(const json& state) override { RestorePerformanceToggleState(state); }
	void RestorePerformanceToggleState(const json& state) override;

	void SetupResources() override;
	void PostPostLoad() override;
	void Reset() override;
	void ClearShaderCache() override;
	struct RecoveryStatus
	{
		bool retryAvailable = false, retryPending = false, restartRequired = false;
	};
	/** Reports whether a failed surface can be rebuilt without replacing its device or safety hooks. */
	RecoveryStatus GetRecoveryStatus() const;
	/** Queues one recovery at a safe render-frame boundary without changing settings. */
	bool RequestRetry();
	/** Copies terrain source data after the engine finishes constructing its materials. */
	void CaptureLand(RE::TESObjectLAND* land);
	/** Records a candidate landscape pass without changing native D3D bindings. */
	void BeginPass(RE::BSShader* shader, RE::BSRenderPass* pass);
	/** Clears the candidate pass; each replacement draw restores its own bindings. */
	void EndPass();
	/** Replaces a complete native terrain draw, or leaves the engine draw untouched. */
	bool Draw(UINT indexCount, UINT instances, UINT startIndex, INT baseVertex, UINT startInstance);
	bool HasActivePass() const noexcept { return activePass.load(std::memory_order_relaxed); }

#ifdef DEVBENCH_BRIDGE_ENABLED
	/** Reports joined complete cells in the last completed frame. */
	uint32_t GetSharedBorderCells() const;
	/** Copies the last completed frame's decal coverage counters. */
	TerrainTessellationDecals::Diagnostics GetDecalDiagnostics() const;
	/** Reports readiness and cached terrain coverage without issuing GPU work. */
	json GetStatus() const;
	/** Inspects or stages a validated session configuration. */
	json Control(const json& args);
#endif

private:
	struct Runtime;
	struct Hooks;
	void Fail(std::string_view reason, bool requiresRestart = false) noexcept;
	void ProcessRetry();
	bool RetainNativeDraw();
	void ResetTemporalHistory() noexcept;
	mutable std::mutex settingsMutex;
	Settings requested;
	std::unique_ptr<Runtime> runtime;
	std::atomic_bool activePass{ false };
	std::atomic_bool requestedEnabled{ Settings{}.Enabled };
	std::atomic_bool settingsPending{ true };
};
