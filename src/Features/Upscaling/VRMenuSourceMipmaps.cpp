#include "VRMenuSourceMipmaps.h"

#include "../../Utils/ResourceName.h"

namespace
{
	constexpr UINT kMaxProjectedMenuDimension = 4096;
}

void VRMenuSourceMipmaps::Reset() noexcept
{
	view = nullptr;
	texture = nullptr;
	owner = nullptr;
	width = height = 0;
	resourceFormat = viewFormat = DXGI_FORMAT_UNKNOWN;
	allocationResult = E_PENDING;
}

HRESULT VRMenuSourceMipmaps::Prepare(ID3D11DeviceContext* context, ID3D11ShaderResourceView* source, ID3D11ShaderResourceView*& sampled)
{
	sampled = source;
	if (!context || !source)
		return E_INVALIDARG;
	D3D11_SHADER_RESOURCE_VIEW_DESC sourceView{};
	source->GetDesc(&sourceView);
	if (sourceView.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D ||
		sourceView.Texture2D.MostDetailedMip != 0 || sourceView.Texture2D.MipLevels != 1)
		return S_FALSE;
	switch (sourceView.Format) {
	case DXGI_FORMAT_R8G8B8A8_UNORM:
	case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
	case DXGI_FORMAT_B8G8R8A8_UNORM:
	case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
		break;
	default:
		return S_FALSE;
	}
	winrt::com_ptr<ID3D11Resource> resource;
	source->GetResource(resource.put());
	auto input = resource.try_as<ID3D11Texture2D>();
	if (!input)
		return S_FALSE;
	D3D11_TEXTURE2D_DESC desc{};
	input->GetDesc(&desc);
	if (!desc.Width || !desc.Height || desc.Width > kMaxProjectedMenuDimension || desc.Height > kMaxProjectedMenuDimension ||
		desc.ArraySize != 1 || desc.SampleDesc.Count != 1 || desc.MipLevels != 1)
		return S_FALSE;
	winrt::com_ptr<ID3D11Device> device;
	context->GetDevice(device.put());
	if (owner != device || width != desc.Width || height != desc.Height ||
		resourceFormat != desc.Format || viewFormat != sourceView.Format) {
		Reset();
		owner = device;
		width = desc.Width;
		height = desc.Height;
		resourceFormat = desc.Format;
		viewFormat = sourceView.Format;
		UINT support = 0;
		allocationResult = device->CheckFormatSupport(viewFormat, &support);
		if (FAILED(allocationResult))
			return allocationResult;
		constexpr UINT required = D3D11_FORMAT_SUPPORT_MIP_AUTOGEN | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE | D3D11_FORMAT_SUPPORT_RENDER_TARGET;
		if ((support & required) != required) {
			allocationResult = S_FALSE;
			return allocationResult;
		}
		desc.MipLevels = 0;
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
		desc.CPUAccessFlags = 0;
		desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
		allocationResult = device->CreateTexture2D(&desc, nullptr, texture.put());
		if (FAILED(allocationResult))
			return allocationResult;
		Util::SetResourceName(texture.get(), "Upscaling::VRProjectedMenuMipmaps");
		sourceView.Texture2D.MipLevels = UINT(-1);
		allocationResult = device->CreateShaderResourceView(texture.get(), &sourceView, view.put());
		if (FAILED(allocationResult)) {
			texture = nullptr;
			return allocationResult;
		}
		Util::SetResourceName(view.get(), "Upscaling::VRProjectedMenuMipmaps SRV");
	}
	if (allocationResult != S_OK)
		return allocationResult;
	// The native producer can update a source more than once in a frame.
	context->CopySubresourceRegion(texture.get(), 0, 0, 0, 0, input.get(), 0, nullptr);
	context->GenerateMips(view.get());
	sampled = view.get();
	return S_OK;
}
