#ifndef NOMINMAX
#	define NOMINMAX
#endif
#include "ShaderPackageIncludes.h"
#include "d3d11_shader_test.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

namespace
{
	using D3D11ShaderTest::Check;
	using D3D11ShaderTest::ConstantBuffer;
	template <class T>
	using ComPtr = Microsoft::WRL::ComPtr<T>;
	using Color = std::array<float, 4>;
	constexpr UINT Width = 80, Height = 40;

	void Require(bool value, const char* message)
	{
		if (!value)
			throw std::runtime_error(message);
	}

	ComPtr<ID3DBlob> Compile(UINT scale, bool vr, bool reverse, bool gi, bool harness)
	{
		std::vector<D3D_SHADER_MACRO> defines{ { "CSHADER", "1" }, { "TEMPORAL_DENOISER", "1" } };
		if (gi)
			defines.push_back({ "GI", "1" });
		if (scale != 1)
			defines.push_back({ scale == 2 ? "HALF_RES" : "QUARTER_RES", "1" });
		if (vr)
			defines.push_back({ "VR", "1" });
		if (reverse)
			defines.push_back({ "REVERSE_Z", "1" });
		defines.push_back({ nullptr, nullptr });
		auto includes = PackageIncludes::AllFeatures(".");
		const char* source = R"(
#define main RadianceDisoccMain
#include "ScreenSpaceGI/radianceDisocc.cs.hlsl"
#undef main
cbuffer TestInput : register(b0) { uint2 Pixel; uint Eye; };
RWStructuredBuffer<float4> Result : register(u6);
[numthreads(1, 1, 1)] void main() {
    Result[0] = float4(LoadSurfaceRadiance(Pixel, Eye), 1);
}
)";
		ComPtr<ID3DBlob> code, errors;
		const UINT flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3;
		const auto result = harness ?
		                        D3DCompile(source, std::strlen(source), "ssgi-radiance-test", defines.data(), &includes, "main", "cs_5_0", flags, 0, &code, &errors) :
		                        D3DCompileFromFile(L"features/Screen Space GI/Shaders/ScreenSpaceGI/radianceDisocc.cs.hlsl", defines.data(), &includes, "main", "cs_5_0", flags, 0, &code, &errors);
		if (errors)
			std::cerr << static_cast<const char*>(errors->GetBufferPointer());
		Check(result);
		return code;
	}

	void CheckProductionBindings(UINT scale, bool vr, bool reverse, bool gi)
	{
		auto code = Compile(scale, vr, reverse, gi, false);
		ComPtr<ID3D11ShaderReflection> reflection;
		Check(D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(&reflection)));
		D3D11_SHADER_INPUT_BIND_DESC desc{};
		const bool hasDepth = SUCCEEDED(reflection->GetResourceBindingDescByName("srcNDCDepth", &desc));
		Require(hasDepth == gi, "Raw scene depth must be compiled out of AO-only shaders");
		if (gi)
			Require(desc.BindPoint == 10 && desc.Type == D3D_SIT_TEXTURE, "GI raw depth must occupy t10");
	}

	void CheckCompositeBindings(bool vr, bool aoOnly, bool specular)
	{
		std::vector<D3D_SHADER_MACRO> defines{ { "CSHADER", "1" }, { "SSGI", "1" }, { "DYNAMIC_CUBEMAPS", "1" } };
		if (vr)
			defines.push_back({ "VR", "1" });
		if (aoOnly)
			defines.push_back({ "SSGI_AO_ONLY", "1" });
		if (specular)
			defines.push_back({ "SSGI_SPECULAR", "1" });
		defines.push_back({ nullptr, nullptr });
		auto includes = PackageIncludes::AllFeatures(".");
		ComPtr<ID3DBlob> code, errors;
		const auto result = D3DCompileFromFile(L"package/Shaders/DeferredCompositeCS.hlsl", defines.data(), &includes, "main", "cs_5_0",
			D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
		if (errors)
			std::cerr << static_cast<const char*>(errors->GetBufferPointer());
		Check(result);
		ComPtr<ID3D11ShaderReflection> reflection;
		Check(D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(&reflection)));
		for (const auto& entry : { std::pair{ "SsgiAoTexture", 10u }, std::pair{ "SsgiYTexture", 11u },
				 std::pair{ "SsgiCoCgTexture", 12u }, std::pair{ "SsgiSpecularTexture", 13u } }) {
			D3D11_SHADER_INPUT_BIND_DESC binding{};
			const bool present = SUCCEEDED(reflection->GetResourceBindingDescByName(entry.first, &binding));
			const bool required = entry.second == 10 || (!aoOnly && (entry.second != 13 || specular));
			Require(present == required, "Composite GI bindings must follow the resource profile while retaining AO");
			if (present)
				Require(binding.BindPoint == entry.second && binding.Type == D3D_SIT_TEXTURE, "Composite resource slot differs from its CPU binding");
		}
	}

	struct Fixture
	{
		ComPtr<ID3D11Device> device;
		ComPtr<ID3D11DeviceContext> context;
		ComPtr<ID3D11Texture2D> colors, depths;
		ComPtr<ID3D11ShaderResourceView> colorView, depthView;
		ComPtr<ID3D11Buffer> output, readback;
		ComPtr<ID3D11UnorderedAccessView> outputView;
		std::array<ComPtr<ID3D11SamplerState>, 2> samplers;

		Fixture()
		{
			Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
				D3D11_SDK_VERSION, &device, nullptr, &context));
			D3D11_TEXTURE2D_DESC desc{};
			desc.Width = Width;
			desc.Height = Height;
			desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
			desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
			desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			Check(device->CreateTexture2D(&desc, nullptr, &colors));
			Util::SetResourceName(colors.Get(), "SSGIRadianceTest::Color");
			Check(device->CreateShaderResourceView(colors.Get(), nullptr, &colorView));
			Util::SetResourceName(colorView.Get(), "SSGIRadianceTest::Color SRV");
			desc.Format = DXGI_FORMAT_R32_FLOAT;
			Check(device->CreateTexture2D(&desc, nullptr, &depths));
			Util::SetResourceName(depths.Get(), "SSGIRadianceTest::Depth");
			Check(device->CreateShaderResourceView(depths.Get(), nullptr, &depthView));
			Util::SetResourceName(depthView.Get(), "SSGIRadianceTest::Depth SRV");
			D3D11_BUFFER_DESC buffer{};
			buffer.ByteWidth = buffer.StructureByteStride = sizeof(Color);
			buffer.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
			buffer.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
			Check(device->CreateBuffer(&buffer, nullptr, &output));
			Util::SetResourceName(output.Get(), "SSGIRadianceTest::Output");
			Check(device->CreateUnorderedAccessView(output.Get(), nullptr, &outputView));
			Util::SetResourceName(outputView.Get(), "SSGIRadianceTest::Output UAV");
			buffer.BindFlags = buffer.MiscFlags = 0;
			buffer.StructureByteStride = 0;
			buffer.Usage = D3D11_USAGE_STAGING;
			buffer.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			Check(device->CreateBuffer(&buffer, nullptr, &readback));
			Util::SetResourceName(readback.Get(), "SSGIRadianceTest::Readback");
			for (UINT i = 0; i < samplers.size(); ++i) {
				D3D11_SAMPLER_DESC sampler{};
				sampler.Filter = i ? D3D11_FILTER_MIN_MAG_MIP_LINEAR : D3D11_FILTER_MIN_MAG_MIP_POINT;
				sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
				sampler.MaxLOD = D3D11_FLOAT32_MAX;
				Check(device->CreateSamplerState(&sampler, &samplers[i]));
				Util::SetResourceName(samplers[i].Get(), "SSGIRadianceTest::Sampler%u", i);
			}
		}

		void CheckCase(ID3D11ComputeShader* shader, ConstantBuffer& input, ConstantBuffer* constants,
			UINT scale, bool vr, bool reverse, UINT width, UINT height, std::array<UINT, 2> pixel, UINT mask, bool invalidSky, bool invalidDepth = false)
		{
			context->ClearState();
			const UINT split = width / 2;
			const UINT eye = vr && (pixel[0] + 0.5f) * scale >= width * 0.5f ? 1u : 0u;
			std::vector<Color> rgb(Width * Height);
			std::vector<float> z(Width * Height);
			for (UINT y = 0; y < Height; ++y)
				for (UINT x = 0; x < Width; ++x) {
					const bool surface = (mask & (1u << ((x & 1u) + 2 * (y & 1u)))) != 0;
					const bool active = x < width && y < height;
					z[y * Width + x] = !active || surface ? 0.5f : (reverse ? 0.0f : 1.0f);
					if (active && !surface && invalidDepth) {
						const float invalid[] = { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
							-std::numeric_limits<float>::infinity(), -0.5f };
						z[y * Width + x] = invalid[x % 4];
					}
					const float sky = invalidSky ? std::numeric_limits<float>::infinity() : 10000.0f;
					rgb[y * Width + x] = active ?
					                         (surface ? Color{ 1.0f + x % 7, 2.0f + y % 5, x >= split ? 31.0f : 3.0f, 1 } : Color{ sky, sky, sky, 1 }) :
					                         Color{ 50000, 50000, 50000, 1 };
				}
			context->UpdateSubresource(colors.Get(), 0, nullptr, rgb.data(), Width * sizeof(Color), 0);
			context->UpdateSubresource(depths.Get(), 0, nullptr, z.data(), Width * sizeof(float), 0);
			Color expected{};
			UINT count = 0;
			const int minX = vr && eye ? static_cast<int>(split) : 0;
			const int maxX = vr && !eye ? static_cast<int>(split) - 1 : static_cast<int>(width) - 1;
			const int left = static_cast<int>(std::floor((pixel[0] + 0.5f) * scale - 0.5f));
			const int top = static_cast<int>(std::floor((pixel[1] + 0.5f) * scale - 0.5f));
			const int taps = scale == 1 ? 1 : 2;
			for (int dy = 0; dy < taps; ++dy)
				for (int dx = 0; dx < taps; ++dx) {
					const int x = std::clamp(left + dx, minX, maxX);
					const int y = std::clamp(top + dy, 0, static_cast<int>(height) - 1);
					if (z[y * Width + x] == 0.5f) {
						for (UINT c = 0; c < 3; ++c)
							expected[c] += rgb[y * Width + x][c];
						++count;
					}
				}
			for (UINT c = 0; c < 3; ++c)
				expected[c] /= std::max(count, 1u);
			input.SetVariable("Pixel", pixel);
			input.SetVariable("Eye", eye);
			input.Bind(context.Get());
			if (constants) {
				constants->SetVariable("FrameDim", std::array{ float(width), float(height) });
				constants->SetVariable("RcpTexDim", std::array{ 1.0f / Width, 1.0f / Height });
				constants->Bind(context.Get());
			}
			auto* color = colorView.Get();
			auto* depth = depthView.Get();
			auto* target = outputView.Get();
			ID3D11SamplerState* rawSamplers[] = { samplers[0].Get(), samplers[1].Get() };
			context->CSSetShaderResources(0, 1, &color);
			context->CSSetShaderResources(10, 1, &depth);
			context->CSSetSamplers(0, 2, rawSamplers);
			context->CSSetUnorderedAccessViews(6, 1, &target, nullptr);
			context->CSSetShader(shader, nullptr, 0);
			context->Dispatch(1, 1, 1);
			context->ClearState();
			context->CopyResource(readback.Get(), output.Get());
			D3D11_MAPPED_SUBRESOURCE mapped{};
			Check(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped));
			Color actual;
			std::memcpy(actual.data(), mapped.pData, sizeof(actual));
			context->Unmap(readback.Get(), 0);
			for (UINT c = 0; c < 3; ++c)
				Require(std::isfinite(actual[c]) && std::abs(actual[c] - expected[c]) < 0.01f,
					"Surface radiance must exclude sky, padding and the other eye without darkening valid taps");
		}
	};
}

int main()
{
	try {
		Fixture fixture;
		unsigned checked = 0;
		for (bool vr : { false, true })
			for (bool aoOnly : { false, true })
				for (bool specular : { false, true })
					CheckCompositeBindings(vr, aoOnly, specular);
		for (UINT scale : { 1u, 2u, 4u })
			for (bool vr : { false, true })
				for (bool reverse : { false, true }) {
					for (bool gi : { false, true })
						CheckProductionBindings(scale, vr, reverse, gi);
					auto code = Compile(scale, vr, reverse, true, true);
					ComPtr<ID3D11ComputeShader> shader;
					Check(fixture.device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader));
					Util::SetResourceName(shader.Get(), "SSGIRadianceTest::CS");
					ComPtr<ID3D11ShaderReflection> reflection;
					Check(D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(&reflection)));
					ConstantBuffer input(fixture.device.Get(), reflection.Get(), "TestInput");
					std::unique_ptr<ConstantBuffer> constants;
					if (scale != 1)
						constants = std::make_unique<ConstantBuffer>(fixture.device.Get(), reflection.Get(), "SSGICB");
					for (UINT mask = 0; mask < 16; ++mask) {
						fixture.CheckCase(shader.Get(), input, constants.get(), scale, vr, reverse, 32, 16, { 1, 1 }, mask, (mask & 1u) != 0);
						++checked;
					}
					fixture.CheckCase(shader.Get(), input, constants.get(), scale, vr, reverse, 32, 16, { 1, 1 }, 5, true, true);
					++checked;
					for (const auto size : { std::array{ 30u, 15u }, { 29u, 13u }, { 7u, 5u } }) {
						const UINT width = size[0] / scale, height = size[1] / scale;
						for (const auto pixel : { std::array{ 0u, 0u }, { width / 2, height / 2 }, { width - 1, height - 1 } })
							for (UINT mask : { 0u, 5u, 15u }) {
								fixture.CheckCase(shader.Get(), input, constants.get(), scale, vr, reverse, size[0], size[1], pixel, mask, true);
								++checked;
							}
					}
				}
		std::cout << "Passed " << checked << " radiance cases, 24 radiance and 8 composite permutations\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
