#define NOMINMAX
#include "ShaderPackageIncludes.h"
#include "adaptive_balance_test_settings.h"
#include "d3d11_shader_test.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <d3d11sdklayers.h>
#include <dxgi.h>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>

using D3D11ShaderTest::Check;
using D3D11ShaderTest::ConstantBuffer;
template <class T>
using ComPtr = Microsoft::WRL::ComPtr<T>;
using Pixel = std::array<float, 4>;
constexpr unsigned width = 257, height = 960;

std::string Read(const std::filesystem::path& path)
{
	std::ifstream in(path, std::ios::binary);
	if (!in)
		throw std::runtime_error("Cannot read " + path.string());
	return { std::istreambuf_iterator<char>(in), {} };
}

ComPtr<ID3DBlob> Compile(const std::string& source, const std::filesystem::path& root, bool optimized, bool vertex = false, bool vr = true, const std::vector<const char*>& extras = {})
{
	auto includes = PackageIncludes::AllFeatures(root);
	std::vector<D3D_SHADER_MACRO> defines{ { vertex ? "VSHADER" : "PSHADER", "1" }, { "TRUE_PBR", "1" }, { "VC", "1" } };
	for (const auto* extra : extras)
		defines.push_back({ extra, "1" });
	if (vr)
		defines.push_back({ "VR", "1" });
	defines.push_back({ nullptr, nullptr });
	ComPtr<ID3DBlob> code, errors;
	UINT flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS |
	             (optimized ? D3DCOMPILE_OPTIMIZATION_LEVEL3 : D3DCOMPILE_SKIP_OPTIMIZATION);
	auto result = D3DCompile(source.data(), source.size(), "pbr-fuzz-regression", defines.data(),
		&includes, "main", vertex ? "vs_5_0" : "ps_5_0", flags, 0, &code, &errors);
	if (errors)
		std::cerr << static_cast<const char*>(errors->GetBufferPointer());
	Check(result);
	return code;
}

struct Program
{
	ComPtr<ID3D11PixelShader> shader;
	std::map<std::string, std::unique_ptr<ConstantBuffer>> buffers;
	Program(ID3D11Device* device, const std::filesystem::path& root, const std::string& source, bool optimized, bool vr)
	{
		auto code = Compile(source, root, optimized, false, vr);
		Check(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader));
		Util::SetResourceName(shader.Get(), "PBRFuzzTest::Pixel");
		ComPtr<ID3D11ShaderReflection> reflected;
		Check(D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(&reflected)));
		D3D11_SHADER_DESC desc{};
		Check(reflected->GetDesc(&desc));
		reflection = reflected;
		for (unsigned i = 0; i < desc.ConstantBuffers; ++i) {
			D3D11_SHADER_BUFFER_DESC b{};
			Check(reflected->GetConstantBufferByIndex(i)->GetDesc(&b));
			buffers[b.Name] = std::make_unique<ConstantBuffer>(device, reflected.Get(), b.Name);
		}
		Set("MaterialData", Pixel{ 0, 0, 1, 0 });
		Set("ProbeNormal", Pixel{ 0, 0, 1, 0 });
		Member("SharedData::adaptiveBalanceSettings", "appearance", AdaptiveBalanceTest::NeutralAppearance());
	}
	template <class T>
	void Set(const char* name, const T& value)
	{
		for (auto& [key, buffer] : buffers) {
			D3D11_SHADER_VARIABLE_DESC d{};
			if (SUCCEEDED(buffer->reflection->GetVariableByName(name)->GetDesc(&d))) {
				buffer->SetVariable(name, value);
				return;
			}
		}
		throw std::runtime_error(std::string("Missing fixture variable: ") + name);
	}
	template <class T>
	void Member(const char* name, const char* member, const T& value)
	{
		for (auto& [key, buffer] : buffers) {
			D3D11_SHADER_VARIABLE_DESC d{};
			if (SUCCEEDED(buffer->reflection->GetVariableByName(name)->GetDesc(&d))) {
				buffer->SetMember(name, member, value);
				return;
			}
		}
		throw std::runtime_error(std::string("Missing fixture struct: ") + name);
	}
	void Bind(ID3D11DeviceContext* context)
	{
		for (auto& [key, buffer] : buffers) buffer->Bind(context, D3D11ShaderTest::Stage::Pixel);
		context->PSSetShader(shader.Get(), nullptr, 0);
	}
	ComPtr<ID3D11ShaderReflection> reflection;
};

struct Surface
{
	ComPtr<ID3D11Texture2D> target, staging;
	ComPtr<ID3D11RenderTargetView> view;
	Surface(ID3D11Device* device)
	{
		D3D11_TEXTURE2D_DESC d{};
		d.Width = width;
		d.Height = height;
		d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
		d.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
		d.BindFlags = D3D11_BIND_RENDER_TARGET;
		Check(device->CreateTexture2D(&d, nullptr, &target));
		Util::SetResourceName(target.Get(), "PBRFuzzTest::Output");
		Check(device->CreateRenderTargetView(target.Get(), nullptr, &view));
		Util::SetResourceName(view.Get(), "PBRFuzzTest::Output RTV");
		d.BindFlags = 0;
		d.Usage = D3D11_USAGE_STAGING;
		d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		Check(device->CreateTexture2D(&d, nullptr, &staging));
		Util::SetResourceName(staging.Get(), "PBRFuzzTest::Readback");
	}
	std::vector<Pixel> Readback(ID3D11DeviceContext* context)
	{
		context->CopyResource(staging.Get(), target.Get());
		D3D11_MAPPED_SUBRESOURCE m{};
		Check(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m));
		std::vector<Pixel> pixels(width * height);
		for (unsigned y = 0; y < height; ++y) std::memcpy(pixels.data() + y * width, static_cast<const char*>(m.pData) + y * m.RowPitch, width * sizeof(Pixel));
		context->Unmap(staging.Get(), 0);
		return pixels;
	}
};

void Require(bool value, const char* reason)
{
	if (!value)
		throw std::runtime_error(reason);
}

int main(int argc, char** argv)
try {
	bool hardware = false, debug = false;
	for (int i = 1; i < argc; ++i) {
		if (std::string(argv[i]) == "--hardware")
			hardware = true;
		else if (std::string(argv[i]) == "--debug")
			debug = true;
		else
			throw std::runtime_error("Expected --hardware or --debug");
	}
	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11DeviceContext> context;
	Check(D3D11CreateDevice(nullptr, hardware ? D3D_DRIVER_TYPE_HARDWARE : D3D_DRIVER_TYPE_WARP, nullptr,
		debug ? D3D11_CREATE_DEVICE_DEBUG : 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context));
	ComPtr<ID3D11InfoQueue> messages;
	if (debug)
		Check(device.As(&messages));
	const auto root = std::filesystem::current_path();
	const auto lighting = Read(root / "package/Shaders/Lighting.hlsl");
	for (bool vr : { false, true })
		for (bool vertex : { false, true })
			for (const std::vector<const char*>& extras : std::vector<std::vector<const char*>>{ {}, { "MODELSPACENORMALS" }, { "PROJECTED_UV" }, { "TREE_ANIM" }, { "SKINNED" }, { "LIGHT_LIMIT_FIX" } }) {
				auto compiled = Compile(lighting, root, true, vertex, vr, extras);
				if (!vertex) {
					ComPtr<ID3D11ShaderReflection> reflection;
					Check(D3DReflect(compiled->GetBufferPointer(), compiled->GetBufferSize(), IID_PPV_ARGS(&reflection)));
					D3D11_SHADER_INPUT_BIND_DESC binding{};
					Check(reflection->GetResourceBindingDescByName("TexParallaxSampler", &binding));
					Require(binding.BindPoint == 4, "Object fuzz roughness must use displacement slot 4");
				}
			}
	std::cout << "24 complete PBR Lighting permutations passed" << std::endl;
	auto vs = Compile("float4 main(uint i:SV_VertexID):SV_Position{return float4(i==2?3:-1,i==1?3:-1,0,1);}", root, true, true);
	ComPtr<ID3D11VertexShader> vertex;
	Check(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &vertex));
	Util::SetResourceName(vertex.Get(), "PBRFuzzTest::Vertex");
	Surface surface(device.Get());
	D3D11_BLEND_DESC blend{};
	auto& rt = blend.RenderTarget[0];
	rt.BlendEnable = TRUE;
	rt.SrcBlend = D3D11_BLEND_SRC_ALPHA;
	rt.DestBlend = D3D11_BLEND_ONE;
	rt.BlendOp = D3D11_BLEND_OP_ADD;
	rt.SrcBlendAlpha = D3D11_BLEND_ONE;
	rt.DestBlendAlpha = D3D11_BLEND_ZERO;
	rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
	rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
	ComPtr<ID3D11BlendState> blendState;
	Check(device->CreateBlendState(&blend, &blendState));
	Util::SetResourceName(blendState.Get(), "PBRFuzzTest::AlphaBlend");
	context->VSSetShader(vertex.Get(), nullptr, 0);
	context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	D3D11_VIEWPORT viewport{ 0, 0, float(width), float(height), 0, 1 };
	context->RSSetViewports(1, &viewport);
	context->OMSetRenderTargets(1, surface.view.GetAddressOf(), nullptr);
	context->OMSetBlendState(blendState.Get(), nullptr, 0xffffffff);
	unsigned samples = 0;
	for (bool vr : { false, true })
		for (bool optimized : { false, true }) {
			Program program(device.Get(), root, Read(root / "tests/pbr_fuzz.hlsl"), optimized, vr);
			auto render = [&](float angle, bool fuzz, bool poison = false) {
				program.Set("ProbeControls", Pixel{ angle, 0, 1, poison ? 1.f : 0.f });
				program.Set("PBRFlags", fuzz ? 512u : 0u);
				program.Bind(context.Get());
				context->ClearRenderTargetView(surface.view.Get(), Pixel{}.data());
				context->Draw(3, 0);
				return surface.Readback(context.Get());
			};
			for (unsigned linear : { 0u, 1u })
				for (unsigned scene : { 0u, 1u }) {
					program.Member("SharedData::linearLightingSettings", "enableLinearLighting", linear);
					program.Set("Permutation::ExtraShaderDescriptor", scene);
					for (float angle : { 0.f, 1.55f, 1.5707863f, 2.8f, -1.5707863f }) {
						auto baseline = render(angle, false);
						auto fuzz = render(angle, true);
						constexpr float alphas[] = { 0, .001f, .1f, 1 };
						for (unsigned i = 0; i < fuzz.size(); ++i) {
							const unsigned row = i / width;
							const float alpha = alphas[row / 240];
							for (unsigned c = 0; c < 4; ++c)
								Require(std::isfinite(fuzz[i][c]), "Non-finite fuzz output");
							Require(std::abs(fuzz[i][3] - alpha) < 1e-6f, "Fuzz changed material alpha");
							for (unsigned c = 0; c < 3; ++c) {
								if (!(fuzz[i][c] >= 0 && fuzz[i][c] < 10)) {
									std::cerr << "angle=" << angle << " linear=" << linear << " scene=" << scene << " x=" << i % width << " row=" << row << " value=" << fuzz[i][c] << " baseline=" << baseline[i][c] << std::endl;
									throw std::runtime_error("Fuzz grazing highlight regression");
								}
								if (alpha == 0)
									Require(fuzz[i][c] == 0, "Transparent plane leaked light");
								if ((row / 80) % 3 == 0)
									Require(std::abs(fuzz[i][c] - baseline[i][c]) < 1e-5f, "Zero-weight fuzz changed substrate");
							}
						}
						if (angle == 1.5707863f) {
							constexpr unsigned smoothRow = 5 + 8 * (1 + 10 * (2 + 3));
							constexpr unsigned roughRow = 5 + 8 * (5 + 10 * (2 + 3));
							const auto smooth = fuzz[smoothRow * width + width - 1][2];
							const auto rough = fuzz[roughRow * width + width - 1][2];
							Require(smooth < .01f, "Near-transparent grazing plane flashed");
							Require(std::abs(smooth - rough) > 1e-7f, "Authored roughness was discarded");
						}
						samples += unsigned(fuzz.size());
					}
				}
			auto poisoned = render(0, true, true);
			Require(poisoned.front()[3] == 1 && poisoned.front()[2] > 0, "Alpha positive control did not activate");
			std::cout << "Passed " << (vr ? "VR" : "SE/AE") << (optimized ? " /O3" : " /Od") << std::endl;
		}
	context->ClearState();
	if (messages)
		for (UINT64 i = 0; i < messages->GetNumStoredMessages(); ++i) {
			SIZE_T size = 0;
			Check(messages->GetMessage(i, nullptr, &size));
			std::vector<std::byte> data(size);
			auto* message = reinterpret_cast<D3D11_MESSAGE*>(data.data());
			Check(messages->GetMessage(i, message, &size));
			if (message->Severity <= D3D11_MESSAGE_SEVERITY_WARNING)
				throw std::runtime_error(message->pDescription);
		}
	std::cout << "PBR fuzz regression passed: " << samples << " samples" << std::endl;
	return 0;
} catch (const std::exception& error) {
	std::cerr << error.what() << std::endl;
	return 1;
}
