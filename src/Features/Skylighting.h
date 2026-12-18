#pragma once

#include "Skylighting/ReceiverCulling.h"
#include <atomic>
#include <optional>

namespace CSX::ProfilerRecording
{
	struct SkylightingSchedule;
}

struct Skylighting : Feature
{
private:
	static constexpr std::string_view MOD_ID = "139352";
	bool HasProbeUpdateResources() const;
	float3 GetProbeCellSize() const;
	float3 GetProbeCell(float3 a_eyePosition) const;
	/** @brief Returns a cutoff only when the capture height matches a recent world grid. */
	std::optional<float> GetOcclusionCullBelowZ(const std::optional<float3>& worldEyePosition) const;
	SkylightingReceiverCulling::Grid GetReceiverGrid(float3 cell, uint start, uint count) const;
	void PrepareReceiverCulling(const std::optional<float3>& worldEyePosition, RE::NiCamera* camera);
	void CompleteReceiverCulling();
	void EndReceiverCollection();
	// Borrowed only while the owning RenderOcclusion call collects its mask geometry.
	RE::NiCamera* receiverCamera = nullptr;
	struct WorldProbeGrid
	{
		float bottomZ;
		uint32_t frame;
	};
	std::optional<WorldProbeGrid> worldProbeGrid;
	std::optional<float> occlusionCullBelowZ;
	/** @brief Schedule against the world eye saved before precipitation changes the camera. */
	template <bool detailed = false>
	bool PrepareOcclusionCapture(const std::optional<float3>& worldEyePosition, CSX::ProfilerRecording::SkylightingSchedule* detail = nullptr);
	/** Keep capture-direction sequence state shared across recording modes. */
	float3 GetOcclusionDirection();
	/** Compile optional capture bookkeeping out of the ordinary render path. */
	template <bool detailed>
	void RenderOcclusionImpl();
	bool probeUpdateBufferEnabled = false;
	bool probeUpdateShadowDataAvailable = false;
	/** @brief Clears directional history with valid UAVs and the visibility SRV unbound. */
	void ClearShadowHistory();

public:
	virtual bool SupportsVR() override { return true; };

	virtual inline std::string GetName() override { return "Skylighting"; }
	virtual inline std::string GetShortName() override { return "Skylighting"; }
	virtual inline std::string GetFeatureModLink() override { return MakeNexusModURL(MOD_ID); }
	virtual inline std::string_view GetShaderDefineName() override { return "SKYLIGHTING"; }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kLighting; }
	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return {
			"Shades ambient light where objects block the sky.",
			{ "Sky occlusion calculation for ambient lighting",
				"Directional skylighting based on environment geometry",
				"Enhanced ambient lighting for outdoor scenes",
				"Support for varying sky illumination intensities",
				"Integration with existing lighting systems" }
		};
	}
	virtual bool HasShaderDefine(RE::BSShader::Type) override { return true; };

	virtual void RestoreDefaultSettings() override;
	std::vector<std::string> GetPerformancePresetNames() const override;
	std::string GetPerformancePresetName() const override;
	bool ApplyPerformancePreset(std::string_view a_name) override;
	virtual void DrawSettings() override;
	virtual bool HasPerformanceSettings() const override { return true; }
	virtual void DrawPerformanceSettings(bool a_advanced) override;
	virtual bool SupportsPerformanceCostMeasurement() const override { return true; }
	/** Keeps the overview toggle independent of scene activity and resource readiness. */
	bool IsPerformanceToggleEnabled() const override { return settings.EnableSkylighting; }
	virtual bool IsPerformanceCostMeasurementEnabled() const override;
	virtual bool IsPerformanceCostMeasurementReady() const override;
	virtual void SetPerformanceCostMeasurementEnabled(bool a_enabled) override;
	virtual const char* GetPerformanceCostMeasurementWaitText() const override;
	virtual double GetPerformanceCostMeasurementSettleSeconds(bool a_targetEnabled) const override;
	virtual json CapturePerformanceSettingsState() const override;
	virtual json CapturePerformanceCostMeasurementState() const override;
	virtual void RestorePerformanceCostMeasurementState(const json& a_state) override;

	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;

	virtual void SetupResources() override;
	virtual void SetupRenderTargetResources() override;
	virtual void ClearShaderCache() override;
	void CompileComputeShaders();

	virtual void Prepass() override;
	virtual void EarlyPrepass() override;

	virtual void PostPostLoad() override;
	virtual bool IsCore() const override { return true; };

	//////////////////////////////////////////////////////////////////////////////////

	struct Settings
	{
		static constexpr float kWorldCellSize = 4096.0f;
		static constexpr float kPerformanceProbeFieldSizeCells = 2.5f;
		static constexpr float kBalancedProbeFieldSizeCells = 3.1666667f;
		static constexpr float kDefaultProbeFieldSizeCells = kBalancedProbeFieldSizeCells;
		static constexpr float kMinProbeFieldSizeCells = kPerformanceProbeFieldSizeCells;
		static constexpr float kMaxProbeFieldSizeCells = 8.0f;
		static constexpr float kDefaultProbeFieldSize = kWorldCellSize * kDefaultProbeFieldSizeCells;

		float MaxZenith = 3.1415926f / 2.f;  // 90 deg
		float MinDiffuseVisibility = 0.1f;
		float MinSpecularVisibility = 0.1f;
		float ProbeFieldSize = kDefaultProbeFieldSize;  // XY probe field size in world units
		uint ProbeGridQuality = 1;                      // 0: performance, 1: balanced, 2: quality
		bool EnableSkylighting = true;
		bool EnableIncrementalProbeUpdates = true;
		bool EnableReceiverCulling = true;
		uint StableSliceCount = 11;
		bool EnableReducedUpdateFrequency = true;
		uint OcclusionUpdateInterval = 6;
		uint ProbeUpdateInterval = 13;
		bool IncludeMarkedRoofOccluders = true;
	} settings;

	struct SkylightingCB
	{
		REX::W32::XMFLOAT4X4 OcclusionViewProj;
		float4 OcclusionSHBasis4Pi;

		float3 PosOffset;  // cell origin in camera model space
		uint PosOffsetPadding;
		uint ArrayOrigin[3];  // xyz: array origin
		uint Enabled;
		int ValidMargin[4];
		uint ArrayDims[3];
		float ProbeFieldSize;

		float MinDiffuseVisibility;
		float MinSpecularVisibility;
		uint ProbeUpdateSliceStart;
		uint ProbeUpdateSliceCount;
		uint ShadowDataAvailable;
		uint AccumulateOcclusion;
		uint ShadowDataPadding[2];
		REX::W32::XMFLOAT4X4 ZenithViewProj;
		float3 ZenithOffset;
		uint ZenithValid;
	};
	static_assert(sizeof(SkylightingCB) == 256);

	SkylightingCB GetCommonBufferData(bool a_inWorld);
	bool IsRuntimeActive() const { return loaded && settings.EnableSkylighting && !resourceRebuildFailed.load(std::memory_order_acquire); }
	bool HasCurrentShadowData() const;

	winrt::com_ptr<ID3D11SamplerState> comparisonSampler = nullptr;

	Texture2D* texOcclusion = nullptr;
	Texture2D* texZenithOcclusion = nullptr;
	Texture3D* texProbeArray = nullptr;
	Texture3D* texAccumFramesArray = nullptr;
	ID3D11Device* resourceDevice = nullptr;
	Texture3D* texShadowBitmask = nullptr;
	Texture3D* texShadowVisibility = nullptr;

	winrt::com_ptr<ID3D11ComputeShader> probeUpdateCompute = nullptr;

	// misc parameters
	uint probeArrayDims[3] = { 256, 256, 128 };

	// cached variables
	std::optional<SkylightingReceiverCulling::Capture> receiverCapture;
	bool receiverCullingUnsupported = false;
	static constexpr uint kZenithCaptureInterval = 7;
	static constexpr float kZenithOcclusionExtent = 4096.0f;
	static constexpr uint kCoverageUnknown = 2;
	static constexpr uint kProbeCoverageShift = 13;
	REX::W32::XMFLOAT4X4 zenithTransform{};
	float3 zenithEyePosition{};
	uint32_t zenithCaptureFrame = 0;
	bool zenithValid = false;
	bool zenithEyePending = false;
	bool zenithFrame = false;
	std::atomic_bool queuedRebuildSkylighting{ false };
	std::atomic_bool resourceRebuildFailed{ false };
	std::optional<uint32_t> runtimeSettingsFrame;
	std::atomic_bool queuedResetSkylighting{ true };
	bool needsOcclusionRefresh = true;
	std::optional<bool> previousInteriorState;
	bool shadowHistoryNeedsReset = false;
	bool inOcclusion = false;
	REX::W32::XMFLOAT4X4 OcclusionTransform;
	float4 OcclusionDir;
	uint frameCount = 0;
	std::optional<uint32_t> lastOcclusionRenderFrame;
	std::optional<uint32_t> lastOcclusionScheduleFrame;
	uint occlusionScheduleCount = 0;
	// Capture tokens are retired after consumption or rejection due to eye movement.
	std::optional<uint> lastProbeUpdateCapture;
	std::optional<uint32_t> lastProbeUpdateFrame;
	uint occlusionCaptureCorner = 0;
	uint nextOcclusionCorner = 0;
	uint probeUpdateCapture = 0;
	float3 prevCellID = { 0, 0, 0 };
	float3 probeUpdateCellID = { 0, 0, 0 };
	float4 occlusionSHBasis4Pi = { 3.5449078f, 0, 0, 0 };
	uint probeUpdateSliceStart = 0;
	uint probeUpdateSliceCount = 128;
	uint probeUpdateSliceCursor = 0;
	uint probeUpdateCornerMask = 0;
	uint activeSliceCount = 0;
	// Fifteen confidence samples require fifteen complete quadrant sweeps.
	static constexpr uint kProbeHistoryWarmupUpdates = 60;
	uint forcedFullUpdateFrames = kProbeHistoryWarmupUpdates;
	bool forceProbeUpdateThisFrame = true;

	/** @brief Queues a render-thread history rebuild without touching graphics resources. */
	void QueueResetSkylighting(bool rebuild = false);
	/** @brief Block sampling while reset/rebuild work is pending or failed. */
	bool HasPendingReset() const;
	/** @brief Clears probe history on the render thread and requires a fresh occlusion capture. */
	void ResetSkylighting();
	/** @brief Checks the render-thread location state and invalidates history on transitions. */
	bool UpdateInteriorState();
	void ApplyProbeGridQuality();

	std::chrono::time_point<std::chrono::system_clock> lastUpdateTimer = std::chrono::system_clock::now();

	//////////////////////////////////////////////////////////////////////////////////

	// Hooks
	struct BSLightingShaderProperty_GetPrecipitationOcclusionMapRenderPassesImpl
	{
		using Function = RE::BSShaderProperty::RenderPassArray*(RE::BSLightingShaderProperty*, RE::BSGeometry*, uint32_t, RE::BSGraphics::BSShaderAccumulator*);
		template <bool detailed>
		static RE::BSShaderProperty::RenderPassArray* thunk(RE::BSLightingShaderProperty* property, RE::BSGeometry* geometry, uint32_t renderMode, RE::BSGraphics::BSShaderAccumulator* accumulator);
		static RE::BSShaderProperty::RenderPassArray* DetailedThunk(RE::BSLightingShaderProperty* property, RE::BSGeometry* geometry, uint32_t renderMode, RE::BSGraphics::BSShaderAccumulator* accumulator);
		static inline REL::Relocation<Function> func;
	};

	void RenderOcclusion();

	struct Main_Precipitation_RenderOcclusion
	{
		static void thunk();
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct SetViewFrustum
	{
		static void thunk(RE::NiCamera* a_camera, RE::NiFrustum* a_frustum);
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct SetViewFrustumVR
	{
		static void thunk(RE::NiCamera* a_camera, RE::NiFrustum* a_frustum, uint a_eyeIndex);
		static inline REL::Relocation<decltype(thunk)> func;
	};

	// Event handler
	class MenuOpenCloseEventHandler : public RE::BSTEventSink<RE::MenuOpenCloseEvent>
	{
	public:
		virtual RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent* a_event, RE::BSTEventSource<RE::MenuOpenCloseEvent>*);

		static bool Register()
		{
			static MenuOpenCloseEventHandler singleton;
			auto ui = globals::game::ui;

			if (!ui) {
				logger::error("UI event source not found");
				return false;
			}

			ui->GetEventSource<RE::MenuOpenCloseEvent>()->AddEventSink(&singleton);

			logger::info("Registered {}", typeid(singleton).name());

			return true;
		}
	};
};
