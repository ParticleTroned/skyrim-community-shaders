#include "d3d11_shader_test.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <d3dcompiler.h>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

namespace
{
	using D3D11ShaderTest::Check;
	using D3D11ShaderTest::ConstantBuffer;
	using Microsoft::WRL::ComPtr;
	using Pixel = std::array<float, 4>;

	ComPtr<ID3DBlob> Compile(const char* entry, const char* profile)
	{
		ComPtr<ID3DBlob> code, errors;
		const auto result = D3DCompileFromFile(L"tests/lod_object_sampling_test.hlsl", nullptr,
			D3D_COMPILE_STANDARD_FILE_INCLUDE, entry, profile,
			D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3,
			0, &code, &errors);
		if (errors)
			std::cerr << static_cast<const char*>(errors->GetBufferPointer());
		Check(result);
		return code;
	}

	struct Fixture
	{
		ComPtr<ID3D11Device> device;
		ComPtr<ID3D11DeviceContext> context;
		ComPtr<ID3D11Texture2D> texture, output, staging;
		ComPtr<ID3D11ShaderResourceView> textureView;
		ComPtr<ID3D11RenderTargetView> outputView;
		ComPtr<ID3D11SamplerState> sampler;
		ComPtr<ID3D11VertexShader> vertex;
		ComPtr<ID3D11PixelShader> pixel;
		ComPtr<ID3D11ShaderReflection> reflection;

		Fixture(D3D11_FILTER filter)
		{
			Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
				nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context));
			std::array<std::vector<Pixel>, 5> mips;
			std::array<D3D11_SUBRESOURCE_DATA, 5> data{};
			for (UINT mip = 0; mip < mips.size(); ++mip) {
				const UINT size = 16 >> mip;
				mips[mip].resize(size * size, Pixel{ float(mip), float(mip) * 2, float(mip) * 0.1f, float(mip) * 0.25f });
				data[mip].pSysMem = mips[mip].data();
				data[mip].SysMemPitch = size * sizeof(Pixel);
			}
			D3D11_TEXTURE2D_DESC desc{};
			desc.Width = desc.Height = 16;
			desc.MipLevels = 5;
			desc.ArraySize = desc.SampleDesc.Count = 1;
			desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
			desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			Check(device->CreateTexture2D(&desc, data.data(), &texture));
			Util::SetResourceName(texture.Get(), "LodObjectSamplingTest::Material");
			Check(device->CreateShaderResourceView(texture.Get(), nullptr, &textureView));
			Util::SetResourceName(textureView.Get(), "LodObjectSamplingTest::Material SRV");
			desc.Width = desc.Height = 4;
			desc.MipLevels = 1;
			desc.BindFlags = D3D11_BIND_RENDER_TARGET;
			Check(device->CreateTexture2D(&desc, nullptr, &output));
			Util::SetResourceName(output.Get(), "LodObjectSamplingTest::Output");
			Check(device->CreateRenderTargetView(output.Get(), nullptr, &outputView));
			Util::SetResourceName(outputView.Get(), "LodObjectSamplingTest::Output RTV");
			desc.BindFlags = 0;
			desc.Usage = D3D11_USAGE_STAGING;
			desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			Check(device->CreateTexture2D(&desc, nullptr, &staging));
			Util::SetResourceName(staging.Get(), "LodObjectSamplingTest::Readback");
			D3D11_SAMPLER_DESC sample{};
			sample.Filter = filter;
			sample.MaxAnisotropy = 16;
			sample.AddressU = sample.AddressV = sample.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
			sample.MaxLOD = std::numeric_limits<float>::max();
			Check(device->CreateSamplerState(&sample, &sampler));
			Util::SetResourceName(sampler.Get(), "LodObjectSamplingTest::Sampler");
			auto vs = Compile("VSMain", "vs_5_0");
			auto ps = Compile("PSMain", "ps_5_0");
			Check(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &vertex));
			Util::SetResourceName(vertex.Get(), "LodObjectSamplingTest::Vertex");
			Check(device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &pixel));
			Util::SetResourceName(pixel.Get(), "LodObjectSamplingTest::Pixel");
			Check(D3DReflect(ps->GetBufferPointer(), ps->GetBufferSize(), IID_PPV_ARGS(&reflection)));
			auto rgbOnly = Compile("PSColorOnly", "ps_5_0");
			ComPtr<ID3D11ShaderReflection> rgbReflection;
			Check(D3DReflect(rgbOnly->GetBufferPointer(), rgbOnly->GetBufferSize(), IID_PPV_ARGS(&rgbReflection)));
			D3D11_SHADER_DESC rgbDesc{};
			Check(rgbReflection->GetDesc(&rgbDesc));
			if (rgbDesc.TextureNormalInstructions + rgbDesc.TextureBiasInstructions != 1)
				throw std::runtime_error("RGB-only LOD sampling retained an unused alpha texture read");
		}

		float Draw(ConstantBuffer& constants)
		{
			constants.Bind(context.Get(), D3D11ShaderTest::Stage::Pixel);
			const D3D11_VIEWPORT viewport{ 0, 0, 4, 4, 0, 1 };
			context->RSSetViewports(1, &viewport);
			context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
			context->VSSetShader(vertex.Get(), nullptr, 0);
			context->PSSetShader(pixel.Get(), nullptr, 0);
			auto* srv = textureView.Get();
			auto* samp = sampler.Get();
			auto* rtv = outputView.Get();
			context->PSSetShaderResources(0, 1, &srv);
			context->PSSetSamplers(0, 1, &samp);
			context->OMSetRenderTargets(1, &rtv, nullptr);
			const float sentinel[4]{ 100, 100, 100, 100 };
			context->ClearRenderTargetView(rtv, sentinel);
			context->Draw(3, 0);
			context->OMSetRenderTargets(0, nullptr, nullptr);
			context->CopyResource(staging.Get(), output.Get());
			D3D11_MAPPED_SUBRESOURCE mapped{};
			Check(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
			float maximumError = 0;
			for (UINT y = 0; y < 4; ++y) {
				const auto* row = reinterpret_cast<const Pixel*>(static_cast<const std::byte*>(mapped.pData) + y * mapped.RowPitch);
				for (UINT x = 0; x < 4; ++x)
					for (float value : row[x])
						maximumError = std::isfinite(value) ? std::max(maximumError, std::abs(value)) : std::numeric_limits<float>::infinity();
			}
			context->Unmap(staging.Get(), 0);
			return maximumError;
		}
	};
}

int main()
{
	try {
		for (auto filter : { D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_FILTER_ANISOTROPIC }) {
			Fixture fixture(filter);
			ConstantBuffer constants(fixture.device.Get(), fixture.reflection.Get(), "TestInput");
			for (float bias : { -3.0f, -1.0f, -0.586132f, 0.0f, 0.375f, 1.0f, 3.0f }) {
				constants.SetVariable("Bias", bias);
				if (fixture.Draw(constants) > 1e-5f)
					throw std::runtime_error("LOD color, alpha, or normal mip selection mismatch");
			}
		}
		std::cout << "LOD object mip selection passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
