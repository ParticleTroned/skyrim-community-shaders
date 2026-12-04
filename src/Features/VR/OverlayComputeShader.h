#pragma once

#include "Features/Upscaling/CompositeOutputFormat.h"
#include "Utils/ResourceName.h"
#include <d3d11.h>
#include <d3dcompiler.h>
#include <initializer_list>
#include <string_view>
#include <utility>
#include <winrt/base.h>

namespace VROverlayCompute
{
	/** Owns precompiled variants whose typed UAV loads match the destination view. */
	class Shader
	{
	public:
		/** Create both variants atomically; retain compiler diagnostics on failure. */
		HRESULT Create(ID3D11Device* device, std::string_view source, const char* entry,
			const char* name, winrt::com_ptr<ID3DBlob>& errors)
		{
			if (!device)
				return E_INVALIDARG;
			Shader candidate;
			for (bool unorm : { false, true }) {
				const D3D_SHADER_MACRO macros[]{ { "OUTPUT_UNORM", "1" }, { nullptr, nullptr } };
				winrt::com_ptr<ID3DBlob> code;
				errors = nullptr;
				auto result = D3DCompile(source.data(), source.size(), name, unorm ? macros : nullptr, nullptr,
					entry, "cs_5_0", D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, code.put(), errors.put());
				if (FAILED(result))
					return result;
				auto& shader = unorm ? candidate.unormShader : candidate.floatShader;
				result = device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, shader.put());
				if (FAILED(result))
					return result;
				Util::SetResourceName(shader.get(), "%s::%s", name, unorm ? "UNORM" : "FLOAT");
			}
			*this = std::move(candidate);
			return S_OK;
		}

		/** Select using the typed view, including views of typeless textures. */
		[[nodiscard]] ID3D11ComputeShader* Get(ID3D11UnorderedAccessView* target) const
		{
			if (!target)
				return nullptr;
			D3D11_UNORDERED_ACCESS_VIEW_DESC view{};
			target->GetDesc(&view);
			if (view.ViewDimension != D3D11_UAV_DIMENSION_TEXTURE2D)
				return nullptr;
			switch (UpscalingComposite::GetOutputType(view.Format)) {
			case UpscalingComposite::OutputType::Float:
				return floatShader.get();
			case UpscalingComposite::OutputType::Unorm:
				return unormShader.get();
			default:
				return nullptr;
			}
		}

	private:
		winrt::com_ptr<ID3D11ComputeShader> floatShader, unormShader;
	};

	/** Composition reads and writes its UAV; allocation support alone is insufficient. */
	[[nodiscard]] inline bool SupportsTypedAccess(ID3D11Device* device, DXGI_FORMAT format)
	{
		if (!device || UpscalingComposite::GetOutputType(format) == UpscalingComposite::OutputType::Unsupported)
			return false;
		UINT support = 0;
		if (FAILED(device->CheckFormatSupport(format, &support)) ||
			(support & D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW) == 0)
			return false;
		D3D11_FEATURE_DATA_FORMAT_SUPPORT2 typedSupport{ format, 0 };
		constexpr UINT required = D3D11_FORMAT_SUPPORT2_UAV_TYPED_LOAD | D3D11_FORMAT_SUPPORT2_UAV_TYPED_STORE;
		return SUCCEEDED(device->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT2, &typedSupport, sizeof(typedSupport))) &&
		       (typedSupport.OutFormatSupport2 & required) == required;
	}
}
