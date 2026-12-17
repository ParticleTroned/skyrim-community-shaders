#pragma once

#include <Tracy/Tracy.hpp>
#include <Tracy/TracyC.h>
#include <Tracy/TracyD3D11.hpp>

#include <Buffer.h>
#include <REX/W32/COMPTR.h>
#include <atomic>
#include <format>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <optional>
#include <utility>

using json = nlohmann::json;

#include <FeatureBuffer.h>

#include "Utils/SkyShaderBindings.h"
#include <Hooks.h>

struct Feature;

class State
{
public:
	struct ShaderDefinesSnapshot
	{
		std::string canonicalText;
		std::string authoredText;
		std::vector<std::pair<std::string, std::string>> defines;
	};

	struct RenderTargetResourcePublication
	{
		// This is a coordinated setup acknowledgement, not an exhaustive inventory
		// of every optional feature resource. Required physical targets are probed
		// separately before render-scale publication.
		uint64_t generation = 0;
		uint32_t width = 0;
		uint32_t height = 0;
		uint32_t loadedFeatureSetupCount = 0;
		ID3D11Device* device = nullptr;
		ID3D11DeviceContext* context = nullptr;
		bool deferredSetupAcknowledged = false;
		bool complete = false;
	};

	struct RenderTargetResourcePublicationDiagnostics
	{
		uint64_t currentGeneration = 0;
		uint64_t completedGeneration = 0;
		uint64_t publishedGeneration = 0;
		uint32_t expectedWidth = 0;
		uint32_t expectedHeight = 0;
		uint32_t publishedWidth = 0;
		uint32_t publishedHeight = 0;
		uint32_t loadedFeatureSetupCount = 0;
		bool evaluated = false;
		bool present = false;
		bool complete = false;
		bool deferredSetupAcknowledged = false;
		bool generationMatchesCurrent = false;
		bool generationMatchesCompleted = false;
		bool dimensionsMatch = false;
		bool deviceMatches = false;
		bool contextMatches = false;
		bool current = false;
	};

	State()
	{
		std::lock_guard<std::mutex> lock(statsMutex);
		for (auto& v : smoothDrawCalls) v = 0.0;
		for (auto& v : drawCalls) v = 0;
		for (auto& v : frameTimePerType) v = 0.0f;
		for (auto& v : smoothFrameTimePerType) v = 0.0f;
		for (auto& v : enabledClasses) v = true;

		// Initialize QueryPerformanceCounter frequency
		frameTimingFrequency.QuadPart = 0;
		frameStartTime.QuadPart = 0;
	}
	std::lock_guard<std::mutex> Lock() { return std::lock_guard<std::mutex>(statsMutex); }

	static State* GetSingleton()
	{
		static State singleton;
		return &singleton;
	}

	bool enabledClasses[RE::BSShader::Type::Total - 1];
	bool enablePShaders = true;
	bool enableVShaders = true;
	bool enableCShaders = true;

	bool updateShader = true;
	bool settingCustomShader = false;
	// Receipts describe the custom stages actually bound during the current technique setup.
	struct TechniqueShaderSelection
	{
		RE::BSGraphics::VertexShader* vertex = nullptr;
		RE::BSGraphics::PixelShader* pixel = nullptr;
		uint32_t vertexDescriptor = 0, pixelDescriptor = 0;
		bool pixelCleared = false;
	} techniqueShaderSelection;
	// A deferred draw must be withheld if neither compatible pixel variant is ready.
	bool deferredPixelShaderMissing = false;
	RE::BSShader* currentShader = nullptr;
	// Only an explicitly bound custom pixel stage proves which shared resources it consumes.
	RE::BSShader::Type selectedCustomPixelShaderType = RE::BSShader::Type::None;
	/** @brief Release owned sky vertex bindings before the engine restores geometry state. */
	void RestoreSkyShaderBindings() { skyShaderBindings.reset(); }
	std::string adapterDescription = "";

	uint32_t currentVertexDescriptor = 0;
	uint32_t currentPixelDescriptor = 0;
	spdlog::level::level_enum logLevel = spdlog::level::info;

	float timer = 0;
	float refractionScale = REL::Module::IsVR() ? 0.25f : 0.5f;  // Default LLF heat warp strength
	static constexpr float kDefaultPbrMetalReflectionScale = 1.0f;
	static constexpr float kDefaultPbrMetalHighlightScale = 0.25f;
	float pbrMetalReflectionScale = kDefaultPbrMetalReflectionScale;  // Global scale for PBR metal reflections
	float pbrMetalHighlightScale = kDefaultPbrMetalHighlightScale;    // Global scale for direct PBR metal highlights
	// Burley SSS human skin controls.
	float sssHumanMaleIntensity = 1.0f;
	float sssHumanMaleSaturation = 1.0f;
	float sssHumanMaleBrightness = 1.0f;
	float sssHumanMaleBaseSaturation = 1.0f;
	float sssHumanFemaleIntensity = 1.0f;
	float sssHumanFemaleSaturation = 1.0f;
	float sssHumanFemaleBrightness = 1.0f;
	float sssHumanFemaleBaseSaturation = 1.0f;
	double smoothDrawCalls[RE::BSShader::Type::Total + 1];
	int drawCalls[RE::BSShader::Type::Total + 1];

	// Frame time tracking per shader type (in milliseconds)
	float frameTimePerType[RE::BSShader::Type::Total + 1];
	float smoothFrameTimePerType[RE::BSShader::Type::Total + 1];

	// Timing state for per-type frame time tracking using QueryPerformanceCounter
	LARGE_INTEGER frameTimingFrequency;
	LARGE_INTEGER frameStartTime;
	bool frameTimingActive = false;

	enum ConfigMode
	{
		DEFAULT,
		USER,
		TEST,
		THEME
	};
	enum class SettingsApplyMode
	{
		Runtime,
		StartupHydration,
	};

	void Draw(bool isCompute);
	void Debug();
	void Reset();
	void Setup();
	void SetupRenderTargetResources();
	void InvalidateRenderTargetResourcePublication() noexcept;
	std::shared_ptr<const RenderTargetResourcePublication> GetRenderTargetResourcePublication() const
	{
		return renderTargetResourcePublication.load(std::memory_order_acquire);
	}
	uint64_t GetCompletedRenderTargetResourcePublicationGeneration() const;
	/** Returns the current generation, including an in-progress invalidation. */
	uint64_t GetRenderTargetResourcePublicationGeneration() const noexcept
	{
		return renderTargetResourcePublicationGeneration.load(
			std::memory_order_acquire);
	}
	/** Returns the publication facts used to evaluate the expected target size. */
	RenderTargetResourcePublicationDiagnostics GetRenderTargetResourcePublicationDiagnostics(
		uint32_t a_expectedWidth,
		uint32_t a_expectedHeight) const noexcept;
	/** Returns publication facts compared with the current physical main target. */
	RenderTargetResourcePublicationDiagnostics
	GetCurrentMainRenderTargetResourcePublicationDiagnostics() const noexcept;
	bool HasCompleteRenderTargetResourcePublication(uint32_t a_width, uint32_t a_height) const;

	void Load(
		ConfigMode a_configMode = ConfigMode::USER,
		bool a_allowReload = true,
		SettingsApplyMode a_applyMode = SettingsApplyMode::Runtime);
	/** Saves the requested scope, preserving other sections; false if any persistence layer fails. */
	bool Save(ConfigMode a_configMode = ConfigMode::USER, Feature* a_feature = nullptr);
	/** Atomically saves only setup completion and its two shortcuts, retaining other disk values. */
	bool SaveFirstTimeSetupSettings(const nlohmann::json& a_values, std::string& a_error);
	/** Atomically saves a validated UI preference patch without serializing runtime settings. */
	bool SaveUIPreferences(const nlohmann::json& a_values, std::string& a_error);
	/** Applies installed defaults in memory, preserving saved files and the dirty baseline. */
	bool RestoreDefaultSettings(std::string& a_error);
	/** Capture all CSX settings, retaining saved sections for unavailable features. */
	bool CaptureSettingsSnapshot(nlohmann::json& a_settings, std::string& a_error);
	/** Apply a complete or partial preset through native loaders, with rollback on failure. */
	bool ApplySettingsSnapshot(const nlohmann::json& a_settings, std::string& a_error);

	static constexpr uint32_t kSaveLoadSafeModeGraceFrames = 120;
	static constexpr uint32_t kSaveLoadSafeModeFallbackFrames = 36000;
	static constexpr uint32_t kSaveMutationBlockGraceFrames = 60;

	bool IsSaveLoadSafeModeActive() const;
	/** Returns whether actual world replacement or its completion grace is active. */
	bool IsWorldLoadTransitionActive() const;
	// Current engine-owned save/load work only. Unlike IsSaveLoadSafeModeActive,
	// this excludes the fixed post-event grace used for mutation/persistence safety.
	bool IsEngineSaveLoadActivityActive() const;
	bool IsEngineSaveLoadKnownIdle() const;
	/** Returns a distinct save token only after known ordinary-save work is idle. */
	uint64_t GetOrdinarySaveRenderRecoveryToken() const;
	bool IsPersistentMutationBlocked() const;
	/** Preserves mutation grace while identifying a save without load/reset work. */
	void NotifyOrdinarySave(uint32_t a_currentFrame);
	void BeginSaveLoadSafeMode(uint32_t a_currentFrame);
	void ExtendSaveLoadSafeMode(uint32_t a_currentFrame, uint32_t a_frameCount = kSaveLoadSafeModeGraceFrames);
	void ExtendSaveGamePersistenceSafeMode(uint32_t a_currentFrame, uint32_t a_frameCount = kSaveLoadSafeModeGraceFrames);
	void BeginPersistentMutationBlock(uint32_t a_currentFrame, uint32_t a_frameCount = kSaveMutationBlockGraceFrames);
	void ExtendPersistentMutationBlock(uint32_t a_currentFrame, uint32_t a_frameCount = kSaveMutationBlockGraceFrames);
	void UpdateSaveLoadSafeMode();

	// In-memory serialization used by A/B testing and config persistence.
	// Overlay configs pass false so an absent disabled feature continues to inherit
	// its SettingsDefault section.
	void SaveToJson(
		nlohmann::json& o_json,
		bool a_includeMissingUnloadedFeatures = true);
	void LoadFromJson(
		nlohmann::json& i_json,
		bool a_loadFeatureSettings = true,
		SettingsApplyMode a_applyMode = SettingsApplyMode::Runtime);

	void LoadTheme();

	bool ValidateCache(CSimpleIniA& a_ini);
	void WriteDiskCacheInfo(CSimpleIniA& a_ini);

	void SetLogLevel(spdlog::level::level_enum a_level = spdlog::level::info);
	spdlog::level::level_enum GetLogLevel();

	void SetDefines(std::string defines);
	std::shared_ptr<const ShaderDefinesSnapshot> GetShaderDefinesSnapshot() const;
	uint64_t GetShaderDefinesGeneration() const
	{
		return shaderDefinesGeneration.load(std::memory_order_acquire);
	}

	/*
     * Whether a_type is currently enabled in CSX
     *
     * @param a_type The type of shader to check
     * @return Whether the shader has been enabled.
     */
	bool ShaderEnabled(const RE::BSShader::Type a_type);

	/*
     * Whether a_shader is currently enabled in CSX
     *
     * @param a_shader The shader to check
     * @return Whether the shader has been enabled.
     */
	bool IsShaderEnabled(const RE::BSShader& a_shader);

	/*
     * Whether developer mode is enabled allowing advanced options.
	 * Use at your own risk! No support provided.
     *
	 * <p>
	 * Developer mode is active when the log level is trace or debug.
	 * </p>
	 *
     * @return Whether in developer mode.
     */
	bool IsDeveloperMode();

	void ModifyRenderTarget(RE::RENDER_TARGETS::RENDER_TARGET a_targetIndex, RE::BSGraphics::RenderTargetProperties* a_properties);

	void SetupResources();

	/// @brief Log per-format support for D3D11_FORMAT_SUPPORT2_UAV_TYPED_LOAD.
	///        We perform typed UAV loads on a number of non-guaranteed formats; on GPUs
	///        that lack TypedUAVLoadAdditionalFormats those reads return undefined data.
	///        Called once at startup; emits one info line per supported format and one
	///        warn line per unsupported format with the feature that needs it.
	void CheckTypedUAVLoadSupport();
	void ModifyShaderLookup(const RE::BSShader& a_shader, uint& a_vertexDescriptor, uint& a_pixelDescriptor, bool a_forceDeferred = false);

	/** @brief Whether an annotation consumer is active; independent of public pass timing. */
	[[nodiscard]] bool PerfEventsConsumed() const;
	/** @brief Whether installed detailed hooks should construct their event labels. */
	[[nodiscard]] bool AnnotateDraws() const;
	/** @brief Whether capture-only scopes are wanted, without enabling per-draw Tracy zones. */
	[[nodiscard]] bool DrawEventsConsumed() const;
	/** @brief Frame-cached D3D marker admission; does not poll tools on the draw path. */
	[[nodiscard]] bool PerfMarkersConsumed() const { return d3dAnnotationsActive; }
	/** @brief Opens a named scope, retaining the consumers needed by EndPerfEvent. */
	void BeginPerfEvent(std::string_view title);
	/** @brief Formats only consumed titles into reusable thread-local storage. */
	template <class... Args>
	void BeginPerfEvent(std::format_string<Args...> fmt, Args&&... args)
	{
		const auto consumers = GetPerfEventConsumers();
		if (!consumers) {
			BeginPerfEventForConsumers({}, consumers);
			return;
		}
		thread_local std::string perfTitle;
		perfTitle.clear();
		std::format_to(std::back_inserter(perfTitle), fmt, std::forward<Args>(args)...);
		BeginPerfEventForConsumers(std::string_view{ perfTitle }, consumers);
	}
	void EndPerfEvent();

	/** @brief Opens a high-frequency D3D annotation without creating a Tracy zone. */
	void BeginDrawEvent(std::string_view title);
	/** @brief Formats a high-frequency annotation into reusable thread-local storage. */
	template <class... Args>
	void BeginDrawEvent(std::format_string<Args...> fmt, Args&&... args)
	{
		thread_local std::string drawTitle;
		drawTitle.clear();
		std::format_to(std::back_inserter(drawTitle), fmt, std::forward<Args>(args)...);
		BeginDrawEvent(std::string_view{ drawTitle });
	}
	void EndDrawEvent();

	void SetPerfMarker(std::string_view title);
	/** @brief Formats marker text into reusable thread-local storage. */
	template <class... Args>
	void SetPerfMarker(std::format_string<Args...> fmt, Args&&... args)
	{
		if (!PerfMarkersConsumed())
			return;
		thread_local std::string markerText;
		markerText.clear();
		std::format_to(std::back_inserter(markerText), fmt, std::forward<Args>(args)...);
		SetPerfMarker(std::string_view{ markerText });
	}

	void SetAdapterDescription(const std::wstring& description);

	bool frameAnnotations = false;

	/** @brief Frame-stable capture gate keeping per-draw Begin/End events paired. */
	bool drawAnnotationsActive = false;
	/** @brief Refreshes the draw gate at player-view entry from the preference and attached tools. */
	void RefreshDrawAnnotations();

	// Pass D3DCOMPILE_PARTIAL_PRECISION to fxc. With explicit min16float types this is
	// mostly belt-and-braces in SM5, but it lets the compiler downgrade unmarked float
	// ops to FP16 where it can prove safety. On by default; toggle off when reversing
	// shaders or chasing a precision bug.
	// Atomic: written from the UI thread, read from compilation pool workers.
	std::atomic_bool enablePartialPrecision{ false };

	// Pass D3DCOMPILE_AVOID_FLOW_CONTROL to fxc. Forces the compiler to flatten branches
	// into predicated ops instead of using dynamic flow control. Can win on uniform-branch
	// or short-body branches; can lose on long divergent branches that vanilla flow
	// control would skip. Transient (session-only); not saved to config because the
	// right setting depends on the current scene/work, not the user.
	// Atomic: written from the UI thread, read from compilation pool workers.
	std::atomic_bool enableAvoidFlowControl{ false };

	uint lastVertexDescriptor = 0;
	uint lastPixelDescriptor = 0;
	uint modifiedVertexDescriptor = 0;
	uint modifiedPixelDescriptor = 0;
	uint lastModifiedVertexDescriptor = 0;
	uint lastModifiedPixelDescriptor = 0;
	uint lastExtraDescriptor = 0;
	uint lastExtraFeatureDescriptor = 0;

	enum class ExtraShaderDescriptors : uint32_t
	{
		InWorld = 1 << 0,
		IsReflections = 1 << 1,
		IsBeastRace = 1 << 2,
		EffectShadows = 1 << 3,
		IsTree = 1 << 4,
		GrassSphereNormal = 1 << 5,
		IsFemale = 1 << 6,
		SuppressExternalEmittance = 1 << 7,
		AdditiveLighting = 1 << 8,
		PBRGrass = 1 << 9,
		PBRGrassShading = 1 << 10,
		CharacterCategoryShift = 11,
		CharacterCategoryMask = 0b111 << CharacterCategoryShift,
		CharacterExcluded = 1 << 14,
		CharacterFocusFadeShift = 15,
		CharacterFocusFadeMask = 255 << CharacterFocusFadeShift,
		IsAurora = 1 << 23,
		NoSnow = 1u << 24,
		NoFoliageTint = 1u << 25,
		SnowRooftop = 1u << 26,
		SnowLODTree = 1u << 27,
		SnowInactive = 1u << 28,
		SnowFoliage = 1u << 29,
		NoSnowMelt = 1u << 30,
		CarriedShadowLight = 1u << 31,

		CharacterFace = 0b01 << CharacterCategoryShift,
		CharacterSkin = 0b10 << CharacterCategoryShift,
		CharacterHair = 0b11 << CharacterCategoryShift
	};

	enum class ExtraFeatureDescriptors : uint32_t
	{
		THLand0HasDisplacement = 1 << 0,
		THLand1HasDisplacement = 1 << 1,
		THLand2HasDisplacement = 1 << 2,
		THLand3HasDisplacement = 1 << 3,
		THLand4HasDisplacement = 1 << 4,
		THLand5HasDisplacement = 1 << 5,
		ETMaterialModel = 0b111 << 6,
		THLandHasDisplacement = 1 << 9,
		TVMeshVariation = 1 << 10,
		IsMoon = 1 << 11,
		ProjectedTextureIsSRGB = 1 << 12,
		SnowSourceSeam0 = 1u << 13,
		SnowSourceSeam1 = 1u << 14
	};

	bool inWorld = false;
	uint32_t lastWorldRenderFrame = std::numeric_limits<uint32_t>::max();
	uint32_t lastCompletedWorldRenderFrame = std::numeric_limits<uint32_t>::max();
	bool pendingPostLoadRuntimeReset = false;
	std::atomic_bool saveLoadSafeModeActive{ false };
	std::atomic_bool engineSaveLoadActivityActive{ false };
	std::atomic_uint32_t saveLoadSafeModeStartFrame{ 0 };
	std::atomic_uint32_t saveLoadSafeModeEndFrame{ 0 };
	// The save/load mutex also serializes world-transition expiry with callbacks.
	// Save-only events retain their persistence grace without replacing the world.
	std::atomic_bool worldLoadTransitionActive{ false };
	std::atomic_uint32_t worldLoadTransitionStartFrame{ 0 };
	std::atomic_uint32_t worldLoadTransitionEndFrame{ 0 };
	std::atomic_bool persistentMutationBlocked{ false };
	std::atomic_uint32_t persistentMutationBlockEndFrame{ 0 };
	bool activeReflections = false;
	// Set after startup work that can block the first usable render completes.
	std::atomic_bool startupMenuInitializationComplete{ false };
	std::atomic_bool startupSettingsSaveReady{ false };
	/** True after startup compilation admission and feature initialization have completed. */
	bool IsStartupMenuInitializationComplete() const { return startupMenuInitializationComplete.load(std::memory_order_acquire); }
	/** Configuration is stable while startup shader compilation waits for completion. */
	bool CanSaveSettingsDuringStartup() const { return startupSettingsSaveReady.load(std::memory_order_acquire); }
	// Set after the first successful Present following startup initialization.
	bool startupMenuBlurSourceReady = false;

	// Cached menu open states, updated once per frame in Reset().
	// Avoids repeated IsMenuOpen calls (each constructs a BSFixedString).
	bool isMainMenuOpen = false;
	bool isLoadingMenuOpen = false;
	bool isMapMenuOpen = false;
	bool flatWorldMapLoaded = false;
	/** Identifies flat map artwork while its companion plugin is loaded. */
	bool IsFlatWorldMapOpen() const { return isMapMenuOpen && flatWorldMapLoaded; }
	bool IsMainOrLoadingMenuOpen() const { return isMainMenuOpen || isLoadingMenuOpen; }
	bool IsMainOrLoadingMenuOpen(RE::UI* ui) const
	{
		return IsMainOrLoadingMenuOpen() ||
		       (ui && (ui->IsMenuOpen(RE::MainMenu::MENU_NAME) || ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME)));
	}

	/** Uploads shared data, retaining water samples only within their frame and eye-0 origin. */
	void UpdateSharedData(bool a_inWorld, bool a_prepass);
	/** Checks menu-upload dependencies on the render thread without allocating or querying water. */
	bool CanUpdateMenuSharedData() const;
	void UpdateFeatureData(bool a_inWorld);
	/**
	 * @brief Updates the lighting permutation from the current render pass blend state.
	 * @param a_pass Lighting render pass to inspect.
	 */
	void UpdateLightingShaderPermutation(RE::BSRenderPass* a_pass);
	/** Publishes the projected diffuse view's transfer function after native geometry setup. */
	void UpdateProjectedTexturePermutation(RE::BSRenderPass* a_pass);
	/** Identifies moon geometry from the native sky type and clears stale identification on every sky draw. */
	void UpdateSkyShaderPermutation(RE::BSRenderPass* a_pass);
	/** Flags sky-object draws under the active sky's aurora root; clears stale flags on every effect draw. */
	void UpdateEffectShaderPermutation(RE::BSRenderPass* a_pass);
	bool HasDirectionalShadows() const;

	struct PermutationCB
	{
		uint VertexShaderDescriptor;
		uint PixelShaderDescriptor;
		uint ExtraShaderDescriptor;
		uint ExtraFeatureDescriptor;
		float GrassCanopyHeight = 0;
		uint EnableGrassLightingModel = 0;
		uint TerrainHistoryReset = 0;
		uint grassPadding = 0;

		bool operator==(const PermutationCB& other) const
		{
			return VertexShaderDescriptor == other.VertexShaderDescriptor &&
			       PixelShaderDescriptor == other.PixelShaderDescriptor &&
			       ExtraShaderDescriptor == other.ExtraShaderDescriptor &&
			       ExtraFeatureDescriptor == other.ExtraFeatureDescriptor &&
			       GrassCanopyHeight == other.GrassCanopyHeight &&
			       EnableGrassLightingModel == other.EnableGrassLightingModel &&
			       TerrainHistoryReset == other.TerrainHistoryReset;
		}
	};
	STATIC_ASSERT_ALIGNAS_16(PermutationCB);
	static_assert(sizeof(PermutationCB) == 32);
	static_assert(offsetof(PermutationCB, TerrainHistoryReset) == 24);

	ConstantBuffer* permutationCB = nullptr;

#ifdef _MSC_VER
#	pragma warning(push)
#	pragma warning(disable: 4324)  // SharedDataCB intentionally uses aligned float4 members for shader-compatible math
#endif
	struct alignas(16) SharedDataCB
	{
		float4 WaterData[25];
		float4 DirLightDirection;
		float4 DirLightColor;
		float4 CameraData;
		float4 BufferDim;
		float Timer;
		uint FrameCount;
		uint FrameCountAlwaysActive;
		uint InInterior;
		uint InMapMenu;
		uint HideSky;
		float MipBias;
		float WaterSystemHeight;        // TES::GetWaterHeight at eye-0 in camera-relative Z; -NI_INFINITY when no water body found (VR only)
		float RefractionScale;          // matches HLSL SharedData::RefractionScale
		float PBRMetalReflectionScale;  // matches HLSL SharedData::PBRMetalReflectionScale
		float PBRMetalHighlightScale;   // matches HLSL SharedData::PBRMetalHighlightScale
		uint HasDirectionalShadows;     // Exterior or interior sun directional shadow availability
		float VolumetricLightingSaturation;
		float VolumetricLightingReserved;
		float SSSHumanMaleIntensity;
		float SSSHumanMaleSaturation;
		float SSSHumanMaleBrightness;
		float SSSHumanMaleBaseSaturation;
		float SSSHumanFemaleIntensity;
		float SSSHumanFemaleSaturation;
		float SSSHumanFemaleBrightness;
		float SSSHumanFemaleBaseSaturation;
		uint VolumetricShadowsEnabled;
		float VolumetricLightingOpacity;
		float4 AmbientSHR;
		float4 AmbientSHG;
		float4 AmbientSHB;
		float4 VRFoveationData0;          // x=center scale, y=feather, z=horizontal scale, w=lighting auxiliary mode: 0 off, 1 feathered, 2 hard cutoff
		float4 VRFoveationModes;          // x=SSR raymarch mode, y=water parallax mode, z=Wetterness dynamic detail mode, w=unused: 0 off, 1 feathered, 2 hard cutoff
		float4 VRFoveationCenterOffsets;  // xy=left eye offset, zw=right eye offset

		float4 VolumetricLightingCustomColor;  // rgb=custom color, w=contribution
		float4 VolumetricLightingClarity;      // x=haze suppression, y=shaft intensity, zw=reserved
	};
#ifdef _MSC_VER
#	pragma warning(pop)
#endif
	STATIC_ASSERT_ALIGNAS_16(SharedDataCB);
	static_assert(offsetof(SharedDataCB, RefractionScale) % 16 == 0);
	static_assert(offsetof(SharedDataCB, VolumetricLightingSaturation) % 16 == 0);
	static_assert(offsetof(SharedDataCB, VolumetricLightingReserved) == 516);
	static_assert(offsetof(SharedDataCB, SSSHumanMaleIntensity) == 520);
	static_assert(sizeof(SharedDataCB) == 688);
	static_assert(offsetof(SharedDataCB, VolumetricLightingClarity) == 672);
	static_assert(offsetof(SharedDataCB, VolumetricShadowsEnabled) == offsetof(SharedDataCB, SSSHumanFemaleBaseSaturation) + sizeof(float));
	static_assert(offsetof(SharedDataCB, VolumetricLightingOpacity) == offsetof(SharedDataCB, VolumetricShadowsEnabled) + sizeof(uint));
	static_assert(offsetof(SharedDataCB, AmbientSHR) % 16 == 0);
	static_assert(offsetof(SharedDataCB, VRFoveationData0) % 16 == 0);
	static_assert(offsetof(SharedDataCB, VRFoveationModes) % 16 == 0);
	static_assert(offsetof(SharedDataCB, VRFoveationCenterOffsets) % 16 == 0);
	static_assert(offsetof(SharedDataCB, VolumetricLightingCustomColor) == offsetof(SharedDataCB, VRFoveationCenterOffsets) + sizeof(float4));
	ConstantBuffer* sharedDataCB = nullptr;
	ConstantBuffer* featureDataCB = nullptr;

	PermutationCB permutationData{};
	PermutationCB permutationDataPrevious{};

	Util::FrameChecker frameChecker;
	uint frameCount = 0;
	// Render-thread publication for diagnostics recorded by shader workers.
	std::atomic<uint32_t> frameCountAtomic{ 0 };

	// Skyrim constants
	float2 screenSize = {};
	D3D_FEATURE_LEVEL featureLevel;

	TracyD3D11Ctx tracyCtx = nullptr;  // Tracy context

	void ClearDisabledFeatures();
	bool SetFeatureDisabled(const std::string& featureName, bool isDisabled);
	bool IsFeatureDisabled(const std::string& featureName);
	std::unordered_map<std::string, bool>& GetDisabledFeatures();

	bool useFrameAnnotations = false;

	// --- Utility Methods ---
	/**
	 * @brief Gets the total smoothed draw calls from the global state
	 * @return Total number of draw calls as float
	 */
	float GetTotalSmoothedDrawCalls() const;

	/**
	 * @brief Base helper that iterates through valid shader types (excluding None and Total)
	 * @param callback Function to call for each valid shader type with parameters: (type, typeIndex, classIndex)
	 */
	template <typename Callback>
	static void ForEachValidShaderType(Callback callback)
	{
		for (auto type : magic_enum::enum_values<RE::BSShader::Type>()) {
			if (type == RE::BSShader::Type::None || type == RE::BSShader::Type::Total)
				continue;
			int typeIndex = magic_enum::enum_integer(type);
			int classIndex = typeIndex - 1;
			callback(type, typeIndex, classIndex);
		}
	}

	/**
	 * @brief Iterates through valid shader types with performance metrics
	 * @param callback Function to call for each shader type with parameters: (type, typeIndex, drawCalls, frameTime, percent, costPerCall)
	 */
	template <typename Callback>
	static void ForEachShaderTypeWithMetrics(Callback callback)
	{
		ForEachValidShaderType([&](auto type, int typeIndex, [[maybe_unused]] int classIndex) {
			float drawCalls = static_cast<float>(GetSingleton()->smoothDrawCalls[typeIndex]);
			float frameTime = static_cast<float>(GetSingleton()->smoothFrameTimePerType[typeIndex]);
			float percent = (frameTime > 0.0f && GetSingleton()->smoothFrameTimePerType[magic_enum::enum_integer(RE::BSShader::Type::Total)] > 0.0f) ?
			                    (frameTime / GetSingleton()->smoothFrameTimePerType[magic_enum::enum_integer(RE::BSShader::Type::Total)] * 100.0f) :
			                    0.0f;
			float costPerCall = (drawCalls > 0.0f) ? (frameTime / drawCalls) : 0.0f;
			callback(type, typeIndex, drawCalls, frameTime, percent, costPerCall);
		});
	}

	/**
	 * @brief Iterates through valid shader types with class indices for UI operations
	 * @param callback Function to call for each shader type with parameters: (type, classIndex)
	 */
	template <typename Callback>
	static void ForEachShaderTypeWithIndex(Callback callback)
	{
		ForEachValidShaderType([&](auto type, [[maybe_unused]] int typeIndex, int classIndex) {
			callback(type, classIndex);
		});
	}

	std::unordered_map<std::string, bool> disabledFeatures;
	// Retain preset values for unavailable features until saved or reloaded.
	json appliedPresetSettings = json::object();
	std::mutex m_mutex;
	/** Serialize settings writes with the final startup initialization of feature settings. */
	std::mutex settingsPersistenceMutex;

	inline ~State()
	{
#ifdef TRACY_ENABLE
		if (tracyCtx)
			TracyD3D11Destroy(tracyCtx);
#endif
	}

private:
	bool SaveSettingsPatch(const nlohmann::json& a_patch, std::string& a_error);
	enum PerfConsumer : uint8_t
	{
		D3DConsumer = 1,
		NvPerfConsumer = 2,
		TracyConsumer = 4,
		CrashConsumer = 8
	};
	uint8_t GetPerfEventConsumers() const;
	void BeginPerfEventForConsumers(std::string_view title, uint8_t consumers);
	bool d3dAnnotationsActive = false;

	SkyShader::ContextCache skyShaderContextCache;
	std::optional<SkyShader::ScopedBindings> skyShaderBindings;
	/** Uses current world samples or the no-water sentinel for the shared upload. */
	void UpdateWaterData(SharedDataCB& a_data, bool a_inWorld);
	// Render-thread samples are camera-relative and cannot outlive their frame or eye-0 origin.
	decltype(SharedDataCB::WaterData) worldWaterData{};
	RE::NiPoint3 worldWaterDataOrigin{};
	uint32_t worldWaterDataFrame = 0;
	bool worldWaterDataValid = false;

	// Keep event deadlines, render provenance and persistence publication indivisible.
	mutable std::mutex saveLoadSafeModeMutex;
	enum class SaveLoadRenderRecoverySource : uint64_t
	{
		None,
		OrdinarySave,
		Other
	};
	static constexpr uint64_t kSaveLoadRenderRecoverySourceMask = 3;
	void RecordSaveLoadRenderRecoverySource(SaveLoadRenderRecoverySource a_source);
	void ExtendSaveLoadSafeModeImpl(uint32_t a_currentFrame, uint32_t a_frameCount);
	uint64_t saveLoadRenderRecoveryState = 0;
	bool engineSaveLoadActivityKnown = false;
	bool engineSavingWasActive = false;

	uint64_t BeginRenderTargetResourcePublication() noexcept;
	void CompleteRenderTargetResourcePublication(
		uint64_t a_generation,
		uint32_t a_loadedFeatureSetupCount);

	std::atomic<std::shared_ptr<const ShaderDefinesSnapshot>> shaderDefinesSnapshot{
		std::make_shared<const ShaderDefinesSnapshot>()
	};
	std::atomic<uint64_t> shaderDefinesGeneration{ 0 };
	std::atomic<std::shared_ptr<const RenderTargetResourcePublication>> renderTargetResourcePublication{
		std::make_shared<const RenderTargetResourcePublication>()
	};
	std::atomic<uint64_t> renderTargetResourcePublicationGeneration{ 0 };
	std::atomic<uint64_t> completedRenderTargetResourcePublicationGeneration{ 0 };
	ID3D11Device* setupResourcesDevice = nullptr;
	ID3D11DeviceContext* setupResourcesContext = nullptr;
	REX::W32::ComPtr<REX::W32::ID3DUserDefinedAnnotation> pPerf;
	std::mutex statsMutex;
};
