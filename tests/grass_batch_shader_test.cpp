#ifndef NOMINMAX
#	define NOMINMAX
#endif

#include "Features/GrassOptimizations/GrassCullView.h"
#include "Features/GrassOptimizations/GrassInstancePacking.h"
#include "Features/GrassOptimizations/GrassOcclusionPolicy.h"
#include "Features/GrassOptimizations/GrassPolicy.h"
#include "Utils/DepthPyramidPolicy.h"
#include "Utils/ShaderInclude.h"
#include "d3d11_shader_test.h"
#include <DirectXPackedVector.h>
#include <bit>
#include <cmath>

#include <algorithm>
#include <array>
#include <filesystem>
#include <iostream>
#include <limits>
#include <memory>
#include <sstream>
#include <string_view>

namespace
{
	using D3D11ShaderTest::Check;
	template <class T>
	using ComPtr = Microsoft::WRL::ComPtr<T>;
	struct Includes : ID3DInclude
	{
		std::vector<std::pair<std::filesystem::path, std::unique_ptr<Util::CustomInclude>>> roots;
		Includes()
		{
			roots.emplace_back("package/Shaders", std::make_unique<Util::CustomInclude>("package/Shaders"));
			for (const auto& feature : std::filesystem::directory_iterator("features"))
				if (std::filesystem::is_directory(feature.path() / "Shaders"))
					roots.emplace_back(feature.path() / "Shaders", std::make_unique<Util::CustomInclude>(feature.path() / "Shaders"));
		}
		HRESULT Open(D3D_INCLUDE_TYPE type, LPCSTR name, LPCVOID parent, LPCVOID* data, UINT* size) override
		{
			for (auto& [path, root] : roots)
				if (std::filesystem::is_regular_file(path / name) && SUCCEEDED(root->Open(type, name, parent, data, size)))
					return S_OK;
			return E_FAIL;
		}
		HRESULT Close(LPCVOID data) override { return roots.front().second->Close(data); }
	};

	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}

	ComPtr<ID3DBlob> Compile(const wchar_t* path, const char* target, std::vector<D3D_SHADER_MACRO> defines = {},
		UINT flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3)
	{
		Includes includes;
		defines.push_back({ nullptr, nullptr });
		ComPtr<ID3DBlob> bytecode, errors;
		const auto result = D3DCompileFromFile(path, defines.data(), &includes, "main", target,
			flags | D3DCOMPILE_WARNINGS_ARE_ERRORS,
			0, bytecode.GetAddressOf(), errors.GetAddressOf());
		if (errors)
			std::cerr << static_cast<const char*>(errors->GetBufferPointer());
		Check(result);
		return bytecode;
	}

	void ValidateWindLayout(ID3D11ShaderReflection* reflection, const char* bufferName, bool vr)
	{
		const auto wind = GrassPolicy::WindVectorOffset(vr) * sizeof(float);
		const std::array<std::pair<const char*, size_t>, 3> fields{ { { "WindVector", wind }, { "WindTimer", wind + 3 * sizeof(float) }, { "PreviousWindTimer", wind + 7 * sizeof(float) } } };
		const auto buffer = reflection->GetConstantBufferByName(bufferName);
		for (const auto& [name, offset] : fields) {
			D3D11_SHADER_VARIABLE_DESC variable{};
			Check(buffer->GetVariableByName(name)->GetDesc(&variable));
			Require(variable.StartOffset == offset && variable.Size == (offset == wind ? 3u : 1u) * sizeof(float),
				"Native wind layout differs from the CPU constants");
		}
	}

	void ValidateNativeResourceGuards(ID3DBlob* bytecode)
	{
		ComPtr<ID3DBlob> assembly;
		Check(D3DDisassemble(bytecode->GetBufferPointer(), bytecode->GetBufferSize(), 0, nullptr, assembly.GetAddressOf()));
		std::istringstream instructions(std::string(static_cast<const char*>(assembly->GetBufferPointer()), assembly->GetBufferSize()));
		// Native draws may bind textures in these slots; a discarded load still uses the incompatible view.
		enum class Branch
		{
			Other,
			BatchEnabled,
			BatchDisabled
		};
		std::vector<Branch> branches;
		unsigned reads = 0;
		for (std::string line; std::getline(instructions, line);) {
			const auto first = line.find_first_not_of(" \t\r");
			if (first == std::string::npos)
				continue;
			const std::string_view instruction(line.data() + first, line.find_last_not_of(" \t\r") - first + 1);
			if (instruction.starts_with("if_")) {
				auto branch = Branch::Other;
				if (instruction == "if_nz cb9[0].x")
					branch = Branch::BatchEnabled;
				else if (instruction == "if_z cb9[0].x")
					branch = Branch::BatchDisabled;
				branches.push_back(branch);
			} else if (instruction.starts_with("else")) {
				Require(!branches.empty(), "Unmatched shader branch else");
				auto& branch = branches.back();
				if (branch != Branch::Other)
					branch = branch == Branch::BatchEnabled ? Branch::BatchDisabled : Branch::BatchEnabled;
			} else if (instruction.starts_with("endif")) {
				Require(!branches.empty(), "Unmatched shader branch end");
				branches.pop_back();
			} else if (instruction.starts_with("ld_") &&
					   (instruction.find(", t2.") != std::string_view::npos ||
						   instruction.find(", t3.") != std::string_view::npos ||
						   instruction.find(", t4.") != std::string_view::npos ||
						   instruction.find(", t5.") != std::string_view::npos)) {
				++reads;
				Require(std::find(branches.begin(), branches.end(), Branch::BatchEnabled) != branches.end(),
					"Batch resource read can execute during native grass rendering");
			}
		}
		Require(branches.empty(), "Unclosed shader branch");
		Require(reads != 0, "Batch resource guard check did not inspect any loads");
	}

	void ValidateGrassVariants()
	{
		for (bool vr : { false, true })
			for (bool enhanced : { false, true })
				for (bool depth : { false, true })
					for (bool placement : { false, true })
						for (unsigned mode : { 0u, 1u, 2u }) {
							const bool collision = mode != 0;
							std::vector<D3D_SHADER_MACRO> defines{ { "VSHADER", "1" }, { "GRASS_OPTIMIZATIONS", "1" } };
							if (vr)
								defines.push_back({ "VR", "1" });
							if (enhanced)
								defines.push_back({ "GRASS_LIGHTING", "1" });
							if (depth)
								defines.push_back({ "RENDER_DEPTH", "1" });
							if (placement)
								defines.push_back({ "ADAPTIVE_BALANCE", "1" });
							if (collision)
								defines.push_back({ "GRASS_COLLISION", "1" });
							if (mode == 1)
								defines.push_back({ "GRASS_COLLISION_BASIC", "1" });
							auto bytecode = Compile(L"package/Shaders/RunGrass.hlsl", "vs_5_0", defines);
							ValidateNativeResourceGuards(bytecode.Get());
							ComPtr<ID3D11ShaderReflection> reflection;
							Check(D3DReflect(bytecode->GetBufferPointer(), bytecode->GetBufferSize(), IID_PPV_ARGS(reflection.GetAddressOf())));
							D3D11_SHADER_INPUT_BIND_DESC binding{};
							Check(reflection->GetResourceBindingDescByName("GrassBatch", &binding));
							Require(binding.BindPoint == 9, "Batch constants changed register");
							const auto placementBinding = reflection->GetResourceBindingDescByName("GrassPlacement", &binding);
							Require(placement ? SUCCEEDED(placementBinding) && binding.BindPoint == 10 : FAILED(placementBinding),
								"Grass placement binding does not match the feature permutation");
							if (collision) {
								D3D11_SHADER_VARIABLE_DESC collisionDistance{};
								Check(reflection->GetConstantBufferByName("GrassBatch")->GetVariableByName("GrassBatchCollisionDistance")->GetDesc(&collisionDistance));
								Require(collisionDistance.StartOffset == 12 && collisionDistance.Size == sizeof(float), "Batch collision distance layout changed");
							}
							for (const auto& [name, slot] : std::array<std::pair<const char*, UINT>, 5>{ { { "GrassCollision::GrassCollisionPerFrame", 5 }, { "GrassCollision::Deformation", 100 }, { "GrassCollision::PreviousDeformation", 101 }, { "GrassCollision::ContactMotion", 102 }, { "GrassCollision::PreviousContactMotion", 103 } } }) {
								const auto result = reflection->GetResourceBindingDescByName(name, &binding);
								if ((mode == 2 && (!depth || (slot != 101 && slot != 103))) || (mode == 1 && slot == 5))
									Require(SUCCEEDED(result) && binding.BindPoint == slot, "Collision resource changed register");
								else
									Require(FAILED(result), "Inactive collision backend retained a resource");
							}
							const auto basicTexture = reflection->GetResourceBindingDescByName("GrassCollision::Collision", &binding);
							Require(mode == 1 ? SUCCEEDED(basicTexture) && binding.BindPoint == 100 : FAILED(basicTexture), "Basic field binding differs from the selected backend");
							Check(reflection->GetResourceBindingDescByName("GrassInstanceExtras", &binding));
							Require(binding.BindPoint == 2, "Batch fade changed register");
							Check(reflection->GetResourceBindingDescByName("GrassSourceRecords", &binding));
							Require(binding.BindPoint == 3, "Batch source records changed register");
							Check(reflection->GetResourceBindingDescByName("GrassTextureNormalLength", &binding));
							Require(binding.BindPoint == 4, "Grass texture classification changed register");
							Check(reflection->GetResourceBindingDescByName("GrassInstanceSlices", &binding));
							Require(binding.BindPoint == 5, "Grass slice table changed register");
							D3D11_SHADER_VARIABLE_DESC world{}, previous{};
							ValidateWindLayout(reflection.Get(), "PerGeometry", vr);
							auto geometry = reflection->GetConstantBufferByName("PerGeometry");
							Check(geometry->GetVariableByName("World")->GetDesc(&world));
							Check(geometry->GetVariableByName("PreviousWorld")->GetDesc(&previous));
							Require(world.StartOffset == (vr ? 256u : 128u) && previous.StartOffset == (vr ? 384u : 192u), "Native geometry layout changed");
							std::erase_if(defines, [](const auto& define) { return std::strcmp(define.Name, "GRASS_OPTIMIZATIONS") == 0; });
							Compile(L"package/Shaders/RunGrass.hlsl", "vs_5_0", defines);
						}
	}

	void ValidateNativeResourceCompilerPolicies()
	{
		for (bool vr : { false, true })
			for (bool depth : { false, true })
				for (bool developer : { false, true })
					for (UINT policy : std::array<UINT, 4>{ 0, D3DCOMPILE_PARTIAL_PRECISION, D3DCOMPILE_AVOID_FLOW_CONTROL,
							 D3DCOMPILE_PARTIAL_PRECISION | D3DCOMPILE_AVOID_FLOW_CONTROL }) {
						std::vector<D3D_SHADER_MACRO> defines{ { "VSHADER", "1" }, { "GRASS_OPTIMIZATIONS", "1" },
							{ "GRASS_LIGHTING", "1" }, { "GRASS_COLLISION", "1" }, { "GRASS_COLLISION_BASIC", "1" }, { "ADAPTIVE_BALANCE", "1" } };
						if (vr)
							defines.push_back({ "VR", "1" });
						if (depth)
							defines.push_back({ "RENDER_DEPTH", "1" });
						if (developer) {
							defines.push_back({ "D3DCOMPILE_DEBUG", "1" });
							defines.push_back({ "D3DCOMPILE_SKIP_OPTIMIZATION", "1" });
						}
						const UINT flags = developer ? D3DCOMPILE_DEBUG : D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3;
						auto bytecode = Compile(L"package/Shaders/RunGrass.hlsl", "vs_5_0", defines, flags | policy | D3DCOMPILE_SKIP_VALIDATION);
						ValidateNativeResourceGuards(bytecode.Get());
					}
	}

#include "grass_active_depth_gpu.h"
#include "grass_bounds_gpu.h"
#include "grass_collision_field_gpu.h"
#include "grass_collision_strength_gpu.h"
#include "grass_culling_gpu.h"
#include "grass_occlusion_gpu.h"
#include "grass_source_index_gpu.h"
#include "grass_spd_gpu.h"

}

int main()
{
	try {
		const auto run = [](const char* name, const auto& action) {
			try {
				action();
			} catch (const std::exception& error) {
				throw std::runtime_error(std::string(name) + ": " + error.what());
			}
		};
		run("Grass vertex variants", [] { ValidateGrassVariants(); });
		run("Grass native resource compiler policies", [] { ValidateNativeResourceCompilerPolicies(); });
		run("Grass exact source indices", [] { RunGrassSourceIndices(); });
		run("Grass compact source indices", [] { RunGrassSourceIndices(true); });
		for (bool vr : { false, true })
			for (bool enhanced : { false, true })
				for (bool depth : { false, true }) {
					std::vector<D3D_SHADER_MACRO> defines{ { "PSHADER", "1" }, { "GRASS_OPTIMIZATIONS", "1" } };
					if (vr)
						defines.push_back({ "VR", "1" });
					if (enhanced)
						defines.push_back({ "GRASS_LIGHTING", "1" });
					if (depth)
						defines.push_back({ "RENDER_DEPTH", "1" });
					Compile(L"package/Shaders/RunGrass.hlsl", "ps_5_0", defines);
				}
		run("Flat grass culling", [] { RunCullingShader(false); });
		run("VR grass culling", [] { RunCullingShader(true); });
		run("Flat reversed grass culling", [] { RunCullingShader(false, true); });
		run("VR reversed grass culling", [] { RunCullingShader(true, true); });
		run("Standard grass occlusion margin", [] { RunGrassOcclusionMargin(false); });
		run("Reversed grass occlusion margin", [] { RunGrassOcclusionMargin(true); });
		RunDepthReduction(false);
		RunDepthReduction(true);
		RunDepthReduction(false, 4);
		RunDepthReduction(true, 4);
		run("Standard active depth reduction", [] { RunActiveDepthReduction(false); });
		run("Reversed active depth reduction", [] { RunActiveDepthReduction(true); });
		RunGrassBounds();
		RunGrassBounds(true);
		for (bool vr : { false, true })
			for (UINT reduction : { 2u, 4u }) {
				RunDepthReduction(vr, reduction, true);
				RunDepthReduction(vr, reduction, true, true);
			}
		run("Grass collision strength", [] { RunGrassCollisionStrength(); });
		run("Basic grass collision strength", [] { RunGrassCollisionStrength(true); });
		run("Grass collision field", [] { RunGrassCollisionField(); });
		run("Basic grass collision field", [] { RunBasicGrassCollisionField(); });
		RunSPDReduction(64, 64, 1);
		RunSPDReduction(128, 128, 2);
		RunSPDReduction(512, 512, 2, 7);
		RunSPDReduction(1024, 128, 2);
		RunSPDReduction(2048, 512, 1);
		RunSPDReduction(4096, 128, 2);
		RunSPDReduction(128, 8192, 1);
		Compile(L"features/Grass Optimizations/Shaders/GrassOptimizations/GrassDepthCS.hlsl", "cs_5_0");
		Compile(L"features/Grass Optimizations/Shaders/GrassOptimizations/DetectComplexCS.hlsl", "cs_5_0");
		Compile(L"features/Grass Optimizations/Shaders/GrassOptimizations/GrassInstanceSignatureVS.hlsl", "vs_5_0");
		for (const auto* cullPath : { L"features/Grass Optimizations/Shaders/GrassOptimizations/GrassCullingCS.hlsl",
				 L"features/Grass Optimizations/Shaders/GrassOptimizations/GrassCullingBatchCS.hlsl" })
			for (bool vr : { false, true }) {
				std::vector<D3D_SHADER_MACRO> defines;
				if (vr)
					defines.push_back({ "VR", "1" });
				auto code = Compile(cullPath, "cs_5_0", defines);
				ComPtr<ID3D11ShaderReflection> reflection;
				Check(D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(reflection.GetAddressOf())));
				D3D11_SHADER_INPUT_BIND_DESC binding{};
				Require(FAILED(reflection->GetResourceBindingDescByName("Counters", &binding)), "Production shader retained diagnostic UAV");
				defines.push_back({ "GRASS_DIAGNOSTICS", "1" });
				code = Compile(cullPath, "cs_5_0", defines);
				reflection.Reset();
				Check(D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(reflection.GetAddressOf())));
				Check(reflection->GetResourceBindingDescByName("Counters", &binding));
				Require(binding.BindPoint == 3, "Diagnostic counter UAV changed slot");
			}
		std::cout << "Grass vertex/pixel permutations, placement bindings, production diagnostic isolation, flat/VR visibility, sparse offsets, shared frusta, native wind, collision strength/history, collision bounds, and conservative SPD mip chains passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
