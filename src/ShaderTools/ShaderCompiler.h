#pragma once

#include <string>

struct ID3D11PixelShader;

namespace ShaderCompiler
{
	/// Returns an owned creation reference, or null without changing the engine shader on failure.
	ID3D11PixelShader* RegisterPixelShader(const std::wstring& a_filePath);
	/// Returns an owned compiled shader reference; the caller must release it or transfer ownership.
	ID3D11PixelShader* CompileAndRegisterPixelShader(const std::wstring& a_filePath);
}
