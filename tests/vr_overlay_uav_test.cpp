#define NOMINMAX
#include "Features/VR/MenuOverlayGeometry.h"
#include "Features/VR/MenuOverlayShader.h"
#include "Features/VR/OverlayComputeShader.h"
#include "Features/VR/WandBeamShader.h"
#include "d3d11_shader_test.h"
#include "vr_menu_indicator_shader_under_test.h"
#include <DirectXPackedVector.h>
#include <array>
#include <cmath>
#include <d3d11sdklayers.h>
#include <iostream>

namespace
{
	using D3D11ShaderTest::Check;
	using Pixel = std::array<float, 4>;
	constexpr Pixel Scene{ .2f, .4f, .6f, .8f }, Overlay{ .8f, .2f, .4f, .5f };
	constexpr UINT Extent = 16;

	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}

	Pixel ReadPixel(const D3D11_MAPPED_SUBRESOURCE& mapped, DXGI_FORMAT format, UINT x, UINT y)
	{
		const auto* row = static_cast<const std::byte*>(mapped.pData) + y * mapped.RowPitch;
		Pixel result{};
		for (unsigned c = 0; c < 4; ++c) {
			switch (format) {
			case DXGI_FORMAT_R8G8B8A8_UNORM:
				result[c] = reinterpret_cast<const uint8_t*>(row)[x * 4 + c] / 255.f;
				break;
			case DXGI_FORMAT_R10G10B10A2_UNORM:
				result[c] = float((reinterpret_cast<const uint32_t*>(row)[x] >> (c * 10)) & (c == 3 ? 3 : 1023)) / (c == 3 ? 3.f : 1023.f);
				break;
			case DXGI_FORMAT_R16G16B16A16_UNORM:
				result[c] = reinterpret_cast<const uint16_t*>(row)[x * 4 + c] / 65535.f;
				break;
			case DXGI_FORMAT_R16G16B16A16_FLOAT:
				result[c] = DirectX::PackedVector::XMConvertHalfToFloat(reinterpret_cast<const uint16_t*>(row)[x * 4 + c]);
				break;
			default:
				result[c] = reinterpret_cast<const float*>(row)[x * 4 + c];
			}
		}
		return result;
	}

	void CheckMessages(ID3D11InfoQueue* messages)
	{
		bool clean = true;
		for (UINT64 i = 0; i < messages->GetNumStoredMessages(); ++i) {
			SIZE_T size = 0;
			Check(messages->GetMessage(i, nullptr, &size));
			std::vector<std::byte> bytes(size);
			auto* message = reinterpret_cast<D3D11_MESSAGE*>(bytes.data());
			Check(messages->GetMessage(i, message, &size));
			if (message->Severity <= D3D11_MESSAGE_SEVERITY_WARNING) {
				std::cerr << message->pDescription << '\n';
				clean = false;
			}
		}
		Require(clean, "D3D11 debug layer must remain warning/error free");
		messages->ClearStoredMessages();
	}

	void CheckRejectedViews(ID3D11Device* device, const VROverlayCompute::Shader& shader)
	{
		for (bool array : { false, true }) {
			D3D11_TEXTURE2D_DESC desc{};
			desc.Width = desc.Height = desc.MipLevels = desc.SampleDesc.Count = 1;
			desc.ArraySize = array ? 2 : 1;
			desc.Format = array ? DXGI_FORMAT_R32G32B32A32_FLOAT : DXGI_FORMAT_R32_UINT;
			desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
			winrt::com_ptr<ID3D11Texture2D> texture;
			Check(device->CreateTexture2D(&desc, nullptr, texture.put()));
			Util::SetResourceName(texture.get(), "OverlayUAVTest::Rejected");
			winrt::com_ptr<ID3D11UnorderedAccessView> view;
			Check(device->CreateUnorderedAccessView(texture.get(), nullptr, view.put()));
			Util::SetResourceName(view.get(), "OverlayUAVTest::Rejected UAV");
			Require(!shader.Get(view.get()), "integer and array UAVs must not select a colour Texture2D shader");
		}
	}

	void CheckFailedReplacement(ID3D11Device* device, VROverlayCompute::Shader& shader, ID3D11UnorderedAccessView* view)
	{
		winrt::com_ptr<ID3D11ComputeShader> original;
		original.copy_from(shader.Get(view));
		Require(original != nullptr, "failure test requires a working shader");
		constexpr char source[] = R"(
#ifdef OUTPUT_UNORM
#error Intentional second-variant compilation failure
#endif
[numthreads(1, 1, 1)] void main() {}
)";
		winrt::com_ptr<ID3DBlob> errors;
		Require(FAILED(shader.Create(device, source, "main", "OverlayUAVTest::Failure", errors)) && errors,
			"compilation failure must retain its diagnostic");
		Require(shader.Get(view) == original.get(), "partial replacement must preserve the working shader pair");
		Require(shader.Create(nullptr, source, "main", "OverlayUAVTest::Failure", errors) == E_INVALIDARG &&
					shader.Get(view) == original.get(),
			"invalid device must not discard working shaders");
		VROverlayCompute::Shader fresh;
		Require(FAILED(fresh.Create(device, source, "main", "OverlayUAVTest::Failure", errors)) && !fresh.Get(view),
			"failed initial creation must not publish a partial shader pair");
	}
}

int main(int argc, char** argv)
try {
	Require(argc == 1 || (argc == 2 && std::string_view(argv[1]) == "--hardware"), "expected optional --hardware");
	winrt::com_ptr<ID3D11Device> device;
	winrt::com_ptr<ID3D11DeviceContext> context;
	constexpr D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
	Check(D3D11CreateDevice(nullptr, argc == 2 ? D3D_DRIVER_TYPE_HARDWARE : D3D_DRIVER_TYPE_WARP, nullptr,
		D3D11_CREATE_DEVICE_DEBUG, &level, 1, D3D11_SDK_VERSION, device.put(), nullptr, context.put()));
	winrt::com_ptr<ID3D11InfoQueue> messages;
	Check(device->QueryInterface(__uuidof(ID3D11InfoQueue), messages.put_void()));
	Require(!VROverlayCompute::SupportsTypedAccess(device.get(), DXGI_FORMAT_R32_UINT) &&
				!VROverlayCompute::SupportsTypedAccess(device.get(), DXGI_FORMAT_R8G8B8A8_UNORM_SRGB),
		"non-colour and sRGB UAV formats must be rejected");
	unsigned conditions = 0;
	for (unsigned program = 0; program < 3; ++program) {
		const char* source = program == 0 ? MenuOverlayGeometry::ShaderSource : program == 1 ? WandBeamRenderer::ShaderSource :
		                                                                                       kCaptureIndicatorCompositeCS;
		const char* entry = program == 1 ? "CSMain" : "main";
		const char* bufferName = program == 0 ? "OverlayCompositeCB" : program == 1 ? "WandBeamCB" :
		                                                                              "CaptureIndicatorCB";
		VROverlayCompute::Shader shader;
		winrt::com_ptr<ID3DBlob> errors, bytecode;
		Check(shader.Create(device.get(), source, entry, "OverlayUAVTest::Shader", errors));
		Require(!shader.Get(nullptr), "null target must not select a shader");
		CheckRejectedViews(device.get(), shader);
		Check(D3DCompile(source, std::strlen(source), nullptr, nullptr, nullptr, entry, "cs_5_0",
			D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS, 0, bytecode.put(), errors.put()));
		winrt::com_ptr<ID3D11ShaderReflection> reflection;
		Check(D3DReflect(bytecode->GetBufferPointer(), bytecode->GetBufferSize(), __uuidof(ID3D11ShaderReflection), reflection.put_void()));
		D3D11ShaderTest::ConstantBuffer constants(device.get(), reflection.get(), bufferName);
		constants.SetVariable("DispatchOrigin", std::array<UINT, 2>{ 0, 0 });
		constants.SetVariable("DispatchSize", std::array<UINT, 2>{ Extent, Extent });
		if (program == 0) {
			MenuOverlayGeometry::Constants cb{};
			const std::array<MenuOverlayGeometry::Vertex, 4> quad{ { { -1, -1, .5, 1, 0, 1 }, { -1, 1, .5, 1, 0, 0 }, { 1, 1, .5, 1, 1, 0 }, { 1, -1, .5, 1, 1, 1 } } };
			float area = 0;
			Require(MenuOverlayGeometry::Project(quad, { 0, 0, Extent, Extent }, Extent, Extent, cb, area), "test menu must project");
			Require(constants.bytes.size() == sizeof(cb), "menu constants must retain their production layout");
			std::memcpy(constants.bytes.data(), &cb, sizeof(cb));
		} else if (program == 1) {
			constants.SetVariable("Endpoints", std::array<float, 4>{ 2, 8, 14, 8 });
			constants.SetVariable("Colour", Overlay);
			constants.SetVariable("Radius", 1.5f);
		} else {
			constants.SetVariable("TargetSize", std::array<UINT, 2>{ Extent, Extent });
			constants.SetVariable("CentrePixels", std::array<float, 2>{ 8, 8 });
			constants.SetVariable("RadiusPixels", 3.f);
		}
		D3D11_TEXTURE2D_DESC menuDesc{};
		menuDesc.Width = menuDesc.Height = menuDesc.ArraySize = menuDesc.MipLevels = menuDesc.SampleDesc.Count = 1;
		menuDesc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
		menuDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		const D3D11_SUBRESOURCE_DATA menuData{ Overlay.data(), sizeof(Overlay), 0 };
		winrt::com_ptr<ID3D11Texture2D> menu;
		Check(device->CreateTexture2D(&menuDesc, &menuData, menu.put()));
		Util::SetResourceName(menu.get(), "OverlayUAVTest::Menu");
		winrt::com_ptr<ID3D11ShaderResourceView> srv;
		Check(device->CreateShaderResourceView(menu.get(), nullptr, srv.put()));
		Util::SetResourceName(srv.get(), "OverlayUAVTest::Menu SRV");
		D3D11_SAMPLER_DESC samplerDesc{};
		samplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
		samplerDesc.AddressU = samplerDesc.AddressV = samplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		winrt::com_ptr<ID3D11SamplerState> sampler;
		Check(device->CreateSamplerState(&samplerDesc, sampler.put()));
		Util::SetResourceName(sampler.get(), "OverlayUAVTest::Sampler");
		for (auto format : { DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_TYPELESS, DXGI_FORMAT_R10G10B10A2_UNORM,
				 DXGI_FORMAT_R16G16B16A16_UNORM, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R32G32B32A32_FLOAT }) {
			const auto viewFormat = format == DXGI_FORMAT_R8G8B8A8_TYPELESS ? DXGI_FORMAT_R8G8B8A8_UNORM : format;
			Require(VROverlayCompute::SupportsTypedAccess(device.get(), viewFormat), "fixture requires typed colour UAV loads/stores");
			D3D11_TEXTURE2D_DESC desc = menuDesc;
			desc.Width = desc.Height = Extent;
			desc.Format = format;
			desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
			winrt::com_ptr<ID3D11Texture2D> output, staging;
			Check(device->CreateTexture2D(&desc, nullptr, output.put()));
			Util::SetResourceName(output.get(), "OverlayUAVTest::Output");
			D3D11_UNORDERED_ACCESS_VIEW_DESC view{};
			view.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
			view.Format = viewFormat;
			winrt::com_ptr<ID3D11UnorderedAccessView> uav;
			Check(device->CreateUnorderedAccessView(output.get(), &view, uav.put()));
			Util::SetResourceName(uav.get(), "OverlayUAVTest::Output UAV");
			if (format == DXGI_FORMAT_R8G8B8A8_UNORM || format == DXGI_FORMAT_R32G32B32A32_FLOAT)
				CheckFailedReplacement(device.get(), shader, uav.get());
			desc.BindFlags = 0;
			desc.Usage = D3D11_USAGE_STAGING;
			desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			Check(device->CreateTexture2D(&desc, nullptr, staging.put()));
			Util::SetResourceName(staging.get(), "OverlayUAVTest::Readback");
			auto sourceScene = Scene;
			if (UpscalingComposite::GetOutputType(viewFormat) == UpscalingComposite::OutputType::Float)
				sourceScene[0] = 4.f;
			context->ClearUnorderedAccessViewFloat(uav.get(), sourceScene.data());
			context->CopyResource(staging.get(), output.get());
			D3D11_MAPPED_SUBRESOURCE mapped{};
			Check(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped));
			const auto storedScene = ReadPixel(mapped, viewFormat, 8, 8);
			context->Unmap(staging.get(), 0);
			auto* selected = shader.Get(uav.get());
			Require(selected != nullptr, "supported UAV must select a compiled shader");
			constants.Bind(context.get());
			context->CSSetShader(selected, nullptr, 0);
			auto* rawUAV = uav.get();
			auto* rawSRV = srv.get();
			auto* rawSampler = sampler.get();
			context->CSSetUnorderedAccessViews(0, 1, &rawUAV, nullptr);
			context->CSSetShaderResources(0, 1, &rawSRV);
			context->CSSetSamplers(0, 1, &rawSampler);
			context->Dispatch(2, 2, 1);
			context->ClearState();
			context->CopyResource(staging.get(), output.get());
			Check(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped));
			const auto centre = ReadPixel(mapped, viewFormat, 8, 8), corner = ReadPixel(mapped, viewFormat, 0, 0);
			context->Unmap(staging.get(), 0);
			for (unsigned c = 0; c < 4; ++c) {
				const float expected = c == 3 ? storedScene[c] : program == 2 ? Pixel{ .92f, .15f, .15f, 0 }[c] :
				                                                                std::lerp(storedScene[c], Overlay[c], Overlay[3]);
				Require(std::isfinite(centre[c]) && std::abs(centre[c] - expected) < .006f, "typed UAV blending or alpha preservation failed");
				if (program != 0)
					Require(std::abs(corner[c] - storedScene[c]) < .0001f, "overlay changed pixels outside its coverage");
			}
			CheckMessages(messages.get());
			++conditions;
		}
	}
	std::cout << conditions << " menu/beam/indicator format cases passed with D3D11 debug validation (" << (argc == 2 ? "hardware" : "WARP") << ").\n";
	return 0;
} catch (const std::exception& error) {
	std::cerr << error.what() << '\n';
	return 1;
}
