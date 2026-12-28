#ifndef NOMINMAX
#	define NOMINMAX
#endif
#include "ShaderPackageIncludes.h"
#include "d3d11_shader_test.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

namespace
{
	using D3D11ShaderTest::Check;
	using D3D11ShaderTest::ConstantBuffer;
	template <class T>
	using ComPtr = Microsoft::WRL::ComPtr<T>;
	using Float2 = std::array<float, 2>;
	using Float4 = std::array<float, 4>;

	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}

	struct Shader
	{
		ComPtr<ID3D11ComputeShader> shader;
		ComPtr<ID3D11ShaderReflection> reflection;

		Shader(ID3D11Device* device, const char* source, std::vector<D3D_SHADER_MACRO> defines = {})
		{
			defines.insert(defines.end(), { { "COMPUTESHADER", "1" }, { "WINPC", "1" }, { "DX11", "1" }, { nullptr, nullptr } });
			auto includes = PackageIncludes::AllFeatures(".");
			ComPtr<ID3DBlob> code, errors;
			const auto result = D3DCompile(source, std::strlen(source), "ssgi-prepass-test", defines.data(), &includes,
				"main", "cs_5_0", D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
			if (errors)
				std::cerr << static_cast<const char*>(errors->GetBufferPointer());
			Check(result);
			Check(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader));
			Util::SetResourceName(shader.Get(), "SSGIPrepassTest::Shader");
			Check(D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(&reflection)));
		}
	};

	struct Texture
	{
		ComPtr<ID3D11Texture2D> texture, staging;
		ComPtr<ID3D11ShaderResourceView> source;
		std::vector<ComPtr<ID3D11UnorderedAccessView>> targets;
		UINT width, height, pixelBytes;

		Texture(ID3D11Device* device, UINT w, UINT h, DXGI_FORMAT format, UINT bytes, UINT mips, bool output, const char* name) :
			width(w), height(h), pixelBytes(bytes)
		{
			D3D11_TEXTURE2D_DESC desc{};
			desc.Width = w;
			desc.Height = h;
			desc.MipLevels = mips;
			desc.ArraySize = desc.SampleDesc.Count = 1;
			desc.Format = format;
			desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | (output ? D3D11_BIND_UNORDERED_ACCESS : 0);
			Check(device->CreateTexture2D(&desc, nullptr, &texture));
			Util::SetResourceName(texture.Get(), "SSGIPrepassTest::%s", name);
			Check(device->CreateShaderResourceView(texture.Get(), nullptr, &source));
			Util::SetResourceName(source.Get(), "SSGIPrepassTest::%s SRV", name);
			if (output) {
				targets.resize(mips);
				for (UINT mip = 0; mip < mips; ++mip) {
					D3D11_UNORDERED_ACCESS_VIEW_DESC view{};
					view.Format = format;
					view.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
					view.Texture2D.MipSlice = mip;
					Check(device->CreateUnorderedAccessView(texture.Get(), &view, &targets[mip]));
					Util::SetResourceName(targets[mip].Get(), "SSGIPrepassTest::%s Mip%u UAV", name, mip);
				}
				desc.BindFlags = 0;
				desc.Usage = D3D11_USAGE_STAGING;
				desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
				Check(device->CreateTexture2D(&desc, nullptr, &staging));
				Util::SetResourceName(staging.Get(), "SSGIPrepassTest::%s Readback", name);
			}
		}

		void Upload(ID3D11DeviceContext* context, const void* pixels)
		{
			context->UpdateSubresource(texture.Get(), 0, nullptr, pixels, width * pixelBytes, 0);
		}

		std::vector<std::byte> Read(ID3D11DeviceContext* context, UINT mip = 0)
		{
			context->ClearState();
			context->CopyResource(staging.Get(), texture.Get());
			D3D11_MAPPED_SUBRESOURCE mapped{};
			Check(context->Map(staging.Get(), mip, D3D11_MAP_READ, 0, &mapped));
			const UINT rowBytes = std::max(width >> mip, 1u) * pixelBytes;
			std::vector<std::byte> bytes(rowBytes * std::max(height >> mip, 1u));
			for (UINT y = 0; y < std::max(height >> mip, 1u); ++y)
				std::memcpy(bytes.data() + y * rowBytes, static_cast<const std::byte*>(mapped.pData) + y * mapped.RowPitch, rowBytes);
			context->Unmap(staging.Get(), mip);
			return bytes;
		}
	};

	struct Fixture
	{
		ComPtr<ID3D11Device> device;
		ComPtr<ID3D11DeviceContext> context;
		ComPtr<ID3D11SamplerState> point;

		Fixture()
		{
			Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
				D3D11_SDK_VERSION, &device, nullptr, &context));
			D3D11_SAMPLER_DESC desc{};
			desc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
			desc.AddressU = desc.AddressV = desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
			desc.MaxLOD = D3D11_FLOAT32_MAX;
			Check(device->CreateSamplerState(&desc, &point));
			Util::SetResourceName(point.Get(), "SSGIPrepassTest::PointClamp");
		}

		void Dimensions(ConstantBuffer& constants, Float2 frame, Float2 texture)
		{
			constants.SetVariable("FrameDim", frame);
			constants.SetVariable("RcpFrameDim", Float2{ 1.0f / frame[0], 1.0f / frame[1] });
			constants.SetVariable("TexDim", texture);
			constants.SetVariable("RcpTexDim", Float2{ 1.0f / texture[0], 1.0f / texture[1] });
		}
	};

	// Legacy point taps feed the same depth conversion and mip filter. All
	// threads participate in the production 8x8 reduction topology.
	constexpr auto DepthReference = R"(
#define main OptimizedMain
#include "ScreenSpaceGI/prefilterDepths.cs.hlsl"
#undef main
[numthreads(8, 8, 1)] void main(uint2 id : SV_DispatchThreadID, uint2 tid : SV_GroupThreadID) {
    uint2 pixel = id * 2;
    float2 uv = (pixel + .5) * RcpFrameDim;
    uint eye = Stereo::GetEyeIndexFromTexCoord(uv);
    float2 scale = FrameDim * RcpTexDim;
    float a = ClampDepth(srcNDCDepth.SampleLevel(samplerPointClamp, GetEyeSafeSampleUV(pixel, eye) * scale, 0));
    float b = ClampDepth(srcNDCDepth.SampleLevel(samplerPointClamp, GetEyeSafeSampleUV(pixel + uint2(1, 0), eye) * scale, 0));
    float c = ClampDepth(srcNDCDepth.SampleLevel(samplerPointClamp, GetEyeSafeSampleUV(pixel + uint2(0, 1), eye) * scale, 0));
    float d = ClampDepth(srcNDCDepth.SampleLevel(samplerPointClamp, GetEyeSafeSampleUV(pixel + uint2(1, 1), eye) * scale, 0));
    outDepth0[pixel] = a; outDepth0[pixel + uint2(1, 0)] = b;
    outDepth0[pixel + uint2(0, 1)] = c; outDepth0[pixel + uint2(1, 1)] = d;
    float value = DepthMIPFilter(a, b, c, d);
    outDepth1[id] = value;
    g_scratchDepths[tid.x][tid.y] = value;
    [unroll] for (uint mip = 2; mip <= 4; ++mip) {
        GroupMemoryBarrierWithGroupSync();
        uint stride = 1u << (mip - 1);
        if (all((tid % stride) == 0)) {
            uint halfStride = stride / 2;
            value = DepthMIPFilter(g_scratchDepths[tid.x][tid.y],
                g_scratchDepths[tid.x + halfStride][tid.y],
                g_scratchDepths[tid.x][tid.y + halfStride],
                g_scratchDepths[tid.x + halfStride][tid.y + halfStride]);
            if (mip == 2) outDepth2[id / stride] = value;
            if (mip == 3) outDepth3[id / stride] = value;
            if (mip == 4) outDepth4[id / stride] = value;
            g_scratchDepths[tid.x][tid.y] = value;
        }
    }
}
)";

	void CheckDepthMips(Fixture& fixture, bool reverse)
	{
		std::vector<D3D_SHADER_MACRO> defines{ { "VR", "1" }, { "LINEAR_FILTER", "1" } };
		if (reverse)
			defines.push_back({ "REVERSE_Z", "1" });
		Shader production(fixture.device.Get(), "#include \"ScreenSpaceGI/prefilterDepths.cs.hlsl\"", defines);
		Shader reference(fixture.device.Get(), DepthReference, defines);
		for (const auto textureSize : { std::array{ 80u, 48u, 80u, 48u }, std::array{ 79u, 47u, 79u, 47u },
				 std::array{ 80u, 48u, 40u, 48u }, std::array{ 80u, 48u, 80u, 24u } }) {
			const auto [width, height, sourceWidth, sourceHeight] = textureSize;
			Texture depth(fixture.device.Get(), sourceWidth, sourceHeight, DXGI_FORMAT_R32_FLOAT, 4, 1, false, "RawDepth");
			Texture actual(fixture.device.Get(), width, height, DXGI_FORMAT_R16_FLOAT, 2, 5, true, "DepthMips");
			Texture expected(fixture.device.Get(), width, height, DXGI_FORMAT_R16_FLOAT, 2, 5, true, "LegacyDepthMips");
			std::vector<float> samples(sourceWidth * sourceHeight);
			for (UINT y = 0; y < sourceHeight; ++y)
				for (UINT x = 0; x < sourceWidth; ++x) {
					float value = 0.05f + 0.8f * float((x * 19 + y * 7) % 97) / 96.0f;
					if ((x + y) % 13 == 0)
						value = 0.0f;  // Hidden-area mask, including interior gather taps.
					samples[y * sourceWidth + x] = reverse ? 1.0f - value : value;
				}
			depth.Upload(fixture.context.Get(), samples.data());
			for (const Float2 frame : { Float2{ float(width), float(height) }, Float2{ 70, 38 },
					 Float2{ 69, 37 }, Float2{ 70.5f, 37.5f }, Float2{ 2, 2 }, Float2{ 1, 1 } }) {
				for (bool legacy : { false, true }) {
					auto& shader = legacy ? reference : production;
					auto& output = legacy ? expected : actual;
					fixture.context->ClearState();
					ConstantBuffer constants(fixture.device.Get(), shader.reflection.Get(), "SSGICB");
					ConstantBuffer shared(fixture.device.Get(), shader.reflection.Get(), "SharedData::SharedData");
					fixture.Dimensions(constants, frame, Float2{ float(width), float(height) });
					shared.SetVariable("SharedData::CameraData", Float4{ 1.01f, 0.01f, 1, 10 });
					constants.Bind(fixture.context.Get());
					shared.Bind(fixture.context.Get());
					std::array<ID3D11UnorderedAccessView*, 5> targets;
					const float clear[]{ -1, -1, -1, -1 };
					for (UINT mip = 0; mip < 5; ++mip) {
						targets[mip] = output.targets[mip].Get();
						fixture.context->ClearUnorderedAccessViewFloat(targets[mip], clear);
					}
					auto* source = depth.source.Get();
					auto* sampler = fixture.point.Get();
					fixture.context->CSSetShaderResources(0, 1, &source);
					fixture.context->CSSetSamplers(0, 1, &sampler);
					fixture.context->CSSetUnorderedAccessViews(0, 5, targets.data(), nullptr);
					fixture.context->CSSetShader(shader.shader.Get(), nullptr, 0);
					fixture.context->Dispatch((UINT(frame[0]) + 15) / 16, (UINT(frame[1]) + 15) / 16, 1);
				}
				for (UINT mip = 0; mip < 5; ++mip)
					Require(actual.Read(fixture.context.Get(), mip) == expected.Read(fixture.context.Get(), mip),
						"VR depth gather must match legacy eye-safe point sampling at every mip, including padded groups");
			}
		}
	}

	void CheckNormalQuantization(Fixture& fixture, bool vr)
	{
		std::vector<D3D_SHADER_MACRO> defines;
		if (vr)
			defines.push_back({ "VR", "1" });
		Shader prefilter(fixture.device.Get(), "#include \"ScreenSpaceGI/prefilterNormal.cs.hlsl\"", defines);
		Shader direct(fixture.device.Get(), R"(
#define main ProductionMain
#include "ScreenSpaceGI/gi.cs.hlsl"
#undef main
Texture2D<float2> ExpectedNormal : register(t11);
RWTexture2D<float4> Result : register(u6);
[numthreads(8, 8, 1)] void main(uint2 pixel : SV_DispatchThreadID) {
    if (any(pixel >= uint2(FrameDim))) return;
    Result[pixel] = float4(LoadCurrentNormal(pixel, (pixel + .5) * RcpFrameDim), ExpectedNormal[pixel]);
}
)",
			defines);
		constexpr UINT width = 1024, height = 2;
		Texture raw(fixture.device.Get(), width, height, DXGI_FORMAT_R10G10B10A2_UNORM, 4, 1, false, "RawNormals");
		Texture filtered(fixture.device.Get(), width, height, DXGI_FORMAT_R8G8_UNORM, 2, 1, true, "QuantizedNormals");
		Texture result(fixture.device.Get(), width, height, DXGI_FORMAT_R32G32B32A32_FLOAT, 16, 1, true, "NormalComparison");
		std::array<uint32_t, width * height> pixels;
		for (UINT i = 0; i < pixels.size(); ++i)
			pixels[i] = (i % 1024) | (((i * 273 + 37) % 1024) << 10);
		raw.Upload(fixture.context.Get(), pixels.data());
		for (const Float2 frame : { Float2{ width, height }, Float2{ 1023, 1 }, Float2{ 1023.5f, 1.5f }, Float2{ 710, 2 } }) {
			fixture.context->ClearState();
			const float clear[]{ -1, -1, -1, -1 };
			fixture.context->ClearUnorderedAccessViewFloat(result.targets[0].Get(), clear);
			for (bool bypass : { false, true }) {
				auto& shader = bypass ? direct : prefilter;
				fixture.context->ClearState();
				ConstantBuffer constants(fixture.device.Get(), shader.reflection.Get(), "SSGICB");
				fixture.Dimensions(constants, frame, Float2{ width, height });
				constants.Bind(fixture.context.Get());
				auto* rawSource = raw.source.Get();
				fixture.context->CSSetShaderResources(bypass ? 1 : 0, 1, &rawSource);
				if (bypass) {
					auto* expected = filtered.source.Get();
					fixture.context->CSSetShaderResources(11, 1, &expected);
				}
				auto* target = bypass ? result.targets[0].Get() : filtered.targets[0].Get();
				auto* sampler = fixture.point.Get();
				fixture.context->CSSetSamplers(0, 1, &sampler);
				fixture.context->CSSetUnorderedAccessViews(bypass ? 6 : 0, 1, &target, nullptr);
				fixture.context->CSSetShader(shader.shader.Get(), nullptr, 0);
				const UINT groupSize = bypass ? 8 : 16;
				fixture.context->Dispatch((UINT(frame[0]) + groupSize - 1) / groupSize, 1, 1);
			}
			const auto bytes = result.Read(fixture.context.Get());
			for (UINT i = 0; i < pixels.size(); ++i) {
				Float4 values;
				std::memcpy(values.data(), bytes.data() + i * sizeof(values), sizeof(values));
				if (i % width >= UINT(frame[0]) || i / width >= UINT(frame[1])) {
					Require(values == Float4{ -1, -1, -1, -1 }, "Normal comparison must stay inside the active frame");
					continue;
				}
				for (UINT c = 0; c < 2; ++c)
					Require(std::isfinite(values[c]) && std::isfinite(values[c + 2]) &&
								std::abs(values[c] - values[c + 2]) <= std::numeric_limits<float>::epsilon() &&
								std::lround(values[c] * 255) == std::lround(values[c + 2] * 255),
						"Direct AO normals must preserve every R10-to-R8 quantization bin and its normalized value");
			}
		}
	}

	void CheckPreviousDepth(Fixture& fixture, bool vr)
	{
		std::vector<D3D_SHADER_MACRO> defines{ { "TEMPORAL_DENOISER", "1" } };
		if (vr)
			defines.push_back({ "VR", "1" });
		Shader production(fixture.device.Get(), "#include \"ScreenSpaceGI/gi.cs.hlsl\"", defines);
		Shader reference(fixture.device.Get(), R"(
Texture2D<float> Depth : register(t0);
RWTexture2D<half3> Previous : register(u4);
[numthreads(8, 8, 1)] void main(uint2 pixel : SV_DispatchThreadID) {
    Previous[pixel] = half3(Depth[pixel], .25, .75);
}
)");
		constexpr UINT width = 8, height = 2;
		Texture depth(fixture.device.Get(), width, height, DXGI_FORMAT_R32_FLOAT, 4, 1, false, "CurrentDepth");
		Texture actual(fixture.device.Get(), width, height, DXGI_FORMAT_R11G11B10_FLOAT, 4, 1, true, "PreviousDepth");
		Texture expected(fixture.device.Get(), width, height, DXGI_FORMAT_R11G11B10_FLOAT, 4, 1, true, "LegacyPreviousDepth");
		Texture ao(fixture.device.Get(), width, height, DXGI_FORMAT_R16_UNORM, 2, 1, true, "AO");
		const std::array<float, width * height> values{ 0, 1, 17.5f, 18, 123.375f, 1023, 5000, 60000,
			0, 1.01f, 17.75f, 18.5f, 123.75f, 1025, 5001, 60001 };
		depth.Upload(fixture.context.Get(), values.data());
		for (bool legacy : { false, true }) {
			fixture.context->ClearState();
			if (!legacy) {
				ConstantBuffer constants(fixture.device.Get(), production.reflection.Get(), "SSGICB");
				fixture.Dimensions(constants, Float2{ width, height }, Float2{ width, height });
				// Depth is still stored before every sample rejects GI work.
				constants.SetVariable("DepthFadeRange", Float2{ 0, .5f });
				constants.Bind(fixture.context.Get());
			}
			auto* source = depth.source.Get();
			auto* output = (legacy ? expected : actual).targets[0].Get();
			auto* aoOutput = ao.targets[0].Get();
			fixture.context->CSSetShaderResources(0, 1, &source);
			fixture.context->CSSetUnorderedAccessViews(0, 1, &aoOutput, nullptr);
			fixture.context->CSSetUnorderedAccessViews(4, 1, &output, nullptr);
			fixture.context->CSSetShader((legacy ? reference : production).shader.Get(), nullptr, 0);
			fixture.context->Dispatch(1, 1, 1);
		}
		const auto actualBytes = actual.Read(fixture.context.Get()), expectedBytes = expected.Read(fixture.context.Get());
		for (UINT i = 0; i < width * height; ++i) {
			uint32_t a, b;
			std::memcpy(&a, actualBytes.data() + i * sizeof(a), sizeof(a));
			std::memcpy(&b, expectedBytes.data() + i * sizeof(b), sizeof(b));
			Require((a & 0x7ffu) == (b & 0x7ffu) && (a & ~0x7ffu) == 0,
				"Rejected pixels must retain the R11 depth bits and initialize unused history channels");
		}
	}

	void CheckNormalBindings(Fixture& fixture)
	{
		for (bool vr : { false, true })
			for (bool gi : { false, true })
				for (UINT scale : { 1u, 2u, 4u }) {
					std::vector<D3D_SHADER_MACRO> defines{ { "TEMPORAL_DENOISER", "1" } };
					if (vr)
						defines.push_back({ "VR", "1" });
					if (gi)
						defines.push_back({ "GI", "1" });
					if (scale != 1)
						defines.push_back({ scale == 2 ? "HALF_RES" : "QUARTER_RES", "1" });
					Shader shader(fixture.device.Get(), "#include \"ScreenSpaceGI/gi.cs.hlsl\"", defines);
					D3D11_SHADER_INPUT_BIND_DESC binding{};
					const bool hasFiltered = SUCCEEDED(shader.reflection->GetResourceBindingDescByName("srcNormal", &binding));
					Require(hasFiltered == (gi || scale != 1), "Only ordinary full-resolution AO may bypass filtered normals");
					if (hasFiltered)
						Require(binding.BindPoint == 10, "Filtered normal source must retain its CPU slot");
					Require(SUCCEEDED(shader.reflection->GetResourceBindingDescByName("outPrevGeo", &binding)) && binding.BindPoint == 4,
						"Temporal AO/GI must retain its depth history output");
				}
	}
}

int main()
{
	try {
		Fixture fixture;
		CheckDepthMips(fixture, false);
		CheckDepthMips(fixture, true);
		CheckNormalQuantization(fixture, false);
		CheckNormalQuantization(fixture, true);
		CheckNormalBindings(fixture);
		CheckPreviousDepth(fixture, false);
		CheckPreviousDepth(fixture, true);
		std::cout << "SSGI prepasses: depth mips, R10/R8 quantization, native bindings and R11 history passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
