#pragma once

#include <cstdint>
#include <nlohmann/json_fwd.hpp>
#include <utility>

namespace LightLimitFixDetail::SunShadowReuse
{
	namespace detail
	{
		struct DrainState
		{
			bool active = false;
			const void* texture = nullptr;
			std::uint32_t slice = 0;
		};
		inline thread_local DrainState drainState;
	}
	/** Native batch traversal continues while a retained map rejects its caster draws. */
	inline bool Draining() noexcept { return detail::drainState.active; }
	/** Protect only the retained destination slice during the synchronous native drain. */
	inline bool RetainCopyDestination(const void* texture, std::uint32_t slice) noexcept
	{
		const auto& state = detail::drainState;
		return state.active && state.texture && state.texture == texture && state.slice == slice;
	}
	/** Restore the native clear flag and any enclosing drain on every exit path. */
	class DrainScope
	{
	public:
		DrainScope(bool& clear, const void* texture, std::uint32_t slice) noexcept :
			clearFlag(clear), previousClear(std::exchange(clear, false)),
			previousState(std::exchange(detail::drainState, { true, texture, slice })) {}
		~DrainScope()
		{
			clearFlag = previousClear;
			detail::drainState = previousState;
		}
		DrainScope(const DrainScope&) = delete;
		DrainScope& operator=(const DrainScope&) = delete;

	private:
		bool& clearFlag;
		bool previousClear;
		detail::DrainState previousState;
	};
	/** Publish completion of all native pass-call hooks before enabling map reuse. */
	void NotifyDrawHooksInstalled();
	/** Install optional native cascade hooks after plugin conflict detection. */
	void Install();
	/** Install the VR eye-copy guard when the renderer is available and invalidate resource history. */
	void SetupResources();
	/** Publish the frame's request; loading, disabled LLF and invalid intervals force ordinary rendering. */
	void Update(int interval, bool enabled);
	/** Draw the independently available redraw interval within LLF shadow culling. */
	void DrawSettings(int& interval);
	/** Inspect availability and requested state without starting a capture. */
	nlohmann::json Status();
}
