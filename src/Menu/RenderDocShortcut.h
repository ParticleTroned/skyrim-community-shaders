#pragma once

#include <Windows.h>

#include "Utils/Input.h"

namespace RenderDocShortcut
{
	inline constexpr uint32_t kCaptureKey = VK_F12;

	/** F12 is the fixed capture key; Print Screen belongs to screenshots. */
	inline bool IsCaptureKey(uint32_t key)
	{
		return key == kCaptureKey;
	}

	/** Share exact modifier matching with configurable keyboard shortcuts. */
	inline bool MatchesCaptureKey(uint32_t key)
	{
		if (!IsCaptureKey(key))
			return false;
		static const std::vector<InputCombo> binding{ InputCombo::Keyboard(kCaptureKey) };
		return InputCombo::MatchesKeyboardCombo(binding, key);
	}

	/** Plain F12 stays reserved even when RenderDoc is disabled; modifier chords remain assignable. */
	inline bool Conflicts(const std::vector<InputCombo>& binding)
	{
		return binding.size() == 1 &&
		       binding.front().GetDevice() == InputDeviceType::Keyboard && IsCaptureKey(binding.front().GetKey());
	}

	/** Saved or imported reserved bindings must not bypass assignment validation. */
	inline bool MatchesAssignableBinding(const std::vector<InputCombo>& binding, uint32_t key)
	{
		return !Conflicts(binding) && InputCombo::MatchesKeyboardCombo(binding, key);
	}
}
