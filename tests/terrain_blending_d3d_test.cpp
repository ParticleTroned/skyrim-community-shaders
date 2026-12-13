#include "Features/TerrainTessellation/TerrainTessellationDrawState.h"
#include "d3d11_shader_test.h"

#include <d3dcompiler.h>
#include <winrt/base.h>

#include <array>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string_view>

using std::uint32_t;
namespace RE
{
	namespace BSGraphics
	{
		enum class ShaderFlags
		{
			DIRTY_RENDERTARGET
		};
		struct VertexShader
		{
			ID3D11VertexShader* shader = nullptr;
		};
	}
	enum class RENDER_TARGETS_DEPTHSTENCIL
	{
		kMAIN
	};
}
namespace REX::W32
{
	template <class T>
	T* AsReal(T* value)
	{
		return value;
	}
}
namespace globals
{
	struct State
	{
		struct Selection
		{
			RE::BSGraphics::VertexShader* vertex = nullptr;
		} techniqueShaderSelection;
	} stateValue;
	auto* state = &stateValue;
}
namespace globals::game
{
	struct Depth
	{
		ID3D11DepthStencilView* views[1]{};
	};
	struct Renderer
	{
		struct Depths
		{
			struct Targets
			{
				Depth main;
				Depth& operator[](RE::RENDER_TARGETS_DEPTHSTENCIL) { return main; }
			} depthStencils;
		} depths;
		Depths& GetDepthStencilData() { return depths; }
	} rendererValue;
	auto* renderer = &rendererValue;
	struct ShadowState
	{
		RE::BSGraphics::VertexShader* currentVertexShader = nullptr;
	} shadowStateValue;
	auto* shadowState = &shadowStateValue;
	auto** currentVertexShader = &shadowStateValue.currentVertexShader;
	struct UpdateFlags
	{
		bool dirtyRenderTarget = false;
		void set(RE::BSGraphics::ShaderFlags) { dirtyRenderTarget = true; }
	} updateFlags;
	auto* stateUpdateFlags = &updateFlags;
}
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
		bool loaded = true, renderDepth = true, renderTerrainDepth = true, renderAltTerrain = false;
		struct Settings
		{
			bool Enabled = true;
		} settings;
		globals::game::Depth terrainDepth;
		ID3D11VertexShader* testOffsetShader = nullptr;
		ID3D11VertexShader* GetTerrainOffsetVertexShader() { return testOffsetShader; }
		void TerrainShaderHacks();
		void ResetTerrainDepth();
		TerrainDepthBinding GetTerrainDepthBinding() const noexcept;
		std::unique_ptr<ConstantBuffer> depthBlendCB;
		void SetupResources();
		void Upload(uint32_t blendWidth, uint32_t blendHeight)
		{
#include "terrain_blending_upload.h"
		}
	};
#include "terrain_blending_reset.h"
#define GET_INSTANCE_MEMBER(member, object) auto member = (object)->member;
#include "terrain_blending_depth_binding.h"
#undef GET_INSTANCE_MEMBER
#define CS_GPU_PASS(name)
#include "terrain_blending_depth_restore.h"
#undef CS_GPU_PASS

	void TerrainDepthBindings()
	{
		Device device;
		globals::d3d::context = device.context.get();
		const auto makeVertex = [&](unsigned value) {
			const auto source = "float4 main(uint id : SV_VertexID) : SV_Position { return float4(id," + std::to_string(value) + ",0,1); }";
			Microsoft::WRL::ComPtr<ID3DBlob> code;
			Check(D3DCompile(source.data(), source.size(), nullptr, nullptr, nullptr, "main", "vs_5_0", 0, 0, &code, nullptr));
			winrt::com_ptr<ID3D11VertexShader> result;
			Check(device.device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, result.put()));
			Util::SetResourceName(result.get(), "TerrainBlendingTest::Vertex");
			return result;
		};
		auto native = makeVertex(0), selected = makeVertex(1), offset = makeVertex(2), foreign = makeVertex(3);
		RE::BSGraphics::VertexShader nativeStage{ native.get() }, selectedStage{ selected.get() }, otherStage{ foreign.get() };
		globals::game::shadowState->currentVertexShader = &nativeStage;
		globals::state->techniqueShaderSelection.vertex = &selectedStage;
		TerrainBlending terrain;
		terrain.testOffsetShader = offset.get();
		winrt::com_ptr<ID3D11DeviceContext1> context;
		Check(device.context->QueryInterface(__uuidof(ID3D11DeviceContext1), context.put_void()));
		D3D11_BUFFER_DESC desc{};
		desc.ByteWidth = 12;
		desc.BindFlags = D3D11_BIND_INDEX_BUFFER;
		winrt::com_ptr<ID3D11Buffer> indices;
		Check(device.device->CreateBuffer(&desc, nullptr, indices.put()));
		Util::SetResourceName(indices.get(), "TerrainBlendingTest::Indices");
		context->IASetIndexBuffer(indices.get(), DXGI_FORMAT_R16_UINT, 0);
		context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		const auto verifyRestored = [&](ID3D11VertexShader* expected) {
			globals::game::updateFlags.dirtyRenderTarget = false;
			terrain.ResetTerrainDepth();
			terrain.renderTerrainDepth = false;
			terrain.TerrainShaderHacks();
			Require(globals::game::updateFlags.dirtyRenderTarget, "Leaving blended terrain did not restore the render target");
			Require(!terrain.GetTerrainDepthBinding().shader, "Leaving blended terrain retained an offset binding");
			TerrainTessellationD3D::DrawState state(context.get());
			Require(!state.NativeFailureReason(expected, indices.get()), "Leaving the blend range replaced the selected terrain vertex shader");
			Require(*globals::game::currentVertexShader == &nativeStage, "Restoration changed native constant bookkeeping");
			terrain.renderTerrainDepth = true;
		};
		// Adjacent terrain can share one technique while crossing the independent blend distance.
		for (unsigned transition = 0; transition < 100; ++transition) {
			context->VSSetShader(selected.get(), nullptr, 0);
			terrain.renderAltTerrain = false;
			terrain.TerrainShaderHacks();
			terrain.TerrainShaderHacks();
			verifyRestored(selected.get());
		}
		terrain.renderAltTerrain = false;
		terrain.TerrainShaderHacks();
		verifyRestored(selected.get());
		terrain.TerrainShaderHacks();
		globals::state->techniqueShaderSelection.vertex = &otherStage;
		verifyRestored(foreign.get());
		globals::state->techniqueShaderSelection.vertex = nullptr;
		verifyRestored(native.get());
		globals::state->techniqueShaderSelection.vertex = &nativeStage;
		verifyRestored(native.get());
		globals::state->techniqueShaderSelection.vertex = &selectedStage;
		terrain.renderAltTerrain = false;
		for (unsigned draw = 0; draw < 4; ++draw) {
			context->VSSetShader(selected.get(), nullptr, 0);
			terrain.TerrainShaderHacks();
			const auto binding = terrain.GetTerrainDepthBinding();
			Require(binding.shader == (draw % 2 ? offset.get() : native.get()) && binding.offsetDepth == bool(draw % 2),
				"Terrain depth pair lost its original or offset shader identity");
			{
				TerrainTessellationD3D::DrawState state(context.get());
				Require(state.NativeFailureReason(selected.get(), indices.get()) != nullptr,
					"Fixture did not reproduce the selected-versus-bound vertex mismatch");
				Require(!state.NativeFailureReason(binding.shader, indices.get()), "Owned terrain depth shader was rejected");
			}
			context->VSSetShader(foreign.get(), nullptr, 0);
			TerrainTessellationD3D::DrawState state(context.get());
			Require(state.NativeFailureReason(binding.shader, indices.get()) != nullptr, "Unrelated shader replacement bypassed validation");
		}
		globals::state->techniqueShaderSelection.vertex = &otherStage;
		Require(!terrain.GetTerrainDepthBinding().shader, "Stale technique retained a depth override");
		globals::state->techniqueShaderSelection.vertex = &selectedStage;
		terrain.renderAltTerrain = true;
		terrain.testOffsetShader = nullptr;
		terrain.TerrainShaderHacks();
		Require(terrain.GetTerrainDepthBinding().shader == native.get() && !terrain.GetTerrainDepthBinding().offsetDepth,
			"Missing offset shader did not retain the unoffset native fallback");
		terrain.settings.Enabled = false;
		Require(!terrain.GetTerrainDepthBinding().shader, "Disabled blending retained a depth override");
		terrain.settings.Enabled = true;
		terrain.renderDepth = false;
		Require(!terrain.GetTerrainDepthBinding().shader, "Depth override escaped the prepass");
		terrain.renderDepth = true;
		terrain.renderTerrainDepth = false;
		terrain.TerrainShaderHacks();
		Require(!terrain.GetTerrainDepthBinding().shader, "Non-terrain draw retained a depth override");
		globals::state->techniqueShaderSelection.vertex = nullptr;
		globals::game::shadowState->currentVertexShader = nullptr;
		terrain.ResetTerrainDepth();
		{
			TerrainTessellationD3D::DrawState state(context.get());
			Require(!state.NativeFailureReason(nullptr, indices.get()), "Missing vertex stages retained an old terrain shader");
		}
		globals::d3d::context = nullptr;
	}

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
		TerrainDepthBindings();
		std::cout << "Terrain blending D3D11 WARP state and buffer checks passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
