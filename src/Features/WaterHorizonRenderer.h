#pragma once

#include "Buffer.h"
#include "Feature.h"
#include <array>
#include <atomic>
#include <d3d11_1.h>
#include <memory>

/** Internal owner of distant water and the shared folded-depth shader contract. */
struct WaterHorizonRenderer : Feature
{
	std::string GetName() override { return "Water Horizon"; }
	std::string GetShortName() override { return "WaterHorizon"; }
	bool HasFeaturePackage() const override { return false; }
	std::string_view GetCategory() const override { return FeatureCategories::kWater; }
	bool SupportsVR() override { return true; }
	bool IsCore() const override { return true; }
	bool IsInMenu() const override { return false; }
	static constexpr bool DefaultEnabled = false;
	void DrawSettings() override {}
	void LoadSettings(json& settings) override;
	void SaveSettings(json& settings) override;
	void RestoreDefaultSettings() override
	{
		SetEnabled(DefaultEnabled);
		SetHazeDegrees(0);
	}
	void SetupResources() override;
	void SetupRenderTargetResources() override;
	void ClearShaderCache() override { shadersDirty.store(true, std::memory_order_release); }
	/** Draws shared controls in Visuals > Water. */
	static void DrawWaterSettings();
	/** Records the world accumulator whose completed opaque depth the draw may use. */
	void PrepareDraw(RE::BSShaderAccumulator* accumulator);
	/** Fills uncovered sky below the waterline after native water composition. */
	void Draw(RE::BSShaderAccumulator* accumulator);
	/** Blends distant haze before the matching world's translucent effects. */
	void DrawHaze(RE::BSShaderAccumulator* accumulator);
	/** Publishes availability of the existing effects-stage hook during initialization. */
	void SetEffectsPassAvailable(bool available) { effectsPassAvailable.store(available, std::memory_order_release); }
	bool IsEnabled() const { return enabled.load(std::memory_order_acquire); }
	/** Gates draw submission without changing shader permutations or rebuilding resources. */
	void SetEnabled(bool value) { enabled.store(value, std::memory_order_release); }
	static constexpr float MaxHazeDegrees = 5.0f;
	float GetHazeDegrees() const { return hazeDegrees.load(std::memory_order_acquire); }
	/** Sets the angular haze half-width; zero disables its draw. */
	void SetHazeDegrees(float value);

private:
	struct alignas(16) HorizonData
	{
		float4 deepColour, reflectionColour, fogNear, fogFar, fogParameters, surfaceParameters, viewParameters;
	};
	static_assert(sizeof(HorizonData) == 112);
	std::atomic_bool enabled{ DefaultEnabled };
	std::atomic<float> hazeDegrees{ 0 };
	std::atomic_bool effectsPassAvailable{ false };
	std::atomic_bool shadersDirty{ false };
	bool ready = false;
	bool hazeReady = false;
	bool constantsValid = false;
	bool targetsValid = false;
	uint64_t targetGeneration = UINT64_MAX;
	uint32_t targetWidth = 0, targetHeight = 0;
	uint32_t lastDrawFrame = UINT32_MAX;
	uint32_t lastHazeFrame = UINT32_MAX;
	uint32_t preparedFrame = UINT32_MAX;
	RE::BSShaderAccumulator* preparedAccumulator = nullptr;
	D3D11_VIEWPORT preparedViewport{};
	HorizonData previousData{};
	winrt::com_ptr<ID3D11DeviceContext1> context1;
	RE::TESWorldSpace* cachedWorld = nullptr;
	RE::TESWaterForm* water = nullptr;
	float waterHeight = 0;
	std::unique_ptr<ConstantBuffer> constants;
	winrt::com_ptr<ID3D11VertexShader> vertexShader;
	winrt::com_ptr<ID3D11PixelShader> pixelShader;
	winrt::com_ptr<ID3D11VertexShader> hazeVertexShader;
	winrt::com_ptr<ID3D11PixelShader> hazePixelShader;
	winrt::com_ptr<ID3D11DepthStencilState> hazeDepthState;
	winrt::com_ptr<ID3D11BlendState> hazeBlendState;
	winrt::com_ptr<ID3D11DepthStencilState> depthState;
	winrt::com_ptr<ID3D11RasterizerState> rasterizer;
	winrt::com_ptr<ID3D11BlendState> blendState;
	winrt::com_ptr<ID3D11SamplerState> sampler;
	void RefreshWorld(RE::TESWorldSpace* world);
	bool ValidateTargets(const std::array<ID3D11View*, 5>& targets);
	void SetupHazeResources();
	void BindDrawState(ID3D11ShaderResourceView* const* inputs, const D3D11_VIEWPORT& viewport, bool haze);
};
