#pragma once
class Menu;
namespace MenuUI::ThemeCursor
{
	/** Load bounded theme cursor images lazily on the render thread; unavailable images use ImGui. */
	void Prepare(const Menu& menu);
	/** Draw only when the current UI owner requests a cursor. */
	void Draw(const Menu& menu);
	void Reset();
}
