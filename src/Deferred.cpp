#include "Deferred.h"
#include "Diagnostics/RuntimeDetail.h"

#include <algorithm>
#include <format>
#include <intrin.h>
#include <stdexcept>
#include <type_traits>
#include <wrl/client.h>

#ifdef DEVBENCH_BRIDGE_ENABLED
#	include <array>
#	include <chrono>
#endif

#include <DDSTextureLoader.h>

#include "Diagnostics/CubemapDetailRuntime.h"
#include "Diagnostics/InitialBatchesDetailRuntime.h"
#include "Diagnostics/InitialBatchesShaderRuntime.h"
#include "Diagnostics/WorldDetail.h"
#include "GpuPass.h"
#include "ShaderCache.h"
#include "State.h"

#include "Features/CSEditor.h"
#include "Features/DynamicCubemaps.h"
#include "Features/FurShells.h"
#include "Features/IBL.h"
#include "Features/ScreenSpaceGI.h"
#include "Features/Skylighting.h"
#include "Features/SubsurfaceScattering.h"
#include "Features/TerrainBlending.h"
#include "Features/Upscaling.h"
#include "Features/Upscaling/NeuralRendering/CharacterCategoryFormat.h"
#include "Features/Upscaling/NeuralRendering/CharacterRendering.h"
#include "Features/VR.h"
#include "Features/WaterHorizonRenderer.h"

#include "Hooks.h"
#include "Utils/D3D.h"
#include "Utils/ResourceName.h"

namespace
{
	__declspec(noinline) void RecordEngineInitialBatches(RE::BSBatchRenderer* This, uint32_t StartRange, uint32_t EndRanges, uint32_t RenderFlags, int GeometryGroup)
	{
		const auto& func = Deferred::Hooks::Main_RenderWorld_Start::func;
		const CSX::ProfilerRecording::InitialBatchesDetail::RootScope detail(globals::state->frameCount, StartRange, EndRanges, RenderFlags, GeometryGroup, REL::Module::IsVR());
		const CSX::ProfilerRecording::InitialBatchesDetail::ShaderObservers shaders(CSX::ProfilerRecording::InitialBatchesDetail::Active());
		if (CSX::ProfilerRecording::WorldDetail::Admit(globals::state->frameCount)) {
			CS_GPU_PASS("WorldDetail::InitialBatches");
			func(This, StartRange, EndRanges, RenderFlags, GeometryGroup);
		} else {
			func(This, StartRange, EndRanges, RenderFlags, GeometryGroup);
		}
	}

	// Keep metadata storage and loader queries behind the enabled owner-thread gate.
	__declspec(noinline) void RecordEngineCubemap(RE::NiAVObject* camera, int a2, bool a3, bool a4, bool a5, const void* returnAddress)
	{
		const auto* state = globals::state;
		const auto& func = Deferred::Hooks::BSCubeMapCamera_RenderCubemap::func;
		const bool scopeAdmitted = CSX::ProfilerRecording::WorldDetail::Admit(state->frameCount);
		auto capture = CSX::ProfilerRecording::CubemapDetail::Begin(state->frameCount);
		if (capture) {
			capture->scopeAdmitted = scopeAdmitted;
			capture->requestedFaceMask = static_cast<uint32_t>(a2);
			capture->silhouette = a3;
			capture->clearScenes = a4;
			capture->argument4 = a5;
			capture->inWorld = state->inWorld;
			CSX::ProfilerRecording::CubemapDetail::ReadCaller(*capture, returnAddress);
			CSX::ProfilerRecording::CubemapDetail::ReadCamera(*capture, camera);
		}
		const Profiler::ScopedDrawObserver observe(globals::profiler, capture.get());
		if (scopeAdmitted) {
			CS_GPU_PASS_CAPTURE("WorldDetail::CubemapCapture", capture ? capture->timing : Util::PassTimingHandle{});
			func(camera, a2, a3, a4, a5);
		} else {
			func(camera, a2, a3, a4, a5);
		}
	}
}

#ifdef DEVBENCH_BRIDGE_ENABLED
namespace
{
	enum class SceneDepthCopyReason : size_t
	{
		Deferred,
		MasterDisabled,
		NoDeferredPass,
		OutsideWorld,
		EarlyCopyUnavailable,
		Count
	};

	void RecordSceneDepthCopy(SceneDepthCopyReason a_reason, bool a_copied)
	{
		static std::array<uint64_t, static_cast<size_t>(SceneDepthCopyReason::Count)> copies{};
		static uint64_t attempts = 0;
		static uint64_t failures = 0;
		static uint64_t frames = 0;
		static std::optional<uint32_t> lastFrame;
		static bool reportedFirstFallback = false;
		static auto lastReport = std::chrono::steady_clock::now();

		const auto frame = globals::state->frameCount;
		++attempts;
		if (!lastFrame || *lastFrame != frame) {
			++frames;
			lastFrame = frame;
		}
		if (a_copied)
			++copies[static_cast<size_t>(a_reason)];
		else
			++failures;

		const auto now = std::chrono::steady_clock::now();
		const bool firstFallback = a_reason != SceneDepthCopyReason::Deferred && !reportedFirstFallback;
		if (!firstFallback && now - lastReport < std::chrono::seconds(10))
			return;
		reportedFirstFallback |= firstFallback;
		lastReport = now;
		logger::info(
			"[Deferred::SceneDepth] cumulative attempts={} frames={} early={} fallbackDisabled={} fallbackNoPass={} fallbackOutsideWorld={} fallbackEarlyUnavailable={} failures={} frame={} enabled={}",
			attempts, frames, copies[0], copies[1], copies[2], copies[3], copies[4], failures,
			frame, globals::shaderCache->IsEnabled());
	}
}
#endif

struct DepthStates
{
	ID3D11DepthStencilState* a[6][40];
};

struct BlendStates
{
	ID3D11BlendState* a[7][2][13][2];

	static BlendStates* GetSingleton()
	{
		static auto blendStates = reinterpret_cast<BlendStates*>(REL::RelocationID(524749, 411364).address());
		return blendStates;
	}
};

static void ReleaseRenderTargetSlot(RE::RENDER_TARGET target)
{
	auto renderer = globals::game::renderer;
	if (!renderer)
		return;

	auto& data = renderer->GetRuntimeData().renderTargets[target];
	if (data.UAV) {
		data.UAV->Release();
		data.UAV = nullptr;
	}
	if (data.RTV) {
		data.RTV->Release();
		data.RTV = nullptr;
	}
	if (data.SRV) {
		data.SRV->Release();
		data.SRV = nullptr;
	}
	if (data.texture) {
		data.texture->Release();
		data.texture = nullptr;
	}
}

void SetupRenderTarget(RE::RENDER_TARGET target, D3D11_TEXTURE2D_DESC texDesc, D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc, D3D11_RENDER_TARGET_VIEW_DESC rtvDesc, D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc, DXGI_FORMAT format, uint bindFlags)
{
	auto renderer = globals::game::renderer;
	auto device = globals::d3d::device;

	texDesc.BindFlags = bindFlags;
	texDesc.Format = format;
	srvDesc.Format = format;
	rtvDesc.Format = format;
	uavDesc.Format = format;

	Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
	Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
	Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> uav;
	const auto name = std::format("Deferred::{}", magic_enum::enum_name(target));
	DX::ThrowIfFailed(device->CreateTexture2D(&texDesc, nullptr, texture.GetAddressOf()));
	Util::SetResourceName(texture.Get(), "%s", name.c_str());

	if (texDesc.BindFlags & D3D11_BIND_SHADER_RESOURCE) {
		DX::ThrowIfFailed(device->CreateShaderResourceView(texture.Get(), &srvDesc, srv.GetAddressOf()));
		Util::SetResourceName(srv.Get(), "%s SRV", name.c_str());
	}
	if (texDesc.BindFlags & D3D11_BIND_RENDER_TARGET) {
		DX::ThrowIfFailed(device->CreateRenderTargetView(texture.Get(), &rtvDesc, rtv.GetAddressOf()));
		Util::SetResourceName(rtv.Get(), "%s RTV", name.c_str());
	}
	if (texDesc.BindFlags & D3D11_BIND_UNORDERED_ACCESS) {
		DX::ThrowIfFailed(device->CreateUnorderedAccessView(texture.Get(), &uavDesc, uav.GetAddressOf()));
		Util::SetResourceName(uav.Get(), "%s UAV", name.c_str());
	}

	// Publish only a complete target; failures leave the previous layout usable.
	auto& data = renderer->GetRuntimeData().renderTargets[target];
	ReleaseRenderTargetSlot(target);
	data.texture = REX::W32::AsW32(texture.Detach());
	data.SRV = REX::W32::AsW32(srv.Detach());
	data.RTV = REX::W32::AsW32(rtv.Detach());
	data.UAV = REX::W32::AsW32(uav.Detach());
}

void Deferred::ReleaseRenderTargets()
{
	finalSceneDepthFrame.reset();
	characterCategoryCaptureValid = false;
	failedCharacterCategoryMode.reset();
	NeuralRendering::CharacterRendering::Instance().Invalidate();
	ReleaseRenderTargetSlot(ALBEDO);
	ReleaseRenderTargetSlot(SPECULAR);
	ReleaseRenderTargetSlot(REFLECTANCE);
	ReleaseRenderTargetSlot(NORMALROUGHNESS);
	ReleaseRenderTargetSlot(MASKS);
	ReleaseRenderTargetSlot(MASKS2);
	ReleaseRenderTargetSlot(RE::RENDER_TARGETS::kWATER_1);
	ReleaseRenderTargetSlot(RE::RENDER_TARGETS::kWATER_2);
}

void Deferred::SetupDiffuseInputBuffer()
{
	diffuseInputCB.reset();
	uploadedDiffuseInput.reset();
	try {
		auto desc = ConstantBufferDesc<SSS::DeferredInput::Control>(false);
		// UpdateSubresource reads the entire allocation, including any buffer padding.
		desc.ByteWidth = sizeof(SSS::DeferredInput::Control);
		diffuseInputCB = std::make_unique<ConstantBuffer>(desc, "Deferred::DiffuseInputCB");
	} catch (const std::exception& e) {
		logger::warn("[Deferred] Composite constants unavailable; using the SSS copy path and skipping AO: {}", e.what());
	}
}

void Deferred::BindDiffuseInput(const SSS::DeferredInput::Control& a_input)
{
	if (diffuseInputCB && uploadedDiffuseInput != a_input) {
		diffuseInputCB->Update(a_input);
		uploadedDiffuseInput = a_input;
	}
	// Private passes can replace b0 even when our buffer contents have not changed.
	ID3D11Buffer* buffer = diffuseInputCB ? diffuseInputCB->CB() : nullptr;
	globals::d3d::context->CSSetConstantBuffers(0, 1, &buffer);
}

static void PrecacheCompositeShaders();

void Deferred::SetupResources()
{
	static bool initialCachePrepared = false;
	if (!initialCachePrepared) {
		initialCachePrepared = true;
		PrecacheCompositeShaders();
	}
	finalSceneDepthFrame.reset();
	auto renderer = globals::game::renderer;
	static ID3D11Device* shaderDevice = nullptr;
	if (shaderDevice != globals::d3d::device) {
		ClearShaderCache();
		if (linearSampler) {
			linearSampler->Release();
			linearSampler = nullptr;
		}
		if (pointSampler) {
			pointSampler->Release();
			pointSampler = nullptr;
		}
		delete perShadow;
		perShadow = nullptr;
		delete directionalShadowLights;
		directionalShadowLights = nullptr;
		shaderDevice = globals::d3d::device;
	}

	SetupDiffuseInputBuffer();

	{
		auto& main = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN];

		D3D11_TEXTURE2D_DESC texDesc{};
		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
		D3D11_RENDER_TARGET_VIEW_DESC rtvDesc = {};
		D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc = {};

		REX::W32::AsReal(main.texture)->GetDesc(&texDesc);
		REX::W32::AsReal(main.SRV)->GetDesc(&srvDesc);
		REX::W32::AsReal(main.RTV)->GetDesc(&rtvDesc);
		REX::W32::AsReal(main.UAV)->GetDesc(&uavDesc);

		// Available targets:
		// MAIN ONLY ALPHA
		// WATER REFLECTIONS
		// BLURFULL_BUFFER
		// LENSFLAREVIS
		// SAO DOWNSCALED
		// SAO CAMERAZ+MIP_LEVEL_0_ESRAM
		// SAO_RAWAO_DOWNSCALED
		// SAO_RAWAO_PREVIOUS_DOWNSCALDE
		// SAO_TEMP_BLUR_DOWNSCALED
		// INDIRECT
		// INDIRECT_DOWNSCALED
		// RAWINDIRECT
		// RAWINDIRECT_DOWNSCALED
		// RAWINDIRECT_PREVIOUS
		// RAWINDIRECT_PREVIOUS_DOWNSCALED
		// RAWINDIRECT_SWAP
		// VOLUMETRIC_LIGHTING_HALF_RES
		// VOLUMETRIC_LIGHTING_BLUR_HALF_RES
		// VOLUMETRIC_LIGHTING_QUARTER_RES
		// VOLUMETRIC_LIGHTING_BLUR_QUARTER_RES
		// TEMPORAL_AA_WATER_1
		// TEMPORAL_AA_WATER_2

		// Albedo
		SetupRenderTarget(ALBEDO, texDesc, srvDesc, rtvDesc, uavDesc, DXGI_FORMAT_R10G10B10A2_UNORM, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
		// Specular
		SetupRenderTarget(SPECULAR, texDesc, srvDesc, rtvDesc, uavDesc, DXGI_FORMAT_R11G11B10_FLOAT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
		// Reflectance
		SetupRenderTarget(REFLECTANCE, texDesc, srvDesc, rtvDesc, uavDesc, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
		// Normal + Roughness
		SetupRenderTarget(NORMALROUGHNESS, texDesc, srvDesc, rtvDesc, uavDesc, DXGI_FORMAT_R10G10B10A2_UNORM, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
		// Masks
		SetupRenderTarget(MASKS, texDesc, srvDesc, rtvDesc, uavDesc, DXGI_FORMAT_R11G11B10_FLOAT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
		const bool categories = globals::features::upscaling.IsCharacterNeuralRenderingRouteConfigured();
		const auto maskFormat = categories ? NeuralRendering::kCharacterCategoryFormat : NeuralRendering::kVertexAoFormat;
		SetupRenderTarget(MASKS2, texDesc, srvDesc, rtvDesc, uavDesc, maskFormat, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
		characterCategoryEnabled = categories;
		characterCategoryCaptureValid = false;
		failedCharacterCategoryMode.reset();
		NeuralRendering::CharacterRendering::Instance().Invalidate();

		// TAA Water Buffers
		SetupRenderTarget(RE::RENDER_TARGETS::kWATER_1, texDesc, srvDesc, rtvDesc, uavDesc, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
		SetupRenderTarget(RE::RENDER_TARGETS::kWATER_2, texDesc, srvDesc, rtvDesc, uavDesc, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
	}

	{
		auto device = globals::d3d::device;

		if (!linearSampler || !pointSampler) {
			D3D11_SAMPLER_DESC samplerDesc = {};
			samplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
			samplerDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
			samplerDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
			samplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
			samplerDesc.MaxAnisotropy = 1;
			samplerDesc.MinLOD = 0;
			samplerDesc.MaxLOD = D3D11_FLOAT32_MAX;
			DX::ThrowIfFailed(device->CreateSamplerState(&samplerDesc, &linearSampler));

			samplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
			DX::ThrowIfFailed(device->CreateSamplerState(&samplerDesc, &pointSampler));
		}
	}

	{
		D3D11_BUFFER_DESC sbDesc{};
		sbDesc.Usage = D3D11_USAGE_DEFAULT;
		sbDesc.CPUAccessFlags = 0;
		sbDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
		sbDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;

		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		srvDesc.Format = DXGI_FORMAT_UNKNOWN;
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
		srvDesc.Buffer.FirstElement = 0;

		D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
		uavDesc.Format = DXGI_FORMAT_UNKNOWN;
		uavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
		uavDesc.Buffer.FirstElement = 0;
		uavDesc.Buffer.Flags = 0;

		std::uint32_t numElements = 1;

		sbDesc.StructureByteStride = sizeof(PerGeometry);
		sbDesc.ByteWidth = sizeof(PerGeometry) * numElements;
		if (!perShadow) {
			perShadow = new Buffer(sbDesc);
			srvDesc.Buffer.NumElements = numElements;
			perShadow->CreateSRV(srvDesc);
			uavDesc.Buffer.NumElements = numElements;
			perShadow->CreateUAV(uavDesc);
		}

		copyShadowCS.Get(
			L"Data\\Shaders\\CopyShadowDataCS.hlsl",
			{},
			"cs_5_0",
			"main",
			"Deferred::CopyShadowDataCS");
	}

	{
		D3D11_BUFFER_DESC sbDesc{};
		sbDesc.Usage = D3D11_USAGE_DYNAMIC;
		sbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		sbDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		sbDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		sbDesc.StructureByteStride = sizeof(DirectionalShadowLightData);
		sbDesc.ByteWidth = sizeof(DirectionalShadowLightData);

		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		srvDesc.Format = DXGI_FORMAT_UNKNOWN;
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
		srvDesc.Buffer.FirstElement = 0;
		srvDesc.Buffer.NumElements = 1;

		if (!directionalShadowLights) {
			directionalShadowLights = new Buffer(sbDesc, nullptr, "Deferred::DirectionalShadowLights");
			directionalShadowLights->CreateSRV(srvDesc);
		}
	}

	{
		D3D11_TEXTURE2D_DESC texDesc;
		auto mainTex = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN];
		REX::W32::AsReal(mainTex.texture)->GetDesc(&texDesc);

		texDesc.Format = DXGI_FORMAT_R11G11B10_FLOAT;
		texDesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;

		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {
			.Format = texDesc.Format,
			.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D,
			.Texture2D = {
				.MostDetailedMip = 0,
				.MipLevels = 1 }
		};
		D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc = {
			.Format = texDesc.Format,
			.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D,
			.Texture2D = { .MipSlice = 0 }
		};
	}
}

void Deferred::CopyShadowData()
{
	CS_GPU_PASS("Deferred::CopyShadowData");
	auto* copyShader = copyShadowCS.Get(
		L"Data\\Shaders\\CopyShadowDataCS.hlsl",
		{},
		"cs_5_0",
		"main",
		"Deferred::CopyShadowDataCS");
	if (!copyShader) {
		auto* context = globals::d3d::context;
		ID3D11ShaderResourceView* sourceShadow = nullptr;
		context->PSGetShaderResources(4, 1, &sourceShadow);
		ID3D11ShaderResourceView* fallbackSRVs[2]{ sourceShadow, nullptr };
		context->PSSetShaderResources(18, ARRAYSIZE(fallbackSRVs), fallbackSRVs);
		if (sourceShadow)
			sourceShadow->Release();
		return;
	}

	auto context = globals::d3d::context;

	ID3D11UnorderedAccessView* uavs[1]{ perShadow->uav.get() };
	context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);

	ID3D11Buffer* buffers[3]{};
	context->PSGetConstantBuffers(0, 3, buffers);

	// Slot b12 contains the utility-shadow constants expected by CopyShadowDataCS.
	// Replace b1 with b12 and release the overwritten COM ref from PSGetConstantBuffers.
	ID3D11Buffer* utilityShadowBuffer = nullptr;
	context->PSGetConstantBuffers(12, 1, &utilityShadowBuffer);
	if (buffers[1]) {
		buffers[1]->Release();
	}
	buffers[1] = utilityShadowBuffer;

	context->CSSetConstantBuffers(0, 3, buffers);

	context->CSSetShader(copyShader, nullptr, 0);

	context->Dispatch(1, 1, 1);

	uavs[0] = nullptr;
	context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);

	// Release COM refs returned by PSGetConstantBuffers.
	for (auto& buffer : buffers) {
		if (buffer) {
			buffer->Release();
			buffer = nullptr;
		}
	}
	context->CSSetConstantBuffers(0, 3, buffers);

	context->CSSetShader(nullptr, nullptr, 0);

	{
		context->PSGetShaderResources(4, 1, &shadowView);

		ID3D11ShaderResourceView* srvs[2]{
			shadowView,
			perShadow->srv.get(),
		};

		context->PSSetShaderResources(18, ARRAYSIZE(srvs), srvs);

		// Release COM object to prevent memory leak
		if (shadowView)
			shadowView->Release();
	}
}

template <typename T>
void Deferred::SetShadowCascadeParameters(const T& lightData, DirectionalShadowLightData& dd)
{
	using descriptor_array_type = std::remove_cvref_t<decltype(lightData.shadowmapDescriptors)>;
	using descriptor_size_type = typename descriptor_array_type::size_type;

	const descriptor_size_type descriptorCount = lightData.shadowmapDescriptors.size();
	const descriptor_size_type maxCascadeCount = static_cast<descriptor_size_type>(std::size(dd.ShadowProj));
	const descriptor_size_type count = std::min(descriptorCount, maxCascadeCount);
	for (descriptor_size_type i = 0; i < count; i++) {
		auto proj = DirectX::XMLoadFloat4x4(reinterpret_cast<const DirectX::XMFLOAT4X4*>(&lightData.shadowmapDescriptors[i].lightTransform));
		DirectX::XMStoreFloat4x4(reinterpret_cast<DirectX::XMFLOAT4X4*>(&dd.ShadowProj[i]), proj);

		DirectX::XMMATRIX invProj = DirectX::XMMatrixInverse(nullptr, proj);
		DirectX::XMStoreFloat4x4(reinterpret_cast<DirectX::XMFLOAT4X4*>(&dd.InvShadowProj[i]), invProj);
	}
}

void Deferred::CopyShadowLightData()
{
	CS_GPU_PASS("Deferred::CopyShadowLightData");

	auto* context = globals::d3d::context;
	if (!context)
		return;

	if (!directionalShadowLights) {
		ID3D11ShaderResourceView* nullSRV = nullptr;
		context->PSSetShaderResources(98, 1, &nullSRV);
		return;
	}

	DirectionalShadowLightData dd{};

	auto* shadowSceneNode = globals::game::smState ? globals::game::smState->shadowSceneNode[0] : nullptr;
	auto* sunShadowLight = shadowSceneNode ? shadowSceneNode->GetRuntimeData().sunShadowDirLight : nullptr;
	if (sunShadowLight) {
		auto& dirData = sunShadowLight->GetShadowDirectionalLightRuntimeData();
		dd.EndSplitDistances = { dirData.endSplitDistances[0], dirData.endSplitDistances[1] };
		dd.StartSplitDistances = { dirData.startSplitDistances[0], dirData.startSplitDistances[1] };

		if (globals::game::isVR)
			SetShadowCascadeParameters(sunShadowLight->GetVRRuntimeData(), dd);
		else
			SetShadowCascadeParameters(sunShadowLight->GetRuntimeData(), dd);
	}

	const auto upload = [&]<bool Detailed>() {
		namespace Detail = CSX::ProfilerRecording::RuntimeDetail;
		Detail::ShadowUploadProbe<Detailed> probe(Detailed && globals::state ? globals::state->frameCount : 0, sizeof(dd));
		D3D11_MAPPED_SUBRESOURCE mapped{};
		const auto result = probe.Measure(Detail::ShadowPhase::Map, [&] {
			return context->Map(directionalShadowLights->resource.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
		});
		probe.Mapped(result);
		DX::ThrowIfFailed(result);
		probe.Measure(Detail::ShadowPhase::Copy, [&] { memcpy(mapped.pData, &dd, sizeof(dd)); });
		probe.Measure(Detail::ShadowPhase::Unmap, [&] { context->Unmap(directionalShadowLights->resource.get(), 0); });
		ID3D11ShaderResourceView* srv = directionalShadowLights->srv.get();
		probe.Measure(Detail::ShadowPhase::Bind, [&] { context->PSSetShaderResources(98, 1, &srv); });
		probe.Finish();
	};
	if (CSX::ProfilerRecording::RuntimeDetail::Enabled())
		upload.template operator()<true>();
	else
		upload.template operator()<false>();
}

void Deferred::ReflectionsPrepasses()
{
	CS_GPU_PASS("Deferred::ReflectionsPrepass");

	auto shaderCache = globals::shaderCache;

	if (!shaderCache->IsEnabled())
		return;

	auto state = globals::state;

	state->activeReflections = true;
	state->UpdateSharedData(false, false);

	auto context = globals::d3d::context;
	context->OMSetRenderTargets(0, nullptr, nullptr);  // Unbind all bound render targets

	globals::game::stateUpdateFlags->set(RE::BSGraphics::ShaderFlags::DIRTY_RENDERTARGET);  // Run OMSetRenderTargets again

	Feature::ForEachLoadedFeature("ReflectionsPrepass", [](Feature* feature) { feature->ReflectionsPrepass(); }, true);
}

void Deferred::EarlyPrepasses()
{
	CS_GPU_PASS("Deferred::EarlyPrepass");
	finalSceneDepthFrame.reset();

	auto shaderCache = globals::shaderCache;

	if (!shaderCache->IsEnabled())
		return;

	globals::state->UpdateSharedData(false, true);

	auto context = globals::d3d::context;
	context->OMSetRenderTargets(0, nullptr, nullptr);  // Unbind all bound render targets

	globals::game::stateUpdateFlags->set(RE::BSGraphics::ShaderFlags::DIRTY_RENDERTARGET);  // Run OMSetRenderTargets again

	CopyShadowLightData();

	Feature::ForEachLoadedFeature("EarlyPrepass", [](Feature* feature) { feature->EarlyPrepass(); }, true);
}

void Deferred::PrepassPasses()
{
	CS_GPU_PASS("Deferred::Prepass");

	auto shaderCache = globals::shaderCache;

	if (!shaderCache->IsEnabled())
		return;

	auto context = globals::d3d::context;
	context->OMSetRenderTargets(0, nullptr, nullptr);  // Unbind all bound render targets

	Feature::ForEachLoadedFeature("Prepass", [](Feature* feature) { feature->Prepass(); }, true);
}

void Deferred::UpdateCharacterCategoryTarget()
{
	const bool requested = globals::features::upscaling.IsCharacterNeuralRenderingRouteConfigured();
	if (requested == characterCategoryEnabled) {
		failedCharacterCategoryMode.reset();
		return;
	}
	if (failedCharacterCategoryMode == requested)
		return;

	NeuralRendering::CharacterRendering::Instance().Invalidate();
	auto& target = globals::game::renderer->GetRuntimeData().renderTargets[MASKS2];
	try {
		if (!REX::W32::AsReal(target.texture) || !REX::W32::AsReal(target.SRV) || !REX::W32::AsReal(target.RTV))
			throw std::runtime_error("Deferred mask target is incomplete");
		D3D11_TEXTURE2D_DESC textureDesc{};
		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		D3D11_RENDER_TARGET_VIEW_DESC rtvDesc{};
		REX::W32::AsReal(target.texture)->GetDesc(&textureDesc);
		REX::W32::AsReal(target.SRV)->GetDesc(&srvDesc);
		REX::W32::AsReal(target.RTV)->GetDesc(&rtvDesc);
		SetupRenderTarget(MASKS2, textureDesc, srvDesc, rtvDesc, {},
			requested ? NeuralRendering::kCharacterCategoryFormat : NeuralRendering::kVertexAoFormat,
			D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
		characterCategoryEnabled = requested;
		failedCharacterCategoryMode.reset();
	} catch (const std::exception& error) {
		// Retry after a settings transition or resource recreation, not every draw.
		failedCharacterCategoryMode = requested;
		logger::error("Deferred mask layout switch failed; retaining the previous layout: {}", error.what());
	}
}

void Deferred::StartDeferred()
{
	finalSceneDepthFrame.reset();
	if (!globals::state->inWorld)
		return;
	UpdateCharacterCategoryTarget();
	characterCategoryCaptureValid = characterCategoryEnabled;
	globals::state->UpdateSharedData(true, false);

	auto shadowState = globals::game::shadowState;
	GET_INSTANCE_MEMBER(renderTargets, shadowState)
	GET_INSTANCE_MEMBER(setRenderTargetMode, shadowState)
	GET_INSTANCE_MEMBER(stateUpdateFlags, shadowState)

	// Backup original render targets
	for (uint i = 0; i < 4; i++) {
		forwardRenderTargets[i] = renderTargets[i];
	}

	RE::RENDER_TARGET targets[8]{
		RE::RENDER_TARGET::kMAIN,
		RE::RENDER_TARGET::kMOTION_VECTOR,
		NORMALROUGHNESS,
		ALBEDO,
		SPECULAR,
		REFLECTANCE,
		MASKS,
		MASKS2
	};

	for (uint i = 2; i < 8; i++) {
		renderTargets[i] = targets[i];                                             // We must use unused targets to be indexable
		setRenderTargetMode[i] = RE::BSGraphics::SetRenderTargetMode::SRTM_CLEAR;  // Dirty from last frame, this calls ClearRenderTargetView once
	}

	stateUpdateFlags.set(RE::BSGraphics::ShaderFlags::DIRTY_RENDERTARGET);  // Run OMSetRenderTargets again

	deferredPass = true;

	{
		auto context = globals::d3d::context;

		ID3D11Buffer* buffers[1] = { *globals::game::perFrame.get() };

		ID3D11Buffer* vrBuffer = nullptr;

		if (REL::Module::IsVR()) {
			static REL::Relocation<ID3D11Buffer**> VRValues{ REL::Offset(0x3180688) };
			vrBuffer = *VRValues.get();
		}
		if (vrBuffer) {
			context->CSSetConstantBuffers(12, 1, buffers);
			context->CSSetConstantBuffers(13, 1, &vrBuffer);
		} else {
			context->CSSetConstantBuffers(12, 1, buffers);
		}
	}

	PrepassPasses();

	OverrideBlendStates();
}

bool Deferred::IsSceneDepthFinal() const
{
	return globals::state && finalSceneDepthFrame && *finalSceneDepthFrame == globals::state->frameCount;
}

bool Deferred::CopySceneDepth()
{
	auto renderer = globals::game::renderer;
	auto context = globals::d3d::context;
	if (!renderer || !context || !globals::state)
		return false;

	auto& depth = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
	auto& depthCopy = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY];

	// A master-switch change can skip terrain rendering after its SRV redirection.
	auto& terrainBlending = globals::features::terrainBlending;
	if (terrainBlending.loaded && terrainBlending.blendedDepthTexture) {
		auto* blendedDepthSRV = terrainBlending.blendedDepthTexture->srv.get();
		if (blendedDepthSRV && REX::W32::AsReal(depth.depthSRV) == blendedDepthSRV)
			depth.depthSRV = REX::W32::AsW32(terrainBlending.depthSRVBackup);
		if (blendedDepthSRV && REX::W32::AsReal(depthCopy.depthSRV) == blendedDepthSRV)
			depthCopy.depthSRV = REX::W32::AsW32(terrainBlending.prepassSRVBackup);
	}

	if (!depth.texture || !REX::W32::AsReal(depthCopy.texture) || !REX::W32::AsReal(depthCopy.depthSRV))
		return false;

	CS_GPU_PASS("Deferred::CopySceneDepth");
	// Water also consumes this copy, including pixels outside the active scaled area.
	context->CopyResource(REX::W32::AsReal(depthCopy.texture), REX::W32::AsReal(depth.texture));
	finalSceneDepthFrame = globals::state->frameCount;
	if (globals::state->inWorld && globals::shaderCache && globals::shaderCache->IsEnabled()) {
		// Forward screen-space consumers must share the completed depth used by compute passes.
		ID3D11ShaderResourceView* srv = REX::W32::AsReal(depthCopy.depthSRV);
		context->PSSetShaderResources(17, 1, &srv);
	}
	return true;
}

void Deferred::DeferredPasses()
{
	CS_GPU_PASS("Deferred::DeferredPasses");

	auto renderer = globals::game::renderer;
	auto context = globals::d3d::context;

	Util::BindGlobalConstantBuffersForCS(context);
	const bool copiedDepth = CopySceneDepth();
#ifdef DEVBENCH_BRIDGE_ENABLED
	RecordSceneDepthCopy(SceneDepthCopyReason::Deferred, copiedDepth);
#else
	(void)copiedDepth;
#endif

	auto specular = renderer->GetRuntimeData().renderTargets[SPECULAR];
	auto albedo = renderer->GetRuntimeData().renderTargets[ALBEDO];
	auto normalRoughness = renderer->GetRuntimeData().renderTargets[NORMALROUGHNESS];
	auto masks = renderer->GetRuntimeData().renderTargets[MASKS];
	auto masks2 = renderer->GetRuntimeData().renderTargets[MASKS2];

	auto main = renderer->GetRuntimeData().renderTargets[forwardRenderTargets[0]];
	auto normals = renderer->GetRuntimeData().renderTargets[forwardRenderTargets[2]];
	auto depth = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
	auto reflectance = renderer->GetRuntimeData().renderTargets[REFLECTANCE];

	auto motionVectors = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMOTION_VECTOR];

	bool interior = Util::IsInterior();

	auto& skylighting = globals::features::skylighting;

	auto& ssgi = globals::features::screenSpaceGI;
	if (ssgi.loaded)
		ssgi.DrawSSGI();
	auto [ssgi_ao, ssgi_y, ssgi_cocg, ssgi_gi_spec] = ssgi.GetOutputTextures();
	bool ssgi_hq_spec = ssgi.settings.Enabled && ssgi.IsSpecularGIActive();

	const bool submitStageSceneDomain = globals::features::upscaling.loaded && globals::features::upscaling.IsSubmitStageUpscalingActive();
	auto dispatchCount = Util::GetScreenDispatchCount(true, submitStageSceneDomain);

	auto& sss = globals::features::subsurfaceScattering;
	auto sssInput = sss.loaded ? sss.DrawSSS(main, true) : SSS::DeferredInput{};

	auto& dynamicCubemaps = globals::features::dynamicCubemaps;
	if (dynamicCubemaps.loaded)
		dynamicCubemaps.UpdateCubemap(REX::W32::AsReal(main.SRV), [](void* input) { static_cast<SSS::DeferredInput*>(input)->Materialize(); }, &sssInput);

	auto& ibl = globals::features::ibl;

	auto* compositeShader = interior ? GetComputeMainCompositeInterior() : GetComputeMainComposite();
	SSS::DeferredInput::Control diffuseInput{};
	if (compositeShader && diffuseInputCB) {
		diffuseInput = sssInput.Prepare(REX::W32::AsReal(main.UAV),
			std::min(dispatchCount.x * 8u, static_cast<uint32_t>(globals::state->screenSize.x)),
			std::min(dispatchCount.y * 8u, static_cast<uint32_t>(globals::state->screenSize.y)));
	} else {
		sssInput.Materialize();
	}
	if (ssgi_ao) {
		// Use the render-owned constants that produced this frame's linear AO.
		diffuseInput.aoPower = ssgi.ssgiCBData.AOPower;
		diffuseInput.aoFadeStart = ssgi.ssgiCBData.DepthFadeRange.x;
		diffuseInput.aoFadeScale = ssgi.ssgiCBData.DepthFadeScaleConst;
		diffuseInput.aoCullDistance = ssgi.ssgiCBData.VRCullDistance;
		diffuseInput.aoResolved = ssgi.ssgiCBData.AOOutputResolved;
	}

	// Deferred Composite
	{
		CS_GPU_PASS("Deferred::DeferredComposite");

		// Compute features before this pass may bind their own private state.
		// Rebind global CS constants here so deferred composite never depends on
		// state left behind by SSGI/SSS/shadows or future feature passes.
		Util::BindGlobalConstantBuffersForCS(context);

		BindDiffuseInput(diffuseInput);

		ID3D11ShaderResourceView* srvs[17]{
			REX::W32::AsReal(specular.SRV),
			REX::W32::AsReal(albedo.SRV),
			REX::W32::AsReal(normalRoughness.SRV),
			REX::W32::AsReal(masks.SRV),
			dynamicCubemaps.loaded || REL::Module::IsVR() || ssgi_ao ? Util::GetCurrentSceneDepthSRV(false) : nullptr,
			dynamicCubemaps.loaded ? REX::W32::AsReal(reflectance.SRV) : nullptr,
			dynamicCubemaps.loaded ? dynamicCubemaps.GetPublishedCubemap() : nullptr,
			dynamicCubemaps.loaded ? dynamicCubemaps.GetPublishedCubemap(true) : nullptr,
			dynamicCubemaps.loaded && skylighting.IsRuntimeActive() && skylighting.texProbeArray ? skylighting.texProbeArray->srv.get() : nullptr,
			REX::W32::AsReal(masks2.SRV),
			ssgi_ao,
			ssgi_y,
			ssgi_cocg,
			ssgi_hq_spec ? ssgi_gi_spec : nullptr,
			ibl.IsRuntimeEnabled() && ibl.dynamicIBLValid && ibl.envIBLTexture ? ibl.envIBLTexture->srv.get() : nullptr,
			ibl.IsRuntimeEnabled() && ibl.dynamicIBLValid && ibl.skyIBLTexture ? ibl.skyIBLTexture->srv.get() : nullptr,
			sssInput.View(),
		};

		if (dynamicCubemaps.loaded)
			context->CSSetSamplers(0, 1, &linearSampler);

		context->CSSetShaderResources(0, ARRAYSIZE(srvs), srvs);

		const bool sampleRoofCoverage = dynamicCubemaps.loaded && skylighting.IsRuntimeActive();
		ID3D11ShaderResourceView* coverageSRVs[2]{
			sampleRoofCoverage && skylighting.texAccumFramesArray ? skylighting.texAccumFramesArray->srv.get() : nullptr,
			sampleRoofCoverage && skylighting.texZenithOcclusion ? skylighting.texZenithOcclusion->srv.get() : nullptr
		};
		context->CSSetShaderResources(18, ARRAYSIZE(coverageSRVs), coverageSRVs);

		ID3D11UnorderedAccessView* uavs[3]{ REX::W32::AsReal(main.UAV), REX::W32::AsReal(normals.UAV), REX::W32::AsReal(motionVectors.UAV) };
		context->CSSetUnorderedAccessViews(0, ARRAYSIZE(uavs), uavs, nullptr);

		if (compositeShader) {
			context->CSSetShader(compositeShader, nullptr, 0);
			CS_GPU_PASS("DeferredComposite");
			context->Dispatch(dispatchCount.x, dispatchCount.y, 1);
			sssInput.Consume();
		}
	}

	ID3D11ShaderResourceView* inputView = nullptr;
	ID3D11Buffer* inputBuffer = nullptr;
	context->CSSetShaderResources(16, 1, &inputView);
	context->CSSetConstantBuffers(0, 1, &inputBuffer);

	if (globals::game::isVR && globals::features::vr.loaded) {
		CS_GPU_PASS("VR::StereoBlend");
		globals::features::vr.DrawStereoBlend();
	}

	// Clear
	{
		ID3D11ShaderResourceView* views[17]{};
		context->CSSetShaderResources(0, ARRAYSIZE(views), views);
		context->CSSetShaderResources(18, 2, views);

		ID3D11UnorderedAccessView* uavs[3]{ nullptr, nullptr, nullptr };
		context->CSSetUnorderedAccessViews(0, ARRAYSIZE(uavs), uavs, nullptr);

		ID3D11Buffer* buffers[1] = { nullptr };
		context->CSSetConstantBuffers(12, 1, buffers);

		context->CSSetShader(nullptr, nullptr, 0);
	}

	if (dynamicCubemaps.loaded)
		dynamicCubemaps.PostDeferred();
}

void Deferred::EndDeferred()
{
	// A started pass owns render-target and blend-state restoration even if the
	// master shader switch or world-render state changes before it ends.
	if (!deferredPass)
		return;

	auto shadowState = globals::game::shadowState;
	GET_INSTANCE_MEMBER(renderTargets, shadowState)
	GET_INSTANCE_MEMBER(stateUpdateFlags, shadowState)

	// Do not render to our targets past this point
	for (uint i = 0; i < 4; i++) {
		renderTargets[i] = forwardRenderTargets[i];
	}

	for (uint i = 4; i < 8; i++) {
		renderTargets[i] = RE::RENDER_TARGET::kNONE;
	}

	auto context = globals::d3d::context;
	context->OMSetRenderTargets(0, nullptr, nullptr);  // Unbind all bound render targets

	DeferredPasses();  // Perform deferred passes and composite forward buffers

	stateUpdateFlags.set(RE::BSGraphics::ShaderFlags::DIRTY_RENDERTARGET);  // Run OMSetRenderTargets again

	deferredPass = false;

	ResetBlendStates();
}

void Deferred::OverrideBlendStates()
{
	auto blendStates = BlendStates::GetSingleton();

	static std::once_flag setup;
	std::call_once(setup, [&]() {
		auto device = globals::d3d::device;

		for (int a = 0; a < 7; a++) {
			for (int b = 0; b < 2; b++) {
				for (int c = 0; c < 13; c++) {
					for (int d = 0; d < 2; d++) {
						forwardBlendStates[a][b][c][d] = blendStates->a[a][b][c][d];

						if (auto blendState = forwardBlendStates[a][b][c][d]) {
							D3D11_BLEND_DESC blendDesc;
							forwardBlendStates[a][b][c][d]->GetDesc(&blendDesc);

							blendDesc.IndependentBlendEnable = true;

							// Default to original blending method
							for (int i = 1; i < 8; i++) {
								blendDesc.RenderTarget[i].BlendEnable = blendDesc.RenderTarget[0].BlendEnable;
								blendDesc.RenderTarget[i].SrcBlend = blendDesc.RenderTarget[0].SrcBlend;
								blendDesc.RenderTarget[i].DestBlend = blendDesc.RenderTarget[0].DestBlend;
								blendDesc.RenderTarget[i].BlendOp = blendDesc.RenderTarget[0].BlendOp;
								blendDesc.RenderTarget[i].SrcBlendAlpha = blendDesc.RenderTarget[0].SrcBlendAlpha;
								blendDesc.RenderTarget[i].DestBlendAlpha = blendDesc.RenderTarget[0].DestBlendAlpha;
								blendDesc.RenderTarget[i].BlendOpAlpha = blendDesc.RenderTarget[0].BlendOpAlpha;
								blendDesc.RenderTarget[i].RenderTargetWriteMask = blendDesc.RenderTarget[0].RenderTargetWriteMask;
							}

							// Normals and motion vectors must use alpha blending
							for (int i = 1; i < 3; i++) {
								blendDesc.RenderTarget[i].BlendEnable = blendDesc.RenderTarget[0].BlendEnable;
								blendDesc.RenderTarget[i].SrcBlend = D3D11_BLEND_SRC_ALPHA;
								blendDesc.RenderTarget[i].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
								blendDesc.RenderTarget[i].BlendOp = D3D11_BLEND_OP_ADD;
								blendDesc.RenderTarget[i].SrcBlendAlpha = D3D11_BLEND_SRC_ALPHA;
								blendDesc.RenderTarget[i].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
								blendDesc.RenderTarget[i].BlendOpAlpha = D3D11_BLEND_OP_ADD;
								blendDesc.RenderTarget[i].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
							}

							DX::ThrowIfFailed(device->CreateBlendState(&blendDesc, &deferredBlendStates[a][b][c][d]));
						} else {
							deferredBlendStates[a][b][c][d] = nullptr;
						}
					}
				}
			}
		}
	});

	// Set modified blend states
	for (int a = 0; a < 7; a++) {
		for (int b = 0; b < 2; b++) {
			for (int c = 0; c < 13; c++) {
				for (int d = 0; d < 2; d++) {
					blendStates->a[a][b][c][d] = deferredBlendStates[a][b][c][d];
				}
			}
		}
	}

	globals::game::stateUpdateFlags->set(RE::BSGraphics::ShaderFlags::DIRTY_ALPHA_BLEND);
}

void Deferred::ResetBlendStates()
{
	auto blendStates = BlendStates::GetSingleton();

	// Restore modified blend states
	for (int a = 0; a < 7; a++) {
		for (int b = 0; b < 2; b++) {
			for (int c = 0; c < 13; c++) {
				for (int d = 0; d < 2; d++) {
					blendStates->a[a][b][c][d] = forwardBlendStates[a][b][c][d];
				}
			}
		}
	}

	globals::game::stateUpdateFlags->set(RE::BSGraphics::ShaderFlags::DIRTY_ALPHA_BLEND);
}

void Deferred::ClearShaderCache()
{
	mainCompositeCS.Reset();
	mainCompositeInteriorCS.Reset();
	copyShadowCS.Reset();
}

ID3D11ComputeShader* Deferred::GetComputeMainComposite()
{
	return GetComputeMainComposite(false);
}

ID3D11ComputeShader* Deferred::GetComputeMainCompositeInterior()
{
	return GetComputeMainComposite(true);
}

static std::vector<std::pair<const char*, const char*>> BuildCompositeDefines(bool interior, bool ssgiSpecular, bool aoOnly)
{
	std::vector<std::pair<const char*, const char*>> defines;
	if (interior)
		defines.push_back({ "INTERIOR", nullptr });
	if (globals::features::dynamicCubemaps.loaded)
		defines.push_back({ "DYNAMIC_CUBEMAPS", nullptr });
	if (!interior && globals::features::skylighting.loaded)
		defines.push_back({ "SKYLIGHTING", nullptr });
	if (globals::features::screenSpaceGI.loaded) {
		defines.push_back({ "SSGI", nullptr });
		if (aoOnly)
			defines.push_back({ "SSGI_AO_ONLY", nullptr });
		if (ssgiSpecular)
			defines.push_back({ "SSGI_SPECULAR", nullptr });
	}
	if (globals::features::ibl.loaded)
		defines.push_back({ "IBL", nullptr });
	if (REL::Module::IsVR())
		defines.push_back({ "FRAMEBUFFER", nullptr });
	if (globals::features::terrainBlending.loaded)
		defines.push_back({ "TERRAIN_BLENDING", nullptr });
	return defines;
}

static void PrecacheCompositeShaders()
{
	if (!globals::features::screenSpaceGI.loaded || !globals::shaderCache->IsDiskCacheActive() || !globals::shaderCache->IsSkipUnchangedShaders())
		return;
	for (bool interior : { false, true })
		for (bool aoOnly : { false, true })
			if (!Util::PrecacheShader(L"Data\\Shaders\\DeferredCompositeCS.hlsl", BuildCompositeDefines(interior, false, aoOnly), "cs_5_0"))
				logger::warn("Deferred startup cache unavailable for interior={}, AO-only={}; runtime requests will retry", interior, aoOnly);
}

ID3D11ComputeShader* Deferred::GetComputeMainComposite(bool interior)
{
	const auto& ssgi = globals::features::screenSpaceGI;
	const bool ssgiSpecular = ssgi.loaded && ssgi.settings.Enabled && ssgi.IsSpecularGIActive();
	if (ssgiSpecular != mainCompositeSsgiSpecular) {
		mainCompositeSsgiSpecular = ssgiSpecular;
		mainCompositeCS.Reset();
		mainCompositeInteriorCS.Reset();
	}
	auto& general = interior ? mainCompositeInteriorCS : mainCompositeCS;
	if (!general && !general.HasFailed()) {
		general.Get(L"Data\\Shaders\\DeferredCompositeCS.hlsl", BuildCompositeDefines(interior, ssgiSpecular, !ssgi.HasGIResources()), "cs_5_0", "main",
			interior ? "Deferred::MainCompositeInteriorCS" : "Deferred::MainCompositeCS");
	}
	return general.get();
}

void Deferred::Hooks::Main_RenderShadowMaps::thunk()
{
	func();
	globals::deferred->EarlyPrepasses();
};

void Deferred::Hooks::Main_RenderWorld::thunk(bool a1)
{
	CS_GPU_PASS("SharedScene::World");
	globals::features::screenSpaceGI.SyncVanillaSSAO();
	auto* const state = globals::state;
	state->permutationData.ExtraShaderDescriptor |= static_cast<uint32_t>(State::ExtraShaderDescriptors::InWorld);
	state->inWorld = true;
	state->lastWorldRenderFrame = state->frameCount;
	auto& upscaling = globals::features::upscaling;
	const auto resolutionPlan = globals::game::isVR ?
	                                upscaling.BeginVRWorldResolutionObservation() :
	                                VRVendorRelatchPolicy::WorldResolutionPlanWitness{};
	func(a1);
	if (globals::game::isVR)
		upscaling.CompleteVRWorldResolutionObservation(resolutionPlan);
	state->lastCompletedWorldRenderFrame = state->frameCount;
	state->inWorld = false;
	state->permutationData.ExtraShaderDescriptor &= ~static_cast<uint32_t>(State::ExtraShaderDescriptors::InWorld);
};

void Deferred::Hooks::Main_RenderWorld_Start::thunk(RE::BSBatchRenderer* This, uint32_t StartRange, uint32_t EndRanges, uint32_t RenderFlags, int GeometryGroup)
{
	// Cubemap faces share these engine batches but do not own main-scene depth or deferred targets.
	if (globals::state->permutationData.ExtraShaderDescriptor & static_cast<uint32_t>(State::ExtraShaderDescriptors::IsReflections)) {
		func(This, StartRange, EndRanges, RenderFlags, GeometryGroup);
		return;
	}

	// Each opaque pass invalidates the prior copy, even with deferred rendering disabled.
	globals::deferred->finalSceneDepthFrame.reset();
	if (globals::shaderCache->IsEnabled() && globals::state->inWorld) {
		// Here is where the first opaque objects start rendering
		globals::deferred->StartDeferred();
	}

	if (CSX::ProfilerRecording::WorldDetail::IsActiveOnOwnerThread() && globals::state->inWorld) {
		RecordEngineInitialBatches(This, StartRange, EndRanges, RenderFlags, GeometryGroup);
	} else {
		func(This, StartRange, EndRanges, RenderFlags, GeometryGroup);
	}
};

void Deferred::Hooks::Main_RenderWorld_BlendedDecals::thunk(RE::BSShaderAccumulator* This, uint32_t RenderFlags)
{
	if (globals::state->permutationData.ExtraShaderDescriptor & static_cast<uint32_t>(State::ExtraShaderDescriptors::IsReflections)) {
		func(This, RenderFlags);
		return;
	}

	auto deferred = globals::deferred;
	auto renderer = globals::game::renderer;

	if (globals::shaderCache->IsEnabled() && globals::state->inWorld) {
		auto& terrainBlending = globals::features::terrainBlending;

		// Defer terrain rendering until after everything else
		if (terrainBlending.loaded && terrainBlending.settings.Enabled) {
			terrainBlending.RenderTerrainBlendingPasses();
		}

		auto& fur = globals::features::furShells;
		if (fur.loaded && fur.settings.Enabled)
			fur.OnBeforeBlendedDecals();

		const auto& upscaling = globals::features::upscaling;
		if (deferred && deferred->deferredPass && deferred->IsCharacterCategoryEnabled() && !deferred->IsCharacterCategoryCaptureReady())
			NeuralRendering::CharacterRendering::Instance().Invalidate();
		if (deferred && deferred->deferredPass && deferred->IsCharacterCategoryCaptureReady() &&
			upscaling.IsCharacterNeuralRenderingRouteRequested() && renderer &&
			globals::d3d::device && globals::d3d::context) {
			std::uint32_t inputWidthPerEye = 0;
			std::uint32_t inputHeight = 0;
			std::uint32_t outputWidthPerEye = 0;
			std::uint32_t outputHeight = 0;
			if (upscaling.GetRuntimeFoveatedRegionDimensions(
					inputWidthPerEye, inputHeight,
					outputWidthPerEye, outputHeight)) {
				auto& categorySource =
					renderer->GetRuntimeData().renderTargets[MASKS2];
				auto& depthSource = renderer->GetDepthStencilData()
				                        .depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
				const auto characterSettings = upscaling.GetCharacterNeuralRenderingSettings();
				(void)NeuralRendering::CharacterRendering::Instance()
					.CaptureAuthoredCategories(
						globals::d3d::device,
						globals::d3d::context,
						REX::W32::AsReal(categorySource.texture),
						REX::W32::AsReal(depthSource.depthSRV),
						inputWidthPerEye,
						inputHeight,
						globals::state->frameCount,
						upscaling.GetCharacterNeuralRenderingCategoryMask(),
						upscaling.jitter.x,
						upscaling.jitter.y,
#ifdef DEVBENCH_BRIDGE_ENABLED
						characterSettings.experimentalGpuMaskSupport,
#else
						false,
#endif
						characterSettings.packedCrops &&
							upscaling.GetNeuralRenderingMode() != NeuralRendering::RenderingMode::Foveated &&
							!NeuralRendering::UsesSceneCharacterStrengths(characterSettings) &&
							NeuralRendering::UsesAuthoredMask(characterSettings.maskTestMode) &&
							characterSettings.cropMode == static_cast<std::uint32_t>(NeuralRendering::CharacterCropMode::Cropped));
			}
		}
	}

	// Deferred blended decals

	if (CSX::ProfilerRecording::WorldDetail::IsActiveOnOwnerThread() && globals::state->inWorld &&
		CSX::ProfilerRecording::WorldDetail::Admit(globals::state->frameCount)) {
		CS_GPU_PASS("WorldDetail::BlendedDecals");
		func(This, RenderFlags);
	} else {
		func(This, RenderFlags);
	}

#ifdef DEVBENCH_BRIDGE_ENABLED
	const bool hadDeferredPass = deferred->deferredPass;
#endif
	deferred->EndDeferred();

	// Water still needs completed opaque depth when no deferred pass produced it.
	if (!deferred->IsSceneDepthFinal()) {
		const bool copiedDepth = deferred->CopySceneDepth();
#ifdef DEVBENCH_BRIDGE_ENABLED
		const auto reason = !globals::state->inWorld           ? SceneDepthCopyReason::OutsideWorld :
		                    hadDeferredPass                    ? SceneDepthCopyReason::EarlyCopyUnavailable :
		                    !globals::shaderCache->IsEnabled() ? SceneDepthCopyReason::MasterDisabled :
		                                                         SceneDepthCopyReason::NoDeferredPass;
		RecordSceneDepthCopy(reason, copiedDepth);
#else
		(void)copiedDepth;
#endif
	}
	globals::features::waterHorizon.PrepareDraw(This);
};

void Deferred::Hooks::BSCubeMapCamera_RenderCubemap::thunk(RE::NiAVObject* camera, int a2, bool a3, bool a4, bool a5)
{
	auto deferred = globals::deferred;
	auto state = globals::state;

	deferred->ReflectionsPrepasses();
	const auto reflectionBit = static_cast<uint32_t>(State::ExtraShaderDescriptors::IsReflections);
	const auto previousReflectionBit = state->permutationData.ExtraShaderDescriptor & reflectionBit;
	state->permutationData.ExtraShaderDescriptor |= static_cast<uint32_t>(State::ExtraShaderDescriptors::IsReflections);
	const SKSE::stl::scope_exit restoreReflection([&]() noexcept {
		state->permutationData.ExtraShaderDescriptor = (state->permutationData.ExtraShaderDescriptor & ~reflectionBit) | previousReflectionBit;
	});
	if (CSX::ProfilerRecording::WorldDetail::IsActiveOnOwnerThread()) {
		RecordEngineCubemap(camera, a2, a3, a4, a5, _ReturnAddress());
	} else {
		func(camera, a2, a3, a4, a5);
	}
}

void Deferred::Hooks::Main_RenderFirstPersonView::thunk(bool a1, bool a2)
{
	auto* const state = globals::state;
	state->permutationData.ExtraShaderDescriptor |= static_cast<uint32_t>(State::ExtraShaderDescriptors::InWorld);
	func(a1, a2);
	state->permutationData.ExtraShaderDescriptor &= ~static_cast<uint32_t>(State::ExtraShaderDescriptors::InWorld);
}

void Deferred::Hooks::Renderer_ResetState::thunk(void* This)
{
	func(This);

	auto* const state = globals::state;
	auto* const context = globals::d3d::context;

	ID3D11Buffer* buffers[3] = { state->permutationCB->CB(), state->sharedDataCB->CB(), state->featureDataCB->CB() };
	context->PSSetConstantBuffers(4, 3, buffers);
	Util::BindSharedDataConstantBuffersForCS(context);
}
