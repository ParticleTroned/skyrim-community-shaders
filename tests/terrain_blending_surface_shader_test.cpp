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

	ComPtr<ID3DBlob> Compile(bool vr, bool reverse, const char* source, std::span<const char* const> features = {})
	{
		std::vector<D3D_SHADER_MACRO> defines{ { source ? "CSHADER" : "PSHADER", "1" } };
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
		                           D3DCompile(source, std::strlen(source), "terrain-surface-test", defines.data(), &includes, "main", "cs_5_0", flags, 0, &code, &errors) :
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
			{ "DEFERRED", "TERRAIN_BLENDING", "LIGHT_LIMIT_FIX", "TRUE_PBR" }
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
}

int main()
{
	try {
		for (bool vr : { false, true })
			for (bool reverse : { false, true }) {
				CheckSurfaceDepth(vr, reverse);
				CheckLightingPermutations(vr, reverse);
			}
		std::cout << "Terrain surface depth, strength and lighting permutation checks passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
