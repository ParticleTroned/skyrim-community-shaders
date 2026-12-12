#pragma once

#include "LookPack.h"

#include <map>
#include <string>

namespace Presets::LookSceneRuntime
{
	/** Replaces native scene rules; callers suspend base settings while switching profiles. */
	void Use(const LookPack* pack);
	/** Stages validated appearance layers with canonical form keys on the main thread, independent of pack selection. */
	void SetLocationOverrides(std::map<std::string, Json> overrides);
	/** Restores authored values for nested settings transactions. */
	void Suspend();
	void Resume();
	/** Commits explicit appearance edits to cached base values before resolving scenes again. */
	void UpdateBaseSettings(const std::string& feature, const Json& edits);
	/** Evaluates cached scene rules after native weather settings, without filesystem access. */
	void Update();
	/** Removes transient scene values from saves, exports and performance snapshots. */
	void OverlayBase(const std::string& feature, Json& settings);
	bool Controls(const std::string& feature, const std::string& root = {});
	const std::string& Error();
}
