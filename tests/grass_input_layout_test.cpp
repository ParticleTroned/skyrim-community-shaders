#define NOMINMAX
#include "Features/GrassOptimizations/GrassDrawState.h"
#include "ShaderPackageIncludes.h"
#include "d3d11_shader_test.h"

#include <algorithm>
#include <array>
#include <iostream>
#include <map>
#include <span>

namespace
{
	using D3D11ShaderTest::Check;
	using Microsoft::WRL::ComPtr;

	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}

	ComPtr<ID3DBlob> Compile(bool grass, bool vr)
	{
		auto includes = PackageIncludes::AllFeatures(std::filesystem::current_path());
		std::string source = "#define VSHADER\n";
		if (vr)
			source += "#define VR\n";
		source += grass ?
		              "#define GRASS_LIGHTING\n#define GRASS_OPTIMIZATIONS\n#define PBR_GRASS\n#include \"RunGrass.hlsl\"\n" :
		              "#define TEXTURE\n#define TEXCOORD\n#define NORMALS\n#define FALLOFF\n#define ADDBLEND\n#include \"Effect.hlsl\"\n";
		ComPtr<ID3DBlob> bytecode, errors;
		const auto result = D3DCompile(source.data(), source.size(), "grass-input-layout-test", nullptr,
			&includes, "main", "vs_5_0", D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3,
			0, &bytecode, &errors);
		if (errors)
			std::cerr << static_cast<const char*>(errors->GetBufferPointer());
		Check(result);
		return bytecode;
	}

	void CheckDeferredLayout(ID3D11Device* device, bool vr, bool fail, bool nativeGrass)
	{
		const auto grass = Compile(true, vr);
		const auto effect = Compile(false, vr);
		constexpr std::array<D3D11_INPUT_ELEMENT_DESC, 3> crystal{ {
			{ "POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "TEXCOORD", 0, DXGI_FORMAT_R16G16_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0 },
			{ "NORMAL", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		} };
		std::array<D3D11_INPUT_ELEMENT_DESC, 8> instancedGrass{};
		std::copy(crystal.begin(), crystal.end(), instancedGrass.begin());
		instancedGrass[3] = { "COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 };
		for (UINT index = 0; index < 4; ++index)
			instancedGrass[4 + index] = { "TEXCOORD", 4 + index, DXGI_FORMAT_R32G32B32A32_FLOAT,
				1, index * 16, D3D11_INPUT_PER_INSTANCE_DATA, 1 };
		struct Flags
		{
			uint32_t bits = 0x400;
			uint32_t underlying() const { return bits; }
			void reset(uint32_t mask) { bits &= ~mask; }
			void set(uint32_t mask) { bits |= mask; }
		} flags;
		constexpr uint32_t layoutFlag = 0x400;
		// Model the native descriptor-keyed cache, including its cached failure.
		std::map<unsigned, ComPtr<ID3D11InputLayout>> layouts;
		unsigned creations = 0;
		unsigned mesh = 1;
		ID3DBlob* currentShader = grass.Get();
		const auto nativeCommit = [&] {
			if (flags.bits & layoutFlag) {
				if (!layouts.contains(mesh)) {
					++creations;
					auto& layout = layouts[mesh];
					const std::span<const D3D11_INPUT_ELEMENT_DESC> elements = mesh == 1 ?
					                                                               std::span<const D3D11_INPUT_ELEMENT_DESC>(crystal) :
					                                                               instancedGrass;
					const auto result = device->CreateInputLayout(elements.data(), UINT(elements.size()),
						currentShader->GetBufferPointer(), currentShader->GetBufferSize(), &layout);
					if (SUCCEEDED(result))
						Util::SetResourceName(layout.Get(), "GrassInputLayoutTest::Mesh%u", mesh);
					else
						Require(result == E_INVALIDARG, "Unexpected layout creation failure");
				}
				flags.reset(layoutFlag);
			}
			if (fail)
				throw std::runtime_error("Injected state commit failure");
		};
		if (!fail) {
			nativeCommit();
			Require(creations == 1 && !layouts.at(1), "Control did not reproduce invalid grass/crystal layout");
			currentShader = effect.Get();
			flags.set(layoutFlag);
			nativeCommit();
			Require(creations == 1 && !layouts.at(1), "Control did not retain the cached failure");
			layouts.clear();
			creations = 0;
		}
		currentShader = grass.Get();
		flags.set(layoutFlag);
		GrassDrawState::Cache cache;
		GrassDrawState::Identity identity{ device, grass.Get(), nullptr, 1 };
		uint32_t resources = 0;
		bool caught = false;
		try {
			for (unsigned repeat = 0; repeat < 3; ++repeat) {
				const GrassDrawState::DeferredInputLayout deferLayout(&flags, layoutFlag);
				GrassDrawState::Commit(cache, identity, flags, 0x100u, resources, 0, 0.f,
					nativeCommit, [](uint32_t, uint32_t) {});
			}
		} catch (const std::runtime_error&) {
			caught = true;
		}
		Require(caught == fail && layouts.empty() && creations == 0 && flags.bits == layoutFlag,
			"Grass preparation created a layout or consumed the pending mesh update");
		fail = false;
		mesh = nativeGrass ? 2 : 1;
		currentShader = nativeGrass ? grass.Get() : effect.Get();
		nativeCommit();
		Require(creations == 1 && layouts.at(mesh) && flags.bits == 0,
			"Following native grass/effect draw did not create its valid input layout");
	}
}

int main()
{
	try {
		ComPtr<ID3D11Device> device;
		ComPtr<ID3D11DeviceContext> context;
		Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
			D3D11_SDK_VERSION, &device, nullptr, &context));
		for (bool vr : { false, true })
			for (bool fail : { false, true })
				for (bool nativeGrass : { false, true })
					CheckDeferredLayout(device.Get(), vr, fail, nativeGrass);
		std::cout << "Grass input layout: flat/VR cache poisoning control, grass/effect fallback and recovery passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
