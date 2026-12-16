#include "Features/Upscaling/VRMenuSourceMipmaps.h"
#include "d3d11_shader_test.h"
#include <d3d11sdklayers.h>

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <vector>

namespace
{
	using D3D11ShaderTest::Check;
	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}

	std::vector<uint32_t> Read(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Texture2D* texture, UINT mip)
	{
		D3D11_TEXTURE2D_DESC desc{};
		texture->GetDesc(&desc);
		desc.Width = std::max(1u, desc.Width >> mip);
		desc.Height = std::max(1u, desc.Height >> mip);
		desc.MipLevels = 1;
		desc.Usage = D3D11_USAGE_STAGING;
		desc.BindFlags = desc.MiscFlags = 0;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		winrt::com_ptr<ID3D11Texture2D> staging;
		Check(device->CreateTexture2D(&desc, nullptr, staging.put()));
		Util::SetResourceName(staging.get(), "MenuMipTest::Readback");
		context->CopySubresourceRegion(staging.get(), 0, 0, 0, 0, texture, mip, nullptr);
		D3D11_MAPPED_SUBRESOURCE mapped{};
		Check(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped));
		std::vector<uint32_t> pixels(size_t(desc.Width) * desc.Height);
		for (UINT y = 0; y < desc.Height; ++y)
			std::memcpy(pixels.data() + size_t(y) * desc.Width, static_cast<const char*>(mapped.pData) + y * mapped.RowPitch, desc.Width * 4);
		context->Unmap(staging.get(), 0);
		return pixels;
	}

	winrt::com_ptr<ID3D11Texture2D> TextureOf(ID3D11ShaderResourceView* view)
	{
		winrt::com_ptr<ID3D11Resource> resource;
		view->GetResource(resource.put());
		return resource.as<ID3D11Texture2D>();
	}

	void TestFormat(ID3D11Device* device, ID3D11DeviceContext* context, DXGI_FORMAT format, bool srgb, bool typeless = false)
	{
		constexpr UINT size = 64;
		std::vector<uint32_t> pixels(size * size);
		for (UINT y = 0; y < size; ++y)
			for (UINT x = 0; x < size; ++x)
				pixels[y * size + x] = ((x + y) & 1) ? 0xFFFFFFFFu : 0xFF000000u;
		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = desc.Height = size;
		desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
		desc.Format = typeless ? DXGI_FORMAT_R8G8B8A8_TYPELESS : format;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		D3D11_SUBRESOURCE_DATA initial{ pixels.data(), size * 4, 0 };
		winrt::com_ptr<ID3D11Texture2D> source;
		Check(device->CreateTexture2D(&desc, &initial, source.put()));
		Util::SetResourceName(source.get(), "MenuMipTest::Source");
		winrt::com_ptr<ID3D11ShaderResourceView> sourceView;
		D3D11_SHADER_RESOURCE_VIEW_DESC viewDesc{};
		viewDesc.Format = format;
		viewDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		viewDesc.Texture2D.MipLevels = 1;
		Check(device->CreateShaderResourceView(source.get(), &viewDesc, sourceView.put()));
		Util::SetResourceName(sourceView.get(), "MenuMipTest::Source SRV");
		auto* bound = sourceView.get();
		context->PSSetShaderResources(0, 1, &bound);
		VRMenuSourceMipmaps mipmaps;
		ID3D11ShaderResourceView* sampled = nullptr;
		Require(mipmaps.Prepare(context, sourceView.get(), sampled) == S_OK, "mipmap preparation failed");
		Require(sampled && sampled != sourceView.get(), "native source was reused without mipmaps");
		auto output = TextureOf(sampled);
		D3D11_TEXTURE2D_DESC outputDesc{};
		output->GetDesc(&outputDesc);
		Require(outputDesc.MipLevels == 7, "missing mip levels");
		Require(Read(device, context, source.get(), 0) == pixels, "native menu changed");
		Require(Read(device, context, output.get(), 0) == pixels, "full-resolution sampling changed");
		const auto reduced = Read(device, context, output.get(), 6).front();
		const auto intensity = reduced & 255;
		Require(srgb ? intensity >= 185 && intensity <= 189 : intensity >= 127 && intensity <= 129,
			"minified checkerboard did not retain its mean in the view's colour space");
		Require((reduced >> 24) == 255, "opaque menu became transparent");
		winrt::com_ptr<ID3D11ShaderResourceView> after;
		context->PSGetShaderResources(0, 1, after.put());
		Require(after == sourceView, "preparation changed the caller's PS binding");
		const auto* cached = sampled;
		std::fill(pixels.begin(), pixels.end(), 0x80404040u);
		context->UpdateSubresource(source.get(), 0, nullptr, pixels.data(), size * 4, 0);
		Require(mipmaps.Prepare(context, sourceView.get(), sampled) == S_OK && sampled == cached, "compatible resource was reallocated");
		Require(Read(device, context, output.get(), 6).front() == pixels.front(), "same-frame source update or alpha was lost");
		Require(mipmaps.Prepare(context, sampled, sampled) == S_FALSE, "existing mip chain was replaced");
		Require(mipmaps.Prepare(nullptr, sourceView.get(), sampled) == E_INVALIDARG && sampled == sourceView.get(), "failure did not retain native source");
		mipmaps.Reset();
		Require(mipmaps.Prepare(context, sourceView.get(), sampled) == S_OK, "reset did not recover");
		bound = nullptr;
		context->PSSetShaderResources(0, 1, &bound);
	}

	void TestUnsupported(ID3D11Device* device, ID3D11DeviceContext* context)
	{
		VRMenuSourceMipmaps mipmaps;
		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = desc.Height = 64;
		desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
		desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		auto check = [&](const char* reason) {
			winrt::com_ptr<ID3D11Texture2D> texture;
			Check(device->CreateTexture2D(&desc, nullptr, texture.put()));
			Util::SetResourceName(texture.get(), "MenuMipTest::Unsupported");
			winrt::com_ptr<ID3D11ShaderResourceView> view;
			Check(device->CreateShaderResourceView(texture.get(), nullptr, view.put()));
			Util::SetResourceName(view.get(), "MenuMipTest::Unsupported SRV");
			ID3D11ShaderResourceView* sampled = nullptr;
			Require(mipmaps.Prepare(context, view.get(), sampled) == S_FALSE && sampled == view.get(), reason);
		};
		desc.ArraySize = 2;
		check("texture array was accepted");
		desc.ArraySize = 1;
		desc.MipLevels = 2;
		check("existing mipmaps were accepted");
		desc.MipLevels = 1;
		desc.Width = 4097;
		check("unbounded dimensions were accepted");
		desc.Width = 64;
		desc.Format = DXGI_FORMAT_R32_FLOAT;
		check("unsupported format was accepted");
		ID3D11ShaderResourceView* sampled = nullptr;
		Require(mipmaps.Prepare(context, nullptr, sampled) == E_INVALIDARG && !sampled, "null source was accepted");
	}
}

int main()
{
	try {
		winrt::com_ptr<ID3D11Device> device;
		winrt::com_ptr<ID3D11DeviceContext> context;
		Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_DEBUG, nullptr, 0,
			D3D11_SDK_VERSION, device.put(), nullptr, context.put()));
		TestFormat(device.get(), context.get(), DXGI_FORMAT_R8G8B8A8_UNORM, false);
		TestFormat(device.get(), context.get(), DXGI_FORMAT_B8G8R8A8_UNORM, false);
		TestFormat(device.get(), context.get(), DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, true);
		TestFormat(device.get(), context.get(), DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, true);
		TestFormat(device.get(), context.get(), DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, true, true);
		TestUnsupported(device.get(), context.get());
		auto messages = device.as<ID3D11InfoQueue>();
		for (UINT64 i = 0; i < messages->GetNumStoredMessages(); ++i) {
			SIZE_T bytes = 0;
			Check(messages->GetMessage(i, nullptr, &bytes));
			std::vector<char> storage(bytes);
			auto* message = reinterpret_cast<D3D11_MESSAGE*>(storage.data());
			Check(messages->GetMessage(i, message, &bytes));
			Require(message->Severity > D3D11_MESSAGE_SEVERITY_WARNING, message->pDescription);
		}
		std::cout << "Menu mipmaps: minification, alpha, colour space, source preservation, reuse, refresh, reset and D3D state passed\n";
		return 0;
	} catch (const std::exception& e) {
		std::cerr << e.what() << '\n';
		return 1;
	}
}
