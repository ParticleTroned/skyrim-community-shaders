#define NOMINMAX
#include "ShaderPackageIncludes.h"
#include "d3d11_shader_test.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <memory>
#include <vector>

namespace
{
	using D3D11ShaderTest::Check;
	using D3D11ShaderTest::ConstantBuffer;
	template <class T>
	using ComPtr = Microsoft::WRL::ComPtr<T>;
	using Float4 = std::array<float, 4>;

	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}

	ComPtr<ID3DBlob> Compile(bool vr, bool reverse)
	{
		std::vector<D3D_SHADER_MACRO> defines{ { "PSHADER", "1" } };
		if (vr)
			defines.push_back({ "VR", "1" });
		if (reverse)
			defines.push_back({ "REVERSE_Z", "1" });
		defines.push_back({ nullptr, nullptr });
		PackageIncludes includes("package/Shaders");
		ComPtr<ID3DBlob> code, errors;
		const auto result = D3DCompileFromFile(L"package/Shaders/ISApplyVolumetricLighting.hlsl",
			defines.data(), &includes, "main", "ps_5_0",
			D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3,
			0, &code, &errors);
		if (errors)
			std::cerr << static_cast<const char*>(errors->GetBufferPointer());
		Check(result);
		return code;
	}

	struct Texture
	{
		ComPtr<ID3D11Texture2D> texture;
		ComPtr<ID3D11ShaderResourceView> srv;
		ComPtr<ID3D11RenderTargetView> rtv;

		Texture(ID3D11Device* device, UINT width, UINT height, UINT flags, const std::vector<float>& values = {}, UINT mipLevels = 1)
		{
			D3D11_TEXTURE2D_DESC desc{};
			desc.Width = width;
			desc.Height = height;
			desc.MipLevels = mipLevels;
			desc.ArraySize = desc.SampleDesc.Count = 1;
			desc.Format = DXGI_FORMAT_R32_FLOAT;
			desc.BindFlags = flags;
			if (!flags) {
				desc.Usage = D3D11_USAGE_STAGING;
				desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			}
			// Distinct lower mips expose unintended noise LOD changes at the eye seam.
			const std::vector<float> lowerMipValues(mipLevels > 1 ? width * height : 0, 1.0f);
			std::vector<D3D11_SUBRESOURCE_DATA> data(mipLevels);
			for (UINT mip = 0; mip < mipLevels; ++mip)
				data[mip] = { mip ? lowerMipValues.data() : values.data(), std::max(1u, width >> mip) * sizeof(float), 0 };
			Check(device->CreateTexture2D(&desc, values.empty() ? nullptr : data.data(), &texture));
			Util::SetResourceName(texture.Get(), "VolumetricStereoTest::Texture");
			if (flags & D3D11_BIND_SHADER_RESOURCE) {
				Check(device->CreateShaderResourceView(texture.Get(), nullptr, &srv));
				Util::SetResourceName(srv.Get(), "VolumetricStereoTest::Texture SRV");
			}
			if (flags & D3D11_BIND_RENDER_TARGET) {
				Check(device->CreateRenderTargetView(texture.Get(), nullptr, &rtv));
				Util::SetResourceName(rtv.Get(), "VolumetricStereoTest::Texture RTV");
			}
		}
	};

	struct Fixture
	{
		ID3D11Device* device;
		ID3D11DeviceContext* context;
		ComPtr<ID3D11VertexShader> vertex;
		ComPtr<ID3D11PixelShader> pixel;
		ComPtr<ID3D11ShaderReflection> reflection;
		ComPtr<ID3D11SamplerState> sampler;
		ComPtr<ID3D11Texture1D> repartition;
		ComPtr<ID3D11Texture3D> volume;
		ComPtr<ID3D11ShaderResourceView> repartitionView, volumeView;
		std::unique_ptr<ConstantBuffer> geometry, frame, shared;

		Fixture(ID3D11Device* a_device, ID3D11DeviceContext* a_context, bool vr, bool reverse, bool linear) :
			device(a_device), context(a_context)
		{
			auto code = Compile(vr, reverse);
			Check(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &pixel));
			Util::SetResourceName(pixel.Get(), "VolumetricStereoTest::ApplyPS");
			Check(D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(&reflection)));
			geometry = std::make_unique<ConstantBuffer>(device, reflection.Get(), "PerGeometry");
			frame = std::make_unique<ConstantBuffer>(device, reflection.Get(), "FrameBuffer::PerFrame");
			D3D11_SHADER_INPUT_BIND_DESC binding{};
			if (SUCCEEDED(reflection->GetResourceBindingDescByName("SharedData::SharedData", &binding)))
				shared = std::make_unique<ConstantBuffer>(device, reflection.Get(), "SharedData::SharedData");
			constexpr char source[] = "struct V { float4 p:SV_POSITION; float2 uv:TEXCOORD0; }; V main(uint id:SV_VertexID) { V v; v.uv=float2((id<<1)&2,id&2); v.p=float4(v.uv*float2(2,-2)+float2(-1,1),0,1); return v; }";
			Check(D3DCompile(source, sizeof(source) - 1, nullptr, nullptr, nullptr, "main", "vs_5_0", 0, 0, &code, nullptr));
			Check(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &vertex));
			Util::SetResourceName(vertex.Get(), "VolumetricStereoTest::FullscreenVS");
			D3D11_SAMPLER_DESC sampling{};
			sampling.Filter = linear ? D3D11_FILTER_MIN_MAG_MIP_LINEAR : D3D11_FILTER_MIN_MAG_MIP_POINT;
			sampling.AddressU = sampling.AddressV = sampling.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
			sampling.MaxLOD = D3D11_FLOAT32_MAX;
			Check(device->CreateSamplerState(&sampling, &sampler));
			Util::SetResourceName(sampler.Get(), "VolumetricStereoTest::WrapSampler");
			const float half = 0.5f;
			D3D11_SUBRESOURCE_DATA data{ &half, sizeof(float), sizeof(float) };
			D3D11_TEXTURE1D_DESC line{};
			line.Width = line.MipLevels = line.ArraySize = 1;
			line.Format = DXGI_FORMAT_R32_FLOAT;
			line.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			Check(device->CreateTexture1D(&line, &data, &repartition));
			Util::SetResourceName(repartition.Get(), "VolumetricStereoTest::Repartition");
			Check(device->CreateShaderResourceView(repartition.Get(), nullptr, &repartitionView));
			Util::SetResourceName(repartitionView.Get(), "VolumetricStereoTest::Repartition SRV");
			D3D11_TEXTURE3D_DESC cube{};
			cube.Width = 4;
			cube.Height = cube.Depth = cube.MipLevels = 1;
			cube.Format = DXGI_FORMAT_R32_FLOAT;
			cube.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			const std::array<float, 4> density{ 0.1f, 0.1f, vr ? 0.2f : 0.1f, vr ? 0.2f : 0.1f };
			data = { density.data(), sizeof(density), sizeof(density) };
			Check(device->CreateTexture3D(&cube, &data, &volume));
			Util::SetResourceName(volume.Get(), "VolumetricStereoTest::Volume");
			Check(device->CreateShaderResourceView(volume.Get(), nullptr, &volumeView));
			Util::SetResourceName(volumeView.Get(), "VolumetricStereoTest::Volume SRV");
		}

		void Run(bool vr, bool reverse, UINT width, UINT activeWidth, UINT height, UINT activeHeight, UINT noiseMips)
		{
			Texture output(device, width, height, D3D11_BIND_RENDER_TARGET);
			Texture readback(device, width, height, 0);
			Texture depth(device, width, height, D3D11_BIND_SHADER_RESOURCE, std::vector<float>(width * height, reverse ? 0.1f : 0.9f));
			std::vector<float> noiseValues(64);
			for (UINT i = 0; i < noiseValues.size(); ++i)
				noiseValues[i] = float(i) / 255.0f;
			Texture noise(device, 8, 8, D3D11_BIND_SHADER_RESOURCE, noiseValues, noiseMips);
			const float scaleX = float(activeWidth) / width;
			const float scaleY = float(activeHeight) / height;
			geometry->SetVariable("g_IntensityX_TemporalY", Float4{ 1, 0, 0, 0 });
			frame->SetVariable("FrameBuffer::DynamicResolutionParams1", Float4{ scaleX, scaleY, scaleX, scaleY });
			frame->SetVariable("FrameBuffer::DynamicResolutionParams2", Float4{ 1 / scaleX, 1 / scaleY, scaleX, scaleX });
			if (shared) {
				shared->SetVariable("SharedData::BufferDim", Float4{ float(width), float(height), 1.0f / width, 1.0f / height });
				shared->Bind(context, D3D11ShaderTest::Stage::Pixel);
			}
			geometry->Bind(context, D3D11ShaderTest::Stage::Pixel);
			frame->Bind(context, D3D11ShaderTest::Stage::Pixel);
			ID3D11ShaderResourceView* sources[]{ depth.srv.Get(), nullptr, volumeView.Get(), repartitionView.Get(), noise.srv.Get(), nullptr, nullptr };
			context->PSSetShaderResources(0, 7, sources);
			ID3D11SamplerState* samplers[]{ sampler.Get(), sampler.Get(), sampler.Get(), sampler.Get(), sampler.Get(), sampler.Get(), sampler.Get() };
			context->PSSetSamplers(0, 7, samplers);
			auto* target = output.rtv.Get();
			context->OMSetRenderTargets(1, &target, nullptr);
			const D3D11_VIEWPORT viewport{ 0, 0, float(activeWidth), float(activeHeight), 0, 1 };
			context->RSSetViewports(1, &viewport);
			context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
			context->VSSetShader(vertex.Get(), nullptr, 0);
			context->PSSetShader(pixel.Get(), nullptr, 0);
			context->Draw(3, 0);
			context->OMSetRenderTargets(0, nullptr, nullptr);
			context->CopyResource(readback.texture.Get(), output.texture.Get());
			D3D11_MAPPED_SUBRESOURCE mapped{};
			Check(context->Map(readback.texture.Get(), 0, D3D11_MAP_READ, 0, &mapped));
			bool matches = true;
			for (UINT y = 0; y < activeHeight; ++y) {
				const auto* row = reinterpret_cast<const float*>(static_cast<const std::byte*>(mapped.pData) + y * mapped.RowPitch);
				for (UINT x = 0; x < activeWidth; ++x) {
					const UINT localX = vr ? x % (activeWidth / 2) : x;
					const float density = vr && x >= activeWidth / 2 ? 0.2f : 0.1f;
					const float expected = density + 0.03125f * noiseValues[(y % 8) * 8 + localX % 8] - 1.0f / 128;
					const bool pixelMatches = std::isfinite(row[x]) && std::abs(row[x] - expected) < 1e-6f;
					if (!pixelMatches && matches) {
						D3D11_SAMPLER_DESC sampling{};
						sampler->GetDesc(&sampling);
						std::cerr << "VR=" << vr << " reverse=" << reverse << " filter=" << sampling.Filter
								  << " size=" << width << 'x' << height << " active=" << activeWidth << 'x' << activeHeight
								  << " noiseMips=" << noiseMips << " pixel=" << x << ',' << y
								  << " expected=" << expected << " actual=" << row[x] << '\n';
					}
					matches &= pixelMatches;
				}
			}
			context->Unmap(readback.texture.Get(), 0);
			Require(matches, vr ? "Volumetric dither differs between stereo eyes" : "Flat volumetric dither changed");
			context->ClearState();
		}
	};
}

int main()
{
	try {
		ComPtr<ID3D11Device> device;
		ComPtr<ID3D11DeviceContext> context;
		D3D_FEATURE_LEVEL level;
		Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, &level, &context));
		unsigned cases = 0;
		for (bool vr : { false, true })
			for (bool reverse : { false, true })
				for (bool linear : { false, true }) {
					Fixture fixture(device.Get(), context.Get(), vr, reverse, linear);
					for (UINT noiseMips : { 1u, 4u })
						for (const auto sizes : { std::array<UINT, 4>{ 16, 16, 8, 8 }, { 14, 14, 8, 8 }, { 24, 18, 8, 8 }, { 26, 14, 8, 8 },
								 { 3024, 3024, 8, 8 }, { 3024, 1754, 8, 8 }, { 3840, 3840, 8, 8 }, { 3840, 2228, 8, 8 },
								 { 26, 14, 18, 10 }, { 3024, 1754, 42, 24 } }) {
							fixture.Run(vr, reverse, sizes[0], sizes[1], sizes[2], sizes[3], noiseMips);
							++cases;
						}
				}
		std::cout << cases << " WARP volumetric apply cases passed: flat/VR, standard/reverse depth, native/scaled viewports, point/linear sampling, single/multiple noise mips\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
