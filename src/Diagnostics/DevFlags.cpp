#include "Diagnostics/DevFlags.h"

#ifdef DEVBENCH_BRIDGE_ENABLED

#	include <mutex>
#	include <spdlog/spdlog.h>
#	include <stdexcept>

namespace CSX::Diagnostics::DevFlags
{
	namespace
	{
		using Storage = std::map<std::string, std::atomic<bool>, std::less<>>;
		struct Registry
		{
			std::mutex mutex;
			Storage flags;
		};
		std::atomic<std::uint64_t> bindingFailures{ 0 };
		const std::atomic<bool> disabled{ false };

		Registry& GetRegistry()
		{
			static Registry registry;
			return registry;
		}

		void ReportBindingFailure(const char* reason) noexcept
		{
			bindingFailures.fetch_add(1, std::memory_order_relaxed);
			try {
				spdlog::error("[DevFlags] binding disabled for this callsite: {}", reason);
			} catch (...) {
				// The tool still exposes failed bindings if the logger cannot allocate.
				bindingFailures.fetch_add(1, std::memory_order_relaxed);
			}
		}
	}

	bool IsValidName(std::string_view name) noexcept
	{
		if (name.empty() || name.size() > MaxNameLength)
			return false;
		for (const char c : name)
			if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-'))
				return false;
		return true;
	}

	const std::atomic<bool>& Bind(std::string_view name) noexcept
	{
		try {
			if (!IsValidName(name))
				throw std::invalid_argument("invalid name");
			auto& registry = GetRegistry();
			std::scoped_lock lock(registry.mutex);
			if (const auto found = registry.flags.find(name); found != registry.flags.end())
				return found->second;
			if (registry.flags.size() == MaxFlags)
				throw std::length_error("registry capacity reached; restart to reclaim names");
			return registry.flags.try_emplace(std::string(name), false).first->second;
		} catch (const std::exception& error) {
			ReportBindingFailure(error.what());
		} catch (...) {
			ReportBindingFailure("unknown registry error");
		}
		return disabled;
	}

	void Set(const Values& values)
	{
		if (values.size() > MaxFlags)
			throw std::length_error("flags exceeds 256 entries");
		for (const auto& [name, value] : values)
			if (!IsValidName(name))
				throw std::invalid_argument("flag names must contain 1..128 ASCII letters, digits, underscores, dots or hyphens");
		auto& registry = GetRegistry();
		std::scoped_lock lock(registry.mutex);
		std::size_t added = 0;
		for (const auto& [name, value] : values)
			added += !registry.flags.contains(name);
		if (added > MaxFlags - registry.flags.size())
			throw std::length_error("registry capacity reached; restart to reclaim names");

		// Allocate off-registry first; merging string-keyed nodes preserves every cached reference.
		Storage additions;
		for (const auto& [name, value] : values)
			if (!registry.flags.contains(name))
				additions.try_emplace(name, false);
		registry.flags.merge(additions);
		for (const auto& [name, value] : values)
			registry.flags.find(name)->second.store(value, std::memory_order_relaxed);
	}

	Values List()
	{
		auto& registry = GetRegistry();
		std::scoped_lock lock(registry.mutex);
		Values values;
		for (const auto& [name, value] : registry.flags)
			values.emplace(name, value.load(std::memory_order_relaxed));
		return values;
	}

	void Reset()
	{
		auto& registry = GetRegistry();
		std::scoped_lock lock(registry.mutex);
		for (auto& [name, value] : registry.flags)
			value.store(false, std::memory_order_relaxed);
	}

	std::uint64_t BindingFailures() noexcept
	{
		return bindingFailures.load(std::memory_order_relaxed);
	}
}

#endif
