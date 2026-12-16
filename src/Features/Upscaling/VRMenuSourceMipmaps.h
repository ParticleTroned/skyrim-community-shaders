#pragma once

#include <d3d11.h>
#include <winrt/base.h>

/** Render-thread-owned sampling copy for a projected native menu texture. */
class VRMenuSourceMipmaps
{
public:
	/** Refresh a source bound to this context; unsupported inputs retain the source. */
	HRESULT Prepare(ID3D11DeviceContext* context, ID3D11ShaderResourceView* source, ID3D11ShaderResourceView*& sampled);
	/** Release cached resources and permit retry after renderer recovery. */
	void Reset() noexcept;

private:
	winrt::com_ptr<ID3D11Device> owner;
	winrt::com_ptr<ID3D11Texture2D> texture;
	winrt::com_ptr<ID3D11ShaderResourceView> view;
	UINT width = 0, height = 0;
	DXGI_FORMAT resourceFormat = DXGI_FORMAT_UNKNOWN, viewFormat = DXGI_FORMAT_UNKNOWN;
	HRESULT allocationResult = E_PENDING;
};
