#pragma once

#include <algorithm>
#include <cstddef>
#include <memory>
#include <utility>
#include <vector>

namespace CSXEditor
{
	/** Owns one inline primary view and stable extra views without copying record settings. */
	template <class View>
	class WidgetViews
	{
	public:
		static constexpr unsigned MaxViews = 16;
		View primary;

		bool IsOpen() const
		{
			return primary.open || std::ranges::any_of(extra, [](const auto& view) { return view->open; });
		}
		bool CanAdd() const { return extra.size() < MaxViews - 1; }
		unsigned OpenCount() const
		{
			return static_cast<unsigned>(primary.open) + static_cast<unsigned>(std::ranges::count_if(extra, [](const auto& view) { return view->open; }));
		}
		View* Find(unsigned id)
		{
			if (id == 0)
				return &primary;
			const auto found = std::ranges::find_if(extra, [id](const auto& view) { return view->id == id; });
			return found == extra.end() ? nullptr : found->get();
		}
		const View& Preferred(unsigned focused) const
		{
			const View* first = primary.open ? &primary : nullptr;
			if (primary.open && focused == 0)
				return primary;
			for (const auto& view : extra) {
				if (!view->open)
					continue;
				if (view->id == focused)
					return *view;
				if (!first)
					first = view.get();
			}
			return first ? *first : primary;
		}
		/** Keeps closed IDs reserved until pruning before the next draw cycle. */
		View* Add()
		{
			if (!CanAdd())
				return nullptr;
			unsigned id = 1;
			while (Find(id))
				++id;
			auto view = std::make_unique<View>();
			view->id = id;
			view->open = true;
			extra.push_back(std::move(view));
			return extra.back().get();
		}
		void CloseAll()
		{
			primary.open = false;
			for (auto& view : extra)
				view->open = false;
		}
		void PruneClosed()
		{
			std::erase_if(extra, [](const auto& view) { return !view->open; });
		}
		template <class Visit>
		void ForEachOpen(Visit&& visit) const
		{
			if (primary.open)
				visit(primary);
			for (const auto& view : extra)
				if (view->open)
					visit(std::as_const(*view));
		}
		/** New views wait for the next traversal; pointers survive container growth. */
		template <class Draw>
		void ForEachOpen(Draw&& draw)
		{
			const auto count = extra.size();
			if (primary.open)
				draw(primary);
			for (std::size_t index = 0; index < count; ++index)
				if (extra[index]->open)
					draw(*extra[index]);
		}

	private:
		std::vector<std::unique_ptr<View>> extra;
	};
}
