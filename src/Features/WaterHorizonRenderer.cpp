#include "WaterHorizonRenderer.h"
#include "Deferred.h"
#include "DynamicCubemaps.h"
#include "GpuPass.h"
#include "Menu/SettingsActions.h"
#include "Menu/SettingsPage.h"
#include "ReverseZ.h"
#include "ShaderCache.h"
#include "State.h"
#include "UnifiedWater.h"
#include "Utils/D3D.h"
#include "Utils/DeviceContextState.h"
#include "Utils/ResourceName.h"
#include "Utils/UI.h"
#include "WaterHorizonVisibility.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>

namespace
{
	float4 Colour(const RE::Color& value)
	{
		return { value.red / 255.0f, value.green / 255.0f, value.blue / 255.0f, 1.0f };
	}

	float4 Colour(const RE::NiColor& value)
	{
		return { value.red, value.green, value.blue, 1.0f };
	}

	float4 Colour(const RE::NiColorA& value)
	{
		return { value.red, value.green, value.blue, value.alpha };
	}

	bool IsFinite(const float4& value)
	{
		return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z) && std::isfinite(value.w);
	}

	bool ViewCanSeeWater(float height, bool reversed)
	{
		const auto& camera = globals::game::frameBufferCached;
		for (uint32_t eye = 0; eye < (globals::game::isVR ? 2u : 1u); ++eye) {
			const auto origin = float4::Transform(float4(0, 0, 0, 1), camera.GetCameraViewInverse(eye).Transpose());
			const auto relativeHeight = height - camera.GetCameraPosAdjust(eye).z - origin.z;
			const auto inverse = camera.GetCameraViewProjInverse(eye).Transpose();
			std::array<float, 4> heights;
			for (uint32_t corner = 0; corner < 4; ++corner) {
				const auto position = float4::Transform(float4(corner & 1 ? 1.0f : -1.0f,
															corner & 2 ? 1.0f : -1.0f, reversed ? 0.0f : 1.0f, 1.0f),
					inverse);
				heights[corner] = position.z / position.w - origin.z;
			}
			if (WaterHorizon::IntersectsView(heights, relativeHeight))
				return true;
		}
		return false;
	}
}

void WaterHorizonRenderer::LoadSettings(json& settings)
{
	const auto value = settings.find("Enabled");
	SetEnabled(value != settings.end() && value->is_boolean() ? value->get<bool>() : DefaultEnabled);
	const auto haze = settings.find("HazeDegrees");
	SetHazeDegrees(haze != settings.end() && haze->is_number() ? haze->get<float>() : 0.0f);
}

void WaterHorizonRenderer::SaveSettings(json& settings)
{
	settings["Enabled"] = IsEnabled();
	settings["HazeDegrees"] = GetHazeDegrees();
}

void WaterHorizonRenderer::SetHazeDegrees(float value)
{
	hazeDegrees.store(std::isfinite(value) ? std::clamp(value, 0.0f, MaxHazeDegrees) : 0.0f, std::memory_order_release);
}

void WaterHorizonRenderer::DrawWaterSettings()
{
	auto& horizon = globals::features::waterHorizon;
	MenuUI::SectionPanelScope sectionPanels;
	MenuUI::SectionHeading("Distant water", "Extends ocean water to the horizon. These global settings remain active when Visuals profiles are disabled.");
	if (!horizon.loaded) {
		MenuUI::DetailText("Water Horizon is not loaded. Check Settings > Startup; changes require saving and restarting the game.");
		return;
	}
	const auto* blocked = MenuUI::GetFeatureMutationBlockReason(&horizon, false);
	if (blocked)
		MenuUI::AvailabilityNotice(blocked);
	const auto disabled = Util::DisableGuard(blocked != nullptr);
	bool value = horizon.IsEnabled();
	if (Util::Widgets::Checkbox("Enable Water Horizon", &value))
		horizon.SetEnabled(value);
	Util::AddTooltip("Extends ocean water beyond the drawing distance for both normal and Unified Water. Defaults to off; off skips the horizon draw. Requires Water Horizon to load in Settings > Startup. Switch while looking at the same scene to compare; no restart or shader recompilation is needed. Interiors and small worlds are excluded.");
	float haze = horizon.GetHazeDegrees();
	if (Util::Widgets::SliderFloat("Horizon Haze", &haze, 0.0f, MaxHazeDegrees, "%.2f degrees", ImGuiSliderFlags_AlwaysClamp))
		horizon.SetHazeDegrees(haze);
	Util::AddTooltip("Softens the water-sky seam using the scene's far-fog colour. Sets the angular width above and below the horizon. Increase it for a wider haze band. Zero is off and submits no haze draw. Applies to normal and Unified Water; requires Enable Water Horizon.");
	if (!horizon.effectsPassAvailable.load(std::memory_order_acquire))
		MenuUI::DetailText("Water Horizon and Horizon Haze are unavailable because the effects-stage hook could not be installed.");
	MenuUI::DetailText("Applies immediately to both water modes, independently of the Visuals master switch. Save Settings keeps your choice.");
}

void WaterHorizonRenderer::SetupResources()
{
	ready = false;
	hazeReady = false;
	constantsValid = false;
	targetGeneration = UINT64_MAX;
	lastDrawFrame = UINT32_MAX;
	lastHazeFrame = UINT32_MAX;
	preparedFrame = UINT32_MAX;
	preparedAccumulator = nullptr;
	shadersDirty.store(false, std::memory_order_release);
	context1 = nullptr;
	constants.reset();
	vertexShader = nullptr;
	pixelShader = nullptr;
	depthState = nullptr;
	rasterizer = nullptr;
	blendState = nullptr;
	sampler = nullptr;
	try {
		auto* device = globals::d3d::device;
		if (!device || !globals::d3d::context || FAILED(device->GetDeviceRemovedReason())) {
			logger::error("[Water Horizon] Device unavailable; renderer recreation is required");
			return;
		}
		DX::ThrowIfFailed(globals::d3d::context->QueryInterface(__uuidof(ID3D11DeviceContext1), context1.put_void()));
		std::vector<std::pair<const char*, const char*>> defines;
		if (globals::game::isVR)
			defines.emplace_back("VR", "1");
		defines.emplace_back("VSHADER", "1");
		vertexShader.attach(static_cast<ID3D11VertexShader*>(Util::CompileShader(L"Data/Shaders/WaterHorizon.hlsl", defines, "vs_5_0")));
		defines.back() = { "PSHADER", "1" };
		pixelShader.attach(static_cast<ID3D11PixelShader*>(Util::CompileShader(L"Data/Shaders/WaterHorizon.hlsl", defines, "ps_5_0")));
		if (!vertexShader || !pixelShader) {
			logger::error("[Water Horizon] Shader preparation failed; native water remains available");
			return;
		}
		Util::SetResourceName(vertexShader.get(), "WaterHorizon::Vertex");
		Util::SetResourceName(pixelShader.get(), "WaterHorizon::Pixel");
		constants = std::make_unique<ConstantBuffer>(ConstantBufferDesc<HorizonData>(), "WaterHorizon::Constants");
		D3D11_DEPTH_STENCIL_DESC depth{};
		depth.DepthEnable = TRUE;
		depth.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
		depth.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
		// Native water owns its pixels even when its far depth rounds to the clear value.
		depth.StencilEnable = TRUE;
		depth.StencilReadMask = WaterHorizon::NativeWaterStencilMask;
		depth.FrontFace = depth.BackFace = { D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_COMPARISON_EQUAL };
		DX::ThrowIfFailed(device->CreateDepthStencilState(&depth, depthState.put()));
		Util::SetResourceName(depthState.get(), "WaterHorizon::Depth");
		D3D11_RASTERIZER_DESC raster{};
		raster.FillMode = D3D11_FILL_SOLID;
		raster.CullMode = D3D11_CULL_NONE;
		raster.DepthClipEnable = TRUE;
		DX::ThrowIfFailed(device->CreateRasterizerState(&raster, rasterizer.put()));
		Util::SetResourceName(rasterizer.get(), "WaterHorizon::Rasterizer");
		D3D11_BLEND_DESC blend{};
		blend.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
		DX::ThrowIfFailed(device->CreateBlendState(&blend, blendState.put()));
		Util::SetResourceName(blendState.get(), "WaterHorizon::Blend");
		D3D11_SAMPLER_DESC sampling{};
		sampling.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
		sampling.AddressU = sampling.AddressV = sampling.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		sampling.MaxLOD = D3D11_FLOAT32_MAX;
		DX::ThrowIfFailed(device->CreateSamplerState(&sampling, sampler.put()));
		Util::SetResourceName(sampler.get(), "WaterHorizon::Sampler");
		ready = true;
	} catch (const std::exception& error) {
		logger::error("[Water Horizon] Resource preparation failed: {}", error.what());
	}
	SetupHazeResources();
}

void WaterHorizonRenderer::SetupHazeResources()
{
	hazeReady = false;
	hazeVertexShader = nullptr;
	hazePixelShader = nullptr;
	hazeDepthState = nullptr;
	hazeBlendState = nullptr;
	if (!ready)
		return;
	try {
		auto* device = globals::d3d::device;
		const auto segments = std::to_string(WaterHorizon::HazeSegments);
		std::vector<std::pair<const char*, const char*>> defines{ { "HORIZON_HAZE", "1" }, { "HORIZON_HAZE_SEGMENTS", segments.c_str() } };
		if (globals::game::isVR)
			defines.emplace_back("VR", "1");
		defines.emplace_back("VSHADER", "1");
		hazeVertexShader.attach(static_cast<ID3D11VertexShader*>(Util::CompileShader(L"Data/Shaders/WaterHorizon.hlsl", defines, "vs_5_0")));
		defines.back() = { "PSHADER", "1" };
		hazePixelShader.attach(static_cast<ID3D11PixelShader*>(Util::CompileShader(L"Data/Shaders/WaterHorizon.hlsl", defines, "ps_5_0")));
		if (!hazeVertexShader || !hazePixelShader)
			throw std::runtime_error("Haze shader compilation failed");
		Util::SetResourceName(hazeVertexShader.get(), "WaterHorizon::HazeVertex");
		Util::SetResourceName(hazePixelShader.get(), "WaterHorizon::HazePixel");
		D3D11_DEPTH_STENCIL_DESC depth{};
		depth.DepthEnable = TRUE;
		depth.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
		depth.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
		DX::ThrowIfFailed(device->CreateDepthStencilState(&depth, hazeDepthState.put()));
		Util::SetResourceName(hazeDepthState.get(), "WaterHorizon::HazeDepth");
		D3D11_BLEND_DESC blend{};
		auto& target = blend.RenderTarget[0];
		target.BlendEnable = TRUE;
		target.SrcBlend = D3D11_BLEND_SRC_ALPHA;
		target.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
		target.BlendOp = target.BlendOpAlpha = D3D11_BLEND_OP_ADD;
		target.SrcBlendAlpha = D3D11_BLEND_ONE;
		target.DestBlendAlpha = D3D11_BLEND_ZERO;
		target.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
		DX::ThrowIfFailed(device->CreateBlendState(&blend, hazeBlendState.put()));
		Util::SetResourceName(hazeBlendState.get(), "WaterHorizon::HazeBlend");
		hazeReady = true;
	} catch (const std::exception& error) {
		logger::warn("[Water Horizon] Optional haze unavailable: {}", error.what());
	}
}

void WaterHorizonRenderer::SetupRenderTargetResources()
{
	targetGeneration = UINT64_MAX;
	targetsValid = false;
	lastDrawFrame = UINT32_MAX;
	lastHazeFrame = UINT32_MAX;
	preparedFrame = UINT32_MAX;
	preparedAccumulator = nullptr;
}

void WaterHorizonRenderer::RefreshWorld(RE::TESWorldSpace* world)
{
	cachedWorld = world;
	water = nullptr;
	if (const auto* resolved = WaterHorizon::ResolveWorld(world)) {
		water = resolved->lodWater;
		waterHeight = resolved->lodWaterHeight;
	}
}

bool WaterHorizonRenderer::ValidateTargets(const std::array<ID3D11View*, 5>& targets)
{
	const auto generation = globals::state->GetCompletedRenderTargetResourcePublicationGeneration();
	if (targetGeneration == generation)
		return targetsValid;
	targetGeneration = generation;
	targetsValid = false;
	D3D11_TEXTURE2D_DESC reference{};
	if (!Util::GetTexture2DDesc(targets.front(), reference) || reference.SampleDesc.Count != 1 || reference.ArraySize != 1) {
		logger::warn("[Water Horizon] Unsupported scene target layout; horizon is inactive until targets change");
		return false;
	}
	for (auto* target : targets) {
		D3D11_TEXTURE2D_DESC desc{};
		if (!Util::GetTexture2DDesc(target, desc) || desc.Width != reference.Width || desc.Height != reference.Height ||
			desc.SampleDesc.Count != reference.SampleDesc.Count || desc.ArraySize != reference.ArraySize) {
			logger::warn("[Water Horizon] Incompatible colour, motion, water mask or depth targets; horizon is inactive until targets change");
			return false;
		}
	}
	D3D11_TEXTURE2D_DESC depth{};
	if (!Util::GetTexture2DDesc(targets[3], depth) ||
		(depth.Format != DXGI_FORMAT_R24G8_TYPELESS && depth.Format != DXGI_FORMAT_D24_UNORM_S8_UINT &&
			depth.Format != DXGI_FORMAT_R32G8X24_TYPELESS && depth.Format != DXGI_FORMAT_D32_FLOAT_S8X24_UINT)) {
		logger::warn("[Water Horizon] Scene depth has no supported water stencil; horizon is inactive until targets change");
		return false;
	}
	targetWidth = reference.Width;
	targetHeight = reference.Height;
	targetsValid = true;
	return true;
}

void WaterHorizonRenderer::PrepareDraw(RE::BSShaderAccumulator* accumulator)
{
	if (!loaded || !IsEnabled() || !accumulator || !globals::state->inWorld ||
		lastDrawFrame == globals::state->frameCount ||
		!effectsPassAvailable.load(std::memory_order_acquire) || !globals::deferred->IsSceneDepthFinal() ||
		(globals::state->permutationData.ExtraShaderDescriptor & static_cast<uint32_t>(State::ExtraShaderDescriptors::IsReflections)))
		return;
	preparedAccumulator = accumulator;
	preparedFrame = globals::state->frameCount;
}

void WaterHorizonRenderer::Draw(RE::BSShaderAccumulator* accumulator)
{
	if (!loaded || !IsEnabled() || !accumulator || !effectsPassAvailable.load(std::memory_order_acquire) ||
		preparedFrame != globals::state->frameCount || preparedAccumulator != accumulator ||
		(!ready && !shadersDirty.load(std::memory_order_acquire)))
		return;
	if (!globals::state->inWorld || globals::state->isMapMenuOpen || globals::state->IsMainOrLoadingMenuOpen() ||
		!globals::shaderCache->IsEnabled() || !globals::deferred->IsSceneDepthFinal() || lastDrawFrame == globals::state->frameCount)
		return;
	auto* tes = globals::game::tes;
	if (!tes || tes->interiorCell)
		return;
	auto* world = tes->GetRuntimeData2().worldSpace;
	if (world != cachedWorld)
		RefreshWorld(world);
	if (!water || (globals::state->permutationData.ExtraShaderDescriptor & static_cast<uint32_t>(State::ExtraShaderDescriptors::IsReflections)))
		return;
	const bool reversed = globals::features::reverseZ.IsActive();
	if (!ViewCanSeeWater(waterHeight, reversed))
		return;
	if (shadersDirty.load(std::memory_order_acquire)) {
		SetupResources();
		if (!ready)
			return;
	}
	auto* sky = globals::game::sky;
	auto* renderer = globals::game::renderer;
	if (!sky || !renderer || !globals::game::smState || !globals::state->sharedDataCB || !globals::state->featureDataCB || !globals::game::perFrame.get() || !*globals::game::perFrame.get())
		return;
	auto& targets = renderer->GetRuntimeData().renderTargets;
	auto& depth = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
	std::array<ID3D11RenderTargetView*, 3> output{
		REX::W32::AsReal(targets[RE::RENDER_TARGETS::kMAIN].RTV),
		REX::W32::AsReal(targets[RE::RENDER_TARGETS::kMOTION_VECTOR].RTV),
		REX::W32::AsReal(targets[RE::RENDER_TARGETS::kREFRACTION_NORMALS].RTV)
	};
	auto* opaqueDepth = Util::GetCurrentSceneDepthSRV();
	if (!output[0] || !output[1] || !output[2] || !depth.views[0] || !opaqueDepth)
		return;
	if (!ValidateTargets({ output[0], output[1], output[2], REX::W32::AsReal(depth.views[0]), opaqueDepth }))
		return;
	const auto& scale = globals::game::frameBufferCached.GetDynamicResolutionParams1();
	D3D11_VIEWPORT viewport{ 0, 0, globals::state->screenSize.x * scale.x, globals::state->screenSize.y * scale.y, 0, 1 };
	if (!WaterHorizon::IsValidViewport(viewport.Width, viewport.Height, targetWidth, targetHeight))
		return;
	auto& cubemaps = globals::features::dynamicCubemaps;
	ID3D11ShaderResourceView* environment = nullptr;
	if (cubemaps.loaded && cubemaps.cubemapValid[1] && cubemaps.envReflectionsTextureBC6H)
		environment = cubemaps.envReflectionsTextureBC6H->srv.get();
	const auto inverseRange = globals::game::smState->invFrameBufferRange;
	HorizonData data{
		Colour(water->data.deepWaterColor), Colour(water->data.reflectionWaterColor),
		Colour(sky->skyColor[RE::TESWeather::ColorTypes::kFogNear]), Colour(sky->skyColor[RE::TESWeather::ColorTypes::kFogFar]),
		{ sky->fogNear, sky->fogFar, sky->fogPower, sky->fogClamp },
		{ waterHeight, water->data.reflectionAmount, water->data.sunSpecularPower, water->data.sunSpecularMagnitude },
		{ inverseRange, reversed ? 1.0f : 0.0f, environment ? 1.0f : 0.0f, globals::features::unifiedWater.loaded ? 1.0f : 0.0f }
	};
	data.deepColour.w = water->data.fresnelAmount;
	if (const auto* material = water->waterShaderMaterial) {
		data.deepColour = Colour(material->deepWaterColor);
		data.reflectionColour = Colour(material->reflectionColor);
		data.surfaceParameters.y = material->reflectionAmount;
		data.surfaceParameters.z = material->sunSpecularPower;
		data.surfaceParameters.w = material->deepWaterColor.alpha;
		data.deepColour.w = material->fresnelAmount;
	}
	if (!IsFinite(data.deepColour) || !IsFinite(data.reflectionColour) || !IsFinite(data.fogNear) ||
		!IsFinite(data.fogFar) || !IsFinite(data.fogParameters) || !IsFinite(data.surfaceParameters) ||
		!IsFinite(data.viewParameters) || inverseRange <= 0)
		return;
	data.deepColour.w = std::clamp(data.deepColour.w, 0.0f, 1.0f);
	data.surfaceParameters.y = std::max(data.surfaceParameters.y, 0.0f);
	data.surfaceParameters.w = 1.0f - std::exp(-std::max(data.surfaceParameters.w, 0.0f));
	data.fogParameters.w = std::clamp(data.fogParameters.w, 0.0f, 1.0f);
	const float haze = GetHazeDegrees();
	data.reflectionColour.w = haze > 0 ? std::tan(haze * std::numbers::pi_v<float> / 180.0f) : 0.0f;
	CS_GPU_PASS("Water::Horizon");
	try {
		if (!constantsValid || std::memcmp(&data, &previousData, sizeof(data)) != 0) {
			constants->Update(data);
			previousData = data;
			constantsValid = true;
		}
		// Keep the world's immediate-context dispatch intact and release bindings after each pass.
		Util::ScopedManualDeviceContextState isolated(context1.get());
		auto* context = globals::d3d::context;
		context->OMSetRenderTargets(static_cast<UINT>(output.size()), output.data(), REX::W32::AsReal(depth.views[0]));
		ID3D11ShaderResourceView* inputs[] = { environment, opaqueDepth };
		BindDrawState(inputs, viewport, false);
		context->DrawInstanced(3, globals::game::isVR ? 2 : 1, 0, 0);
		preparedAccumulator = accumulator;
		preparedViewport = viewport;
		lastDrawFrame = globals::state->frameCount;
	} catch (const std::exception& error) {
		ready = false;
		logger::error("[Water Horizon] Draw disabled after resource failure: {}", error.what());
	}
}

void WaterHorizonRenderer::BindDrawState(ID3D11ShaderResourceView* const* inputs, const D3D11_VIEWPORT& viewport, bool haze)
{
	auto* context = globals::d3d::context;
	context->VSSetShader(haze ? hazeVertexShader.get() : vertexShader.get(), nullptr, 0);
	context->PSSetShader(haze ? hazePixelShader.get() : pixelShader.get(), nullptr, 0);
	context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	context->OMSetBlendState(haze ? hazeBlendState.get() : blendState.get(), nullptr, UINT_MAX);
	context->OMSetDepthStencilState(haze ? hazeDepthState.get() : depthState.get(), 0);
	auto* sampling = sampler.get();
	context->PSSetSamplers(0, 1, &sampling);
	auto* buffer = constants->CB();
	context->VSSetConstantBuffers(0, 1, &buffer);
	context->PSSetConstantBuffers(0, 1, &buffer);
	auto* frame = *globals::game::perFrame.get();
	context->VSSetConstantBuffers(12, 1, &frame);
	context->PSSetConstantBuffers(12, 1, &frame);
	Util::BindSharedDataConstantBuffersForPS(context);
	context->RSSetState(rasterizer.get());
	context->RSSetViewports(1, &viewport);
	context->PSSetShaderResources(0, 2, inputs);
}

void WaterHorizonRenderer::DrawHaze(RE::BSShaderAccumulator* accumulator)
{
	if (GetHazeDegrees() <= 0 || !IsEnabled() || !ready || !hazeReady || !effectsPassAvailable.load(std::memory_order_acquire))
		return;
	const auto frame = globals::state->frameCount;
	if (!globals::state->inWorld || lastDrawFrame != frame || lastHazeFrame == frame || accumulator != preparedAccumulator ||
		targetGeneration != globals::state->GetCompletedRenderTargetResourcePublicationGeneration() || previousData.reflectionColour.w <= 0 ||
		(globals::state->permutationData.ExtraShaderDescriptor & static_cast<uint32_t>(State::ExtraShaderDescriptors::IsReflections)))
		return;
	auto* renderer = globals::game::renderer;
	if (!renderer || !globals::game::perFrame.get() || !*globals::game::perFrame.get())
		return;
	auto* colour = REX::W32::AsReal(renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN].RTV);
	auto* depth = REX::W32::AsReal(renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN].views[0]);
	if (!colour || !depth)
		return;
	CS_GPU_PASS("Water::HorizonHaze");
	Util::ScopedManualDeviceContextState isolated(context1.get());
	auto* context = globals::d3d::context;
	context->OMSetRenderTargets(1, &colour, depth);
	ID3D11ShaderResourceView* inputs[] = { nullptr, nullptr };
	BindDrawState(inputs, preparedViewport, true);
	context->DrawInstanced(WaterHorizon::HazeVertexCount, globals::game::isVR ? 2 : 1, 0, 0);
	lastHazeFrame = frame;
}
