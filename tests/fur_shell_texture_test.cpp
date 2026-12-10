#ifndef NOMINMAX
#	define NOMINMAX
#endif
#include "Features/FurShells/TextureFormat.h"
#include "ShaderPackageIncludes.h"
#include "d3d11_shader_test.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
	using D3D11ShaderTest::Check;
	using D3D11ShaderTest::ConstantBuffer;
	using Microsoft::WRL::ComPtr;

	struct TextureData
	{
		std::array<uint8_t, 64> bytes{};
		UINT pitch = 0;
	};

	TextureData MakeTextureData(DXGI_FORMAT format)
	{
		TextureData data;
		if (format == DXGI_FORMAT_R8_UNORM || format == DXGI_FORMAT_R16_UNORM) {
			const UINT stride = format == DXGI_FORMAT_R8_UNORM ? 1 : 2;
			data.pitch = 4 * stride;
			for (UINT texel = 0; texel < 16; ++texel)
				for (UINT byte = 0; byte < stride; ++byte)
					data.bytes[texel * stride + byte] = texel % 2 ? 255 : 0;
		} else if (format == DXGI_FORMAT_R8G8B8A8_UNORM || format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) {
			data.pitch = 16;
			for (UINT texel = 0; texel < 16; ++texel) {
				data.bytes[texel * 4] = texel % 2 ? 0 : 255;
				data.bytes[texel * 4 + 3] = texel % 2 ? 255 : 0;
			}
		} else {
			const bool bc3 = format == DXGI_FORMAT_BC3_UNORM || format == DXGI_FORMAT_BC3_UNORM_SRGB;
			data.pitch = bc3 ? 16 : 8;
			data.bytes[0] = format == DXGI_FORMAT_BC4_SNORM ? 127 : 255;
			data.bytes[1] = format == DXGI_FORMAT_BC4_SNORM ? 129 : 0;
			uint64_t indices = 0;
			for (UINT texel = 0; texel < 16; ++texel)
				indices |= uint64_t(texel % 2 ? 0 : 1) << (texel * 3);
			for (UINT byte = 0; byte < 6; ++byte)
				data.bytes[2 + byte] = uint8_t(indices >> (byte * 8));
			// BC3 keeps the same alternating alpha block with an independent solid red colour block.
			if (bc3)
				data.bytes[9] = 0xf8;
		}
		return data;
	}

	void CheckFormats(ID3D11Device* device, ID3D11DeviceContext* context, bool vr)
	{
		std::vector<D3D_SHADER_MACRO> defines{ { "PSHADER", "1" } };
		if (vr)
			defines.push_back({ "VR", "1" });
		defines.push_back({ nullptr, nullptr });
		auto includes = PackageIncludes::AllFeatures(".");
		ComPtr<ID3DBlob> code, errors;
		const auto result = D3DCompileFromFile(L"tests/shaders/FurShellTextureTestCS.hlsl", defines.data(), &includes, "main", "cs_5_0",
			D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
		if (errors)
			std::cerr << static_cast<const char*>(errors->GetBufferPointer());
		Check(result);
		ComPtr<ID3D11ComputeShader> shader;
		Check(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader));
		Util::SetResourceName(shader.Get(), "FurTextureTest::CS");
		ComPtr<ID3D11ShaderReflection> reflection;
		Check(D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(&reflection)));
		ConstantBuffer fur(device, reflection.Get(), "FurShells::FurShellData");
		D3D11_SHADER_BUFFER_DESC bufferDesc{};
		Check(fur.reflection->GetDesc(&bufferDesc));
		if (fur.slot != 10 || fur.Offset("FurShells::SingleChannel") != 40 || bufferDesc.Size != 1376)
			throw std::runtime_error("Shell format metadata changed the fur constant-buffer contract");

		D3D11_BUFFER_DESC desc{};
		desc.ByteWidth = 16 * 4 * sizeof(float);
		desc.StructureByteStride = 4 * sizeof(float);
		desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
		desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		ComPtr<ID3D11Buffer> output, readback;
		Check(device->CreateBuffer(&desc, nullptr, &output));
		Util::SetResourceName(output.Get(), "FurTextureTest::Output");
		ComPtr<ID3D11UnorderedAccessView> outputView;
		Check(device->CreateUnorderedAccessView(output.Get(), nullptr, &outputView));
		Util::SetResourceName(outputView.Get(), "FurTextureTest::Output UAV");
		desc.BindFlags = desc.MiscFlags = desc.StructureByteStride = 0;
		desc.Usage = D3D11_USAGE_STAGING;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		Check(device->CreateBuffer(&desc, nullptr, &readback));
		Util::SetResourceName(readback.Get(), "FurTextureTest::Readback");

		for (const auto format : { DXGI_FORMAT_BC4_UNORM, DXGI_FORMAT_BC4_SNORM, DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R16_UNORM,
				 DXGI_FORMAT_BC3_UNORM, DXGI_FORMAT_BC3_UNORM_SRGB, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB }) {
			const auto data = MakeTextureData(format);
			D3D11_TEXTURE2D_DESC textureDesc{};
			textureDesc.Width = textureDesc.Height = 4;
			textureDesc.MipLevels = textureDesc.ArraySize = textureDesc.SampleDesc.Count = 1;
			textureDesc.Format = format;
			textureDesc.Usage = D3D11_USAGE_IMMUTABLE;
			textureDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			const D3D11_SUBRESOURCE_DATA initial{ data.bytes.data(), data.pitch, 0 };
			ComPtr<ID3D11Texture2D> texture;
			Check(device->CreateTexture2D(&textureDesc, &initial, &texture));
			Util::SetResourceName(texture.Get(), "FurTextureTest::Shell");
			ComPtr<ID3D11ShaderResourceView> view;
			Check(device->CreateShaderResourceView(texture.Get(), nullptr, &view));
			Util::SetResourceName(view.Get(), "FurTextureTest::Shell SRV");
			fur.SetVariable("FurShells::SingleChannel", FurRendering::IsSingleChannelShellFormat(format) ? 1.0f : 0.0f);
			fur.Bind(context);
			context->CSSetShader(shader.Get(), nullptr, 0);
			context->CSSetShaderResources(124, 1, view.GetAddressOf());
			context->CSSetUnorderedAccessViews(0, 1, outputView.GetAddressOf(), nullptr);
			context->Dispatch(1, 1, 1);
			context->ClearState();
			context->CopyResource(readback.Get(), output.Get());
			D3D11_MAPPED_SUBRESOURCE mapped{};
			Check(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped));
			const auto* values = static_cast<const float*>(mapped.pData);
			bool valid = true;
			for (UINT texel = 0; texel < 16; ++texel)
				valid &= std::abs(values[texel * 4] - float(texel % 2)) < 1e-5f;
			context->Unmap(readback.Get(), 0);
			if (!valid)
				throw std::runtime_error("Shell mask channel mismatch: format=" + std::to_string(format) + " VR=" + std::to_string(vr));
		}
	}
}

int main()
{
	try {
		ComPtr<ID3D11Device> device;
		ComPtr<ID3D11DeviceContext> context;
		Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context));
		for (bool vr : { false, true })
			CheckFormats(device.Get(), context.Get(), vr);
		std::cout << "256 shell mask texels passed across 8 texture formats in flat and VR shaders\n";
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
