#pragma once

#include "Features/Upscaling.h"
#include "Utils/D3D.h"
#include <cstdint>
#include <dxgi1_5.h>
#include <optional>

namespace UpscalingDetail
{
	void DestroyTexture(Texture2D*& texture);

	bool TryGetTexture2DDesc(ID3D11Resource* resource, D3D11_TEXTURE2D_DESC& outDesc,
		winrt::com_ptr<ID3D11Texture2D>* owner = nullptr);

	bool SameTexture2DDesc(
		const D3D11_TEXTURE2D_DESC& a_left,
		const D3D11_TEXTURE2D_DESC& a_right);

	bool IsVRDepthEncodeSourceValid(ID3D11ShaderResourceView* a_view, ID3D11Resource* a_source,
		uint32_t a_width, uint32_t a_height);

	bool IsVRDepthEncodeTargetValid(const Texture2D* a_texture, uint32_t a_width, uint32_t a_height);

	std::optional<bool> GetDLSSColorResourceHDR(ID3D11Resource* a_resource);

	DXGI_FORMAT GetRenderTargetViewFormat(DXGI_FORMAT format);

	bool SupportsRenderTargetView(ID3D11Device* device, DXGI_FORMAT format);

	VRSubmitColorContract::Contract ResolveVRSubmitColorContract(
		DXGI_FORMAT a_format,
		vr::EColorSpace a_colorSpace) noexcept;

	bool IsSupportedVRSubmitPresentationContract(DXGI_FORMAT a_format, vr::EColorSpace a_colorSpace) noexcept;

	bool SupportsFloatUnorderedAccessClear(DXGI_FORMAT a_format) noexcept;

	eastl::unique_ptr<Texture2D> CreateUpscalingTexture(D3D11_TEXTURE2D_DESC a_desc, const char* a_name, bool a_shareWithRuntime);

	eastl::unique_ptr<Texture2D> CreateNamedTexture2D(uint32_t width, uint32_t height, DXGI_FORMAT format, bool createSRV, bool createUAV, bool createRTV, const char* name);
}
