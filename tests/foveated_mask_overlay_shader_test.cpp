#include <DirectXMath.h>
using float2 = DirectX::XMFLOAT2;
#define NOMINMAX
#include "Features/Upscaling/FoveatedMaskCalibration.h"
#include "Features/Upscaling/Foveation/ExteriorBands.h"
#include "Features/Upscaling/Foveation/ExteriorPolicy.h"
#include "Features/Upscaling/FoveatedMaskVisualization.h"
#include "Utils/ShaderInclude.h"
#include "d3d11_shader_test.h"

#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <string_view>

namespace
{
	using D3D11ShaderTest::Check;
	using D3D11ShaderTest::ConstantBuffer;
	template <class T>
	using ComPtr = Microsoft::WRL::ComPtr<T>;
	using Pixel = std::array<float, 4>;
	using Pair = std::array<float, 2>;
	constexpr UINT kWidth = 512, kHeight = 384;
	constexpr Pixel kScene{ 0.2f, 0.4f, 0.6f, 0.7f };
	bool IsHatch(const Pixel& pixel, UINT x, UINT y)
	{
		const float width = std::max(6.0f, std::min(kWidth, kHeight) / 100.0f);
		const bool stripe = static_cast<unsigned>(std::floor((x + y) / width)) % 2 == 0;
		const Pixel tint = stripe ? Pixel{ .65f, .5f, .05f, 0 } : Pixel{ .08f, .06f, .02f, 0 };
		for (unsigned channel = 0; channel < 3; ++channel)
			if (std::abs(pixel[channel] - (kScene[channel] * .2f + tint[channel] * .8f)) > 2e-5f)
				return false;
		return std::abs(pixel[3] - kScene[3]) < 1e-5f;
	}

	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}

	struct ShaderIncludes : ID3DInclude
	{
		Util::CustomInclude package{ "package/Shaders" };
		Util::CustomInclude feature{ "features/Upscaling/Shaders" };
		HRESULT Open(D3D_INCLUDE_TYPE type, LPCSTR name, LPCVOID parent, LPCVOID* data, UINT* size) override
		{
			return std::string_view(name).starts_with("Upscaling/") ?
			           feature.Open(type, name, parent, data, size) :
			           package.Open(type, name, parent, data, size);
		}
		HRESULT Close(LPCVOID data) override { return package.Close(data); }
	};

	struct Fixture
	{
		ComPtr<ID3D11Device> device;
		ComPtr<ID3D11DeviceContext> context;
		ComPtr<ID3D11Texture2D> input, output, staging;
		ComPtr<ID3D11ShaderResourceView> srv;
		ComPtr<ID3D11UnorderedAccessView> uav;
		ComPtr<ID3D11SamplerState> sampler;

		Fixture()
		{
			Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
				device.GetAddressOf(), nullptr, context.GetAddressOf()));
			D3D11_TEXTURE2D_DESC desc{};
			desc.Width = kWidth;
			desc.Height = kHeight;
			desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
			desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
			desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			std::vector<Pixel> scene(kWidth * kHeight, Pixel{ 8, 0, 8, 0 });
			for (UINT y = 0; y < kHeight / 2; ++y)
				for (UINT x = 0; x < kWidth / 2; ++x)
					scene[y * kWidth + x] = kScene;
			D3D11_SUBRESOURCE_DATA data{ scene.data(), kWidth * sizeof(Pixel), 0 };
			Check(device->CreateTexture2D(&desc, &data, input.GetAddressOf()));
			Util::SetResourceName(input.Get(), "FovOverlayTest::Scene");
			Check(device->CreateShaderResourceView(input.Get(), nullptr, srv.GetAddressOf()));
			Util::SetResourceName(srv.Get(), "FovOverlayTest::Scene SRV");
			desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
			Check(device->CreateTexture2D(&desc, nullptr, output.GetAddressOf()));
			Util::SetResourceName(output.Get(), "FovOverlayTest::Output");
			Check(device->CreateUnorderedAccessView(output.Get(), nullptr, uav.GetAddressOf()));
			Util::SetResourceName(uav.Get(), "FovOverlayTest::Output UAV");
			desc.BindFlags = 0;
			desc.Usage = D3D11_USAGE_STAGING;
			desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			Check(device->CreateTexture2D(&desc, nullptr, staging.GetAddressOf()));
			Util::SetResourceName(staging.Get(), "FovOverlayTest::Readback");
			D3D11_SAMPLER_DESC sd{};
			sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
			sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
			sd.MaxLOD = D3D11_FLOAT32_MAX;
			Check(device->CreateSamplerState(&sd, sampler.GetAddressOf()));
			Util::SetResourceName(sampler.Get(), "FovOverlayTest::Sampler");
		}

		std::vector<Pixel> Draw(ID3D11ComputeShader* shader, ConstantBuffer& cb,
			ID3D11ShaderResourceView* first = nullptr, ID3D11ShaderResourceView* second = nullptr,
			UINT groupsX = kWidth / 8, UINT groupsY = kHeight / 8)
		{
			context->ClearState();
			cb.Bind(context.Get());
			context->CSSetShader(shader, nullptr, 0);
			ID3D11ShaderResourceView* sources[]{ first ? first : srv.Get(), second };
			ID3D11UnorderedAccessView* target = uav.Get();
			ID3D11SamplerState* sample = sampler.Get();
			context->CSSetShaderResources(0, 2, sources);
			context->CSSetUnorderedAccessViews(0, 1, &target, nullptr);
			context->CSSetSamplers(0, 1, &sample);
			context->Dispatch(groupsX, groupsY, 1);
			context->ClearState();
			context->CopyResource(staging.Get(), output.Get());
			D3D11_MAPPED_SUBRESOURCE mapped{};
			Check(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
			std::vector<Pixel> result(kWidth * kHeight);
			for (UINT y = 0; y < kHeight; ++y)
				std::memcpy(result.data() + y * kWidth, static_cast<const std::byte*>(mapped.pData) + y * mapped.RowPitch, kWidth * sizeof(Pixel));
			context->Unmap(staging.Get(), 0);
			return result;
		}
	};

	struct ComputeShader
	{
		ComPtr<ID3D11ComputeShader> shader;
		ComPtr<ID3D11ShaderReflection> reflection;

		ComputeShader(ID3D11Device* device, const wchar_t* path, bool vr, const char* resourceName)
		{
			ShaderIncludes includes;
			const D3D_SHADER_MACRO defines[]{ { "VR", "1" }, { nullptr, nullptr } };
			ComPtr<ID3DBlob> code, errors;
			const auto result = D3DCompileFromFile(path, vr ? defines : defines + 1, &includes, "main", "cs_5_0",
				D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3,
				0, code.GetAddressOf(), errors.GetAddressOf());
			if (errors)
				std::cerr << static_cast<const char*>(errors->GetBufferPointer());
			Check(result);
			Check(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, shader.GetAddressOf()));
			Util::SetResourceName(shader.Get(), "%s", resourceName);
			Check(D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(reflection.GetAddressOf())));
		}
	};

	void CheckExteriorBands(Fixture& f, bool vr)
	{
		ComputeShader shader(f.device.Get(), L"features/Upscaling/Shaders/Upscaling/FoveatedPeripheryCS.hlsl", vr,
			"FovExteriorTest::CS");
		ConstantBuffer cb(f.device.Get(), shader.reflection.Get(), "FoveatedPeripheryCB");
		Require(cb.bytes.size() == 304 && cb.Offset("ExteriorRects") == 192 && cb.Offset("ExteriorSupport") == 288,
			"Exterior CPU/HLSL layout mismatch");
		cb.SetVariable("OutputDim", Pair{ kWidth, kHeight });
		cb.SetVariable("InvOutputDim", Pair{ 1.0f / kWidth, 1.0f / kHeight });
		cb.SetVariable("InvSourceDim", Pair{ 1.0f / kWidth, 1.0f / kHeight });
		cb.SetVariable("SourceScale", Pair{ .5f, .5f });
		cb.SetVariable("Jitter", Pair{ .375f, -.25f });
		const Pixel sentinel{ -4, -3, -2, -.5f };
		for (const auto hole : { FoveatedRegionPlan::Rect{ 81, 43, 439, 313 },
				 FoveatedRegionPlan::Rect{ 0, 0, 401, 301 }, FoveatedRegionPlan::Rect{ 511, 383, 512, 384 } }) {
			const auto bands = FoveatedExterior::Bands::Build(kWidth, kHeight, hole);
			cb.SetVariable("ExteriorRects", bands.rectangles);
			cb.SetVariable("ExteriorGroupEnds", bands.groupEnds);
			for (const uint32_t padding : { FoveatedExterior::kOutputSupportPadding,
					 FoveatedExterior::kOutputSupportPadding + FoveatedExterior::kSharpeningInputPadding }) {
				const auto protectedOuter = FoveatedRegionPlan::ExpandRect(hole, 19u, kWidth, kHeight);
				const auto support = FoveatedRegionPlan::ExpandRect(protectedOuter,
					FoveatedExterior::RectangularSupportPadding(kWidth, kHeight, padding), kWidth, kHeight);
				cb.SetVariable("ExteriorSupport", std::array<uint32_t, 4>{ support.minX, support.minY, support.maxX, support.maxY });
				for (const bool discard : { false, true }) {
					cb.SetVariable("ExteriorDispatch", std::array<uint32_t, 4>{ bands.groupsPerRow, bands.GroupCount(), discard ? 1u : 0u, 0u });
					f.context->ClearUnorderedAccessViewFloat(f.uav.Get(), sentinel.data());
					const auto pixels = f.Draw(shader.shader.Get(), cb, nullptr, nullptr, bands.groupsPerRow, bands.rows);
					for (UINT y = 0; y < kHeight; ++y)
						for (UINT x = 0; x < kWidth; ++x) {
							const bool interior = x >= hole.minX && x < hole.maxX && y >= hole.minY && y < hole.maxY;
							const bool protectedPixel = x >= support.minX && x < support.maxX && y >= support.minY && y < support.maxY;
							const auto expected = interior ? sentinel : discard && !protectedPixel ? Pixel{} : kScene;
							for (unsigned c = 0; c < 4; ++c)
								Require(std::abs(pixels[y * kWidth + x][c] - expected[c]) < 1e-5f,
									"Batched exterior must preserve interior/guard pixels and define the full exterior");
						}
				}
			}
		}
	}

	void CheckProtectedSpatialComposite(Fixture& f, ComputeShader& fused, ConstantBuffer& constants,
		ID3D11ShaderResourceView* center, const std::vector<Pixel>& baseline, const FoveatedExterior::Mask& mask)
	{
		using namespace FoveatedExterior;
		for (uint32_t padding : { kOutputSupportPadding, kOutputSupportPadding + kSharpeningInputPadding }) {
			constants.SetVariable("ExteriorPolicy", Pixel{ float(padding) / kWidth, float(padding) / kHeight, 1, 0 });
			const auto result = f.Draw(fused.shader.Get(), constants, nullptr, center);
			unsigned protectedPixels = 0, guardPixels = 0, discardedPixels = 0;
			for (UINT y = 0; y < kHeight; ++y)
				for (UINT x = 0; x < kWidth; ++x) {
					const auto index = y * kWidth + x;
					const bool protectedPixel = !RectIsOutsideProtectedMask(x, y, x + 1u, y + 1u, kWidth, kHeight, mask, padding);
					const bool farOutside = RectIsOutsideProtectedMask(x, y, x + 1u, y + 1u, kWidth, kHeight, mask, padding + 1u);
					for (unsigned channel = 0; channel < 4; ++channel) {
						Require(std::isfinite(result[index][channel]), "Exterior discard left nonfinite output");
						if (protectedPixel)
							Require(std::abs(result[index][channel] - baseline[index][channel]) < 3e-5f,
								"Exterior discard changed visible colour, alpha or retained filtering support");
						if (farOutside)
							Require(result[index][channel] == 0.0f, "Disposable exterior must have defined transparent black output");
					}
					protectedPixels += protectedPixel;
					guardPixels += protectedPixel && RectIsOutsideProtectedMask(x, y, x + 1u, y + 1u, kWidth, kHeight, mask, 0u);
					discardedPixels += farOutside;
				}
			Require(protectedPixels && guardPixels && discardedPixels, "Exterior comparison must exercise visible, guard and disposable pixels");
		}
		constants.SetVariable("ExteriorPolicy", Pixel{});
	}

	void CheckPreparedSpatialComposite(Fixture& f, bool vr)
	{
		ComputeShader periphery(f.device.Get(), L"features/Upscaling/Shaders/Upscaling/FoveatedPeripheryCS.hlsl", vr,
			"FovCompositeTest::Periphery CS");
		ComputeShader blend(f.device.Get(), L"features/Upscaling/Shaders/Upscaling/FoveatedCenterBlendCS.hlsl", vr,
			"FovCompositeTest::Blend CS");
		ComputeShader fused(f.device.Get(), L"features/Upscaling/Shaders/Upscaling/FoveatedSpatialCompositeCS.hlsl", vr,
			"FovCompositeTest::Fused CS");
		ConstantBuffer peripheryCB(f.device.Get(), periphery.reflection.Get(), "FoveatedPeripheryCB");
		ConstantBuffer blendCB(f.device.Get(), blend.reflection.Get(), "FoveatedCenterBlendCB");
		ConstantBuffer fusedCB(f.device.Get(), fused.reflection.Get(), "FoveatedSpatialCompositeCB");
		constexpr UINT centerWidth = 301, centerHeight = 227;
		std::vector<Pixel> centerPixels(centerWidth * centerHeight);
		for (UINT y = 0; y < centerHeight; ++y)
			for (UINT x = 0; x < centerWidth; ++x)
				centerPixels[y * centerWidth + x] = { x * .01f - .2f, y * .012f, .6f, .15f + float(x % 13) * .05f };
		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = centerWidth;
		desc.Height = centerHeight;
		desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
		desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		D3D11_SUBRESOURCE_DATA data{ centerPixels.data(), centerWidth * sizeof(Pixel), 0 };
		ComPtr<ID3D11Texture2D> center;
		ComPtr<ID3D11ShaderResourceView> centerSRV;
		Check(f.device->CreateTexture2D(&desc, &data, center.GetAddressOf()));
		Util::SetResourceName(center.Get(), "FovCompositeTest::PreparedCenter");
		Check(f.device->CreateShaderResourceView(center.Get(), nullptr, centerSRV.GetAddressOf()));
		Util::SetResourceName(centerSRV.Get(), "FovCompositeTest::PreparedCenter SRV");
		const Pair outputDim{ float(kWidth), float(kHeight) }, invOutput{ 1.f / kWidth, 1.f / kHeight };
		const Pair centerDim{ float(centerWidth), float(centerHeight) }, invCenter{ 1.f / centerWidth, 1.f / centerHeight };
		peripheryCB.SetVariable("OutputDim", outputDim);
		peripheryCB.SetVariable("InvOutputDim", invOutput);
		peripheryCB.SetVariable("InvSourceDim", invOutput);
		peripheryCB.SetVariable("DispatchDim", outputDim);
		blendCB.SetVariable("InvOutputDim", invOutput);
		blendCB.SetVariable("InvSourceDim", invCenter);
		blendCB.SetVariable("DispatchDim", centerDim);
		fusedCB.SetVariable("OutputDim", outputDim);
		fusedCB.SetVariable("InvOutputDim", invOutput);
		fusedCB.SetVariable("InvPeripherySourceDim", invOutput);
		fusedCB.SetVariable("CenterRectDim", centerDim);
		fusedCB.SetVariable("InvCenterSourceDim", invCenter);
		for (UINT eye = 0; eye < 2; ++eye) {
			std::vector<Pixel> scene(kWidth * kHeight, Pixel{ 100, -100, 100, -100 });
			for (UINT y = kHeight / 8; y < kHeight * 7 / 8; ++y)
				for (UINT x = eye * kWidth / 2; x < (eye + 1) * kWidth / 2; ++x)
					scene[y * kWidth + x] = { float(x % 19) * .03f, y * .002f, .25f, .8f };
			f.context->UpdateSubresource(f.input.Get(), 0, nullptr, scene.data(), kWidth * sizeof(Pixel), 0);
			const Pair sourceScale{ .5f, .75f }, sourceOffset{ eye * .5f, .125f };
			const Pair jitter{ eye ? -.375f : .375f, -.25f };
			const Pair centerOffset{ eye ? .04f : -.04f, .015f };
			const Pair rectOffset{ eye ? 126.f : 85.f, 79.f };
			peripheryCB.SetVariable("SourceScale", sourceScale);
			peripheryCB.SetVariable("SourceOffset", sourceOffset);
			peripheryCB.SetVariable("Jitter", jitter);
			blendCB.SetVariable("CenterOffset", centerOffset);
			blendCB.SetVariable("OutputOffset", rectOffset);
			fusedCB.SetVariable("PeripherySourceScale", sourceScale);
			fusedCB.SetVariable("PeripherySourceOffset", sourceOffset);
			fusedCB.SetVariable("Jitter", jitter);
			fusedCB.SetVariable("CenterOffset", centerOffset);
			fusedCB.SetVariable("CenterRectOffset", rectOffset);
			for (float feather : { 0.f, .05f })
				for (float falloff : { .5f, 1.f, 2.f }) {
					blendCB.SetVariable("CenterScale", .3f);
					blendCB.SetVariable("CenterHorizontalScale", 1.1f);
					blendCB.SetVariable("CenterFeather", feather);
					blendCB.SetVariable("BlendFalloff", falloff);
					fusedCB.SetVariable("Tuning", Pixel{ .3f, feather, 1.1f, falloff });
					const auto underlay = f.Draw(periphery.shader.Get(), peripheryCB);
					const auto separate = f.Draw(blend.shader.Get(), blendCB, centerSRV.Get());
					const auto combined = f.Draw(fused.shader.Get(), fusedCB, nullptr, centerSRV.Get());
					unsigned centerWrites = 0, peripheryWrites = 0;
					for (std::size_t i = 0; i < separate.size(); ++i) {
						for (unsigned channel = 0; channel < 4; ++channel)
							Require(std::isfinite(combined[i][channel]) &&
										std::abs(combined[i][channel] - separate[i][channel]) < 3e-5f,
								"Prepared fusion changed colour, alpha, source bounds, jitter or feathering");
						centerWrites += combined[i] != underlay[i];
						peripheryWrites += combined[i] == underlay[i];
					}
					Require(centerWrites && peripheryWrites, "Composite comparison did not exercise both sources");
					CheckProtectedSpatialComposite(f, fused, fusedCB, centerSRV.Get(), combined,
						{ .3f, feather, 1.1f, { centerOffset[0], centerOffset[1] } });
				}
		}
	}

	void CheckClippedExteriorSupport(Fixture& f, bool vr)
	{
		ComputeShader fused(f.device.Get(), L"features/Upscaling/Shaders/Upscaling/FoveatedSpatialCompositeCS.hlsl", vr,
			"FovExteriorTest::Fused CS");
		ConstantBuffer constants(f.device.Get(), fused.reflection.Get(), "FoveatedSpatialCompositeCB");
		std::vector<Pixel> scene(kWidth * kHeight, kScene);
		f.context->UpdateSubresource(f.input.Get(), 0, nullptr, scene.data(), kWidth * sizeof(Pixel), 0);
		const Pair dimensions{ float(kWidth), float(kHeight) }, inverse{ 1.f / kWidth, 1.f / kHeight };
		constants.SetVariable("OutputDim", dimensions);
		constants.SetVariable("InvOutputDim", inverse);
		constants.SetVariable("InvPeripherySourceDim", inverse);
		constants.SetVariable("PeripherySourceScale", Pair{ 1, 1 });
		constants.SetVariable("CenterRectDim", dimensions);
		constants.SetVariable("InvCenterSourceDim", inverse);
		for (const auto& mask : {
				 FoveatedExterior::Mask{ .6f, 0.f, 1.2f, { -.3f, .3f } },
				 FoveatedExterior::Mask{ .98f, 0.f, 2.f, { .3f, -.3f } },
				 FoveatedExterior::Mask{ .25f, .05f, 1.5f, { .14f, -.12f } } }) {
			constants.SetVariable("Tuning", Pixel{ mask.scale, mask.feather, mask.horizontalScale, 1 });
			constants.SetVariable("CenterOffset", Pair{ mask.offset.x, mask.offset.y });
			const auto baseline = f.Draw(fused.shader.Get(), constants, nullptr, f.srv.Get());
			CheckProtectedSpatialComposite(f, fused, constants, f.srv.Get(), baseline, mask);
		}
	}

	void CheckCalibratedBlend(Fixture& f, bool vr)
	{
		using namespace FoveatedMaskCalibration;
		ComputeShader program(f.device.Get(), L"features/Upscaling/Shaders/Upscaling/FoveatedCenterBlendCS.hlsl", vr,
			"FovCalibrationTest::Blend CS");
		ConstantBuffer cb(f.device.Get(), program.reflection.Get(), "FoveatedCenterBlendCB");
		cb.SetVariable("InvOutputDim", Pair{ 1.0f / kWidth, 1.0f / kHeight });
		cb.SetVariable("InvSourceDim", Pair{ 1.0f / kWidth, 1.0f / kHeight });
		cb.SetVariable("DispatchDim", Pair{ kWidth, kHeight });
		std::vector<Pixel> scene(kWidth * kHeight, kScene);
		f.context->UpdateSubresource(f.input.Get(), 0, nullptr, scene.data(), kWidth * sizeof(Pixel), 0);
		for (const Projection projection : { Projection{ 1, 0, 0, 0, 1, 0, 0, 0, 1 },
				 Projection{ .93, .04, .12, -.02, 1.03, .015, .08, .01, 1 } }) {
			for (const float percent : { 70.0f, 85.0f, 100.0f }) {
				for (const float feather : { 0.0f, 0.0001f, 0.05f, 0.1f }) {
					const Reference reference{ .version = FoveatedMaskCalibration::kReferenceVersion,
						.outer = { .scale = 0.6f, .horizontalScale = 1.2f, .centers = { .4f, .48f, .6f, .52f } },
						.leftToRight = projection,
						.feather = feather };
					const auto solution = Solve(reference, percent);
					const auto targets = BuildTargets(reference, percent);
					Require(solution && targets && !solution->fullImage, "Calibration regression must exercise a bounded fit, not full-image fallback");
					const auto& g = solution->geometry;
					cb.SetVariable("CenterScale", g.scale);
					cb.SetVariable("CenterFeather", feather);
					cb.SetVariable("CenterHorizontalScale", g.horizontalScale);
					cb.SetVariable("FullImage", solution->fullImage ? 1u : 0u);
					for (unsigned eye = 0; eye < 2; ++eye) {
						cb.SetVariable("CenterOffset", Pair{ g.centers[eye * 2] - .5f, g.centers[eye * 2 + 1] - .5f });
						const auto& target = (*targets)[eye];
						std::vector<size_t> required;
						for (UINT y = 0; y < kHeight; ++y) {
							for (UINT x = 0; x < kWidth; ++x) {
								const Point p{ (x + .5) / kWidth, (y + .5) / kHeight };
								bool inside = true;
								for (size_t i = 0; i < target.size(); ++i) {
									const auto a = target[i], b = target[(i + 1) % target.size()];
									inside &= (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x) >= 0;
								}
								if (inside)
									required.push_back(y * kWidth + x);
							}
						}
						Require(required.size() > kWidth * kHeight / 10, "Calibration fixture must sample the filled centre and outer contours");
						for (float falloff : { .5f, 1.0f, 2.0f }) {
							cb.SetVariable("BlendFalloff", falloff);
							for (const Pixel background : { Pixel{ .9f, .1f, .8f, .2f }, Pixel{ .0f, .9f, .1f, .9f } }) {
								f.context->ClearUnorderedAccessViewFloat(f.uav.Get(), background.data());
								const auto pixels = f.Draw(program.shader.Get(), cb);
								for (const auto index : required)
									for (unsigned channel = 0; channel < 4; ++channel)
										Require(std::abs(pixels[index][channel] - kScene[channel]) < 1e-5f,
											"Calibrated coverage must not flicker when untreated background changes under the production blend");
							}
						}
					}
				}
			}
		}
	}

	void CheckPreview(Fixture& f, bool vr)
	{
		ComputeShader program(f.device.Get(), L"features/Upscaling/Shaders/Upscaling/FoveatedPeripheryCS.hlsl", vr,
			"FovOverlayTest::CS");
		ConstantBuffer cb(f.device.Get(), program.reflection.Get(), "FoveatedPeripheryCB");
		Require(cb.bytes.size() == 304 && cb.Offset("Preview") == 96 && cb.Offset("PreviewClipToOtherEye") == 112 && cb.Offset("PreviewArea") == 176,
			"CPU/HLSL preview constant buffer layout mismatch");
		cb.SetVariable("OutputDim", Pair{ kWidth, kHeight });
		cb.SetVariable("InvOutputDim", Pair{ 1.0f / kWidth, 1.0f / kHeight });
		cb.SetVariable("InvSourceDim", Pair{ 1.0f / kWidth, 1.0f / kHeight });
		cb.SetVariable("SourceScale", Pair{ 0.5f, 0.5f });
		cb.SetVariable("DispatchDim", Pair{ kWidth, kHeight });
		const std::array<float, 16> identity{ 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
		bool showBinocularGaps = false;
		const auto setProjection = [&](const std::array<float, 16>& values) {
			DirectX::XMFLOAT4X4 matrix;
			std::memcpy(&matrix, values.data(), sizeof(matrix));
			cb.SetVariable("PreviewClipToOtherEye", values);
			cb.SetVariable("PreviewArea", Pixel{ 0, FoveatedMaskCalibration::Inverse(FoveatedMaskCalibration::FromClipProjection(matrix)).has_value() ? 1.0f : 0.0f, showBinocularGaps ? 1.0f : 0.0f, 0 });
		};
		setProjection(identity);
		cb.SetVariable("Tuning0", Pixel{ 0.5f, 0.05f, 1, 0.8f });
		for (const auto& p : f.Draw(program.shader.Get(), cb))
			for (size_t c = 0; c < p.size(); ++c)
				Require(std::abs(p[c] - kScene[c]) < 1e-5f, "Ordinary sampling must remain unchanged and avoid unused allocation pixels");

		unsigned seenOwnTint = 0, seenTaa = 0, seenInk = 0, seenOutline = 0;
		for (const auto geometry : { Pixel{ 0.25f, 0.0f, 1, 0.8f }, Pixel{ 0.55f, 0.05f, 1.5f, 0.9f },
				 Pixel{ 0.9f, 0.1f, 2, 1 }, Pixel{ 0.998f, 0.1f, 1, 1 }, Pixel{ 0.999f, 0.05f, 1, 1 }, Pixel{ 1, 0.1f, 2, 1 } }) {
			for (bool taa : { false, true }) {
				for (unsigned eye = 0; eye < 2; ++eye) {
					const float ox = eye ? 0.15f : -0.15f, oy = 0.12f;
					const auto coverage = FoveatedMaskVisualization::MeasureCoverage(geometry[0], geometry[1], geometry[2], ox, oy, taa, geometry[3]);
					Require(coverage.savedPercent >= 0 && coverage.savedPercent <= 100 && std::abs(coverage.totalPercent + coverage.savedPercent - 100) < 1e-4f,
						"Coverage must be clipped and counted once");
					const bool full = !FoveatedCommon::IsActiveCoverage(geometry[0]);
					if (full)
						Require(coverage.savedPercent == 0, "Full CSX FOV must save zero area");
					cb.SetVariable("Tuning0", geometry);
					cb.SetVariable("CenterAndMask", Pixel{ ox, oy, 1, taa ? 1.0f : 0.0f });
					cb.SetVariable("Preview", Pixel{ ox, oy, float(eye), full ? 1.0f : 0.0f });
					cb.SetVariable("PreviewArea", Pixel{ coverage.savedPercent, 1, 0, 0 });
					const auto pixels = f.Draw(program.shader.Get(), cb);
					unsigned uncovered = 0;
					for (UINT y = 0; y < kHeight; ++y) {
						for (UINT x = 0; x < kWidth; ++x) {
							const auto& p = pixels[y * kWidth + x];
							const float u = (x + 0.5f) / kWidth, v = (y + 0.5f) / kHeight;
							const float support = 1 + 2 * (geometry[1] <= 0 ? 0.0f : std::max(geometry[1], 1e-4f)) / geometry[0];
							const bool center = full || FoveatedCommon::MaskDistanceUV(u, v, geometry[0], geometry[2], ox, oy) <= support;
							const float outer = std::min(1.0f, std::max(geometry[3], geometry[0] + 2 * (geometry[1] <= 0 ? 0.0f : std::max(geometry[1], 1e-4f))));
							const bool inTaa = taa && FoveatedCommon::MaskDistanceUV(u, v, outer, geometry[2], ox, oy) <= 1;
							if (!center && !inTaa) {
								Require(IsHatch(p, x, y), "Every gap must retain static 80-percent hatching and scene context, without readout occlusion");
								++uncovered;
								continue;
							}
							Require(std::abs(p[3] - kScene[3]) < 1e-5f, "Covered preview must preserve scene alpha");
							if (std::abs(u - (full ? 0.5f : 0.5f + ox)) < 0.065f && std::abs(v - (full ? 0.5f : 0.5f + oy)) < 0.04f) {
								seenInk += p[0] > .8f && p[1] > .8f && p[2] > .8f;
								continue;
							}
							if ((std::abs(p[0] - .015f) < 1e-5f && std::abs(p[1] - .015f) < 1e-5f && std::abs(p[2] - .015f) < 1e-5f) ||
								(std::abs(p[0] - (eye ? .1f : 1.0f)) < 1e-5f && std::abs(p[1] - (eye ? 1.0f : .1f)) < 1e-5f && std::abs(p[2] - (eye ? .1f : 1.0f)) < 1e-5f)) {
								Require(!full, "Full coverage must not draw an internal mask edge");
								++seenOutline;
								continue;
							}
							const Pixel tint = !center ? Pixel{ .04f, .04f, .04f, 0 } : eye ? Pixel{ .1f, 1, .1f, 0 } :
							                                                                  Pixel{ 1, .1f, 1, 0 };
							for (unsigned c = 0; c < 3; ++c)
								Require(std::abs(p[c] - (kScene[c] * .82f + tint[c] * .18f)) < 2e-5f, "Preview must keep scene detail under the correct zone tint");
							seenTaa += !center;
							seenOwnTint += center;
						}
					}
					Require(std::abs(100.0f * uncovered / (kWidth * kHeight) - coverage.savedPercent) < .12f,
						"Reported area must match rendered masks including feather overflow and clipping");
				}
			}
		}
		Require(seenOwnTint && seenTaa && seenInk && seenOutline, "Fixtures must exercise own-eye tints, TAA and readable lettering");

		// Own-eye fitting must follow X/Y independently of the other eye's position.
		for (unsigned eye = 0; eye < 2; ++eye) {
			for (bool taa : { false, true }) {
				for (const auto offset : { Pixel{ -.18f, -.12f }, Pixel{ .16f, .14f }, Pixel{ -.18f, .14f }, Pixel{ .16f, -.12f } }) {
					const float ox = offset[0], oy = offset[1];
					cb.SetVariable("Tuning0", Pixel{ .4f, .05f, 1.25f, .7f });
					cb.SetVariable("CenterAndMask", Pixel{ ox, oy, 1, taa ? 1.0f : 0.0f });
					cb.SetVariable("Preview", Pixel{ -ox, -oy, float(eye), 0 });
					setProjection(identity);
					const auto pixels = f.Draw(program.shader.Get(), cb);
					unsigned outlines = 0;
					for (UINT y = 0; y < kHeight; ++y) {
						for (UINT x = 0; x < kWidth; ++x) {
							const float u = (x + .5f) / kWidth, v = (y + .5f) / kHeight;
							const float distance = FoveatedCommon::MaskDistanceUV(u, v, .4f, 1.25f, ox, oy);
							const float supportScale = taa ? .7f : .5f;
							const bool covered = distance * .4f <= supportScale;
							const auto& p = pixels[y * kWidth + x];
							Require(IsHatch(p, x, y) == !covered, "Manual X/Y fitting must stripe only this eye's missing coverage");
							const Pixel tint = eye ? Pixel{ .1f, 1, .1f } : Pixel{ 1, .1f, 1 };
							if (std::abs(p[0] - tint[0]) < 1e-5f && std::abs(p[1] - tint[1]) < 1e-5f) {
								const float edgePixels = (supportScale - distance * .4f) * .5f * kHeight;
								Require(covered && edgePixels <= 2.01f, "Own outline must track the striped boundary after X/Y edits");
								++outlines;
							}
						}
					}
					Require(outlines > 0, "Offset fixtures must expose the own-eye outline");
				}
			}
		}

		// A centre hole must remain visible in each own-eye view until calibration fills it.
		const FoveatedMaskCalibration::Reference separated{
			.version = FoveatedMaskCalibration::kReferenceVersion,
			.outer = { .scale = .27f, .centers = { .23f, .5f, .77f, .5f } },
			.leftToRight = { 1, 0, 0, 0, 1, 0, 0, 0, 1 },
			.centerScale = .25f,
			.feather = .01f
		};
		const auto fitted = FoveatedMaskCalibration::Solve(separated, 100);
		Require(fitted.has_value(), "Separated own-eye masks must have a calibrated fit");
		for (unsigned eye = 0; eye < 2; ++eye) {
			cb.SetVariable("Tuning0", Pixel{ .25f, .01f, 1, 1 });
			cb.SetVariable("CenterAndMask", Pixel{ separated.outer.centers[eye * 2] - .5f, 0, 1, 0 });
			cb.SetVariable("Preview", Pixel{ separated.outer.centers[(1 - eye) * 2] - .5f, 0, float(eye), 0 });
			setProjection(identity);
			const auto manual = f.Draw(program.shader.Get(), cb);
			for (UINT x : { kWidth * 2 / 5, kWidth / 2, kWidth * 3 / 5 })
				Require(IsHatch(manual[(kHeight / 2) * kWidth + x], x, kHeight / 2),
					"Own-eye stripes must clearly expose a centre gap without enabling binocular diagnostics");
			const auto& geometry = fitted->geometry;
			cb.SetVariable("Tuning0", Pixel{ geometry.scale, separated.feather, geometry.horizontalScale, 1 });
			cb.SetVariable("CenterAndMask", Pixel{ geometry.centers[eye * 2] - .5f, geometry.centers[eye * 2 + 1] - .5f, 1, 0 });
			cb.SetVariable("Preview", Pixel{ geometry.centers[(1 - eye) * 2] - .5f, geometry.centers[(1 - eye) * 2 + 1] - .5f, float(eye), fitted->fullImage ? 1.0f : 0.0f });
			const auto calibrated = f.Draw(program.shader.Get(), cb);
			for (UINT x : { kWidth * 2 / 5, kWidth / 2, kWidth * 3 / 5 }) {
				Require(FoveatedCommon::MaskDistanceUV((x + .5f) / kWidth, (.5f * kHeight + .5f) / kHeight,
							geometry.scale, geometry.horizontalScale, geometry.centers[eye * 2] - .5f, geometry.centers[eye * 2 + 1] - .5f) <= 1,
					"Calibrated centre coverage must be full strength before feathering");
				Require(!IsHatch(calibrated[(kHeight / 2) * kWidth + x], x, kHeight / 2),
					"Calibration must remove the striped centre hole in both own-eye views");
			}
		}

		// Feather support can be visible in setup without certifying binocular reconstruction.
		for (bool ownFeather : { false, true }) {
			cb.SetVariable("Tuning0", Pixel{ .4f, .05f, 1, 1 });
			cb.SetVariable("CenterAndMask", Pixel{ ownFeather ? -.2f : 0, 0, 1, 0 });
			cb.SetVariable("Preview", Pixel{ ownFeather ? 0 : -.2f, 0, 0, 0 });
			showBinocularGaps = false;
			setProjection(identity);
			const auto setup = f.Draw(program.shader.Get(), cb);
			const UINT x = kWidth / 2 + kWidth / 32;
			Require(!IsHatch(setup[(kHeight / 2) * kWidth + x], x, kHeight / 2),
				"Own-eye setup must retain its support boundary inside the feather");
			showBinocularGaps = true;
			setProjection(identity);
			const auto diagnostic = f.Draw(program.shader.Get(), cb);
			Require(IsHatch(diagnostic[(kHeight / 2) * kWidth + x], x, kHeight / 2),
				"Either eye relying only on feather must be striped by full-strength diagnostics");
		}

		// Binocular diagnostics expose gaps in either eye without hiding the own-eye outline.
		showBinocularGaps = true;
		setProjection(identity);
		for (unsigned eye = 0; eye < 2; ++eye) {
			for (bool taa : { false, true }) {
				cb.SetVariable("Tuning0", Pixel{ .3f, .05f, 1, .65f });
				cb.SetVariable("CenterAndMask", Pixel{ -.2f, 0, 1, taa ? 1.0f : 0.0f });
				cb.SetVariable("Preview", Pixel{ .2f, 0, float(eye), 0 });
				const auto pixels = f.Draw(program.shader.Get(), cb);
				Require(IsHatch(pixels[(kHeight / 2) * kWidth + kWidth / 4], kWidth / 4, kHeight / 2),
					"Binocular checking must hatch peer gaps in FOV-only and FOV + TAA");
				if (!taa) {
					const auto& edge = pixels[(kHeight / 2) * kWidth + static_cast<UINT>(kWidth * .1f + 1)];
					Require(std::abs(edge[0] - (eye ? .1f : 1.0f)) < 1e-5f &&
								std::abs(edge[1] - (eye ? 1.0f : .1f)) < 1e-5f,
						"The own-eye outline must remain visible across a binocular gap warning");
				}
			}
			auto monocular = identity;
			monocular[3] = 4;
			setProjection(monocular);
			const auto pixels = f.Draw(program.shader.Get(), cb);
			const auto& p = pixels[(kHeight / 2) * kWidth + kWidth / 4 - 16];
			const Pixel tint = eye ? Pixel{ .1f, 1, .1f, 0 } : Pixel{ 1, .1f, 1, 0 };
			for (unsigned c = 0; c < 3; ++c)
				Require(std::abs(p[c] - (kScene[c] * .82f + tint[c] * .18f)) < 2e-5f,
					"Monocular edges must retain own-eye tint and coverage");
			setProjection(identity);
		}
		cb.SetVariable("Tuning0", Pixel{ .5f, .05f, 1, .8f });
		cb.SetVariable("CenterAndMask", Pixel{ 0, 0, 1, 0 });
		cb.SetVariable("Preview", Pixel{ 0, 0, 0, 0 });
		auto asymmetric = identity;
		asymmetric[0] = 1.2f;
		asymmetric[3] = 0.6f;
		asymmetric[12] = 0.2f;
		setProjection(asymmetric);
		const auto shifted = f.Draw(program.shader.Get(), cb);
		for (UINT x : { 180u, 350u }) {
			const float clipX = (x + .5f) / kWidth * 2 - 1;
			const float peerU = (1.2f * clipX + .6f) / (1 + .2f * clipX) * .5f + .5f;
			const bool peerCovered = FoveatedCommon::MaskDistanceUV(peerU, .5f, .5f, 1, 0, 0) <= 1.2f;
			Require(IsHatch(shifted[(kHeight / 2) * kWidth + x], x, kHeight / 2) == !peerCovered,
				"Shared-view coverage must use homogeneous peer projection, not equal eye UVs");
		}
		auto singular = identity;
		singular[0] = singular[5] = 0;
		setProjection(singular);
		const auto collapsed = f.Draw(program.shader.Get(), cb);
		Require(IsHatch(collapsed[(kHeight / 2) * kWidth + kWidth / 2], kWidth / 2, kHeight / 2),
			"A finite singular projection must not certify shared coverage");
		setProjection(std::array<float, 16>{});
		const auto unknown = f.Draw(program.shader.Get(), cb);
		for (UINT y = 0; y < kHeight; ++y)
			for (UINT x = 0; x < kWidth; ++x)
				Require(IsHatch(unknown[y * kWidth + x], x, y), "An uninitialized projection must not certify coverage");
		for (float peerW : { -1.0f, 0.0f, std::numeric_limits<float>::quiet_NaN() }) {
			auto invalid = identity;
			invalid[15] = peerW;
			setProjection(invalid);
			const auto pixels = f.Draw(program.shader.Get(), cb);
			const auto& p = pixels[(kHeight / 2) * kWidth + kWidth / 2 + 60];
			if (!std::isfinite(peerW) || peerW == 0.0f) {
				Require(IsHatch(p, kWidth / 2 + 60, kHeight / 2), "Unknown stereo mapping must not falsely certify shared coverage");
				continue;
			}
			Require(std::abs(p[0] - .344f) < 1e-5f && std::abs(p[1] - .346f) < 1e-5f && IsHatch(pixels.front(), 0, 0),
				"Invalid peer projection must disable overlap without changing this eye's coverage");
		}
		showBinocularGaps = false;
		for (const auto projection : { singular, std::array<float, 16>{} }) {
			setProjection(projection);
			const auto pixels = f.Draw(program.shader.Get(), cb);
			Require(!IsHatch(pixels[(kHeight / 2) * kWidth + kWidth / 2 + 60], kWidth / 2 + 60, kHeight / 2) && IsHatch(pixels.front(), 0, 0),
				"Own-eye setup must work without a valid stereo projection");
			const auto& edge = pixels[(kHeight / 2) * kWidth + static_cast<UINT>(kWidth * .2f + 1)];
			Require(std::abs(edge[0] - 1) < 1e-5f && std::abs(edge[1] - .1f) < 1e-5f,
				"Own-eye outline must remain usable without a valid stereo projection");
		}
	}
}

int main()
{
	try {
		Fixture fixture;
		CheckExteriorBands(fixture, false);
		CheckExteriorBands(fixture, true);
		CheckPreview(fixture, false);
		CheckPreview(fixture, true);
		CheckCalibratedBlend(fixture, false);
		CheckCalibratedBlend(fixture, true);
		CheckPreparedSpatialComposite(fixture, false);
		CheckPreparedSpatialComposite(fixture, true);
		CheckClippedExteriorSupport(fixture, false);
		CheckClippedExteriorSupport(fixture, true);
		std::cout << "PASS: production VR/flat overlay, tints, independent X/Y boundaries, binocular gaps, readout, feather area, full coverage, source bounds, calibrated blend stability and protected exterior sampling\n";
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
