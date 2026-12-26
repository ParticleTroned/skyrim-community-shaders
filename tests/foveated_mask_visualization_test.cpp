#include <array>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>

#include "Features/FoveatedCommon.h"
#include "commonlib_d3d_bridge_fake.h"

namespace
{
	void Check(bool a_condition, const char* a_message)
	{
		if (!a_condition) {
			std::cerr << a_message << '\n';
			std::exit(1);
		}
	}

	struct State
	{
		bool pendingPostLoadRuntimeReset = false;
	};
	struct float2
	{
		float x = 0, y = 0;
	};
	struct Texture
	{
		std::unique_ptr<int> resource = std::make_unique<int>(1);
		std::unique_ptr<int> srv = std::make_unique<int>(1);
		std::unique_ptr<int> uav = std::make_unique<int>(1);
		struct
		{
			uint32_t Width = 1280, Height = 1440;
		} desc;
	};
	template <class... Args>
	void LogWarnOnce(Args&&...)
	{}
	template <class F>
	struct ScopeExit
	{
		F fn;
		~ScopeExit() { fn(); }
	};
}

using UINT = unsigned;
constexpr UINT D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT = 8;
using DXGI_FORMAT = unsigned;
struct D3D11_TEXTURE2D_DESC
{
	UINT Width = 2560, Height = 1440;
	DXGI_FORMAT Format = 26;
};
struct View
{
	void Release() {}
};
using ID3D11RenderTargetView = View;
using ID3D11DepthStencilView = View;
using ID3D11SamplerState = View;
struct D3D11_BOX
{
	UINT left, top, front, right, bottom, back;
};
struct PreviewContext
{
	unsigned copies = 0;
	std::array<D3D11_BOX, 2> copiedBoxes{};
	template <class T>
	void CopySubresourceRegion(int* destination, UINT, UINT, UINT, UINT, T* source, UINT, const D3D11_BOX* box)
	{
		Check(destination && source && !targetBound && !predicate, "Scene copy must have valid resources and unbound targets/predicate");
		copiedBoxes[copies++ % 2] = *box;
	}
	bool predicate = true, targetBound = true;
	View target, depth, sampler;
	void OMGetRenderTargets(UINT, View** targets, View** dsv)
	{
		targets[0] = &target;
		*dsv = &depth;
	}
	void OMSetRenderTargets(UINT count, View* const* targets, View*) { targetBound = count && targets[0] == &target; }
	void CSGetSamplers(UINT, UINT, View** value) { *value = &sampler; }
	void CSSetSamplers(UINT, UINT, View* const* value) { Check(*value == &sampler, "Original sampler must be restored"); }
};
namespace winrt
{
	template <class T>
	struct com_ptr
	{
		T* value = nullptr;
		T** put() { return &value; }
		T* get() const { return value; }
	};
}
namespace NeuralRendering
{
	template <UINT>
	struct ComputeStateGuard
	{
		PreviewContext* context;
		bool predicate;
		ComputeStateGuard(PreviewContext* c) : context(c), predicate(c->predicate) { c->predicate = false; }
		~ComputeStateGuard() { context->predicate = predicate; }
	};
}
namespace RE::RENDER_TARGETS
{
	constexpr unsigned kMAIN = 0;
}
struct PreviewRenderer
{
	struct NativeTexture
	{
		D3D11_TEXTURE2D_DESC desc;
	} nativeTexture;
	struct Data
	{
		struct Target
		{
			PreviewRenderer::NativeTexture* texture = nullptr;
		} renderTargets[1];
	} data;
	PreviewRenderer() { data.renderTargets[0].texture = &nativeTexture; }
	Data& GetRuntimeData() { return data; }
};
bool TryGetTexture2DDesc(PreviewRenderer::NativeTexture* t, D3D11_TEXTURE2D_DESC& d)
{
	if (!t)
		return false;
	d = t->desc;
	return true;
}

namespace globals
{
	State* state = nullptr;
	namespace game
	{
		bool isVR = true;
		PreviewRenderer* renderer = nullptr;
	}
	namespace d3d
	{
		PreviewContext* context = nullptr;
	}
}

#define CS_GPU_PASS(name) (void)0

struct Upscaling
{
	enum class UpscaleMethod
	{
		None,
		TAA,
		DLSS,
		FSR
	};
	struct Settings
	{
		bool foveatedVendorDispatch = true;
		bool foveatedPeripheryMaskVisualization = true;
		bool periphery_taa_enable = false;
		float center = 1.0f;
		float taaCenter = 0.4f;
		bool operator==(const Settings&) const = default;
	} settings;
	struct
	{
		bool knownMenuContextActive = false;
		bool menuContextActive = false;
		bool loadingMenuActive = false;
	} runtimeResolutionPlan;
	struct Profile
	{
		float centerScale = 0, centerHorizontalScale = 1.25f;
	};
	bool mainMenu = false, loadingMenu = false, nativeMenu = false, loadingProtection = false;
	bool deferred = false, saveReuse = false, deviceLost = false, dispatchReady = true;
	bool throwDispatch = false;
	bool foveatedPeripheryCS = true, foveatedPeripheryCB = true;
	std::array<std::unique_ptr<Texture>, 2> vrIntermediateColorOut{
		std::make_unique<Texture>(), std::make_unique<Texture>()
	};
	std::array<std::unique_ptr<Texture>, 2> vrIntermediateColorIn{
		std::make_unique<Texture>(), std::make_unique<Texture>()
	};
	float sourceScaleX = 0, sourceScaleY = 0;
	uint32_t ensures = 0, creations = 0, dispatches = 0;
	float dispatchedScale = 0;
	float2 dispatchedOffset{};
	bool usedTaaOffsets = false;
	bool IsMainMenuContextActive() const { return mainMenu; }
	bool IsLoadingMenuContextActive() const { return loadingMenu; }
	bool IsVRMenuPresentationContextActive() const { return nativeMenu; }
	bool ShouldDeferVRVendorLifecycleMutation() const { return deferred; }
	bool IsSubmitStageDeviceLost() const { return deviceLost; }
	bool MarkSubmitStageDeviceLostIfDeviceRemoved(const char*) const { return deviceLost; }
	bool MarkSubmitStageDeviceLostIfNeeded(const std::exception&, const char*) const { return deviceLost; }
	bool EnsureFoveatedDispatchShaders(bool a_taa, bool a_visualize, const char*, const char*)
	{
		Check(!a_taa && a_visualize, "Preview must not prepare temporal shaders");
		++ensures;
		if (saveReuse)
			return foveatedPeripheryCS && foveatedPeripheryCB;
		if (!foveatedPeripheryCS) {
			++creations;
			foveatedPeripheryCS = true;
		}
		return foveatedPeripheryCB;
	}
	std::array<float2, 2> GetResolvedFoveatedMaskCenterOffsets(bool a_taa)
	{
		usedTaaOffsets = a_taa;
		return { float2{ -0.1f, 0.2f }, float2{ 0.3f, -0.4f } };
	}
	bool DispatchFoveatedPeripheryPass(void* a_source, int* a_output, uint32_t a_sourceWidth, uint32_t a_sourceHeight,
		uint32_t a_width, uint32_t a_height, uint32_t a_x, uint32_t a_y, uint32_t a_dispatchWidth, uint32_t a_dispatchHeight,
		float a_scale, float a_horizontalScale, bool a_keepBindings, float sx, float sy, float, float, float a_offsetX, float a_offsetY, bool a_visualize, uint32_t eye)
	{
		Check(eye < 2 && a_source == vrIntermediateColorIn[eye]->srv.get() &&
				  a_sourceWidth == vrIntermediateColorIn[eye]->desc.Width && a_sourceHeight == vrIntermediateColorIn[eye]->desc.Height,
			"Preview must sample the current eye scene");
		sourceScaleX = sx;
		sourceScaleY = sy;
		Check(a_output && a_width == 1280 && a_height == 1440, "Preview must use the actual eye output");
		Check(!a_x && !a_y && a_dispatchWidth == a_width && a_dispatchHeight == a_height,
			"Preview must cover the entire eye, including full coverage");
		Check(a_visualize && !a_keepBindings && a_horizontalScale == 1.25f, "Preview must explicitly select mask drawing");
		++dispatches;
		if (throwDispatch)
			throw std::runtime_error("simulated constant buffer update failure");
		dispatchedScale = a_scale;
		dispatchedOffset = { a_offsetX, a_offsetY };
		return dispatchReady && a_output != (failEye < 2 ? vrIntermediateColorOut[failEye]->uav.get() : nullptr);
	}
	bool presentationReady = true, throwAllocation = false;
	bool observedCreationAllowed = false;
	DXGI_FORMAT observedFormat = 0;
	unsigned finalizations = 0, failEye = 2;
	bool GetRuntimeFoveatedRegionDimensions(uint32_t& iw, uint32_t& ih, uint32_t& ow, uint32_t& oh) const
	{
		iw = ow = 1280;
		ih = oh = 1440;
		return true;
	}
	bool EnsureVRPresentationTextures(uint32_t, uint32_t, uint32_t, uint32_t,
		PreviewRenderer::NativeTexture* source, bool allow, DXGI_FORMAT format)
	{
		observedCreationAllowed = allow;
		observedFormat = format;
		Check(source && source->desc.Format == format, "Main preview must preserve the native scene format");
		if (throwAllocation)
			throw std::runtime_error("allocation failed");
		return presentationReady;
	}
	bool acceptCopy = true;
	bool FinalizePerEyeOutputs(PreviewRenderer::NativeTexture*, uint32_t iw, uint32_t ih, uint32_t ow, uint32_t oh)
	{
		Check(iw == 1280 && ih == 1440 && ow == 1280 && oh == 1440, "Preview lost its resolved dimensions");
		Check(!globals::d3d::context->predicate, "Final copy must not inherit an occlusion predicate");
		++finalizations;
		return acceptCopy;
	}
	std::optional<float> pendingFoveatedMaskScaling;
	unsigned invalidations = 0, historyResets = 0;
	void InvalidateFrameScopedUpscalingState() { ++invalidations; }
	void RequestHistoryReset() { ++historyResets; }
	void EndFoveatedMaskVisualization();
	bool TryDrawMainFoveatedMaskVisualization(bool);
	bool IsFoveatedMaskVisualizationEnabled(UpscaleMethod) const;
	bool DispatchFoveatedMaskVisualization(uint32_t, uint32_t = 1280, uint32_t = 1440);
};

bool IsFoveatedVendorDispatchRequested(const Upscaling::Settings& a_settings, Upscaling::UpscaleMethod a_method)
{
	return globals::game::isVR && a_settings.foveatedVendorDispatch &&
	       (a_method == Upscaling::UpscaleMethod::DLSS || a_method == Upscaling::UpscaleMethod::FSR);
}
bool IsVRLoadingSubmitProtectionContextActive(const Upscaling& a_upscaling, State*)
{
	return a_upscaling.loadingProtection;
}
Upscaling::Profile GetFoveatedMaskProfileParams(const Upscaling::Settings& a_settings, bool a_taa)
{
	return { FoveatedCommon::ClampCenterScale(a_taa ? a_settings.taaCenter : a_settings.center), 1.25f };
}

#include "foveated_mask_visualization_under_test.h"

int main()
{
	State state;
	PreviewContext context;
	globals::state = &state;
	globals::d3d::context = &context;
	Upscaling upscaling;
	using Method = Upscaling::UpscaleMethod;
	for (const auto method : { Method::DLSS, Method::FSR }) {
		for (float scale : { 0.25f, 0.999f, 1.0f }) {
			upscaling.settings.center = scale;
			Check(upscaling.IsFoveatedMaskVisualizationEnabled(method), "Full coverage must not suppress preview");
			Check(upscaling.DispatchFoveatedMaskVisualization(0), "Left eye preview must draw");
			Check(upscaling.dispatchedScale == scale && upscaling.dispatchedOffset.x == -0.1f, "Left profile must match");
		}
	}
	for (bool taa : { false, true }) {
		upscaling.settings.periphery_taa_enable = taa;
		auto expected = upscaling.settings;
		expected.foveatedPeripheryMaskVisualization = false;
		upscaling.pendingFoveatedMaskScaling = 70.0f;
		const auto resets = upscaling.historyResets;
		const auto invalidations = upscaling.invalidations;
		upscaling.EndFoveatedMaskVisualization();
		Check(upscaling.settings == expected && !upscaling.pendingFoveatedMaskScaling && upscaling.historyResets == resets + 1 && upscaling.invalidations == invalidations + 1,
			"Closing preview must preserve the fitted mask and mode while resetting temporal history");
		Check(!upscaling.IsFoveatedMaskVisualizationEnabled(Method::DLSS) && !upscaling.DispatchFoveatedMaskVisualization(0),
			"A closed preview must not draw again until explicitly enabled");
		upscaling.pendingFoveatedMaskScaling = 80.0f;
		upscaling.EndFoveatedMaskVisualization();
		Check(upscaling.settings == expected && !upscaling.pendingFoveatedMaskScaling && upscaling.historyResets == resets + 1 && upscaling.invalidations == invalidations + 1,
			"Closing with preview already off must discard unapplied edits without resetting history again");
		upscaling.settings.foveatedPeripheryMaskVisualization = true;
	}
	upscaling.settings.periphery_taa_enable = true;
	Check(upscaling.DispatchFoveatedMaskVisualization(1) && upscaling.dispatchedScale == 0.4f,
		"TAA preview must select its own center scale");
	upscaling.settings.taaCenter = 1.0f;
	Check(upscaling.DispatchFoveatedMaskVisualization(1), "Right eye full-coverage TAA profile must draw");
	Check(upscaling.dispatchedScale == 1.0f && upscaling.usedTaaOffsets && upscaling.dispatchedOffset.y == -0.4f,
		"Full coverage must retain the selected TAA profile and eye offsets");
	for (auto* menu : { &upscaling.nativeMenu, &upscaling.runtimeResolutionPlan.knownMenuContextActive,
			 &upscaling.runtimeResolutionPlan.menuContextActive, &upscaling.runtimeResolutionPlan.loadingMenuActive }) {
		*menu = true;
		Check(upscaling.IsFoveatedMaskVisualizationEnabled(Method::DLSS),
			"In-game menus and stale render-plan flags must not hide the setup preview");
		*menu = false;
	}
	for (auto* gate : { &upscaling.mainMenu, &upscaling.loadingMenu,
			 &upscaling.loadingProtection, &state.pendingPostLoadRuntimeReset }) {
		*gate = true;
		Check(!upscaling.IsFoveatedMaskVisualizationEnabled(Method::DLSS), "Main-menu/load protection must prevail");
		*gate = false;
	}
	Check(!upscaling.IsFoveatedMaskVisualizationEnabled(Method::None) && !upscaling.IsFoveatedMaskVisualizationEnabled(Method::TAA), "Unsupported methods must remain inactive");
	globals::game::isVR = false;
	Check(!upscaling.IsFoveatedMaskVisualizationEnabled(Method::FSR) && !upscaling.DispatchFoveatedMaskVisualization(0), "SE/AE must remain inactive");
	globals::game::isVR = true;
	upscaling.settings.foveatedVendorDispatch = false;
	Check(!upscaling.IsFoveatedMaskVisualizationEnabled(Method::FSR), "Master switch must remain authoritative");
	upscaling.settings.foveatedVendorDispatch = true;
	upscaling.settings.foveatedPeripheryMaskVisualization = false;
	Check(!upscaling.IsFoveatedMaskVisualizationEnabled(Method::FSR) && !upscaling.DispatchFoveatedMaskVisualization(0), "Disabled preview must not draw");
	upscaling.settings.foveatedPeripheryMaskVisualization = true;
	globals::state = nullptr;
	Check(!upscaling.IsFoveatedMaskVisualizationEnabled(Method::FSR), "Missing renderer state must fail closed");
	globals::state = &state;
	upscaling.deferred = upscaling.saveReuse = true;
	Check(upscaling.DispatchFoveatedMaskVisualization(0), "Existing resources must draw during save protection");
	upscaling.foveatedPeripheryCS = false;
	Check(!upscaling.DispatchFoveatedMaskVisualization(0) && !upscaling.creations, "Lifecycle protection must prohibit preview creation");
	upscaling.deferred = false;
	Check(!upscaling.DispatchFoveatedMaskVisualization(0) && !upscaling.creations, "Save protection must prohibit preview creation");
	upscaling.saveReuse = false;
	Check(upscaling.DispatchFoveatedMaskVisualization(0) && upscaling.creations == 1, "Preview must recover after protection clears");
	upscaling.dispatchReady = false;
	Check(!upscaling.DispatchFoveatedMaskVisualization(0), "Failed drawing must not be reported as a completed preview");
	upscaling.throwDispatch = true;
	Check(!upscaling.DispatchFoveatedMaskVisualization(0), "Drawing exceptions must fall back safely");
	upscaling.throwDispatch = false;
	Check(context.predicate && context.targetBound, "Failed eye dispatches must preserve graphics state");
	Check(!upscaling.DispatchFoveatedMaskVisualization(2), "Invalid eyes must fail closed");
	upscaling.vrIntermediateColorOut[0]->uav.reset();
	Check(!upscaling.DispatchFoveatedMaskVisualization(0), "Missing output view must fail closed");
	Check(!upscaling.DispatchFoveatedMaskVisualization(1, 0, 1440), "Empty sources must fail closed");
	Check(!upscaling.DispatchFoveatedMaskVisualization(1, 2560, 1440), "Oversized input must fail closed");
	upscaling.vrIntermediateColorIn[1]->srv.reset();
	Check(!upscaling.DispatchFoveatedMaskVisualization(1), "Missing scene view must fail closed");
	upscaling.vrIntermediateColorIn[1]->srv = std::make_unique<int>(1);
	upscaling.dispatchReady = true;
	Check(upscaling.DispatchFoveatedMaskVisualization(1, 640, 720) && upscaling.sourceScaleX == 0.5f && upscaling.sourceScaleY == 0.5f,
		"Reused larger allocations must sample only the current image");
	upscaling.deviceLost = true;
	Check(!upscaling.DispatchFoveatedMaskVisualization(1), "Device loss must fail closed");
	PreviewRenderer renderer;
	globals::game::renderer = &renderer;
	globals::d3d::context = &context;
	Upscaling mainPreview;
	for (const DXGI_FORMAT format : { 26u, 10u, 28u }) {
		renderer.nativeTexture.desc.Format = format;
		Check(mainPreview.TryDrawMainFoveatedMaskVisualization(true), "HDR and LDR native previews must complete");
		Check(mainPreview.observedFormat == format && context.predicate && context.targetBound,
			"Native format and caller graphics state must survive the preview");
	}
	Check(context.copies == 6 && context.copiedBoxes[0].left == 0 && context.copiedBoxes[0].right == 1280 &&
			  context.copiedBoxes[1].left == 1280 && context.copiedBoxes[1].right == 2560 && context.copiedBoxes[1].bottom == 1440,
		"Native previews must copy fresh stereo input before tinting");
	mainPreview.acceptCopy = false;
	Check(!mainPreview.TryDrawMainFoveatedMaskVisualization(true) && context.predicate && context.targetBound,
		"Rejected copy must restore state and allow normal upscaling");
	mainPreview.acceptCopy = true;
	const auto completePairs = mainPreview.finalizations;
	mainPreview.failEye = 1;
	Check(!mainPreview.TryDrawMainFoveatedMaskVisualization(true) && mainPreview.finalizations == completePairs,
		"An incomplete stereo preview must keep normal vendor upscaling and never copy one eye");
	Check(context.predicate && context.targetBound, "Failed drawing must restore caller state");
	mainPreview.failEye = 2;
	mainPreview.presentationReady = false;
	Check(!mainPreview.TryDrawMainFoveatedMaskVisualization(false) && !mainPreview.observedCreationAllowed,
		"Unavailable protected resources must fall back without allocation");
	mainPreview.presentationReady = true;
	Check(mainPreview.TryDrawMainFoveatedMaskVisualization(false) && !mainPreview.observedCreationAllowed,
		"Compatible existing preview resources must remain usable during lifecycle protection");
	mainPreview.throwAllocation = true;
	Check(!mainPreview.TryDrawMainFoveatedMaskVisualization(true), "Allocation exceptions must retain normal upscaling");
	mainPreview.throwAllocation = false;
	renderer.nativeTexture.desc.Width = 1280;
	Check(!mainPreview.TryDrawMainFoveatedMaskVisualization(true), "Small main targets must never receive a full stereo copy");
	globals::d3d::context = nullptr;
	Check(!mainPreview.TryDrawMainFoveatedMaskVisualization(true), "Missing device context must fail closed");
	std::cout << "FOV mask preview admission and dispatch checks passed\n";
}
