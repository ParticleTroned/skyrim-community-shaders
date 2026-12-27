#pragma once

#include "VRRenderScaleTypes.h"
#include <array>
#include <cstddef>
#include <cstdint>

namespace UpscalingContracts
{
#ifdef DEVBENCH_BRIDGE_ENABLED
	inline constexpr std::size_t
		kVRRenderScalePreparationEventRetentionCapacity = 512;

	enum class VRRenderScalePreparationEventType : uint8_t
	{
		RequestQueued,
		AdmissionCheck,
		EarlyExit,
		ShaderCacheBusyWait,
		SSSRaymarchPrewarm,
		SSGIPrewarm,
		DLSSPreparation,
		FSRPreparation,
		FSR4Preparation,
		D3DObjectCreation,
		TotalPreparation,
		RequestToPrepared,
		PreparedToCreator
	};

	enum class VRRenderScalePreparationOutcome : uint8_t
	{
		Observed,
		Eligible,
		Busy,
		Ready,
		NotNeeded,
		Failed,
		Superseded,
		DeviceChanged,
		Cancelled,
		ProtectedFallback
	};

	enum class VRRenderScalePreparationReason : uint64_t
	{
		None = 0,
		InactiveRequest = 1ull << 0,
		WrongOrigin = 1ull << 1,
		MethodIneligible = 1ull << 2,
		RenderScaleDisabled = 1ull << 3,
		QualityIneligible = 1ull << 4,
		MissingDevice = 1ull << 5,
		InvalidDimensions = 1ull << 6,
		DeviceLost = 1ull << 7,
		PostLoadReset = 1ull << 8,
		ProviderReset = 1ull << 9,
		ShaderCacheBusy = 1ull << 10,
		AlreadyAttempted = 1ull << 11,
		MemoryUnavailable = 1ull << 12,
		Superseded = 1ull << 13,
		DeviceChanged = 1ull << 14,
		ShaderFailure = 1ull << 15,
		ProviderFailure = 1ull << 16,
		NonDirectEdit = 1ull << 17
	};

	struct VRRenderScalePreparationEvent
	{
		uint64_t sequence = 0;
		uint64_t sessionID = 0;
		uint64_t requestID = 0;
		uint64_t transitionEpoch = 0;
		uint64_t optionsGeneration = 0;
		uint64_t shaderDefinesGeneration = 0;
		uintptr_t deviceIdentity = 0;
		uint32_t frame = 0;
		uint32_t lastFrame = 0;
		uint32_t occurrences = 1;
		UpscaleMethod method = UpscaleMethod::kNONE;
		uint32_t qualityMode = 0;
		uint32_t dlssPreset = kDLSSPresetK;
		uint32_t renderEyeWidth = 0;
		uint32_t renderEyeHeight = 0;
		uint32_t displayEyeWidth = 0;
		uint32_t displayEyeHeight = 0;
		bool fsr4RuntimeEnabled = false;
		VRRenderScalePreparationEventType type =
			VRRenderScalePreparationEventType::AdmissionCheck;
		VRRenderScalePreparationOutcome outcome =
			VRRenderScalePreparationOutcome::Observed;
		uint64_t reasonMask = 0;
		uint64_t beginQpc = 0;
		uint64_t endQpc = 0;
		uint64_t durationQpcTicks = 0;
		uint64_t bytecodeCompilationQpcTicks = 0;
		uint64_t d3dObjectCreationQpcTicks = 0;
	};

	struct VRRenderScalePreparationTelemetrySnapshot
	{
		bool active = false;
		uint64_t sessionID = 0;
		uint64_t qpcFrequency = 0;
		uint64_t nextSequence = 1;
		uint32_t nextIndex = 0;
		uint32_t count = 0;
		uint32_t overwrittenEvents = 0;
		uint32_t coalescedEvents = 0;
		std::array<
			VRRenderScalePreparationEvent,
			kVRRenderScalePreparationEventRetentionCapacity>
			events{};
	};

	struct VRRenderScalePreparationAdmissionSnapshot
	{
		bool observed = false;
		uint64_t sequence = 0;
		uint64_t requestID = 0;
		uint64_t transitionEpoch = 0;
		uint32_t frame = 0;
		VRRenderScalePreparationOutcome outcome =
			VRRenderScalePreparationOutcome::Observed;
		uint64_t reasonMask = 0;
	};
#endif
}
