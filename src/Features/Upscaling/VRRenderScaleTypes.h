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

	enum class DLSSSharpenerMode : uint8_t
	{
		Off,
		RCAS,
		LumaUnsharp
	};

	inline constexpr uint32_t kQualityModeMaxIndex = 6;

	inline constexpr uint32_t kDLSSPresetJ = 0;
	inline constexpr uint32_t kDLSSPresetK = 1;
	inline constexpr uint32_t kDLSSPresetL = 2;
	inline constexpr uint32_t kDLSSPresetM = 3;
	inline constexpr uint32_t kDLSSPresetF = 4;
	inline constexpr uint32_t kDLSSPresetE = 5;
	inline constexpr uint32_t kDLSSPresetMaxIndex = kDLSSPresetE;

	inline constexpr uint32_t kFsr4RuntimeSelectionSchemaVersion = 2;

	inline constexpr uint32_t kDLSSSharpenerModeMaxIndex = 2;

	[[nodiscard]] constexpr uint32_t ClampDLSSPresetUInt(uint32_t preset) noexcept
	{
		return preset <= kDLSSPresetMaxIndex ? preset : kDLSSPresetMaxIndex;
	}
}
