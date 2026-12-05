#include "CloudShadows.h"
#include "AdaptiveBrightness.h"
#include "GpuPass.h"
#include "Menu/SettingsPage.h"
#include "Utils/Finite.h"
#include "Utils/ResourceName.h"
#include "Utils/UI.h"

#include <algorithm>
#include <stdexcept>

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	CloudShadows::Settings,
	Enabled,
	Opacity)

namespace
{
	bool IsCloudShadowSceneReady()
	{
		auto* sky = globals::game::sky;
		return sky && sky->mode.get() == RE::Sky::Mode::kFull && sky->currentClimate;
	}

	bool DrawEnabledCheckbox(CloudShadows::Settings& a_settings)
	{
		bool enabled = a_settings.Enabled != 0;
		if (Util::Widgets::Checkbox("Enabled", &enabled))
			a_settings.Enabled = enabled ? 1u : 0u;
		return enabled;
	}
}

CloudShadows::Settings CloudShadows::GetCommonBufferData() const
{
	auto effective = settings;
	const auto appearance = globals::features::adaptiveBrightness.GetEffectiveSharedLightingSettings().appearance;
	effective.Opacity = Util::ClampFinite(settings.Opacity * appearance.cloudShadowStrength, 0.0f, 1.0f, 0.8f);
	return effective;
}

void CloudShadows::DrawSettings()
{
	MenuUI::SettingsPage page("CloudShadows", {
												  { "appearance", "Appearance", "Enable cloud shadows, then choose how dark they look.", "Moving shade and opacity", true, true, "Shape cloud shadows" },
											  });
	if (!page.Is("appearance"))
		return;

	ImGui::BeginDisabled(settings.Enabled == 0);
	Util::Widgets::SliderFloat("Opacity", &settings.Opacity, 0.0f, 1.0f, "%.1f");
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text(
			"Higher values make cloud shadows darker.");
	}
	ImGui::EndDisabled();
}

void CloudShadows::DrawPerformanceSettings(bool)
{
	DrawEnabledCheckbox(settings);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::TextUnformatted(
			"Disabling skips cloud-shadow cubemap updates and projection. Measure outdoors under a full sky.");
	}
	if (!IsCloudShadowSceneReady())
		MenuUI::AvailabilityNotice("Actual cost measurement requires an outdoor scene with a full sky.");
}

json CloudShadows::CapturePerformanceSettingsState() const
{
	return {
		{ "Enabled", settings.Enabled != 0 }
	};
}

bool CloudShadows::IsPerformanceCostMeasurementEnabled() const
{
	return settings.Enabled != 0 && IsCloudShadowSceneReady();
}

bool CloudShadows::IsPerformanceCostMeasurementReady() const
{
	return IsCloudShadowSceneReady();
}

void CloudShadows::LoadSettings(json& o_json)
{
	settings = o_json;
	settings.Enabled = settings.Enabled ? 1u : 0u;
}

void CloudShadows::SaveSettings(json& o_json)
{
	o_json = settings;
}

void CloudShadows::RestoreDefaultSettings()
{
	settings = {};
}

void CloudShadows::ResetRuntimeStateAfterGameLoad()
{
	if (copyInitialized || !occlusionNeedsClear)
		BindOcclusion(nullptr);
	overrideSky = false;
	occlusionNeedsClear = true;
	occlusionChanged = true;
	copyInitialized = false;
	occlusionClearedWithoutClouds = false;
	copyFrameChecker = {};
	faceFrameCheckers = {};
}

void CloudShadows::Reset()
{
	overrideSky = false;
	const bool active = settings.Enabled && IsCloudShadowSceneReady();
	if (!active || active != sceneActive)
		ResetRuntimeStateAfterGameLoad();
	sceneActive = active;
}

void CloudShadows::CheckResourcesSide(int side)
{
	if (side < 0 || side >= static_cast<int>(faceFrameCheckers.size()) || !resourcesReady)
		return;
	if (!faceFrameCheckers[side].IsNewFrame())
		return;

	const float black[4]{};
	CS_GPU_PASS("CloudShadows::ClearCubemapFace");
	globals::d3d::context->ClearRenderTargetView(cubemapCloudOccRTVs[side].get(), black);
	occlusionChanged = true;
}

void CloudShadows::SkyShaderHacks()
{
	if (!settings.Enabled) {
		overrideSky = false;
		return;
	}

	if (overrideSky) {
		overrideSky = false;
		if (!PrepareOcclusion())
			return;
		auto renderer = globals::game::renderer;
		auto context = globals::d3d::context;

		auto reflections = renderer->GetRendererData().cubemapRenderTargets[RE::RENDER_TARGET_CUBEMAP::kREFLECTIONS];

		// render targets
		ID3D11RenderTargetView* rtvs[4]{};
		ID3D11DepthStencilView* dsv = nullptr;
		context->OMGetRenderTargets(3, rtvs, &dsv);
		// Only the three queried targets and depth view carry acquired references.
		const SKSE::stl::scope_exit releaseAcquiredViews([&]() noexcept {
			for (int i = 0; i < 3; ++i) {
				if (rtvs[i])
					rtvs[i]->Release();
			}
			if (dsv)
				dsv->Release();
		});

		int side = -1;
		for (int i = 0; i < 6; ++i)
			if (rtvs[0] == REX::W32::AsReal(reflections.cubeSideRTV[i])) {
				side = i;
				break;
			}
		if (side == -1)
			return;

		occlusionClearedWithoutClouds = false;
		CheckResourcesSide(side);
		occlusionChanged = true;

		rtvs[3] = cubemapCloudOccRTVs[side].get();
		context->OMSetRenderTargets(4, rtvs, nullptr);

		float blendFactor[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
		UINT sampleMask = 0xffffffff;

		context->OMSetBlendState(cloudShadowBlendState.get(), blendFactor, sampleMask);
		// This override follows the engine state flush; the next draw must restore its output state.
		globals::game::stateUpdateFlags->set(RE::BSGraphics::ShaderFlags::DIRTY_RENDERTARGET);
		globals::game::stateUpdateFlags->set(RE::BSGraphics::ShaderFlags::DIRTY_ALPHA_BLEND);

		auto cubemapDepth = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kCUBEMAP_REFLECTIONS];
		context->PSSetShaderResources(17, 1, REX::W32::AsReal(&cubemapDepth.depthSRV));
	}
}

void CloudShadows::ModifySky(RE::BSRenderPass* Pass)
{
	overrideSky = false;
	if (!settings.Enabled || !resourcesReady || !Pass || !Pass->shaderProperty)
		return;

	auto shadowState = globals::game::shadowState;

	GET_INSTANCE_MEMBER(cubeMapRenderTarget, shadowState);

	if (cubeMapRenderTarget != RE::RENDER_TARGETS_CUBEMAP::kREFLECTIONS)
		return;

	auto skyProperty = static_cast<const RE::BSSkyShaderProperty*>(Pass->shaderProperty);

	if (skyProperty->uiSkyObjectType == RE::BSSkyShaderProperty::SkyObject::SO_CLOUDS) {
		overrideSky = true;
	}
}

bool CloudShadows::PrepareOcclusion()
{
	if (!settings.Enabled || !IsCloudShadowSceneReady()) {
		ResetRuntimeStateAfterGameLoad();
		return false;
	}
	if (!resourcesReady || !globals::d3d::context || !globals::state)
		return false;

	auto* sky = globals::game::sky;
	const bool cloudless = !sky->clouds || sky->clouds->numLayers == 0;
	if (occlusionNeedsClear || (cloudless && !occlusionClearedWithoutClouds)) {
		// A neutral source prevents uncaptured faces from exposing another scene's sky.
		CS_GPU_PASS("CloudShadows::ClearCloudlessOcclusion");
		const float black[4]{};
		for (const auto& rtv : cubemapCloudOccRTVs)
			globals::d3d::context->ClearRenderTargetView(rtv.get(), black);
		occlusionNeedsClear = false;
		occlusionChanged = true;
		copyInitialized = false;
		copyFrameChecker = {};
		faceFrameCheckers = {};
	}
	occlusionClearedWithoutClouds = cloudless;
	return true;
}

void CloudShadows::BindOcclusion(ID3D11ShaderResourceView* a_view)
{
	if (auto* context = globals::d3d::context) {
		context->PSSetShaderResources(25, 1, &a_view);
		context->CSSetShaderResources(25, 1, &a_view);
	}
}

void CloudShadows::ReflectionsPrepass()
{
	if (!PrepareOcclusion()) {
		BindOcclusion(nullptr);
		return;
	}

	const bool newFrame = copyFrameChecker.IsNewFrame();
	if (occlusionChanged && (!copyInitialized || newFrame)) {
		CS_GPU_PASS("CloudShadows::CopyCubemap");
		globals::d3d::context->CopyResource(texCubemapCloudOccCopy->resource.get(), texCubemapCloudOcc->resource.get());
		copyInitialized = true;
		occlusionChanged = false;
	}
	// Other passes can replace t25 even when the frame snapshot needs no copy.
	BindOcclusion(copyInitialized ? texCubemapCloudOccCopy->srv.get() : nullptr);
}

void CloudShadows::EarlyPrepass()
{
	BindOcclusion(PrepareOcclusion() ? texCubemapCloudOcc->srv.get() : nullptr);
}

void CloudShadows::SetupResources()
{
	resourcesReady = false;
	ResetRuntimeStateAfterGameLoad();
	auto* renderer = globals::game::renderer;
	auto* device = globals::d3d::device;
	if (!renderer || !device) {
		logger::error("Cloud Shadows resources unavailable: renderer or device missing");
		return;
	}

	try {
		const auto& reflections = renderer->GetRendererData().cubemapRenderTargets[RE::RENDER_TARGET_CUBEMAP::kREFLECTIONS];
		if (!reflections.texture)
			throw std::runtime_error("reflection cubemap missing");
		D3D11_TEXTURE2D_DESC texDesc{};
		REX::W32::AsReal(reflections.texture)->GetDesc(&texDesc);
		if (!texDesc.Width || texDesc.Width != texDesc.Height || texDesc.ArraySize != 6 || texDesc.SampleDesc.Count != 1)
			throw std::runtime_error("invalid reflection cubemap layout");
		// Cloud projection reads only mip zero; copying unused mips wastes bandwidth.
		texDesc.Format = DXGI_FORMAT_R8_UNORM;
		texDesc.MipLevels = 1;
		texDesc.Usage = D3D11_USAGE_DEFAULT;
		texDesc.CPUAccessFlags = 0;
		texDesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
		texDesc.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;
		auto occlusion = std::make_unique<Texture2D>(texDesc, "CloudShadows::Occlusion");
		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		srvDesc.Format = texDesc.Format;
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
		srvDesc.TextureCube.MipLevels = 1;
		occlusion->CreateSRV(srvDesc);

		std::array<winrt::com_ptr<ID3D11RenderTargetView>, 6> faceViews;
		for (uint32_t side = 0; side < faceViews.size(); ++side) {
			D3D11_RENDER_TARGET_VIEW_DESC rtvDesc{};
			rtvDesc.Format = texDesc.Format;
			rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
			rtvDesc.Texture2DArray.FirstArraySlice = side;
			rtvDesc.Texture2DArray.ArraySize = 1;
			DX::ThrowIfFailed(device->CreateRenderTargetView(occlusion->resource.get(), &rtvDesc, faceViews[side].put()));
			Util::SetResourceName(faceViews[side].get(), "CloudShadows::Occlusion Face %u RTV", side);
		}

		texDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		auto copy = std::make_unique<Texture2D>(texDesc, "CloudShadows::OcclusionCopy");
		copy->CreateSRV(srvDesc);

		D3D11_BLEND_DESC blendDesc{};
		blendDesc.RenderTarget[0].BlendEnable = true;
		blendDesc.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
		blendDesc.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
		blendDesc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
		blendDesc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_SRC_ALPHA;
		blendDesc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
		blendDesc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
		blendDesc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
		winrt::com_ptr<ID3D11BlendState> blendState;
		DX::ThrowIfFailed(device->CreateBlendState(&blendDesc, blendState.put()));
		Util::SetResourceName(blendState.get(), "CloudShadows::BlendState");

		texCubemapCloudOcc = std::move(occlusion);
		texCubemapCloudOccCopy = std::move(copy);
		cubemapCloudOccRTVs = std::move(faceViews);
		cloudShadowBlendState = std::move(blendState);
		resourcesReady = true;
	} catch (const std::exception& error) {
		logger::error("Cloud Shadows resource setup failed: {}", error.what());
	} catch (const winrt::hresult_error& error) {
		logger::error("Cloud Shadows resource setup failed: HRESULT {:08X}", static_cast<uint32_t>(error.code().value));
	}
}

void CloudShadows::Hooks::BSSkyShader_SetupMaterial::thunk(RE::BSShader* This, RE::BSRenderPass* Pass, uint32_t RenderFlags)
{
	globals::features::cloudShadows.ModifySky(Pass);
	func(This, Pass, RenderFlags);
}
