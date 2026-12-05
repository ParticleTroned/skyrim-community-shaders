#include "ShaderCompiler.h"

#include "Globals.h"
#include "Utils/D3D.h"

#include <cstdint>
#include <d3dcompiler.h>
#include <filesystem>
#include <fstream>
#include <winrt/base.h>

namespace ShaderCompiler
{
	namespace
	{
		constexpr std::streamoff kMaxPixelShaderBytecodeBytes = 64 * 1024 * 1024;

		winrt::com_ptr<ID3DBlob> ReadPixelShaderBytecode(const std::filesystem::path& a_path)
		{
			std::ifstream input(a_path, std::ios::binary | std::ios::ate);
			const auto size = input.tellg();
			if (!input || size <= 0 || size > kMaxPixelShaderBytecodeBytes) {
				logger::error("Pixel shader bytecode is unreadable, empty or exceeds 64 MiB: {}", a_path.string());
				return nullptr;
			}
			winrt::com_ptr<ID3DBlob> blob;
			const auto result = D3DCreateBlob(static_cast<std::size_t>(size), blob.put());
			if (FAILED(result) || !blob) {
				logger::error("Pixel shader bytecode allocation failed (0x{:08X}): {}", static_cast<std::uint32_t>(result), a_path.string());
				return nullptr;
			}
			input.seekg(0);
			input.read(static_cast<char*>(blob->GetBufferPointer()), static_cast<std::streamsize>(size));
			if (!input || input.peek() != std::ifstream::traits_type::eof() || input.bad()) {
				logger::error("Pixel shader bytecode could not be read completely or changed size: {}", a_path.string());
				return nullptr;
			}
			return blob;
		}
	}

	ID3D11PixelShader* RegisterPixelShader(const std::wstring& a_filePath)
	{
		auto* device = globals::d3d::device;
		if (!device) {
			logger::error("Pixel shader registration skipped: render device is unavailable");
			return nullptr;
		}
		const auto shaderBlob = ReadPixelShaderBytecode(a_filePath);
		if (!shaderBlob)
			return nullptr;

		winrt::com_ptr<ID3D11PixelShader> regShader;
		const auto result = device->CreatePixelShader(shaderBlob->GetBufferPointer(), shaderBlob->GetBufferSize(), nullptr, regShader.put());
		if (FAILED(result) || !regShader) {
			logger::error("Pixel shader registration failed (0x{:08X}): {}", static_cast<std::uint32_t>(result), std::filesystem::path(a_filePath).string());
			return nullptr;
		}
		Util::SetResourceName(regShader.get(), "ShaderCompiler::%s", std::filesystem::path(a_filePath).string().c_str());
		return regShader.detach();
	}

	ID3D11PixelShader* CompileAndRegisterPixelShader(const std::wstring& a_filePath)
	{
		return static_cast<ID3D11PixelShader*>(Util::CompileShader(a_filePath.data(), {}, "ps_5_0"));
	}
}
