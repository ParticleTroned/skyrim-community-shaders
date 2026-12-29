#pragma once

#include <cstdint>

namespace Util::NvidiaBindingWorkaround
{
	struct Snapshot
	{
		bool compiled{ true }, installed{}, enabled{}, refresh{ true }, locked{};
		const char* reason = "awaiting_device";
		std::uint64_t candidates{}, applied{}, rejected{};
		std::uint64_t skipped{};
		const char* lastSkipped = "none";
		bool recordsLimited{};
		std::uint64_t loggingFailures{};
		long installationError{};
	};

	/** Installs once for an exact verified driver binary, after device binding and before rendering. */
	void Initialize() noexcept;
	/** Stops further intervention without removing a potentially executing hook. */
	void Disable(const char* reason) noexcept;
	/** Selects an installed hook's matched control until the first eligible replacement. */
	bool Select(bool refresh) noexcept;
	/** Returns bounded CPU-side status; it does not attest GPU execution or mapping. */
	Snapshot Status() noexcept;
}
