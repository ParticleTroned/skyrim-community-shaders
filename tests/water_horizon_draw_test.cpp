#define NOMINMAX
#include "Features/WaterHorizonVisibility.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <filesystem>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <vector>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

void Check(HRESULT result)
{
	if (FAILED(result))
		throw std::runtime_error("D3D operation failed: " + std::to_string(result));
}

void Require(bool condition, const char* message)
{
	if (!condition)
		throw std::runtime_error(message);
}

ComPtr<ID3DBlob> Compile(const wchar_t* source, const char* stage, bool stereo, bool haze = false)
{
	const auto segments = std::to_string(WaterHorizon::HazeSegments);
	D3D_SHADER_MACRO macros[] = { { stage, "1" }, { stereo ? "VR" : "FLAT", "1" }, { haze ? "HORIZON_HAZE" : "NO_HAZE", "1" }, { "HORIZON_HAZE_SEGMENTS", segments.c_str() }, { nullptr, nullptr } };
	ComPtr<ID3DBlob> code, errors;
	const auto result = D3DCompileFromFile(source, macros, D3D_COMPILE_STANDARD_FILE_INCLUDE, "main",
		stage[0] == 'V' ? "vs_5_0" : "ps_5_0", D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS, 0, &code, &errors);
	if (errors)
		std::cerr.write(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize());
	Check(result);
	return code;
}

ComPtr<ID3D11Buffer> ConstantBuffer(ID3D11Device* device, const std::vector<float>& values)
{
	D3D11_BUFFER_DESC desc{};
	desc.ByteWidth = static_cast<UINT>((values.size() * sizeof(float) + 15) & ~15u);
	desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	D3D11_SUBRESOURCE_DATA initial{ values.data(), 0, 0 };
	ComPtr<ID3D11Buffer> buffer;
	Check(device->CreateBuffer(&desc, &initial, &buffer));
	return buffer;
}

enum class Appearance
{
	Default,
	Dark,
	Tint,
	TintDisabled,
	AuthoredFresnel,
	Environment,
	ReflectionOff,
	ReflectionHalf
};

void SetField(ID3D11ShaderReflection* reflection, std::vector<float>& data, const char* variable, const char* member, float value, bool integer = false, unsigned count = 1)
{
	D3D11_SHADER_DESC shader{};
	Check(reflection->GetDesc(&shader));
	for (UINT cb = 0; cb < shader.ConstantBuffers; ++cb) {
		auto* buffer = reflection->GetConstantBufferByIndex(cb);
		D3D11_SHADER_BUFFER_DESC bufferDesc{};
		Check(buffer->GetDesc(&bufferDesc));
		for (UINT index = 0; index < bufferDesc.Variables; ++index) {
			auto* field = buffer->GetVariableByIndex(index);
			D3D11_SHADER_VARIABLE_DESC desc{};
			Check(field->GetDesc(&desc));
			if (!std::string_view(desc.Name).ends_with(variable))
				continue;
			auto* type = field->GetType();
			UINT byteOffset = desc.StartOffset;
			std::string_view path = member;
			while (!path.empty()) {
				const auto dot = path.find('.');
				type = type->GetMemberTypeByName(std::string(path.substr(0, dot)).c_str());
				D3D11_SHADER_TYPE_DESC typeDesc{};
				Check(type->GetDesc(&typeDesc));
				byteOffset += typeDesc.Offset;
				path = dot == path.npos ? std::string_view{} : path.substr(dot + 1);
			}
			const auto offset = byteOffset / sizeof(float);
			Require(offset + count <= data.size(), "Reflected constant exceeds buffer");
			std::fill_n(data.begin() + offset, count, integer ? std::bit_cast<float>(static_cast<UINT>(value)) : value);
			return;
		}
	}
	throw std::runtime_error("Missing shader constant: " + std::string(variable) + "." + member);
}

void ConfigureAppearance(Appearance appearance, ID3DBlob* code, std::vector<float>& horizon, std::vector<float>& shared)
{
	if (appearance == Appearance::Default)
		return;
	ComPtr<ID3D11ShaderReflection> reflection;
	Check(D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(&reflection)));
	const auto water = [&](const char* field, float value, bool integer = false) {
		SetField(reflection.Get(), shared, "waterAppearanceSettings", field, value, integer);
	};
	water("Enabled", 1, true);
	water("WaterBrightness", appearance == Appearance::Dark ? 0.0f : 1.0f);
	water("GlobalReflectionAmount", 1);
	water("FresnelMin", 1);
	water("FresnelMax", 1);
	if (appearance == Appearance::Tint || appearance == Appearance::TintDisabled) {
		water("FresnelMin", 0);
		water("FresnelMax", 0);
		SetField(reflection.Get(), shared, "unifiedWaterSettings", "WaterTintStrength", 1);
		SetField(reflection.Get(), shared, "unifiedWaterSettings", "WaterTintColor", 1);
		horizon[27] = appearance == Appearance::Tint ? 1.0f : 0.0f;
	}
	if (appearance == Appearance::AuthoredFresnel) {
		water("Enabled", 0, true);
		horizon[0] = 1;
		horizon[2] = 0;
		horizon[3] = 1;
	}
	if (appearance >= Appearance::Environment) {
		horizon[26] = 1;
		SetField(reflection.Get(), shared, "lodBlendingSettings", "WaterReflectionStrength",
			appearance == Appearance::Environment ? -1 : appearance == Appearance::ReflectionOff ? 0 :
																								   0.5f);
	}
}

std::array<float, 3> ExpectedColour(Appearance appearance)
{
	switch (appearance) {
	case Appearance::Dark:
		return { 0, 0, 0 };
	case Appearance::Tint:
		return { 1, 0, 0 };
	case Appearance::Environment:
		return { 0, 1, 0 };
	case Appearance::ReflectionHalf:
		return { 0, 0.5f, 0.5f };
	default:
		return { 0, 0, 1 };
	}
}

std::vector<float> Camera(bool stereo, bool reversed, bool rightUnderwater, int history, float submergedHeight)
{
	std::vector<float> result(stereo ? 348 : 180, 0.0f);
	const float a = reversed ? -1.0f / 999.0f : 1000.0f / 999.0f;
	const float b = reversed ? 1000.0f / 999.0f : -1000.0f / 999.0f;
	const std::array<float, 16> inverse{ 1, 0, 0, 0, 0, 0, 0, 1, 0, 1, 0, 0, 0, 0, 1 / b, -a / b };
	const std::array<float, 16> projection{ 1, 0, 0, 0, 0, 0, 1, 0, 0, a, 0, b, 0, 1, 0, 0 };
	const std::array<float, 16> inverseProjection{ 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 1 / b, -a / b };
	const std::array<float, 16> identity{ 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
	for (unsigned eye = 0; eye < (stereo ? 2u : 1u); ++eye) {
		std::copy(inverse.begin(), inverse.end(), result.begin() + (stereo ? 256 : 128) + 16 * eye);
		std::copy(inverseProjection.begin(), inverseProjection.end(), result.begin() + (stereo ? 288 : 144) + 16 * eye);
		std::copy(identity.begin(), identity.end(), result.begin() + (stereo ? 224 : 112) + 16 * eye);
		std::copy(projection.begin(), projection.end(), result.begin() + (stereo ? 64 : 32) + 16 * eye);
		std::copy(projection.begin(), projection.end(), result.begin() + (stereo ? 96 : 48) + 16 * eye);
		std::copy(projection.begin(), projection.end(), result.begin() + (stereo ? 128 : 64) + 16 * eye);
		result[(stereo ? 320 : 160) + 4 * eye + 2] = rightUnderwater && eye == 1 ? submergedHeight : 100.0f;
		result[(stereo ? 328 : 164) + 4 * eye + 2] = result[(stereo ? 320 : 160) + 4 * eye + 2];
		result[(stereo ? 328 : 164) + 4 * eye] = history == 1 ? -10.0f * (eye + 1) : 0;
		if (history == 2)
			std::fill_n(result.begin() + (stereo ? 128 : 64) + 16 * eye, 16, 0.0f);
	}
	return result;
}

struct Condition
{
	bool stereo, reversed, occluded, rightUnderwater;
	float scale;
	bool farOccluder;
	Appearance appearance;
	int history;
	float hazeDegrees = 0;
	bool nativeWater = false;
	bool nativeAtClearDepth = false;
	bool d24 = false;
};

// A finite native-water surface ends at 526..667 units, short of the 1000-unit far plane.
bool NativeWaterAt(unsigned x, unsigned y, unsigned width, const Condition& condition)
{
	const float eyeWidth = (condition.stereo ? width / 2 : width) * condition.scale;
	const float ndcY = 1 - (y + 0.5f) * 2 / (64 * condition.scale);
	const float edge = 0.15f + 0.04f * std::fmod(x + 0.5f, eyeWidth) / eyeWidth;
	return condition.nativeWater && !condition.occluded && !condition.farOccluder &&
	       x < width * condition.scale && y < 64 * condition.scale &&
	       (!condition.rightUnderwater || x < width * condition.scale / 2) && ndcY < -edge;
}

constexpr std::array<std::array<float, 4>, 3> nativeOutputs{ { { 0, 1, 0, 0 }, { 0.2f, -0.3f, 0, 0 }, { 0, 0, 0.4f, 0 } } };

float NativeWaterDepth(const Condition& condition)
{
	return condition.nativeAtClearDepth ? (condition.reversed ? 0.0f : 1.0f) : (condition.reversed ? 0.25f : 0.75f);
}

void VerifyOutput(ID3D11Device* device, ID3D11DeviceContext* context,
	const std::array<ComPtr<ID3D11Texture2D>, 3>& colours, ID3D11Texture2D* depth,
	const Condition& condition, float sceneDepth)
{
	const auto& [stereo, reversed, occluded, rightUnderwater, scale, farOccluder, appearance, history, hazeDegrees, nativeWater, nativeAtClearDepth, d24] = condition;
	D3D11_TEXTURE2D_DESC texture{};
	depth->GetDesc(&texture);
	const auto width = texture.Width;
	texture.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
	texture.BindFlags = 0;
	texture.Usage = D3D11_USAGE_STAGING;
	texture.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	ComPtr<ID3D11Texture2D> readback;
	Check(device->CreateTexture2D(&texture, nullptr, &readback));
	context->CopyResource(readback.Get(), colours[0].Get());
	D3D11_MAPPED_SUBRESOURCE mapped{};
	Check(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped));
	unsigned pixels = 0;
	for (unsigned y = 0; y < 64; ++y) {
		const auto* row = reinterpret_cast<const float*>(static_cast<const char*>(mapped.pData) + y * mapped.RowPitch);
		for (unsigned x = 0; x < width; ++x) {
			const float ndcY = 1 - (static_cast<float>(y) + 0.5f) * 2 / (64 * scale);
			const bool inViewport = x < width * scale && y < 64 * scale;
			const bool visibleEye = !rightUnderwater || x < width * scale / 2;
			const bool native = NativeWaterAt(x, y, width, condition);
			const bool expected = !occluded && !farOccluder && !native && inViewport && visibleEye && ndcY < 0;
			Require(std::isfinite(row[x * 4 + 2]), "Nonfinite horizon shading");
			const auto expectedColour = ExpectedColour(appearance);
			float hazeAlpha = 0;
			if (condition.hazeDegrees > 0 && !occluded && inViewport && visibleEye) {
				const float eyeWidth = (stereo ? width / 2 : width) * scale;
				const float ndcX = 2 * (std::fmod(static_cast<float>(x) + 0.5f, eyeWidth) / eyeWidth) - 1;
				const float fade = std::clamp(std::abs(ndcY) / (std::sqrt(ndcX * ndcX + 1) * std::tan(condition.hazeDegrees * 3.14159265358979323846f / 180)), 0.0f, 1.0f);
				hazeAlpha = 1 - fade * fade * (3 - 2 * fade);
			}
			// Clipped vertices snap to subpixels, slightly shifting a narrow alpha ramp.
			const float colourTolerance = hazeDegrees > 0 ? 1.0f / 255.0f : 1e-4f;
			for (unsigned channel = 0; channel < 3; ++channel) {
				const float fogColour = 0.25f * (channel + 1);
				const float colour = (native ? nativeOutputs[0][channel] : expected ? expectedColour[channel] :
																					  0.0f) *
				                         (1 - hazeAlpha) +
				                     fogColour * hazeAlpha;
				if (std::abs(row[x * 4 + channel] - colour) >= colourTolerance)
					std::cerr << "Colour mismatch at " << x << ',' << y << " channel " << channel << ": actual=" << row[x * 4 + channel]
							  << " expected=" << colour << " stereo=" << stereo << " reversed=" << reversed << " haze=" << hazeDegrees << '\n';
				Require(std::abs(row[x * 4 + channel] - colour) < colourTolerance,
					"Horizon water or fog-coloured haze differs from expected blending");
			}
			Require(row[x * 4 + 3] == 0, "Haze changed scene alpha");
			pixels += expected;
		}
	}
	context->Unmap(readback.Get(), 0);
	Require(occluded || farOccluder || pixels > 0, "Visible horizon was lost");
	for (unsigned target = 1; target < 3; ++target) {
		context->CopyResource(readback.Get(), colours[target].Get());
		Check(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped));
		for (unsigned y = 0; y < 64; ++y) {
			const auto* row = reinterpret_cast<const float*>(static_cast<const char*>(mapped.pData) + y * mapped.RowPitch);
			for (unsigned x = 0; x < width; ++x) {
				if (NativeWaterAt(x, y, width, condition)) {
					for (unsigned channel = 0; channel < 4; ++channel)
						Require(row[x * 4 + channel] == nativeOutputs[target][channel], "Horizon overwrote native water motion or mask");
					continue;
				}
				Require(std::isfinite(row[x * 4]) && std::isfinite(row[x * 4 + 1]) && std::isfinite(row[x * 4 + 2]), "Invalid motion or water mask");
				const float ndcY = 1 - (static_cast<float>(y) + 0.5f) * 2 / (64 * scale);
				const bool visible = !occluded && !farOccluder && x < width * scale && y < 64 * scale &&
				                     (!rightUnderwater || x < width * scale / 2) && ndcY < 0;
				if (target == 1) {
					const unsigned eye = stereo && x >= width * scale / 2 ? 1 : 0;
					const float velocity = history == 1 && visible ? -0.05f * ndcY * (eye + 1) : 0;
					Require(std::abs(row[x * 4] - velocity) < 1e-5f && std::abs(row[x * 4 + 1]) < 1e-5f, "Incorrect per-eye horizon velocity");
				} else {
					const float eyeWidth = (stereo ? width / 2 : width) * scale;
					const float ndcX = 2 * (std::fmod(static_cast<float>(x) + 0.5f, eyeWidth) / eyeWidth) - 1;
					// Subpixel clipping perturbs the interpolated normal at this small test resolution.
					const float coverage = visible ? -ndcY / std::sqrt(ndcX * ndcX + ndcY * ndcY + 1) : 0;
					if (std::abs(row[x * 4 + 2] - coverage) >= 2e-4f)
						std::cerr << "Coverage mismatch at " << x << ',' << y << ": actual=" << row[x * 4 + 2] << " expected=" << coverage
								  << " stereo=" << stereo << " reversed=" << reversed << " haze=" << hazeDegrees << '\n';
					Require(row[x * 4] == 0 && row[x * 4 + 1] == 0 && row[x * 4 + 3] == 0 &&
								std::abs(row[x * 4 + 2] - coverage) < 2e-4f,
						"Haze or horizon changed surface coverage outside water");
				}
			}
		}
		context->Unmap(readback.Get(), 0);
	}
	texture.Format = d24 ? DXGI_FORMAT_D24_UNORM_S8_UINT : DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
	readback.Reset();
	Check(device->CreateTexture2D(&texture, nullptr, &readback));
	context->CopyResource(readback.Get(), depth);
	Check(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped));
	const float foldedDepth = reversed ? 8.0f / 16777216.0f : 1.0f - 8.0f / 16777216.0f;
	for (unsigned y = 0; y < 64; ++y) {
		const auto* row = reinterpret_cast<const float*>(static_cast<const char*>(mapped.pData) + y * mapped.RowPitch);
		for (unsigned x = 0; x < width; ++x) {
			const bool native = NativeWaterAt(x, y, width, condition);
			const float ndcY = 1 - (static_cast<float>(y) + 0.5f) * 2 / (64 * scale);
			const bool visible = !occluded && !farOccluder && !native && x < width * scale && y < 64 * scale &&
			                     (!rightUnderwater || x < width * scale / 2) && ndcY < 0;
			const auto packed = std::bit_cast<uint32_t>(row[x]);
			const float actualDepth = d24 ? (packed & 0xFFFFFF) / 16777215.0f : row[x * 2];
			const float expectedDepth = native ? NativeWaterDepth(condition) : visible ? foldedDepth :
			                                                                             sceneDepth;
			Require(std::abs(actualDepth - expectedDepth) <= (d24 ? 1.0f / 16777215.0f : 0.0f), "Horizon changed depth outside its visible water pixels");
			const auto stencil = d24 ? packed >> 24 : std::bit_cast<uint32_t>(row[x * 2 + 1]) & 0xFF;
			Require(stencil == (native ? 6u : 4u), "Horizon changed native or unrelated stencil bits");
		}
	}
	context->Unmap(readback.Get(), 0);
}

unsigned passedRenderConditions = 0;

void Render(bool stereo, bool reversed, bool occluded, bool rightUnderwater, float scale, bool farOccluder = false, Appearance appearance = Appearance::Default, int history = 0, float hazeDegrees = 0, bool nativeWater = false, bool nativeAtClearDepth = false, bool d24 = false, float submergedHeight = -100.0f)
{
	const Condition condition{ stereo, reversed, occluded, rightUnderwater, scale, farOccluder, appearance, history, hazeDegrees, nativeWater, nativeAtClearDepth, d24 };
	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11DeviceContext> context;
	Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context));
	const auto vsCode = Compile(L"WaterHorizon.hlsl", "VSHADER", stereo);
	const auto psCode = Compile(L"WaterHorizon.hlsl", "PSHADER", stereo);
	ComPtr<ID3D11VertexShader> vs;
	ComPtr<ID3D11PixelShader> ps;
	Check(device->CreateVertexShader(vsCode->GetBufferPointer(), vsCode->GetBufferSize(), nullptr, &vs));
	Check(device->CreatePixelShader(psCode->GetBufferPointer(), psCode->GetBufferSize(), nullptr, &ps));
	context->VSSetShader(vs.Get(), nullptr, 0);
	context->PSSetShader(ps.Get(), nullptr, 0);
	context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

	std::vector<float> horizon(28, 0.0f);
	horizon[2] = horizon[6] = 1.0f;
	horizon[12] = 0.25f;
	horizon[13] = 0.5f;
	horizon[14] = 0.75f;
	horizon[17] = 1000;
	horizon[18] = 1;
	horizon[21] = 1;
	horizon[22] = 1;
	horizon[24] = 1;
	horizon[25] = reversed ? 1.0f : 0.0f;
	horizon[7] = std::tan(hazeDegrees * 3.14159265358979323846f / 180);
	std::vector<float> featureValues(16384, 0.0f);
	ComPtr<ID3D11ShaderReflection> reflection;
	Check(D3DReflect(psCode->GetBufferPointer(), psCode->GetBufferSize(), IID_PPV_ARGS(&reflection)));
	SetField(reflection.Get(), featureValues, "adaptiveBalanceSettings", "appearance.fogBrightness", 1);
	SetField(reflection.Get(), featureValues, "adaptiveBalanceSettings", "appearance.fogSaturation", 1);
	SetField(reflection.Get(), featureValues, "adaptiveBalanceSettings", "appearance.fogTint", 1, false, 3);
	ConfigureAppearance(appearance, psCode.Get(), horizon, featureValues);
	auto cb = ConstantBuffer(device.Get(), horizon);
	auto frame = ConstantBuffer(device.Get(), Camera(stereo, reversed, rightUnderwater, history, submergedHeight));
	auto shared = ConstantBuffer(device.Get(), featureValues);
	std::vector<float> sceneValues(16384, 0.0f);
	sceneValues[12 * 4 + 3] = -1e10f;
	auto scene = ConstantBuffer(device.Get(), sceneValues);
	ID3D11Buffer* buffers[] = { cb.Get() };
	context->VSSetConstantBuffers(0, 1, buffers);
	context->PSSetConstantBuffers(0, 1, buffers);
	buffers[0] = frame.Get();
	context->VSSetConstantBuffers(12, 1, buffers);
	context->PSSetConstantBuffers(12, 1, buffers);
	buffers[0] = scene.Get();
	context->PSSetConstantBuffers(5, 1, buffers);
	buffers[0] = shared.Get();
	context->PSSetConstantBuffers(6, 1, buffers);

	ComPtr<ID3D11Texture2D> environment;
	ComPtr<ID3D11ShaderResourceView> environmentView;
	ComPtr<ID3D11SamplerState> sampler;
	if (appearance >= Appearance::Environment) {
		const std::array<float, 4> green{ 0, 1, 0, 0 };
		std::array<D3D11_SUBRESOURCE_DATA, 6> faces;
		for (auto& face : faces)
			face = { green.data(), sizeof(green), 0 };
		D3D11_TEXTURE2D_DESC cube{};
		cube.Width = cube.Height = cube.MipLevels = cube.SampleDesc.Count = 1;
		cube.ArraySize = 6;
		cube.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
		cube.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		cube.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;
		Check(device->CreateTexture2D(&cube, faces.data(), &environment));
		Check(device->CreateShaderResourceView(environment.Get(), nullptr, &environmentView));
		D3D11_SAMPLER_DESC sampling{};
		sampling.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
		sampling.AddressU = sampling.AddressV = sampling.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		sampling.MaxLOD = D3D11_FLOAT32_MAX;
		Check(device->CreateSamplerState(&sampling, &sampler));
		auto* input = environmentView.Get();
		context->PSSetShaderResources(0, 1, &input);
		auto* samplingState = sampler.Get();
		context->PSSetSamplers(0, 1, &samplingState);
	}

	const unsigned width = stereo ? 128 : 64;
	D3D11_TEXTURE2D_DESC texture{};
	texture.Width = width;
	texture.Height = 64;
	texture.MipLevels = texture.ArraySize = texture.SampleDesc.Count = 1;
	texture.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
	texture.BindFlags = D3D11_BIND_RENDER_TARGET;
	std::array<ComPtr<ID3D11Texture2D>, 3> colours;
	std::array<ComPtr<ID3D11RenderTargetView>, 3> views;
	std::array<ID3D11RenderTargetView*, 3> rawViews;
	for (unsigned index = 0; index < 3; ++index) {
		std::vector<std::array<float, 4>> pixels(width * 64);
		for (unsigned y = 0; y < 64; ++y)
			for (unsigned x = 0; x < width; ++x)
				if (NativeWaterAt(x, y, width, condition))
					pixels[y * width + x] = nativeOutputs[index];
		D3D11_SUBRESOURCE_DATA initial{ pixels.data(), width * sizeof(pixels[0]), 0 };
		Check(device->CreateTexture2D(&texture, &initial, &colours[index]));
		Check(device->CreateRenderTargetView(colours[index].Get(), nullptr, &views[index]));
		rawViews[index] = views[index].Get();
	}
	texture.Format = d24 ? DXGI_FORMAT_D24_UNORM_S8_UINT : DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
	texture.BindFlags = D3D11_BIND_DEPTH_STENCIL;
	ComPtr<ID3D11Texture2D> depth;
	ComPtr<ID3D11DepthStencilView> depthView;
	const float sceneDepth = farOccluder ? (reversed ? 1.0f / 16777216.0f : 1.0f - 1.0f / 16777216.0f) : (occluded ? 0.5f : (reversed ? 0.0f : 1.0f));
	struct DepthPixel
	{
		float depth;
		uint32_t stencil;
	};
	std::vector<DepthPixel> depthPixels(width * 64, { sceneDepth, 4 });
	for (unsigned y = 0; y < 64; ++y)
		for (unsigned x = 0; x < width; ++x)
			if (NativeWaterAt(x, y, width, condition))
				depthPixels[y * width + x] = { NativeWaterDepth(condition), 6 };
	D3D11_SUBRESOURCE_DATA depthInitial{ depthPixels.data(), width * sizeof(DepthPixel), 0 };
	std::vector<uint32_t> packedDepth;
	if (d24) {
		packedDepth.reserve(depthPixels.size());
		for (const auto& pixel : depthPixels)
			packedDepth.push_back(static_cast<uint32_t>(std::round(pixel.depth * 16777215.0)) | (pixel.stencil << 24));
		depthInitial = { packedDepth.data(), width * sizeof(uint32_t), 0 };
	}
	Check(device->CreateTexture2D(&texture, &depthInitial, &depth));
	Check(device->CreateDepthStencilView(depth.Get(), nullptr, &depthView));
	texture.Format = DXGI_FORMAT_R32_FLOAT;
	texture.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	const std::vector<float> opaquePixels(width * 64, sceneDepth);
	D3D11_SUBRESOURCE_DATA opaqueInitial{ opaquePixels.data(), width * sizeof(float), 0 };
	ComPtr<ID3D11Texture2D> opaque;
	ComPtr<ID3D11ShaderResourceView> opaqueView;
	Check(device->CreateTexture2D(&texture, &opaqueInitial, &opaque));
	Check(device->CreateShaderResourceView(opaque.Get(), nullptr, &opaqueView));
	auto* opaqueInput = opaqueView.Get();
	context->PSSetShaderResources(1, 1, &opaqueInput);
	context->OMSetRenderTargets(3, rawViews.data(), depthView.Get());
	D3D11_DEPTH_STENCIL_DESC depthDesc{};
	depthDesc.DepthEnable = TRUE;
	depthDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
	depthDesc.DepthFunc = reversed ? D3D11_COMPARISON_GREATER_EQUAL : D3D11_COMPARISON_LESS_EQUAL;
	depthDesc.StencilEnable = TRUE;
	depthDesc.StencilReadMask = WaterHorizon::NativeWaterStencilMask;
	depthDesc.FrontFace = depthDesc.BackFace = { D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_COMPARISON_EQUAL };
	ComPtr<ID3D11DepthStencilState> depthState;
	Check(device->CreateDepthStencilState(&depthDesc, &depthState));
	context->OMSetDepthStencilState(depthState.Get(), 0);
	D3D11_RASTERIZER_DESC rasterDesc{};
	rasterDesc.FillMode = D3D11_FILL_SOLID;
	rasterDesc.CullMode = D3D11_CULL_NONE;
	rasterDesc.DepthClipEnable = TRUE;
	ComPtr<ID3D11RasterizerState> raster;
	Check(device->CreateRasterizerState(&rasterDesc, &raster));
	context->RSSetState(raster.Get());
	const D3D11_VIEWPORT viewport{ 0, 0, static_cast<float>(width) * scale, 64.0f * scale, 0, 1 };
	context->RSSetViewports(1, &viewport);
	context->DrawInstanced(3, stereo ? 2 : 1, 0, 0);
	if (hazeDegrees > 0) {
		const auto hazeVSCode = Compile(L"WaterHorizon.hlsl", "VSHADER", stereo, true);
		const auto hazePSCode = Compile(L"WaterHorizon.hlsl", "PSHADER", stereo, true);
		ComPtr<ID3D11VertexShader> hazeVS;
		ComPtr<ID3D11PixelShader> hazePS;
		Check(device->CreateVertexShader(hazeVSCode->GetBufferPointer(), hazeVSCode->GetBufferSize(), nullptr, &hazeVS));
		Check(device->CreatePixelShader(hazePSCode->GetBufferPointer(), hazePSCode->GetBufferSize(), nullptr, &hazePS));
		context->VSSetShader(hazeVS.Get(), nullptr, 0);
		context->PSSetShader(hazePS.Get(), nullptr, 0);
		depthDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
		depthDesc.StencilEnable = FALSE;
		ComPtr<ID3D11DepthStencilState> hazeDepth;
		Check(device->CreateDepthStencilState(&depthDesc, &hazeDepth));
		context->OMSetDepthStencilState(hazeDepth.Get(), 0);
		D3D11_BLEND_DESC blending{};
		auto& target = blending.RenderTarget[0];
		target.BlendEnable = TRUE;
		target.SrcBlend = D3D11_BLEND_SRC_ALPHA;
		target.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
		target.BlendOp = target.BlendOpAlpha = D3D11_BLEND_OP_ADD;
		target.SrcBlendAlpha = D3D11_BLEND_ONE;
		target.DestBlendAlpha = D3D11_BLEND_ZERO;
		target.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
		ComPtr<ID3D11BlendState> hazeBlend;
		Check(device->CreateBlendState(&blending, &hazeBlend));
		context->OMSetBlendState(hazeBlend.Get(), nullptr, UINT_MAX);
		context->OMSetRenderTargets(1, rawViews.data(), depthView.Get());
		ID3D11ShaderResourceView* empty[] = { nullptr, nullptr };
		context->PSSetShaderResources(0, 2, empty);
		context->DrawInstanced(WaterHorizon::HazeVertexCount, stereo ? 2 : 1, 0, 0);
	}
	context->OMSetRenderTargets(0, nullptr, nullptr);

	VerifyOutput(device.Get(), context.Get(), colours, depth.Get(), condition, sceneDepth);
	++passedRenderConditions;
}

template <class Flag>
struct TestFlags
{
	unsigned value = 0;
	template <class... Flags>
	bool any(Flags... flags) const
	{
		return ((value & static_cast<unsigned>(flags)) || ...);
	}
};

struct TestWorld
{
	enum class Flag
	{
		kSmallWorld = 1,
		kNoLODWater = 8,
		kNoSky = 32
	};
	enum class ParentUseFlag
	{
		kUseLODData = 2
	};
	TestFlags<Flag> flags;
	TestFlags<ParentUseFlag> parentUseFlags;
	const TestWorld* parentWorld = nullptr;
	bool lodWater = true;
	float lodWaterHeight = 0;
};

void VerifyVisibilityPolicy()
{
	using WaterHorizon::IntersectsView;
	Require(IntersectsView({ -1000, 1000, -1000, 1000 }, -100), "Open horizon rejected");
	Require(!IntersectsView({ 10, 100, 10, 100 }, -100), "Upward view accepted");
	Require(IntersectsView({ -1000, -101, -1000, -101 }, -100), "Uncovered water inside the far plane rejected");
	Require(!IntersectsView({ -1000, 1000, -1000, 1000 }, 0), "Underwater view accepted");
	Require(!IntersectsView({ NAN, 1000, -1000, 1000 }, -100), "Invalid projection admitted");
	Require(!WaterHorizon::IsValidHeight(INFINITY) && !WaterHorizon::IsValidHeight(50000), "Invalid water height accepted");

	TestWorld root;
	TestWorld child;
	child.parentWorld = &root;
	child.parentUseFlags.value = 2;
	Require(WaterHorizon::ResolveWorld(&child) == &root, "LOD parent did not resolve");
	for (const unsigned flag : { 1u, 8u, 32u }) {
		child.flags.value = flag;
		Require(!WaterHorizon::ResolveWorld(&child), "Excluded child world admitted");
		child.flags.value = 0;
		root.flags.value = flag;
		Require(!WaterHorizon::ResolveWorld(&child), "Excluded LOD parent admitted");
		root.flags.value = 0;
	}
	root.lodWater = false;
	Require(!WaterHorizon::ResolveWorld(&child), "World without LOD water admitted");
	root.lodWater = true;
	root.lodWaterHeight = NAN;
	Require(!WaterHorizon::ResolveWorld(&child), "Invalid parent water height admitted");
	root.lodWaterHeight = 0;
	root.parentWorld = &child;
	root.parentUseFlags.value = 2;
	Require(!WaterHorizon::ResolveWorld(&child), "Cyclic LOD inheritance admitted");
	child.parentUseFlags.value = 0;
	Require(WaterHorizon::ResolveWorld(&child) == &child, "Local LOD data ignored");
	Require(!WaterHorizon::ResolveWorld<TestWorld>(nullptr), "Missing world admitted");
	using WaterHorizon::IsValidViewport;
	Require(IsValidViewport(512, 256, 1024, 512), "Valid scaled viewport rejected");
	Require(!IsValidViewport(0, 256, 1024, 512) && !IsValidViewport(NAN, 256, 1024, 512) &&
				!IsValidViewport(512, INFINITY, 1024, 512) && !IsValidViewport(1025, 256, 1024, 512),
		"Invalid viewport admitted");
}

int main(int argc, char** argv)
{
	try {
		Require(argc == 2, "Expected the shader directory");
		std::filesystem::current_path(argv[1]);
		VerifyVisibilityPolicy();
		for (const bool stereo : { false, true })
			for (const bool reversed : { false, true })
				for (const float scale : { 1.0f, 0.5f })
					for (const bool atClearDepth : { false, true })
						for (const bool d24 : { false, true })
							Render(stereo, reversed, false, false, scale, false, Appearance::Default, 1, 0, true, atClearDepth, d24);
		for (const bool reversed : { false, true })
			Render(true, reversed, false, true, 0.5f, false, Appearance::Default, 1, 0, true, true);
		for (const bool stereo : { false, true })
			for (const bool reversed : { false, true })
				for (const bool occluded : { false, true })
					for (const float scale : { 1.0f, 0.5f })
						Render(stereo, reversed, occluded, false, scale);
		Render(true, false, false, true, 1);
		Render(true, true, false, true, 1);
		Render(true, false, false, false, 1, true);
		Render(true, true, false, false, 1, true);
		for (bool stereo : { false, true }) {
			for (const auto appearance : { Appearance::Dark, Appearance::Tint, Appearance::TintDisabled,
					 Appearance::AuthoredFresnel, Appearance::Environment, Appearance::ReflectionOff, Appearance::ReflectionHalf })
				Render(stereo, false, false, false, 1, false, appearance);
			Render(stereo, false, false, false, 1, false, Appearance::Default, true);
			Render(stereo, true, false, false, 1, false, Appearance::Default, true);
		}
		for (bool stereo : { false, true })
			for (bool reversed : { false, true })
				Render(stereo, reversed, false, false, 1, false, Appearance::Default, 2);
		for (bool stereo : { false, true })
			for (bool reversed : { false, true })
				for (float haze : { 0.25f, 2.0f, 5.0f }) {
					Render(stereo, reversed, false, false, 1, false, Appearance::Default, 0, haze);
					Render(stereo, reversed, true, false, 1, false, Appearance::Default, 0, haze);
					Render(stereo, reversed, false, false, 1, true, Appearance::Default, 0, haze);
				}
		for (bool reversed : { false, true })
			Render(true, reversed, false, true, 0.5f, false, Appearance::Default, 0, 5);
		for (bool reversed : { false, true })
			Render(true, reversed, false, true, 0.5f, false, Appearance::Default, 0, 5, false, false, false, 0);
		for (bool stereo : { false, true })
			for (const auto appearance : { Appearance::Dark, Appearance::Tint })
				Render(stereo, true, false, false, 1, false, appearance, 0, 5);
		std::cout << passedRenderConditions << " WARP horizon/haze conditions and visibility policy passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
