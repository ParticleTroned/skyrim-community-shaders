#include "d3d11_pipeline_snapshot.h"
#include "d3d11_shader_test.h"

#include <d3d11sdklayers.h>
#include <d3dcompiler.h>
#include <winrt/base.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <vector>

using D3D11ShaderTest::Check;
using D3D11ShaderTest::PipelineSnapshot;

namespace
{
	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}

#include "vr_menu_bridge_scope_exit.h"

	namespace globals
	{
		struct State
		{
			uint32_t frameCount = 0;
		} testState;
		State* state = &testState;
	}

	struct Target
	{
		winrt::com_ptr<ID3D11Texture2D> texture;
		winrt::com_ptr<ID3D11RenderTargetView> rtv;
	};

	// Only engine ownership and allocation are substituted; replay executes production code.
	struct Upscaling
	{
		Target* vrMenuFinalCompositeLayer = nullptr;
		winrt::com_ptr<ID3D11BlendState> vrMenuLayerCaptureBlendState;
		winrt::com_ptr<ID3D11DepthStencilState> vrMenuCaptureDepthDisabledState;
		uint32_t vrMenuFinalCompositeLayerClearedFrame = UINT32_MAX;
		uint32_t vrMenuFinalCompositeLayerDrawCount = 0;
		bool vrMenuParallelBridgeDrawInProgress = false;
		bool failAllocation = false;
		bool EnsureVRMenuFinalCompositeLayer(uint32_t width, uint32_t height, DXGI_FORMAT format)
		{
			return !failAllocation && vrMenuFinalCompositeLayer && width == 16 && height == 16 && format == DXGI_FORMAT_R8G8B8A8_UNORM;
		}
		void ExtendVRMenuBridgeTraceTail(uint32_t) {}
		static constexpr uint32_t kVRObservedMenuPresentationTailFrames = 2;
		bool DrawVRMenuBridgeIntoFinalCompositeLayer(ID3D11DeviceContext*, DXGI_FORMAT,
			UINT, UINT, UINT, INT, UINT, uint32_t, uint32_t, uint32_t, uint32_t);
		bool Capture(ID3D11DeviceContext* a_context)
		{
			const auto decide = [](const char*, bool result) { return result; };
			const struct
			{
				DXGI_FORMAT format;
				UINT width, height;
			} destination{ DXGI_FORMAT_R8G8B8A8_UNORM, 8, 8 };
			constexpr UINT a_indexCount = 3, a_instanceCount = 1, a_startIndexLocation = 0, a_startInstanceLocation = 0;
			constexpr INT a_baseVertexLocation = 0;
			constexpr UINT finalWidth = 16, finalHeight = 16;
#include "vr_menu_bridge_sampling_under_test.h"
			return true;
		}
	};

#include "vr_menu_bridge_draw_under_test.h"

	struct Fixture
	{
		winrt::com_ptr<ID3D11Device> device;
		winrt::com_ptr<ID3D11DeviceContext> context;
		winrt::com_ptr<ID3D11InfoQueue> messages;
		winrt::com_ptr<ID3D11Texture2D> source, staging;
		winrt::com_ptr<ID3D11ShaderResourceView> sourceView;
		winrt::com_ptr<ID3D11VertexShader> vertex;
		winrt::com_ptr<ID3D11PixelShader> pixel;
		winrt::com_ptr<ID3D11SamplerState> sampler;
		winrt::com_ptr<ID3D11DepthStencilState> nativeDepth;
		winrt::com_ptr<ID3D11BlendState> nativeBlend;
		winrt::com_ptr<ID3D11RasterizerState> raster;
		winrt::com_ptr<ID3D11Buffer> indices;
		Target native, reference, layer;
		Upscaling bridge;
		static constexpr float transparent[4]{};
		static constexpr float poison[4]{ 1, 0, 1, 1 };
		static constexpr float blendFactors[4]{ .2f, .3f, .4f, .5f };

		Target CreateTarget(const char* name)
		{
			D3D11_TEXTURE2D_DESC desc{};
			desc.Width = desc.Height = 16;
			desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
			desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
			desc.BindFlags = D3D11_BIND_RENDER_TARGET;
			Target result;
			Check(device->CreateTexture2D(&desc, nullptr, result.texture.put()));
			Check(device->CreateRenderTargetView(result.texture.get(), nullptr, result.rtv.put()));
			Util::SetResourceName(result.texture.get(), "MenuBridgeTest::%s", name);
			Util::SetResourceName(result.rtv.get(), "MenuBridgeTest::%s RTV", name);
			return result;
		}

		void CreateShaders()
		{
			const char* shader = R"(
struct Vertex { float4 position : SV_Position; float2 uv : TEXCOORD0; };
Vertex vs(uint id : SV_VertexID) {
    Vertex o;
    o.uv = float2((id << 1) & 2, id & 2);
    o.position = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
Texture2D<float4> menu : register(t0);
SamplerState nativeSampler : register(s0);
float4 ps(Vertex i) : SV_Target { return menu.Sample(nativeSampler, i.uv); }
)";
			const auto compile = [&](const char* entry, const char* profile) {
				winrt::com_ptr<ID3DBlob> code, errors;
				const auto result = D3DCompile(shader, std::strlen(shader), nullptr, nullptr, nullptr, entry, profile,
					D3DCOMPILE_ENABLE_STRICTNESS, 0, code.put(), errors.put());
				if (FAILED(result) && errors)
					throw std::runtime_error(static_cast<const char*>(errors->GetBufferPointer()));
				Check(result);
				return code;
			};
			auto code = compile("vs", "vs_5_0");
			Check(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, vertex.put()));
			code = compile("ps", "ps_5_0");
			Check(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, pixel.put()));
			Util::SetResourceName(vertex.get(), "MenuBridgeTest::VS");
			Util::SetResourceName(pixel.get(), "MenuBridgeTest::PS");
			context->VSSetShader(vertex.get(), nullptr, 0);
			context->PSSetShader(pixel.get(), nullptr, 0);
		}

		Fixture()
		{
			auto result = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_DEBUG,
				nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put());
			if (result == DXGI_ERROR_SDK_COMPONENT_MISSING) {
				std::cout << "D3D11 debug layer unavailable; WARP pixel and state checks remain enabled\n";
				result = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
					nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put());
			}
			Check(result);
			messages = device.try_as<ID3D11InfoQueue>();
			D3D11_TEXTURE2D_DESC desc{};
			desc.Width = desc.Height = 64;
			desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
			desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
			desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			std::array<uint32_t, 64 * 64> strokes{};
			for (UINT y = 0; y < 64; ++y)
				for (UINT x = 0; x < 64; ++x)
					strokes[y * 64 + x] = ((x % 13 < 3 && y > 5 && y < 57) || (y % 17 < 2 && x > 9 && x < 50)) ? 0x80FFFFFFu : 0;
			const D3D11_SUBRESOURCE_DATA data{ strokes.data(), 64 * 4, 0 };
			Check(device->CreateTexture2D(&desc, &data, source.put()));
			Check(device->CreateShaderResourceView(source.get(), nullptr, sourceView.put()));
			Util::SetResourceName(source.get(), "MenuBridgeTest::Source");
			Util::SetResourceName(sourceView.get(), "MenuBridgeTest::Source SRV");
			native = CreateTarget("Native");
			reference = CreateTarget("Reference");
			layer = CreateTarget("Layer");
			bridge.vrMenuFinalCompositeLayer = &layer;
			desc.Width = desc.Height = 16;
			desc.BindFlags = 0;
			desc.Usage = D3D11_USAGE_STAGING;
			desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			Check(device->CreateTexture2D(&desc, nullptr, staging.put()));
			Util::SetResourceName(staging.get(), "MenuBridgeTest::Readback");
			CreateShaders();
			D3D11_DEPTH_STENCIL_DESC depthDesc{};
			Check(device->CreateDepthStencilState(&depthDesc, bridge.vrMenuCaptureDepthDisabledState.put()));
			Util::SetResourceName(bridge.vrMenuCaptureDepthDisabledState.get(), "MenuBridgeTest::CaptureDepth");
			depthDesc.DepthEnable = true;
			depthDesc.DepthFunc = D3D11_COMPARISON_LESS;
			Check(device->CreateDepthStencilState(&depthDesc, nativeDepth.put()));
			Util::SetResourceName(nativeDepth.get(), "MenuBridgeTest::NativeDepth");
			D3D11_BLEND_DESC blend{};
			blend.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
			Check(device->CreateBlendState(&blend, nativeBlend.put()));
			Util::SetResourceName(nativeBlend.get(), "MenuBridgeTest::NativeBlend");
			auto& target = blend.RenderTarget[0];
			target.BlendEnable = true;
			target.SrcBlend = D3D11_BLEND_SRC_ALPHA;
			target.DestBlend = target.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
			target.SrcBlendAlpha = D3D11_BLEND_ONE;
			target.BlendOp = target.BlendOpAlpha = D3D11_BLEND_OP_ADD;
			Check(device->CreateBlendState(&blend, bridge.vrMenuLayerCaptureBlendState.put()));
			Util::SetResourceName(bridge.vrMenuLayerCaptureBlendState.get(), "MenuBridgeTest::CaptureBlend");
			D3D11_RASTERIZER_DESC rasterDesc{};
			rasterDesc.FillMode = D3D11_FILL_SOLID;
			rasterDesc.CullMode = D3D11_CULL_NONE;
			rasterDesc.ScissorEnable = true;
			Check(device->CreateRasterizerState(&rasterDesc, raster.put()));
			Util::SetResourceName(raster.get(), "MenuBridgeTest::Raster");
			context->RSSetState(raster.get());
			const UINT triangle[]{ 0, 1, 2 };
			D3D11_BUFFER_DESC buffer{};
			buffer.ByteWidth = sizeof(triangle);
			buffer.BindFlags = D3D11_BIND_INDEX_BUFFER;
			const D3D11_SUBRESOURCE_DATA indexData{ triangle, 0, 0 };
			Check(device->CreateBuffer(&buffer, &indexData, indices.put()));
			Util::SetResourceName(indices.get(), "MenuBridgeTest::Indices");
			context->IASetIndexBuffer(indices.get(), DXGI_FORMAT_R32_UINT, 0);
			context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
			auto* srv = sourceView.get();
			context->PSSetShaderResources(0, 1, &srv);
		}

		std::array<uint32_t, 256> Read(const Target& target)
		{
			context->CopyResource(staging.get(), target.texture.get());
			D3D11_MAPPED_SUBRESOURCE mapped{};
			Check(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped));
			std::array<uint32_t, 256> pixels{};
			for (UINT y = 0; y < 16; ++y)
				std::memcpy(pixels.data() + y * 16, static_cast<const char*>(mapped.pData) + y * mapped.RowPitch, 16 * 4);
			context->Unmap(staging.get(), 0);
			return pixels;
		}

		void BindNative(const D3D11_RECT& scissor)
		{
			auto* rtv = native.rtv.get();
			context->OMSetRenderTargets(1, &rtv, nullptr);
			context->OMSetBlendState(nativeBlend.get(), blendFactors, 0xFFFFFFFF);
			context->OMSetDepthStencilState(nativeDepth.get(), 7);
			const D3D11_VIEWPORT viewport{ 1, 1, 6, 6, .1f, .9f };
			context->RSSetViewports(1, &viewport);
			context->RSSetScissorRects(1, &scissor);
		}

		auto Reference(const D3D11_RECT& scissor, bool clear = true)
		{
			if (clear)
				context->ClearRenderTargetView(reference.rtv.get(), transparent);
			auto* rtv = reference.rtv.get();
			context->OMSetRenderTargets(1, &rtv, nullptr);
			context->OMSetBlendState(bridge.vrMenuLayerCaptureBlendState.get(), blendFactors, 0xFFFFFFFF);
			context->OMSetDepthStencilState(bridge.vrMenuCaptureDepthDisabledState.get(), 0);
			const D3D11_VIEWPORT viewport{ 2, 2, 12, 12, .1f, .9f };
			const D3D11_RECT finalScissor{ scissor.left * 2, scissor.top * 2, scissor.right * 2, scissor.bottom * 2 };
			context->RSSetViewports(1, &viewport);
			context->RSSetScissorRects(1, &finalScissor);
			context->DrawIndexedInstanced(3, 1, 0, 0, 0);
			BindNative(scissor);
			return Read(reference);
		}

		void Capture(bool expected = true)
		{
			const auto state = PipelineSnapshot(context.get()).bytes;
			const auto nativeBefore = Read(native);
			Require(bridge.Capture(context.get()) == expected, "unexpected replay result");
			Require(PipelineSnapshot(context.get()).bytes == state, "replay changed caller pipeline state");
			Require(Read(native) == nativeBefore, "replay wrote into the native target");
			Require(!bridge.vrMenuParallelBridgeDrawInProgress, "replay left recursion guard set");
		}

		void RunSampling(D3D11_FILTER filter, float minLOD)
		{
			D3D11_SAMPLER_DESC desc{};
			desc.Filter = filter;
			desc.AddressU = desc.AddressV = desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
			desc.MinLOD = minLOD;
			desc.MaxLOD = D3D11_FLOAT32_MAX;
			desc.MaxAnisotropy = 1;
			desc.ComparisonFunc = D3D11_COMPARISON_ALWAYS;
			sampler = nullptr;
			Check(device->CreateSamplerState(&desc, sampler.put()));
			Util::SetResourceName(sampler.get(), "MenuBridgeTest::NativeSampler");
			auto* bound = sampler.get();
			context->PSSetSamplers(0, 1, &bound);
			context->ClearRenderTargetView(native.rtv.get(), poison);
			const D3D11_RECT left{ 1, 1, 4, 7 }, right{ 4, 1, 7, 7 };
			const auto first = Reference(left);
			Require(std::any_of(first.begin(), first.end(), [](auto value) { return value != 0; }) &&
						std::any_of(first.begin(), first.end(), [](auto value) { return value == 0; }),
				"reference lacks text or transparent pixels");
			context->ClearRenderTargetView(layer.rtv.get(), poison);
			++globals::state->frameCount;
			Capture();
			Require(Read(layer) == first, "menu replay changed native text sampling or alpha");
			Require(bridge.vrMenuFinalCompositeLayerDrawCount == 1, "first draw was not counted");

			const auto accumulated = Reference(right, false);
			Require(accumulated != first, "second reference draw did not add text");
			Capture();
			Require(Read(layer) == accumulated && bridge.vrMenuFinalCompositeLayerDrawCount == 2, "same-frame replay lost earlier draws");

			const auto nextFrame = Reference(right);
			Require(nextFrame != accumulated, "frame-clear control is ineffective");
			++globals::state->frameCount;
			Capture();
			Require(Read(layer) == nextFrame && bridge.vrMenuFinalCompositeLayerDrawCount == 1, "new frame retained old menu pixels");

			bridge.failAllocation = true;
			Capture(false);
			Require(Read(layer) == nextFrame, "failed allocation modified the menu layer");
			bridge.failAllocation = false;
			context->RSSetViewports(0, nullptr);
			Capture(false);
			Require(Read(layer) == nextFrame && bridge.vrMenuFinalCompositeLayerDrawCount == 1, "rejected draw changed layer contents or count");
		}

		void Run()
		{
			for (const auto filter : { D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_FILTER_MIN_MAG_MIP_LINEAR })
				for (const float minLOD : { 0.0f, 2.0f })
					RunSampling(filter, minLOD);
			if (messages) {
				for (UINT64 i = 0; i < messages->GetNumStoredMessages(); ++i) {
					SIZE_T bytes = 0;
					Check(messages->GetMessage(i, nullptr, &bytes));
					std::vector<char> storage(bytes);
					auto* message = reinterpret_cast<D3D11_MESSAGE*>(storage.data());
					Check(messages->GetMessage(i, message, &bytes));
					Require(message->Severity > D3D11_MESSAGE_SEVERITY_WARNING, message->pDescription);
				}
			}
		}
	};
}

int main()
try {
	Fixture{}.Run();
	std::cout << "Native menu replay sampling, alpha, LOD, frame clearing and state restoration passed\n";
} catch (const std::exception& error) {
	std::cerr << error.what() << '\n';
	return 1;
}
