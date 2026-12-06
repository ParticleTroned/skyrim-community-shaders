#pragma once

namespace WaterRainRipples
{
	/** Installs the shared SE/AE/VR hook once at PostPostLoad, unless Splashes of Storms owns it. */
	void Install();
	/** Reports whether Splashes of Storms owns native rain-ripple visibility. */
	bool IsExternallyControlled();
	/** Publishes the active wetness feature's policy and refreshes native visibility on the game thread. */
	void UpdateSettings(bool featureEnabled, bool vanillaRipplesEnabled);
}
