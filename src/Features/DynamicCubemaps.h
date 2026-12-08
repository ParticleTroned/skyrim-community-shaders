#pragma once

#include <array>
#include <bit>
#include <memory>
#ifdef DEVBENCH_BRIDGE_ENABLED
#	include <atomic>
#endif

#include "Buffer.h"
#include "Utils/LazyShader.h"

class MenuOpenCloseEventHandler : public RE::BSTEventSink<RE::MenuOpenCloseEvent>
{
public:
	virtual RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent* a_event, RE::BSTEventSource<RE::MenuOpenCloseEvent>* a_eventSource);
	static bool Register();
};

struct DynamicCubemaps : Feature
{
public:
	static constexpr uint32_t kPerformanceCubemapResolution = 128;
	static constexpr uint32_t kQualityCubemapResolution = 256;
	static constexpr uint32_t kMaxCubemapMipLevels = std::bit_width(kQualityCubemapResolution);

	const std::string defaultDynamicCubeMapSavePath = "Data\\textures\\DynamicCubemaps";

	// Specular irradiance

	ID3D11SamplerState* computeSampler = nullptr;

	struct alignas(16) SpecularMapFilterSettingsCB
	{
		float roughness;
		float pad[3];
	};
	STATIC_ASSERT_ALIGNAS_16(SpecularMapFilterSettingsCB);

	Util::LazyShader<ID3D11ComputeShader> specularIrradianceCS;
	std::array<std::unique_ptr<Buffer>, kMaxCubemapMipLevels - 1> spmapCBs;
	Texture2D* envTexture = nullptr;
	Texture2D* envReflectionsTexture = nullptr;
	std::unique_ptr<Texture2D> envFilteredTexture;
	std::array<winrt::com_ptr<ID3D11UnorderedAccessView>, kMaxCubemapMipLevels - 1> filteredUAVs;

	// Reflection capture

	struct alignas(16) UpdateCubemapCB
	{
		float3 CameraPosAdjustDelta;
		uint CaptureFlags;
		uint CaptureIndex;
		float CaptureDeltaTime;
		uint ResetCapture;
		uint pad0;
	};
	STATIC_ASSERT_ALIGNAS_16(UpdateCubemapCB);
	static_assert(sizeof(UpdateCubemapCB) == 32);

	struct alignas(16) CaptureLightingState
	{
		float ReferenceLuminance;
		uint PendingResetMask;
		uint Reset;
		uint Initialized;
	};
	static_assert(sizeof(CaptureLightingState) == 16);
	std::unique_ptr<StructuredBuffer> captureLightingState;
	Util::LazyShader<ID3D11ComputeShader> detectCaptureLightingCS;
	Util::LazyShader<ID3D11ComputeShader> detectCaptureLightingReflectionsCS;
	float3 previousCaptureAnchor[2]{};
	float previousCaptureTime[2]{};

	enum CaptureFlagsBits : uint
	{
		kCaptureFlagDisableForwardGate = 1u << 0,
		kCaptureFlagSuppressSkyAndFrameEdge = 1u << 1
	};

	Util::LazyShader<ID3D11ComputeShader> updateCubemapCS;
	Util::LazyShader<ID3D11ComputeShader> updateCubemapReflectionsCS;
	Util::LazyShader<ID3D11ComputeShader> updateCubemapFakeReflectionsCS;

	std::unique_ptr<ConstantBuffer> updateCubemapCB;

	Util::LazyShader<ID3D11ComputeShader> inferCubemapCS;
	Util::LazyShader<ID3D11ComputeShader> inferCubemapReflectionsCS;
	Util::LazyShader<ID3D11ComputeShader> inferCubemapFakeReflectionsCS;

	Texture2D* envCaptureTexture = nullptr;
	Texture2D* envCaptureRawTexture = nullptr;
	Texture2D* envCapturePositionTexture = nullptr;

	Texture2D* envCaptureReflectionsTexture = nullptr;
	Texture2D* envCaptureRawReflectionsTexture = nullptr;
	Texture2D* envCapturePositionReflectionsTexture = nullptr;

	Texture2D* envInferredTexture = nullptr;

	ID3D11ShaderResourceView* defaultCubemap = nullptr;

	bool realActiveReflections = false;
	bool exteriorReflectionsAvailable = false;
	bool activeReflections = false;
	bool fakeReflections = false;

	bool resetCapture[2] = { true, true };
	bool cubemapValid[2]{};
	bool recompileFlag = false;
	float previousHoursPassed = 0.0f;
	uint32_t cadenceFrameCounter = 0;
	uint32_t nextCadenceTaskFrame = 0;
	uint32_t highPriorityCadenceTasksRemaining = 0;
	bool cadenceReflectionStateInitialized = false;
	bool lastRealActiveReflections = false;
	bool lastFakeReflections = false;

	enum class NextTask
	{
		kCapture,
		kInferrence,
		kIrradiance,
		kBC6HCompress,
		kCapture2,
		kInferrence2,
		kIrradiance2,
		kBC6HCompress2
	};

	NextTask nextTask = NextTask::kCapture;

	void MarkCubemapRefreshHighPriority();
	bool IsReflectionTask(NextTask a_task) const;
	bool ShouldRunCurrentCubemapTask(bool a_cadenceEnabled, bool a_visibilityThrottleEnabled);
	void FinishCurrentCubemapTask(bool a_cadenceEnabled);
	uint32_t GetCurrentCubemapCadence() const;

	// BC6H compression
	struct alignas(16) BC6HEncodeCB
	{
		uint TextureSizeInBlocksX;
		uint TextureSizeInBlocksY;
		uint MipLevel;
		uint pad;
	};
	STATIC_ASSERT_ALIGNAS_16(BC6HEncodeCB);

	Util::LazyShader<ID3D11ComputeShader> bc6hEncodeCS;
	std::array<std::unique_ptr<Buffer>, kMaxCubemapMipLevels> bc6hEncodeCBs;

	winrt::com_ptr<ID3D11ShaderResourceView> envFilteredTextureArraySRV;

	std::unique_ptr<Texture2D> envTextureBC6H;
	std::unique_ptr<Texture2D> envReflectionsTextureBC6H;
	std::unique_ptr<Texture2D> bc6hScratchTexture;
	std::unique_ptr<Texture2D> bc6hTailScratchTexture;

	uint32_t bc6hMipLevels = 0;
	uint32_t bc6hScratchMipLevels = 0;

	std::array<winrt::com_ptr<ID3D11UnorderedAccessView>, kMaxCubemapMipLevels> bc6hScratchUAVs;

	// Editor window

	struct Settings
	{
		uint EnabledCreator = false;
		uint EnabledSSR = true;
		uint CubemapResolution = REL::Module::IsVR() ? kPerformanceCubemapResolution : kQualityCubemapResolution;
		uint pad0;
		float4 CubemapColor{ 1.0f, 1.0f, 1.0f, 0.0f };
	};

	struct alignas(16) CommonBufferData
	{
		uint Enabled = false;
		float MaxMipLevel = 7.0f;
		float pad0[2]{};
		float4 CubemapColor{ 1.0f, 1.0f, 1.0f, 0.0f };
	};
	STATIC_ASSERT_ALIGNAS_16(CommonBufferData);

	Settings settings;
	CommonBufferData GetCommonBufferData() const
	{
		auto data = CommonBufferData{};
		data.Enabled = settings.EnabledCreator;
		data.MaxMipLevel = static_cast<float>(activeCubemapMipLevels - 1);
		data.CubemapColor = settings.CubemapColor;
		return data;
	}

	/** @brief Sets the configured startup resolution when it is supported. */
	bool SetCubemapResolution(uint32_t a_resolution);
	/** @brief Returns the resolution requested before renderer resource creation. */
	uint32_t GetCubemapResolutionForResourceCreation();
	/** @brief Returns the resolution used by the current renderer resources. */
	uint32_t GetActiveCubemapResolution() const { return activeCubemapResolution; }
	/** @brief Returns the mip count used by the current renderer resources. */
	uint32_t GetActiveCubemapMipLevels() const { return activeCubemapMipLevels; }
	/** @brief Reports whether the configured resolution requires a restart. */
	bool IsCubemapResolutionRestartRequired() const { return settings.CubemapResolution != activeCubemapResolution; }
	bool enabledAtBoot = false;
	bool gameSettingsInitialized = false;
	bool IsSSRRuntimeActive() const;
	/** Calls the optional synchronous hook immediately before capture reads MAIN. */
	/** Captures the active deferred scene after its optional SSS dependency resolves. */
	void UpdateCubemap(ID3D11ShaderResourceView* a_scene, void (*a_beforeMainRead)(void*) = nullptr, void* a_context = nullptr);

	void PostDeferred();

	virtual inline std::string GetName() override { return "Dynamic Cubemaps"; }
	virtual inline std::string GetShortName() override { return "DynamicCubemaps"; }
	virtual inline std::string_view GetShaderDefineName() override { return "DYNAMIC_CUBEMAPS"; }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kMaterials; }
	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return {
			"Updates reflections to match the surrounding scene.",
			{ "Real-time environment capture for realistic reflections",
				"Refreshes stale captures after substantial lighting changes",
				"Dynamic cube map generation based on camera position",
				"Enhanced water reflections with environmental details",
				"Support for both standard and VR rendering modes",
				"Optimized cubemap inference and irradiance calculation" }
		};
	}
	virtual std::vector<std::pair<std::string_view, std::string_view>> GetShaderDefineOptions() override;

	bool HasShaderDefine(RE::BSShader::Type) override { return true; };

	virtual void SetupResources() override;
	virtual void Reset() override;

	virtual void SaveSettings(json&) override;
	virtual void LoadSettings(json&) override;
	virtual void OnSettingsSaved() override;
	virtual void RestoreDefaultSettings() override;
	virtual void DrawSettings() override;
	virtual void DataLoaded() override;
	virtual void PostPostLoad() override;

	std::map<std::string, Util::GameSetting> iniVRCubeMapSettings{
		{ "bAutoWaterSilhouetteReflections:Water", { "Auto Water Silhouette Reflections", "Automatically reflects silhouettes on water surfaces.", 0, true, false, true } },
		{ "bForceHighDetailReflections:Water", { "Force High Detail Reflections", "Forces the use of high-detail reflections on water surfaces.", 0, true, false, true } }
	};

	std::map<std::string, Util::GameSetting> hiddenVRCubeMapSettings{
		{ "bReflectExplosions:Water", { "Reflect Explosions", "Enables reflection of explosions on water surfaces.", 0x1eaa000, true, false, true } },
		{ "bReflectLODLand:Water", { "Reflect LOD Land", "Enables reflection of low-detail (LOD) terrain on water surfaces.", 0x1eaa060, true, false, true } },
		{ "bReflectLODObjects:Water", { "Reflect LOD Objects", "Enables reflection of low-detail (LOD) objects on water surfaces.", 0x1eaa078, true, false, true } },
		{ "bReflectLODTrees:Water", { "Reflect LOD Trees", "Enables reflection of low-detail (LOD) trees on water surfaces.", 0x1eaa090, true, false, true } },
		{ "bReflectSky:Water", { "Reflect Sky", "Enables reflection of the sky on water surfaces.", 0x1eaa0a8, true, false, true } },
		{ "bUseWaterRefractions:Water", { "Use Water Refractions", "Enables refractions for water surfaces, affecting how light bends through water.", 0x1eaa0c0, true, false, true } }
	};

	virtual void ClearShaderCache() override;
	/** @brief Returns the detector using the capture pass's sky-sampling policy. */
	ID3D11ComputeShader* GetComputeShaderDetectLighting(bool a_reflections);
	ID3D11ComputeShader* GetComputeShaderUpdate();
	ID3D11ComputeShader* GetComputeShaderUpdateReflections();
	ID3D11ComputeShader* GetComputeShaderUpdateFakeReflections();

	ID3D11ComputeShader* GetComputeShaderInferrence();
	ID3D11ComputeShader* GetComputeShaderInferrenceReflections();
	ID3D11ComputeShader* GetComputeShaderInferrenceFakeReflections();

	ID3D11ComputeShader* GetComputeShaderSpecularIrradiance();

	/** @brief Captures one cubemap stage, or returns false when its shader is unavailable. */
	bool UpdateCubemapCapture(bool a_reflections, ID3D11ShaderResourceView* a_scene, void (*a_beforeMainRead)(void*), void* a_context);

	/** @brief Runs cubemap inference, or returns false when its shader is unavailable. */
	bool Inferrence(bool a_reflections);

	/** @brief Filters cubemap irradiance, or returns false when its shader is unavailable. */
	bool Irradiance(bool a_reflections);

	/** @brief Encodes BC6H output, or returns false when its shader is unavailable. */
	bool CompressToBC6H(bool a_reflections);

	ID3D11ComputeShader* GetComputeShaderBC6HEncode();
	/** @brief Returns a completed float cubemap, or null until first publication. */
	ID3D11ShaderResourceView* GetPublishedCubemap(bool a_reflections = false) const;
#ifdef DEVBENCH_BRIDGE_ENABLED
	/** @brief Queues a render-thread reset of both captures without GPU readback. */
	void RequestCaptureRefresh() { captureRefreshRequested.store(true, std::memory_order_release); }
#endif

	virtual bool SupportsVR() override { return true; };
	virtual bool IsCore() const override { return true; };

private:
	void SetupResourcesImpl();
	bool shaderSettingsInitialized = false;
	bool captureResourcesReady = false;
#ifdef DEVBENCH_BRIDGE_ENABLED
	std::atomic_bool captureRefreshRequested{ false };
#endif
	bool SetupCapturePublicationResources(const D3D11_TEXTURE2D_DESC& a_desc, const D3D11_SHADER_RESOURCE_VIEW_DESC& a_srvDesc);
	bool SetupCompressionResources(const D3D11_TEXTURE2D_DESC& a_desc);
	static uint32_t SanitizeCubemapResolution(uint32_t a_resolution);
	void RefreshActiveCubemapResolution();

	uint32_t activeCubemapResolution = settings.CubemapResolution;
	uint32_t activeCubemapMipLevels = std::bit_width(activeCubemapResolution);
	bool cubemapResolutionLocked = false;
};
