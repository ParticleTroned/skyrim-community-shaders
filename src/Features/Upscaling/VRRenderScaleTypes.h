#pragma once

#include <cstdint>

namespace UpscalingContracts
{
	enum class UpscaleMethod
	{
		kNONE,
		kTAA,
		kFSR,
		kDLSS
	};

	enum class VRRenderScaleTransitionState : uint8_t
	{
		Idle,
		Requested,
		WaitingForSafePoint,
		Preparing,
		Applying,
		Stabilizing,
		Active
	};

	enum class VRRenderScalePhysicalPhase : uint8_t
	{
		None,
		Prepared,
		CreatorEntered,
		TableChanged,
		Reconciled,
		ContractPublished
	};

	enum class VRRenderScalePresentationPhase : uint8_t
	{
		Idle,
		Covered,
		Repairing,
		AwaitingStereo,
		StereoProven,
		QuarantinedFailOpen,
		Released
	};

	struct VRRenderScaleOwnerKey
	{
		uint64_t transitionEpoch = 0;
		uint32_t contractGeneration = 0;
		uint64_t loadingSerial = 0;

		[[nodiscard]] bool IsValid() const noexcept
		{
			return transitionEpoch != 0;
		}
	};

	enum class VRUpscalingTransitionOrigin : uint8_t
	{
		CSMenu,
		VRAPI,  // Legacy external API entrypoints remain separate from direct CSX menu changes.
		RecoveryRelatch,
		PostLoadSync
	};

	enum class VRRenderScaleBackendKind : uint8_t
	{
		None,
		DLSS,
		FSRHost,
		FSRRuntime,
		FSR4Runtime
	};
}
