#pragma once
#include <imgui.h>
#include <string_view>
namespace Util::Notifications
{
	/** Enqueue owner-thread feedback; repeated messages refresh a bounded queue. */
	void Show(std::string_view message, const ImVec4& color, float duration = 3.0f);
	/** Draw passive, wrapped toast surfaces once per UI frame. */
	void Draw();
	/** Release retained messages before destroying the UI context. */
	void Reset();
}
