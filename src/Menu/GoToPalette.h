#pragma once
#include <string>
#include <string_view>
#include <vector>
namespace MenuUI::GoToPalette
{
	/** Request a palette only when existing dialogs and measurement owners permit it. */
	bool Open(std::string& error);
	/** Draw inside the main menu; queued actions run after its modal has ended. */
	void Draw();
	/** Cancel retained UI requests when the menu closes. */
	void Close();
	/** Navigate through the same guards as catalog automation and record successful destinations. */
	bool Navigate(std::string_view id, std::string& error);
	/** Pin bounded navigation IDs in the ordinary menu settings; Save settings persists them. */
	bool TogglePin(std::string_view id, std::string& error);
	bool IsPinned(std::string_view id);
	const std::vector<std::string>& Recent();
	/** Record UI navigation without changing settings or repeating navigation. */
	void Remember(std::string_view id);
}
