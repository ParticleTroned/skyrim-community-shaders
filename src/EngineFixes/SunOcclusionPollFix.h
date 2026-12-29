#pragma once

#include "EngineFix.h"

/** @brief Polls native sun visibility without forcing GPU command submission. */
struct SunOcclusionPollFix : EngineFix
{
	std::string GetName() override { return "Sun Occlusion Poll Fix"; }
	/** @brief Preserves existing hooks and reports why the patch was skipped. */
	bool TryInstall() override;
	bool NeedsInstallWarning() const override { return false; }

private:
	bool installed = false;
};
