#include "d3d11_shader_test.h"

#include <winrt/base.h>

#include <array>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string_view>

using std::uint32_t;
namespace globals::d3d
{
	ID3D11Device* device = nullptr;
	ID3D11DeviceContext* context = nullptr;
}
namespace DX
{
	void ThrowIfFailed(HRESULT result) { D3D11ShaderTest::Check(result); }
}

#include "terrain_blending_buffer_naming.h"

#include "terrain_blending_buffer.h"

namespace
{
	using D3D11ShaderTest::Check;
	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}

#include "terrain_blending_depth_cache.h"
	struct Device
	{
		winrt::com_ptr<ID3D11Device> device;
		winrt::com_ptr<ID3D11DeviceContext> context;
		Device()
		{
			Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
				D3D11_SDK_VERSION, device.put(), nullptr, context.put()));
		}
	};

	winrt::com_ptr<ID3D11DepthStencilState> Source(Device& device, bool reversed, UINT8 mask)
	{
		D3D11_DEPTH_STENCIL_DESC desc{};
		desc.DepthEnable = TRUE;
		desc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
		desc.DepthFunc = reversed ? D3D11_COMPARISON_GREATER_EQUAL : D3D11_COMPARISON_LESS_EQUAL;
		desc.StencilEnable = TRUE;
		desc.StencilReadMask = mask;
		desc.StencilWriteMask = 0xA5;
		desc.FrontFace = { D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_REPLACE, D3D11_STENCIL_OP_INCR, D3D11_COMPARISON_EQUAL };
		desc.BackFace = { D3D11_STENCIL_OP_DECR, D3D11_STENCIL_OP_ZERO, D3D11_STENCIL_OP_INVERT, D3D11_COMPARISON_NOT_EQUAL };
		winrt::com_ptr<ID3D11DepthStencilState> source;
		Check(device.device->CreateDepthStencilState(&desc, source.put()));
		Util::SetResourceName(source.get(), "TerrainBlendingTest::Source");
		return source;
	}

	void DepthStates()
	{
		Device device;
		for (bool reversed : { false, true }) {
			auto source = Source(device, reversed, 0x7F);
			auto forced = GetEngineHookDepthState(device.device.get(), source.get());
			Require(!!forced, "state creation failed");
			Require(GetEngineHookDepthState(device.device.get(), source.get()) == forced, "cache hit changed state identity");
			D3D11_DEPTH_STENCIL_DESC original{}, actual{};
			source->GetDesc(&original);
			forced->GetDesc(&actual);
			Require(actual.DepthFunc == D3D11_COMPARISON_ALWAYS && actual.DepthEnable == original.DepthEnable &&
						actual.DepthWriteMask == original.DepthWriteMask && actual.StencilEnable == original.StencilEnable &&
						actual.StencilReadMask == original.StencilReadMask && actual.StencilWriteMask == original.StencilWriteMask &&
						std::memcmp(&actual.FrontFace, &original.FrontFace, sizeof(actual.FrontFace)) == 0 &&
						std::memcmp(&actual.BackFace, &original.BackFace, sizeof(actual.BackFace)) == 0,
				"override changed depth/stencil fields other than comparison");
			char name[64]{};
			UINT nameSize = sizeof(name);
			Check(forced->GetPrivateData(Util::WKPDID_D3DDebugObjectNameT, &nameSize, name));
			Require(std::string_view(name, nameSize) == "TerrainBlending::ShadowmaskDepthState", "state is not named");
			device.context->OMSetDepthStencilState(forced.get(), 93);

			for (UINT8 mask = 1; mask <= kDepthOverrideCacheCapacity + 1; ++mask) {
				auto distinct = Source(device, reversed, mask);
				Require(!!GetEngineHookDepthState(device.device.get(), distinct.get()), "cache overflow rejected a valid state");
			}
			ResetEngineHookDepthStateCache();
			forced = nullptr;
			winrt::com_ptr<ID3D11DepthStencilState> bound;
			UINT stencil = 0;
			device.context->OMGetDepthStencilState(bound.put(), &stencil);
			Require(bound && stencil == 93, "eviction/reset retired a bound state");
			bound->GetDesc(&actual);
			Require(actual.DepthFunc == D3D11_COMPARISON_ALWAYS, "bound state was corrupted");
			device.context->OMSetDepthStencilState(source.get(), 37);
			bound = nullptr;
			device.context->OMGetDepthStencilState(bound.put(), &stencil);
			Require(bound == source && stencil == 37, "original state could not be restored");
		}

		auto firstSource = Source(device, false, 0x7F);
		(void)GetEngineHookDepthState(device.device.get(), firstSource.get());
		Device replacement;
		auto nextSource = Source(replacement, true, 0x7F);
		auto next = GetEngineHookDepthState(replacement.device.get(), nextSource.get());
		winrt::com_ptr<ID3D11Device> owner;
		next->GetDevice(owner.put());
		Require(owner == replacement.device && depthOverrideCacheDevice == replacement.device, "cache reused an old-device state");
		ResetEngineHookDepthStateCache();
	}

#define STATIC_ASSERT_ALIGNAS_16(T) static_assert(sizeof(T) % 16 == 0)
	struct TerrainBlending
	{
#include "terrain_blending_payload.h"
#include "terrain_blending_storage.h"
	public:
		std::unique_ptr<ConstantBuffer> depthBlendCB;
		void SetupResources();
		void Upload(uint32_t blendWidth, uint32_t blendHeight)
		{
#include "terrain_blending_upload.h"
		}
	};
#include "terrain_blending_reset.h"

	void ConstantUploads()
	{
		Device device;
		globals::d3d::device = device.device.get();
		globals::d3d::context = device.context.get();
		TerrainBlending terrain;
		auto recreate = [&] {
			terrain.SetupResources();
			terrain.depthBlendCB = std::make_unique<ConstantBuffer>(ConstantBufferDesc<TerrainBlending::DepthBlendCB>(), "TerrainBlendingTest::Constants");
		};
		recreate();
		D3D11_BUFFER_DESC desc{};
		terrain.depthBlendCB->CB()->GetDesc(&desc);
		desc.Usage = D3D11_USAGE_STAGING;
		desc.BindFlags = 0;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		winrt::com_ptr<ID3D11Buffer> staging;
		Check(device.device->CreateBuffer(&desc, nullptr, staging.put()));
		Util::SetResourceName(staging.get(), "TerrainBlendingTest::Readback");
		auto verify = [&](uint32_t width, uint32_t height) {
			terrain.Upload(width, height);
			device.context->CopyResource(staging.get(), terrain.depthBlendCB->CB());
			D3D11_MAPPED_SUBRESOURCE mapped{};
			Check(device.context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped));
			TerrainBlending::DepthBlendCB expected{ width, height, {} };
			const bool matches = std::memcmp(mapped.pData, &expected, sizeof(expected)) == 0;
			device.context->Unmap(staging.get(), 0);
			Require(matches, "GPU buffer does not contain the current blend dimensions");
		};
		verify(2048, 1024);
		verify(2048, 1024);
		verify(2049, 1025);
		recreate();
		verify(2049, 1025);
		globals::d3d::context = nullptr;
		globals::d3d::device = nullptr;
	}
}

int main()
{
	try {
		DepthStates();
		ConstantUploads();
		std::cout << "Terrain blending D3D11 WARP state and buffer checks passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
