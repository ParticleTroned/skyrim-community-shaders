#pragma once

#include "Buffer.h"
#include "Utils/LazyShader.h"

#include <memory>

struct TerrainBlending : Feature
{
public:
	virtual inline std::string GetName() override { return "Terrain Blending"; }
	virtual inline std::string GetShortName() override { return "TerrainBlending"; }
	virtual inline std::string_view GetShaderDefineName() override { return "TERRAIN_BLENDING"; }
	virtual inline bool IsCore() const override { return true; }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kLandscapeAndTextures; }
	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return {
			"Softens the seams where objects meet the ground.",
			{ "Seamless terrain-to-object blending transitions",
				"Optional landscape texture seam blending, disabled by default",
				"Advanced depth buffer manipulation for smooth integration",
				"Support for alternative terrain rendering modes",
				"Multi-pass rendering optimization for complex scenes",
				"Enhanced visual continuity in landscape interactions" }
		};
	}
	virtual inline bool HasShaderDefine(RE::BSShader::Type) override { return true; }
	virtual bool SupportsVR() override { return true; }

	struct Settings
	{
		uint32_t Enabled = true;
		float TerrainCullDistance = 1024.0f;
		float BlendStrength = REL::Module::IsVR() ? 0.5f : 1.0f;
		uint32_t LandscapeSeams = false;
	};
	STATIC_ASSERT_ALIGNAS_16(Settings);

	struct alignas(16) DepthBlendCB
	{
		uint32_t blendWidth = 0;
		uint32_t blendHeight = 0;
		uint32_t pad[2] = {};
	};
	STATIC_ASSERT_ALIGNAS_16(DepthBlendCB);
	struct TerrainDepthBinding
	{
		ID3D11VertexShader* shader = nullptr;
		bool offsetDepth = false;
	};

	Settings settings;

	virtual void DrawSettings() override;
	virtual bool HasPerformanceSettings() const override { return true; }
	virtual void DrawPerformanceSettings(bool a_advanced) override;
	virtual json CapturePerformanceSettingsState() const override;
	virtual bool SupportsPerformanceCostMeasurement() const override { return true; }
	virtual bool IsPerformanceCostMeasurementEnabled() const override { return settings.Enabled != 0; }
	virtual void SetPerformanceCostMeasurementEnabled(bool a_enabled) override;
	/** Uses the native master switch while preserving detailed settings. */
	void SetPerformanceToggleEnabled(bool a_enabled) override { settings.Enabled = a_enabled ? 1u : 0u; }
	virtual double GetPerformanceCostMeasurementSettleSeconds(bool a_targetEnabled) const override;
	virtual json CapturePerformanceCostMeasurementState() const override;
	virtual void RestorePerformanceCostMeasurementState(const json& a_state) override;
	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;
	virtual void RestoreDefaultSettings() override;

	virtual void SetupResources() override;
	virtual void SetupRenderTargetResources() override;

	ID3D11VertexShader* GetTerrainOffsetVertexShader();

	Util::LazyShader<ID3D11VertexShader> terrainOffsetVertexShader;

	ID3D11ComputeShader* GetDepthBlendShader();

	virtual void PostPostLoad() override;
	virtual void DataLoaded() override;

	bool renderDepth = false;
	bool renderTerrainDepth = false;
	bool renderAltTerrain = false;

	RE::NiPoint3 averageEyePosition;

	struct RenderPass
	{
		RE::BSRenderPass* a_pass;
		uint32_t a_technique;
		bool a_alphaTest;
		uint32_t a_renderFlags;
	};

	std::vector<RenderPass> renderPasses;
	std::vector<RenderPass> terrainRenderPasses;

	enum class RenderPassImmediatelyAction
	{
		Draw,
		Skip,
		DrawTwice
	};

	void TerrainShaderHacks();
	/** Returns this immediate-context terrain pass's owned vertex-stage replacement. */
	TerrainDepthBinding GetTerrainDepthBinding() const noexcept;

	void ResetDepth();
	void ResetTerrainDepth();
	void BlendPrepassDepths();

	Texture2D* blendedDepthTexture = nullptr;
	Texture2D* blendedDepthTexture16 = nullptr;
	Texture2D* mainDepthCopy = nullptr;

	ID3D11ShaderResourceView* GetBlendedDepthSRV() const
	{
		if (blendedDepthTexture && blendedDepthTexture->srv)
			return blendedDepthTexture->srv.get();
		return nullptr;
	}

	RE::BSGraphics::DepthStencilData terrainDepth;

	ID3D11DepthStencilState* terrainDepthStencilState = nullptr;

	ID3D11ShaderResourceView* depthSRVBackup = nullptr;
	ID3D11ShaderResourceView* prepassSRVBackup = nullptr;

	std::unique_ptr<ConstantBuffer> depthBlendCB = nullptr;
	Util::LazyShader<ID3D11ComputeShader> depthBlendShader;

	virtual void ClearShaderCache() override;

	void RenderTerrainBlendingPasses();
	void OnBeginTechnique(RE::BSShader* a_shader, uint32_t a_pixelDescriptor, uint32_t a_callerRva = 0);
	void OnShadowmaskPhaseEnd();
	void OnUtilitySetupGeometry(RE::BSShader* a_shader, RE::BSRenderPass* a_pass, uint32_t a_renderFlags, uint32_t a_callerRva = 0);
	void OnShaderPropertySetupGeometry(RE::BSShaderProperty* a_shaderProperty, RE::BSGeometry* a_geometry, bool a_result, uint32_t a_callerRva = 0);
	void OnSetDirtyStates(bool a_isCompute, uint32_t a_callerRva = 0);
	/** Invalidates material admission when routing crosses a graphics callback boundary. */
	RenderPassImmediatelyAction OnRenderPassImmediately(RE::BSRenderPass* a_pass, uint32_t a_technique, bool a_alphaTest, uint32_t a_renderFlags, bool* a_admissionInvalidated = nullptr);

	struct Hooks
	{
		struct Main_RenderDepth
		{
			static void thunk(bool a1, bool a2);
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct BSUtilityShader_SetupGeometry
		{
			static void thunk(RE::BSShader* a_shader, RE::BSRenderPass* a_pass, uint32_t a_renderFlags);
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct BSShaderProperty_SetupGeometry
		{
			static bool thunk(RE::BSShaderProperty* a_shaderProperty, RE::BSGeometry* a_geometry);
			static inline REL::Relocation<decltype(thunk)> func;
		};

		static void Install()
		{
			// To know when we are rendering z-prepass depth vs shadows depth
			stl::write_thunk_call<Main_RenderDepth>(REL::RelocationID(35560, 36559).address() + REL::Relocate(0x395, 0x395, 0x2EE));

			// Engine path: late Utility setup hook so slot rebinding survives to draw.
			stl::write_vfunc<0x6, BSUtilityShader_SetupGeometry>(RE::VTABLE_BSUtilityShader[0]);

			// Engine path: even later material/property setup hook for final slot correction.
			stl::write_vfunc<0x27, BSShaderProperty_SetupGeometry>(RE::VTABLE_BSShaderProperty[0]);

			logger::info("[Terrain Blending] Installed hooks");
		}
	};

private:
	uint32_t uploadedDepthBlendWidth = 0;
	uint32_t uploadedDepthBlendHeight = 0;
	bool depthBlendUploadValid = false;
	TerrainDepthBinding terrainDepthBinding;
	RE::BSGraphics::VertexShader* terrainDepthTechnique = nullptr;
};
