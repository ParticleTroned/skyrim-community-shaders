#ifndef NOMINMAX
#	define NOMINMAX
#endif
#include "ShaderPackageIncludes.h"
#include "d3d11_shader_test.h"

#include <array>
#include <cmath>
#include <iostream>

namespace
{
	using D3D11ShaderTest::Check;
	using D3D11ShaderTest::ConstantBuffer;
	using D3D11ShaderTest::Stage;
	template <class T>
	using ComPtr = Microsoft::WRL::ComPtr<T>;
	using Pixel = std::array<float, 4>;
	constexpr UINT Width = 8, Height = 4;
	using Pixels = std::array<Pixel, Width * Height>;

	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}

	ComPtr<ID3DBlob> Compile(bool vr, bool hdr, bool reverse, const std::filesystem::path& source = "package/Shaders/ISTemporalAA.hlsl")
	{
		std::vector<D3D_SHADER_MACRO> defines{ { "PSHADER", "1" } };
		if (vr)
			defines.push_back({ "VR", "1" });
		if (hdr)
			defines.push_back({ "HDR_OUTPUT", "1" });
		if (reverse)
			defines.push_back({ "REVERSE_Z", "1" });
		defines.push_back({ nullptr, nullptr });
		auto includes = PackageIncludes::AllFeatures(".");
		ComPtr<ID3DBlob> code, errors;
		const auto result = D3DCompileFromFile(source.c_str(), defines.data(), &includes,
			"main", "ps_5_0", D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
		if (errors)
			std::cerr << static_cast<const char*>(errors->GetBufferPointer());
		Check(result);
		return code;
	}

	struct Texture
	{
		ComPtr<ID3D11Texture2D> texture;
		ComPtr<ID3D11ShaderResourceView> srv;
		ComPtr<ID3D11RenderTargetView> rtv;
		Texture(ID3D11Device* device, bool output)
		{
			D3D11_TEXTURE2D_DESC desc{};
			desc.Width = Width;
			desc.Height = Height;
			desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
			desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
			desc.BindFlags = output ? D3D11_BIND_RENDER_TARGET : D3D11_BIND_SHADER_RESOURCE;
			Check(device->CreateTexture2D(&desc, nullptr, &texture));
			Util::SetResourceName(texture.Get(), "TerrainTAATest::Texture");
			if (output) {
				Check(device->CreateRenderTargetView(texture.Get(), nullptr, &rtv));
				Util::SetResourceName(rtv.Get(), "TerrainTAATest::Texture RTV");
			} else {
				Check(device->CreateShaderResourceView(texture.Get(), nullptr, &srv));
				Util::SetResourceName(srv.Get(), "TerrainTAATest::Texture SRV");
			}
		}
		void Write(ID3D11DeviceContext* context, const Pixels& values)
		{
			context->UpdateSubresource(texture.Get(), 0, nullptr, values.data(), Width * sizeof(Pixel), 0);
		}
		Pixels Read(ID3D11Device* device, ID3D11DeviceContext* context)
		{
			D3D11_TEXTURE2D_DESC desc{};
			texture->GetDesc(&desc);
			desc.BindFlags = 0;
			desc.Usage = D3D11_USAGE_STAGING;
			desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			ComPtr<ID3D11Texture2D> staging;
			Check(device->CreateTexture2D(&desc, nullptr, &staging));
			Util::SetResourceName(staging.Get(), "TerrainTAATest::Readback");
			context->CopyResource(staging.Get(), texture.Get());
			D3D11_MAPPED_SUBRESOURCE mapped{};
			Check(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
			Pixels values;
			for (UINT y = 0; y < Height; ++y)
				std::memcpy(values.data() + y * Width, static_cast<const std::byte*>(mapped.pData) + y * mapped.RowPitch, Width * sizeof(Pixel));
			context->Unmap(staging.Get(), 0);
			return values;
		}
	};

	double ExpectedLuma(const Pixel& color, bool hdr)
	{
		if (!hdr)
			return (color[0] * .25 + color[1] * .5 + color[2] * .25) * .75;
		constexpr double matrix[3][3]{ { .6274039149284363, .3292830288410187, .04331306740641594 },
			{ .06909728795289993, .9195404052734375, .01136231515556574 },
			{ .0163914393633604, .08801330626010895, .8955952525138855 } };
		double pq[3]{};
		for (int row = 0; row < 3; ++row) {
			double linear = 0;
			for (int col = 0; col < 3; ++col)
				linear += matrix[row][col] * std::pow(color[col], 2.2);
			const double powered = std::pow(linear / 10000, 2610.0 / 16384.0);
			pq[row] = std::pow((3424.0 / 4096 + 2413.0 / 128 * powered) / (1 + 2392.0 / 128 * powered), 2523.0 / 32);
		}
		return (pq[0] * .25 + pq[1] * .5 + pq[2] * .25) * .75;
	}

	void Run(ID3D11Device* device, ID3D11DeviceContext* context, bool vr, bool hdr, bool reverse, const std::filesystem::path& baseline)
	{
		context->ClearState();
		auto code = Compile(vr, hdr, reverse);
		ComPtr<ID3D11PixelShader> shader;
		Check(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader));
		Util::SetResourceName(shader.Get(), "TerrainTAATest::PS");
		ComPtr<ID3D11ShaderReflection> reflection;
		Check(D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(&reflection)));
		ConstantBuffer permutation(device, reflection.Get(), "Permutation::PerShader");
		Require(permutation.bytes.size() == 32 && permutation.Offset("Permutation::TerrainHistoryReset") == 24, "Reset must preserve the existing 32-byte permutation ABI");
		ConstantBuffer frame(device, reflection.Get(), "FrameBuffer::PerFrame");
		frame.SetVariable("FrameBuffer::DynamicResolutionParams1", Pixel{ 1, 1, 1, 1 });
		frame.SetVariable("FrameBuffer::DynamicResolutionParams2", Pixel{ 1, 1, 1, 1 });
		frame.Bind(context, Stage::Pixel);
		ConstantBuffer geometry(device, reflection.Get(), "PerGeometry");
		geometry.SetVariable("TexelSizeParams", Pixel{ 1.0f / Width, 1.0f / Height, 1, 1 });
		geometry.SetVariable("TexelOffset", Pixel{ 1.0f / Width, 1.0f / Height, 0, 0 });
		geometry.SetVariable("NeighborWeights", Pixel{ .25f, .25f, .25f, .25f });
		geometry.SetVariable("BlendParams", Pixel{ .1f, .9f, 0, 0 });
		geometry.SetVariable("ThresholdParams", Pixel{ 0, 0, 0, .5f });
		geometry.Bind(context, Stage::Pixel);
		const char* vertexSource = R"(
struct Output { float4 position : SV_POSITION; float2 uv : TEXCOORD0; };
Output main(uint id : SV_VertexID) {
    Output value;
    value.uv = float2((id << 1) & 2, id & 2);
    value.position = float4(value.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return value;
})";
		ComPtr<ID3DBlob> vertexCode;
		Check(D3DCompile(vertexSource, std::strlen(vertexSource), "taa-test", nullptr, nullptr, "main", "vs_5_0", D3DCOMPILE_ENABLE_STRICTNESS, 0, &vertexCode, nullptr));
		ComPtr<ID3D11VertexShader> vertex;
		Check(device->CreateVertexShader(vertexCode->GetBufferPointer(), vertexCode->GetBufferSize(), nullptr, &vertex));
		Util::SetResourceName(vertex.Get(), "TerrainTAATest::VS");
		context->VSSetShader(vertex.Get(), nullptr, 0);
		context->PSSetShader(shader.Get(), nullptr, 0);
		context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		const D3D11_VIEWPORT viewport{ 0, 0, float(Width), float(Height), 0, 1 };
		context->RSSetViewports(1, &viewport);
		D3D11_SAMPLER_DESC samplerDesc{};
		samplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
		samplerDesc.AddressU = samplerDesc.AddressV = samplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		samplerDesc.MaxLOD = D3D11_FLOAT32_MAX;
		ComPtr<ID3D11SamplerState> sampler;
		Check(device->CreateSamplerState(&samplerDesc, &sampler));
		Util::SetResourceName(sampler.Get(), "TerrainTAATest::Sampler");
		std::array<ID3D11SamplerState*, 6> samplers;
		samplers.fill(sampler.Get());
		context->PSSetSamplers(0, UINT(samplers.size()), samplers.data());
		std::array<Texture, 6> inputs{ Texture(device, false), Texture(device, false), Texture(device, false), Texture(device, false), Texture(device, false), Texture(device, false) };
		std::array<ID3D11ShaderResourceView*, 6> views;
		for (size_t i = 0; i < views.size(); ++i)
			views[i] = inputs[i].srv.Get();
		context->PSSetShaderResources(0, UINT(views.size()), views.data());
		Texture colorOutput(device, true), feedbackOutput(device, true);
		ID3D11RenderTargetView* outputs[]{ colorOutput.rtv.Get(), feedbackOutput.rtv.Get() };
		context->OMSetRenderTargets(2, outputs, nullptr);
		Pixels current;
		for (UINT i = 0; i < Width * Height; ++i) {
			const float eye = i % Width >= Width / 2 ? .35f : .1f;
			const float pattern = i % 2 == 0 ? .2f : .5f;
			const float scale = hdr ? 3.0f : 1.0f;
			current[i] = { scale * eye, scale * pattern, scale * .3f, .25f };
		}
		inputs[0].Write(context, current);
		Pixels constant;
		constant.fill({ .1f, 0, 0, 0 });
		inputs[2].Write(context, constant);
		constant.fill({ .5f, 0, 0, 0 });
		inputs[3].Write(context, constant);
		constant.fill({ 0, .25f, 0, 0 });
		inputs[4].Write(context, constant);
		for (bool transparent : { false, true }) {
			constant.fill({ 0, 0, transparent ? 1.0f : 0.0f, 0 });
			inputs[5].Write(context, constant);
			for (float history : { .1f, .9f }) {
				constant.fill({ history, .75f, .5f, 1 });
				inputs[1].Write(context, constant);
				permutation.SetVariable("Permutation::TerrainHistoryReset", 1u);
				permutation.Bind(context, Stage::Pixel);
				context->Draw(3, 0);
				const auto output = colorOutput.Read(device, context);
				const auto feedback = feedbackOutput.Read(device, context);
				for (size_t i = 0; i < output.size(); ++i) {
					for (size_t channel = 0; channel < 3; ++channel)
						Require(std::abs(output[i][channel] - current[i][channel]) < 1e-6f, "Reset must output current color in both eyes without transparency or HDR conversion drift");
					Require(output[i][3] == 1 && std::abs(feedback[i][0] - ExpectedLuma(current[i], hdr)) < 3e-5,
						"Reset must seed feedback from masked current luma in the correct color domain");
					Require(feedback[i][1] == 0 && feedback[i][2] == 0 && feedback[i][3] == 1, "Reset must remove stale flicker and motion feedback");
				}
			}
		}
		for (bool transparent : { false, true }) {
			constant.fill({ 0, 0, transparent ? 1.0f : 0.0f, 0 });
			inputs[5].Write(context, constant);
			context->PSSetShader(shader.Get(), nullptr, 0);
			permutation.SetVariable("Permutation::TerrainHistoryReset", 0u);
			permutation.Bind(context, Stage::Pixel);
			context->Draw(3, 0);
			const auto normalFeedback = feedbackOutput.Read(device, context);
			bool historyUsed = false;
			for (const auto& value : normalFeedback)
				historyUsed |= value[1] != 0 || value[2] != 0;
			Require(historyUsed, "Clearing reset must resume the normal temporal path");
			if (!baseline.empty()) {
				const auto normalColor = colorOutput.Read(device, context);
				auto baselineCode = Compile(vr, hdr, reverse, baseline);
				ComPtr<ID3D11PixelShader> baselineShader;
				Check(device->CreatePixelShader(baselineCode->GetBufferPointer(), baselineCode->GetBufferSize(), nullptr, &baselineShader));
				Util::SetResourceName(baselineShader.Get(), "TerrainTAATest::BaselinePS");
				context->PSSetShader(baselineShader.Get(), nullptr, 0);
				context->Draw(3, 0);
				const auto baselineColor = colorOutput.Read(device, context);
				const auto baselineFeedback = feedbackOutput.Read(device, context);
				for (size_t i = 0; i < normalColor.size(); ++i)
					for (size_t channel = 0; channel < 4; ++channel) {
						Require(std::abs(normalColor[i][channel] - baselineColor[i][channel]) < 1e-6f,
							"Cleared reset must preserve baseline TAA color");
						Require(std::abs(normalFeedback[i][channel] - baselineFeedback[i][channel]) < 1e-6f,
							"Cleared reset must preserve baseline TAA feedback");
					}
			}
		}
	}
}

int main(int argc, char** argv)
{
	try {
		ComPtr<ID3D11Device> device;
		ComPtr<ID3D11DeviceContext> context;
		D3D_FEATURE_LEVEL level;
		Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, &level, &context));
		for (bool vr : { false, true })
			for (bool hdr : { false, true })
				for (bool reverse : { false, true })
					Run(device.Get(), context.Get(), vr, hdr, reverse, argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::path{});
		std::cout << "Terrain native TAA reset: 8 shader permutations and 32 GPU reset conditions passed\n";
		if (argc > 1)
			std::cout << "Disabled-reset GPU color and feedback match the supplied baseline in all 16 opaque/transparent conditions\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
