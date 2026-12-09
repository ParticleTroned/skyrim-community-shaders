#include "Features/Upscaling/VRSubmitInputFreshnessBoundary.h"
#include "Features/VR/VRRenderScaleFrameBoundaryPolicy.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <type_traits>
#include <utility>

struct ID3D11Texture2D
{
	uintptr_t vtable = 0x1234;
	uint64_t unrelatedStorage = std::numeric_limits<uint64_t>::max();
};
namespace RE
{
	struct BSOpenVR
	{};
}
namespace REL
{
	template <class T>
	struct Relocation;
	template <class R, class... Args>
	struct Relocation<R(Args...)>
	{
		R (*callback)(Args...) = nullptr;
		R operator()(Args... a_args) const { return callback(a_args...); }
	};
}
namespace SKSE::stl
{
	template <class Callback>
	struct scope_exit
	{
		Callback callback;
		~scope_exit() { callback(); }
	};
}
VRSubmitInputFreshnessPolicy::OuterPairBoundaryState g_vrSubmitPairBoundaryState;
VRRenderScaleFrameBoundaryPolicy::PairCompletion g_vrRelatchPairCompletion;
std::recursive_mutex g_vrRenderScalePresentationWorkMutex;
std::atomic<uint64_t> g_vrSubmitPairBoundarySequence{ 0 }, g_openVRSubmitCycleState{ 20 };
uint32_t observedThread = 1, nativeDepth = 0, returnedEyes = 0;
uint64_t g_neuralSubmitPairBoundaryToken = 0;
uint32_t GetCurrentThreadId() { return observedThread; }
namespace globals
{
	struct State
	{
		uint32_t frameCount = 100;
	} currentState;
	State* state = &currentState;
	namespace features
	{
		struct Upscaling
		{
			uint32_t calls = 0, neuralBegins = 0, neuralEnds = 0;
			uint32_t startupCalls = 0;
			bool IsVRStartupMainMenuRenderStateActive() const { return true; }
			void ServiceVRRenderScaleStartupAtFrameBoundary()
			{
				ValidateRelatchBoundary();
				++startupCalls;
			}
			uint64_t activeNeuralBoundary = 0;
			bool neuralEnabled = true, invalidNeuralEnd = false;
			bool IsNeuralRenderingRequested() const { return neuralEnabled; }
			uint64_t BeginNeuralSubmitPairBoundary(uint64_t cycle, uintptr_t texture, vr::EVRSubmitFlags flags)
			{
				if (nativeDepth != 0 || !g_vrSubmitPairBoundaryState.active || !texture ||
					cycle != g_vrSubmitPairBoundaryState.compositorCycle || flags != vr::Submit_Default)
					throw std::runtime_error("NR boundary must follow the native outer-pair proof");
				++neuralBegins;
				return activeNeuralBoundary = neuralBegins + 100;
			}
			void EndNeuralSubmitPairBoundary(uint64_t token) noexcept
			{
				if (!token)
					return;
				invalidNeuralEnd |= nativeDepth != 0 || token != activeNeuralBoundary;
				++neuralEnds;
				activeNeuralBoundary = 0;
			}
			void ValidateRelatchBoundary()
			{
				if (nativeDepth != 0 || returnedEyes < 2 || g_vrSubmitPairBoundaryState.active ||
					activeNeuralBoundary != 0 || g_vrRelatchPairCompletion.identity.token != 0)
					throw std::runtime_error("Relatch ran before native/eye return or before boundary ownership was cleared");
			}
			void ServiceVRRenderScaleRelatchAtFrameBoundary()
			{
				ValidateRelatchBoundary();
				++calls;
			}
		} upscaling;
		struct RenderDoc
		{
			uint32_t completions = 0;
			void CompleteVRFrameCapture(uint64_t cycle)
			{
				if (nativeDepth != 0 || returnedEyes < 2 || upscaling.activeNeuralBoundary != 0 ||
					upscaling.calls != 0 || !g_vrSubmitPairBoundaryState.active ||
					g_vrRelatchPairCompletion.completedEyeMask != 0x3u ||
					g_vrRelatchPairCompletion.ambiguousCompletion ||
					cycle != g_vrSubmitPairBoundaryState.compositorCycle ||
					cycle != (g_openVRSubmitCycleState.load() >> 1u))
					throw std::runtime_error("Capture completion must follow the completed outer pair before relatch service");
				++completions;
			}
		} renderDoc;
	}
}

#include "vr_relatch_native_boundary_under_test.h"

static_assert(std::is_same_v<decltype(BSOpenVR_Submit::thunk), void(RE::BSOpenVR*, ID3D11Texture2D*)>);

namespace
{
	enum class Scenario
	{
		Complete,
		Missing,
		Duplicate,
		InvalidEye,
		NestedOnly,
		NestedThenComplete,
		DeepNestedThenComplete,
		NestedThrowThenComplete,
		ChangedFrame,
		ChangedThread,
		ChangedCycle,
		NullTexture,
		NullOuterThenNested,
		ThrowingNative
	};
	Scenario scenario = Scenario::Complete;
	RE::BSOpenVR nativeInstance;
	ID3D11Texture2D texture;
	struct NativeFailure : std::runtime_error
	{
		NativeFailure() : std::runtime_error("injected native failure") {}
	};
	void ReturnedEye(uint32_t eEye, ID3D11Texture2D* a_texture)
	{
		const vr::Texture_t descriptor{ a_texture, vr::TextureType_DirectX, vr::ColorSpace_Gamma };
		const auto observation = VRSubmitInputFreshnessPolicy::ObserveNestedSubmit(
			g_vrSubmitPairBoundaryState, &descriptor, g_openVRSubmitCycleState.load() >> 1u,
			globals::state->frameCount, GetCurrentThreadId(), vr::Submit_Default);
		const auto expectedRejection = nativeDepth == 1 && a_texture ?
		                                   VRSubmitInputFreshnessPolicy::OuterBoundaryRejection::None :
		                                   VRSubmitInputFreshnessPolicy::OuterBoundaryRejection::MissingBoundary;
		if (VRSubmitInputFreshnessPolicy::ResolveOuterBoundaryRejection(observation) != expectedRejection)
			throw std::runtime_error("Native raw texture did not produce the expected nested submit identity");
#include "vr_relatch_native_eye_completion_under_test.h"
		++returnedEyes;
	}

	void NativeSubmit(RE::BSOpenVR* a_this, ID3D11Texture2D* a_texture)
	{
		++nativeDepth;
		const SKSE::stl::scope_exit leaveNative([&]() { --nativeDepth; });
		const bool nullOuter = nativeDepth == 1 &&
		                       (scenario == Scenario::NullTexture || scenario == Scenario::NullOuterThenNested);
		if (a_this != &nativeInstance || a_texture != (nullOuter ? nullptr : &texture))
			throw std::runtime_error("Native submit did not receive the original instance and raw texture");
		const bool expectNeuralBoundary = nativeDepth == 1 && a_texture && globals::features::upscaling.neuralEnabled;
		if ((g_neuralSubmitPairBoundaryToken != 0) != expectNeuralBoundary)
			throw std::runtime_error("NR token escaped its enabled non-nested native scope");
		if (scenario == Scenario::ThrowingNative ||
			(scenario == Scenario::NestedThrowThenComplete && nativeDepth == 2))
			throw NativeFailure();
		if (nativeDepth != 1 || (scenario != Scenario::NestedOnly && scenario != Scenario::NullOuterThenNested))
			ReturnedEye(0, a_texture);
		if ((nativeDepth == 1 && (scenario == Scenario::NestedOnly || scenario == Scenario::NestedThenComplete ||
									 scenario == Scenario::NestedThrowThenComplete || scenario == Scenario::NullOuterThenNested)) ||
			(scenario == Scenario::DeepNestedThenComplete && nativeDepth < 3)) {
			const auto savedBoundary = g_vrSubmitPairBoundaryState;
			const auto savedCompletion = g_vrRelatchPairCompletion;
			const auto savedNeuralBoundary = g_neuralSubmitPairBoundaryToken;
			bool caught = false;
			try {
				BSOpenVR_Submit::thunk(&nativeInstance, &texture);
			} catch (const NativeFailure&) {
				if (scenario != Scenario::NestedThrowThenComplete)
					throw;
				caught = true;
			}
			if (caught != (scenario == Scenario::NestedThrowThenComplete) ||
				g_neuralSubmitPairBoundaryToken != savedNeuralBoundary ||
				g_vrSubmitPairBoundaryState.active != savedBoundary.active ||
				g_vrSubmitPairBoundaryState.token != savedBoundary.token ||
				g_vrRelatchPairCompletion.identity.token != savedCompletion.identity.token ||
				g_vrRelatchPairCompletion.completedEyeMask != savedCompletion.completedEyeMask)
				throw std::runtime_error("Nested native call failed to preserve outer ownership");
			if (globals::features::upscaling.calls != 0)
				throw std::runtime_error("Nested submit independently serviced the outer relatch");
			if (scenario == Scenario::NestedOnly || scenario == Scenario::NullOuterThenNested)
				return;
		}
		if (scenario == Scenario::Duplicate)
			ReturnedEye(0, a_texture);
		if (scenario == Scenario::InvalidEye)
			ReturnedEye(2, a_texture);
		if (scenario != Scenario::Missing)
			ReturnedEye(1, a_texture);
		if (scenario == Scenario::ChangedFrame)
			++globals::state->frameCount;
		if (scenario == Scenario::ChangedThread)
			++observedThread;
		if (scenario == Scenario::ChangedCycle)
			g_openVRSubmitCycleState += 2;
	}

	void Require(bool a_condition, const char* a_message)
	{
		if (!a_condition)
			throw std::runtime_error(a_message);
	}

	void NativePairOwnsOnePostReturnService()
	{
		for (const auto sample : { Scenario::Complete, Scenario::Missing, Scenario::Duplicate, Scenario::InvalidEye,
				 Scenario::NestedOnly, Scenario::NestedThenComplete, Scenario::DeepNestedThenComplete, Scenario::NestedThrowThenComplete,
				 Scenario::ChangedFrame, Scenario::ChangedThread, Scenario::ChangedCycle, Scenario::NullTexture, Scenario::NullOuterThenNested }) {
			scenario = sample;
			g_vrSubmitPairBoundaryState = {};
			g_vrRelatchPairCompletion = {};
			globals::features::upscaling = {};
			globals::features::renderDoc = {};
			g_neuralSubmitPairBoundaryToken = 700;
			globals::state->frameCount = 100;
			g_openVRSubmitCycleState = 20;
			observedThread = 1;
			returnedEyes = 0;
			BSOpenVR_Submit::thunk(&nativeInstance,
				(sample == Scenario::NullTexture || sample == Scenario::NullOuterThenNested) ? nullptr : &texture);
			const bool complete = sample == Scenario::Complete || sample == Scenario::NestedThenComplete ||
			                      sample == Scenario::DeepNestedThenComplete || sample == Scenario::NestedThrowThenComplete;
			Require(globals::features::upscaling.calls == (complete ? 1u : 0u),
				"Native callback service did not match the exact completed, unchanged outer stereo owner");
			Require(globals::features::upscaling.startupCalls == (complete ? 1u : 0u),
				"Startup preparation escaped the completed stereo boundary");
			Require(globals::features::renderDoc.completions == (complete ? 1u : 0u),
				"Capture completion did not match the exact completed, unchanged outer stereo owner");
			Require(!g_vrSubmitPairBoundaryState.active && g_vrRelatchPairCompletion.identity.token == 0 && nativeDepth == 0,
				"Native submit failed to restore the previous boundary state");
			const auto& nr = globals::features::upscaling;
			const bool hasTexture = sample != Scenario::NullTexture && sample != Scenario::NullOuterThenNested;
			Require(nr.neuralBegins == (hasTexture ? 1u : 0u) && nr.neuralEnds == nr.neuralBegins &&
						!nr.invalidNeuralEnd && nr.activeNeuralBoundary == 0 && g_neuralSubmitPairBoundaryToken == 700,
				"NR did not release and restore exactly one outer pair scope");
		}
	}

	void NativeFailureClearsOwnership()
	{
		scenario = Scenario::ThrowingNative;
		g_vrSubmitPairBoundaryState = {};
		g_vrRelatchPairCompletion = {};
		globals::features::upscaling = {};
		globals::features::renderDoc = {};
		g_neuralSubmitPairBoundaryToken = 700;
		bool caught = false;
		try {
			BSOpenVR_Submit::thunk(&nativeInstance, &texture);
		} catch (const NativeFailure&) {
			caught = true;
		}
		Require(caught && nativeDepth == 0 && globals::features::upscaling.calls == 0 &&
					globals::features::renderDoc.completions == 0 &&
					!g_vrSubmitPairBoundaryState.active && g_vrSubmitPairBoundaryState.token == 0 &&
					g_vrRelatchPairCompletion.identity.token == 0 && g_vrRelatchPairCompletion.completedEyeMask == 0,
			"A throwing native call leaked its boundary ownership");
		const auto& nr = globals::features::upscaling;
		Require(nr.neuralBegins == 1 && nr.neuralEnds == 1 && !nr.invalidNeuralEnd &&
					nr.activeNeuralBoundary == 0 && g_neuralSubmitPairBoundaryToken == 700,
			"A throwing native call leaked its NR ownership");
	}

	void DisabledNeuralPreservesNativePair()
	{
		scenario = Scenario::Complete;
		g_vrSubmitPairBoundaryState = {};
		g_vrRelatchPairCompletion = {};
		globals::features::upscaling = {};
		globals::features::renderDoc = {};
		globals::features::upscaling.neuralEnabled = false;
		g_neuralSubmitPairBoundaryToken = 700;
		returnedEyes = 0;
		BSOpenVR_Submit::thunk(&nativeInstance, &texture);
		const auto& nr = globals::features::upscaling;
		Require(nr.calls == 1 && globals::features::renderDoc.completions == 1 &&
					nr.neuralBegins == 0 && nr.neuralEnds == 0 &&
					g_neuralSubmitPairBoundaryToken == 700,
			"Disabled NR changed native pair service or created NR boundary work");
	}
}

int main()
{
	BSOpenVR_Submit::func.callback = NativeSubmit;
	try {
		NativeFailureClearsOwnership();
		NativePairOwnsOnePostReturnService();
		DisabledNeuralPreservesNativePair();
	} catch (const std::exception& error) {
		std::fprintf(stderr, "%s\n", error.what());
		return 1;
	}
}
