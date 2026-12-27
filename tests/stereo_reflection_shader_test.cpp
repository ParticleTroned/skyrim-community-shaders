#define NOMINMAX
#include "ShaderPackageIncludes.h"
#include "d3d11_shader_test.h"

#include <DirectXMath.h>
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
	using namespace DirectX;
	using D3D11ShaderTest::Check;
	using D3D11ShaderTest::ConstantBuffer;
	template <class T>
	using ComPtr = Microsoft::WRL::ComPtr<T>;
	using Pixel = std::array<float, 4>;
	using Samples = std::array<Pixel, 3>;
	constexpr UINT Width = 1024, Height = 16;

	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}

	bool Close(float actual, float expected, float tolerance = 2e-5f)
	{
		return std::isfinite(actual) && std::abs(actual - expected) <= tolerance * std::max(1.0f, std::abs(expected));
	}

	ComPtr<ID3DBlob> Compile(bool capture, bool vr, bool reversed, bool production = false, const char* entry = "main", const char* variant = nullptr)
	{
		auto includes = PackageIncludes::AllFeatures(".");
		std::vector<D3D_SHADER_MACRO> defines{ { capture ? "COMPUTESHADER" : "PSHADER", "1" }, { "ENABLESSR", "1" } };
		if (capture && !production)
			defines.push_back({ "TEST_CAPTURE", "1" });
		if (variant)
			defines.push_back({ variant, "1" });
		if (vr)
			defines.push_back({ "VR", "1" });
		if (reversed)
			defines.push_back({ "REVERSE_Z", "1" });
		defines.push_back({ nullptr, nullptr });
		ComPtr<ID3DBlob> bytecode, errors;
		const auto path = !production ? L"tests/stereo_reflection_shader.hlsl" : capture ? L"features/Dynamic Cubemaps/Shaders/DynamicCubemaps/UpdateCubemapCS.hlsl" :
		                                                                                   L"package/Shaders/ISReflectionsRayTracing.hlsl";
		const bool pixelEntry = production && !capture;
		const auto result = D3DCompileFromFile(path, defines.data(), &includes, entry, pixelEntry ? "ps_5_0" : "cs_5_0",
			D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
			bytecode.GetAddressOf(), errors.GetAddressOf());
		if (errors)
			std::cerr << static_cast<const char*>(errors->GetBufferPointer());
		Check(result);
		return bytecode;
	}

	struct Fixture
	{
		ID3D11Device* device;
		ComPtr<ID3D11ComputeShader> shader;
		ComPtr<ID3D11PixelShader> pixelShader;
		ComPtr<ID3D11VertexShader> vertexShader;
		ComPtr<ID3D11ShaderReflection> reflection;
		ComPtr<ID3D11Buffer> output, staging;
		ComPtr<ID3D11Texture2D> pixelOutput, pixelStaging;
		ComPtr<ID3D11RenderTargetView> renderTarget;
		ComPtr<ID3D11UnorderedAccessView> uav;
		ComPtr<ID3D11SamplerState> sampler;
		std::vector<ComPtr<ID3D11ShaderResourceView>> textures;
		std::unique_ptr<ConstantBuffer> frame, inputs, settings, shared;
		float pixelU = 0.5f;

		Fixture(ID3D11Device* device, bool capture, bool vr, bool reversed, const char* entry = "main") : device(device)
		{
			const bool pixelEntry = std::strcmp(entry, "CheckFoveation") == 0;
			auto bytecode = Compile(capture, vr, reversed, pixelEntry, pixelEntry ? "main" : entry);
			if (pixelEntry) {
				Check(device->CreatePixelShader(bytecode->GetBufferPointer(), bytecode->GetBufferSize(), nullptr, pixelShader.GetAddressOf()));
				Util::SetResourceName(pixelShader.Get(), "StereoReflectionTest::PS");
				constexpr char vertexSource[] = R"(
struct Output { float4 position : SV_POSITION; float2 uv : TEXCOORD0; };
Output main(uint id : SV_VertexID) {
	Output output;
	output.uv = float2((id << 1) & 2, id & 2);
	output.position = float4(output.uv * float2(2, -2) + float2(-1, 1), 0, 1);
	return output;
})";
				ComPtr<ID3DBlob> vertexCode, errors;
				const auto result = D3DCompile(vertexSource, sizeof(vertexSource) - 1, nullptr, nullptr, nullptr, "main", "vs_5_0",
					D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
					vertexCode.GetAddressOf(), errors.GetAddressOf());
				if (errors)
					std::cerr << static_cast<const char*>(errors->GetBufferPointer());
				Check(result);
				Check(device->CreateVertexShader(vertexCode->GetBufferPointer(), vertexCode->GetBufferSize(), nullptr, vertexShader.GetAddressOf()));
				Util::SetResourceName(vertexShader.Get(), "StereoReflectionTest::VS");
			} else {
				Check(device->CreateComputeShader(bytecode->GetBufferPointer(), bytecode->GetBufferSize(), nullptr, shader.GetAddressOf()));
				Util::SetResourceName(shader.Get(), "StereoReflectionTest::CS");
			}
			Check(D3DReflect(bytecode->GetBufferPointer(), bytecode->GetBufferSize(), IID_PPV_ARGS(reflection.GetAddressOf())));
			frame = std::make_unique<ConstantBuffer>(device, reflection.Get(), "FrameBuffer::PerFrame");
			if (!pixelEntry)
				inputs = std::make_unique<ConstantBuffer>(device, reflection.Get(), "TestInputs");
			if (std::strcmp(entry, "CheckResolve") != 0)
				settings = std::make_unique<ConstantBuffer>(device, reflection.Get(), capture ? "UpdateData" : "PerGeometry");
			if (capture || pixelEntry)
				shared = std::make_unique<ConstantBuffer>(device, reflection.Get(), "SharedData::SharedData");
			if (capture) {
				shared->SetVariable("SharedData::CameraData", Pixel{ 1000, 1, 999, 1000 });
				settings->SetVariable("CaptureFlags", 1u);
			} else if (settings)
				settings->SetVariable("SSRParams", Pixel{ 0.01f, 0.01f, 0, 100 });
			if (pixelEntry) {
				D3D11_TEXTURE2D_DESC desc{};
				desc.Width = desc.Height = desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
				desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
				desc.BindFlags = D3D11_BIND_RENDER_TARGET;
				Check(device->CreateTexture2D(&desc, nullptr, pixelOutput.GetAddressOf()));
				Util::SetResourceName(pixelOutput.Get(), "StereoReflectionTest::Pixel Output");
				Check(device->CreateRenderTargetView(pixelOutput.Get(), nullptr, renderTarget.GetAddressOf()));
				Util::SetResourceName(renderTarget.Get(), "StereoReflectionTest::Pixel RTV");
				desc.BindFlags = 0;
				desc.Usage = D3D11_USAGE_STAGING;
				desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
				Check(device->CreateTexture2D(&desc, nullptr, pixelStaging.GetAddressOf()));
				Util::SetResourceName(pixelStaging.Get(), "StereoReflectionTest::Pixel Readback");
			} else {
				D3D11_BUFFER_DESC desc{};
				desc.ByteWidth = sizeof(Samples);
				desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
				desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
				desc.StructureByteStride = sizeof(Pixel);
				Check(device->CreateBuffer(&desc, nullptr, output.GetAddressOf()));
				Util::SetResourceName(output.Get(), "StereoReflectionTest::Output");
				Check(device->CreateUnorderedAccessView(output.Get(), nullptr, uav.GetAddressOf()));
				Util::SetResourceName(uav.Get(), "StereoReflectionTest::Output UAV");
				desc.BindFlags = desc.MiscFlags = 0;
				desc.Usage = D3D11_USAGE_STAGING;
				desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
				Check(device->CreateBuffer(&desc, nullptr, staging.GetAddressOf()));
				Util::SetResourceName(staging.Get(), "StereoReflectionTest::Readback");
			}
			D3D11_SAMPLER_DESC sample{};
			sample.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
			sample.AddressU = sample.AddressV = sample.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
			sample.MaxLOD = D3D11_FLOAT32_MAX;
			Check(device->CreateSamplerState(&sample, sampler.GetAddressOf()));
			Util::SetResourceName(sampler.Get(), "StereoReflectionTest::Point Sampler");
		}

		void Texture(const std::vector<Pixel>& pixels)
		{
			D3D11_TEXTURE2D_DESC desc{};
			desc.Width = Width;
			desc.Height = Height;
			desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
			desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
			desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			D3D11_SUBRESOURCE_DATA data{ pixels.data(), Width * sizeof(Pixel), 0 };
			ComPtr<ID3D11Texture2D> texture;
			Check(device->CreateTexture2D(&desc, &data, texture.GetAddressOf()));
			Util::SetResourceName(texture.Get(), "StereoReflectionTest::Texture%u", unsigned(textures.size()));
			ComPtr<ID3D11ShaderResourceView> view;
			Check(device->CreateShaderResourceView(texture.Get(), nullptr, view.GetAddressOf()));
			Util::SetResourceName(view.Get(), "StereoReflectionTest::Texture%u SRV", unsigned(textures.size()));
			textures.push_back(std::move(view));
		}

		Samples Run(ID3D11DeviceContext* context)
		{
			context->ClearState();
			const auto stage = pixelShader ? D3D11ShaderTest::Stage::Pixel : D3D11ShaderTest::Stage::Compute;
			frame->Bind(context, stage);
			if (inputs)
				inputs->Bind(context, stage);
			if (settings)
				settings->Bind(context, stage);
			if (shared)
				shared->Bind(context, stage);
			for (UINT i = 0; i < textures.size(); ++i) {
				ID3D11ShaderResourceView* view = textures[i].Get();
				ID3D11SamplerState* state = sampler.Get();
				if (pixelShader) {
					context->PSSetShaderResources(i, 1, &view);
					context->PSSetSamplers(i, 1, &state);
				} else {
					context->CSSetShaderResources(i, 1, &view);
					context->CSSetSamplers(i, 1, &state);
				}
			}
			if (pixelShader) {
				// Position the production pixel shader over the selected texel of the stereo viewport.
				D3D11_VIEWPORT viewport{ 0.5f - pixelU * Width, 0.5f - 0.5f * Height, float(Width), float(Height), 0, 1 };
				context->RSSetViewports(1, &viewport);
				ID3D11RenderTargetView* target = renderTarget.Get();
				context->OMSetRenderTargets(1, &target, nullptr);
				const Pixel clear{};
				context->ClearRenderTargetView(target, clear.data());
				context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
				context->VSSetShader(vertexShader.Get(), nullptr, 0);
				context->PSSetShader(pixelShader.Get(), nullptr, 0);
				context->Draw(3, 0);
				context->OMSetRenderTargets(0, nullptr, nullptr);
				context->CopyResource(pixelStaging.Get(), pixelOutput.Get());
				D3D11_MAPPED_SUBRESOURCE mapped{};
				Check(context->Map(pixelStaging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
				Samples result{};
				std::memcpy(result[0].data(), mapped.pData, sizeof(Pixel));
				context->Unmap(pixelStaging.Get(), 0);
				context->ClearState();
				return result;
			}
			ID3D11UnorderedAccessView* raw = uav.Get();
			context->CSSetUnorderedAccessViews(4, 1, &raw, nullptr);
			context->CSSetShader(shader.Get(), nullptr, 0);
			context->Dispatch(1, 1, 1);
			context->CopyResource(staging.Get(), output.Get());
			D3D11_MAPPED_SUBRESOURCE mapped{};
			Check(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
			Samples result;
			std::memcpy(result.data(), mapped.pData, sizeof(result));
			context->Unmap(staging.Get(), 0);
			context->ClearState();
			return result;
		}
	};

	struct Cameras
	{
		std::array<XMMATRIX, 2> view, projection, combined, inverse;

		Cameras(Fixture& fixture, bool vr, bool reversed, UINT sourceEye, float yaw, float scale, bool asymmetric = false, float scaleY = 0, float clampOffset = 0)
		{
			for (UINT eye = 0; eye < 2; ++eye) {
				view[eye] = XMMatrixRotationY(eye == sourceEye ? 0 : yaw);
				projection[eye] = XMMatrixPerspectiveFovLH(XM_PIDIV2, 1, reversed ? 1000.0f : 1.0f, reversed ? 1.0f : 1000.0f);
				if (asymmetric)
					projection[eye].r[2] = XMVectorSetX(projection[eye].r[2], eye == 0 ? 0.04f : -0.03f);
				combined[eye] = view[eye] * projection[eye];
				inverse[eye] = XMMatrixInverse(nullptr, combined[eye]);
			}
			auto set = [&](const char* name, const std::array<XMMATRIX, 2>& matrices) {
				std::array<XMFLOAT4X4, 2> data;
				for (UINT eye = 0; eye < 2; ++eye)
					XMStoreFloat4x4(&data[eye], XMMatrixTranspose(matrices[eye]));
				if (vr)
					fixture.frame->SetVariable(name, data);
				else
					fixture.frame->SetVariable(name, data[0]);
			};
			set("FrameBuffer::CameraView", view);
			set("FrameBuffer::CameraProj", projection);
			set("FrameBuffer::CameraViewProj", combined);
			set("FrameBuffer::CameraViewProjInverse", inverse);
			set("FrameBuffer::CameraViewProjUnjittered", combined);
			set("FrameBuffer::CameraPreviousViewProjUnjittered", combined);
			if (vr) {
				const std::array positions{ XMFLOAT4{ -0.032f, 0, 0, 0 }, XMFLOAT4{ 0.032f, 0, 0, 0 } };
				fixture.frame->SetVariable("FrameBuffer::CameraPosAdjust", positions);
			}
			if (scaleY == 0)
				scaleY = scale;
			fixture.frame->SetVariable("FrameBuffer::DynamicResolutionParams1", Pixel{ scale, scaleY, scale, scaleY });
			fixture.frame->SetVariable("FrameBuffer::DynamicResolutionParams2", Pixel{ 1 / scale, 1 / scaleY, scale - clampOffset, scale - clampOffset });
			if (fixture.inputs)
				fixture.inputs->SetVariable("Eye", sourceEye);
		}
	};

	void CheckReflection(ID3D11Device* device, ID3D11DeviceContext* context, bool vr, bool reversed, UINT eye, float scale, bool crossing, bool occluded = false, bool water = false)
	{
		Fixture fixture(device, false, vr, reversed);
		const float sign = eye == 0 ? 1.0f : -1.0f;
		Cameras cameras(fixture, vr, reversed, eye, -sign * XM_PIDIV2 / 9, scale, true);
		fixture.settings->SetVariable("SSRParams", Pixel{ 0.01f, 0.01f, 0.5f, 100 });
		const float startU = eye == 0 ? (crossing ? 0.98f : 0.3f) : (crossing ? 0.02f : 0.7f);
		const float startDepth = XMVectorGetZ(XMVector3TransformCoord(XMVectorSet(0, 0, 50, 1), cameras.projection[eye]));
		const float endDepth = XMVectorGetZ(XMVector3TransformCoord(XMVectorSet(0, 0, 100, 1), cameras.projection[eye]));
		XMFLOAT3 direction;
		XMStoreFloat3(&direction, XMVector3Normalize(XMVectorSet(sign * 0.04f, 0, endDepth - startDepth, 0)));
		fixture.inputs->SetVariable("RayStart", XMFLOAT3{ startU, 0.5f, startDepth });
		fixture.inputs->SetVariable("Direction", direction);
		std::vector<Pixel> depths(Width * Height, Pixel{ reversed ? 0.0f : 1.0f, 0, 0, 0 });
		std::vector<Pixel> colors(Width * Height, Pixel{ -10, -20, -30, 0 });
		std::vector<Pixel> history(Width * Height, Pixel{ -100, -200, -300, 0 });
		const UINT eyeCount = vr ? 2 : 1, activeWidth = UINT(Width * scale), activeHeight = UINT(Height * scale);
		for (UINT y = 0; y < activeHeight; ++y)
			for (UINT x = 0; x < activeWidth; ++x) {
				const UINT sampleEye = std::min(x * eyeCount / activeWidth, eyeCount - 1);
				const float u = (float(x) + 0.5f) * eyeCount / activeWidth - sampleEye;
				const float v = (float(y) + 0.5f) / activeHeight;
				auto ray = XMVector3TransformCoord(XMVectorSet(u * 2 - 1, 1 - v * 2, reversed ? 0.01f : 0.99f, 1), cameras.inverse[sampleEye]);
				const float planeDistance = occluded && sampleEye != eye ? 25.0f : 100.0f;
				auto point = XMVectorScale(ray, planeDistance / XMVectorGetZ(ray));
				depths[y * Width + x][0] = XMVectorGetZ(XMVector3TransformCoord(point, cameras.combined[sampleEye]));
				colors[y * Width + x] = Pixel{ 0.25f + sampleEye, 0.5f + sampleEye, 0.75f + sampleEye, 1 };
				history[y * Width + x] = Pixel{ 0.1f * (sampleEye + 1), 0.1f * (sampleEye + 1), 0.1f * (sampleEye + 1), 1 };
			}
		fixture.Texture(std::vector<Pixel>(Width * Height, Pixel{ 0, 0, water ? 1.0f : 0.0f, 0 }));
		fixture.Texture(colors);
		fixture.Texture(depths);
		fixture.Texture(history);
		const auto result = fixture.Run(context);
		std::cout << "SSR VR=" << vr << " reverse=" << reversed << " eye=" << eye << " scale=" << scale << " crossing=" << crossing << " alpha=" << result[0][3] << '\n';
		if (occluded || water) {
			Require(result[0] == Pixel{}, "An occluded or water reflection was accepted");
			return;
		}
		Require(result[0][3] > 0.5f && result[0][3] <= 1, "A visible reflection was rejected");
		const UINT hitEye = crossing ? 1 - eye : eye;
		for (UINT channel = 0; channel < 3; ++channel)
			Require(Close(result[0][channel], 0.25f * (channel + 1) + hitEye + 0.05f * (hitEye + 1)), "Reflection sampled color or history from the wrong eye");
	}

	void CheckResolver(ID3D11Device* device, ID3D11DeviceContext* context, bool reversed, UINT eye)
	{
		Fixture fixture(device, false, true, reversed, "CheckResolve");
		Cameras cameras(fixture, true, reversed, eye, eye == 0 ? -XM_PIDIV2 / 9 : XM_PIDIV2 / 9, 1, true);
		const float depth = XMVectorGetZ(XMVector3TransformCoord(XMVectorSet(0, 0, 100, 1), cameras.projection[eye]));
		const XMFLOAT3 source{ eye == 0 ? 1.02f : -0.02f, 0.5f, depth };
		fixture.inputs->SetVariable("RayStart", source);
		auto result = fixture.Run(context);
		Require(result[0][3] == 1 && result[1][0] == float(1 - eye), "Visible cross-eye projection was rejected");
		Require(std::abs(result[0][2] - depth) > 1e-4f, "Cross-eye projection retained the originating depth");
		auto world = XMVector3TransformCoord(XMVectorSet(source.x * 2 - 1, 1 - source.y * 2, source.z, 1), cameras.inverse[eye]);
		world = XMVectorAdd(world, XMVectorSet(eye == 0 ? -0.064f : 0.064f, 0, 0, 0));
		XMFLOAT3 expected;
		XMStoreFloat3(&expected, XMVector3TransformCoord(world, cameras.combined[1 - eye]));
		Require(Close(result[0][0], expected.x * 0.5f + 0.5f) && Close(result[0][1], 0.5f - expected.y * 0.5f) && Close(result[0][2], expected.z), "Stereo sample disagrees with the independent projection");
		const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
		for (const auto& invalid : { XMFLOAT3{ nan, 0.5f, depth }, XMFLOAT3{ 0.5f, inf, depth }, XMFLOAT3{ 0.5f, 0.5f, nan },
				 XMFLOAT3{ 0.5f, 0.5f, -0.1f }, XMFLOAT3{ 0.5f, 0.5f, 1.1f }, XMFLOAT3{ 20, 0.5f, depth } }) {
			fixture.inputs->SetVariable("RayStart", invalid);
			Require(fixture.Run(context)[0][3] == 0, "Invalid stereo projection was accepted");
		}
		fixture.inputs->SetVariable("RayStart", source);
		for (float bad : { 0.0f, nan, inf }) {
			std::array<XMFLOAT4X4, 2> invalidProjection{};
			invalidProjection[1 - eye].m[3][3] = bad;
			fixture.frame->SetVariable("FrameBuffer::CameraViewProj", invalidProjection);
			Require(fixture.Run(context)[0][3] == 0, "Singular or non-finite target projection was accepted");
		}
	}

	void CheckFoveation(ID3D11Device* device, ID3D11DeviceContext* context, bool reversed, UINT eye)
	{
		Fixture fixture(device, false, true, reversed, "CheckFoveation");
		Cameras cameras(fixture, true, reversed, eye, 0, 1);
		std::array<XMFLOAT4X4, 2> projectionInverse;
		for (UINT index = 0; index < 2; ++index)
			XMStoreFloat4x4(&projectionInverse[index], XMMatrixTranspose(XMMatrixInverse(nullptr, cameras.projection[index])));
		fixture.frame->SetVariable("FrameBuffer::CameraProjInverse", projectionInverse);

		// Inward centres exclude packed stereo UVs while containing eye-local UVs.
		const float startU = eye == 0 ? 0.7f : 0.3f;
		const float startDepth = XMVectorGetZ(XMVector3TransformCoord(XMVectorSet(0, 0, 50, 1), cameras.projection[eye]));
		const float endDepth = XMVectorGetZ(XMVector3TransformCoord(XMVectorSet(0, 0, 100, 1), cameras.projection[eye]));
		const float endU = startU + (eye == 0 ? 0.04f : -0.04f);
		const auto inverse = XMMatrixInverse(nullptr, cameras.projection[eye]);
		const auto start = XMVector3TransformCoord(XMVectorSet(startU * 2 - 1, 0, startDepth, 1), inverse);
		const auto end = XMVector3TransformCoord(XMVectorSet(endU * 2 - 1, 0, endDepth, 1), inverse);
		XMFLOAT3 normal;
		XMStoreFloat3(&normal, XMVector3Normalize(XMVectorSubtract(XMVector3Normalize(start), XMVector3Normalize(XMVectorSubtract(end, start)))));
		fixture.settings->SetVariable("DefaultNormal", normal);
		fixture.pixelU = (float(eye) + startU) * 0.5f;
		fixture.shared->SetVariable("SharedData::VRFoveationData0", Pixel{ 0.4f, 0, 1, 0 });
		const Pixel visibleOffsets{ 0.2f, 0, -0.2f, 0 };
		const Pixel hiddenOffsets{ -0.2f, 0, 0.2f, 0 };
		fixture.shared->SetVariable("SharedData::VRFoveationCenterOffsets", visibleOffsets);

		std::vector<Pixel> depths(Width * Height, Pixel{ endDepth, 0, 0, 0 });
		std::vector<Pixel> normals(Width * Height, Pixel{});
		for (UINT y = 0; y < Height; ++y)
			for (UINT x = 0; x < Width; ++x) {
				const float u = (float(x % (Width / 2)) + 0.5f) / (Width / 2);
				// The near patch covers both eyes' depth-corresponding samples.
				if (std::abs(u - startU) < 0.005f) {
					depths[y * Width + x][0] = startDepth;
					normals[y * Width + x][2] = 1;
				}
			}
		fixture.Texture(normals);
		fixture.Texture(std::vector<Pixel>(Width * Height, Pixel{ 0.25f, 0.5f, 0.75f, 1 }));
		fixture.Texture(depths);
		fixture.Texture(std::vector<Pixel>(Width * Height, Pixel{}));
		fixture.shared->SetVariable("SharedData::VRFoveationModes", Pixel{});
		const auto baseline = fixture.Run(context)[0];
		Require(baseline[3] > 0.5f, "Production SSR foveation fixture has no visible reflection");

		// Zero feather makes both the default and explicit cutoff modes hard masks.
		for (float mode : { 1.0f, 2.0f }) {
			fixture.shared->SetVariable("SharedData::VRFoveationCenterOffsets", visibleOffsets);
			fixture.shared->SetVariable("SharedData::VRFoveationModes", Pixel{ mode, 0, 0, 0 });
			const auto visible = fixture.Run(context)[0];
			for (UINT channel = 0; channel < 4; ++channel)
				Require(Close(visible[channel], baseline[channel]), "The peer's hidden mask suppressed this eye's visible SSR");

			fixture.shared->SetVariable("SharedData::VRFoveationCenterOffsets", hiddenOffsets);
			Require(fixture.Run(context)[0] == Pixel{}, "The peer's visible mask enabled SSR outside this eye's mask");
			fixture.shared->SetVariable("SharedData::VRFoveationModes", Pixel{});
			const auto disabled = fixture.Run(context)[0];
			for (UINT channel = 0; channel < 4; ++channel)
				Require(Close(disabled[channel], baseline[channel]), "Disabled FOV still restricted production SSR");
			std::cout << "SSR own-eye FOV reverse=" << reversed << " eye=" << eye << " mode=" << mode << " alpha=" << visible[3] << '\n';
		}
	}

	void CheckCapture(ID3D11Device* device, ID3D11DeviceContext* context, bool vr, bool reversed, UINT eye, float scale, float scaleY = 0, float clampOffset = 0)
	{
		Fixture fixture(device, true, vr, reversed);
		if (scaleY == 0)
			scaleY = scale;
		Cameras cameras(fixture, vr, reversed, eye, 0, scale, false, scaleY, clampOffset);
		const UINT eyeCount = vr ? 2 : 1;
		const UINT activeWidth = UINT(Width * scale), activeHeight = UINT(Height * scaleY);
		const UINT leftWidth = vr ? activeWidth / 2 : activeWidth;
		const float nativeDepth = reversed ? 0.01f : 0.99f;
		fixture.Texture(std::vector<Pixel>(Width * Height, Pixel{ nativeDepth, 0, 0, 0 }));
		std::vector<Pixel> colors(Width * Height, Pixel{ -10, -20, -30, 0 });
		for (UINT y = 0; y < activeHeight; ++y)
			for (UINT x = 0; x < activeWidth; ++x)
				colors[y * Width + x] = Pixel{ float(x), float(y), float(vr && x >= leftWidth), 1 };
		fixture.Texture(colors);
		for (float u : { 0.001f, 0.3f, 0.5f, 0.999f }) {
			fixture.inputs->SetVariable("Direction", XMFLOAT3{ u * 2 - 1, 0, 1 });
			const auto result = fixture.Run(context);
			const float sampleX = std::min((u + eye) * scale / eyeCount, scale - clampOffset) * Width;
			const UINT x = std::clamp(UINT(sampleX), eye == 0 ? 0u : leftWidth, (eye == 0 ? leftWidth : activeWidth) - 1);
			const UINT y = UINT(Height * scaleY * 0.5f);
			std::cout << "Capture VR=" << vr << " reverse=" << reversed << " eye=" << eye << " scale=" << scale << " u=" << u << " valid=" << result[0][3] << " weight=" << result[1][3] << " uv=" << result[2][0] << ',' << result[2][1] << '\n';
			Require(result[0][3] == 1 && result[1][3] > 0, "Valid cubemap capture was rejected");
			Require(result[1][0] == float(x) && result[1][1] == float(y) && result[1][2] == float(eye), "Cubemap captured another eye or inactive texel");
			const float resolvedU = (float(x) + 0.5f) * eyeCount / (Width * scale) - eye;
			const float resolvedV = (float(y) + 0.5f) / (Height * scaleY);
			Require(Close(result[2][0], resolvedU) && Close(result[2][1], resolvedV), "Cubemap inverse coordinates disagree with the sampled texel");
			XMFLOAT3 expected;
			XMStoreFloat3(&expected, XMVectorScale(XMVector3TransformCoord(XMVectorSet(resolvedU * 2 - 1, 1 - resolvedV * 2, nativeDepth, 1), cameras.inverse[eye]), 0.001f));
			Require(Close(result[0][0], expected.x) && Close(result[0][1], expected.y) && Close(result[0][2], expected.z), "Cubemap position and color refer to different texels");
		}
	}

	void CheckCaptureInvalid(ID3D11Device* device, ID3D11DeviceContext* context, bool vr, bool reversed)
	{
		Fixture fixture(device, true, vr, reversed);
		Cameras cameras(fixture, vr, reversed, 0, 0, 0.75f);
		fixture.inputs->SetVariable("Direction", XMFLOAT3{ 0, 0, 1 });
		const float depth = reversed ? 0.01f : 0.99f;
		const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
		auto textures = [&](float rawDepth, Pixel color) {
			fixture.textures.clear();
			fixture.Texture(std::vector<Pixel>(Width * Height, Pixel{ rawDepth, 0, 0, 0 }));
			fixture.Texture(std::vector<Pixel>(Width * Height, color));
		};
		textures(depth, Pixel{ 0.5f, 0.5f, 0.5f, 1 });
		for (float scale : { 0.0f, -0.1f, 1.1f, 1e-6f, nan, inf, -inf }) {
			fixture.frame->SetVariable("FrameBuffer::DynamicResolutionParams1", Pixel{ scale, 0.75f, 0.75f, 0.75f });
			Require(fixture.Run(context)[0][3] == 0, "Invalid capture scale was accepted");
		}
		fixture.frame->SetVariable("FrameBuffer::DynamicResolutionParams1", Pixel{ 0.75f, 0.75f, 0.75f, 0.75f });
		for (const auto& invalid : { Pixel{ nan, 1.0f / 0.75f, 0.75f, 0.75f }, Pixel{ 0, 1.0f / 0.75f, 0.75f, 0.75f },
				 Pixel{ 1.0f / 0.75f, -1, 0.75f, 0.75f }, Pixel{ 1.0f / 0.75f, 1.0f / 0.75f, nan, 0.75f }, Pixel{ 1.0f / 0.75f, 1.0f / 0.75f, 1, 1 } }) {
			fixture.frame->SetVariable("FrameBuffer::DynamicResolutionParams2", invalid);
			Require(fixture.Run(context)[0][3] == 0, "Invalid capture inverse scale or limit was accepted");
		}
		fixture.frame->SetVariable("FrameBuffer::DynamicResolutionParams2", Pixel{ 1.0f / 0.75f, 1.0f / 0.75f, 0.75f, 0.75f });
		for (float invalid : { nan, inf, -0.1f, 1.1f, reversed ? 0.0f : 1.0f }) {
			textures(invalid, Pixel{ 0.5f, 0.5f, 0.5f, 1 });
			Require(fixture.Run(context)[0][3] == 0, "Invalid capture depth was accepted");
		}
		for (const auto& invalid : { Pixel{ nan, 1, 1, 1 }, Pixel{ 1, inf, 1, 1 } }) {
			textures(depth, invalid);
			Require(fixture.Run(context)[0][3] == 0, "Non-finite capture color was accepted");
		}
		textures(depth, Pixel{ 0.5f, 0.5f, 0.5f, 1 });
		for (const auto& invalid : { XMFLOAT3{ 0, 0, 0 }, XMFLOAT3{ nan, 0, 1 }, XMFLOAT3{ 0, inf, 1 }, XMFLOAT3{ 20, 0, 1 } }) {
			fixture.inputs->SetVariable("Direction", invalid);
			Require(fixture.Run(context)[0][3] == 0, "Invalid capture direction was accepted");
		}
		fixture.inputs->SetVariable("Direction", XMFLOAT3{ 0, 0, 1 });
		for (float bad : { inf, nan, 0.0f, -1.0f }) {
			std::array<XMFLOAT4X4, 2> invalidProjection{};
			invalidProjection[0].m[3][3] = bad;
			if (vr)
				fixture.frame->SetVariable("FrameBuffer::CameraViewProjInverse", invalidProjection);
			else
				fixture.frame->SetVariable("FrameBuffer::CameraViewProjInverse", invalidProjection[0]);
			Require(fixture.Run(context)[0][3] == 0, "Invalid homogeneous capture position was accepted");
		}
	}
}

int main(int argc, char** argv)
{
	try {
		const bool ssrOnly = argc == 2 && std::strcmp(argv[1], "--ssr-only") == 0;
		const bool captureOnly = argc == 2 && std::strcmp(argv[1], "--capture-only") == 0;
		Require(argc == 1 || ssrOnly || captureOnly, "Usage: stereo_reflection_shader_test [--ssr-only | --capture-only]");
		ComPtr<ID3D11Device> device;
		ComPtr<ID3D11DeviceContext> context;
		Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
			device.GetAddressOf(), nullptr, context.GetAddressOf()));
		for (bool vr : { false, true })
			for (bool reversed : { false, true }) {
				if (!captureOnly)
					Compile(false, vr, reversed, true);
				if (!ssrOnly) {
					Compile(true, vr, reversed, true);
					Compile(true, vr, reversed, true, "main", "REFLECTIONS");
					Compile(true, vr, reversed, true, "main", "FAKEREFLECTIONS");
					CheckCaptureInvalid(device.Get(), context.Get(), vr, reversed);
				}
				for (UINT eye = 0; eye < (vr ? 2u : 1u); ++eye)
					for (float scale : { 1.0f, 0.75f, 0.5f }) {
						if (!captureOnly) {
							CheckReflection(device.Get(), context.Get(), vr, reversed, eye, scale, false);
							if (vr) {
								CheckReflection(device.Get(), context.Get(), vr, reversed, eye, scale, true);
								CheckReflection(device.Get(), context.Get(), vr, reversed, eye, scale, true, true);
								CheckReflection(device.Get(), context.Get(), vr, reversed, eye, scale, true, false, true);
							}
						}
						if (!ssrOnly)
							CheckCapture(device.Get(), context.Get(), vr, reversed, eye, scale);
					}
				for (UINT eye = 0; eye < (vr ? 2u : 1u); ++eye) {
					if (!ssrOnly) {
						CheckCapture(device.Get(), context.Get(), vr, reversed, eye, 0.7301f, 0.8125f);
						CheckCapture(device.Get(), context.Get(), vr, reversed, eye, 0.751f, 0.7301f, 1.0f / Width);
					}
					if (vr && !captureOnly) {
						CheckResolver(device.Get(), context.Get(), reversed, eye);
						CheckFoveation(device.Get(), context.Get(), reversed, eye);
					}
				}
			}
		std::cout << "PASS: stereo SSR and cubemap capture GPU regressions\n";
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
