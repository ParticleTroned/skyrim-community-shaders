#ifndef NOMINMAX
#	define NOMINMAX
#endif
#include "ShaderPackageIncludes.h"
#include "d3d11_shader_test.h"

#include <array>
#include <iostream>
#include <utility>

namespace
{
	using D3D11ShaderTest::Check;
	using D3D11ShaderTest::ConstantBuffer;
	using Microsoft::WRL::ComPtr;
	using Pair = std::array<float, 2>;
	constexpr UINT Width = 64, Height = 32;
	constexpr float OccludingGap = 16.0f;

	ComPtr<ID3DBlob> Compile(const wchar_t* file, std::vector<D3D_SHADER_MACRO> defines, const char* profile = "ps_5_0")
	{
		auto includes = PackageIncludes::AllFeatures(".");
		defines.push_back({ nullptr, nullptr });
		ComPtr<ID3DBlob> code, errors;
		const auto result = D3DCompileFromFile(file, defines.data(), &includes, "main", profile,
			D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
		if (errors)
			std::cerr << static_cast<const char*>(errors->GetBufferPointer());
		Check(result);
		return code;
	}

	struct Fixture
	{
		ComPtr<ID3D11Device> device;
		ComPtr<ID3D11DeviceContext> context;
		ComPtr<ID3D11Texture2D> target, staging, depth;
		ComPtr<ID3D11RenderTargetView> targetView;
		ComPtr<ID3D11ShaderResourceView> depthView;
		ComPtr<ID3D11VertexShader> vertex;

		Fixture()
		{
			Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context));
			const char* source = "float4 main(uint id:SV_VertexID):SV_Position { float2 p=float2((id<<1)&2,id&2); return float4(p*float2(2,-2)+float2(-1,1),0,1); }";
			ComPtr<ID3DBlob> code;
			Check(D3DCompile(source, std::strlen(source), nullptr, nullptr, nullptr, "main", "vs_5_0", 0, 0, &code, nullptr));
			Check(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &vertex));
			Util::SetResourceName(vertex.Get(), "FurRootTest::VS");
			D3D11_TEXTURE2D_DESC desc{};
			desc.Width = desc.Height = 2;
			desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
			desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
			desc.BindFlags = D3D11_BIND_RENDER_TARGET;
			Check(device->CreateTexture2D(&desc, nullptr, &target));
			Util::SetResourceName(target.Get(), "FurRootTest::Target");
			Check(device->CreateRenderTargetView(target.Get(), nullptr, &targetView));
			Util::SetResourceName(targetView.Get(), "FurRootTest::Target RTV");
			desc.BindFlags = 0;
			desc.Usage = D3D11_USAGE_STAGING;
			desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			Check(device->CreateTexture2D(&desc, nullptr, &staging));
			Util::SetResourceName(staging.Get(), "FurRootTest::Readback");
			desc.Width = Width;
			desc.Height = Height;
			desc.Format = DXGI_FORMAT_R32_FLOAT;
			desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			desc.Usage = D3D11_USAGE_DEFAULT;
			desc.CPUAccessFlags = 0;
			Check(device->CreateTexture2D(&desc, nullptr, &depth));
			Util::SetResourceName(depth.Get(), "FurRootTest::Depth");
			Check(device->CreateShaderResourceView(depth.Get(), nullptr, &depthView));
			Util::SetResourceName(depthView.Get(), "FurRootTest::Depth SRV");
		}

		void CheckCoverage(bool expected, const char* failure = "Fur root coverage disagrees with planar clothing occlusion")
		{
			context->Draw(3, 0);
			context->CopyResource(staging.Get(), target.Get());
			D3D11_MAPPED_SUBRESOURCE mapped{};
			Check(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
			bool matches = true;
			for (UINT y = 0; y < 2; ++y) {
				const auto* row = reinterpret_cast<const float*>(static_cast<const std::byte*>(mapped.pData) + y * mapped.RowPitch);
				for (UINT x = 0; x < 2; ++x)
					matches &= row[x * 4] == float(expected) && row[x * 4 + 3] == 1;
			}
			context->Unmap(staging.Get(), 0);
			if (!matches)
				throw std::runtime_error(failure);
		}
	};

	void CheckRoots(Fixture& test, bool vr, bool reverse)
	{
		std::vector<D3D_SHADER_MACRO> defines{ { "PSHADER", "1" } };
		if (vr)
			defines.push_back({ "VR", "1" });
		if (reverse)
			defines.push_back({ "REVERSE_Z", "1" });
		auto code = Compile(L"tests/shaders/FurRootOcclusionTest.hlsl", defines);
		ComPtr<ID3D11PixelShader> pixel;
		Check(test.device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &pixel));
		Util::SetResourceName(pixel.Get(), "FurRootTest::PS");
		ComPtr<ID3D11ShaderReflection> reflection;
		Check(D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(&reflection)));
		ConstantBuffer cases(test.device.Get(), reflection.Get(), "Cases");
		ConstantBuffer fur(test.device.Get(), reflection.Get(), "FurShells::FurShellData");
		ConstantBuffer shared(test.device.Get(), reflection.Get(), "SharedData::SharedData");
		ConstantBuffer frame(test.device.Get(), reflection.Get(), "FrameBuffer::PerFrame");
		auto setResolution = [&](float scale) {
			frame.SetVariable("FrameBuffer::DynamicResolutionParams1", std::array{ scale, scale, scale, scale });
			frame.SetVariable("FrameBuffer::DynamicResolutionParams2", std::array{ 1.0f / scale, 1.0f / scale, scale, scale });
			frame.Bind(test.context.Get(), D3D11ShaderTest::Stage::Pixel);
		};
		shared.SetVariable("SharedData::CameraData", std::array{ 1.0f, 0.0f, 1.0f, 1.0f });
		shared.Bind(test.context.Get(), D3D11ShaderTest::Stage::Pixel);
		cases.SetVariable("TextureSize", Pair{ Width, Height });
		test.context->OMSetRenderTargets(1, test.targetView.GetAddressOf(), nullptr);
		const D3D11_VIEWPORT viewport{ 0, 0, 2, 2, 0, 1 };
		test.context->RSSetViewports(1, &viewport);
		test.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		test.context->VSSetShader(test.vertex.Get(), nullptr, 0);
		test.context->PSSetShader(pixel.Get(), nullptr, 0);
		test.context->PSSetShaderResources(125, 1, test.depthView.GetAddressOf());
		for (float scale : { 1.0f, 0.5f, 0.67f })
			for (UINT eye = 0; eye < (vr ? 2u : 1u); ++eye)
				for (Pair gradient : { Pair{ 2.0f, 0.5f }, Pair{ 0.0f, 0.0f } })
					for (float gap : { 0.0f, 1.0f, -1.0f, OccludingGap }) {
						std::array<float, Width * Height> depths{};
						for (UINT y = 0; y < Height; ++y)
							for (UINT x = 0; x < Width; ++x) {
								float z = 100.0f + (float(x) + 0.5f) * gradient[0] + (float(y) + 0.5f) * gradient[1] - gap;
								if (vr && (x >= UINT(Width * scale) / 2) != (eye != 0))
									z = 1.0f;
								depths[y * Width + x] = reverse ? 1.0f / z : 1.0f - 1.0f / z;
							}
						test.context->UpdateSubresource(test.depth.Get(), 0, nullptr, depths.data(), Width * sizeof(float), 0);
						setResolution(scale);
						cases.SetVariable("Eye", eye);
						cases.SetVariable("DepthGradient", gradient);
						cases.SetVariable("TexelStep", Pair{ 1, 1 });
						for (float offset : { 0.0f, 0.45f, -0.45f }) {
							cases.SetVariable("TexelOrigin", Pair{ float(eye) * Width * scale * 0.5f + 4.0f + offset, 4.0f + offset });
							for (float sign : { 1.0f, -1.0f, 0.0f })
								for (float enabled : { 1.0f, 0.0f }) {
									cases.SetVariable("RootSign", sign);
									cases.Bind(test.context.Get(), D3D11ShaderTest::Stage::Pixel);
									fur.SetVariable("FurShells::RootTest", enabled);
									fur.Bind(test.context.Get(), D3D11ShaderTest::Stage::Pixel);
									test.CheckCoverage(gap > 0 && sign > 0 && enabled > 0);
								}
						}
						cases.SetVariable("RootSign", 1.0f);
						fur.SetVariable("FurShells::RootTest", 1.0f);
						fur.Bind(test.context.Get(), D3D11ShaderTest::Stage::Pixel);
						if (gradient[0] == 0) {
							cases.SetVariable("TexelStep", Pair{ 0, 0 });
							const float eyeWidth = Width * scale / (vr ? 2.0f : 1.0f);
							for (Pair edge : { Pair{ eye * eyeWidth, 0 }, Pair{ (eye + 1) * eyeWidth, Height * scale } }) {
								cases.SetVariable("TexelOrigin", edge);
								cases.Bind(test.context.Get(), D3D11ShaderTest::Stage::Pixel);
								test.CheckCoverage(gap > 0);
							}
							cases.SetVariable("TexelOrigin", Pair{ eye * eyeWidth - 1, 4 });
							cases.Bind(test.context.Get(), D3D11ShaderTest::Stage::Pixel);
							test.CheckCoverage(false);
						} else {
							cases.SetVariable("TexelStep", Pair{ 3, 3 });
							cases.SetVariable("TexelOrigin", Pair{ eye * Width * scale * 0.5f + 4, 4 });
							cases.Bind(test.context.Get(), D3D11ShaderTest::Stage::Pixel);
							test.CheckCoverage(gap == OccludingGap);
						}
						if (gradient[0] != 0 && gap > 0) {
							struct Mapping
							{
								Pair step, shear;
							};
							for (const auto& mapping : {
									 Mapping{ { 4, 0.25f }, { 0, 0 } }, Mapping{ { 0.25f, 4 }, { 0, 0 } },
									 Mapping{ { 1, 1 }, { 3, 0 } }, Mapping{ { 1, 1 }, { 0, 3 } },
									 Mapping{ { -1, 1 }, { 0, 0 } }, Mapping{ { 1, -1 }, { 0, 0 } } }) {
								cases.SetVariable("TexelStep", mapping.step);
								cases.SetVariable("TexelShear", mapping.shear);
								cases.Bind(test.context.Get(), D3D11ShaderTest::Stage::Pixel);
								try {
									test.CheckCoverage(gap == OccludingGap, "Unstable root mapping must use conservative depth rejection");
								} catch (const std::exception&) {
									std::cerr << "VR=" << vr << " reverse=" << reverse << " scale=" << scale << " eye=" << eye << " gap=" << gap
											  << " step=" << mapping.step[0] << ',' << mapping.step[1] << " shear=" << mapping.shear[0] << ',' << mapping.shear[1] << '\n';
									throw;
								}
							}
							cases.SetVariable("TexelShear", Pair{ 0, 0 });
						}
					}
		if (vr) {
			cases.SetVariable("Eye", 0u);
			cases.SetVariable("TexelStep", Pair{ 1, 1 });
			cases.SetVariable("DepthGradient", Pair{ 2, 0.5f });
			for (float scale : { 1.0f, 0.5f, 0.67f })
				for (float gap : { 0.0f, 1.0f }) {
					std::array<float, Width * Height> depths{};
					for (UINT y = 0; y < Height; ++y)
						for (UINT x = 0; x < Width; ++x) {
							const float eyeOffset = x >= UINT(Width * scale) / 2 ? Width * scale * 0.5f : 0.0f;
							const float z = 100.0f + (float(x) + 0.5f - eyeOffset) * 2.0f + (float(y) + 0.5f) * 0.5f - gap;
							depths[y * Width + x] = reverse ? 1.0f / z : 1.0f - 1.0f / z;
						}
					test.context->UpdateSubresource(test.depth.Get(), 0, nullptr, depths.data(), Width * sizeof(float), 0);
					setResolution(scale);
					for (UINT boundary : { 1u, 2u })
						for (float offset : { 0.0f, 0.45f, -0.45f }) {
							cases.SetVariable("EyeBoundary", boundary);
							cases.SetVariable("TexelOrigin", Pair{ 4 + offset, 4 + offset });
							cases.Bind(test.context.Get(), D3D11ShaderTest::Stage::Pixel);
							test.CheckCoverage(gap > 0, "Eye selection must not contaminate root UV derivatives");
						}
				}
			cases.SetVariable("EyeBoundary", 0u);
		}
		// A projected plane is affine in reciprocal depth, including at grazing angles.
		cases.SetVariable("Perspective", 1u);
		cases.SetVariable("RootSign", 1.0f);
		cases.SetVariable("TexelStep", Pair{ 1, 1 });
		fur.SetVariable("FurShells::RootTest", 1.0f);
		fur.Bind(test.context.Get(), D3D11ShaderTest::Stage::Pixel);
		const Pair gradient{ 0, -0.004f };
		cases.SetVariable("DepthGradient", gradient);
		std::array<float, Width * Height> depths{};
		for (UINT y = 0; y < Height; ++y)
			for (UINT x = 0; x < Width; ++x) {
				const float inverseDepth = std::max(0.04f + (float(x) + 0.5f) * gradient[0] + (float(y) + 0.5f) * gradient[1], 1e-6f);
				depths[y * Width + x] = reverse ? inverseDepth : 1.0f - inverseDepth;
			}
		test.context->UpdateSubresource(test.depth.Get(), 0, nullptr, depths.data(), Width * sizeof(float), 0);
		for (float scale : { 1.0f, 0.5f, 0.67f })
			for (UINT eye = 0; eye < (vr ? 2u : 1u); ++eye) {
				setResolution(scale);
				cases.SetVariable("Eye", eye);
				for (float offset : { 0.0f, 0.2f, -0.2f }) {
					cases.SetVariable("TexelOrigin", Pair{ (vr ? eye * Width * scale * 0.5f : 0) + 8 + offset, 8 + offset });
					cases.Bind(test.context.Get(), D3D11ShaderTest::Stage::Pixel);
					test.CheckCoverage(false);
				}
			}
	}

	void CheckLighting()
	{
		for (bool vr : { false, true })
			for (bool reverse : { false, true })
				for (bool deferred : { false, true })
					for (bool pbr : { false, true })
						for (const char* material : { "SKINNED", "MODELSPACENORMALS" })
							for (const auto [stage, depth] : { std::pair{ "VSHADER", false }, std::pair{ "PSHADER", false }, std::pair{ "PSHADER", true } }) {
								std::vector<D3D_SHADER_MACRO> defines{ { stage, "1" }, { "FUR_SHELLS", "1" }, { material, "1" }, { "DO_ALPHA_TEST", "1" } };
								if (depth)
									defines.push_back({ "FUR_SHELLS_DEPTH", "1" });
								if (pbr)
									defines.push_back({ "TRUE_PBR", "1" });
								if (vr)
									defines.push_back({ "VR", "1" });
								if (reverse)
									defines.push_back({ "REVERSE_Z", "1" });
								if (deferred)
									defines.push_back({ "DEFERRED", "1" });
								Compile(L"package/Shaders/Lighting.hlsl", defines, stage[0] == 'V' ? "vs_5_0" : "ps_5_0");
							}
		std::cout << "96 fur lighting and depth permutations compiled\n";
	}
}

int main()
{
	try {
		Fixture test;
		for (bool vr : { false, true })
			for (bool reverse : { false, true }) {
				CheckRoots(test, vr, reverse);
				std::cout << "Fur root GPU checks passed: VR=" << vr << " reverse=" << reverse << '\n';
			}
		CheckLighting();
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
