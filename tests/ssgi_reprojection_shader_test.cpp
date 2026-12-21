#ifndef NOMINMAX
#	define NOMINMAX
#endif
#include "ShaderPackageIncludes.h"
#include "Utils/ProjectionMath.h"
#include "d3d11_shader_test.h"

#include <SimpleMath.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <vector>

namespace
{
	using D3D11ShaderTest::Check;
	using D3D11ShaderTest::ConstantBuffer;
	template <class T>
	using ComPtr = Microsoft::WRL::ComPtr<T>;
	using Pixel = std::array<float, 4>;
	using Matrix = std::array<float, 16>;

	void Near(float actual, float expected, const char* message, float tolerance = 0.0001f)
	{
		if (!std::isfinite(actual) || !std::isfinite(expected) || std::abs(actual - expected) > tolerance)
			throw std::runtime_error(message);
	}

	namespace CameraUpload
	{
		using float2 = DirectX::SimpleMath::Vector2;
		using float4x4 = DirectX::SimpleMath::Matrix;
		struct Camera
		{
			float4x4 projMat, viewMat;
		};
		struct Constants
		{
			std::array<float4x4, 2> PrevInvViewMat;
			std::array<float2, 2> NDCToViewMul, NDCToViewAdd;
		};
		namespace globals::game
		{
			struct FrameBuffer
			{
				std::array<float4x4, 2> projections, inverseViews;
				const float4x4& GetCameraProjUnjittered(int eye) const { return projections.at(eye); }
				const float4x4& GetCameraViewInverse(int eye) const { return inverseViews.at(eye); }
			} frameBufferCached;
		}
		namespace Util
		{
			namespace ProjectionMath = ::Util::ProjectionMath;
			std::array<Camera, 2> cameras;
			unsigned cameraReads = 0;
			Camera GetCameraData(int eye)
			{
				++cameraReads;
				return cameras.at(eye);
			}
		}
		void Update(bool isVR, Constants& data, std::array<float4x4, 2>& prevInvView)
		{
			const bool useUnjitteredCamera = isVR;
#include "camera_upload_under_test.h"
		}
	}

	enum class TestPass
	{
		Projection,
		Noise,
		History,
		HistoryResult
	};

	struct Harness
	{
		ComPtr<ID3D11ComputeShader> shader;
		ComPtr<ID3D11ShaderReflection> reflection;

		Harness(ID3D11Device* device, TestPass pass, bool vr, bool temporal, UINT scale)
		{
			std::vector<D3D_SHADER_MACRO> defines{ { "CSHADER", "1" } };
			if (vr)
				defines.push_back({ "VR", "1" });
			if (temporal)
				defines.push_back({ "TEMPORAL_DENOISER", "1" });
			if (scale != 1)
				defines.push_back({ scale == 2 ? "HALF_RES" : "QUARTER_RES", "1" });
			defines.push_back({ nullptr, nullptr });
			const char* source = pass == TestPass::History       ? R"(
#include "ScreenSpaceGI/radianceDisocc.cs.hlsl"
)" :
			                     pass == TestPass::HistoryResult ? R"(
cbuffer TestInput : register(b0) { uint2 PixelCoord; };
Texture2D<float> Frames : register(t0);
Texture2D<float> AO : register(t1);
RWStructuredBuffer<float4> Result : register(u6);
[numthreads(1, 1, 1)] void main() {
    Result[0] = float4(Frames[PixelCoord] * 255.0, AO[PixelCoord], 0, 1);
}
)" :
			                     pass == TestPass::Noise         ? R"(
#define main ProductionMain
#include "ScreenSpaceGI/gi.cs.hlsl"
#undef main
cbuffer TestInput : register(b0) { uint2 PixelCoord; uint Eye; };
RWStructuredBuffer<float4> Result : register(u6);
[numthreads(1, 1, 1)] void main() {
    Result[0] = float4(SpatioTemporalNoise(PixelCoord, Eye), NoiseFrameIndex(), 1);
}
)" :
			                                                       R"(
#define main ProductionMain
#include "ScreenSpaceGI/radianceDisocc.cs.hlsl"
#undef main
cbuffer TestInput : register(b0) {
    float2 Screen; float Depth; uint Eye;
    float3 WorldRelativePosition; uint TestMotion;
};
RWStructuredBuffer<float4> Result : register(u6);
[numthreads(1, 1, 1)] void main() {
    if (TestMotion == 1)
        Result[0] = float4(StaticPreviousScreenPosition(WorldRelativePosition, Eye, Screen), 0, 1);
    else if (TestMotion == 2)
        Result[0] = float4(ViewToWorldPosition(ScreenToViewPosition(Screen, Depth, Eye), PrevInvViewMat[Eye]), 1);
    else
        Result[0] = float4(ScreenToViewPosition(Screen, Depth, Eye), 1);
}
)";
			auto includes = PackageIncludes::AllFeatures(".");
			ComPtr<ID3DBlob> code, errors;
			const auto result = D3DCompile(source, std::strlen(source), "ssgi-reprojection-test", defines.data(), &includes,
				"main", "cs_5_0", D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
			if (errors)
				std::cerr << static_cast<const char*>(errors->GetBufferPointer());
			Check(result);
			Check(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader));
			Util::SetResourceName(shader.Get(), "SSGIReprojectionTest::CS");
			Check(D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(&reflection)));
		}
	};

	struct Fixture
	{
		ComPtr<ID3D11Device> device;
		ComPtr<ID3D11DeviceContext> context;
		ComPtr<ID3D11Buffer> output, readback;
		ComPtr<ID3D11UnorderedAccessView> outputView;
		ComPtr<ID3D11ShaderResourceView> noiseView;

		Fixture()
		{
			Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
				D3D11_SDK_VERSION, &device, nullptr, &context));
			D3D11_BUFFER_DESC desc{};
			desc.ByteWidth = desc.StructureByteStride = sizeof(Pixel);
			desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
			desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
			Check(device->CreateBuffer(&desc, nullptr, &output));
			Util::SetResourceName(output.Get(), "SSGIReprojectionTest::Output");
			Check(device->CreateUnorderedAccessView(output.Get(), nullptr, &outputView));
			Util::SetResourceName(outputView.Get(), "SSGIReprojectionTest::Output UAV");
			desc.BindFlags = desc.MiscFlags = desc.StructureByteStride = 0;
			desc.Usage = D3D11_USAGE_STAGING;
			desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			Check(device->CreateBuffer(&desc, nullptr, &readback));
			Util::SetResourceName(readback.Get(), "SSGIReprojectionTest::Readback");

			std::vector<std::array<float, 2>> noise(128 * 8192);
			for (UINT y = 0; y < 8192; ++y)
				for (UINT x = 0; x < 128; ++x)
					noise[y * 128 + x] = { x / 127.0f, y / 8191.0f };
			D3D11_TEXTURE2D_DESC texture{};
			texture.Width = 128;
			texture.Height = 8192;
			texture.MipLevels = texture.ArraySize = texture.SampleDesc.Count = 1;
			texture.Format = DXGI_FORMAT_R32G32_FLOAT;
			texture.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			D3D11_SUBRESOURCE_DATA data{ noise.data(), 128 * sizeof(noise[0]), 0 };
			ComPtr<ID3D11Texture2D> noiseTexture;
			Check(device->CreateTexture2D(&texture, &data, &noiseTexture));
			Util::SetResourceName(noiseTexture.Get(), "SSGIReprojectionTest::Noise");
			Check(device->CreateShaderResourceView(noiseTexture.Get(), nullptr, &noiseView));
			Util::SetResourceName(noiseView.Get(), "SSGIReprojectionTest::Noise SRV");
		}

		Pixel Run(const Harness& harness)
		{
			auto* view = outputView.Get();
			context->CSSetUnorderedAccessViews(6, 1, &view, nullptr);
			context->CSSetShader(harness.shader.Get(), nullptr, 0);
			context->Dispatch(1, 1, 1);
			context->ClearState();
			context->CopyResource(readback.Get(), output.Get());
			D3D11_MAPPED_SUBRESOURCE mapped{};
			Check(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped));
			Pixel result;
			std::memcpy(result.data(), mapped.pData, sizeof(result));
			context->Unmap(readback.Get(), 0);
			return result;
		}
	};

	struct Frustum
	{
		float xScale, yScale, xOffset, yOffset;
	};
	constexpr std::array Frustums{ Frustum{ 0.6958f, 0.6885f, 0.1544f, 0.1973f }, Frustum{ 0.6961f, 0.6921f, -0.1503f, 0.1777f } };

	struct HistoryTexture
	{
		ComPtr<ID3D11Texture2D> texture;
		ComPtr<ID3D11ShaderResourceView> source;
		ComPtr<ID3D11UnorderedAccessView> target;

		HistoryTexture(ID3D11Device* device, UINT width, UINT height, DXGI_FORMAT format, UINT pixelBytes, const void* pixels, const char* name, bool writable = false)
		{
			D3D11_TEXTURE2D_DESC desc{};
			desc.Width = width;
			desc.Height = height;
			desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
			desc.Format = format;
			desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | (writable ? D3D11_BIND_UNORDERED_ACCESS : 0);
			D3D11_SUBRESOURCE_DATA data{ pixels, width * pixelBytes, 0 };
			Check(device->CreateTexture2D(&desc, pixels ? &data : nullptr, &texture));
			Util::SetResourceName(texture.Get(), "SSGIReprojectionTest::%s", name);
			Check(device->CreateShaderResourceView(texture.Get(), nullptr, &source));
			Util::SetResourceName(source.Get(), "SSGIReprojectionTest::%s SRV", name);
			if (writable) {
				Check(device->CreateUnorderedAccessView(texture.Get(), nullptr, &target));
				Util::SetResourceName(target.Get(), "SSGIReprojectionTest::%s UAV", name);
			}
		}
	};

	void CheckPositions(Fixture& fixture, Harness& harness, bool vr)
	{
		ConstantBuffer input(fixture.device.Get(), harness.reflection.Get(), "TestInput");
		ConstantBuffer constants(fixture.device.Get(), harness.reflection.Get(), "SSGICB");
		Pixel mul{}, add{};
		for (UINT eye = 0; eye < 2; ++eye) {
			const auto f = vr ? Frustums[eye] : Frustum{ 1.2f, 0.9f, 0, 0 };
			const auto transform = Util::ProjectionMath::MakeScreenToView(f.xScale, f.yScale, f.xOffset, f.yOffset, vr);
			mul[2 * eye] = transform.mulX;
			mul[2 * eye + 1] = transform.mulY;
			add[2 * eye] = transform.addX;
			add[2 * eye + 1] = transform.addY;
		}
		constants.SetVariable("NDCToViewMul", mul);
		constants.SetVariable("NDCToViewAdd", add);
		input.SetVariable("TestMotion", 0u);
		for (UINT eye = 0; eye < (vr ? 2u : 1u); ++eye)
			for (float depth : { 25.0f, 284.0f, 600.0f })
				for (float u : { 0.05f, 0.25f, 0.5f, 0.75f, 0.95f })
					for (float v : { 0.1f, 0.5f, 0.9f }) {
						input.SetVariable("Screen", std::array{ u, v });
						input.SetVariable("Depth", depth);
						input.SetVariable("Eye", eye);
						input.Bind(fixture.context.Get());
						constants.Bind(fixture.context.Get());
						const auto result = fixture.Run(harness);
						const auto f = vr ? Frustums[eye] : Frustum{ 1.2f, 0.9f, 0, 0 };
						Near((f.xScale * result[0] / depth + f.xOffset) * 0.5f + 0.5f, u, "Reconstructed x must project to its original eye-local pixel");
						Near(0.5f - (f.yScale * result[1] / depth + f.yOffset) * 0.5f, v, "Reconstructed y must include the off-axis projection");
						Near(result[2], depth, "Reconstruction must preserve view depth");
					}
	}

	void CheckUploadedHistory(Fixture& fixture, Harness& harness, bool vr)
	{
		using DirectX::SimpleMath::Vector3;
		using CameraMatrix = DirectX::SimpleMath::Matrix;
		ConstantBuffer input(fixture.device.Get(), harness.reflection.Get(), "TestInput");
		ConstantBuffer constants(fixture.device.Get(), harness.reflection.Get(), "SSGICB");
		input.SetVariable("TestMotion", 2u);
		const Vector3 viewPoint(30, -20, 700);
		input.SetVariable("Depth", viewPoint.z);
		for (float yaw : { -0.2f, 0.15f }) {
			std::array<CameraMatrix, 2> previous{};
			CameraUpload::Constants uploaded{};
			std::array<Vector3, 2> expected;
			for (UINT eye = 0; eye < 2; ++eye) {
				const auto f = vr ? Frustums[eye] : Frustum{ 1.2f, 0.9f, 0, 0 };
				const auto inverse = CameraMatrix::CreateRotationY(yaw + eye * 0.03f) * CameraMatrix::CreateRotationX(0.07f) *
				                     CameraMatrix::CreateTranslation(3.0f + eye, -2.0f, 5.0f);
				expected[eye] = Vector3::Transform(viewPoint, inverse);
				auto& camera = CameraUpload::Util::cameras[eye];
				camera.viewMat = inverse.Invert();
				camera.projMat = CameraMatrix(f.xScale, 0, 0, 0, 0, f.yScale, 0, 0, 0, 0, 1, 1, 0, 0, -1, 0);
				auto& cache = CameraUpload::globals::game::frameBufferCached;
				cache.inverseViews[eye] = inverse.Transpose();
				cache.projections[eye] = camera.projMat.Transpose();
				cache.projections[eye]._13 = f.xOffset;
				cache.projections[eye]._23 = f.yOffset;
			}
			CameraUpload::Util::cameraReads = 0;
			CameraUpload::Update(vr, uploaded, previous);
			for (UINT eye = 0; eye < 2; ++eye) {
				const auto nextInverse = CameraMatrix::CreateRotationY(-yaw) * CameraMatrix::CreateTranslation(-5, 6, 8);
				CameraUpload::Util::cameras[eye].viewMat = nextInverse.Invert();
				CameraUpload::globals::game::frameBufferCached.inverseViews[eye] = nextInverse.Transpose();
			}
			CameraUpload::Update(vr, uploaded, previous);
			if (CameraUpload::Util::cameraReads != (vr ? 0u : 2u))
				throw std::runtime_error("VR must consume cached camera matrices without reading or inverting the camera table");
			constants.SetVariable("PrevInvViewMat", uploaded.PrevInvViewMat);
			constants.SetVariable("NDCToViewMul", uploaded.NDCToViewMul);
			constants.SetVariable("NDCToViewAdd", uploaded.NDCToViewAdd);
			for (UINT eye = 0; eye < (vr ? 2u : 1u); ++eye) {
				const auto f = vr ? Frustums[eye] : Frustum{ 1.2f, 0.9f, 0, 0 };
				input.SetVariable("Screen", std::array{ (f.xScale * viewPoint.x / viewPoint.z + f.xOffset) * 0.5f + 0.5f,
												0.5f - (f.yScale * viewPoint.y / viewPoint.z + f.yOffset) * 0.5f });
				input.SetVariable("Eye", eye);
				input.Bind(fixture.context.Get());
				constants.Bind(fixture.context.Get());
				const auto result = fixture.Run(harness);
				Near(result[0], expected[eye].x, "Uploaded previous inverse view must reconstruct the same world x under head turns", 0.002f);
				Near(result[1], expected[eye].y, "Uploaded previous inverse view must preserve camera translation", 0.002f);
				Near(result[2], expected[eye].z, "Uploaded previous inverse view must reconstruct the same world z under head turns", 0.002f);
			}
		}
	}

	void CheckCameraMotion(Fixture& fixture, Harness& harness, bool vr)
	{
		ConstantBuffer input(fixture.device.Get(), harness.reflection.Get(), "TestInput");
		std::unique_ptr<ConstantBuffer> camera;
		if (vr)
			camera = std::make_unique<ConstantBuffer>(fixture.device.Get(), harness.reflection.Get(), "FrameBuffer::PerFrame");
		input.SetVariable("TestMotion", 1u);
		const std::array screen{ 0.4f, 0.6f };
		const std::array position{ 30.125f, -20.375f, 700.0625f };
		input.SetVariable("Screen", screen);
		input.SetVariable("WorldRelativePosition", position);
		const std::array<Pixel, 2> origins{ Pixel{ 33554432, -16777216, 8388608, 0 }, Pixel{ -33554432, 16777216, -8388608, 0 } };
		const std::array<Pixel, 2> previousOrigins{ Pixel{ 33554428, -16777220, 8388610, 0 }, Pixel{ -33554436, 16777220, -8388610, 0 } };
		for (float degrees : { -10.0f, -3.0f, 0.0f, 6.0f, 10.0f }) {
			const float yaw = degrees * 3.14159265f / 180.0f;
			const float c = std::cos(yaw), s = std::sin(yaw);
			std::array<Matrix, 2> previousMatrices;
			for (UINT eye = 0; eye < 2; ++eye) {
				const auto f = Frustums[eye];
				previousMatrices[eye] = { f.xScale * c - f.xOffset * s, 0, f.xScale * s + f.xOffset * c, 0,
					-f.yOffset * s, f.yScale, f.yOffset * c, 0, -s, 0, c, -1, -s, 0, c, 0 };
			}
			if (camera) {
				camera->SetVariable("FrameBuffer::CameraPreviousViewProjUnjittered", previousMatrices);
				camera->SetVariable("FrameBuffer::CameraPosAdjust", origins);
				camera->SetVariable("FrameBuffer::CameraPreviousPosAdjust", previousOrigins);
			}
			for (UINT eye = 0; eye < (vr ? 2u : 1u); ++eye) {
				input.SetVariable("Eye", eye);
				input.Bind(fixture.context.Get());
				if (camera)
					camera->Bind(fixture.context.Get());
				const auto result = fixture.Run(harness);
				std::array<float, 2> expected = screen;
				if (vr) {
					const auto f = Frustums[eye];
					const float x = position[0] + (origins[eye][0] - previousOrigins[eye][0]);
					const float y = position[1] + (origins[eye][1] - previousOrigins[eye][1]);
					const float z = position[2] + (origins[eye][2] - previousOrigins[eye][2]);
					const float previousX = c * x + s * z, previousZ = -s * x + c * z;
					expected = { (f.xScale * previousX / previousZ + f.xOffset) * 0.5f + 0.5f,
						0.5f - (f.yScale * y / previousZ + f.yOffset) * 0.5f };
				}
				Near(result[0], expected[0], "Camera motion must use the previous projection and the matching eye origin");
				Near(result[1], expected[1], "Camera motion must preserve stationary surfaces during head turns");
			}
		}
		if (camera) {
			for (float invalidW : { 0.0f, -1.0f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity() }) {
				std::array<Matrix, 2> invalid{};
				invalid[0][15] = invalid[1][15] = invalidW;
				camera->SetVariable("FrameBuffer::CameraPreviousViewProjUnjittered", invalid);
				input.Bind(fixture.context.Get());
				camera->Bind(fixture.context.Get());
				const auto result = fixture.Run(harness);
				Near(result[0], screen[0], "Invalid camera projection must retain the conservative motion limit");
				Near(result[1], screen[1], "Invalid camera projection must not publish nonfinite coordinates");
			}
			std::array<Matrix, 2> overflow{};
			for (auto& matrix : overflow) {
				matrix[3] = matrix[7] = std::numeric_limits<float>::max();
				matrix[15] = std::numeric_limits<float>::min();
			}
			camera->SetVariable("FrameBuffer::CameraPreviousViewProjUnjittered", overflow);
			input.Bind(fixture.context.Get());
			camera->Bind(fixture.context.Get());
			const auto result = fixture.Run(harness);
			Near(result[0], screen[0], "Overflow during perspective division must retain conservative history limits");
			Near(result[1], screen[1], "Overflow during perspective division must not publish nonfinite coordinates");
		}
	}

	void CheckHistoryLimit(Fixture& fixture, bool vr)
	{
		enum class Scenario
		{
			Stationary,
			MovingObject,
			InvalidProjection,
			NonfiniteMotion,
			OutsideEye,
			FirstPerson
		};
		Harness harness(fixture.device.Get(), TestPass::History, vr, true, 1);
		Harness readback(fixture.device.Get(), TestPass::HistoryResult, vr, true, 1);
		ConstantBuffer input(fixture.device.Get(), readback.reflection.Get(), "TestInput");
		ConstantBuffer constants(fixture.device.Get(), harness.reflection.Get(), "SSGICB");
		ConstantBuffer camera(fixture.device.Get(), harness.reflection.Get(), "FrameBuffer::PerFrame");
		constexpr UINT width = 8, height = 4;
		const std::array dim{ float(width), float(height) }, rcpDim{ 1.0f / width, 1.0f / height };
		constants.SetVariable("FrameDim", dim);
		constants.SetVariable("RcpFrameDim", rcpDim);
		constants.SetVariable("RcpTexDim", rcpDim);
		constants.SetVariable("DepthFadeRange", std::array{ 0.0f, 5000.0f });
		constants.SetVariable("DepthDisocclusion", 1.0f);
		constants.SetVariable("MaxAccumFrames", 64u);
		const Matrix identity{ 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
		constants.SetVariable("PrevInvViewMat", std::array{ identity, identity });
		if (vr)
			camera.SetVariable("FrameBuffer::CameraViewInverse", std::array{ identity, identity });
		else
			camera.SetVariable("FrameBuffer::CameraViewInverse", identity);
		std::array<float, width * height> depths;
		depths.fill(1000.0f);
		std::array<Pixel, width * height> geometry;
		geometry.fill({ 1000, 0, 0, 0 });
		std::array<unsigned char, width * height> frames;
		frames.fill(31);
		std::array<float, width * height> ao;
		ao.fill(0.75f);
		HistoryTexture depth(fixture.device.Get(), width, height, DXGI_FORMAT_R32_FLOAT, sizeof(float), depths.data(), "Depth");
		HistoryTexture geo(fixture.device.Get(), width, height, DXGI_FORMAT_R32G32B32A32_FLOAT, sizeof(Pixel), geometry.data(), "Geometry");
		HistoryTexture motion(fixture.device.Get(), width, height, DXGI_FORMAT_R32G32B32A32_FLOAT, sizeof(Pixel), nullptr, "Motion");
		HistoryTexture history(fixture.device.Get(), width, height, DXGI_FORMAT_R8_UNORM, sizeof(unsigned char), frames.data(), "PreviousFrames");
		HistoryTexture previousAO(fixture.device.Get(), width, height, DXGI_FORMAT_R32_FLOAT, sizeof(float), ao.data(), "PreviousAO");
		HistoryTexture outputFrames(fixture.device.Get(), width, height, DXGI_FORMAT_R8_UNORM, sizeof(unsigned char), nullptr, "Frames", true);
		HistoryTexture outputAO(fixture.device.Get(), width, height, DXGI_FORMAT_R32_FLOAT, sizeof(float), nullptr, "AO", true);
		for (UINT eye = 0; eye < (vr ? 2u : 1u); ++eye) {
			const auto f = vr ? Frustums[eye] : Frustum{ 1.2f, 0.9f, 0, 0 };
			const std::array<UINT, 2> pixel{ 1 + (vr ? eye * width / 2 : 0), 1 };
			const float u = (pixel[0] + 0.5f) / width * (vr ? 2 : 1) - eye, v = (pixel[1] + 0.5f) / height;
			const float x = (2 * u - 1 - f.xOffset) / f.xScale, y = (1 - 2 * v - f.yOffset) / f.yScale;
			const auto transform = Util::ProjectionMath::MakeScreenToView(f.xScale, f.yScale, f.xOffset, f.yOffset, vr);
			constants.SetVariable("NDCToViewMul", Pixel{ transform.mulX, transform.mulY, transform.mulX, transform.mulY });
			constants.SetVariable("NDCToViewAdd", Pixel{ transform.addX, transform.addY, transform.addX, transform.addY });
			input.SetVariable("PixelCoord", pixel);
			for (float yaw : { -0.08f, 0.08f }) {
				const float c = std::cos(yaw), s = std::sin(yaw), z = -s * x + c;
				const std::array staticScreen{ (f.xScale * (c * x + s) / z + f.xOffset) * 0.5f + 0.5f,
					0.5f - (f.yScale * y / z + f.yOffset) * 0.5f };
				const Matrix previousProjection{ f.xScale * c - f.xOffset * s, 0, f.xScale * s + f.xOffset * c, 0,
					-f.yOffset * s, f.yScale, f.yOffset * c, 0, -s, 0, c, -1, -s, 0, c, 0 };
				for (auto scenario : { Scenario::Stationary, Scenario::MovingObject, Scenario::InvalidProjection,
						 Scenario::NonfiniteMotion, Scenario::OutsideEye, Scenario::FirstPerson }) {
					Matrix projection = previousProjection;
					if (scenario == Scenario::InvalidProjection)
						projection = {};
					if (vr)
						camera.SetVariable("FrameBuffer::CameraPreviousViewProjUnjittered", std::array{ projection, projection });
					const float residual = scenario == Scenario::MovingObject ? 0.04f : 0.0f;
					Pixel velocity{ staticScreen[0] - u + residual, staticScreen[1] - v, 0, 0 };
					if (scenario == Scenario::NonfiniteMotion)
						velocity[0] = std::numeric_limits<float>::quiet_NaN();
					if (scenario == Scenario::OutsideEye)
						velocity[0] = 2.0f;
					depths.fill(scenario == Scenario::FirstPerson ? 10.0f : 1000.0f);
					fixture.context->UpdateSubresource(depth.texture.Get(), 0, nullptr, depths.data(), width * sizeof(float), 0);
					std::array<Pixel, width * height> velocities;
					velocities.fill(velocity);
					fixture.context->UpdateSubresource(motion.texture.Get(), 0, nullptr, velocities.data(), width * sizeof(Pixel), 0);
					ID3D11ShaderResourceView* sources[]{ depth.source.Get(), nullptr, geo.source.Get(), motion.source.Get(), history.source.Get(), previousAO.source.Get() };
					fixture.context->CSSetShaderResources(1, 6, sources);
					ID3D11UnorderedAccessView* targets[]{ outputFrames.target.Get(), outputAO.target.Get() };
					fixture.context->CSSetUnorderedAccessViews(1, 2, targets, nullptr);
					constants.Bind(fixture.context.Get());
					camera.Bind(fixture.context.Get());
					fixture.context->CSSetShader(harness.shader.Get(), nullptr, 0);
					fixture.context->Dispatch(1, 1, 1);
					fixture.context->ClearState();
					ID3D11ShaderResourceView* outputs[]{ outputFrames.source.Get(), outputAO.source.Get() };
					fixture.context->CSSetShaderResources(0, 2, outputs);
					input.Bind(fixture.context.Get());
					const auto result = fixture.Run(readback);
					const bool rejectHistory = scenario == Scenario::NonfiniteMotion || scenario == Scenario::OutsideEye || scenario == Scenario::FirstPerson;
					const float expectedFrames = rejectHistory ? 1.0f : (vr && scenario == Scenario::Stationary ? 32.0f : 2.0f);
					Near(result[0], expectedFrames, "Production history must cancel only valid VR camera motion and reject invalid motion or first-person depth", 0.01f);
					Near(result[1], rejectHistory ? 0.0f : 0.75f, "Production reprojection must retain valid AO and reject invalid history");
				}
			}
		}
	}

	void CheckNoise(Fixture& fixture, bool vr, bool temporal, UINT scale)
	{
		Harness harness(fixture.device.Get(), TestPass::Noise, vr, temporal, scale);
		ConstantBuffer input(fixture.device.Get(), harness.reflection.Get(), "TestInput");
		ConstantBuffer shared(fixture.device.Get(), harness.reflection.Get(), "SharedData::SharedData");
		std::unique_ptr<ConstantBuffer> constants;
		if (vr)
			constants = std::make_unique<ConstantBuffer>(fixture.device.Get(), harness.reflection.Get(), "SSGICB");
		for (UINT width : { 1536u, 1200u, 31u, 29u, 7u, 3u, 1u }) {
			if (constants)
				constants->SetVariable("FrameDim", std::array{ float(width), 768.0f });
			const UINT outputWidth = width / scale;
			if (outputWidth == 0)
				continue;
			const UINT split = static_cast<UINT>(std::ceil(float(width) / scale * 0.5f - 0.5f));
			for (UINT frame : { 0u, 1u, 63u, 64u, 69u })
				for (UINT taaFrame : { 0u, 7u })
					for (UINT eye = 0; eye < (vr ? 2u : 1u); ++eye) {
						const UINT start = eye == 0 ? 0u : split;
						const UINT count = (vr && eye == 0 ? split : outputWidth) - start;
						if (count == 0)
							continue;
						for (UINT x : { 0u, std::min(1u, count - 1), count - 1 }) {
							input.SetVariable("PixelCoord", std::array{ x + start, 129u });
							input.SetVariable("Eye", eye);
							shared.SetVariable("SharedData::FrameCount", taaFrame);
							shared.SetVariable("SharedData::FrameCountAlwaysActive", frame);
							input.Bind(fixture.context.Get());
							shared.Bind(fixture.context.Get());
							if (constants)
								constants->Bind(fixture.context.Get());
							auto* noise = fixture.noiseView.Get();
							fixture.context->CSSetShaderResources(3, 1, &noise);
							const auto result = fixture.Run(harness);
							const UINT expectedFrame = temporal ? frame : taaFrame;
							Near(result[0], (x % 128) / 127.0f, "Noise must advance one texel per eye-local pixel");
							Near(result[1], (1 + (expectedFrame % 64) * 128) / 8191.0f, "Temporal denoising must advance noise with TAA disabled");
							Near(result[2], float(expectedFrame), "Stateless noise must retain its TAA frame sequence");
						}
					}
		}
	}
}

int main()
{
	try {
		Fixture fixture;
		for (bool vr : { false, true }) {
			Harness harness(fixture.device.Get(), TestPass::Projection, vr, true, 1);
			CheckPositions(fixture, harness, vr);
			CheckUploadedHistory(fixture, harness, vr);
			CheckCameraMotion(fixture, harness, vr);
			CheckHistoryLimit(fixture, vr);
			for (UINT scale : { 1u, 2u, 4u })
				for (bool temporal : { false, true })
					CheckNoise(fixture, vr, temporal, scale);
		}
		std::cout << "Passed off-axis reconstruction, previous-view upload, production history limits and per-eye temporal noise cases\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
