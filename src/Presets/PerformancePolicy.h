#pragma once

#include "Utils/HardwareProfile.h"
#include <algorithm>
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

	/** A saved profile inherits exactly one concrete tier, without resolving hardware. */
	inline bool IsBaseTier(std::string_view name)
	{
		return std::ranges::find(Util::Hardware::TierNames, name) != Util::Hardware::TierNames.end();
	}

	/** VR quality tiers keep the AO-only resource contract; explicit GI presets stay available. */
	inline std::string_view ScreenSpacePreset(std::string_view preset)
	{
		if (IsBaseTier(preset))
			return "AO only";
		return preset;
	}

	/** Resolve feature presets from the published rendering and memory assessments. */
	inline std::string_view Resolve(std::string_view feature, std::string_view preset, const Util::Hardware::Assessment& hardware)
	{
		if (preset == Automatic)
			preset = Util::Hardware::Name(feature == "TextureStreaming" ? hardware.textureMemory : hardware.rendering);
		return feature == "ScreenSpaceGI" ? ScreenSpacePreset(preset) : preset;
	}

	/** Cache capacity follows usable host memory, including for manually selected tiers. */
	inline unsigned RestorationCacheMiB(const Util::Hardware::Assessment& hardware)
	{
		return hardware.ramClassGiB >= 64 ? 4096 : hardware.ramClassGiB >= 32 ? 2048 :
		                                       hardware.ramClassGiB >= 16     ? 1024 :
		                                                                        512;
	}
}
