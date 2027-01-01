#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>

struct Upscaling;
namespace RE
{
	class MenuOpenCloseEvent;
}

namespace UpscalingDetail
{
	struct VRMenuCompositionTargetMatch;

	// This forensic build gate removes inactive callbacks at their call sites.
	inline constexpr bool kEnableVRMenuPresentationTraceDiagnostics = false;
	bool IsVRMenuPresentationTraceActiveImpl();
	inline bool IsVRMenuPresentationTraceActive()
	{
#ifdef DEVBENCH_BRIDGE_ENABLED
		return kEnableVRMenuPresentationTraceDiagnostics && IsVRMenuPresentationTraceActiveImpl();
#else
		return false;
#endif
	}

	// Callbacks are synchronous and borrowed; inactive tracing never invokes them.
	// The implementation contains logging exceptions.
	void WriteVRMenuPresentationTrace(std::string_view a_event, void* a_context,
		std::string (*a_buildDetails)(void*)) noexcept;
	template <class DetailBuilder>
	void LogVRMenuPresentationTraceLazy(std::string_view a_event, DetailBuilder&& a_buildDetails) noexcept
	{
		if (!IsVRMenuPresentationTraceActive())
			return;
		using Builder = std::remove_reference_t<DetailBuilder>;
		WriteVRMenuPresentationTrace(a_event,
			const_cast<void*>(static_cast<const void*>(std::addressof(a_buildDetails))),
			[](void* a_context) { return (*static_cast<Builder*>(a_context))(); });
	}

	bool IsVRMenuBridgeHigherCallActive() noexcept;
	bool AreVRMenuBridgeDrawScopesClosed() noexcept;
	bool IsVRMenuBridgeHigherHookInstalled() noexcept;
	bool AreVRMenuBridgeHooksInstalled() noexcept;
	bool IsVRLoadingMenuEventOpen() noexcept;
	bool IsVRRaceSexMenuEventOpen() noexcept;
	bool IsVRNewGameStartupLoad() noexcept;
	/** True after the first new-game or post-load notification in this session. */
	bool HasVRGameLoadStarted() noexcept;
	bool IsMapMenuContextActive();
	void ClearVRMenuBridgeTraceCache() noexcept;

	void RecordVRMenuTraceEvent(const RE::MenuOpenCloseEvent* a_event);
	void ArmVRMenuTraceFromCurrentMenus();
	void ResetVRMenuTraceForGameLoad(bool a_newGame);
	void RecordVRMenuTraceCompositeResultImpl(std::string_view a_result);
	void RecordVRMenuTraceLayerConsumptionImpl(uint32_t a_eyeIndex, uint32_t a_frame);
	void StartVRMenuPresentationTraceRaceSexPreRoll(uint32_t a_frame);
	void ServiceVRMenuPresentationTraceRaceSexPreRoll();
	void InvalidateVRMenuPresentationTraceLayer(std::string_view a_reason, uint32_t a_frame);
	void RecordVRMenuPresentationTraceLayerStageImpl(const Upscaling& a_upscaling,
		const VRMenuCompositionTargetMatch& a_source,
		const VRMenuCompositionTargetMatch& a_destination, uint32_t a_frame);
	std::string GetVRMenuPresentationTraceScopeDescription();
	inline void RecordVRMenuTraceCompositeResult(std::string_view a_result)
	{
		if (IsVRMenuPresentationTraceActive())
			RecordVRMenuTraceCompositeResultImpl(a_result);
	}
	inline void RecordVRMenuTraceLayerConsumption(uint32_t a_eyeIndex, uint32_t a_frame)
	{
		if (IsVRMenuPresentationTraceActive())
			RecordVRMenuTraceLayerConsumptionImpl(a_eyeIndex, a_frame);
	}
	inline void RecordVRMenuPresentationTraceLayerStage(const Upscaling& a_upscaling,
		const VRMenuCompositionTargetMatch& a_source,
		const VRMenuCompositionTargetMatch& a_destination, uint32_t a_frame)
	{
		if (IsVRMenuPresentationTraceActive())
			RecordVRMenuPresentationTraceLayerStageImpl(a_upscaling, a_source, a_destination, a_frame);
	}

	struct VRMenuDrawInterfaceTrace
	{
		uint32_t session = 0;
		bool active = false;
		bool producer = false;
	};
	VRMenuDrawInterfaceTrace BeginVRMenuDrawInterfaceTraceImpl(int64_t a_argument);
	void EndVRMenuDrawInterfaceTraceImpl(VRMenuDrawInterfaceTrace a_trace, int64_t a_argument);
	inline VRMenuDrawInterfaceTrace BeginVRMenuDrawInterfaceTrace(int64_t a_argument)
	{
		if (!IsVRMenuPresentationTraceActive())
			return {};
		return BeginVRMenuDrawInterfaceTraceImpl(a_argument);
	}
	inline void EndVRMenuDrawInterfaceTrace(VRMenuDrawInterfaceTrace a_trace, int64_t a_argument)
	{
		if (a_trace.active)
			EndVRMenuDrawInterfaceTraceImpl(a_trace, a_argument);
	}
}
