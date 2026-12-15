#pragma once

#include "Menu/RenderDocShortcut.h"

namespace ScreenshotShortcut
{
	/** The default screenshot binding is the unmodified Print Screen key. */
	inline bool UsesDefaultBinding(const std::vector<InputCombo>& binding)
	{
		return binding.size() == 1 && binding.front().GetDevice() == InputDeviceType::Keyboard &&
		       binding.front().GetKey() == VK_SNAPSHOT;
	}

	inline const char* DisplayName(const std::vector<InputCombo>& binding)
	{
		return UsesDefaultBinding(binding) ? "Print Screen" : nullptr;
	}

	inline bool Matches(const std::vector<InputCombo>& binding, uint32_t key)
	{
		return RenderDocShortcut::MatchesAssignableBinding(binding, key);
	}
}
