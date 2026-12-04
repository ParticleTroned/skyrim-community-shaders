#define NOMINMAX
#include "Features/VR/OverlayComputeShader.h"
#include "Utils/ComIdentity.h"
#include "d3d11_shader_test.h"
#include <openvr.h>
#include <winrt/base.h>

#include <array>
#include <iostream>
#include <utility>

namespace globals::d3d
{
	ID3D11Device* device = nullptr;
	ID3D11DeviceContext* context = nullptr;
}
namespace logger
{
	unsigned allocations = 0;
	unsigned errors = 0;
	template <class... Args>
	void debug(const char*, Args&&...)
	{
		++allocations;
	}
	template <class... Args>
	void error(const char*, Args&&...)
	{
		++errors;
	}
}

struct VR
{
	struct SubmitCopy
	{
		D3D11_TEXTURE2D_DESC sourceDesc{}, pendingSourceDesc{};
		winrt::com_ptr<ID3D11Texture2D> texture;
		winrt::com_ptr<ID3D11UnorderedAccessView> uav;
		bool pendingCreate = false;
		uint64_t retryAfterTick = 0;
		bool failureLogged = false;
	};
	struct
	{
		std::array<SubmitCopy, 2> submitCopies[2];
		std::array<std::size_t, 2> recentSubmitCopy{};
		std::array<bool, 2> preparedMenuValid{};
		struct
		{
			ID3D11Texture2D* texture = nullptr;
			winrt::com_ptr<ID3D11RenderTargetView> rtv;
		} cachedEyeRTVs[2];
	} inSceneResources;
	bool menuOpen = true;
	void EnsureInSceneOverlaySubmitCopyResources();
	bool PrepareInSceneOverlaySubmitTexture(vr::EVREye, const vr::Texture_t*, const vr::VRTextureBounds_t*, vr::Texture_t&);
	void CompositeInSceneOverlaySubmitTexture(vr::EVREye, ID3D11Texture2D*, ID3D11UnorderedAccessView* target,
		const D3D11_TEXTURE2D_DESC&, const vr::VRTextureBounds_t*, bool* composited)
	{
		const float menu[4]{ 1, 0, 0, 1 };
		globals::d3d::context->ClearUnorderedAccessViewFloat(target, menu);
		*composited = true;
	}
	void CompositeCaptureIndicatorSubmitTexture(ID3D11UnorderedAccessView*, const D3D11_TEXTURE2D_DESC&,
		const vr::VRTextureBounds_t*, bool* composited) { *composited = false; }
};

namespace
{
	bool ShouldRenderInSceneContent(const VR& vr) { return vr.menuOpen; }
	bool ShouldRenderInSceneMenu(const VR& vr) { return vr.menuOpen; }
	bool ShouldRenderStandaloneWandBeam(const VR&) { return false; }
	winrt::com_ptr<ID3D11Texture2D> ResolveSubmitTexture2D(void* handle)
	{
		winrt::com_ptr<ID3D11Texture2D> texture;
		D3D11ShaderTest::Check(static_cast<IUnknown*>(handle)->QueryInterface(__uuidof(ID3D11Texture2D), texture.put_void()));
		return texture;
	}
#include "vr_menu_copy_cache_under_test.h"
#include "vr_menu_copy_formats_under_test.h"
}
#include "vr_menu_copy_submit_under_test.h"

namespace
{
	using D3D11ShaderTest::Check;
	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}
	winrt::com_ptr<ID3D11Texture2D> CreateSource(UINT width, UINT height)
	{
		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = width;
		desc.Height = height;
		desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
		desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
		winrt::com_ptr<ID3D11Texture2D> source;
		Check(globals::d3d::device->CreateTexture2D(&desc, nullptr, source.put()));
		Util::SetResourceName(source.get(), "MenuSubmitCopyTest::Source");
		winrt::com_ptr<ID3D11RenderTargetView> rtv;
		Check(globals::d3d::device->CreateRenderTargetView(source.get(), nullptr, rtv.put()));
		Util::SetResourceName(rtv.get(), "MenuSubmitCopyTest::Source RTV");
		const float scene[4]{ 0, 1, 0, 1 };
		globals::d3d::context->ClearRenderTargetView(rtv.get(), scene);
		return source;
	}
	void CheckPixel(ID3D11Texture2D* texture, bool menu)
	{
		D3D11_TEXTURE2D_DESC desc{};
		texture->GetDesc(&desc);
		desc.Usage = D3D11_USAGE_STAGING;
		desc.BindFlags = desc.MiscFlags = 0;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		winrt::com_ptr<ID3D11Texture2D> readback;
		Check(globals::d3d::device->CreateTexture2D(&desc, nullptr, readback.put()));
		Util::SetResourceName(readback.get(), "MenuSubmitCopyTest::Readback");
		globals::d3d::context->CopyResource(readback.get(), texture);
		D3D11_MAPPED_SUBRESOURCE mapped{};
		Check(globals::d3d::context->Map(readback.get(), 0, D3D11_MAP_READ, 0, &mapped));
		const auto* pixel = static_cast<const unsigned char*>(mapped.pData);
		const bool matches = pixel[0] == (menu ? 255 : 0) && pixel[1] == (menu ? 0 : 255) && pixel[3] == 255;
		globals::d3d::context->Unmap(readback.get(), 0);
		Require(matches, "private menu composite changed source pixels or lost its output");
	}
	void CheckAllocationRecovery(ID3D11Texture2D* source)
	{
		VR menu;
		D3D11_TEXTURE2D_DESC desc{};
		source->GetDesc(&desc);
		// A single-sample texture cannot use a multisample quality index.
		desc.SampleDesc.Quality = UINT_MAX;
		auto& copy = SelectSubmitCopy(menu.inSceneResources.submitCopies[0], desc, menu.inSceneResources.recentSubmitCopy[0]);
		const auto allocations = logger::allocations;
		menu.EnsureInSceneOverlaySubmitCopyResources();
		Require(!copy.texture && !copy.uav && logger::errors == 1 && copy.retryAfterTick > GetTickCount64(),
			"allocation failure was not deferred and reported");
		SelectSubmitCopy(menu.inSceneResources.submitCopies[0], desc, menu.inSceneResources.recentSubmitCopy[0]);
		menu.EnsureInSceneOverlaySubmitCopyResources();
		Require(copy.pendingCreate && logger::allocations == allocations && logger::errors == 1,
			"failed allocation bypassed retry backoff");
		copy.retryAfterTick = 0;
		menu.EnsureInSceneOverlaySubmitCopyResources();
		Require(!copy.texture && logger::errors == 1, "repeated failure flooded the log");
		desc.SampleDesc.Quality = 0;
		auto& recovered = SelectSubmitCopy(menu.inSceneResources.submitCopies[0], desc, menu.inSceneResources.recentSubmitCopy[0]);
		menu.EnsureInSceneOverlaySubmitCopyResources();
		Require(recovered.texture && recovered.uav && !recovered.pendingCreate,
			"valid replacement did not recover after allocation failure");
	}
}

int main()
try {
	winrt::com_ptr<ID3D11Device> device;
	winrt::com_ptr<ID3D11DeviceContext> context;
	const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
	Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, &level, 1, D3D11_SDK_VERSION,
		device.put(), nullptr, context.put()));
	globals::d3d::device = device.get();
	globals::d3d::context = context.get();
	const std::array sources{ CreateSource(3344, 1664), CreateSource(2508, 2496) };
	VR menu;
	unsigned accepted = 0;
	for (unsigned frame = 0; frame < 12; ++frame) {
		// Allocation runs at UI rendering, before this frame's eye submits discover their source.
		menu.EnsureInSceneOverlaySubmitCopyResources();
		const vr::Texture_t input{ sources[frame % 2].get(), vr::TextureType_DirectX, vr::ColorSpace_Auto };
		for (const auto eye : { vr::Eye_Left, vr::Eye_Right }) {
			vr::Texture_t output{};
			if (menu.PrepareInSceneOverlaySubmitTexture(eye, &input, nullptr, output)) {
				Require(output.handle != input.handle, "menu wrote into the engine-owned submit source");
				CheckPixel(static_cast<ID3D11Texture2D*>(output.handle), true);
				++accepted;
			}
		}
	}
	for (const auto& source : sources)
		CheckPixel(source.get(), false);
	std::cout << "Alternating reduced/full submissions: " << accepted << "/24 menu eyes; " << logger::allocations << " copies allocated\n";
	Require(accepted == 20 && logger::allocations == 4, "deferred submit-copy allocation starved the in-scene menu");
	Require(logger::errors == 0, "valid submit copies reported an error");
	menu.menuOpen = false;
	const vr::Texture_t input{ sources[0].get(), vr::TextureType_DirectX, vr::ColorSpace_Auto };
	vr::Texture_t output{};
	Require(!menu.PrepareInSceneOverlaySubmitTexture(vr::Eye_Left, &input, nullptr, output), "closed menu was composited");
	CheckAllocationRecovery(sources[0].get());
	std::cout << "Allocation failure, retry backoff and recovery passed\n";
	return 0;
} catch (const std::exception& error) {
	std::cerr << error.what() << '\n';
	return 1;
}
