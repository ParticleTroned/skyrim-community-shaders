#define NOMINMAX
#include "ShaderPackageIncludes.h"
#include "d3d11_shader_test.h"

#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <iostream>
#include <span>
#include <stdexcept>
#include <string_view>
#include <vector>

struct float2
{
	float x = 0.0f, y = 0.0f;
};

#include "Features/Upscaling/Foveation/ExteriorPolicy.h"
#include "Features/Upscaling/MotionSharpeningPolicy.h"

namespace
{
	using D3D11ShaderTest::Check;
	using D3D11ShaderTest::ConstantBuffer;
	using Pixel = std::array<float, 4>;
	template <class T>
	using ComPtr = Microsoft::WRL::ComPtr<T>;
	constexpr UINT kEyeWidth = 9, kHeight = 7;

	void Require(bool value, const char* message)
	{
		if (!value)
			throw std::runtime_error(message);
	}

	std::vector<Pixel> DrawSharpening(ID3D11Device* device, ID3D11DeviceContext* context,
		ID3D11ComputeShader* shader, ConstantBuffer& constants, std::span<const Pixel> pixels, UINT width, UINT splitX,
		UINT height = kHeight, bool adaptive = false)
	{
		context->ClearState();
		Require(pixels.size() == size_t(width) * height, "Sharpening fixture extent mismatch");
		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = width;
		desc.Height = height;
		desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
		desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		const D3D11_SUBRESOURCE_DATA data{ pixels.data(), width * static_cast<UINT>(sizeof(Pixel)), 0 };
		ComPtr<ID3D11Texture2D> input, output, staging;
		ComPtr<ID3D11ShaderResourceView> srv;
		ComPtr<ID3D11UnorderedAccessView> uav;
		Check(device->CreateTexture2D(&desc, &data, input.GetAddressOf()));
		Util::SetResourceName(input.Get(), "SharpeningTest::Input");
		Check(device->CreateShaderResourceView(input.Get(), nullptr, srv.GetAddressOf()));
		Util::SetResourceName(srv.Get(), "SharpeningTest::Input SRV");
		desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
		Check(device->CreateTexture2D(&desc, nullptr, output.GetAddressOf()));
		Util::SetResourceName(output.Get(), "SharpeningTest::Output");
		Check(device->CreateUnorderedAccessView(output.Get(), nullptr, uav.GetAddressOf()));
		Util::SetResourceName(uav.Get(), "SharpeningTest::Output UAV");
		desc.BindFlags = 0;
		desc.Usage = D3D11_USAGE_STAGING;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		Check(device->CreateTexture2D(&desc, nullptr, staging.GetAddressOf()));
		Util::SetResourceName(staging.Get(), "SharpeningTest::Readback");
		ComPtr<ID3D11Texture2D> motion;
		ComPtr<ID3D11ShaderResourceView> motionSRV;
		if (adaptive) {
			std::vector<std::array<float, 2>> vectors(width * height);
			for (UINT y = 0; y < height; ++y)
				for (UINT x = 0; x < width; ++x)
					vectors[y * width + x] = { .005f * x, -.003f * y };
			desc.Usage = D3D11_USAGE_DEFAULT;
			desc.CPUAccessFlags = 0;
			desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			desc.Format = DXGI_FORMAT_R32G32_FLOAT;
			const D3D11_SUBRESOURCE_DATA motionData{ vectors.data(), width * static_cast<UINT>(sizeof(vectors[0])), 0 };
			Check(device->CreateTexture2D(&desc, &motionData, motion.GetAddressOf()));
			Util::SetResourceName(motion.Get(), "SharpeningTest::Motion");
			Check(device->CreateShaderResourceView(motion.Get(), nullptr, motionSRV.GetAddressOf()));
			Util::SetResourceName(motionSRV.Get(), "SharpeningTest::Motion SRV");
			constants.SetVariable("outputRect", std::array<UINT, 4>{ 0, 0, width, height });
			constants.SetVariable("motionRect", std::array<UINT, 4>{ 0, 0, width, height });
			constants.SetVariable("motionToOutputPixels", std::array<float, 2>{ float(width), float(height) });
		} else {
			constants.SetVariable("outputSplitX", splitX);
		}
		constants.Bind(context);
		ID3D11ShaderResourceView* sources[]{ srv.Get(), motionSRV.Get() };
		auto* target = uav.Get();
		context->CSSetShaderResources(0, adaptive ? 2 : 1, sources);
		context->CSSetUnorderedAccessViews(0, 1, &target, nullptr);
		context->CSSetShader(shader, nullptr, 0);
		context->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
		context->ClearState();
		context->CopyResource(staging.Get(), output.Get());
		D3D11_MAPPED_SUBRESOURCE mapped{};
		Check(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
		std::vector<Pixel> result(width * height);
		for (UINT y = 0; y < height; ++y)
			std::memcpy(result.data() + y * width, static_cast<const std::byte*>(mapped.pData) + y * mapped.RowPitch, width * sizeof(Pixel));
		context->Unmap(staging.Get(), 0);
		return result;
	}

	void CheckFixedEyeIsolation(ID3D11Device* device, ID3D11DeviceContext* context, ID3DBlob* code, bool rcas)
	{
		ComPtr<ID3D11ComputeShader> shader;
		ComPtr<ID3D11ShaderReflection> reflection;
		Check(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, shader.GetAddressOf()));
		Util::SetResourceName(shader.Get(), "SharpeningTest::Fixed CS");
		Check(D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(reflection.GetAddressOf())));
		ConstantBuffer constants(device, reflection.Get(), rcas ? "RCASConfig" : "LumaSharpenConfig");
		Require(constants.bytes.size() == 48 && constants.Offset("outputSplitX") == 8 &&
				constants.Offset("foveatedGeometry") == 16 && constants.Offset("foveatedSupport") == 32,
			"Fixed sharpening constant layout changed");
		constants.SetVariable("sharpness", 0.9f);
		if (!rcas)
			constants.SetVariable("limit", 0.75f);
		std::vector<Pixel> packed(2 * kEyeWidth * kHeight);
		for (UINT y = 0; y < kHeight; ++y)
			for (UINT x = 0; x < 2 * kEyeWidth; ++x) {
				const float value = (x < kEyeWidth ? .12f : .65f) + .01f * (x % kEyeWidth) + .007f * y;
				packed[y * 2 * kEyeWidth + x] = { value, value * .7f, value * .5f, .2f + .03f * x };
			}
		const auto isolated = DrawSharpening(device, context, shader.Get(), constants, packed, 2 * kEyeWidth, kEyeWidth);
		const auto crossed = DrawSharpening(device, context, shader.Get(), constants, packed, 2 * kEyeWidth, 0);
		bool seamDifference = false;
		for (UINT eye = 0; eye < 2; ++eye) {
			// Duplicate only the internal edge; RCAS keeps zero loads at outer texture edges.
			std::vector<Pixel> privateEye((kEyeWidth + 1) * kHeight);
			for (UINT y = 0; y < kHeight; ++y)
				for (UINT x = 0; x <= kEyeWidth; ++x) {
					const UINT sourceX = eye ? std::max(x, 1u) - 1 : std::min(x, kEyeWidth - 1);
					privateEye[y * (kEyeWidth + 1) + x] = packed[y * 2 * kEyeWidth + eye * kEyeWidth + sourceX];
				}
			const auto expected = DrawSharpening(device, context, shader.Get(), constants, privateEye, kEyeWidth + 1, 0);
			for (UINT y = 0; y < kHeight; ++y)
				for (UINT x = 0; x < kEyeWidth; ++x) {
					const auto index = y * 2 * kEyeWidth + eye * kEyeWidth + x;
					for (unsigned channel = 0; channel < 4; ++channel) {
						Require(std::isfinite(isolated[index][channel]) &&
									std::abs(isolated[index][channel] - expected[y * (kEyeWidth + 1) + x + eye][channel]) < 2e-5f,
							"Fixed sharpening crossed eyes or changed outer-edge, colour or alpha behaviour");
						if (x == (eye ? 0u : kEyeWidth - 1))
							seamDifference |= std::abs(isolated[index][channel] - crossed[index][channel]) > 1e-5f;
					}
				}
		}
		Require(seamDifference, "Eye-seam fixture did not distinguish a cross-eye sample");
	}

	void CheckFoveatedSupport(ID3D11Device* device, ID3D11DeviceContext* context, ID3DBlob* code, bool rcas, bool adaptive)
	{
		ComPtr<ID3D11ComputeShader> shader;
		ComPtr<ID3D11ShaderReflection> reflection;
		Check(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, shader.GetAddressOf()));
		Util::SetResourceName(shader.Get(), "SharpeningTest::Foveated CS");
		Check(D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(reflection.GetAddressOf())));
		ConstantBuffer constants(device, reflection.Get(), rcas ? "RCASConfig" : "LumaSharpenConfig");
		Require(constants.bytes.size() == (adaptive ? 112u : 48u) &&
					constants.Offset("foveatedGeometry") == (adaptive ? 80u : 16u) &&
					constants.Offset("foveatedSupport") == (adaptive ? 96u : 32u),
			"Foveated sharpening constant layout changed");
		constants.SetVariable("sharpness", .9f);
		if (!rcas)
			constants.SetVariable("limit", MotionSharpening::kLumaDetailLimit);
		if (adaptive) {
			constants.SetVariable("baseStrength", .6f);
			constants.SetVariable("adjustment", -.4f);
			constants.SetVariable("thresholdPixels", 2.0f);
			constants.SetVariable("strengthCap", 1.0f);
			constants.SetVariable("maximumGain", rcas ? MotionSharpening::kMaximumRCASGain : MotionSharpening::kMaximumLumaGain);
		}
		constexpr UINT width = 33, height = 29;
		std::vector<Pixel> pixels(width * height);
		for (UINT y = 0; y < height; ++y)
			for (UINT x = 0; x < width; ++x) {
				const float value = .1f + .1f * ((x + 3u * y) % 7u);
				pixels[y * width + x] = { value, .08f + .6f * value, .13f + .4f * value, .2f + .01f * x };
			}
		const auto baseline = DrawSharpening(device, context, shader.Get(), constants, pixels, width, 0, height, adaptive);
		const std::array masks{
			FoveatedExterior::Mask{ .scale = .35f },
			FoveatedExterior::Mask{ .scale = .55f, .horizontalScale = 1.6f, .offset = { -.17f, .13f } },
			FoveatedExterior::Mask{ .scale = .6f, .feather = .05f, .horizontalScale = 1.2f, .offset = { .15f, -.2f } },
			FoveatedExterior::Mask{ .scale = 1.0f, .horizontalScale = 2.0f, .offset = { -.3f, .3f } },
		};
		for (const auto& mask : masks) {
			constants.SetVariable("foveatedGeometry", Pixel{ mask.scale, mask.feather, mask.horizontalScale, 1.0f });
			constants.SetVariable("foveatedSupport", Pixel{ mask.offset.x, mask.offset.y,
				float(FoveatedExterior::kOutputSupportPadding) / width, float(FoveatedExterior::kOutputSupportPadding) / height });
			auto supportedInput = pixels;
			for (UINT y = 0; y < height; ++y)
				for (UINT x = 0; x < width; ++x)
					if (FoveatedExterior::RectIsOutsideProtectedMask(x, y, x + 1, y + 1, width, height, mask,
							FoveatedExterior::kOutputSupportPadding + FoveatedExterior::kSharpeningInputPadding))
						supportedInput[y * width + x] = {};
			const auto masked = DrawSharpening(device, context, shader.Get(), constants, supportedInput, width, 0, height, adaptive);
			unsigned retained = 0, discarded = 0;
			for (UINT y = 0; y < height; ++y)
				for (UINT x = 0; x < width; ++x) {
					const bool outside = FoveatedExterior::RectIsOutsideProtectedMask(x, y, x + 1, y + 1, width, height, mask);
					outside ? ++discarded : ++retained;
					for (unsigned channel = 0; channel < 4; ++channel) {
						const auto index = y * width + x;
						const float expected = outside ? 0.0f : baseline[index][channel];
						Require(std::isfinite(masked[index][channel]) && std::abs(masked[index][channel] - expected) < 2e-5f,
							"Foveated sharpening changed protected colour/alpha or left undefined exterior");
					}
				}
			Require(retained && discarded, "Foveated sharpening fixture must exercise both support and exterior");
		}
	}
}

int main()
{
	try {
		ComPtr<ID3D11Device> device;
		ComPtr<ID3D11DeviceContext> context;
		Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
			device.GetAddressOf(), nullptr, context.GetAddressOf()));
		const std::filesystem::path shaderRoot = "features/Upscaling/Shaders";
		PackageIncludes include("package/Shaders", shaderRoot);
		unsigned failures = 0;
		unsigned compiled = 0;
		unsigned compared = 0;
		unsigned foveatedCompared = 0;
		for (const auto* shader : { "RCAS/RCAS.hlsl", "LumaSharpen/LumaSharpen.hlsl" }) {
			for (const bool adaptive : { false, true }) {
				for (const bool vr : { false, true }) {
					for (const bool hdr : { false, true }) {
						std::vector<D3D_SHADER_MACRO> defines{ { "COMPUTESHADER", "1" }, { "WINPC", "1" }, { "DX11", "1" } };
						if (adaptive)
							defines.push_back({ "MOTION_ADAPTIVE", "1" });
						if (vr)
							defines.push_back({ "VR", "1" });
						if (hdr)
							defines.push_back({ "HDR_OUTPUT", "1" });
						defines.push_back({ nullptr, nullptr });
						const auto path = shaderRoot / "Upscaling" / shader;
						ComPtr<ID3DBlob> bytecode, errors;
						const HRESULT result = D3DCompileFromFile(path.c_str(), defines.data(), &include, "main", "cs_5_0",
							D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3,
							0, bytecode.GetAddressOf(), errors.GetAddressOf());
						if (FAILED(result) || !bytecode) {
							++failures;
							std::cerr << shader << " adaptive=" << adaptive << " VR=" << vr << " HDR=" << hdr << '\n';
							if (errors)
								std::cerr.write(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize());
						} else {
							++compiled;
							const bool rcas = std::string_view(shader).starts_with("RCAS/");
							CheckFoveatedSupport(device.Get(), context.Get(), bytecode.Get(), rcas, adaptive);
							++foveatedCompared;
							if (!adaptive) {
								CheckFixedEyeIsolation(device.Get(), context.Get(), bytecode.Get(), rcas);
								++compared;
							}
						}
					}
				}
			}
		}
		std::cout << compiled << " runtime shader permutations compiled; " << failures << " failed; "
		          << compared << " fixed eye-seam comparisons; " << foveatedCompared << " foveated support comparisons completed.\n";
		return failures == 0 ? 0 : 1;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
