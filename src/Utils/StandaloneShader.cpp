#include "ShaderCompiler.h"

#include "Globals.h"
#include "ShaderCache.h"
#include <d3dcompiler.h>
#include <exception>
#include <new>
#include <string_view>
#include <winrt/base.h>

namespace Util
{
	HRESULT UseCachedShaderBytecode(const wchar_t* path, const char* profile, uint32_t flags,
		ID3DInclude* includes, const std::function<HRESULT(ID3DBlob*)>& consume)
	{
		if (!path || !*path || !profile || !*profile || !consume ||
			(includes && includes != D3D_COMPILE_STANDARD_FILE_INCLUDE))
			return E_INVALIDARG;
		HRESULT result = E_FAIL;
		try {
			auto compile = [&](const std::string* snapshot = nullptr) -> winrt::com_ptr<ID3DBlob> {
				winrt::com_ptr<ID3DBlob> blob, errors;
				result = snapshot ? D3DCompile(snapshot->data(), snapshot->size(), std::filesystem::path(path).string().c_str(),
										nullptr, nullptr, "main", profile, flags, 0, blob.put(), errors.put()) :
				                    D3DCompileFromFile(path, nullptr, includes, "main", profile, flags, 0, blob.put(), errors.put());
				if (errors) {
					auto message = std::string_view(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize());
					if (!message.empty() && message.back() == '\0')
						message.remove_suffix(1);
					logger::warn("Standalone shader {}: {}", std::filesystem::path(path).string(), message);
				}
				return SUCCEEDED(result) ? blob : nullptr;
			};
			auto accept = [&](ID3DBlob* blob) {
				result = blob ? consume(blob) : E_FAIL;
				return SUCCEEDED(result);
			};
			if (!globals::shaderCache) {
				const auto blob = compile();
				return blob && accept(blob.get()) ? S_OK : FAILED(result) ? result :
				                                                            E_FAIL;
			}
			const auto snapshot = globals::shaderCache->GetCompileContextSnapshot();
			StandaloneShaderRequest request{ path, {}, profile, "main", flags, snapshot.developerMode,
				ContentHash::CombineHashes(snapshot.globalCompileStateDigest,
					ContentHash::HashString(includes ? "ExactShaderInputs.v1:standard" : "ExactShaderInputs.v1:none")),
				includes, snapshot.reuseAbiDigest.ToHex(), snapshot.shaderCompilerIdentity };
			const bool accepted = globals::shaderCache->CompileStandaloneShaderCached(request, compile, accept,
				[&](const std::string& source) { return compile(&source); });
			return accepted ? S_OK : FAILED(result) ? result :
			                                          E_FAIL;
		} catch (const std::bad_alloc&) {
			return E_OUTOFMEMORY;
		} catch (const winrt::hresult_error& error) {
			return error.code();
		} catch (const std::exception& error) {
			logger::error("Standalone shader request failed: {}", error.what());
			return E_FAIL;
		}
	}
}
