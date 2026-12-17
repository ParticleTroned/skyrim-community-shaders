#define NOMINMAX
#include "ShaderPackageIncludes.h"
#include "d3d11_shader_test.h"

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
	using Vector = std::array<float, 4>;
	using Matrix = std::array<Vector, 4>;
	constexpr UINT width = 8;

	void Verify(ID3D11Device* device, ID3D11DeviceContext* context, const wchar_t* path,
		bool vr, bool reversed, bool stereo, float scale, bool optimized)
	{
		context->ClearState();
		auto includes = PackageIncludes::AllFeatures(".");
		std::vector<D3D_SHADER_MACRO> macros{ { "PSHADER", "1" }, { "STENCIL", "1" } };
		if (vr)
			macros.push_back({ "VR", "1" });
		if (reversed)
			macros.push_back({ "REVERSE_Z", "1" });
		macros.push_back({ nullptr, nullptr });
		const auto flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS |
		                   (optimized ? D3DCOMPILE_OPTIMIZATION_LEVEL3 : D3DCOMPILE_SKIP_OPTIMIZATION);
		ComPtr<ID3DBlob> code, errors;
		const auto result = D3DCompileFromFile(path, macros.data(), &includes, "main", "ps_5_0", flags, 0, &code, &errors);
		if (errors)
			std::cerr << static_cast<const char*>(errors->GetBufferPointer());
		Check(result);
		ComPtr<ID3D11PixelShader> pixel;
		Check(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &pixel));
		Util::SetResourceName(pixel.Get(), "WaterMotionTest::PS");
		ComPtr<ID3D11ShaderReflection> reflection;
		Check(D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(&reflection)));
		ConstantBuffer frame(device, reflection.Get(), "FrameBuffer::PerFrame");
		const Matrix identity{ Vector{ 1, 0, 0, 0 }, Vector{ 0, 1, 0, 0 }, Vector{ 0, 0, 1, 0 }, Vector{ 0, 0, 0, 1 } };
		std::array current{ identity, identity }, previous{ identity, identity };
		// Opposite eye translations expose accidental use of the left-eye matrices.
		current[0][0][3] = .125f;
		current[1][0][3] = -.375f;
		previous[0][1][3] = .25f;
		previous[1][1][3] = -.5f;
		if (vr) {
			frame.SetVariable("FrameBuffer::CameraViewProjUnjittered", current);
			frame.SetVariable("FrameBuffer::CameraPreviousViewProjUnjittered", previous);
		} else {
			frame.SetVariable("FrameBuffer::CameraViewProjUnjittered", current[0]);
			frame.SetVariable("FrameBuffer::CameraPreviousViewProjUnjittered", previous[0]);
		}
		frame.SetVariable("FrameBuffer::DynamicResolutionParams2", Vector{ 1 / scale, 1, 1, 1 });
		frame.Bind(context, D3D11ShaderTest::Stage::Pixel);
		D3D11_SHADER_INPUT_BIND_DESC binding{};
		if (vr && SUCCEEDED(reflection->GetResourceBindingDescByName("PerTechnique", &binding))) {
			ConstantBuffer technique(device, reflection.Get(), "PerTechnique");
			technique.SetVariable("VPOSOffset", Vector{ 1.0f / width, 1, 0, 0 });
			technique.Bind(context, D3D11ShaderTest::Stage::Pixel);
			ConstantBuffer values(device, reflection.Get(), "VRValues");
			values.SetVariable("StereoEnabled", stereo ? 1.0f : 0.0f);
			values.Bind(context, D3D11ShaderTest::Stage::Pixel);
		}
		constexpr char triangle[] = R"(
struct Output {
    float4 position : SV_POSITION;
    float4 world : POSITION1;
    float4 previous : POSITION2;
    float4 normals : TEXCOORD8;
    float clip : SV_ClipDistance0;
    float cull : SV_CullDistance0;
};
Output main(uint id : SV_VertexID) {
    Output o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.position = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
    o.world = float4(uv, 1, 1);
    o.previous = o.world + float4(.25, -.125, 0, 0);
    o.normals = 1;
    o.clip = o.cull = 1;
    return o;
})";
		Check(D3DCompile(triangle, sizeof(triangle), nullptr, nullptr, nullptr, "main", "vs_5_0", flags, 0, &code, &errors));
		ComPtr<ID3D11VertexShader> vertex;
		Check(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &vertex));
		Util::SetResourceName(vertex.Get(), "WaterMotionTest::VS");
		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = width;
		desc.Height = desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
		desc.Format = DXGI_FORMAT_R32G32_FLOAT;
		desc.BindFlags = D3D11_BIND_RENDER_TARGET;
		ComPtr<ID3D11Texture2D> texture, staging;
		Check(device->CreateTexture2D(&desc, nullptr, &texture));
		Util::SetResourceName(texture.Get(), "WaterMotionTest::Motion");
		ComPtr<ID3D11RenderTargetView> target;
		Check(device->CreateRenderTargetView(texture.Get(), nullptr, &target));
		Util::SetResourceName(target.Get(), "WaterMotionTest::Motion RTV");
		desc.BindFlags = 0;
		desc.Usage = D3D11_USAGE_STAGING;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		Check(device->CreateTexture2D(&desc, nullptr, &staging));
		Util::SetResourceName(staging.Get(), "WaterMotionTest::Readback");
		ID3D11RenderTargetView* targets[]{ nullptr, target.Get() };
		context->OMSetRenderTargets(2, targets, nullptr);
		context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		context->VSSetShader(vertex.Get(), nullptr, 0);
		context->PSSetShader(pixel.Get(), nullptr, 0);
		const D3D11_VIEWPORT viewport{ 0, 0, width * scale, 1, 0, 1 };
		context->RSSetViewports(1, &viewport);
		context->Draw(3, 0);
		context->CopyResource(staging.Get(), texture.Get());
		D3D11_MAPPED_SUBRESOURCE mapped{};
		Check(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
		std::array<std::array<float, 2>, width> actual;
		std::memcpy(actual.data(), mapped.pData, sizeof(actual));
		context->Unmap(staging.Get(), 0);
		for (UINT x = 0; x < UINT(width * scale); ++x) {
			const UINT eye = vr && stereo && x >= width * scale / 2 ? 1 : 0;
			const std::array expected{ -.5f * (current[eye][0][3] - .25f), .5f * (.125f - previous[eye][1][3]) };
			for (UINT c = 0; c < 2; ++c)
				if (!std::isfinite(actual[x][c]) || std::abs(actual[x][c] - expected[c]) > 1e-6f)
					throw std::runtime_error("Native water motion does not match the pixel's eye and object movement");
		}
	}
}

int wmain(int argc, wchar_t** argv)
{
	try {
		ComPtr<ID3D11Device> device;
		ComPtr<ID3D11DeviceContext> context;
		Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
			D3D11_SDK_VERSION, &device, nullptr, &context));
		unsigned cases = 0;
		for (bool vr : { false, true })
			for (bool reversed : { false, true })
				for (bool stereo : { false, true })
					for (float scale : { 1.0f, .5f })
						for (bool optimized : { false, true }) {
							Verify(device.Get(), context.Get(), argc > 1 ? argv[1] : L"package/Shaders/Water.hlsl", vr, reversed, stereo, scale, optimized);
							++cases;
						}
		std::cout << "PASS: " << cases << " native water motion cases (flat/VR, depth, stereo, render scale, Od/O3)\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
