#pragma once

#ifdef DEVBENCH_BRIDGE_ENABLED

#	include <atomic>
#	include <cstddef>
#	include <cstdint>
#	include <functional>
#	include <map>
#	include <string>
#	include <string_view>

/** @brief Session-only independent developer switches, not synchronization for shared settings or ownership. */
namespace CSX::Diagnostics::DevFlags
{
	inline constexpr std::size_t MaxFlags = 256;
	inline constexpr std::size_t MaxNameLength = 128;
	using Values = std::map<std::string, bool, std::less<>>;

	/** @brief Accept 1..128 ASCII letters, digits, underscores, dots or hyphens. */
	bool IsValidName(std::string_view name) noexcept;
	/** @brief Bind once to stable false-initialized storage; failure is reported and binds permanently false. */
	const std::atomic<bool>& Bind(std::string_view name) noexcept;
	/** @brief Validate and allocate the entire batch before changing any flags; readers observe independent values. */
	void Set(const Values& values);
	/** @brief Copy all known flags in name order. */
	Values List();
	/** @brief Turn all known flags off without invalidating bindings or reclaiming names. */
	void Reset();
	/** @brief Number of failed bindings, retained until process exit, including logging failures. */
	std::uint64_t BindingFailures() noexcept;
	/** @brief Register the developer tool when its host is ready. */
	void InstallDevBench();
}

/** @brief Use a fixed name per callsite; warm reads use a cached binding and one relaxed atomic load. */
#	define DEV_FLAG(name) ([]() -> const std::atomic<bool>& { static const auto& flag = CSX::Diagnostics::DevFlags::Bind(name); return flag; }().load(std::memory_order_relaxed))

#else

// Production has no registry, name evaluation, static binding or atomic load.
#	define DEV_FLAG(name) (false)

#endif
