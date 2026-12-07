#include <atomic>
#include <iostream>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <utility>

namespace logger
{
	unsigned warnings = 0;
	template <class... Args>
	void warn(const char*, Args&&...)
	{
		++warnings;
	}
}

class Menu
{
public:
	using json = nlohmann::json;
	json current = { { "color", "blue" } };
	mutable unsigned snapshots = 0;
	bool fail = false;
	mutable bool invalidateDuringCapture = false;
	bool HasUnsavedTheme() const;
	void ResetThemeDirtyState();
	void AcceptCurrentThemeAsSaved();
	void RequestThemeDirtyCheck() { themeDirtyCheckRequested = true; }

private:
	json savedThemeSnapshot;
	mutable std::atomic<bool> themeDirtyCheckRequested{ true };
	mutable bool themeDirty = true;
	mutable bool themeDirtyCheckFailed = false;
	json CaptureThemeSnapshot() const
	{
		++snapshots;
		if (fail)
			throw std::runtime_error("injected snapshot failure");
		if (std::exchange(invalidateDuringCapture, false))
			themeDirtyCheckRequested = true;
		return current;
	}
};

#include "theme_dirty_under_test.h"

static void Require(bool condition, const char* message)
{
	if (!condition)
		throw std::runtime_error(message);
}

int main()
{
	try {
		Menu menu;
		Require(menu.HasUnsavedTheme(), "An unknown baseline must remain dirty");
		menu.AcceptCurrentThemeAsSaved();
		const auto savedCount = menu.snapshots;
		for (unsigned frame = 0; frame < 100; ++frame)
			Require(!menu.HasUnsavedTheme(), "Saved theme became dirty while idle");
		Require(menu.snapshots == savedCount, "Idle frames rebuilt theme JSON");
		menu.current["color"] = "red";
		menu.RequestThemeDirtyCheck();
		menu.RequestThemeDirtyCheck();
		Require(menu.HasUnsavedTheme() && menu.snapshots == savedCount + 1, "Edits did not coalesce into one comparison");
		menu.current["color"] = "blue";
		menu.RequestThemeDirtyCheck();
		Require(!menu.HasUnsavedTheme(), "Reverting an edit did not clear dirtiness");
		menu.fail = true;
		for (unsigned attempt = 0; attempt < 3; ++attempt) {
			menu.RequestThemeDirtyCheck();
			Require(menu.HasUnsavedTheme(), "Snapshot failure lost the dirty indication");
		}
		Require(logger::warnings == 1, "One failure transition logged repeatedly");
		menu.fail = false;
		menu.RequestThemeDirtyCheck();
		Require(!menu.HasUnsavedTheme(), "Snapshot recovery lost the saved baseline");
		menu.invalidateDuringCapture = true;
		menu.RequestThemeDirtyCheck();
		Require(!menu.HasUnsavedTheme(), "Unchanged capture became dirty");
		const auto beforePending = menu.snapshots;
		Require(!menu.HasUnsavedTheme() && menu.snapshots == beforePending + 1, "A pending invalidation was lost");
		menu.current["color"] = "green";
		menu.AcceptCurrentThemeAsSaved();
		Require(!menu.HasUnsavedTheme(), "Accepting a saved theme did not reset the cache");
		std::cout << "Theme idle caching, edits, reverts, coalescing and failure recovery passed\n";
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
