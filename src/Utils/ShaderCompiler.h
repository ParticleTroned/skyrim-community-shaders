#pragma once

#include <cstdint>
#include <d3d11.h>
#include <d3dcommon.h>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Util
{
	struct ShaderCompileContext;
	/** Capture before submitting standalone preparation to the existing compiler pool. */
	ShaderCompileContext CaptureShaderCompileContext();
	/** Compile with captured settings, retaining the normal cache, diagnostics and resource naming. */
	ID3D11DeviceChild* CompileShader(const ShaderCompileContext& context, const wchar_t* path,
		const std::vector<std::pair<const char*, const char*>>& defines, const char* profile, const char* entry);
	/** Only diagnosed HLSL errors can be cached; resource and unknown errors must retry. */
	inline bool IsShaderSourceFailure(HRESULT result, std::string_view error)
	{
		if (result != E_FAIL)
			return false;
		bool diagnosed = false;
		for (auto pos = error.find("error "); pos != std::string_view::npos; pos = error.find("error ", pos + 6)) {
			const auto diagnostic = error.substr(pos + 6);
			if (diagnostic.size() < 6 || diagnostic[0] != 'X' || diagnostic[5] != ':')
				return false;
			unsigned code = 0;
			for (size_t digit = 1; digit <= 4; ++digit) {
				if (diagnostic[digit] < '0' || diagnostic[digit] > '9')
					return false;
				code = code * 10 + static_cast<unsigned>(diagnostic[digit] - '0');
			}
			// HLSL source diagnostics occupy X3xxx/X4xxx; X3093 is out of memory.
			if (code < 3000 || code >= 5000 || code == 3093)
				return false;
			diagnosed = true;
		}
		return diagnosed;
	}

	/** Captured compiler inputs borrowed only for one synchronous standalone request. */
	struct StandaloneShaderRequest
	{
		std::filesystem::path source;
		std::span<const D3D_SHADER_MACRO> macros;
		const char* profile = nullptr;
		const char* entryPoint = "main";
		uint32_t flags = 0;
		bool developerMode = false;
		std::string_view inputContract;  // Distinguish include policies without injecting compiler macros.
		ID3DInclude* includes = nullptr;
	};

	/** @brief Optional QPC accumulator separating compiler and device creation cost. */
	struct ShaderCompileTiming
	{
		uint64_t bytecodeCompilationQpcTicks = 0;
		uint64_t d3dObjectCreationQpcTicks = 0;
	};

	/** @brief Reuse verified bytecode with exact flags and no injected macros; nullptr or standard includes only.
	 * The synchronous consumer must replace partial outputs on retry and accept only usable bytecode.
	 * Cache absence/failure falls back to compilation; compile and consumer HRESULTs are preserved. */
	HRESULT UseCachedShaderBytecode(const wchar_t* path, const char* profile, uint32_t flags,
		ID3DInclude* includes, const std::function<HRESULT(ID3DBlob*)>& consume);

	/** Compile a packaged shader and create its object on the renderer's D3D11 device. */
	ID3D11DeviceChild* CompileShader(
		const wchar_t* FilePath,
		const std::vector<std::pair<const char*, const char*>>& Defines,
		const char* ProgramType,
		const char* Program = "main",
		ShaderCompileTiming* a_timing = nullptr);
	/** Report compiler/object creation errors so optional paths can preserve allocation failures. */
	ID3D11DeviceChild* CompileShader(
		const wchar_t* FilePath,
		const std::vector<std::pair<const char*, const char*>>& Defines,
		const char* ProgramType,
		const char* Program,
		HRESULT& a_result,
		ShaderCompileTiming* a_timing = nullptr);

	/** Validate and prepare reusable disk bytecode without a device shader object. Requires active cache reuse; queued disk writes may still be pending. */
	bool PrecacheShader(const wchar_t* path,
		const std::vector<std::pair<const char*, const char*>>& defines,
		const char* profile, const char* entry = "main");

	/** Warm exact recorded macros with current compiler flags; never publish recorded objects to a draw. */
	bool PrecacheShader(const ShaderCompileContext& context, const wchar_t* path,
		const std::vector<std::pair<const char*, const char*>>& defines, const char* profile, const char* entry);

	/** Permit standalone retries without retaining failures from pre-reset attempts. */
	void ClearShaderCompileFailures();
}
