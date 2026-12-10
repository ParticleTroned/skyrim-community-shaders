#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace Util::EditorIDCache
{
	/** @brief Capture static form names before data loading, retaining installed TruePBR hooks. */
	void Install(bool nativeMaterialHooksInstalled);
	/** @brief Return an owned name, including explicit empty names; a miss permits fallback. */
	std::optional<std::string> Find(std::uint32_t formId);
}
