#include "CSEditor/WidgetViews.h"

#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
	struct View
	{
		inline static unsigned alive = 0;
		unsigned id = 0;
		bool open = false;
		std::string query;
		View() { ++alive; }
		~View() { --alive; }
	};
	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}
}

int main()
try {
	{
		CSXEditor::WidgetViews<View> views;
		Require(View::alive == 1 && !views.IsOpen(), "Cached records own only an inline closed primary view");
		views.primary.open = true;
		views.primary.query = "primary";
		auto* first = views.Add();
		Require(first && first->id == 1 && first->query.empty(), "Extra views begin with independent UI state");
		first->query = "extra";
		std::vector<unsigned> drawn;
		views.ForEachOpen([&](View& view) {
			drawn.push_back(view.id);
			if (view.id == 0)
				while (views.Add()) {}
		});
		Require(drawn == std::vector<unsigned>{ 0, 1 }, "Mid-draw additions wait until the next traversal");
		Require(views.Find(1) == first && first->query == "extra" && views.primary.query == "primary", "Container growth preserves view addresses and search isolation");
		Require(views.OpenCount() == 16 && !views.CanAdd(), "The per-record view cap is enforced");
		Require(views.Preferred(1).id == 1, "Last focused open view remains the external navigation target");
		first->open = false;
		Require(!views.Add() && views.Preferred(1).id == 0, "Closed IDs stay reserved until retirement and focus falls back");
		views.PruneClosed();
		Require(View::alive == 15, "Retired extra state is released");
		first = views.Add();
		Require(first && first->id == 1 && first->query.empty(), "Retired IDs are reused with fresh UI state");
		views.primary.open = false;
		Require(views.Preferred(0).id == 2, "A closed primary does not steal focus from an open extra view");
		drawn.clear();
		views.ForEachOpen([&](View& view) { drawn.push_back(view.id); views.CloseAll(); });
		Require(drawn.size() == 1 && !views.IsOpen(), "Close-all during traversal suppresses subsequent bodies");
		views.PruneClosed();
		Require(View::alive == 1 && views.Preferred(9).id == 0, "Only primary state remains after closing all views");
	}
	Require(View::alive == 0, "View ownership is fully released");
	std::cout << "Editor view ownership contracts passed\n";
	return 0;
} catch (const std::exception& error) {
	std::cerr << error.what() << '\n';
	return 1;
}
