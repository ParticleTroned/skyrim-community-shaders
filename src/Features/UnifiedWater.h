#pragma once
#include "OverlayFeature.h"
#include "UnifiedWater/Flowmap.h"
#include "UnifiedWater/ReflectionCapture.h"
#include "UnifiedWater/WaterCache.h"
#include "UnifiedWater/WaterLOD.h"

#include <atomic>

struct UnifiedWater : OverlayFeature
{
	virtual inline std::string GetName() override { return "Unified Water"; }
	virtual inline std::string GetShortName() override { return "UnifiedWater"; }
	virtual inline std::string_view GetShaderDefineName() override { return "UNIFIED_WATER"; }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kWater; }
	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return {
			"Keeps nearby and distant water consistent in colour, lighting and appearance.",
			{ "Shared water colour and surface appearance",
				"Shore and shallow-water transitions",
				"Water depth and surface separation",
				"Optional optimized distant water meshes" }
		};
	}
	virtual inline bool HasShaderDefine(RE::BSShader::Type) override { return true; }

	struct Settings
	{
		std::uint32_t SurfaceVisibilityModelVersion = 12;
		bool UseOptimisedMeshes = true;
		float3 WaterTintColor = { 0.0f, 0.35f, 1.0f };
		float WaterTintStrength = 0.0f;
		float ShallowWaterStrength = 1.0f;
		float ShoreContactMinFadePixels = 2.0f;
		float ShoreDepthBlendRangeUnits = 10.0f;
		float ShallowSurfaceDepthRangeUnits = 256.0f;
	};

	struct alignas(16) CommonBufferData
	{
		float ShallowWaterStrength;
		float ShoreContactMinFadePixels;
		float ShoreDepthBlendRangeUnits;
		float ShallowSurfaceDepthRangeUnits;
		float3 WaterTintColor;
		float WaterTintStrength;
	};
	static_assert(alignof(CommonBufferData) == 16);
	static_assert(sizeof(CommonBufferData) == 32);

	Settings settings;
	CommonBufferData GetCommonBufferData() const;

	struct TESWaterSystem_InitializeWater_SetWaterShaderMaterialParams
	{
		static void thunk(RE::TESWaterForm* form, RE::BSWaterShaderMaterial* material);
		static inline REL::Relocation<decltype(thunk)> func;
	};

	/** @brief Repairs shared raw material pointers under the water-system lock before native water initialization. */
	struct TESWaterSystem_AddWater
	{
		static void thunk(RE::TESWaterSystem* waterSystem, RE::NiAVObject* water, RE::TESWaterForm* waterType, float waterHeight, const RE::BSTArray<RE::NiPointer<RE::BSMultiBoundAABB>>* multiBounds, bool noDisplacement, bool isProcedural);
		/// Initializes native materials, including replacements; caller holds the water-system lock.
		static void InitializeLocked(RE::TESWaterSystem* waterSystem, RE::NiAVObject* water, RE::TESWaterForm* waterType, float waterHeight, const RE::BSTArray<RE::NiPointer<RE::BSMultiBoundAABB>>* multiBounds, bool noDisplacement, bool isProcedural);
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSWaterShaderMaterial_ComputeCRC32
	{
		static int32_t thunk(RE::BSWaterShaderMaterial* material, uint32_t srcHash);
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BGSTerrainChunk_Attach
	{
		static void thunk(RE::BGSTerrainChunk* block);
		static inline REL::Relocation<decltype(thunk)> func;
	};

	/** @brief Reattaches generated roots without registering their tiles as native water. */
	struct TESWaterSystem_AddLODWater
	{
		static void thunk(RE::TESWaterSystem* waterSystem, RE::NiAVObject* water, RE::TESWorldSpace* worldSpace, RE::NiNode* root, RE::BSMultiBoundNode* bound, bool enableLODWaterHeight);
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BGSTerrainChunk_Detach
	{
		static void thunk(RE::BGSTerrainChunk* block);
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BGSTerrainNode_UpdateWaterMeshSubVisibility
	{
		static void thunk(const RE::BGSTerrainNode* node, RE::BSMultiBoundNode* waterParent);
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct TES_SetWorldSpace
	{
		static void thunk(RE::TES* tes, RE::TESWorldSpace* worldSpace, bool isExterior);
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct TES_DestroySkyCell
	{
		static void thunk(RE::TES* tes);
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSWaterShader_SetupGeometry
	{
		static void thunk(RE::BSShader* waterShader, RE::BSRenderPass* pass, uint32_t renderFlags);
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct TESWaterSystem_UpdateDisplacementMeshPosition
	{
		static void thunk(RE::TESWaterSystem* waterSystem);
		static inline REL::Relocation<decltype(thunk)> func;
	};

	class MenuOpenCloseEventHandler : public RE::BSTEventSink<RE::MenuOpenCloseEvent>
	{
	public:
		RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent* event, RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override;

		static bool Register();
	};

	virtual void DrawSettings() override;
	/** Draws global water tint independently of Visuals profile enablement. */
	static void DrawSurfaceSettings();
	/** Draws global shallow-water visibility and shoreline fades. */
	static void DrawShoreSettings();
	SettingsHeaderStatus GetSettingsHeaderStatus() const override;
	void DrawSettingsEnabledControl() override;
	const char* GetPerformanceProfileReadOnlyReason() const override
	{
		return "Unified Water cannot be disabled in-game. To disable it, uncheck Unified Water in Settings > Startup, save settings and restart the game.";
	}
	bool IsPerformanceToggleEnabled() const override { return loaded; }

	virtual void DrawOverlay() override;
	virtual bool IsOverlayVisible() const override;
	const char* GetOverlayWindowName() const override { return "UWCacheCreationInfo"; }

	virtual void DataLoaded() override;
	/// Uses native shaders until replacement meshes and the flowmap are initialized.
	bool RequiresVanillaWaterShaders() const;
	/// Distinguishes generated tiles from native water during registration and visibility updates.
	bool IsGeneratedWater(const RE::NiAVObject* water) const;
	/// Keeps the native dynamic capture registered before the engine schedules water effects.
	void MaintainReflectionCapture();

	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;

	virtual void RestoreDefaultSettings() override;

	virtual void PostPostLoad() override;

private:
	RE::NiPointer<RE::BSTriShape> waterMesh;
	RE::NiPointer<RE::BSTriShape> optimisedWaterMesh;
	RE::NiPointer<RE::BSMultiBoundNode> waterLODTemplate;
	Flowmap* flowmap = nullptr;
	WaterCache* waterCache = nullptr;

	RE::NiNode** gWaterLOD = nullptr;
	RE::NiPointer<RE::NiSourceTexture>* gFlowMapSourceTex = nullptr;
	int32_t* gFlowMapSize = nullptr;
	float4* gDisplacementCellTexCoordOffset = nullptr;
	RE::NiPoint2* gDisplacementMeshPos = nullptr;
	RE::NiPoint2* gDisplacementMeshFlowCellOffset = nullptr;

	std::atomic<RE::TESWorldSpace*> currentPlayerWorldSpace{ nullptr };
	std::atomic_bool pendingGridRefresh{ false };
	// Only the game-thread displacement update reads or writes these coordinates.
	UnifiedWaterLOD::PendingCells unresolvedWaterCells;
	// Game-thread TES snapshot for visibility updates across loading screens.
	std::atomic<RE::TES*> cachedTes{ nullptr };
	std::atomic_bool exteriorWorldspaceActive{ false };
	std::atomic_bool mapMenuOpen{ false };
	std::atomic_bool waterDataReady{ false };
	// These fields share the engine water-system lock with native array membership.
	UnifiedWaterReflectionCapture reflectionCapture;
	UnifiedWaterLOD waterLOD;
	std::uint32_t reflectionRetryFrames = 0;

	/// Reports usable material initialization and removes temporary registration; requires the water-system lock.
	bool InitializeWaterMaterial(RE::TESWaterSystem& waterSystem, RE::BSTriShape* shape, RE::TESWaterForm* form, float height);
	void RetireReflectionCapture(bool clearSources);

	void SetFlowmapTex() const;
	// Readiness covers safely constructed hook resources. WaterCache publishes
	// generated instruction snapshots independently when asynchronous work ends.
	bool IsWaterDataReady() const;
	bool IsExteriorWorldspaceActive() const;
	/// Updates global root visibility and reports whether exterior water is active.
	bool UpdateWaterLODCull();
	void RefreshWaterGrid();
	static bool LoadOrderChanged(uint64_t& a_hash);
};
