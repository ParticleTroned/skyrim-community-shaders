#ifndef NOMINMAX
#	define NOMINMAX
#endif
#include "ShaderPackageIncludes.h"
#include "d3d11_shader_test.h"

#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <span>
#include <stdexcept>
#include <vector>

namespace
{
	using D3D11ShaderTest::Check;
	using D3D11ShaderTest::ConstantBuffer;
	using Microsoft::WRL::ComPtr;
	using Pixel = std::array<float, 4>;

	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}

	ComPtr<ID3DBlob> Compile(bool vr, bool reverse, const char* source, std::span<const char* const> features = {}, const char* profile = "cs_5_0")
	{
		const char* target = source ? profile : "ps_5_0";
		const char* stage = target[0] == 'v' ? "VSHADER" : target[0] == 'p' ? "PSHADER" :
		                                                                      "CSHADER";
		std::vector<D3D_SHADER_MACRO> defines{ { stage, "1" } };
		if (vr)
			defines.push_back({ "VR", "1" });
		if (reverse)
			defines.push_back({ "REVERSE_Z", "1" });
		for (const char* feature : features)
			defines.push_back({ feature, "1" });
		defines.push_back({ nullptr, nullptr });
		auto includes = PackageIncludes::AllFeatures(".");
		ComPtr<ID3DBlob> code, errors;
		const UINT flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3;
		const HRESULT result = source ?
		                           D3DCompile(source, std::strlen(source), "terrain-surface-test", defines.data(), &includes, "main", target, flags, 0, &code, &errors) :
		                           D3DCompileFromFile(L"package/Shaders/Lighting.hlsl", defines.data(), &includes, "main", "ps_5_0", flags, 0, &code, &errors);
		if (errors)
			std::cerr << static_cast<const char*>(errors->GetBufferPointer());
		Check(result);
		return code;
	}

	void CheckLightingPermutations(bool vr, bool reverse)
	{
		const std::vector<std::vector<const char*>> variants{
			{ "DEFERRED", "TERRAIN_BLENDING" },
			{ "DEFERRED", "LIGHT_LIMIT_FIX" },
			{ "TERRAIN_BLENDING", "LIGHT_LIMIT_FIX" },
			{ "DEFERRED", "TERRAIN_BLENDING", "LIGHT_LIMIT_FIX" },
			{ "DEFERRED", "TERRAIN_BLENDING", "LIGHT_LIMIT_FIX", "LANDSCAPE" },
			{ "DEFERRED", "TERRAIN_BLENDING", "LIGHT_LIMIT_FIX", "TREE_ANIM", "SNOW_COVER", "PROJECTED_UV", "SNOW" },
			{ "DEFERRED", "TERRAIN_BLENDING", "LIGHT_LIMIT_FIX", "TRUE_PBR" },
			{ "DEFERRED", "TERRAIN_BLENDING", "LANDSCAPE", "WETTERNESS", "DYNAMIC_CUBEMAPS" },
			{ "DEFERRED", "TERRAIN_BLENDING", "LANDSCAPE", "WETTERNESS", "DYNAMIC_CUBEMAPS", "TRUE_PBR" }
		};
		for (const auto& features : variants)
			Compile(vr, reverse, nullptr, features);
	}

	void CheckSurfaceDepth(bool vr, bool reverse)
	{
		const char* source = R"(
#include "TerrainBlending/Surface.hlsli"
cbuffer TestInput : register(b0) { float RawDepth; float ViewDepth; float Strength; };
RWStructuredBuffer<float4> Result : register(u0);
[numthreads(1, 1, 1)] void main() {
    float buried = TerrainBlending::GetBuriedDepth(RawDepth, ViewDepth);
    Result[0] = float4(buried, TerrainBlending::GetObjectNormalBlend(buried, Strength), 0, 0);
}
)";
		auto code = Compile(vr, reverse, source);
		ComPtr<ID3D11Device> device;
		ComPtr<ID3D11DeviceContext> context;
		Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context));
		ComPtr<ID3D11ComputeShader> shader;
		Check(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader));
		Util::SetResourceName(shader.Get(), "TerrainSurfaceTest::CS");
		ComPtr<ID3D11ShaderReflection> reflection;
		Check(D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(&reflection)));
		ConstantBuffer input(device.Get(), reflection.Get(), "TestInput");
		ConstantBuffer shared(device.Get(), reflection.Get(), "SharedData::SharedData");
		shared.SetVariable("SharedData::CameraData", Pixel{ 100000, 15, 99985, 1500000 });
		shared.Bind(context.Get());

		D3D11_BUFFER_DESC desc{};
		desc.ByteWidth = desc.StructureByteStride = sizeof(Pixel);
		desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
		desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		ComPtr<ID3D11Buffer> result, staging;
		Check(device->CreateBuffer(&desc, nullptr, &result));
		Util::SetResourceName(result.Get(), "TerrainSurfaceTest::Result");
		ComPtr<ID3D11UnorderedAccessView> output;
		Check(device->CreateUnorderedAccessView(result.Get(), nullptr, &output));
		Util::SetResourceName(output.Get(), "TerrainSurfaceTest::Result UAV");
		desc.BindFlags = desc.MiscFlags = 0;
		desc.Usage = D3D11_USAGE_STAGING;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		Check(device->CreateBuffer(&desc, nullptr, &staging));
		Util::SetResourceName(staging.Get(), "TerrainSurfaceTest::Readback");
		context->CSSetShader(shader.Get(), nullptr, 0);
		auto* view = output.Get();
		context->CSSetUnorderedAccessViews(0, 1, &view, nullptr);
		auto run = [&](float raw, float z, float strength = 1.0f) {
			input.SetVariable("RawDepth", raw);
			input.SetVariable("ViewDepth", z);
			input.SetVariable("Strength", strength);
			input.Bind(context.Get());
			context->Dispatch(1, 1, 1);
			context->CopyResource(staging.Get(), result.Get());
			D3D11_MAPPED_SUBRESOURCE mapped{};
			Check(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
			Pixel pixel{};
			std::memcpy(pixel.data(), mapped.pData, sizeof(pixel));
			context->Unmap(staging.Get(), 0);
			Require(std::isfinite(pixel[0]) && std::isfinite(pixel[1]) && pixel[0] >= 0 && pixel[1] >= 0 && pixel[1] <= 1,
				"Surface correction produced an invalid result");
			return pixel;
		};
		auto encode = [reverse](double z) {
			double raw = reverse ? (1500000.0 / z - 15.0) / 99985.0 : (100000.0 - 1500000.0 / z) / 99985.0;
			return static_cast<float>(reverse ? raw : std::round(raw * 65535.0) / 65535.0);
		};
		for (float distance : { 20.0f, 100.0f, 1000.0f, 4000.0f, 10000.0f, 50000.0f }) {
			const float raw = encode(distance);
			Require(run(raw, distance)[0] == 0, "Quantization bent a surface that is not buried");
			Require(run(raw, distance - 1)[0] == 0, "Geometry in front of the surface was corrected");
		}
		const float nearRaw = encode(100);
		Require(run(nearRaw, 110, 0.5f)[1] > 0.99f, "Buried geometry was not bent toward the terrain");
		const auto flatBlend = run(nearRaw, 102, 1);
		const auto vrBlend = run(nearRaw, 102, 0.5f);
		Require(std::abs(vrBlend[1] - 2 * flatBlend[1]) < 1e-5f, "Blend strength did not track the terrain fade");
		Require((run(encode(4000), 4001)[0] > 0.5f) == reverse, "Depth tolerance does not match R32/R16 precision");
		const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
		for (float raw : { -1.0f, 2.0f, nan, inf, reverse ? 0.0f : 1.0f })
			Require(run(raw, 100)[0] == 0, "Invalid or cleared depth must leave geometry unchanged");
		for (float z : { -1.0f, 0.0f, nan, inf })
			Require(run(nearRaw, z)[0] == 0, "Invalid view depth must leave geometry unchanged");
		Require(run(nearRaw, 110, nan)[1] == 0, "Invalid strength must not corrupt normals");
		context->ClearState();
	}

	void CheckMaterialCoverage(bool vr, bool reverse, bool terrain, bool blending = true)
	{
		const char* source = R"(
#define main LightingMain
#include "Lighting.hlsl"
#undef main
PS_OUTPUT main(float4 position : SV_POSITION) {
    uint2 pixel = uint2(position.xy);
    float coverage = float(pixel.y % 16) / 15.0;
    float noise = position.x / 32.0;
    PS_OUTPUT output = (PS_OUTPUT)0;
    output.Diffuse = float4(1, 1, 1, coverage);
    output.NormalGlossiness = float4(1, 1, 1, coverage);
    output.Reflectance = float4(0.0627451, 0.0627451, 0.0627451, coverage);
    ApplyDeferredMaterialCoverage(coverage, noise, pixel.y >= 16, output.NormalGlossiness.w, output.Reflectance.w);
    return output;
}
)";
		std::vector<const char*> features{ "DEFERRED" };
		if (blending)
			features.push_back("TERRAIN_BLENDING");
		if (terrain)
			features.push_back("LANDSCAPE");
		auto code = Compile(vr, reverse, source, features, "ps_5_0");
		ComPtr<ID3D11Device> device;
		ComPtr<ID3D11DeviceContext> context;
		Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context));
		ComPtr<ID3D11PixelShader> shader;
		Check(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader));
		Util::SetResourceName(shader.Get(), "TerrainCoverageTest::PS");
		const char* triangle = R"(
float4 main(uint id : SV_VertexID) : SV_POSITION {
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
})";
		code = Compile(false, false, triangle, {}, "vs_5_0");
		ComPtr<ID3D11VertexShader> vertex;
		Check(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &vertex));
		Util::SetResourceName(vertex.Get(), "TerrainCoverageTest::VS");
		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = desc.Height = 32;
		desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
		desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
		desc.BindFlags = D3D11_BIND_RENDER_TARGET;
		std::array<ComPtr<ID3D11Texture2D>, 3> textures;
		std::array<ComPtr<ID3D11RenderTargetView>, 3> views;
		for (size_t i = 0; i < textures.size(); ++i) {
			Check(device->CreateTexture2D(&desc, nullptr, &textures[i]));
			Util::SetResourceName(textures[i].Get(), "TerrainCoverageTest::Target%u", unsigned(i));
			Check(device->CreateRenderTargetView(textures[i].Get(), nullptr, &views[i]));
			Util::SetResourceName(views[i].Get(), "TerrainCoverageTest::Target%u RTV", unsigned(i));
			const float base = i == 2 ? 0.317647f : 0.0f;
			const Pixel clear{ base, base, base, 0 };
			context->ClearRenderTargetView(views[i].Get(), clear.data());
		}
		ComPtr<ID3D11Texture2D> staging;
		desc.BindFlags = 0;
		desc.Usage = D3D11_USAGE_STAGING;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		Check(device->CreateTexture2D(&desc, nullptr, &staging));
		Util::SetResourceName(staging.Get(), "TerrainCoverageTest::Readback");
		D3D11_BLEND_DESC blendDesc{};
		blendDesc.RenderTarget[0] = { TRUE, D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD,
			D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL };
		ComPtr<ID3D11BlendState> blend;
		Check(device->CreateBlendState(&blendDesc, &blend));
		Util::SetResourceName(blend.Get(), "TerrainCoverageTest::Blend");
		const std::array<ID3D11RenderTargetView*, 6> targets{ views[0].Get(), nullptr, views[1].Get(), nullptr, nullptr, views[2].Get() };
		context->OMSetRenderTargets(UINT(targets.size()), targets.data(), nullptr);
		context->OMSetBlendState(blend.Get(), nullptr, std::numeric_limits<UINT>::max());
		context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		context->VSSetShader(vertex.Get(), nullptr, 0);
		context->PSSetShader(shader.Get(), nullptr, 0);
		const D3D11_VIEWPORT viewport{ 0, 0, 32, 32, 0, 1 };
		context->RSSetViewports(1, &viewport);
		context->Draw(3, 0);
		context->ClearState();
		std::array<std::array<Pixel, 1024>, 3> samples;
		for (size_t i = 0; i < textures.size(); ++i) {
			context->CopyResource(staging.Get(), textures[i].Get());
			D3D11_MAPPED_SUBRESOURCE mapped{};
			Check(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
			for (size_t row = 0; row < 32; ++row)
				std::memcpy(samples[i].data() + row * 32, static_cast<const char*>(mapped.pData) + row * mapped.RowPitch, 32 * sizeof(Pixel));
			context->Unmap(staging.Get(), 0);
		}
		for (size_t i = 0; i < samples[0].size(); ++i) {
			const float coverage = float((i / 32) % 16) / 15.0f;
			const float normal = samples[1][i][0];
			Require(normal == 0 || normal == 1, "Normal blending mixed two surfaces");
			const float weight = terrain && blending ? normal : coverage;
			const float expected = std::lerp(0.317647f, 0.0627451f, weight);
			for (size_t channel = 0; channel < 3; ++channel) {
				Require(std::abs(samples[0][i][channel] - coverage) < 1e-6f, "Material selection changed continuous diffuse blending");
				Require(std::abs(samples[2][i][channel] - expected) < 1e-6f, "Blended reflection does not belong to the selected terrain surface");
			}
			if (i >= 512 || coverage == 0)
				Require(normal == 0, "Additive or uncovered terrain replaced the underlying normal");
			else if (coverage == 1)
				Require(normal == 1, "Opaque terrain did not replace the underlying material");
		}
	}
}

int main()
{
	try {
		for (bool vr : { false, true })
			for (bool reverse : { false, true }) {
				CheckSurfaceDepth(vr, reverse);
				CheckMaterialCoverage(vr, reverse, false);
				CheckMaterialCoverage(vr, reverse, true);
				CheckMaterialCoverage(vr, reverse, true, false);
				CheckLightingPermutations(vr, reverse);
			}
		std::cout << "Terrain surface depth, strength, material coverage and lighting permutation checks passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
