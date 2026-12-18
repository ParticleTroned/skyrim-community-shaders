#pragma once

#include "StartupMemoryPolicy.h"

namespace StartupMemoryWarning
{
	/** Capture total commit capacity once during plugin startup; failed queries allow startup. */
	void Initialize();
	/** Read the published input gate without sampling Windows or taking a lock. */
	bool IsBlocking() noexcept;
	/** Keep a frame available to retire a popup accepted through automation. */
	bool NeedsDraw() noexcept;
	/** Copy the startup sample and session decision for UI and automation. */
	StartupMemoryPolicy::Session GetSnapshot();
	/** Set the explicit acknowledgement without accepting the startup warning. */
	bool SetAcknowledged(bool a_acknowledged);
	/** Continue this process only after acknowledgement; never persist the decision. */
	bool Continue();
	/** Request normal window shutdown, preserving the gate if dispatch fails. */
	bool RequestExit();
	/** Fit below status panels when space permits; otherwise retain a usable decision window. */
	void Draw(float a_statusBottom = 0.0f);
}
