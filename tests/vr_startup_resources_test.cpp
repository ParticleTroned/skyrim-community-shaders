#include <array>
#include <atomic>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <vector>

void Require(bool value, const char* message)
{
	if (!value)
		throw std::runtime_error(message);
}

struct ID3D11Resource
{};
struct Texture
{
	struct Resource
	{
		ID3D11Resource value;
		ID3D11Resource* get() { return &value; }
	} resource;
};
namespace RE::RENDER_TARGETS
{
	enum
	{
		kVR_FRAMEBUFFER,
		kMOTION_VECTOR
	};
}
namespace REX::W32
{
	ID3D11Resource* AsReal(ID3D11Resource* value) { return value; }
}
namespace sl
{
	struct Extent
	{
		uint32_t left, top, width, height;
	};
}
namespace globals
{
	struct State
	{
		uint32_t lastCompletedWorldRenderFrame = std::numeric_limits<uint32_t>::max();
	} testState;
	State* state = &testState;
	namespace game
	{
		struct Renderer
		{
			ID3D11Resource color, motion;
			struct Data
			{
				struct Target
				{
					ID3D11Resource* texture;
				} renderTargets[2];
			} data{ { { &color }, { &motion } } };
			Data& GetRuntimeData() { return data; }
		} testRenderer;
		Renderer* renderer = &testRenderer;
	}
}

struct Streamline
{
	enum class DLSSViewportRole
	{
		FullEye,
		SubmitStageFoveatedCenter
	};
	enum class DLSSViewportPreparationResult
	{
		Ready,
		Pending,
		Failed
	};
	struct Allocation
	{
		DLSSViewportRole role;
		uint32_t eye;
		sl::Extent input, output;
	};
	std::vector<Allocation> calls;
	std::array<std::array<bool, 2>, 2> allocated{};
	std::array<std::array<sl::Extent, 2>, 2> outputs{};
	int failureCall = -1;
	DLSSViewportPreparationResult failure = DLSSViewportPreparationResult::Failed;
	DLSSViewportPreparationResult AllocateStartupVRDLSSViewport(DLSSViewportRole role, uint32_t eye,
		uint32_t quality, uint32_t preset, const sl::Extent& input, const sl::Extent& output,
		ID3D11Resource* color, ID3D11Resource* result, ID3D11Resource* depth, ID3D11Resource* motion)
	{
		Require(quality == 3 && preset == 11 && color && result && depth && motion, "Startup used invalid profile or resource inputs");
		calls.push_back({ role, eye, input, output });
		if (static_cast<int>(calls.size()) - 1 == failureCall)
			return failure;
		allocated[static_cast<uint32_t>(role)][eye] = true;
		outputs[static_cast<uint32_t>(role)][eye] = output;
		return DLSSViewportPreparationResult::Ready;
	}
	bool HasVRDLSSStartupAllocation(DLSSViewportRole role, uint32_t, uint32_t) const
	{
		const auto& eyes = allocated[static_cast<uint32_t>(role)];
		return eyes[0] && eyes[1];
	}
	bool HasCompleteVRDLSSViewportResources(DLSSViewportRole role, uint32_t, uint32_t,
		const std::array<uint32_t, 2>& widths, const std::array<uint32_t, 2>& heights,
		const std::array<ID3D11Resource*, 2>& colors) const
	{
		const auto& eyes = outputs[static_cast<uint32_t>(role)];
		for (uint32_t eye = 0; eye < 2; ++eye)
			if (!colors[eye] || eyes[eye].width != widths[eye] || eyes[eye].height != heights[eye])
				return false;
		return true;
	}
};

bool g_vrStartupPreparationActive = true;
struct Upscaling
{
	enum class UpscaleMethod
	{
		kDLSS,
		kFSR
	};
	enum class VRVendorResourceResetResult
	{
		Ready,
		Pending,
		Failed
	};
	struct Boot
	{
		uint32_t generation = 7;
		UpscaleMethod method = UpscaleMethod::kDLSS;
		uint32_t qualityMode = 3, dlssPreset = 11;
		uint32_t renderEyeWidth = 800, renderEyeHeight = 600;
		uint32_t displayEyeWidth = 1200, displayEyeHeight = 900;
	};
	struct PerfMode
	{
		Boot boot;
		const Boot& GetBootSnapshot() const { return boot; }
	} perfMode;
	struct Region
	{
		struct Eye
		{
			struct Rect
			{
				uint32_t width, height;
				uint32_t Width() const { return width; }
				uint32_t Height() const { return height; }
			} input{ 400, 300 }, output{ 600, 450 };
		} eyes[2];
		bool valid = true;
		bool IsValid() const { return valid; }
	};
	struct Plan
	{
		bool foveatedActive = true;
		Region foveatedRegion;
	} runtimeResolutionPlan;
	bool admitted = true, commonReady = true, latched = true, compatible = true;
	bool desiredActive = true, converged = true, pendingSettings = false, foveatedEnabled = true;
	unsigned ensureCalls = 0, compatibilityCalls = 0, refreshCalls = 0;
	std::atomic<uint32_t> vrStartupDLSSPreparedGeneration{ 0 };
	Streamline streamline;
	Texture textures[10];
	Texture* reactiveMaskTexture = &textures[0];
	Texture* transparencyCompositionMaskTexture = &textures[1];
	std::array<Texture*, 2> vrIntermediateColorIn{ &textures[2], &textures[3] };
	std::array<Texture*, 2> vrIntermediateColorOut{ &textures[4], &textures[5] };
	std::array<Texture*, 2> vrIntermediateDepth{ &textures[6], &textures[7] };
	std::array<Texture*, 2> vrIntermediateMotionVectors{ &textures[8], &textures[9] };
	bool CanPrepareVRRenderScaleStartup() const { return admitted; }
	bool IsVRRenderScaleModeLatched() const { return latched; }
	bool AreCommonVendorTexturesReady(UpscaleMethod) const { return commonReady; }
	void RefreshRuntimeResolutionState() { ++refreshCalls; }
	bool HasPendingVRUpscalingTransition() const { return pendingSettings; }
	int GetPendingVRRenderScaleDesiredProfile() const { return 0; }
	UpscaleMethod GetConfiguredUpscaleMethodForTransition() const { return UpscaleMethod::kDLSS; }
	bool IsVRRenderScaleDesiredProfileActive(int, UpscaleMethod) const { return desiredActive; }
	bool IsVRRenderScaleDesiredProfilePhysicallyConverged(int) const { return converged && commonReady; }
	bool IsFoveatedVendorDispatchEnabled(UpscaleMethod) const { return foveatedEnabled; }
	void EnsureVRIntermediateTextures(uint32_t, uint32_t, uint32_t, uint32_t,
		ID3D11Resource*, ID3D11Resource*, ID3D11Resource*, ID3D11Resource*, uint32_t) { ++ensureCalls; }
	bool AreActiveVRIntermediateTexturesCompatible(UpscaleMethod, uint32_t inWidth, uint32_t inHeight,
		uint32_t outWidth, uint32_t outHeight, ID3D11Resource*, ID3D11Resource*, ID3D11Resource*, ID3D11Resource*, uint32_t generation) const
	{
		Require(inWidth == 800 && inHeight == 600 && outWidth == 1200 && outHeight == 900 && generation == perfMode.boot.generation,
			"Startup validated a different intermediate contract");
		return compatible;
	}
	VRVendorResourceResetResult PrepareVRStartupDLSSResources();
	bool HasPreparedVRStartupDLSSResources() const;
	bool CanSkipNoOpRelatch() const
	{
#include "vr_startup_noop_under_test.h"
	}
};
#include "vr_startup_prepare_under_test.h"
#include "vr_startup_reuse_under_test.h"

int main()
{
	using Result = Upscaling::VRVendorResourceResetResult;
	using Preparation = Streamline::DLSSViewportPreparationResult;
	for (bool foveated : { false, true }) {
		Upscaling instance;
		instance.runtimeResolutionPlan.foveatedActive = instance.foveatedEnabled = foveated;
		Require(!instance.CanSkipNoOpRelatch(), "Sized targets skipped explicit DLSS startup allocation");
		Require(instance.PrepareVRStartupDLSSResources() == Result::Ready, "Healthy startup did not allocate");
		Require(instance.streamline.calls.size() == (foveated ? 4u : 2u), "Startup omitted or duplicated a stereo allocation");
		Require(instance.vrStartupDLSSPreparedGeneration == 7 && instance.HasPreparedVRStartupDLSSResources() && instance.CanSkipNoOpRelatch(),
			"Complete startup did not publish its exact generation");
		for (const auto& call : instance.streamline.calls) {
			bool center = call.role == Streamline::DLSSViewportRole::SubmitStageFoveatedCenter;
			Require(call.input.width == (center ? 400u : 800u) && call.output.width == (center ? 600u : 1200u), "Startup used incorrect allocation extents");
		}
		instance.compatible = false;
		Require(!instance.HasPreparedVRStartupDLSSResources(), "Stale intermediate resources were reused");
		instance.compatible = true;
		instance.pendingSettings = true;
		Require(!instance.HasPreparedVRStartupDLSSResources(), "Pending settings were ignored during reuse");
		instance.pendingSettings = false;
		instance.desiredActive = false;
		Require(!instance.HasPreparedVRStartupDLSSResources(), "Disabled render scale retained reuse authority");
		instance.desiredActive = true;
		instance.foveatedEnabled = !foveated;
		Require(!instance.HasPreparedVRStartupDLSSResources(), "Unrefreshed foveated settings were reused");
		instance.foveatedEnabled = foveated;
		if (foveated) {
			++instance.runtimeResolutionPlan.foveatedRegion.eyes[1].output.width;
			Require(!instance.HasPreparedVRStartupDLSSResources(), "Changed center extent reused the wrong allocation");
			--instance.runtimeResolutionPlan.foveatedRegion.eyes[1].output.width;
		}
		globals::testState.lastCompletedWorldRenderFrame = 1;
		Require(!instance.HasPreparedVRStartupDLSSResources(), "Later load reused cold-start authority");
		globals::testState.lastCompletedWorldRenderFrame = std::numeric_limits<uint32_t>::max();
		++instance.perfMode.boot.generation;
		Require(!instance.HasPreparedVRStartupDLSSResources(), "Wrong generation reused cold-start allocations");
	}
	for (int failure = 0; failure < 6; ++failure) {
		Upscaling instance;
		instance.vrStartupDLSSPreparedGeneration = 7;
		if (failure == 0)
			instance.admitted = false;
		if (failure == 1)
			instance.commonReady = false;
		if (failure == 2)
			instance.latched = false;
		if (failure == 3)
			instance.compatible = false;
		if (failure == 4)
			instance.runtimeResolutionPlan.foveatedRegion.valid = false;
		g_vrStartupPreparationActive = failure != 5;
		Require(instance.PrepareVRStartupDLSSResources() != Result::Ready && instance.streamline.calls.empty() &&
					instance.vrStartupDLSSPreparedGeneration == 0,
			"Invalid startup dependencies reached allocation or retained readiness");
		g_vrStartupPreparationActive = true;
	}
	for (auto failure : { Preparation::Pending, Preparation::Failed }) {
		for (int call = 0; call < 4; ++call) {
			Upscaling instance;
			instance.streamline.failureCall = call;
			instance.streamline.failure = failure;
			const auto result = instance.PrepareVRStartupDLSSResources();
			Require(result == (failure == Preparation::Pending ? Result::Pending : Result::Failed) &&
						instance.vrStartupDLSSPreparedGeneration == 0 && !instance.HasPreparedVRStartupDLSSResources(),
				"Partial stereo allocation published readiness or confused pending with failure");
		}
	}
	Upscaling ordinary;
	g_vrStartupPreparationActive = false;
	Require(ordinary.CanSkipNoOpRelatch(), "Startup protection changed ordinary no-op behavior");
}
