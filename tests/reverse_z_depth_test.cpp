#ifndef NOMINMAX
#	define NOMINMAX
#endif
#include "ShaderPackageIncludes.h"
#include "Utils/DepthConvention.h"
#include "Utils/NativeDepthShader.h"
#include "d3d11_shader_test.h"
#include "d3d_resource_naming.h"

#include <DirectXMath.h>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <d3d11.h>
#include <d3d11shader.h>
#include <d3dcompiler.h>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>
#include <winrt/base.h>
#include <wrl/implements.h>

namespace
{
	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}
	struct ShaderIdentity final : Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, ID3D11VertexShader>
	{
		explicit ShaderIdentity(std::atomic<unsigned>* a_destroyed) : destroyed(a_destroyed) {}
		~ShaderIdentity() { ++*destroyed; }
		void STDMETHODCALLTYPE GetDevice(ID3D11Device** device) override { *device = nullptr; }
		HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
		HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
		HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
		std::atomic<unsigned>* destroyed;
	};
	void TestShaderRegistry()
	{
		std::atomic<unsigned> destroyed{ 0 };
		{
			Depth::NativeVertexShaderRegistry registry;
			auto original = Microsoft::WRL::Make<ShaderIdentity>(&destroyed);
			auto* identity = original.Get();
			Require(registry.Classify(identity) == Depth::NativeVertexProgram::Other, "Unregistered shader was classified");
			registry.Register(identity, Depth::NativeVertexProgram::NearPlane);
			registry.Register(identity, Depth::NativeVertexProgram::NearPlane);
			original.Reset();
			Require(destroyed == 0 && registry.Classify(identity) == Depth::NativeVertexProgram::NearPlane,
				"Registry did not retain the original shader identity");
			std::atomic<bool> valid{ true };
			std::jthread reader([&](std::stop_token stop) {
				while (!stop.stop_requested())
					if (registry.Classify(identity) != Depth::NativeVertexProgram::NearPlane)
						valid.store(false, std::memory_order_relaxed);
			});
			for (unsigned generation = 0; generation < 128; ++generation) {
				auto shader = Microsoft::WRL::Make<ShaderIdentity>(&destroyed);
				const auto program = generation % 2 ? Depth::NativeVertexProgram::NearPlane : Depth::NativeVertexProgram::Occluder;
				registry.Register(shader.Get(), program);
				Require(registry.Classify(shader.Get()) == program, "New shader classification was not published before return");
			}
			reader.request_stop();
			reader.join();
			Require(valid && destroyed == 0, "Concurrent publication lost an older shader generation");
			Require(registry.Classify(nullptr) == Depth::NativeVertexProgram::Other, "Null shader was classified");
		}
		Require(destroyed == 129, "Registry did not release all retained shader generations");
	}
	struct Matrix
	{
		float m[4][4];
	};
	using namespace DirectX;
	Matrix Store(FXMMATRIX value)
	{
		Matrix result;
		XMStoreFloat4x4(reinterpret_cast<XMFLOAT4X4*>(&result), value);
		return result;
	}
	XMMATRIX Load(const Matrix& value) { return XMLoadFloat4x4(reinterpret_cast<const XMFLOAT4X4*>(&value)); }
	void TestMatrices()
	{
		Require(Depth::IsValidRange(1, 100000), "Valid scene depth range rejected");
		for (auto range : { std::array{ 0.0, 10.0 }, std::array{ -1.0, 10.0 }, std::array{ 10.0, 10.0 },
				 std::array{ 20.0, 10.0 }, std::array{ 1.0, std::numeric_limits<double>::infinity() } })
			Require(!Depth::IsValidRange(range[0], range[1]), "Invalid camera depth range accepted");
		for (float eye : { -0.03f, 0.03f }) {
			const auto standard = XMMatrixPerspectiveOffCenterLH(-0.8f + eye, 1.2f + eye, -0.7f, 0.9f, 1.0f, 100000.0f);
			auto reversed = Store(standard);
			Depth::SetReverseProjection(reversed, 1, 100000);
			for (float z : { 1.0f, 2.0f, 100.0f, 10000.0f, 100000.0f }) {
				const auto position = XMVectorSet(eye, 0.2f, z, 1);
				const auto projected = XMVector4Transform(position, Load(reversed));
				const auto depth = XMVectorGetZ(projected) / XMVectorGetW(projected);
				const auto reconstructed = Depth::Linearize(depth, 1, 100000, Depth::Convention::Reversed);
				Require(std::abs(reconstructed - z) < (std::max)(1e-4, double(z) * 2e-6), "Reverse depth reconstruction lost precision");
			}
			const auto view = XMMatrixLookToLH(XMVectorSet(50, -13, 200, 1), XMVectorSet(0.3f, 0.2f, 1, 0), XMVectorSet(0, 1, 0, 0));
			auto combined = Store(XMMatrixMultiply(view, standard));
			Depth::SetReverseProjection(combined, 1, 100000);
			const auto rebuilt = Store(XMMatrixMultiply(view, Load(reversed)));
			for (int r = 0; r < 4; ++r)
				for (int c = 0; c < 4; ++c)
					Require(std::abs(combined.m[r][c] - rebuilt.m[r][c]) < 1e-5f, "Translated camera depth disagrees with its projection");
			auto uploaded = Store(XMMatrixTranspose(standard));
			Depth::SetReverseUpload(uploaded, 1, 100000);
			const auto expected = Store(XMMatrixTranspose(Load(reversed)));
			Require(std::memcmp(&expected, &uploaded, sizeof(expected)) == 0, "GPU and engine matrix transformations differ");
			auto inverse = Store(XMMatrixInverse(nullptr, Load(uploaded)));
			const auto identity = XMMatrixMultiply(Load(uploaded), Load(inverse));
			const auto product = Store(identity);
			for (int r = 0; r < 4; ++r)
				for (int c = 0; c < 4; ++c)
					Require(std::abs(product.m[r][c] - (r == c ? 1.0f : 0.0f)) < 1e-5f, "Native reversed depth uses an incompatible inverse");
			Depth::SetReverseProjection(reversed, 1, 100000);
			const auto original = expected;
			reversed = Store(XMMatrixTranspose(Load(reversed)));
			for (int r = 0; r < 4; ++r)
				for (int c = 0; c < 4; ++c)
					Require(std::abs(original.m[r][c] - reversed.m[r][c]) < 1e-6f, "Direct reverse projection is not idempotent");
		}
	}
	void TestMaskIdentity()
	{
		for (const auto& [shader, nearPlane] : {
				 std::pair{ "float4 main(float3 p:POSITION):SV_Position{return float4(p.xy,0,1);}", true },
				 std::pair{ "float4 main(float3 p:POSITION, float2 unused:TEXCOORD0):SV_Position{return float4(p.xy,0,1);}", true },
				 std::pair{ "float4 main(float3 p:POSITION):SV_Position{return float4(p.xy,1,1);}", false },
				 std::pair{ "float4 main(float3 p:POSITION):SV_Position{return float4(p,1);}", false },
				 std::pair{ "cbuffer C {float4x4 m;} float4 main(float3 p:POSITION):SV_Position{return mul(m,float4(p,1));}", false } }) {
			Microsoft::WRL::ComPtr<ID3DBlob> code, errors;
			Require(SUCCEEDED(D3DCompile(shader, std::strlen(shader), nullptr, nullptr, nullptr, "main", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors)), "Mask identity fixture did not compile");
			Require(Depth::IsFixedNearPlaneVertexProgram(code->GetBufferPointer(), code->GetBufferSize()) == nearPlane, "Mask adapter matched the wrong vertex program");
			Microsoft::WRL::ComPtr<ID3DBlob> stripped;
			Require(SUCCEEDED(D3DStripShader(code->GetBufferPointer(), code->GetBufferSize(), D3DCOMPILER_STRIP_REFLECTION_DATA, &stripped)),
				"Mask identity fixture could not strip reflection data");
			Require(Depth::IsFixedNearPlaneVertexProgram(stripped->GetBufferPointer(), stripped->GetBufferSize()) == nearPlane,
				"Mask adapter requires optional reflection data");
		}
	}
	std::string WaterFunction(const std::string& source, const char* signature)
	{
		const auto start = source.find(signature);
		Require(start != std::string::npos, "Production Water helper missing");
		auto end = source.find('{', start);
		unsigned depth = 1;
		while (++end < source.size() && depth) {
			if (source[end] == '{')
				++depth;
			if (source[end] == '}')
				--depth;
		}
		Require(depth == 0, "Production Water helper is incomplete");
		return source.substr(start, end - start);
	}
	void TestWaterProjection(bool shadowDepth = false)
	{
		using D3D11ShaderTest::Check;
		std::ifstream waterFile("package/Shaders/Water.hlsl");
		const std::string water{ std::istreambuf_iterator<char>(waterFile), {} };
		std::ifstream shadowFile("package/Shaders/Common/ShadowSampling.hlsli");
		const std::string shadow{ std::istreambuf_iterator<char>(shadowFile), {} };
		const auto source = std::string("cbuffer TestInputs : register(b0) { float4 Samples[8]; };\n") +
		                    (shadowDepth ? std::string("#include \"Common/FrameBuffer.hlsli\"\nnamespace ShadowSampling {\n") +
											   WaterFunction(shadow, "float GetShadowDepth(") + "\n}\n" :
										   std::string("#include \"Common/ReverseZ.hlsli\"\n") +
											   WaterFunction(water, "float CalculateDepthMultFromUV(") +
											   "\n" +
											   WaterFunction(water, "float ResolveScreenDepthWater(")) +
		                    R"(
RWBuffer<float> Output : register(u0);
[numthreads(8, 1, 1)] void main(uint3 id : SV_DispatchThreadID) {
    float4 sample = Samples[id.x];
#ifdef TEST_SHADOW_DEPTH
    Output[id.x] = ShadowSampling::GetShadowDepth(sample.xyz, (uint)sample.w);
#else
    Output[id.x] = CalculateDepthMultFromUV(sample.xy, ResolveScreenDepthWater(sample.z), (uint)sample.w);
#endif
})";
		winrt::com_ptr<ID3D11Device> device;
		winrt::com_ptr<ID3D11DeviceContext> context;
		Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
			D3D11_SDK_VERSION, device.put(), nullptr, context.put()));
		for (const auto& [reversed, reverseProjection] : { std::pair{ false, false }, std::pair{ true, true }, std::pair{ true, false } }) {
			D3D_SHADER_MACRO defines[]{ { "VR", nullptr }, { reversed ? "REVERSE_Z" : "STANDARD_Z", nullptr },
				{ shadowDepth ? "TEST_SHADOW_DEPTH" : "TEST_WATER_PROJECTION", nullptr }, { nullptr, nullptr } };
			PackageIncludes includes{ "package/Shaders" };
			winrt::com_ptr<ID3DBlob> code, errors;
			const auto result = D3DCompile(source.data(), source.size(), "WaterProjection", defines, &includes,
				"main", "cs_5_0", D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, code.put(), errors.put());
			if (errors)
				std::cerr << static_cast<const char*>(errors->GetBufferPointer());
			Check(result);
			winrt::com_ptr<ID3D11ShaderReflection> reflection;
			Check(D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(reflection.put())));
			D3D11ShaderTest::ConstantBuffer frame(device.get(), reflection.get(), "FrameBuffer::PerFrame");
			D3D11ShaderTest::ConstantBuffer inputs(device.get(), reflection.get(), "TestInputs");
			const auto setCameraMatrix = [&](const char* name, const std::array<Matrix, 2>& matrices) {
				frame.SetVariable(name, matrices);
			};
			std::array<Matrix, 2> projections, inverses;
			std::array<Matrix, 2> views, viewProjections;
			std::array<XMFLOAT4, 8> samples;
			std::array<float, 8> expected;
			const float nearPlane = shadowDepth ? 5.0f : 1.0f, farPlane = shadowDepth ? 50000.0f : 100000.0f;
			for (unsigned eye = 0; eye < 2; ++eye) {
				const auto cameraEye = eye;
				const float offset = cameraEye ? 0.03f : -0.03f;
				const auto standard = XMMatrixPerspectiveOffCenterLH(-0.8f + offset, 1.2f + offset, -0.7f, 0.9f, nearPlane, farPlane);
				auto native = Store(standard);
				if (reverseProjection)
					Depth::SetReverseProjection(native, nearPlane, farPlane);
				projections[eye] = Store(XMMatrixTranspose(Load(native)));
				inverses[eye] = Store(XMMatrixTranspose(XMMatrixInverse(nullptr, Load(native))));
				const float yaw = 0.3f * cameraEye, pitch = 0.4f * cameraEye;
				const auto cameraView = XMMatrixLookToLH(XMVectorSet(5.0f * cameraEye, -3.0f * cameraEye, 2.0f * cameraEye, 1),
					XMVectorSet(std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch), 0), XMVectorSet(0, 1, 0, 0));
				views[eye] = Store(XMMatrixTranspose(cameraView));
				viewProjections[eye] = Store(XMMatrixTranspose(XMMatrixMultiply(cameraView, Load(native))));
				for (unsigned point = 0; point < 4; ++point) {
					const float distance = shadowDepth ? std::array{ 0.0f, 10.0f, 10000.0f, 200000.0f }[point] :
					                                     std::array{ 1.0f, 10.0f, 1000.0f, 10000.0f }[point];
					if (shadowDepth) {
						samples[eye * 4 + point] = { 0.3f * distance, 0.2f, distance, float(cameraEye) };
						expected[eye * 4 + point] = XMVectorGetZ(XMVector3TransformCoord(XMLoadFloat4(&samples[eye * 4 + point]), cameraView));
						continue;
					}
					const auto clip = XMVector4Transform(XMVectorSet(offset, 0.2f, distance, 1), standard);
					const float standardDepth = XMVectorGetZ(clip) / XMVectorGetW(clip);
					const float x = 0.25f + 0.1f * point, y = 0.35f + 0.05f * eye;
					samples[eye * 4 + point] = { x, y, reversed ? 1.0f - standardDepth : standardDepth, float(cameraEye) };
					const auto adjusted = XMVectorSet(2 * x - 1, 2 * y - 1, standardDepth * 1.01f - 0.01f, 1);
					const auto view = XMVector4Transform(adjusted, XMMatrixInverse(nullptr, standard));
					expected[eye * 4 + point] = XMVectorGetX(XMVector3Length(XMVectorScale(view, 1.0f / XMVectorGetW(view))));
				}
			}
			if (reversed)
				setCameraMatrix("FrameBuffer::CameraProj", projections);
			if (shadowDepth) {
				setCameraMatrix("FrameBuffer::CameraView", views);
				setCameraMatrix("FrameBuffer::CameraViewProj", viewProjections);
			} else {
				setCameraMatrix("FrameBuffer::CameraProjInverse", inverses);
			}
			inputs.SetVariable("Samples", samples);
			frame.Bind(context.get());
			inputs.Bind(context.get());
			winrt::com_ptr<ID3D11ComputeShader> shader;
			Check(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, shader.put()));
			Util::SetResourceName(shader.get(), "ReverseZDepthTest::WaterProjection");
			D3D11_BUFFER_DESC desc{};
			desc.ByteWidth = sizeof(expected);
			desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
			winrt::com_ptr<ID3D11Buffer> output, staging;
			Check(device->CreateBuffer(&desc, nullptr, output.put()));
			Util::SetResourceName(output.get(), "ReverseZDepthTest::WaterOutput");
			D3D11_UNORDERED_ACCESS_VIEW_DESC view{};
			view.Format = DXGI_FORMAT_R32_FLOAT;
			view.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
			view.Buffer.NumElements = static_cast<UINT>(expected.size());
			winrt::com_ptr<ID3D11UnorderedAccessView> uav;
			Check(device->CreateUnorderedAccessView(output.get(), &view, uav.put()));
			Util::SetResourceName(uav.get(), "ReverseZDepthTest::WaterOutput UAV");
			desc.BindFlags = 0;
			desc.Usage = D3D11_USAGE_STAGING;
			desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			Check(device->CreateBuffer(&desc, nullptr, staging.put()));
			Util::SetResourceName(staging.get(), "ReverseZDepthTest::WaterReadback");
			auto* rawView = uav.get();
			context->CSSetUnorderedAccessViews(0, 1, &rawView, nullptr);
			context->CSSetShader(shader.get(), nullptr, 0);
			context->Dispatch(1, 1, 1);
			context->ClearState();
			context->CopyResource(staging.get(), output.get());
			D3D11_MAPPED_SUBRESOURCE mapped{};
			Check(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped));
			std::array<float, 8> actual;
			std::memcpy(actual.data(), mapped.pData, sizeof(actual));
			context->Unmap(staging.get(), 0);
			for (size_t i = 0; i < actual.size(); ++i)
				Require(std::isfinite(actual[i]) && std::abs(actual[i] - expected[i]) <= std::max(1e-4f, std::abs(expected[i]) * (shadowDepth ? 1e-5f : 0.005f)),
					shadowDepth ? "Shadow cascade distance does not match the receiver's view-space depth" :
								  "Water adjusted depth is incompatible with its eye inverse");
		}
	}
	void TestWaterShaders()
	{
		unsigned count = 0;
		for (bool reversed : { false, true })
			for (bool unified : { false, true })
				for (const auto& [technique, alphaDepth, flowmap] : {
						 std::tuple{ "SIMPLE", false, false }, std::tuple{ "STENCIL", false, false },
						 std::tuple{ "LOD", false, false }, std::tuple{ "UNDERWATER", false, false },
						 std::tuple{ "SPECULAR", false, false }, std::tuple{ "SPECULAR", true, false },
						 std::tuple{ "SPECULAR", false, true } })
					for (const char* stage : { "VSHADER", "PSHADER" }) {
						std::vector<D3D_SHADER_MACRO> defines{ { stage, nullptr }, { "WATER", nullptr }, { "FOG", nullptr },
							{ technique, nullptr }, { "NUM_SPECULAR_LIGHTS", "0" }, { "VC", nullptr } };
						if (std::strcmp(technique, "SPECULAR") == 0 || std::strcmp(technique, "UNDERWATER") == 0) {
							defines.push_back({ "DEPTH", nullptr });
							defines.push_back({ "REFRACTIONS", nullptr });
							defines.push_back({ "NORMAL_TEXCOORD", nullptr });
						}
						if (alphaDepth)
							defines.push_back({ "VERTEX_ALPHA_DEPTH", nullptr });
						if (flowmap)
							defines.push_back({ "FLOWMAP", nullptr });
						defines.push_back({ "VR", nullptr });
						if (reversed)
							defines.push_back({ "REVERSE_Z", nullptr });
						if (unified)
							defines.push_back({ "UNIFIED_WATER", nullptr });
						defines.push_back({ nullptr, nullptr });
						PackageIncludes includes{ "package/Shaders" };
						winrt::com_ptr<ID3DBlob> code, errors;
						const auto result = D3DCompileFromFile(L"package/Shaders/Water.hlsl", defines.data(), &includes, "main",
							std::strcmp(stage, "VSHADER") == 0 ? "vs_5_0" : "ps_5_0",
							D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, code.put(), errors.put());
						if (FAILED(result) && errors)
							std::cerr << static_cast<const char*>(errors->GetBufferPointer());
						Require(SUCCEEDED(result), "Production Water shader failed to compile");
						++count;
					}
		std::cout << "Water: " << count << " VR, depth and readiness shader variants compiled\n";
	}
	void TestWaterSurfaceShaders()
	{
		unsigned count = 0;
		for (bool reversed : { false, true })
			for (bool unified : { false, true })
				for (bool vertexColors : { false, true })
					for (bool alphaDepth : { false, true })
						for (unsigned lighting = 0; lighting < 5; ++lighting) {
							auto includes = PackageIncludes::AllFeatures(".");
							std::vector<D3D_SHADER_MACRO> defines{
								{ "PSHADER", "1" }, { "SPECULAR", "1" }, { "NUM_SPECULAR_LIGHTS", "0" },
								{ "DEPTH", "1" }, { "REFRACTIONS", "1" }, { "NORMAL_TEXCOORD", "1" }
							};
							defines.push_back({ "VR", "1" });
							if (reversed)
								defines.push_back({ "REVERSE_Z", "1" });
							if (unified)
								defines.push_back({ "UNIFIED_WATER", "1" });
							if (vertexColors)
								defines.push_back({ "VC", "1" });
							if (alphaDepth)
								defines.push_back({ "VERTEX_ALPHA_DEPTH", "1" });
							if (lighting > 0)
								defines.push_back({ "VOLUMETRIC_SHADOWS", "1" });
							if (lighting == 2 || lighting == 4)
								defines.push_back({ "SKYLIGHTING", "1" });
							if (lighting >= 3) {
								defines.push_back({ "TERRAIN_SHADOWS", "1" });
								defines.push_back({ "CLOUD_SHADOWS", "1" });
							}
							defines.push_back({ nullptr, nullptr });
							winrt::com_ptr<ID3DBlob> code, errors;
							const auto result = D3DCompileFromFile(L"package/Shaders/Water.hlsl", defines.data(), &includes,
								"main", "ps_5_0", D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_WARNINGS_ARE_ERRORS,
								0, code.put(), errors.put());
							if (errors)
								std::cerr << static_cast<const char*>(errors->GetBufferPointer());
							Require(SUCCEEDED(result), "Water surface lighting shader failed to compile");
							winrt::com_ptr<ID3D11ShaderReflection> reflection;
							D3D11ShaderTest::Check(D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(reflection.put())));
							if (lighting == 0) {
								D3D11_SHADER_INPUT_BIND_DESC binding{};
								const auto bound = reflection->GetResourceBindingDescByName("DepthTex", &binding);
								if (alphaDepth) {
									Require(FAILED(bound), "Vertex-alpha water must not read scene depth");
								} else {
									D3D11ShaderTest::Check(bound);
									winrt::com_ptr<ID3DBlob> assembly;
									D3D11ShaderTest::Check(D3DDisassemble(code->GetBufferPointer(), code->GetBufferSize(), 0, nullptr, assembly.put()));
									std::istringstream lines(static_cast<const char*>(assembly->GetBufferPointer()));
									const auto depthRegister = ", t" + std::to_string(binding.BindPoint) + ".";
									unsigned reads = 0;
									unsigned derivatives = 0;
									for (std::string line; std::getline(lines, line);) {
										reads += line.find("ld_indexable(texture2d)") != std::string::npos && line.find(depthRegister) != std::string::npos;
										derivatives += line.find("deriv_rtx") != std::string::npos || line.find("deriv_rty") != std::string::npos;
									}
									Require(reads == 2, "Water must only read primary and refraction scene depths");
									if (!unified)
										Require(derivatives == 0, "Native water must not evaluate shallow-blend derivatives");
								}
							}
							++count;
						}
		std::cout << "Water surface: " << count << " lighting/vertex-alpha/VC permutations compiled; depth-read budget verified\n";
	}
	void TestSceneVertexShaders()
	{
		for (const auto& [path, furVariants] : { std::pair{ L"package/Shaders/Effect.hlsl", 1 }, std::pair{ L"package/Shaders/Lighting.hlsl", 3 } }) {
			for (int furVariant = 0; furVariant < furVariants; ++furVariant) {
				{
					for (bool reversed : { true, false }) {
						for (bool skinned : { false, true }) {
							for (bool motionVectors : { false, true }) {
								std::vector<D3D_SHADER_MACRO> defines{ { "VSHADER", nullptr }, { "NORMALS", nullptr } };
								defines.push_back({ "VR", nullptr });
								if (reversed)
									defines.push_back({ "REVERSE_Z", nullptr });
								if (skinned)
									defines.push_back({ "SKINNED", nullptr });
								if (motionVectors)
									defines.push_back({ "MOTIONVECTORS_NORMALS", nullptr });
								if (furVariants > 1)
									defines.push_back({ "SNOW_COVER", nullptr });
								if (furVariant > 0)
									defines.push_back({ "FUR_SHELLS", nullptr });
								if (furVariant > 1)
									defines.push_back({ "MODELSPACENORMALS", nullptr });
								defines.push_back({ nullptr, nullptr });
								PackageIncludes includes{ "package/Shaders", "features/Fur Shells/Shaders" };
								winrt::com_ptr<ID3DBlob> code, errors;
								const auto result = D3DCompileFromFile(path, defines.data(), &includes, "main", "vs_5_0",
									D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3,
									0, code.put(), errors.put());
								if (errors)
									std::cerr << static_cast<const char*>(errors->GetBufferPointer());
								Require(SUCCEEDED(result), "Production scene vertex shader failed to compile");
								winrt::com_ptr<ID3D11ShaderReflection> reflection;
								Require(SUCCEEDED(D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(reflection.put()))), "Scene shader reflection failed");
								D3D11_SHADER_DESC shaderDesc{};
								Require(SUCCEEDED(reflection->GetDesc(&shaderDesc)), "Scene shader resource reflection failed");
								UINT frameBindings = 0;
								for (UINT resource = 0; resource < shaderDesc.BoundResources; ++resource) {
									D3D11_SHADER_INPUT_BIND_DESC binding{};
									Require(SUCCEEDED(reflection->GetResourceBindingDesc(resource, &binding)), "Scene shader binding reflection failed");
									if (binding.Type == D3D_SIT_CBUFFER && binding.BindPoint == 12)
										++frameBindings;
								}
								Require(frameBindings == 1, "Scene vertex shader must have exactly one active b12 buffer");
								auto* frame = reflection->GetConstantBufferByName("VS_PerFrame");
								for (const auto& [name, offset] : { std::pair{ "Proj", 128u },
										 std::pair{ "ViewProj", 256u } }) {
									D3D11_SHADER_VARIABLE_DESC variable{};
									Require(SUCCEEDED(frame->GetVariableByName(name)->GetDesc(&variable)) && variable.StartOffset == offset,
										"Scene vertex frame constants changed their native offsets");
								}
								if (skinned) {
									D3D11_SHADER_VARIABLE_DESC pivot{};
									Require(SUCCEEDED(frame->GetVariableByName("BonesPivot")->GetDesc(&pivot)) && pivot.StartOffset == 1280u,
										"Scene vertex skinning pivot changed its native offset");
								}
							}
						}
					}
				}
			}
		}
	}
	struct StencilTexture
	{
		winrt::com_ptr<ID3D11Texture2D> texture;
		winrt::com_ptr<ID3D11DepthStencilView> dsv;
		winrt::com_ptr<ID3D11ShaderResourceView> depth, stencil;
	};

	StencilTexture CreateStencilTexture(ID3D11Device* device, UINT width, UINT height, bool reversed,
		const std::vector<uint8_t>& stencilValues, float depthValue)
	{
		using D3D11ShaderTest::Check;
		Require(stencilValues.size() == size_t(width) * height, "Invalid stencil fixture dimensions");
		std::vector<uint64_t> floatPixels(stencilValues.size());
		std::vector<uint32_t> normalizedPixels(stencilValues.size());
		for (size_t i = 0; i < stencilValues.size(); ++i) {
			floatPixels[i] = std::bit_cast<uint32_t>(depthValue) | (uint64_t(stencilValues[i]) << 32);
			normalizedPixels[i] = uint32_t(depthValue * 0xFFFFFFu) | (uint32_t(stencilValues[i]) << 24);
		}
		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = width;
		desc.Height = height;
		desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
		desc.Format = reversed ? DXGI_FORMAT_R32G8X24_TYPELESS : DXGI_FORMAT_R24G8_TYPELESS;
		desc.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
		D3D11_SUBRESOURCE_DATA initial{ reversed ? static_cast<const void*>(floatPixels.data()) : normalizedPixels.data(), width * (reversed ? 8u : 4u), 0 };
		StencilTexture result;
		Check(device->CreateTexture2D(&desc, &initial, result.texture.put()));
		Util::SetResourceName(result.texture.get(), "StencilTest::DepthStencil");
		D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
		dsvDesc.Format = reversed ? DXGI_FORMAT_D32_FLOAT_S8X24_UINT : DXGI_FORMAT_D24_UNORM_S8_UINT;
		dsvDesc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
		Check(device->CreateDepthStencilView(result.texture.get(), &dsvDesc, result.dsv.put()));
		Util::SetResourceName(result.dsv.get(), "StencilTest::DepthStencil DSV");
		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		srvDesc.Texture2D.MipLevels = 1;
		srvDesc.Format = reversed ? DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS : DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
		Check(device->CreateShaderResourceView(result.texture.get(), &srvDesc, result.depth.put()));
		Util::SetResourceName(result.depth.get(), "StencilTest::Depth SRV");
		srvDesc.Format = reversed ? DXGI_FORMAT_X32_TYPELESS_G8X24_UINT : DXGI_FORMAT_X24_TYPELESS_G8_UINT;
		Check(device->CreateShaderResourceView(result.texture.get(), &srvDesc, result.stencil.put()));
		Util::SetResourceName(result.stencil.get(), "StencilTest::Stencil SRV");
		return result;
	}

	void TestShadowRaymarchShaders()
	{
		PackageIncludes includes{ "package/Shaders", "features/Screen-Space Shadows/Shaders" };
		for (bool reversed : { false, true }) {
			for (bool right : { false, true }) {
				std::vector<D3D_SHADER_MACRO> defines{ { "CSHADER", "1" }, { "VR", "1" }, { "SAMPLE_COUNT", "64" } };
				if (right)
					defines.push_back({ "RIGHT", "1" });
				if (reversed)
					defines.push_back({ "REVERSE_Z", "1" });
				defines.push_back({ nullptr, nullptr });
				winrt::com_ptr<ID3DBlob> code, errors;
				// FXC verifies that all lanes reach the group barrier after foveated rejection.
				const auto result = D3DCompileFromFile(L"features/Screen-Space Shadows/Shaders/ScreenSpaceShadows/RaymarchCS.hlsl",
					defines.data(), &includes, "main", "cs_5_0",
					D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3,
					0, code.put(), errors.put());
				if (errors)
					std::cerr << static_cast<const char*>(errors->GetBufferPointer());
				D3D11ShaderTest::Check(result);
			}
		}
	}

	void TestUpscaleStencil()
	{
		using D3D11ShaderTest::Check;
		constexpr UINT width = 48, height = 24;
		winrt::com_ptr<ID3D11Device> device;
		winrt::com_ptr<ID3D11DeviceContext> context;
		Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
			D3D11_SDK_VERSION, device.put(), nullptr, context.put()));
		PackageIncludes includes{ "package/Shaders", "features/Upscaling/Shaders" };
		const D3D_SHADER_MACRO vertexDefines[]{ { "VSHADER", "1" }, { nullptr, nullptr } };
		winrt::com_ptr<ID3DBlob> vertexCode;
		Check(D3DCompileFromFile(L"features/Upscaling/Shaders/Upscaling/UpscaleVS.hlsl", vertexDefines, &includes,
			"main", "vs_5_0", D3DCOMPILE_ENABLE_STRICTNESS, 0, vertexCode.put(), nullptr));
		winrt::com_ptr<ID3D11VertexShader> vertexShader;
		Check(device->CreateVertexShader(vertexCode->GetBufferPointer(), vertexCode->GetBufferSize(), nullptr, vertexShader.put()));
		Util::SetResourceName(vertexShader.get(), "StencilTest::Fullscreen");
		D3D11_RASTERIZER_DESC rasterizerDesc{};
		rasterizerDesc.FillMode = D3D11_FILL_SOLID;
		rasterizerDesc.CullMode = D3D11_CULL_NONE;
		winrt::com_ptr<ID3D11RasterizerState> rasterizer;
		Check(device->CreateRasterizerState(&rasterizerDesc, rasterizer.put()));
		Util::SetResourceName(rasterizer.get(), "StencilTest::Rasterizer");
		D3D11_SAMPLER_DESC samplerDesc{};
		samplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
		samplerDesc.AddressU = samplerDesc.AddressV = samplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		samplerDesc.MaxLOD = D3D11_FLOAT32_MAX;
		winrt::com_ptr<ID3D11SamplerState> sampler;
		Check(device->CreateSamplerState(&samplerDesc, sampler.put()));
		Util::SetResourceName(sampler.get(), "StencilTest::Sampler");
		D3D11_DEPTH_STENCIL_DESC stateDesc{};
		stateDesc.DepthEnable = true;
		stateDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
		stateDesc.DepthFunc = D3D11_COMPARISON_ALWAYS;
		stateDesc.StencilEnable = true;
		stateDesc.StencilReadMask = stateDesc.StencilWriteMask = 255;
		stateDesc.FrontFace = { D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_REPLACE, D3D11_COMPARISON_ALWAYS };
		stateDesc.BackFace = stateDesc.FrontFace;
		winrt::com_ptr<ID3D11DepthStencilState> depthState;
		Check(device->CreateDepthStencilState(&stateDesc, depthState.put()));
		Util::SetResourceName(depthState.get(), "StencilTest::WriteVisible");
		unsigned checked = 0;
		for (bool reversed : { false, true }) {
			std::vector<D3D_SHADER_MACRO> defines{ { "PSHADER", "1" }, { "VR", "1" } };
			if (reversed)
				defines.push_back({ "REVERSE_Z", "1" });
			defines.push_back({ nullptr, nullptr });
			winrt::com_ptr<ID3DBlob> code, errors;
			const auto result = D3DCompileFromFile(L"features/Upscaling/Shaders/Upscaling/DepthRefractionUpscalePS.hlsl", defines.data(), &includes,
				"main", "ps_5_0", D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3,
				0, code.put(), errors.put());
			if (errors)
				std::cerr << static_cast<const char*>(errors->GetBufferPointer());
			Check(result);
			winrt::com_ptr<ID3D11PixelShader> shader;
			Check(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, shader.put()));
			Util::SetResourceName(shader.get(), "StencilTest::DepthUpscale");
			winrt::com_ptr<ID3D11ShaderReflection> reflection;
			Check(D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(reflection.put())));
			D3D11_SHADER_DESC desc{};
			Check(reflection->GetDesc(&desc));
			bool writesNormals = false;
			bool writesDepth = false;
			for (UINT i = 0; i < desc.OutputParameters; ++i) {
				D3D11_SIGNATURE_PARAMETER_DESC output{};
				Check(reflection->GetOutputParameterDesc(i, &output));
				writesNormals |= output.SystemValueType == D3D_NAME_TARGET && output.SemanticIndex == 0;
				writesDepth |= output.SystemValueType == D3D_NAME_DEPTH;
			}
			Require(desc.OutputParameters == 2 && writesNormals && writesDepth, "Depth upscale must write only refraction normals and depth");
			D3D11ShaderTest::ConstantBuffer frame(device.get(), reflection.get(), "FrameBuffer::PerFrame");
			D3D11ShaderTest::ConstantBuffer shared(device.get(), reflection.get(), "SharedData::SharedData");
			D3D11ShaderTest::ConstantBuffer jitterConstants(device.get(), reflection.get(), "JitterCB");
			shared.SetVariable("SharedData::BufferDim", XMFLOAT4{ width, height, 1.0f / width, 1.0f / height });
			for (float scale : { 1.0f, 2.0f / 3.0f, 0.5f }) {
				const UINT inputWidth = UINT(width * scale), inputHeight = UINT(height * scale);
				std::vector<uint8_t> stencilValues(width * height, 255);
				constexpr std::array<uint8_t, 5> visibleMaterials{ 0, 1, 4, 0x80, 0xFE };
				for (UINT y = 0; y < inputHeight; ++y)
					for (UINT x = 0; x < inputWidth; ++x) {
						const UINT edgeDistance = x < inputWidth / 2 ? x : inputWidth - 1 - x;
						// Keep a visible sample per upper footprint, even at the last column of either eye.
						const bool eyeEdge = x + 1 == inputWidth / 2 || x + 1 == inputWidth;
						const bool leftHidden = x < inputWidth / 2 && x + 2 >= inputWidth / 2;
						const bool hidden = y < inputHeight / 2 ? ((!eyeEdge && x % 2 != 0) || y % 2 != 0) :
						                                          leftHidden || (y > inputHeight / 2 && edgeDistance < y - inputHeight / 2);
						stencilValues[y * width + x] = hidden ? 255 : visibleMaterials[(x / 2) % visibleMaterials.size()];
					}
				const float sourceDepth = reversed ? 0.75f : 0.25f;
				auto source = CreateStencilTexture(device.get(), width, height, reversed, stencilValues, sourceDepth);
				auto destination = CreateStencilTexture(device.get(), width, height, reversed, std::vector<uint8_t>(width * height, 0), 0.5f);
				D3D11_TEXTURE2D_DESC readbackDesc{};
				destination.texture->GetDesc(&readbackDesc);
				readbackDesc.Usage = D3D11_USAGE_STAGING;
				readbackDesc.BindFlags = 0;
				readbackDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
				winrt::com_ptr<ID3D11Texture2D> readback;
				Check(device->CreateTexture2D(&readbackDesc, nullptr, readback.put()));
				Util::SetResourceName(readback.get(), "StencilTest::Readback");
				frame.SetVariable("FrameBuffer::DynamicResolutionParams1", XMFLOAT4{ scale, scale, scale, scale });
				frame.SetVariable("FrameBuffer::DynamicResolutionParams2", XMFLOAT4{ 1 / scale, 1 / scale, scale, scale });
				for (const auto jitter : { XMFLOAT2{}, XMFLOAT2{ 0.25f, -0.375f }, XMFLOAT2{ -0.25f, 0.375f } }) {
					for (float kernel : { 0.0f, 1.0f }) {
						context->ClearState();
						context->ClearDepthStencilView(destination.dsv.get(), D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 0.5f, 255);
						frame.Bind(context.get(), D3D11ShaderTest::Stage::Pixel);
						shared.Bind(context.get(), D3D11ShaderTest::Stage::Pixel);
						jitterConstants.SetVariable("jitter", jitter);
						jitterConstants.SetVariable("useWideKernel", kernel);
						jitterConstants.Bind(context.get(), D3D11ShaderTest::Stage::Pixel);
						context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
						context->VSSetShader(vertexShader.get(), nullptr, 0);
						context->PSSetShader(shader.get(), nullptr, 0);
						context->RSSetState(rasterizer.get());
						const D3D11_VIEWPORT viewport{ 0, 0, width, height, 0, 1 };
						context->RSSetViewports(1, &viewport);
						ID3D11ShaderResourceView* inputs[]{ nullptr, source.depth.get(), source.stencil.get() };
						context->PSSetShaderResources(0, 3, inputs);
						auto* rawSampler = sampler.get();
						context->PSSetSamplers(0, 1, &rawSampler);
						context->OMSetDepthStencilState(depthState.get(), 0);
						context->OMSetRenderTargets(0, nullptr, destination.dsv.get());
						context->Draw(3, 0);
						context->ClearState();
						context->CopyResource(readback.get(), destination.texture.get());
						D3D11_MAPPED_SUBRESOURCE mapped{};
						Check(context->Map(readback.get(), 0, D3D11_MAP_READ, 0, &mapped));
						bool correct = true;
						const auto checkPixel = [&](UINT x, UINT y, bool hidden) {
							const auto* row = static_cast<const std::byte*>(mapped.pData) + y * mapped.RowPitch;
							const UINT stencil = reversed ? UINT(reinterpret_cast<const uint64_t*>(row)[x] >> 32) & 255 : reinterpret_cast<const uint32_t*>(row)[x] >> 24;
							const float depth = reversed ? std::bit_cast<float>(UINT(reinterpret_cast<const uint64_t*>(row)[x])) : float(reinterpret_cast<const uint32_t*>(row)[x] & 0xFFFFFFu) / 0xFFFFFFu;
							const bool pixelCorrect = stencil == (hidden ? 255u : 0u) && std::abs(depth - (hidden ? 0.5f : sourceDepth)) < 1e-6f;
							if (!pixelCorrect)
								std::cerr << "Stencil mismatch: reverse=" << reversed << " scale=" << scale << " jitter=" << jitter.x << ',' << jitter.y << " kernel=" << kernel << " pixel=" << x << ',' << y << " hidden=" << hidden << " stencil=" << stencil << " depth=" << depth << '\n';
							correct &= pixelCorrect;
						};
						for (UINT y : { height / 4, height / 4 + 1 })
							for (UINT x = 0; x < width; ++x)
								checkPixel(x, y, false);
						// A visible right eye must not unmask the adjacent hidden left eye.
						checkPixel(width / 2 - 1, height * 2 / 3, true);
						checkPixel(width / 2, height * 2 / 3, false);
						for (UINT y : { height - 2, height - 1 })
							for (UINT x : { 0u, 1u, width - 2, width - 1 })
								checkPixel(x, y, true);
						context->Unmap(readback.get(), 0);
						Require(correct, "Depth upscale must preserve hidden stencil/depth and write visible pixels in both eyes");
						++checked;
					}
				}
			}
		}
		Require(checked == 36, "Depth upscale stencil coverage matrix is incomplete");
		std::cout << "Depth upscale stencil: " << checked << " WARP passes across depth formats, stereo scales, jitter and kernels\n";
	}

	void TestUnderwaterSkyMask()
	{
		using D3D11ShaderTest::Check;
		constexpr UINT width = 64, height = 32;
		winrt::com_ptr<ID3D11Device> device;
		winrt::com_ptr<ID3D11DeviceContext> context;
		Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
			D3D11_SDK_VERSION, device.put(), nullptr, context.put()));
		PackageIncludes includes{ "package/Shaders", "features/Upscaling/Shaders" };
		D3D_SHADER_MACRO vertexDefines[]{ { "VSHADER", "1" }, { nullptr, nullptr } };
		winrt::com_ptr<ID3DBlob> vertexCode;
		Check(D3DCompileFromFile(L"features/Upscaling/Shaders/Upscaling/UpscaleVS.hlsl", vertexDefines, &includes,
			"main", "vs_5_0", D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3,
			0, vertexCode.put(), nullptr));
		winrt::com_ptr<ID3D11VertexShader> vertexShader;
		Check(device->CreateVertexShader(vertexCode->GetBufferPointer(), vertexCode->GetBufferSize(), nullptr, vertexShader.put()));
		Util::SetResourceName(vertexShader.get(), "UnderwaterMaskTest::Fullscreen");
		D3D11_RASTERIZER_DESC rasterizerDesc{};
		rasterizerDesc.FillMode = D3D11_FILL_SOLID;
		rasterizerDesc.CullMode = D3D11_CULL_NONE;
		winrt::com_ptr<ID3D11RasterizerState> rasterizer;
		Check(device->CreateRasterizerState(&rasterizerDesc, rasterizer.put()));
		Util::SetResourceName(rasterizer.get(), "UnderwaterMaskTest::Rasterizer");
		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = width;
		desc.Height = height;
		desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
		desc.Format = DXGI_FORMAT_R32_FLOAT;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		std::array<float, width * height> nativeMask{}, depths{};
		for (UINT y = 0; y < height; ++y)
			for (UINT x = 0; x < width; ++x)
				nativeMask[y * width + x] = x < width / 2 + y ? 1.0f : 0.0f;
		D3D11_SUBRESOURCE_DATA initial{ nativeMask.data(), width * sizeof(float), 0 };
		winrt::com_ptr<ID3D11Texture2D> mask, depth, output, readback;
		Check(device->CreateTexture2D(&desc, &initial, mask.put()));
		Util::SetResourceName(mask.get(), "UnderwaterMaskTest::NativeDiagonal");
		Check(device->CreateTexture2D(&desc, nullptr, depth.put()));
		Util::SetResourceName(depth.get(), "UnderwaterMaskTest::Depth");
		std::vector<uint8_t> stencilValues(width * height);
		for (size_t i = 0; i < stencilValues.size(); ++i)
			stencilValues[i] = i % 2 ? 4 : 0;
		// Keep the stencil probe below both sky horizons so ignoring it changes visible fog.
		constexpr UINT hiddenX = width / 2 + 4, hiddenY = height - 4;
		stencilValues[hiddenY * width + hiddenX] = 255;
		winrt::com_ptr<ID3D11ShaderResourceView> maskSRV, depthSRV;
		Check(device->CreateShaderResourceView(mask.get(), nullptr, maskSRV.put()));
		Util::SetResourceName(maskSRV.get(), "UnderwaterMaskTest::NativeDiagonal SRV");
		Check(device->CreateShaderResourceView(depth.get(), nullptr, depthSRV.put()));
		Util::SetResourceName(depthSRV.get(), "UnderwaterMaskTest::Depth SRV");
		desc.Format = DXGI_FORMAT_R32_FLOAT;
		desc.BindFlags = D3D11_BIND_RENDER_TARGET;
		Check(device->CreateTexture2D(&desc, nullptr, output.put()));
		Util::SetResourceName(output.get(), "UnderwaterMaskTest::Output");
		winrt::com_ptr<ID3D11RenderTargetView> outputRTV;
		Check(device->CreateRenderTargetView(output.get(), nullptr, outputRTV.put()));
		Util::SetResourceName(outputRTV.get(), "UnderwaterMaskTest::Output RTV");
		desc.Usage = D3D11_USAGE_STAGING;
		desc.BindFlags = 0;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		Check(device->CreateTexture2D(&desc, nullptr, readback.put()));
		Util::SetResourceName(readback.get(), "UnderwaterMaskTest::Readback");
		D3D11_SAMPLER_DESC samplerDesc{};
		samplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
		samplerDesc.AddressU = samplerDesc.AddressV = samplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		samplerDesc.MaxLOD = D3D11_FLOAT32_MAX;
		winrt::com_ptr<ID3D11SamplerState> sampler;
		Check(device->CreateSamplerState(&samplerDesc, sampler.put()));
		Util::SetResourceName(sampler.get(), "UnderwaterMaskTest::Sampler");

		struct Mode
		{
			const char* name;
			unsigned variant;
			float scale;
		};
		const std::array modes{
			Mode{ "VR post-upscale", 0, 1 },
			Mode{ "DLSS/FSR dynamic", 1, 0.5f },
			Mode{ "Raw scene depth", 2, 1 }
		};
		unsigned checked = 0, compiled = 0;
		{
			for (const auto& mode : modes) {
				for (bool reversed : { false, true }) {
					auto stencil = CreateStencilTexture(device.get(), width, height, reversed, stencilValues, 0.5f);
					std::vector<D3D_SHADER_MACRO> defines{ { "PSHADER", "1" } };
					defines.push_back({ "VR", "1" });
					if (reversed)
						defines.push_back({ "REVERSE_Z", "1" });
					if (mode.variant)
						defines.push_back({ "NO_HMD_STENCIL_MASK", "1" });
					if (mode.variant == 1)
						defines.push_back({ "DYNAMIC_SCENE_DEPTH", "1" });
					if (mode.variant == 2)
						defines.push_back({ "RAW_SCENE_DEPTH", "1" });
					defines.push_back({ nullptr, nullptr });
					winrt::com_ptr<ID3DBlob> code, errors;
					const auto result = D3DCompileFromFile(L"features/Upscaling/Shaders/Upscaling/UnderwaterMaskUpscalePS.hlsl", defines.data(), &includes,
						"main", "ps_5_0", D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3,
						0, code.put(), errors.put());
					if (errors)
						std::cerr << static_cast<const char*>(errors->GetBufferPointer());
					Check(result);
					winrt::com_ptr<ID3D11ShaderReflection> reflection;
					Check(D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(reflection.put())));
					D3D11_SHADER_INPUT_BIND_DESC binding{};
					const bool readsPreviousMask = SUCCEEDED(reflection->GetResourceBindingDescByName("UnderwaterMask", &binding));
					Require(readsPreviousMask == (mode.variant != 2), "Underwater mask shader inputs violate the copy-lifetime contract");
					++compiled;
					winrt::com_ptr<ID3D11PixelShader> shader;
					Check(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, shader.put()));
					Util::SetResourceName(shader.get(), "UnderwaterMaskTest::Sky");
					D3D11ShaderTest::ConstantBuffer frame(device.get(), reflection.get(), "FrameBuffer::PerFrame");
					D3D11ShaderTest::ConstantBuffer shared(device.get(), reflection.get(), "SharedData::SharedData");
					D3D11ShaderTest::ConstantBuffer jitterConstants(device.get(), reflection.get(), "JitterCB");
					for (float farPlane : { 100000.0f, 1e9f }) {
						std::array inverse{ Store(XMMatrixIdentity()), Store(XMMatrixIdentity()) };
						auto projection = Store(XMMatrixPerspectiveOffCenterLH(-0.8f, 1.2f, -1, 1, 1, farPlane));
						if (reversed)
							Depth::SetReverseProjection(projection, 1, farPlane);
						for (unsigned eye = 0; eye < inverse.size(); ++eye) {
							const auto view = XMMatrixLookToLH(XMVectorZero(), XMVectorSet(0, 1, eye ? 0.5f : 0, 0), XMVectorSet(0, 0, 1, 0));
							inverse[eye] = Store(XMMatrixTranspose(XMMatrixInverse(nullptr, XMMatrixMultiply(view, Load(projection)))));
						}
						frame.SetVariable("FrameBuffer::CameraViewProjInverse", inverse);
						frame.SetVariable("FrameBuffer::CameraPosAdjust", std::array{ XMFLOAT4{}, XMFLOAT4{ 0, 0, -0.1f, 0 } });
						frame.SetVariable("FrameBuffer::DynamicResolutionParams1", XMFLOAT4{ mode.scale, mode.scale, mode.scale, mode.scale });
						frame.SetVariable("FrameBuffer::DynamicResolutionParams2", XMFLOAT4{ 1 / mode.scale, 1 / mode.scale, mode.scale, mode.scale });
						shared.SetVariable("SharedData::BufferDim", XMFLOAT4{ width, height, 1.0f / width, 1.0f / height });
						frame.Bind(context.get(), D3D11ShaderTest::Stage::Pixel);
						context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
						context->VSSetShader(vertexShader.get(), nullptr, 0);
						context->PSSetShader(shader.get(), nullptr, 0);
						context->RSSetState(rasterizer.get());
						const D3D11_VIEWPORT viewport{ 0, 0, width, height, 0, 1 };
						context->RSSetViewports(1, &viewport);
						ID3D11ShaderResourceView* inputs[]{ mode.variant == 2 ? nullptr : maskSRV.get(), depthSRV.get(), stencil.stencil.get() };
						context->PSSetShaderResources(0, 3, inputs);
						auto* rawSampler = sampler.get();
						context->PSSetSamplers(0, 1, &rawSampler);
						auto* rawOutput = outputRTV.get();
						context->OMSetRenderTargets(1, &rawOutput, nullptr);
						for (float waterHeight : { -50.0f, -0.05f, 0.0f, 0.05f, 50.0f }) {
							for (bool fallback : { false, true }) {
								std::array<XMFLOAT4, 25> waterData;
								waterData.fill({ 0, 0, 0, fallback ? -2147483648.0f : waterHeight });
								shared.SetVariable("SharedData::WaterData", waterData);
								shared.SetVariable("SharedData::WaterSystemHeight", waterHeight);
								shared.Bind(context.get(), D3D11ShaderTest::Stage::Pixel);
								for (float kernel : { 0.0f, 1.0f }) {
									jitterConstants.SetVariable("useWideKernel", kernel);
									jitterConstants.Bind(context.get(), D3D11ShaderTest::Stage::Pixel);
									depths.fill(reversed ? 0.0f : 1.0f);
									context->UpdateSubresource(depth.get(), 0, nullptr, depths.data(), width * sizeof(float), 0);
									constexpr float unwritten[]{ -1, -1, -1, -1 };
									context->ClearRenderTargetView(outputRTV.get(), unwritten);
									context->Draw(3, 0);
									context->CopyResource(readback.get(), output.get());
									D3D11_MAPPED_SUBRESOURCE mapped{};
									Check(context->Map(readback.get(), 0, D3D11_MAP_READ, 0, &mapped));
									bool correct = true;
									for (UINT y = 0; y < height; ++y) {
										const auto* row = reinterpret_cast<const float*>(static_cast<const std::byte*>(mapped.pData) + y * mapped.RowPitch);
										for (UINT x = 0; x < width; ++x) {
											const bool right = x >= width / 2;
											// Sky horizons are independent of immersion; the right eye looks upward.
											const bool submerged = y >= (right ? 24u : 16u);
											const bool hidden = mode.variant == 0 && x + 1 >= hiddenX && x <= hiddenX + 1 &&
											                    y + 1 >= hiddenY && y <= hiddenY + 1;
											correct = correct && row[x] == (submerged && !hidden ? 1.0f : 0.0f);
										}
									}
									context->Unmap(readback.get(), 0);
									if (!correct)
										throw std::runtime_error(std::string("Underwater sky mask regression: ") + mode.name +
																 (reversed ? " reverse" : " forward") + ", far=" + std::to_string(farPlane) + ", water=" + std::to_string(waterHeight));
									++checked;
								}
							}
						}
					}
					context->ClearState();
				}
			}
		}
		Require(compiled == 6 && checked == 240, "Underwater sky coverage matrix is incomplete");
		std::cout << "Underwater sky mask: " << compiled << " shader input contracts and " << checked << " stereo pixel checks across depth conventions, far planes, water heights, fallback and kernels\n";
	}

	void TestUpscaleDepthKernel(bool underwaterMask = false)
	{
		using D3D11ShaderTest::Check;
		winrt::com_ptr<ID3D11Device> device;
		winrt::com_ptr<ID3D11DeviceContext> context;
		Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
			D3D11_SDK_VERSION, device.put(), nullptr, context.put()));
		D3D11_TEXTURE2D_DESC textureDesc{};
		textureDesc.Width = textureDesc.Height = 3;
		textureDesc.MipLevels = textureDesc.ArraySize = textureDesc.SampleDesc.Count = 1;
		textureDesc.Format = DXGI_FORMAT_R32_FLOAT;
		textureDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		winrt::com_ptr<ID3D11Texture2D> texture;
		Check(device->CreateTexture2D(&textureDesc, nullptr, texture.put()));
		Util::SetResourceName(texture.get(), "ReverseZDepthTest::UpscaleDepthInput");
		winrt::com_ptr<ID3D11ShaderResourceView> input;
		Check(device->CreateShaderResourceView(texture.get(), nullptr, input.put()));
		Util::SetResourceName(input.get(), "ReverseZDepthTest::UpscaleDepthInput SRV");
		D3D11_BUFFER_DESC bufferDesc{};
		bufferDesc.ByteWidth = sizeof(float);
		bufferDesc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
		winrt::com_ptr<ID3D11Buffer> output, staging;
		Check(device->CreateBuffer(&bufferDesc, nullptr, output.put()));
		Util::SetResourceName(output.get(), "ReverseZDepthTest::UpscaleDepthOutput");
		D3D11_UNORDERED_ACCESS_VIEW_DESC view{};
		view.Format = DXGI_FORMAT_R32_FLOAT;
		view.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
		view.Buffer.NumElements = 1;
		winrt::com_ptr<ID3D11UnorderedAccessView> uav;
		Check(device->CreateUnorderedAccessView(output.get(), &view, uav.put()));
		Util::SetResourceName(uav.get(), "ReverseZDepthTest::UpscaleDepthOutput UAV");
		bufferDesc.BindFlags = 0;
		bufferDesc.Usage = D3D11_USAGE_STAGING;
		bufferDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		Check(device->CreateBuffer(&bufferDesc, nullptr, staging.put()));
		Util::SetResourceName(staging.get(), "ReverseZDepthTest::UpscaleDepthReadback");
		D3D11_SAMPLER_DESC samplerDesc{};
		samplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
		samplerDesc.AddressU = samplerDesc.AddressV = samplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		samplerDesc.MaxLOD = D3D11_FLOAT32_MAX;
		winrt::com_ptr<ID3D11SamplerState> sampler;
		Check(device->CreateSamplerState(&samplerDesc, sampler.put()));
		Util::SetResourceName(sampler.get(), "ReverseZDepthTest::UpscaleDepthSampler");
		const char* source = R"(
#ifdef RAW_SCENE_DEPTH
#include "Upscaling/UnderwaterMaskUpscalePS.hlsl"
#define INPUT_DEPTH SceneDepth
#else
#include "Upscaling/DepthRefractionUpscalePS.hlsl"
#define INPUT_DEPTH DepthTex
#endif
RWBuffer<float> Output : register(u0);
[numthreads(1, 1, 1)] void TestDepthKernel() {
    int2 size = int2(3, 3);
    int4 bounds = pad0 < 0 ? int4(0, 0, 2, 2) : UpscaleDepth::EyeBounds(size, 1.0, uint(pad0));
    Output[0] = UpscaleDepth::Nearest(INPUT_DEPTH, LinearSampler, jitter, size, bounds, useWideKernel);
})";
		{
			for (bool reversed : { false, true }) {
				std::vector<D3D_SHADER_MACRO> defines{ { "PSHADER", "1" } };
				defines.push_back({ "VR", "1" });
				if (reversed)
					defines.push_back({ "REVERSE_Z", "1" });
				if (underwaterMask) {
					defines.push_back({ "RAW_SCENE_DEPTH", "1" });
					defines.push_back({ "NO_HMD_STENCIL_MASK", "1" });
				}
				defines.push_back({ nullptr, nullptr });
				PackageIncludes includes{ "package/Shaders", "features/Upscaling/Shaders" };
				winrt::com_ptr<ID3DBlob> code, errors, pixelCode;
				const auto compile = [&](const char* entry, const char* target, ID3DBlob** bytecode) {
					const auto result = D3DCompile(source, std::strlen(source), nullptr, defines.data(), &includes,
						entry, target, D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3,
						0, bytecode, errors.put());
					if (errors)
						std::cerr << static_cast<const char*>(errors->GetBufferPointer());
					Check(result);
				};
				compile("main", "ps_5_0", pixelCode.put());
				compile("TestDepthKernel", "cs_5_0", code.put());
				winrt::com_ptr<ID3D11ComputeShader> shader;
				Check(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, shader.put()));
				Util::SetResourceName(shader.get(), "ReverseZDepthTest::UpscaleDepthKernel");
				winrt::com_ptr<ID3D11ShaderReflection> reflection;
				Check(D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(reflection.put())));
				D3D11ShaderTest::ConstantBuffer constants{ device.get(), reflection.get(), "JitterCB" };
				struct KernelCase
				{
					std::array<float, 2> uv;
					unsigned narrowTexels, wideTexels;
					float eye = -1.0f;
				};
				// Bit N identifies texel N in row-major order after edge clamping.
				constexpr std::array kernelCases{
					KernelCase{ { 0.5f, 0.5f }, 0b110110000, 0b111111111 },
					KernelCase{ { 0.0f, 0.0f }, 0b000000001, 0b000011011 },
					KernelCase{ { 1.0f, 0.0f }, 0b000000100, 0b000100100 },
					KernelCase{ { 0.0f, 1.0f }, 0b001000000, 0b011000000 },
					KernelCase{ { 1.0f, 1.0f }, 0b100000000, 0b100000000 },
					// An odd active width leaves column 0 to the left eye and columns 1-2 to the right.
					KernelCase{ { 1.0f / 3.0f, 0.5f }, 0b001001000, 0b001001001, 0.0f },
					KernelCase{ { 1.0f / 3.0f, 0.5f }, 0b010010000, 0b110110110, 1.0f }
				};
				const std::array selectors{ 0.0f, 1.0f, 0.5f, std::nextafter(0.5f, 1.0f) };
				const auto samples = kernelCases.size() * selectors.size() * 9;
				for (std::size_t sample = 0; sample < samples; ++sample) {
					const auto nearest = sample % 9;
					const auto& kernelCase = kernelCases[sample / (selectors.size() * 9)];
					const auto selector = selectors[(sample / 9) % selectors.size()];
					const bool wide = selector > 0.5f;
					constants.SetVariable("jitter", kernelCase.uv);
					constants.SetVariable("useWideKernel", selector);
					constants.SetVariable("pad0", kernelCase.eye);
					std::array<float, 9> depths;
					const float background = reversed ? 0.1f : 0.9f;
					const float foreground = reversed ? 0.9f : 0.1f;
					depths.fill(background);
					depths[nearest] = foreground;
					const auto footprint = wide ? kernelCase.wideTexels : kernelCase.narrowTexels;
					const bool insideKernel = (footprint & (1u << nearest)) != 0;
					const float expected = insideKernel ? foreground : background;
					context->UpdateSubresource(texture.get(), 0, nullptr, depths.data(), 3 * sizeof(float), 0);
					constants.Bind(context.get());
					auto* rawSampler = sampler.get();
					context->CSSetSamplers(0, 1, &rawSampler);
					auto* sourceView = input.get();
					auto* outputView = uav.get();
					context->CSSetShaderResources(1, 1, &sourceView);
					context->CSSetUnorderedAccessViews(0, 1, &outputView, nullptr);
					context->CSSetShader(shader.get(), nullptr, 0);
					context->Dispatch(1, 1, 1);
					context->ClearState();
					context->CopyResource(staging.get(), output.get());
					D3D11_MAPPED_SUBRESOURCE mapped{};
					Check(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped));
					const float actual = *static_cast<const float*>(mapped.pData);
					context->Unmap(staging.get(), 0);
					Require(actual == expected, "Depth-upscale kernel selected the wrong surface");
				}
			}
		}
	}
	void TestReflectionHits()
	{
		using D3D11ShaderTest::Check;
		size_t checked = 0;
		winrt::com_ptr<ID3D11Device> device;
		winrt::com_ptr<ID3D11DeviceContext> context;
		Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
			D3D11_SDK_VERSION, device.put(), nullptr, context.put()));
		const char* source = R"(
#include "ISReflectionsRayTracing.hlsl"
RWBuffer<float4> Output : register(u0);
[numthreads(2, 1, 1)] void TestReflection(uint3 id : SV_DispatchThreadID) {
    uint eye = id.x;
    float3 start = float3(0.5, 0.5, 0.99);
    float3 direction = float3(0, 0.01, 0.02);
    if (DefaultNormal.x > 0) start.x = eye == 0 ? 1.005 : -0.005;
    if (DefaultNormal.x > 1) {
        start.z = 0.99894;
        direction = float3(0, 0, 0.00004);
    }
#ifdef REVERSE_Z
    start.z = 1 - start.z;
    direction.z = -direction.z;
#endif
    float4 result = GetReflectionColor(direction, start, eye, uint2(8, 8), uint2(8, 8)
        , DefaultNormal.x > 1 ? 2 : 64, DefaultNormal.x > 1 ? 1 : 6, 1
    );
    result.x = IsReflectionDepthValid(DepthTex.Load(int3(0, 0, 0)).x);
    Output[id.x] = result;
})";
		D3D11_TEXTURE2D_DESC textureDesc{};
		textureDesc.Width = textureDesc.Height = 8;
		textureDesc.MipLevels = textureDesc.ArraySize = textureDesc.SampleDesc.Count = 1;
		textureDesc.Format = DXGI_FORMAT_R32_FLOAT;
		textureDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		winrt::com_ptr<ID3D11Texture2D> depth;
		winrt::com_ptr<ID3D11ShaderResourceView> depthView;
		Check(device->CreateTexture2D(&textureDesc, nullptr, depth.put()));
		Util::SetResourceName(depth.get(), "ReverseZDepthTest::ReflectionDepth");
		Check(device->CreateShaderResourceView(depth.get(), nullptr, depthView.put()));
		Util::SetResourceName(depthView.get(), "ReverseZDepthTest::ReflectionDepth SRV");
		constexpr UINT colourWidth = 1024;
		std::vector<XMFLOAT4> colours(colourWidth * 8, { 0.25f, 0.5f, 0.75f, 0 });
		textureDesc.Width = colourWidth;
		textureDesc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
		D3D11_SUBRESOURCE_DATA colourData{ colours.data(), colourWidth * sizeof(XMFLOAT4), 0 };
		winrt::com_ptr<ID3D11Texture2D> colour;
		winrt::com_ptr<ID3D11ShaderResourceView> colourView;
		Check(device->CreateTexture2D(&textureDesc, &colourData, colour.put()));
		Util::SetResourceName(colour.get(), "ReverseZDepthTest::ReflectionColour");
		Check(device->CreateShaderResourceView(colour.get(), nullptr, colourView.put()));
		Util::SetResourceName(colourView.get(), "ReverseZDepthTest::ReflectionColour SRV");
		textureDesc.Width = 8;
		winrt::com_ptr<ID3D11Texture2D> normalMask;
		winrt::com_ptr<ID3D11ShaderResourceView> normalMaskView;
		Check(device->CreateTexture2D(&textureDesc, nullptr, normalMask.put()));
		Util::SetResourceName(normalMask.get(), "ReverseZDepthTest::ReflectionNormalMask");
		Check(device->CreateShaderResourceView(normalMask.get(), nullptr, normalMaskView.put()));
		Util::SetResourceName(normalMaskView.get(), "ReverseZDepthTest::ReflectionNormalMask SRV");
		D3D11_SAMPLER_DESC samplerDesc{};
		samplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
		samplerDesc.AddressU = samplerDesc.AddressV = samplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		samplerDesc.MaxLOD = D3D11_FLOAT32_MAX;
		winrt::com_ptr<ID3D11SamplerState> sampler;
		Check(device->CreateSamplerState(&samplerDesc, sampler.put()));
		Util::SetResourceName(sampler.get(), "ReverseZDepthTest::ReflectionSampler");
		winrt::com_ptr<ID3D11SamplerState> colourSampler;
		samplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
		Check(device->CreateSamplerState(&samplerDesc, colourSampler.put()));
		Util::SetResourceName(colourSampler.get(), "ReverseZDepthTest::ReflectionColourSampler");
		D3D11_BUFFER_DESC bufferDesc{};
		bufferDesc.ByteWidth = 2 * sizeof(XMFLOAT4);
		bufferDesc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
		winrt::com_ptr<ID3D11Buffer> output, staging;
		Check(device->CreateBuffer(&bufferDesc, nullptr, output.put()));
		Util::SetResourceName(output.get(), "ReverseZDepthTest::ReflectionOutput");
		D3D11_UNORDERED_ACCESS_VIEW_DESC outputDesc{};
		outputDesc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
		outputDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
		outputDesc.Buffer.NumElements = 2;
		winrt::com_ptr<ID3D11UnorderedAccessView> outputView;
		Check(device->CreateUnorderedAccessView(output.get(), &outputDesc, outputView.put()));
		Util::SetResourceName(outputView.get(), "ReverseZDepthTest::ReflectionOutput UAV");
		bufferDesc.BindFlags = 0;
		bufferDesc.Usage = D3D11_USAGE_STAGING;
		bufferDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		Check(device->CreateBuffer(&bufferDesc, nullptr, staging.put()));
		Util::SetResourceName(staging.get(), "ReverseZDepthTest::ReflectionReadback");
		{
			for (bool reversed : { false, true }) {
				for (bool unifiedWater : { false, true }) {
					D3D_SHADER_MACRO defines[]{ { "PSHADER", "1" }, { "ENABLESSR", "1" }, { unifiedWater ? "UNIFIED_WATER" : "NATIVE_WATER", "1" },
						{ "VR", "1" }, { reversed ? "REVERSE_Z" : "STANDARD_Z", "1" },
						{ nullptr, nullptr } };
					PackageIncludes includes{ "package/Shaders" };
					winrt::com_ptr<ID3DBlob> code, errors;
					winrt::com_ptr<ID3DBlob> pixelCode;
					const auto pixelCompiled = D3DCompileFromFile(L"package/Shaders/ISReflectionsRayTracing.hlsl", defines, &includes,
						"main", "ps_5_0", D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3,
						0, pixelCode.put(), errors.put());
					if (errors)
						std::cerr << static_cast<const char*>(errors->GetBufferPointer());
					Check(pixelCompiled);
					const auto compiled = D3DCompile(source, std::strlen(source), "ReflectionHits", defines, &includes,
						"TestReflection", "cs_5_0", D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3,
						0, code.put(), errors.put());
					if (errors)
						std::cerr << static_cast<const char*>(errors->GetBufferPointer());
					Check(compiled);
					winrt::com_ptr<ID3D11ComputeShader> shader;
					Check(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, shader.put()));
					Util::SetResourceName(shader.get(), "ReverseZDepthTest::ReflectionHits");
					winrt::com_ptr<ID3D11ShaderReflection> reflection;
					Check(D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(reflection.put())));
					D3D11ShaderTest::ConstantBuffer frame(device.get(), reflection.get(), "FrameBuffer::PerFrame");
					D3D11ShaderTest::ConstantBuffer geometry(device.get(), reflection.get(), "PerGeometry");
					auto projection = Store(XMMatrixPerspectiveFovLH(1.5f, 1, 1, 100000));
					if (reversed)
						Depth::SetReverseProjection(projection, 1, 100000);
					const auto uploadedProjection = Store(XMMatrixTranspose(Load(projection)));
					const auto inverse = Store(XMMatrixTranspose(XMMatrixInverse(nullptr, Load(projection))));
					const std::array<float, 4> dimensions{ 1, 1, 1, 1 };
					const auto setMatrices = [&](const char* name, const Matrix& value) {
						frame.SetVariable(name, std::array{ value, value });
					};
					setMatrices("FrameBuffer::CameraProj", uploadedProjection);
					setMatrices("FrameBuffer::CameraProjInverse", inverse);
					setMatrices("FrameBuffer::CameraViewProjInverse", inverse);
					setMatrices("FrameBuffer::CameraViewProj", uploadedProjection);
					setMatrices("FrameBuffer::CameraViewProjUnjittered", uploadedProjection);
					setMatrices("FrameBuffer::CameraPreviousViewProjUnjittered", uploadedProjection);
					frame.SetVariable("FrameBuffer::DynamicResolutionParams1", dimensions);
					frame.SetVariable("FrameBuffer::DynamicResolutionParams2", dimensions);
					frame.SetVariable("FrameBuffer::CameraPosAdjust", std::array{
																		  std::array{ -20.0f, 0.0f, 0.0f, 0.0f }, std::array{ 20.0f, 0.0f, 0.0f, 0.0f } });
					geometry.SetVariable("DefaultNormal", std::array{ 0.0f, 1.0f, 0.0f });
					const auto order = reversed ? Depth::Convention::Reversed : Depth::Convention::Standard;
					const float ordinaryDepth = reversed ? 0.001f : 0.999f;
					const float standardCutoff = unifiedWater ? 1.0f - 1e-6f : 0.9999f;
					const float nativeCutoff = reversed ? 1.0f - standardCutoff : standardCutoff;
					const float nonWaterCutoff = reversed ? 1.0f - 0.9999f : 0.9999f;
					const float moonMaskDepth = 3.0f / 16777216.0f;
					const float cloudDepth = 9.0f / 16777216.0f;
					const float infinity = std::numeric_limits<float>::infinity();
					const float nan = std::numeric_limits<float>::quiet_NaN();
					struct Sample
					{
						float depth, radius;
						std::optional<bool> hit;
						bool waterSurface = false;
						bool crossEye = false;
						bool sampledCoordinates = false;
						bool negativeHitW = false;
					};
					const std::array samples{
						Sample{ ordinaryDepth, 1, true },
						Sample{ ordinaryDepth, 1, true, false, true },
						Sample{ reversed ? 1.0f - 0.998949f : 0.998949f, 1, true, false, true, true },
						Sample{ ordinaryDepth, 1, false, false, true, false, true },
						Sample{ ordinaryDepth, 1, false, true },
						Sample{ reversed ? 8.0f / 16777216.0f : 1.0f - 8.0f / 16777216.0f, 1, false, true },
						Sample{ reversed ? 1e-10f : std::nextafter(1.0f, 0.0f), 1, false },
						Sample{ Depth::Near(order), 1, false },
						Sample{ Depth::Far(order), 1, false },
						Sample{ -0.01f, 1, false }, Sample{ 1.01f, 1, false },
						Sample{ infinity, 1, false }, Sample{ nan, 1, false },
						Sample{ -infinity, 1, false }, Sample{ -0.0f, 1, false },
						Sample{ -std::numeric_limits<float>::min(), 1, false },
						Sample{ std::nextafter(1.0f, infinity), 1, false },
						Sample{ ordinaryDepth, 0, false }, Sample{ ordinaryDepth, -1, false },
						Sample{ ordinaryDepth, infinity, false }, Sample{ ordinaryDepth, nan, false },
						// Valid depth does not guarantee a resolved intersection at the far cutoff.
						Sample{ nativeCutoff, 1, std::nullopt },
						Sample{ std::nextafter(nativeCutoff, Depth::Far(order)), 1, false },
						Sample{ std::nextafter(nativeCutoff, Depth::Near(order)), 1, std::nullopt },
						Sample{ nonWaterCutoff, 1, std::nullopt },
						Sample{ std::nextafter(nonWaterCutoff, Depth::Far(order)), 1, unifiedWater ? std::nullopt : std::optional{ false } },
						Sample{ reversed ? moonMaskDepth : 1.0f - moonMaskDepth, 1, false },
						Sample{ reversed ? cloudDepth : 1.0f - cloudDepth, 1, false }
					};
					for (const auto& sample : samples) {
						{
							auto hitInverse = inverse;
							if (sample.negativeHitW)
								hitInverse = Store(-Load(inverse));
							frame.SetVariable("FrameBuffer::CameraViewProjInverse", std::array{ inverse, hitInverse });
						}
						for (size_t pixel = 0; pixel < colours.size(); ++pixel)
							colours[pixel].y = sample.sampledCoordinates ? (float(pixel % colourWidth) + 0.5f) / colourWidth : 0.5f;
						context->UpdateSubresource(colour.get(), 0, nullptr, colours.data(), colourWidth * sizeof(XMFLOAT4), 0);
						const float rayMode = sample.sampledCoordinates ? 2.0f : float(sample.crossEye);
						geometry.SetVariable("DefaultNormal", std::array{ rayMode, 1.0f, 0.0f });
						geometry.SetVariable("SSRParams", std::array{ 1.0f, sample.radius, 0.0f, 1.0f });
						std::array<float, 64> depths;
						depths.fill(sample.depth);
						context->UpdateSubresource(depth.get(), 0, nullptr, depths.data(), 8 * sizeof(float), 0);
						frame.Bind(context.get());
						geometry.Bind(context.get());
						std::array<XMFLOAT4, 64> masks;
						masks.fill({ 0, 0, sample.waterSurface ? 1.0f : 0.0f, 0 });
						context->UpdateSubresource(normalMask.get(), 0, nullptr, masks.data(), 8 * sizeof(XMFLOAT4), 0);
						ID3D11ShaderResourceView* views[]{ normalMaskView.get(), colourView.get(), depthView.get(), colourView.get() };
						ID3D11SamplerState* samplers[]{ sampler.get(), colourSampler.get(), sampler.get(), sampler.get() };
						auto* destination = outputView.get();
						context->CSSetShaderResources(0, 4, views);
						context->CSSetSamplers(0, 4, samplers);
						context->CSSetUnorderedAccessViews(0, 1, &destination, nullptr);
						context->CSSetShader(shader.get(), nullptr, 0);
						context->Dispatch(1, 1, 1);
						context->ClearState();
						context->CopyResource(staging.get(), output.get());
						D3D11_MAPPED_SUBRESOURCE mapped{};
						Check(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped));
						std::array<XMFLOAT4, 2> results;
						std::memcpy(results.data(), mapped.pData, sizeof(results));
						context->Unmap(staging.get(), 0);
						for (size_t eye = 0; eye < results.size(); ++eye) {
							const auto& actual = results[eye];
							++checked;
							const bool validDepth = std::isfinite(sample.depth) && sample.depth >= 0 && sample.depth <= 1 &&
							                        sample.depth != Depth::Far(order) && (reversed ? sample.depth >= nativeCutoff : sample.depth <= nativeCutoff);
							Require(actual.x == (validDepth ? 1.0f : 0.0f), "Reflection depth validity changed at the native cutoff");
							Require(std::isfinite(actual.x) && std::isfinite(actual.y) && std::isfinite(actual.z) &&
										std::isfinite(actual.w) && actual.w >= 0 && actual.w <= 1,
								"Reflection returned a nonfinite colour or invalid confidence");
							if (sample.hit && !(*sample.hit ? actual.w > 0 : actual.w == 0))
								throw std::runtime_error("Unexpected reflection confidence " + std::to_string(actual.w) +
														 " at depth " + std::to_string(sample.depth) + " (reverse=" + std::to_string(reversed) + ", unified=" + std::to_string(unifiedWater) + ")");
							float expectedGreen = 0.5f;
							if (sample.sampledCoordinates) {
								// Two march steps and one bisection resolve this known point on the ray.
								const float rayDepth = reversed ? 1.0f - 0.99895f : 0.99895f;
								auto ray = XMVectorSet(eye == 0 ? 1.01f : -1.01f, 0, rayDepth, 1);
								auto position = XMVector4Transform(ray, XMMatrixInverse(nullptr, Load(projection)));
								position /= XMVectorSplatW(position);
								position += XMVectorSet(eye == 0 ? -40.0f : 40.0f, 0, 0, 0);
								auto clip = XMVector4Transform(position, Load(projection));
								const float otherEyeU = XMVectorGetX(clip) / XMVectorGetW(clip) * 0.5f + 0.5f;
								expectedGreen = (otherEyeU + float(1 - eye)) * 0.5f;
							}
							if (actual.w > 0)
								Require(std::abs(actual.y - expectedGreen) < 4e-6f && actual.z == 0.75f,
									"Reflection sampled the wrong source colour");
						}
					}
				}
			}
		}
		std::cout << "SSR: " << checked << " ray checks across depth orders, both eyes and water modes passed\n";
	}
	void TestDepthHelper(const std::string& source, uint32_t standardExpected, uint32_t reversedExpected, UINT compileFlags = D3DCOMPILE_IEEE_STRICTNESS)
	{
		winrt::com_ptr<ID3D11Device> device;
		winrt::com_ptr<ID3D11DeviceContext> context;
		Require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
					D3D11_SDK_VERSION, device.put(), nullptr, context.put())),
			"Depth-order WARP device failed");
		for (bool reversed : { false, true }) {
			D3D_SHADER_MACRO defines[]{ { reversed ? "REVERSE_Z" : "STANDARD_Z", "1" }, { nullptr, nullptr } };
			winrt::com_ptr<ID3DBlob> code, errors;
			PackageIncludes includes{ "package/Shaders" };
			const auto compiled = D3DCompile(source.data(), source.size(), nullptr, defines, &includes, "main", "cs_5_0",
				compileFlags, 0, code.put(), errors.put());
			if (errors)
				std::cerr << static_cast<const char*>(errors->GetBufferPointer());
			Require(SUCCEEDED(compiled), "Depth helper shader failed to compile");
			winrt::com_ptr<ID3D11ComputeShader> shader;
			Require(SUCCEEDED(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, shader.put())), "Depth-order shader creation failed");
			Util::SetResourceName(shader.get(), "ReverseZDepthTest::InteriorDepth");
			D3D11_BUFFER_DESC desc{};
			desc.ByteWidth = sizeof(uint32_t);
			desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
			winrt::com_ptr<ID3D11Buffer> output, staging;
			const uint32_t zero = 0;
			const D3D11_SUBRESOURCE_DATA initial{ &zero, 0, 0 };
			Require(SUCCEEDED(device->CreateBuffer(&desc, &initial, output.put())), "Depth-order output creation failed");
			Util::SetResourceName(output.get(), "ReverseZDepthTest::Output");
			D3D11_UNORDERED_ACCESS_VIEW_DESC view{};
			view.Format = DXGI_FORMAT_R32_UINT;
			view.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
			view.Buffer.NumElements = 1;
			winrt::com_ptr<ID3D11UnorderedAccessView> uav;
			Require(SUCCEEDED(device->CreateUnorderedAccessView(output.get(), &view, uav.put())), "Depth-order UAV creation failed");
			Util::SetResourceName(uav.get(), "ReverseZDepthTest::Output UAV");
			desc.BindFlags = 0;
			desc.Usage = D3D11_USAGE_STAGING;
			desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			Require(SUCCEEDED(device->CreateBuffer(&desc, nullptr, staging.put())), "Depth-order readback creation failed");
			Util::SetResourceName(staging.get(), "ReverseZDepthTest::Readback");
			auto* outputView = uav.get();
			context->CSSetUnorderedAccessViews(0, 1, &outputView, nullptr);
			context->CSSetShader(shader.get(), nullptr, 0);
			context->Dispatch(1, 1, 1);
			context->ClearState();
			context->CopyResource(staging.get(), output.get());
			D3D11_MAPPED_SUBRESOURCE mapped{};
			Require(SUCCEEDED(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped)), "Depth-order readback failed");
			const auto result = *static_cast<const uint32_t*>(mapped.pData);
			context->Unmap(staging.get(), 0);
			if (result != (reversed ? reversedExpected : standardExpected))
				throw std::runtime_error("Depth helper returned " + std::to_string(result) + (reversed ? " for reverse depth" : " for standard depth"));
		}
	}
	void TestWaterRefractionCoordinates()
	{
		std::ifstream waterFile("package/Shaders/Water.hlsl");
		const std::string water{ std::istreambuf_iterator<char>(waterFile), {} };
		const auto function = WaterFunction(water, "DiffuseOutput GetWaterDiffuseColor(");
		const auto start = function.find("float2 fallbackRefractionUV =");
		const auto end = function.find("float3 refractionColor = RefractionTex.Sample", start);
		Require(start != std::string::npos && end != std::string::npos, "Production refraction coordinate block missing");
		std::ifstream fixtureFile("tests/water_refraction_uv.hlsl");
		std::string fixture{ std::istreambuf_iterator<char>(fixtureFile), {} };
		const std::string marker = "// WATER_REFRACTION_COORDINATES";
		const auto position = fixture.find(marker);
		Require(position != std::string::npos, "Refraction fixture insertion point missing");
		fixture.replace(position, marker.size(), function.substr(start, end - start));
		for (const auto* depth : { "", "#define DEPTH\n", "#define DEPTH\n#define VERTEX_ALPHA_DEPTH\n" })
			TestDepthHelper(depth + fixture, 0, 0,
				D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3);
		std::cout << "Water refraction: 1920 production-coordinate checks passed across eyes, scales and depth modes\n";
	}
	void TestReflectionConfidence()
	{
		const std::string source = R"(
#include "Common/ReflectionHit.hlsli"
RWBuffer<uint> Output : register(u0);
[numthreads(1, 1, 1)] void main(uint3 id : SV_DispatchThreadID) {
    uint passed = 0;
    float huge = asfloat(0x7f000000u + id.x);
    float3 hit = float3(0, 0, 1000);
    float4 ray = float4(5, 0, 1000, 1);
    float confidence = ReflectionHit::Confidence(ray, hit);
    passed |= uint(ReflectionHit::Confidence(float4(hit, 1), hit) == 1);
    passed |= uint(abs(confidence - 0.84375) < 1e-5) << 1;
    passed |= uint(ReflectionHit::Confidence(ray * 2, hit) == confidence) << 2;
    passed |= uint(abs(ReflectionHit::Confidence(float4(ray.xyz * 10, 1), hit * 10) - confidence) < 1e-5) << 3;
    // Rigid rotations cannot change geometric agreement or its distance tolerance.
    passed |= uint(ReflectionHit::Confidence(float4(ray.z, ray.x, ray.y, 1), hit.zxy) == confidence) << 4;
    passed |= uint(ReflectionHit::Confidence(float4(10, 0, 1000, 1), hit) == 0) << 5;
    passed |= uint(ReflectionHit::Confidence(float4(100, 0, 1000, 1), hit) == 0) << 6;
    passed |= uint(abs(ReflectionHit::Confidence(float4(0.5, 0, 1, 1), float3(0, 0, 1)) - confidence) < 1e-5) << 7;
    // Distant surfaces can have almost identical projected depths without intersecting.
    passed |= uint(ReflectionHit::Confidence(float4(0, 0, 20000, 1), float3(0, 0, 10000)) == 0) << 8;
    passed |= uint(ReflectionHit::Confidence(float4(0, 0, 1000, 0), hit) == 0) << 9;
    passed |= uint(ReflectionHit::Confidence(float4(0, 0, 1000, -1), hit) == 0) << 10;
    passed |= uint(ReflectionHit::Confidence(float4(0, asfloat(0x7fc00000), 1000, 1), hit) == 0) << 11;
    passed |= uint(ReflectionHit::Confidence(float4(0, 0, 1000, asfloat(0x7f800000)), hit) == 0) << 12;
    passed |= uint(ReflectionHit::Confidence(ray, float3(0, asfloat(0x7fc00000), 1000)) == 0) << 13;
    passed |= uint(ReflectionHit::Confidence(float4(huge, 0, 1000, 1e-10), hit) == 0) << 14;
    passed |= uint(ReflectionHit::Confidence(float4(huge, 0, 1000, 1), hit) == 0) << 15;
    passed |= uint(ReflectionHit::Confidence(ray, float3(huge, 0, 1000)) == 0) << 16;
    passed |= uint(abs(ReflectionHit::Confidence(1.0 / 1005.0, 0.001, hit) - confidence) < 2e-5) << 17;
    passed |= uint(abs(ReflectionHit::Confidence(1.0 / 804.0, 1.0 / 800.0, float3(600, 0, 800)) - confidence) < 2e-5) << 18;
    passed |= uint(ReflectionHit::Confidence(0.001, 0.001, hit) == 1) << 19;
    passed |= uint(ReflectionHit::Confidence(0.00005, 0.0001, float3(0, 0, 10000)) == 0) << 20;
    passed |= uint(ReflectionHit::Confidence(0.0, 0.001, hit) == 0 && ReflectionHit::Confidence(-0.001, 0.001, hit) == 0) << 21;
    passed |= uint(ReflectionHit::Confidence(asfloat(0x7fc00000), 0.001, hit) == 0 &&
        ReflectionHit::Confidence(0.001, asfloat(0x7f800000), hit) == 0) << 22;
    Output[0] = passed;
})";
		TestDepthHelper(source, 0x7fffff, 0x7fffff);
		TestDepthHelper(source, 0x7fffff, 0x7fffff,
			D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3);
	}
	void TestWaterDepthValidity()
	{
		const std::string source = R"(
#include "Common/WaterRefraction.hlsli"
#include "Common/WaterShallowSurface.hlsli"
RWBuffer<uint> Output : register(u0);
[numthreads(1, 1, 1)] void main(uint3 id : SV_DispatchThreadID) {
    uint passed = 0;
    float3 position;
    float4 distances;
    float column;
    float4 plane = float4(0, 0, -1, 100);
    bool valid = WaterRefraction::TryGetColumn(float4(30, 0, 120, 1), plane, 256, position, distances, column);
    passed |= uint(valid && abs(column - 20) < 0.001 && all(position == float3(30, 0, 120)));
    // Perspective division and oblique rays must agree on the perpendicular column.
    valid = WaterRefraction::TryGetColumn(float4(60, 0, 240, 2), plane, 256, position, distances, column);
    passed |= uint(valid && abs(column - 20) < 0.001 && distances.x > distances.w) << 1;
    passed |= uint(!WaterRefraction::TryGetColumn(float4(30, 0, 80, 1), plane, 256, position, distances, column)) << 2;
    passed |= uint(!WaterRefraction::TryGetColumn(float4(30, 0, 120, 0), plane, 256, position, distances, column) && all(distances == 0)) << 3;
    passed |= uint(!WaterRefraction::TryGetColumn(float4(30, 0, 120, 1), plane, 0, position, distances, column)) << 4;
    passed |= uint(!WaterRefraction::TryGetColumn(float4(asfloat(0x7fc00000), 0, 120, 1), plane, 256, position, distances, column)) << 5;
    passed |= uint(!WaterRefraction::TryGetColumn(float4(30, 0, 120, 1), plane, asfloat(0x7f800000), position, distances, column)) << 6;
    passed |= uint(!WaterRefraction::TryGetColumn(float4(30, 0, 0, 1), plane, 256, position, distances, column)) << 7;
    passed |= uint(WaterShallowSurface::Weight(0, 1, 10, 2, 256) == 0 &&
        WaterShallowSurface::Weight(-1, 1, 10, 2, 256) == 0 &&
        WaterShallowSurface::Weight(asfloat(0x7fc00000), 1, 10, 2, 256) == 0) << 8;
    passed |= uint(WaterShallowSurface::Weight(256, 1, 10, 2, 256) == 0 &&
        WaterShallowSurface::Weight(512, 1, 10, 2, 256) == 0) << 9;
    passed |= uint(abs(WaterShallowSurface::Weight(128, 1, 10, 2, 256) - 0.5) < 0.00001) << 10;
    passed |= uint(WaterShallowSurface::Weight(10, 10, 10, 2, 256) <
        WaterShallowSurface::Weight(10, 1, 10, 2, 256)) << 11;
    passed |= uint(WaterShallowSurface::Weight(1, 0, 0, 0, 256) > 0.99) << 12;
    bool bounded = true;
    float previous = 1;
    for (uint depth = 10; depth <= 512; ++depth) {
        float weight = WaterShallowSurface::Weight(depth, 1, 10, 2, 256);
        bounded = bounded && weight >= 0 && weight <= previous;
        previous = weight;
    }
    passed |= uint(bounded) << 13;
    passed |= uint(WaterShallowSurface::Weight(255, 1, 10, 2, 256) < 0.00001) << 14;
    valid = WaterRefraction::TryGetColumn(float4(30, 0, 612, 1), plane, 64, position, distances, column);
    passed |= uint(valid && abs(column - 512) < 0.001 && distances.w == 1 &&
        WaterShallowSurface::Weight(column, 1, 10, 2, 256) == 0) << 15;
    float3 surface = float3(30, 0, 100);
    float3 scene = float3(30, 0, 228);
    float surfaceColumn = WaterShallowSurface::ColumnDepth(float4(scene * 2, 2), surface, plane.xyz);
    passed |= uint(abs(surfaceColumn - 128) < 0.001 &&
        abs(WaterShallowSurface::Weight(surfaceColumn, 1, 10, 2, 256) - 0.5) < 0.00001) << 16;
    // Both eyes and translated cameras must measure the same world-space column.
    bool stable = true;
    for (uint camera = 0; camera < 8; ++camera) {
        float3 offset = float3(camera * 17 - 50.0, camera * 5, camera * 31 - 100.0);
        float measured = WaterShallowSurface::ColumnDepth(float4((scene - offset) * 2, 2), surface - offset, plane.xyz * 2);
        stable = stable && abs(measured - surfaceColumn) < 0.001;
    }
    passed |= uint(stable) << 17;
    float3 normal = normalize(float3(1, 2, 3));
    float oblique = WaterShallowSurface::ColumnDepth(float4(surface + normal * 128, 1), surface, normal);
    passed |= uint(abs(oblique - 128) < 0.001) << 18;
    passed |= uint(WaterShallowSurface::ColumnDepth(float4(scene, 0), surface, plane.xyz) == -1 &&
        WaterShallowSurface::ColumnDepth(float4(scene, -1), surface, plane.xyz) == -1) << 19;
    passed |= uint(WaterShallowSurface::ColumnDepth(float4(scene, 1), surface, 0) == -1 &&
        WaterShallowSurface::ColumnDepth(float4(scene, 1), surface, float3(0, 0, asfloat(0x7f800000))) == -1) << 20;
    passed |= uint(WaterShallowSurface::ColumnDepth(float4(asfloat(0x7fc00000), 0, 228, 1), surface, plane.xyz) == -1 &&
        WaterShallowSurface::ColumnDepth(float4(scene, 1), float3(0, 0, asfloat(0x7f800000)), plane.xyz) == -1) << 21;
    bool invalidSurfaceRejected = true;
    [unroll] for (uint axis = 0; axis < 3; ++axis) {
        float3 invalidSurface = surface;
        invalidSurface[axis] = asfloat(0x7fc00000u ^ id.x);
        invalidSurfaceRejected = invalidSurfaceRejected &&
            WaterShallowSurface::ColumnDepth(float4(scene, 1), invalidSurface, plane.xyz) == -1;
        invalidSurface[axis] = asfloat(0x7f800000u ^ id.x);
        invalidSurfaceRejected = invalidSurfaceRejected &&
            WaterShallowSurface::ColumnDepth(float4(scene, 1), invalidSurface, plane.xyz) == -1;
    }
    passed |= uint(invalidSurfaceRejected) << 22;
    passed |= uint(WaterShallowSurface::ColumnDepth(float4(asfloat(0x7f7fffff), 0, 114, 0.5), surface, plane.xyz) == -1) << 23;
    Output[0] = passed;
})";
		TestDepthHelper(source, 16777215, 16777215,
			D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3);
		std::cout << "Water: sampled-ray validation, stable surface columns, rounded fade and width safeguards passed on WARP\n";
	}
	void TestLegacyShadowCascade()
	{
		std::ifstream input("package/Shaders/Common/ShadowSampling.hlsli");
		Require(input.good(), "Production shadow sampling unavailable");
		const std::string shadow{ std::istreambuf_iterator<char>(input), {} };
		const std::string source = R"(
struct ShadowData {
    float4 EndSplitDistances, StartSplitDistances, ShadowLightParam, ShadowSampleParam;
    float4x3 ShadowMapProj[2][3];
};
static ShadowData SharedShadowData[1];
float GetShadowDepth(float3 position, uint eye) { return position.z; }
// Deterministic cascade samples isolate selection, blending and distance fade.
float Get2DFilteredShadowCascade(float noise, float2x2 rotation, float scale,
    float2 uv, float cascade, float compare, uint eye) { return 0.25 + 0.5 * cascade + 0.1 * eye; }
)" + WaterFunction(shadow, "float Get2DFilteredShadow(") +
		                           R"(
RWBuffer<uint> Output : register(u0);
[numthreads(1, 1, 1)] void main(uint3 id : SV_DispatchThreadID) {
    SharedShadowData[0] = (ShadowData)0;
    SharedShadowData[0].EndSplitDistances = float4(8, 0, 10, 0);
    SharedShadowData[0].StartSplitDistances.y = 6;
    SharedShadowData[0].ShadowLightParam.z = 400;
    float distances[6] = { 4, 6, 7, 8, 9, 12 };
    float visibility[6] = { 0.25, 0.25, 0.5, 0.75, 0.75, 1 };
    uint passed = 0;
    for (uint eye = 0; eye < 2; ++eye)
        for (uint i = 0; i < 6; ++i) {
            float depth = distances[i] + id.x;
            float actual = Get2DFilteredShadow(0, float2x2(1, 0, 0, 1), float3(0, 0, depth), eye);
            float expected = i == 5 ? 1 : visibility[i] + 0.1 * eye;
            if (i != 5)
                expected += (1 - expected) * pow(distances[i] * distances[i] / 400, 8);
            if (abs(actual - expected) < 0.00001)
                passed |= 1u << (eye * 6 + i);
        }
    Output[0] = passed;
})";
		TestDepthHelper(source, 4095, 4095,
			D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3);
	}
	void TestInteriorDepth()
	{
		std::ifstream input("package/Shaders/Common/DepthOrder.hlsli");
		Require(input.good(), "Production depth-order shader unavailable");
		std::string source{ std::istreambuf_iterator<char>(input), {} };
		source += R"(
RWBuffer<uint> Output : register(u0);
[numthreads(1, 1, 1)] void main() {
    Output[0] = (uint)DepthOrder::IsInteriorDepth(0, 1e-5) |
        ((uint)DepthOrder::IsInteriorDepth(1, 1e-5) << 1) |
        ((uint)DepthOrder::IsInteriorDepth(0.5, 1e-5) << 2) |
        ((uint)DepthOrder::IsInteriorDepth(1e-10, 1e-5) << 3) |
        ((uint)DepthOrder::IsInteriorDepth(asfloat(0x7fc00000), 1e-5) << 4);
})";
		TestDepthHelper(source, 4, 12);
		source.resize(source.find("RWBuffer<uint>"));
		source += R"(
RWBuffer<uint> Output : register(u0);
[numthreads(1, 1, 1)] void main() {
    const uint bits[] = { 0u, 0x80000000u, 0x3f000000u, 0x3f800000u,
        0x7f800000u, 0xff800000u, 0x7fc00000u, 0xffc00000u, 0x7f800001u,
        0xbf000000u, 0x3f800001u };
    uint mask = 0;
    [unroll] for (uint i = 0; i < 11; ++i)
        mask |= (uint)DepthOrder::IsNormalizedDepth(asfloat(bits[i] ^ Output[0])) << i;
    Output[0] = mask;
})";
		TestDepthHelper(source, 15, 15, D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3);
	}
	void TestTerrainCoordinateWrapping()
	{
		std::ifstream input("features/Terrain Shadows/Shaders/TerrainShadows/ShadowUpdate.cs.hlsl");
		Require(input.good(), "Terrain shadow shader unavailable");
		std::string shader{ std::istreambuf_iterator<char>(input), {} };
		std::string source = WaterFunction(shader, "uint GetWrappedCoord(") +
		                     "\nRWBuffer<uint> Output : register(u0);\n[numthreads(1,1,1)] void main() { uint passed = 1;\n";
		for (const auto& [coordinate, dimension] : std::array<std::pair<std::int32_t, unsigned>, 8>{
				 { { INT32_MIN, 1 }, { INT32_MIN, 3 }, { -1025, 1024 }, { -17, 17 },
					 { -16, 17 }, { 0, 17 }, { INT32_MAX, 257 }, { INT32_MIN, 65535 } } }) {
			const auto expected = (std::int64_t(coordinate) % dimension + dimension) % dimension;
			source += "passed &= uint(GetWrappedCoord(asint(" + std::to_string(std::bit_cast<std::uint32_t>(coordinate)) +
			          "u ^ Output[0]), " + std::to_string(dimension) + "u) == " + std::to_string(expected) + "u);\n";
		}
		source += "Output[0] = passed; }";
		TestDepthHelper(source, 1, 1, D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3);
	}
	void TestUnderwaterGeometryDepth()
	{
		std::ifstream orderFile("package/Shaders/Common/DepthOrder.hlsli");
		std::string source{ std::istreambuf_iterator<char>(orderFile), {} };
		std::ifstream reverseFile("package/Shaders/Common/ReverseZ.hlsli");
		const std::string reverse{ std::istreambuf_iterator<char>(reverseFile), {} };
		std::ifstream maskFile("features/Upscaling/Shaders/Upscaling/UnderwaterMaskUpscalePS.hlsl");
		const std::string mask{ std::istreambuf_iterator<char>(maskFile), {} };
		source += "\nnamespace FrameBuffer {\n" + WaterFunction(reverse, "float FarPlaneDepth(") + "\n}\n" +
		          WaterFunction(mask, "bool IsUnderwaterGeometryDepth(") + R"(
RWBuffer<uint> Output : register(u0);
[numthreads(1, 1, 1)] void main() {
    uint valid = (uint)IsUnderwaterGeometryDepth(0) |
        ((uint)IsUnderwaterGeometryDepth(1) << 1) |
        ((uint)IsUnderwaterGeometryDepth(0.5) << 2) |
        ((uint)IsUnderwaterGeometryDepth(1e-10) << 3) |
        ((uint)IsUnderwaterGeometryDepth(1e-6) << 4) |
        ((uint)IsUnderwaterGeometryDepth(2e-6) << 5);
#ifdef REVERSE_Z
    valid |= (uint)(!IsUnderwaterGeometryDepth(asfloat(0x7fc00000)) &&
        !IsUnderwaterGeometryDepth(asfloat(0x7f800000)) &&
        !IsUnderwaterGeometryDepth(-0.01) && !IsUnderwaterGeometryDepth(1.01)) << 6;
#else
    valid |= 64;
#endif
    Output[0] = valid;
})";
		TestDepthHelper(source, 125, 126);
	}
}

int main()
{
	try {
		TestUpscaleStencil();
		TestShadowRaymarchShaders();
		TestMatrices();
		TestWaterProjection();
		TestWaterProjection(true);
		TestReflectionConfidence();
		TestLegacyShadowCascade();
		TestWaterDepthValidity();
		TestWaterRefractionCoordinates();
		TestWaterShaders();
		TestWaterSurfaceShaders();
		TestShaderRegistry();
		TestMaskIdentity();
		TestSceneVertexShaders();
		TestInteriorDepth();
		TestTerrainCoordinateWrapping();
		TestReflectionHits();
		TestUnderwaterGeometryDepth();
		TestUnderwaterSkyMask();
		TestUpscaleDepthKernel();
		TestUpscaleDepthKernel(true);
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
