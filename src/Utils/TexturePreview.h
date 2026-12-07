#pragma once

#ifdef DEVBENCH_BRIDGE_ENABLED
#	include <nlohmann/json.hpp>

namespace Util::TexturePreview
{
	/** Queues one bounded refresh or clear; inspect never touches renderer resources. */
	nlohmann::json Control(const nlohmann::json& request);
	/** Describes the developer-only request contract. */
	nlohmann::json Schema();
	/** Consumes requests on the render thread before the next ImGui frame. */
	void ProcessPending();
	/** Draws controls and the retained preview inside CSX Editor only. */
	void Draw();
}
#endif
