#pragma once

#include "Utils/HardwareProfile.h"
#include <string_view>

namespace PerformancePresets
{
	/** Safe during early settings hydration; never probes hardware or mutates settings. */
	inline std::shared_ptr<const Util::Hardware::Assessment> Hardware()
	{
		const auto current = Util::Hardware::Get();
		static const auto fallback = std::make_shared<const Util::Hardware::Assessment>();
		return current ? current : fallback;
	}

	inline constexpr std::string_view Automatic = "Automatic";

	/** Resolve quality without promoting a GPU from its memory capacity. */
	inline std::string_view Resolve(std::string_view feature, std::string_view preset, const Util::Hardware::Assessment& hardware)
	{
		if (preset == Automatic)
			preset = Util::Hardware::Name(feature == "TextureStreaming" ? hardware.textureMemory : hardware.rendering);
		if (feature == "ScreenSpaceGI") {
			if (preset == "Performance")
				return "AO only";
			if (preset == "Balanced" || preset == "Quality")
				return "AO + GI";
		}
		return preset;
	}

	/** Cache capacity follows usable host memory, including for manually selected tiers. */
	inline unsigned RestorationCacheMiB(const Util::Hardware::Assessment& hardware)
	{
		return hardware.ramClassGiB >= 64 ? 4096 : hardware.ramClassGiB >= 32 ? 2048 :
		                                       hardware.ramClassGiB >= 16     ? 1024 :
		                                                                        512;
	}
}
