#pragma once

#include "Features/Upscaling.h"
#include "State.h"
#include "Utils/ComIdentity.h"
#include <cstdint>

namespace UpscalingDetail
{
	bool IsVRMenuDisplayResolutionPassActive() noexcept;

	bool AreVRMenuBridgeScopesClosed() noexcept;

	bool ShouldEmitUpscalingDiagLogs();

	std::uintptr_t GetCOMIdentityAddress(IUnknown* a_object);

	bool IsVRSubmitStageUnderwaterMaskRefreshRelevant(const State* a_state);

	bool UnderwaterMaskUpscaleVariantUsesNoHMDStencil(Upscaling::UnderwaterMaskUpscaleVariant a_variant);

	bool UnderwaterMaskUpscaleVariantUsesRawSceneDepth(Upscaling::UnderwaterMaskUpscaleVariant a_variant);

	bool UnderwaterMaskUpscaleVariantUsesDynamicSceneDepth(Upscaling::UnderwaterMaskUpscaleVariant a_variant);

	bool IsVRMenuPresentationContextActive();

	bool IsSkyrimMenuPresentationContextActive(RE::UI* a_ui, bool a_ignoreDialogue = false);

	bool IsKnownGameMenuContextActive(bool a_ignoreDialogue = false);

	bool IsCommunityShadersMenuOpen();

	bool IsNeuralRenderingHardMenuBlocked(
		const Upscaling& a_upscaling,
		const State* a_state);

	bool IsExplicitVRMenuPresentationContextActive();

	void RefreshVRMenuBridgeTraceState(const State* a_state);

	bool IsGameMenuContextActive();

	bool IsVRMenuPresentationTraceActive();

	void ServiceVRMenuPresentationTraceRaceSexPreRoll();
}

bool TryInstallVRMenuBridgeHigherCallHook();
bool TryInstallVRMenuBridgeDirectDrawHook();
