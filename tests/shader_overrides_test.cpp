#include <Windows.h>
#include <winrt/base.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace logger
{
	template <class... Args>
	void error(Args&&...)
	{}
	template <class... Args>
	void warn(Args&&...)
	{}
	template <class... Args>
	void info(Args&&...)
	{}
}

struct ID3D11PixelShader
{
	static inline unsigned live{};
	unsigned references = 1;
	std::vector<char> bytes;
	explicit ID3D11PixelShader(std::vector<char> a_bytes = {}) : bytes(std::move(a_bytes)) { ++live; }
	~ID3D11PixelShader() { --live; }
	unsigned AddRef() { return ++references; }
	unsigned Release()
	{
		const auto remaining = --references;
		if (!remaining)
			delete this;
		return remaining;
	}
};

struct ID3DBlob
{
	static inline unsigned live{};
	std::vector<char> bytes;
	explicit ID3DBlob(std::size_t a_size) : bytes(a_size) { ++live; }
	~ID3DBlob() { --live; }
	unsigned Release()
	{
		delete this;
		return 0;
	}
	void* GetBufferPointer() { return bytes.data(); }
	std::size_t GetBufferSize() { return bytes.size(); }
};

HRESULT D3DCreateBlob(std::size_t a_size, ID3DBlob** a_result)
{
	*a_result = new ID3DBlob(a_size);
	return S_OK;
}

struct FakeDevice
{
	bool fail{};
	bool returnNull{};
	unsigned creations{};
	HRESULT CreatePixelShader(const void* a_bytes, std::size_t a_size, void*, ID3D11PixelShader** a_result)
	{
		++creations;
		const auto* begin = static_cast<const char*>(a_bytes);
		*a_result = returnNull ? nullptr : new ID3D11PixelShader({ begin, begin + a_size });
		return fail ? E_FAIL : S_OK;
	}
};

namespace globals::d3d
{
	FakeDevice* device{};
}

namespace Util
{
	unsigned names{};
	void SetResourceName(ID3D11PixelShader*, const char*, const char*) { ++names; }
}

#include "shader_override_compiler_under_test.h"

namespace ShaderCompiler
{
	unsigned sourceCompilations{};
	bool failSource{};
	ID3D11PixelShader* CompileAndRegisterPixelShader(const std::wstring&)
	{
		++sourceCompilations;
		return failSource ? nullptr : new ID3D11PixelShader({ 's' });
	}
}

namespace RE
{
	struct PixelShader
	{
		std::uint32_t id{};
		ID3D11PixelShader* shader{};
	};
	struct BSShader
	{
		const char* fxpFilename = "Lighting";
		std::vector<PixelShader*> pixelShaders;
	};
}

#include "shader_override_loader_under_test.h"

namespace
{
	void Require(bool a_condition, const char* a_message)
	{
		if (!a_condition)
			throw std::runtime_error(a_message);
	}

	void Write(const std::filesystem::path& a_path, std::string_view a_bytes)
	{
		std::ofstream stream(a_path, std::ios::binary);
		stream.write(a_bytes.data(), static_cast<std::streamsize>(a_bytes.size()));
		Require(static_cast<bool>(stream), "Fixture write failed");
	}

	void CheckSelection()
	{
		for (const auto* text : { "", "0x", "-1", "+1", " 1", "1z", "100000000", "1.ps", "../1" })
			Require(!BSShaderHooks::ParseTechniqueID(text), "Malformed ID accepted");
		Require(BSShaderHooks::ParseTechniqueID("0") == 0u, "Zero ID lost");
		Require(BSShaderHooks::ParseTechniqueID("0XfFfFfFfF") == UINT32_MAX, "Maximum ID lost");
		std::array<std::filesystem::path, 4> paths{ L"1.ps.hlsl", L"01.ps.hlsl", L"1.ps", L"01.ps" };
		std::sort(paths.begin(), paths.end());
		do {
			BSShaderHooks::TechniqueFiles selected;
			for (const auto& path : paths)
				BSShaderHooks::SelectOverride(selected, 1, path);
			Require(selected.size() == 1 && selected.at(1) == L"01.ps", "Binary precedence depends on enumeration order");
		} while (std::next_permutation(paths.begin(), paths.end()));
	}

	void CheckLoading(const std::filesystem::path& a_root)
	{
		FakeDevice device;
		globals::d3d::device = &device;
		const auto directory = a_root / L"overrides";
		std::filesystem::create_directory(directory);
		Write(directory / L"1.ps", "binary");
		Write(directory / L"1.ps.hlsl", "source");
		Write(directory / L"2.ps.hlsl", "source");
		Write(directory / L"1bad!.ps", "invalid");
		std::filesystem::create_directory(directory / L"3.ps");
		winrt::com_ptr<ID3D11PixelShader> bound;
		bound.attach(new ID3D11PixelShader);
		bound->AddRef();
		RE::PixelShader first{ 1, bound.get() };
		RE::PixelShader second{ 2, new ID3D11PixelShader };
		RE::BSShader shader{ "Lighting", { &first, &second, nullptr } };
		BSShaderHooks::LoadOverrides(shader, directory, false);
		Require(first.shader->bytes == std::vector<char>({ 'b', 'i', 'n', 'a', 'r', 'y' }), "Binary override ignored");
		Require(second.shader->bytes == std::vector<char>({ 's' }), "Source-only override ignored");
		Require(bound->references == 1, "Displaced shader reference leaked or bound reference released");
		Require(ID3D11PixelShader::live == 3 && ID3DBlob::live == 0, "Successful load leaked resources");
		Require(device.creations == 1 && ShaderCompiler::sourceCompilations == 1 && Util::names == 1, "Duplicate compilation or missing resource name");

		auto* previous = first.shader;
		device.fail = true;
		ShaderCompiler::failSource = true;
		BSShaderHooks::LoadOverrides(shader, directory, false);
		Require(first.shader == previous && ID3D11PixelShader::live == 3 && ID3DBlob::live == 0, "Failed registration replaced the shader or leaked its output");
		device.fail = false;
		device.returnNull = true;
		BSShaderHooks::LoadOverrides(shader, directory, false);
		Require(first.shader == previous, "Null success output replaced the shader");
		device.returnNull = false;
		globals::d3d::device = nullptr;
		const auto creations = device.creations;
		BSShaderHooks::LoadOverrides(shader, directory, false);
		Require(first.shader == previous && device.creations == creations, "Missing device attempted creation");

		globals::d3d::device = &device;
		Write(directory / L"1.ps", "");
		Require(!ShaderCompiler::RegisterPixelShader((directory / L"1.ps").wstring()), "Empty file accepted");
		std::filesystem::resize_file(directory / L"1.ps", 64 * 1024 * 1024 + 1);
		Require(!ShaderCompiler::RegisterPixelShader((directory / L"1.ps").wstring()), "Oversized file accepted");
		Require(device.creations == creations && ID3DBlob::live == 0, "Rejected input reached allocation or creation");
		const auto legacy = a_root / L"legacy";
		std::filesystem::create_directory(legacy);
		Write(legacy / L"1_legacy.hlsl", "source");
		Write(legacy / L"2.hlsl", "source");
		Write(legacy / L"2invalid.hlsl", "invalid");
		ShaderCompiler::failSource = false;
		const auto compilations = ShaderCompiler::sourceCompilations;
		BSShaderHooks::LoadOverrides(shader, legacy, true);
		Require(ShaderCompiler::sourceCompilations == compilations + 2, "Legacy filenames changed or malformed ID accepted");
		Require(ID3D11PixelShader::live == 3 && ID3DBlob::live == 0, "Repeated replacement leaked a shader");
		first.shader->Release();
		second.shader->Release();
		ShaderCompiler::failSource = false;
		globals::d3d::device = nullptr;
	}
}

int main()
{
	const auto root = std::filesystem::temp_directory_path() /
	                  ("csx-shader-overrides-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
	try {
		std::filesystem::create_directory(root);
		CheckSelection();
		CheckLoading(root);
		Require(ID3D11PixelShader::live == 0 && ID3DBlob::live == 0, "Final ownership imbalance");
		std::filesystem::remove_all(root);
		std::cout << "Shader override regression tests passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		std::error_code cleanup;
		std::filesystem::remove_all(root, cleanup);
		return 1;
	}
}
