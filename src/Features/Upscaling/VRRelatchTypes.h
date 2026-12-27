#pragma once

#include <cstdint>

namespace VRVendorRelatchPolicy
{
	enum class PostLoadVendorTeardownPhase : std::uint8_t
	{
		Idle,
		Draining,
		Released
	};

	enum class PostMutationProgressPhase : std::uint8_t
	{
		None,
		MutationEntered,
		TableChanged,
		EmergencyRecoveryRequested,
		RecoveryResourcesReady,
		EmergencyCreatorClaimed,
		EngineTargetsReconciled,
		ContractPublished,
		PresentationStabilizing
	};

	enum class StartupNativeFallbackControlAction : std::uint8_t
	{
		PassThrough,
		Reject,
		ResolveDisabled,
		ResolveRetry
	};
}
