#include "ShaderPackageIncludes.h"
#include "d3d11_shader_test.h"

#include <algorithm>
#include <d3dcompiler.h>
#include <filesystem>
#include <iostream>
#include <map>
#include <string_view>

namespace RE
{
	struct BSShader
	{
		enum class Type
		{
			Lighting,
			Utility
		};
		struct ShaderType
		{
			Type value = Type::Utility;
			Type get() const { return value; }
		} shaderType;
	};
}
#include "Features/TerrainTessellation/TerrainTessellationPipelines.h"

namespace SIE
{
	struct ShaderCache
	{
		inline static unsigned lookups = 0;
		static std::vector<std::pair<std::string, std::string>> GetDescriptorDefines(const RE::BSShader& shader, uint32_t descriptor)
		{
			++lookups;
			std::vector<std::pair<std::string, std::string>> definitions;
			definitions.emplace_back(shader.shaderType.get() == RE::BSShader::Type::Lighting ? "LANDSCAPE" :
																							   (descriptor & 4 ? "RENDER_SHADOWMAP" : "RENDER_DEPTH"),
				"");
			if (descriptor & 1)
				definitions.emplace_back("VR", "1");
			if (descriptor & 2)
				definitions.emplace_back("REVERSE_Z", "1");
			return definitions;
		}
	};
}
namespace
{
	using D3D11ShaderTest::Check;
	using Defines = std::vector<std::pair<const char*, const char*>>;
	winrt::com_ptr<ID3D11Device> device;
	unsigned compiles = 0;
	std::map<std::string, std::vector<std::byte>> stageCode;
	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}
	Microsoft::WRL::ComPtr<ID3DBlob> Compile(const wchar_t* path, const Defines& definitions, const char* target, const char* entry)
	{
		const auto root = std::filesystem::current_path();
		auto includes = PackageIncludes::AllFeatures(root);
		const auto source = root / "features/Terrain Tessellation/Shaders/TerrainTessellation" / std::filesystem::path(path).filename();
		std::vector<D3D_SHADER_MACRO> macros;
		for (const auto& [name, value] : definitions)
			macros.push_back({ name, value });
		macros.push_back({ nullptr, nullptr });
		Microsoft::WRL::ComPtr<ID3DBlob> code, errors;
		const auto result = D3DCompileFromFile(source.c_str(), macros.data(), &includes, entry, target,
			D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
		if (errors)
			std::cerr << static_cast<const char*>(errors->GetBufferPointer());
		Check(result);
		return code;
	}
}
namespace Util
{
	void* CompileShader(const wchar_t* path, const Defines& definitions, const char* target, const char* entry)
	{
		++compiles;
		const auto code = Compile(path, definitions, target, entry);
		const auto* begin = static_cast<const std::byte*>(code->GetBufferPointer());
		stageCode[target] = { begin, begin + code->GetBufferSize() };
		if (std::string_view(target) == "vs_5_0") {
			winrt::com_ptr<ID3D11VertexShader> shader;
			Check(device->CreateVertexShader(begin, code->GetBufferSize(), nullptr, shader.put()));
			SetResourceName(shader.get(), "TerrainPipelineTest::VS");
			return shader.detach();
		}
		if (std::string_view(target) == "hs_5_0") {
			winrt::com_ptr<ID3D11HullShader> shader;
			Check(device->CreateHullShader(begin, code->GetBufferSize(), nullptr, shader.put()));
			SetResourceName(shader.get(), "TerrainPipelineTest::HS");
			return shader.detach();
		}
		winrt::com_ptr<ID3D11DomainShader> shader;
		Check(device->CreateDomainShader(begin, code->GetBufferSize(), nullptr, shader.put()));
		SetResourceName(shader.get(), "TerrainPipelineTest::DS");
		return shader.detach();
	}
}
#include "terrain_pipeline_under_test.h"

int main()
{
	try {
		winrt::com_ptr<ID3D11DeviceContext> context;
		Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put()));
		RE::BSShader utility;
		for (uint32_t descriptor = 0; descriptor < 4; ++descriptor) {
			TerrainTessellationPipelines pipelines;
			const auto before = compiles;
			const auto* offset = pipelines.Get(utility, descriptor, true);
			const auto* normal = pipelines.Get(utility, descriptor);
			Require(normal && offset && normal != offset && pipelines.Size() == 2, "Depth variants did not retain distinct pipeline identities");
			Require(normal->vertex == offset->vertex && normal->hull == offset->hull && normal->domain != offset->domain,
				"Offset depth did not share vertex/hull stages and retain its own domain stage");
			Require(compiles - before == 4, "Depth pair compiled more than three base stages and one offset domain stage");
			const auto lookups = SIE::ShaderCache::lookups;
			for (unsigned draw = 0; draw < 10000; ++draw)
				Require(pipelines.Get(utility, descriptor, bool(draw % 2)) == (draw % 2 ? offset : normal), "Warm draw replaced its cached pipeline");
			Require(compiles - before == 4 && SIE::ShaderCache::lookups == lookups, "Warm draws compiled or reconstructed shader definitions");
			Defines definitions{ { "RENDER_DEPTH", "" }, { "OFFSET_DEPTH", "" } };
			if (descriptor & 1)
				definitions.emplace_back("VR", "1");
			if (descriptor & 2)
				definitions.emplace_back("REVERSE_Z", "1");
			for (const auto& [target, entry] : { std::pair{ "vs_5_0", "TerrainVS" }, std::pair{ "hs_5_0", "TerrainHS" }, std::pair{ "ds_5_0", "TerrainDS" } }) {
				const auto code = Compile(L"TerrainUtility.hlsl", definitions, target, entry);
				const auto& original = stageCode.at(target);
				Require(code->GetBufferSize() == original.size() && std::memcmp(code->GetBufferPointer(), original.data(), original.size()) == 0,
					"Offset pipeline differs from its compiled reference stage");
			}
		}
		TerrainTessellationPipelines rejected;
		RE::BSShader lighting{ { RE::BSShader::Type::Lighting } };
		const auto before = compiles;
		Require(!rejected.Get(lighting, 0, true) && !rejected.Get(utility, 4, true) && compiles == before,
			"Offset pipeline accepted a material or shadow-map pass");
		std::cout << "Passed flat/VR standard/reverse depth pipeline reuse, 40000 warm lookups, shared-stage DXBC equality and invalid-pass rejection\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
