#define NOMINMAX
#include "ShaderPackageIncludes.h"
#include "d3d11_shader_test.h"

#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace
{
	using D3D11ShaderTest::Check;

	enum class Rain
	{
		Disabled,
		Ripples,
		Overlay
	};

	void Verify(const wchar_t* path, bool vr, bool reversed, bool unified, unsigned lightCount, Rain rain = Rain::Disabled)
	{
		auto includes = PackageIncludes::AllFeatures(".");
		const auto count = std::to_string(lightCount);
		std::vector<D3D_SHADER_MACRO> macros{
			{ "PSHADER", "1" }, { "NORMAL_TEXCOORD", "1" },
			{ "SPECULAR", "1" }, { "NUM_SPECULAR_LIGHTS", count.c_str() }
		};
		if (vr)
			macros.push_back({ "VR", "1" });
		if (reversed)
			macros.push_back({ "REVERSE_Z", "1" });
		if (unified)
			macros.push_back({ "UNIFIED_WATER", "1" });
		if (rain != Rain::Disabled)
			macros.push_back({ "WETTERNESS", "1" });
		if (rain == Rain::Overlay)
			macros.push_back({ "DEBUG_WETTERNESS", "1" });
		macros.push_back({ nullptr, nullptr });
		Microsoft::WRL::ComPtr<ID3DBlob> code, errors;
		const auto result = D3DCompileFromFile(path, macros.data(), &includes, "main", "ps_5_0",
			D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3,
			0, &code, &errors);
		if (errors)
			std::cerr << static_cast<const char*>(errors->GetBufferPointer());
		Check(result);
		Microsoft::WRL::ComPtr<ID3D11ShaderReflection> reflection;
		Check(D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(&reflection)));
		if (rain != Rain::Disabled) {
			auto* data = reflection->GetConstantBufferByName("SharedData::FeatureData");
			D3D11_SHADER_VARIABLE_DESC wet{};
			Check(data->GetVariableByName("SharedData::wetternessSettings")->GetDesc(&wet));
			if (!(wet.uFlags & D3D_SVF_USED))
				throw std::runtime_error("Water rain must read Wetterness settings with and without the overlay");
		}
		D3D11_SHADER_INPUT_BIND_DESC binding{};
		Check(reflection->GetResourceBindingDescByName("PerGeometry", &binding));
		if (binding.BindPoint != 2)
			throw std::runtime_error("Water geometry buffer must remain at b2");
		auto* geometry = reflection->GetConstantBufferByName("PerGeometry");
		// VR's native upload has a count register before the position and color arrays.
		for (const auto& [name, offset] : {
				 std::pair{ "LightPos", vr ? 192u : 96u },
				 std::pair{ "LightColor", vr ? 320u : 224u } }) {
			auto* variable = geometry->GetVariableByName(name);
			D3D11_SHADER_VARIABLE_DESC value{};
			D3D11_SHADER_TYPE_DESC type{};
			Check(variable->GetDesc(&value));
			Check(variable->GetType()->GetDesc(&type));
			if (value.StartOffset != offset || value.Size != 128 ||
				type.Elements != 8 || type.Columns != 4 || type.Type != D3D_SVT_FLOAT)
				throw std::runtime_error(std::string(name) + " does not match the water light upload layout");
		}
	}
}

int wmain(int argc, wchar_t** argv)
{
	try {
		unsigned cases = 0;
		const auto* path = argc > 1 ? argv[1] : L"package/Shaders/Water.hlsl";
		for (bool vr : { false, true }) {
			for (bool reversed : { false, true })
				for (bool unified : { false, true })
					for (unsigned count = 1; count <= 7; ++count) {
						Verify(path, vr, reversed, unified, count);
						++cases;
					}
			for (Rain rain : { Rain::Ripples, Rain::Overlay }) {
				Verify(path, vr, false, true, 1, rain);
				++cases;
			}
		}
		std::cout << "PASS: " << cases << " water light buffer layouts (flat/VR, standard/reversed depth, native/unified)\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
