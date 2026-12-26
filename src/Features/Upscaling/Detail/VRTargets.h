#pragma once
#include "Deferred.h"
#include "Features/Upscaling/Detail/VRLoading.h"

#include "Features/Upscaling.h"
#include "State.h"
#include "Utils/D3D.h"
#include "Utils/Game.h"
#include <array>
#include <cstdint>
#include <string>

namespace UpscalingDetail
{
	inline constexpr std::array<RE::RENDER_TARGETS::RENDER_TARGET, 5> kVRNativeLayoutSubmitProtectedTargets{
		RE::RENDER_TARGETS::kPROJECTEDMENU,
		RE::RENDER_TARGETS::kHUDMENU,
		RE::RENDER_TARGETS::kFADERUI,
		RE::RENDER_TARGETS::kTEMPORAL_AA_UI_ACCUMULATION_1,
		RE::RENDER_TARGETS::kTEMPORAL_AA_UI_ACCUMULATION_2,
	};

	inline constexpr std::array<RE::RENDER_TARGETS::RENDER_TARGET, 1> kVRObservedMenuPresentationSeedTargets{
		RE::RENDER_TARGETS::kPROJECTEDMENU,
	};

	inline constexpr std::array<RE::RENDER_TARGETS::RENDER_TARGET, 2> kVRObservedMenuPresentationFollowTargets{
		RE::RENDER_TARGETS::kPROJECTEDMENU,
		RE::RENDER_TARGETS::kHUDMENU,
	};

	inline constexpr std::array<RE::RENDER_TARGETS::RENDER_TARGET, 2> kVRKnownGameMenuFinalCompositeTargets{
		RE::RENDER_TARGETS::kPROJECTEDMENU,
		RE::RENDER_TARGETS::kHUDMENU,
	};

	inline constexpr std::array<RE::RENDER_TARGETS::RENDER_TARGET, 2> kVRMenuWorldUIFinalCompositeTargets{
		RE::RENDER_TARGETS::kWORLDUI0,
		RE::RENDER_TARGETS::kWORLDUI1,
	};

	inline constexpr std::array<RE::RENDER_TARGETS::RENDER_TARGET, 0> kSubmittedVRPresentationTargets{};

	inline constexpr std::array<RE::RENDER_TARGETS::RENDER_TARGET, 2> kVRRenderScaleDisplaySizedTargets{
		RE::RENDER_TARGETS::kIMAGESPACE_TEMP_COPY,
		RE::RENDER_TARGETS::kIMAGESPACE_TEMP_COPY2,
	};

	inline constexpr std::array<RE::RENDER_TARGETS::RENDER_TARGET, 12> kVRRenderScaleEngineSizedTargets{
		RE::RENDER_TARGETS::kMAIN,
		RE::RENDER_TARGETS::kMAIN_COPY,
		RE::RENDER_TARGETS::kMAIN_ONLY_ALPHA,
		RE::RENDER_TARGETS::kNORMAL_TAAMASK_SSRMASK,
		RE::RENDER_TARGETS::kNORMAL_TAAMASK_SSRMASK_SWAP,
		RE::RENDER_TARGETS::kMOTION_VECTOR,
		RE::RENDER_TARGETS::kREFRACTION_NORMALS,
		RE::RENDER_TARGETS::kTEMPORAL_AA_ACCUMULATION_1,
		RE::RENDER_TARGETS::kTEMPORAL_AA_ACCUMULATION_2,
		RE::RENDER_TARGETS::kTEMPORAL_AA_MASK,
		RE::RENDER_TARGETS::kTEMPORAL_AA_WATER_1,
		RE::RENDER_TARGETS::kTEMPORAL_AA_WATER_2,
	};

	inline constexpr std::array<RE::RENDER_TARGETS::RENDER_TARGET, 8> kVRRenderScaleDeferredTargets{
		ALBEDO,
		SPECULAR,
		REFLECTANCE,
		NORMALROUGHNESS,
		MASKS,
		MASKS2,
		RE::RENDER_TARGETS::kWATER_1,
		RE::RENDER_TARGETS::kWATER_2,
	};

	inline constexpr std::size_t kVRRenderScaleFramebufferProbeIndex = kVRRenderScaleEngineSizedTargets.size();
	inline constexpr std::size_t kVRRenderScaleDepthMainProbeIndex = kVRRenderScaleFramebufferProbeIndex + 1u;
	inline constexpr std::size_t kVRRenderScaleDepthCopyProbeIndex = kVRRenderScaleDepthMainProbeIndex + 1u;
	inline constexpr std::size_t kVRRenderScaleUnderwaterProbeIndex = kVRRenderScaleDepthCopyProbeIndex + 1u;
	inline constexpr std::size_t kVRRenderScaleDisplayProbeIndex = kVRRenderScaleUnderwaterProbeIndex + 1u;
	static_assert(kVRRenderScaleDisplayProbeIndex + kVRRenderScaleDisplaySizedTargets.size() <= 64u);
	inline constexpr uint64_t kVRRenderScaleDisplaySizedTargetProbeMask =
		((1ull << kVRRenderScaleDisplaySizedTargets.size()) - 1ull) << kVRRenderScaleDisplayProbeIndex;
	inline constexpr uint64_t kVRRenderScaleDeferredPublicationTargetMask =
		(1ull << kVRRenderScaleUnderwaterProbeIndex) |
		kVRRenderScaleDisplaySizedTargetProbeMask;

	struct VREngineOutputSlotSnapshot
	{
		void* address = nullptr;
		void* previous = nullptr;
		IUnknown* provenReference = nullptr;
		uint32_t provenanceIndex = 0;
		void* (*read)(void*) noexcept = nullptr;
		void (*write)(void*, void*) noexcept = nullptr;
	};

	struct VREngineTargetGenerationSnapshot
	{
		bool supported = false;
		bool valid = false;
		void* renderer = nullptr;
		ID3D11Device* device = nullptr;
		uint32_t capturedPointerCount = 0;
		uint32_t aliasedPointerCount = 0;
		uint32_t provenPointerCount = 0;
		std::vector<VREngineOutputSlotSnapshot> slots;
	};

	struct VREngineTargetGenerationDelta
	{
		bool supported = false;
		uint32_t capturedPointerCount = 0;
		uint32_t aliasedPointerCount = 0;
		uint32_t provenPointerCount = 0;
		uint32_t retainedUnprovenPointerCount = 0;
		uint32_t replacedPointerCount = 0;
		uint32_t poisonReferenceCount = 0;
		uint32_t restoredPointerCount = 0;
		std::vector<winrt::com_ptr<IUnknown>> resources;
	};

	struct VRRenderScaleCommonTargetReclaimResult
	{
		HRESULT result = S_OK;
		uint64_t unsafeMask = 0;
		uint32_t requestedCount = 0;
		uint32_t discardedCount = 0;
		uint32_t notCommittedCount = 0;

		[[nodiscard]] bool Safe() const noexcept
		{
			return SUCCEEDED(result) && unsafeMask == 0;
		}
	};

	struct VREngineTargetRecreateCheckpointContext
	{
		Upscaling* upscaling = nullptr;
		VREngineTargetGenerationSnapshot* snapshot = nullptr;
		VREngineTargetGenerationDelta* delta = nullptr;
		uint64_t transitionEpoch = 0;
		uint64_t recoveryEpoch = 0;
		Upscaling::VRRenderScaleMemoryTrimReason trimReason =
			Upscaling::VRRenderScaleMemoryTrimReason::None;
		Upscaling::VRRenderScaleCommonTargetOffer offer{};
		VRRenderScaleCommonTargetReclaimResult reclaim{};
		bool releaseDeferredTargetsForRelief = false;
		bool captured = false;
		bool physicalBoundaryEntered = false;
		bool reached = false;
		bool reconciled = false;
		bool poisonTrackingFailed = false;
		bool resourcesSafeForRecoverySetup = false;
		bool generationComplete = false;
		bool recoverySetupCompleted = false;
		std::unique_lock<std::mutex> loadingGateLock{};
		std::unique_lock<std::mutex> loadingSerialLock{};
		// Clear the borrowed owner before its lock is released or destroyed.
		std::optional<ScopedVRLoadingSerialReadOwner> loadingSerialReadOwner{};

		void ReleaseLoadingBoundaryOwnership() noexcept
		{
			loadingSerialReadOwner.reset();
			if (loadingSerialLock.owns_lock())
				loadingSerialLock.unlock();
			if (loadingGateLock.owns_lock())
				loadingGateLock.unlock();
		}
	};

	bool HasLiveVRRenderScalePoisonedOfferedResources(
		const Upscaling& a_upscaling) noexcept;

	void InvalidateVREngineTargetOwnershipProvenance(Upscaling& a_upscaling) noexcept;

	void CaptureVREngineTargetGenerationPreparation(void* a_context);

	void MarkVREngineTargetGenerationMutationEntered(void* a_context);

	bool ReconcileVREngineTargetGenerationCheckpoint(
		void* a_context,
		bool a_reclaimAll) noexcept;

	bool VRRenderScaleRelatchSignatureEquals(
		const Upscaling::VRRenderScaleRelatchSignature& a_lhs,
		const Upscaling::VRRenderScaleRelatchSignature& a_rhs);

	void ClearVRRenderScaleRelatchSignature(Upscaling::VRRenderScaleRelatchSignature& a_signature);

	struct VRRenderScaleRenderTargetDimensionProbe
	{
		uint64_t missingMask = 0;
		uint64_t requiredMissingMask = 0;
		uint64_t dimensionMismatchMask = 0;

		bool MatchesReusableLayout() const
		{
			return requiredMissingMask == 0 && dimensionMismatchMask == 0;
		}

		uint64_t PublicationBlockingMismatchMask() const
		{
			return dimensionMismatchMask & ~kVRRenderScaleDeferredPublicationTargetMask;
		}

		bool MatchesPublishableLayout() const
		{
			return requiredMissingMask == 0 && PublicationBlockingMismatchMask() == 0;
		}
	};

	enum class VRRenderScaleStableEvidenceBlocker : uint64_t
	{
		VendorDimensionsChanged = 1ull << 0u,
		BootGenerationMissing = 1ull << 1u,
		StableProfileInvalid = 1ull << 2u,
		StableProfileInactive = 1ull << 3u,
		ProfileGenerationMismatch = 1ull << 4u,
		ProfileMethodMismatch = 1ull << 5u,
		ProfileDimensionsMismatch = 1ull << 6u,
		FidelityInactive = 1ull << 7u,
		BothEyesInvalid = 1ull << 8u,
		FidelityEpochMismatch = 1ull << 9u,
		FidelityGenerationMismatch = 1ull << 10u,
		FidelityMethodMismatch = 1ull << 11u,
		FidelityDimensionsMismatch = 1ull << 12u,
		FidelityMismatchRecorded = 1ull << 13u,
		FidelityEyesMismatch = 1ull << 14u,
		RetirementPending = 1ull << 15u,
		RetirementFencePending = 1ull << 16u,
		RetirementCapacityBlocked = 1ull << 17u,
		PostLoadRecoveryActive = 1ull << 18u,
		StateScreenDimensionsMismatch = 1ull << 19u,
		ResourcePublicationMismatch = 1ull << 20u,
	};

	constexpr uint64_t ToMask(VRRenderScaleStableEvidenceBlocker a_blocker)
	{
		return static_cast<uint64_t>(a_blocker);
	}

	std::vector<std::string> GetVRRenderScaleRenderTargetProbeNames(uint64_t a_mask);

	std::vector<std::string> GetVRRenderScaleStableEvidenceBlockerNames(uint64_t a_mask);

	bool IsVRRenderScaleDisplaySizedTarget(RE::RENDER_TARGETS::RENDER_TARGET a_target);

	bool IsVRRenderScaleEngineSizedTarget(RE::RENDER_TARGETS::RENDER_TARGET a_target);

	bool IsVRPresentationRenderTargetTexture(ID3D11Texture2D* a_texture);

	template <size_t N>
	bool IsRenderTargetTextureInTargets(
		ID3D11Texture2D* a_texture,
		const std::array<RE::RENDER_TARGETS::RENDER_TARGET, N>& a_targets)
	{
		auto renderer = globals::game::renderer;
		if (!a_texture || !renderer)
			return false;

		const auto& renderTargets = renderer->GetRuntimeData().renderTargets;
		const int targetCount = Util::GetRenderTargetCount();
		for (const auto target : a_targets) {
			const auto targetIndex = static_cast<int>(target);
			if (targetIndex < 0 || targetIndex >= targetCount)
				continue;

			if (REX::W32::AsReal(renderTargets[targetIndex].texture) == a_texture || REX::W32::AsReal(renderTargets[targetIndex].textureCopy) == a_texture)
				return true;
		}

		return false;
	}

	bool IsVRNativeLayoutSubmitProtectedRenderTargetTexture(ID3D11Texture2D* a_texture);

	bool IsVRNativeEngineOutputSubmitTexture(ID3D11Texture2D* a_texture);

	bool IsVRFixedVendorOutputSubmitTexture(
		const Upscaling& a_upscaling,
		ID3D11Texture2D* a_texture);

#ifdef DEVBENCH_BRIDGE_ENABLED
	Upscaling::VRRenderScaleBackendKind GetVRRenderScaleBackendFromFSRDispatchPath(
		FidelityFX::RuntimeUpscalerFramePath a_path);
#endif

	bool IsCurrentRenderTargetVRNativeLayoutSubmitProtectedTexture();

	uint32_t ClampPositiveDimension(float a_dimension);

	bool AreVRRenderScaleRenderTargetsSizedForDimensions(float2 a_engineSize, float2 a_displaySize);

	bool DoVRRenderScaleRenderTargetDimensionsMatch(float2 a_engineSize, float2 a_displaySize);

	VRRenderScaleRenderTargetDimensionProbe ProbeVRRenderScaleRenderTargetDimensions(
		float2 a_engineSize,
		float2 a_displaySize);

	bool IsVRRenderScalePhysicalTargetProfileReusable(
		const State* a_state,
		float2 a_engineSize,
		float2 a_displaySize);

	bool IsVRRenderScalePhysicalTargetProfilePublishableLocked(
		const State* a_state,
		float2 a_engineSize,
		float2 a_displaySize);

	bool IsVRRenderScalePhysicalTargetProfilePublishable(
		const State* a_state,
		float2 a_engineSize,
		float2 a_displaySize);
}
