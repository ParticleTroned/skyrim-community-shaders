#define NOMINMAX
#include "Utils/ShaderInclude.h"
#include "d3d11_shader_test.h"

#include <DirectXPackedVector.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace
{
	using D3D11ShaderTest::Check;
	using D3D11ShaderTest::ConstantBuffer;
	template <class T>
	using ComPtr = Microsoft::WRL::ComPtr<T>;
	using Pixel = std::array<float, 4>;
	constexpr UINT width = 8;
	using Pixels = std::array<Pixel, width>;

	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}

	struct Texture
	{
		ComPtr<ID3D11Texture2D> resource, staging;
		ComPtr<ID3D11ShaderResourceView> srv;
		ComPtr<ID3D11RenderTargetView> rtv;
		DXGI_FORMAT format;

		Texture(ID3D11Device* device, const char* name, DXGI_FORMAT format = DXGI_FORMAT_R32G32B32A32_FLOAT) : format(format)
		{
			D3D11_TEXTURE2D_DESC desc{};
			desc.Width = width;
			desc.Height = desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
			desc.Format = format;
			desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
			Check(device->CreateTexture2D(&desc, nullptr, &resource));
			Util::SetResourceName(resource.Get(), "WaterHistoryTest::%s", name);
			Check(device->CreateShaderResourceView(resource.Get(), nullptr, &srv));
			Util::SetResourceName(srv.Get(), "WaterHistoryTest::%s SRV", name);
			Check(device->CreateRenderTargetView(resource.Get(), nullptr, &rtv));
			Util::SetResourceName(rtv.Get(), "WaterHistoryTest::%s RTV", name);
			desc.BindFlags = 0;
			desc.Usage = D3D11_USAGE_STAGING;
			desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			Check(device->CreateTexture2D(&desc, nullptr, &staging));
			Util::SetResourceName(staging.Get(), "WaterHistoryTest::%s Readback", name);
		}

		Pixels Read(ID3D11DeviceContext* context)
		{
			context->CopyResource(staging.Get(), resource.Get());
			D3D11_MAPPED_SUBRESOURCE mapped{};
			Check(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
			Pixels pixels{};
			if (format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
				const auto* values = static_cast<const DirectX::PackedVector::HALF*>(mapped.pData);
				for (UINT x = 0; x < width; ++x)
					for (UINT c = 0; c < 4; ++c)
						pixels[x][c] = DirectX::PackedVector::XMConvertHalfToFloat(values[4 * x + c]);
			} else if (format == DXGI_FORMAT_R11G11B10_FLOAT) {
				const auto* values = static_cast<const DirectX::PackedVector::XMFLOAT3PK*>(mapped.pData);
				for (UINT x = 0; x < width; ++x) {
					DirectX::XMFLOAT3 value;
					DirectX::XMStoreFloat3(&value, DirectX::PackedVector::XMLoadFloat3PK(&values[x]));
					pixels[x] = { value.x, value.y, value.z, 1 };
				}
			} else {
				std::memcpy(pixels.data(), mapped.pData, sizeof(pixels));
			}
			context->Unmap(staging.Get(), 0);
			return pixels;
		}
	};

	struct Fixture
	{
		ID3D11DeviceContext* context;
		bool vr, reversed;
		ComPtr<ID3D11PixelShader> shader;
		ComPtr<ID3D11VertexShader> vertex;
		ComPtr<ID3D11ShaderReflection> reflection;
		ComPtr<ID3D11SamplerState> sampler;
		std::unique_ptr<ConstantBuffer> frame, geometry;
		Texture source, motion, depth, mask, color, historyA, historyB;

		Fixture(ID3D11Device* device, ID3D11DeviceContext* context, bool vr, bool reversed, const wchar_t* path,
			DXGI_FORMAT colorFormat = DXGI_FORMAT_R32G32B32A32_FLOAT, bool optimized = true) :
			context(context), vr(vr), reversed(reversed),
			source(device, "Source"), motion(device, "Motion"), depth(device, "Depth"), mask(device, "Mask"),
			color(device, "Color", colorFormat),
			historyA(device, "HistoryA", DXGI_FORMAT_R16G16B16A16_FLOAT), historyB(device, "HistoryB", DXGI_FORMAT_R16G16B16A16_FLOAT)
		{
			Util::CustomInclude includes{ "package/Shaders" };
			std::vector<D3D_SHADER_MACRO> defines{ { "PSHADER", "1" } };
			if (vr)
				defines.push_back({ "VR", "1" });
			if (reversed)
				defines.push_back({ "REVERSE_Z", "1" });
			defines.push_back({ nullptr, nullptr });
			ComPtr<ID3DBlob> code, errors;
			const auto flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS |
			                   (optimized ? D3DCOMPILE_OPTIMIZATION_LEVEL3 : D3DCOMPILE_SKIP_OPTIMIZATION);
			const auto compiled = D3DCompileFromFile(path, defines.data(), &includes, "main", "ps_5_0", flags, 0, &code, &errors);
			if (errors)
				std::cerr << static_cast<const char*>(errors->GetBufferPointer());
			Check(compiled);
			Check(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader));
			Util::SetResourceName(shader.Get(), "WaterHistoryTest::PS");
			Check(D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(&reflection)));
			frame = std::make_unique<ConstantBuffer>(device, reflection.Get(), "FrameBuffer::PerFrame");
			frame->SetVariable("FrameBuffer::DynamicResolutionParams1", Pixel{ 1, 1, 1, 1 });
			frame->SetVariable("FrameBuffer::DynamicResolutionParams2", Pixel{ 1, 1, 1, 1 });
			geometry = std::make_unique<ConstantBuffer>(device, reflection.Get(), "PerGeometry");
			constexpr char triangle[] = R"(
struct Output { float4 position : SV_POSITION; float2 uv : TEXCOORD0; };
Output main(uint id : SV_VertexID) {
    Output o;
    o.uv = float2((id << 1) & 2, id & 2);
    o.position = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
})";
			Check(D3DCompile(triangle, sizeof(triangle), nullptr, nullptr, nullptr, "main", "vs_5_0", flags, 0, &code, &errors));
			Check(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &vertex));
			Util::SetResourceName(vertex.Get(), "WaterHistoryTest::VS");
			D3D11_SAMPLER_DESC desc{};
			desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
			desc.AddressU = desc.AddressV = desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
			desc.MaxLOD = D3D11_FLOAT32_MAX;
			Check(device->CreateSamplerState(&desc, &sampler));
			Util::SetResourceName(sampler.Get(), "WaterHistoryTest::Sampler");
		}

		void Draw(Texture& previous, Texture& next, const Pixels& colors, float coverage, float shift, bool alternating, bool menu = false, float verticalShift = 0, UINT parity = 0)
		{
			context->ClearState();
			Pixels masks{}, velocities{}, depths{};
			for (UINT x = 0; x < width; ++x) {
				masks[x][2] = alternating && (x + parity) % 2 ? 0.0f : 1e-4f + coverage * 9e-4f;
				velocities[x][0] = shift / width * (vr ? 2.0f : 1.0f);
				velocities[x][1] = verticalShift;
				depths[x][0] = reversed ? 0.0f : 1.0f;
			}
			const std::array<Texture*, 4> inputs{ &source, &motion, &depth, &mask };
			const std::array<const Pixels*, 4> data{ &colors, &velocities, &depths, &masks };
			for (UINT i = 0; i < inputs.size(); ++i)
				context->UpdateSubresource(inputs[i]->resource.Get(), 0, nullptr, data[i]->data(), sizeof(Pixels), 0);
			const float clear[4]{};
			context->ClearRenderTargetView(next.rtv.Get(), clear);
			context->ClearRenderTargetView(color.rtv.Get(), clear);
			frame->Bind(context, D3D11ShaderTest::Stage::Pixel);
			geometry->SetVariable("NearFar_Menu_DistanceFactor", Pixel{ 1, 1000, menu ? 1.0f : 0.0f, 1 });
			geometry->Bind(context, D3D11ShaderTest::Stage::Pixel);
			ID3D11ShaderResourceView* resources[]{ source.srv.Get(), previous.srv.Get(), motion.srv.Get(), depth.srv.Get(), mask.srv.Get() };
			ID3D11SamplerState* samplers[]{ sampler.Get(), sampler.Get(), sampler.Get(), sampler.Get(), sampler.Get() };
			ID3D11RenderTargetView* targets[]{ color.rtv.Get(), next.rtv.Get() };
			context->PSSetShaderResources(0, 5, resources);
			context->PSSetSamplers(0, 5, samplers);
			context->OMSetRenderTargets(2, targets, nullptr);
			context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
			context->VSSetShader(vertex.Get(), nullptr, 0);
			context->PSSetShader(shader.Get(), nullptr, 0);
			const D3D11_VIEWPORT viewport{ 0, 0, float(width), 1, 0, 1 };
			context->RSSetViewports(1, &viewport);
			context->Draw(3, 0);
			context->ClearState();
		}
	};

	unsigned Verify(Fixture& fixture)
	{
		Pixels colors{};
		for (UINT x = 0; x < width; ++x)
			colors[x] = x < width / 2 ? Pixel{ .25f, .5f, 2, 1 } : Pixel{ 1, .1f, 8, 1 };
		unsigned cases = 0;
		const float clear[4]{};
		for (float coverage : { 1.0f, .5f, .01f }) {
			fixture.context->ClearRenderTargetView(fixture.historyB.rtv.Get(), clear);
			fixture.Draw(fixture.historyB, fixture.historyA, colors, coverage, 0, true);
			const auto encoded = fixture.historyA.Read(fixture.context);
			for (UINT x = 0; x < width; ++x) {
				if (std::abs(encoded[x][3] - (x % 2 ? 0 : coverage)) >= .001f * coverage) {
					std::cerr << "vr=" << fixture.vr << " reversed=" << fixture.reversed << " x=" << x
							  << " coverage=" << coverage << " actual=" << encoded[x][3] << '\n';
					throw std::runtime_error("History coverage or transparent clear changed");
				}
				if (x % 2)
					Require(encoded[x] == Pixel{}, "Discarded pixels retained history");
			}
			for (float shift : { 0.0f, .25f, .5f, .75f, 1.0f }) {
				fixture.Draw(fixture.historyA, fixture.historyB, colors, coverage, shift, true);
				const auto actual = fixture.color.Read(fixture.context);
				for (UINT x = 0; x < width; x += 2)
					for (UINT c = 0; c < 3; ++c)
						Require(std::isfinite(actual[x][c]) && std::abs(actual[x][c] - colors[x][c]) < .005f * (1 + colors[x][c]),
							"Filtered partial history darkened a constant water color");
				++cases;
			}
		}
		Pixels highlights = colors;
		for (UINT x = 1; x < width; x += 2)
			for (UINT c = 0; c < 3; ++c)
				highlights[x][c] *= 4;
		fixture.context->ClearRenderTargetView(fixture.historyB.rtv.Get(), clear);
		fixture.Draw(fixture.historyB, fixture.historyA, highlights, 1, 0, false, true);
		fixture.Draw(fixture.historyA, fixture.historyB, highlights, 1, .5f, false, true);
		const auto filtered = fixture.color.Read(fixture.context);
		const float black = .18f * std::exp2(-444.0f / 1023.0f * 14.0f);
		for (UINT x = 0; x < width; x += 2)
			for (UINT c = 0; c < 3; ++c) {
				const float history = std::sqrt((highlights[x][c] + black) * (highlights[x + 1][c] + black)) - black;
				const float expected = .05f * highlights[x][c] + .95f * history;
				Require(std::abs(filtered[x][c] - expected) < .01f * (1 + expected), "Fully covered highlights lost logarithmic filtering");
			}
		++cases;
		for (float invalid : { 0.0f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity() }) {
			const float value[]{ invalid, invalid, invalid, invalid };
			fixture.context->ClearRenderTargetView(fixture.historyA.rtv.Get(), value);
			fixture.Draw(fixture.historyA, fixture.historyB, colors, 1, .5f, false);
			const auto actual = fixture.color.Read(fixture.context);
			for (UINT x = 0; x < width; ++x)
				for (UINT c = 0; c < 3; ++c)
					Require(actual[x][c] == colors[x][c], "Invalid history changed the current frame");
			++cases;
		}
		for (float alpha : { 0.0f, 6e-8f, .01f, 1.0f }) {
			const float stale[]{ 65504, 65504, 65504, alpha };
			fixture.context->ClearRenderTargetView(fixture.historyA.rtv.Get(), stale);
			fixture.Draw(fixture.historyA, fixture.historyB, colors, 1, .5f, false);
			const auto actual = fixture.color.Read(fixture.context);
			for (UINT x = 0; x < width; ++x)
				for (UINT c = 0; c < 3; ++c) {
					Require(std::isfinite(actual[x][c]) && actual[x][c] >= 0 && actual[x][c] < 44,
						"Unnormalizing history overflowed its logarithmic range");
					if (alpha <= 6e-8f)
						Require(std::abs(actual[x][c] - colors[x][c]) < 1e-5f, "Negligible coverage influenced the current frame");
				}
			++cases;
		}
		for (float coverage : { 0.0f, .01f, .5f, 1.0f }) {
			Pixels bright;
			bright.fill(Pixel{ 100, 100, 100, 1 });
			fixture.context->ClearRenderTargetView(fixture.historyA.rtv.Get(), clear);
			fixture.Draw(fixture.historyA, fixture.historyB, bright, coverage, 0, false);
			const auto encoded = fixture.historyB.Read(fixture.context);
			for (const auto& value : encoded)
				Require(value[0] == value[3] && std::abs(value[3] - coverage) < .001f * std::max(coverage, .0001f), "HDR history escaped the encoded coverage bound");
			++cases;
		}
		return cases;
	}

	unsigned VerifyReprojectionBounds(Fixture& fixture)
	{
		Pixels previous, current;
		previous.fill(Pixel{ 8, 8, 8, 1 });
		current.fill(Pixel{ .1f, .1f, .1f, 1 });
		constexpr float clear[4]{};
		fixture.context->ClearRenderTargetView(fixture.historyB.rtv.Get(), clear);
		fixture.Draw(fixture.historyB, fixture.historyA, previous, 1, 0, false);

		struct Reprojection
		{
			float shift, verticalShift;
			bool rejectLeft, rejectRight, rejectAll;
		};
		const float nan = std::numeric_limits<float>::quiet_NaN();
		const float infinity = std::numeric_limits<float>::infinity();
		// Half a pixel reaches the boundary; a quarter pixel remains inside it.
		const std::array reprojections{
			Reprojection{ -.75f, 0, true, false, false },
			Reprojection{ -.5f, 0, true, false, false },
			Reprojection{ -.25f, 0, false, false, false },
			Reprojection{ 0, 0, false, false, false },
			Reprojection{ .25f, 0, false, false, false },
			Reprojection{ .5f, 0, false, true, false },
			Reprojection{ .75f, 0, false, true, false },
			Reprojection{ 0, -.75f, false, false, true },
			Reprojection{ 0, -.5f, false, false, true },
			Reprojection{ 0, -.25f, false, false, false },
			Reprojection{ 0, .25f, false, false, false },
			Reprojection{ 0, .5f, false, false, true },
			Reprojection{ 0, .75f, false, false, true },
			Reprojection{ nan, 0, false, false, true },
			Reprojection{ infinity, 0, false, false, true },
			Reprojection{ -infinity, 0, false, false, true },
			Reprojection{ 0, nan, false, false, true },
			Reprojection{ 0, infinity, false, false, true },
			Reprojection{ 0, -infinity, false, false, true }
		};
		unsigned cases = 0;
		const UINT eyeWidth = fixture.vr ? width / 2 : width;
		for (float previousScale : { 1.0f, .625f }) {
			fixture.frame->SetVariable("FrameBuffer::DynamicResolutionParams1", Pixel{ 1, 1, previousScale, previousScale });
			fixture.frame->SetVariable("FrameBuffer::DynamicResolutionParams2", Pixel{ 1, 1, 1, previousScale });
			for (bool menu : { false, true }) {
				for (const auto& reprojection : reprojections) {
					fixture.Draw(fixture.historyA, fixture.historyB, current, 1, reprojection.shift, false, menu, reprojection.verticalShift);
					const auto actual = fixture.color.Read(fixture.context);
					for (UINT x = 0; x < width; ++x) {
						const UINT eyePixel = x % eyeWidth;
						const bool reject = reprojection.rejectAll ||
						                    (reprojection.rejectLeft && eyePixel == 0) ||
						                    (reprojection.rejectRight && eyePixel == eyeWidth - 1);
						for (UINT c = 0; c < 3; ++c) {
							if (reject)
								Require(std::abs(actual[x][c] - current[x][c]) < 1e-5f, "Out-of-eye water history changed the current frame");
							else
								Require(std::isfinite(actual[x][c]) && actual[x][c] > 1 && actual[x][c] < 8.1f, "Valid water history was rejected or corrupted");
						}
					}
					++cases;
				}
			}
		}
		return cases;
	}

	unsigned VerifyHistoryRangeBoundary(Fixture& fixture)
	{
		// History just below the encoding limit must not make a rising HDR input fall.
		const float history[]{ .99951171875f, .99951171875f, .99951171875f, 1 };
		fixture.context->ClearRenderTargetView(fixture.historyA.rtv.Get(), history);
		const float black = .18f * std::exp2(-444.0f / 1023.0f * 14.0f);
		const float maximum = .18f * std::exp2((1 - 444.0f / 1023.0f) * 14.0f) - black;
		Pixels colors;
		float previous = 0;
		unsigned cases = 0;
		for (float scale : { .9998f, .9999f, 1.0f, 1.0001f, 1.0002f, 1.01f, 2.0f }) {
			const float current = maximum * scale;
			colors.fill(Pixel{ current, current, current, 1 });
			fixture.Draw(fixture.historyA, fixture.historyB, colors, 1, 0, false, true);
			const auto actual = fixture.color.Read(fixture.context);
			Require(std::isfinite(actual[0][0]) && actual[0][0] >= previous,
				"Water history introduced a downward brightness jump at the log range boundary");
			previous = actual[0][0];
			if (scale == 2.0f)
				Require(previous < current, "HDR input bypassed temporal filtering above the log range");
			const auto encoded = fixture.historyB.Read(fixture.context);
			for (const auto& pixel : encoded)
				for (UINT c = 0; c < 3; ++c)
					Require(pixel[c] >= 0 && pixel[c] <= pixel[3], "HDR history escaped its coverage bound");
			++cases;
		}
		return cases;
	}

	unsigned VerifyConstantJoin(Fixture& fixture)
	{
		unsigned cases = 0;
		const float clear[4]{};
		// Exact packed colors make a one-step change visible beside unfiltered horizon water.
		for (const Pixel color : { Pixel{ .4140625f, .44140625f, .484375f, 1 },
				 Pixel{ .03125f, 1.5f, 16, 1 }, Pixel{ 8, .0625f, .25f, 1 },
				 Pixel{ 0, 1.0f / 1048576, 1.0f / 524288, 1 } }) {
			Pixels colors;
			colors.fill(color);
			for (bool menu : { false, true }) {
				fixture.context->ClearRenderTargetView(fixture.historyA.rtv.Get(), clear);
				for (UINT frame = 0; frame < 32; ++frame) {
					const float coverage = std::array{ 1.0f, .5f, .01f, .0898776f, .9999f, .0001f, 0.0f, 1.0f }[frame % 8];
					const float shift = std::array{ 0.0f, .25f, -.5f, .75f }[frame % 4];
					auto& previous = frame % 2 ? fixture.historyB : fixture.historyA;
					auto& next = frame % 2 ? fixture.historyA : fixture.historyB;
					fixture.Draw(previous, next, colors, coverage, shift, true, menu, 0, frame % 2);
					const auto actual = fixture.color.Read(fixture.context);
					for (UINT x = frame % 2; x < width; x += 2)
						for (UINT c = 0; c < 3; ++c)
							if (actual[x][c] != color[c]) {
								std::cerr << "vr=" << fixture.vr << " reversed=" << fixture.reversed << " format=" << fixture.color.format
										  << " frame=" << frame << " coverage=" << coverage << " x=" << x << " channel=" << c
										  << " expected=" << color[c] << " actual=" << actual[x][c] << '\n';
								throw std::runtime_error("Water history introduced a color step at a moving horizon join");
							}
					++cases;
				}
			}
		}
		return cases;
	}

	unsigned VerifyStoredJoin(Fixture& fixture)
	{
		Pixels colors;
		colors.fill(Pixel{ .4140625f, .44140625f, .484375f, 1 });
		const Pixel encoded{ .52001953125f, .52685546875f, .5361328125f, 1 };
		std::array<DirectX::PackedVector::HALF, width * 4> history{};
		unsigned cases = 0;
		for (bool holes : { false, true }) {
			for (UINT x = 0; x < width; ++x)
				for (UINT c = 0; c < 4; ++c)
					history[x * 4 + c] = DirectX::PackedVector::XMConvertFloatToHalf(holes && x % 2 ? 0.0f : encoded[c]);
			fixture.context->UpdateSubresource(fixture.historyA.resource.Get(), 0, nullptr, history.data(), sizeof(history), 0);
			for (float shift : { 0.0f, .0898776f, .5f, .9101224f }) {
				fixture.Draw(fixture.historyA, fixture.historyB, colors, 1, shift, false);
				const auto actual = fixture.color.Read(fixture.context);
				for (const auto& pixel : actual)
					for (UINT c = 0; c < 3; ++c)
						Require(pixel[c] == colors[0][c], "Stored history drift left a color step at the water join");
				++cases;
			}
		}
		return cases;
	}

	unsigned VerifyEyeFootprints(Fixture& fixture)
	{
		if (!fixture.vr)
			return 0;
		unsigned cases = 0;
		Pixels current;
		current.fill(Pixel{ .1f, .1f, .1f, 1 });
		const std::array eyeColors{ Pixel{ 1, 2, 4, 1 }, Pixel{ 4, 1, 2, 1 } };
		for (float previousScale : { 1.0f, .75f, .6875f }) {
			const UINT activeWidth = UINT(width * previousScale);
			Pixels previous;
			for (UINT x = 0; x < width; ++x)
				previous[x] = x < activeWidth ? eyeColors[x < activeWidth / 2 ? 0 : 1] : Pixel{ 32, 32, 32, 1 };
			fixture.frame->SetVariable("FrameBuffer::DynamicResolutionParams1", Pixel{ 1, 1, 1, 1 });
			fixture.frame->SetVariable("FrameBuffer::DynamicResolutionParams2", Pixel{ 1, 1, 1, 1 });
			constexpr float clear[4]{};
			fixture.context->ClearRenderTargetView(fixture.historyB.rtv.Get(), clear);
			fixture.Draw(fixture.historyB, fixture.historyA, previous, 1, 0, false);
			fixture.frame->SetVariable("FrameBuffer::DynamicResolutionParams1", Pixel{ 1, 1, previousScale, 1 });
			fixture.frame->SetVariable("FrameBuffer::DynamicResolutionParams2", Pixel{ 1, 1, 1, previousScale });
			for (float shift : { -.25f, 0.0f, .25f }) {
				fixture.Draw(fixture.historyA, fixture.historyB, current, 1, shift, false, true);
				const auto actual = fixture.color.Read(fixture.context);
				for (UINT x = 0; x < width; ++x)
					for (UINT c = 0; c < 3; ++c) {
						const float expected = .05f * current[x][c] + .95f * eyeColors[x < width / 2 ? 0 : 1][c];
						Require(std::isfinite(actual[x][c]) && std::abs(actual[x][c] - expected) < .01f * (1 + expected),
							"Water history sampled another eye or inactive padding");
					}
				++cases;
			}
		}
		return cases;
	}
}

int wmain(int argc, wchar_t** argv)
{
	try {
		const bool hardware = argc == 3 && std::wstring_view(argv[2]) == L"--hardware";
		Require(argc <= 3 && (argc != 3 || hardware), "Expected optional shader path and --hardware");
		ComPtr<ID3D11Device> device;
		ComPtr<ID3D11DeviceContext> context;
		Check(D3D11CreateDevice(nullptr, hardware ? D3D_DRIVER_TYPE_HARDWARE : D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
			D3D11_SDK_VERSION, &device, nullptr, &context));
		unsigned cases = 0;
		for (bool vr : { false, true })
			for (bool reversed : { false, true })
				for (bool optimized : { false, true }) {
					Fixture fixture(device.Get(), context.Get(), vr, reversed, argc > 1 ? argv[1] : L"package/Shaders/ISWaterBlend.hlsl", DXGI_FORMAT_R32G32B32A32_FLOAT, optimized);
					cases += Verify(fixture);
					cases += VerifyHistoryRangeBoundary(fixture);
					cases += VerifyReprojectionBounds(fixture);
					cases += VerifyEyeFootprints(fixture);
					for (const auto format : { DXGI_FORMAT_R11G11B10_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT }) {
						Fixture stored(device.Get(), context.Get(), vr, reversed, argc > 1 ? argv[1] : L"package/Shaders/ISWaterBlend.hlsl", format, optimized);
						cases += VerifyConstantJoin(stored);
						cases += VerifyStoredJoin(stored);
					}
				}
		std::cout << "PASS: " << cases << " production water-history cases (flat/VR, standard/reversed depth, FP16 bilinear history, R11/FP16/FP32 output, Od/O3, "
				  << (hardware ? "hardware" : "WARP") << ")\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
