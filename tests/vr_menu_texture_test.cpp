#define NOMINMAX
#include "d3d11_shader_test.h"
#include <imgui.h>
#include <imgui_impl_dx11.h>

#include <array>
#include <cmath>
#include <iostream>
#include <limits>

namespace SKSE::stl
{
	template <class Callback>
	struct scope_exit
	{
		Callback callback;
		~scope_exit() { callback(); }
	};
}

namespace
{
	using D3D11ShaderTest::Check;
	using Microsoft::WRL::ComPtr;

#include "vr_menu_texture_render_under_test.h"

	void Require(bool value, const char* message)
	{
		if (!value)
			throw std::runtime_error(message);
	}

	void CheckTexture(ID3D11Device* device, ID3D11DeviceContext* context, float canvasHeight, UINT textureHeight)
	{
		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = 1920;
		desc.Height = textureHeight;
		desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
		desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		desc.BindFlags = D3D11_BIND_RENDER_TARGET;
		ComPtr<ID3D11Texture2D> texture;
		Check(device->CreateTexture2D(&desc, nullptr, texture.GetAddressOf()));
		Util::SetResourceName(texture.Get(), "MenuTextureTest::Target");
		ComPtr<ID3D11RenderTargetView> rtv;
		Check(device->CreateRenderTargetView(texture.Get(), nullptr, rtv.GetAddressOf()));
		Util::SetResourceName(rtv.Get(), "MenuTextureTest::Target RTV");
		desc.Usage = D3D11_USAGE_STAGING;
		desc.BindFlags = 0;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		ComPtr<ID3D11Texture2D> readback;
		Check(device->CreateTexture2D(&desc, nullptr, readback.GetAddressOf()));
		Util::SetResourceName(readback.Get(), "MenuTextureTest::Readback");

		auto& io = ImGui::GetIO();
		io.DisplaySize = ImVec2(1920, canvasHeight);
		ImGui_ImplDX11_NewFrame();
		ImGui::NewFrame();
		const std::array<ImVec2, 5> points{ ImVec2(.02f, .02f), ImVec2(.98f, .02f),
			ImVec2(.5f, .5f), ImVec2(.02f, .99f), ImVec2(.98f, .99f) };
		auto* drawList = ImGui::GetBackgroundDrawList();
		for (const auto uv : points) {
			const ImVec2 pixel(uv.x * io.DisplaySize.x, uv.y * io.DisplaySize.y);
			drawList->PushClipRect(ImVec2(pixel.x - 8, pixel.y - 8), ImVec2(pixel.x + 8, pixel.y + 8));
			drawList->AddRectFilled(ImVec2(pixel.x - 20, pixel.y - 20), ImVec2(pixel.x + 20, pixel.y + 20), IM_COL32(0, 255, 0, 255));
			drawList->PopClipRect();
		}
		ImGui::Render();
		auto* data = ImGui::GetDrawData();
		const auto originalScale = data->FramebufferScale;
		const auto* originalVertices = data->CmdLists[0]->VtxBuffer.Data;
		ID3D11RenderTargetView* target = rtv.Get();
		context->OMSetRenderTargets(1, &target, nullptr);
		const float clear[4]{};
		context->ClearRenderTargetView(target, clear);
		RenderOverlayDrawData(data, texture.Get());
		Require(data->FramebufferScale.x == originalScale.x && data->FramebufferScale.y == originalScale.y &&
					data->DisplaySize.y == canvasHeight && data->CmdLists[0]->VtxBuffer.Data == originalVertices,
			"Overlay rendering mutated shared layout or copied its vertices");
		context->OMSetRenderTargets(0, nullptr, nullptr);
		context->CopyResource(readback.Get(), texture.Get());
		D3D11_MAPPED_SUBRESOURCE mapped{};
		Check(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped));
		const SKSE::stl::scope_exit unmap([&] { context->Unmap(readback.Get(), 0); });
		for (const auto uv : points) {
			const auto* row = static_cast<const unsigned char*>(mapped.pData) + UINT(uv.y * textureHeight) * mapped.RowPitch;
			const UINT x = UINT(uv.x * desc.Width);
			Require(row[x * 4 + 1] == 255 && row[x * 4 + 3] == 255,
				"Overlay corner/footer is clipped or does not align with normalized wand input");
			Require(row[(x + 12) * 4 + 3] == 0, "Overlay clip rectangle did not scale with its vertices");
		}
		for (const float invalid : { 0.0f, -1.0f, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN() }) {
			data->DisplaySize.y = invalid;
			RenderOverlayDrawData(data, texture.Get());
			Require(data->FramebufferScale.y == originalScale.y, "Rejected draw data changed shared framebuffer state");
		}
		data->DisplaySize.y = canvasHeight;
		RenderOverlayDrawData(nullptr, texture.Get());
		RenderOverlayDrawData(data, nullptr);
	}
}

int main()
{
	try {
		ComPtr<ID3D11Device> device;
		ComPtr<ID3D11DeviceContext> context;
		Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
			D3D11_SDK_VERSION, device.GetAddressOf(), nullptr, context.GetAddressOf()));
		ImGui::CreateContext();
		const SKSE::stl::scope_exit destroyContext([] { ImGui::DestroyContext(); });
		ImGui::GetIO().IniFilename = nullptr;
		Require(ImGui_ImplDX11_Init(device.Get(), context.Get()), "ImGui D3D11 initialization failed");
		const SKSE::stl::scope_exit shutdownBackend([] { ImGui_ImplDX11_Shutdown(); });
		for (const float canvasHeight : { 1080.0f, 1620.0f, 1920.0f })
			for (const UINT textureHeight : { 1080u, 1920u })
				CheckTexture(device.Get(), context.Get(), canvasHeight, textureHeight);
		std::cout << "Six D3D11 overlay/canvas combinations preserve footer, clipping, input alignment and shared state\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
