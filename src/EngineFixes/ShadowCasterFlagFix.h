#pragma once

#include "EngineFix.h"

#ifdef DEVBENCH_BRIDGE_ENABLED
#	include <nlohmann/json_fwd.hpp>
#endif

/** @brief Honors the cast-shadow flag in lighting geometry's plain, clamped and PB shadow maps. */
struct ShadowCasterFlagFix : EngineFix
{
	std::string GetName() override { return "Shadow Caster Flag Fix"; }
	/** @brief Activates the correction only after checked hook installation succeeds. */
	bool TryInstall() override;
};

#ifdef DEVBENCH_BRIDGE_ENABLED
namespace ShadowCasterFlag
{
	/** @brief Inspects installation and toggles the correction for session-only comparisons. */
	nlohmann::json Control(const nlohmann::json& a_args);
}
#endif
