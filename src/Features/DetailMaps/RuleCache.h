#pragma once

#include "Utils/TexturePath.h"

#include <ankerl/unordered_dense.h>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace DetailMapsRules
{
	inline constexpr int32_t NoMatch = -1;
	inline constexpr int32_t Excluded = -2;

	/** Memoizes texture names and fallback paths independently; Name must own its text. Render-thread only. */
	template <class Texture, class Set, class Name>
	class RuleCache
	{
	public:
		static constexpr size_t MaxEntries = 8192;

		/** Matches a fallback only after NoMatch; exclusions remain final until Clear or a path change. */
		template <class Match>
		int32_t Find(Texture* texture, const Name& name, const Set* set, const char* setPath, Match&& match)
		{
			auto it = entries.find(texture);
			if (it == entries.end() || it->second.name != name) {
				const auto rule = match(name.c_str());
				if (it == entries.end() && entries.size() >= MaxEntries)
					entries.clear();
				it = entries.insert_or_assign(texture, Entry{ name, rule }).first;
			}

			const auto rule = it->second.rule;
			if (rule != NoMatch || !set || !setPath || !*setPath ||
				Util::TexturePathEqual{}(name.c_str(), setPath))
				return rule;

			auto fallback = setEntries.find(set);
			if (fallback == setEntries.end() || std::string_view(fallback->second.name.c_str()) != setPath) {
				const auto setRule = match(setPath);
				if (fallback == setEntries.end() && setEntries.size() >= MaxEntries)
					setEntries.clear();
				fallback = setEntries.insert_or_assign(set, Entry{ Name(setPath), setRule }).first;
			}
			return fallback->second.rule;
		}

		/** Invalidates both caches after reload, device rebuild or a loading screen. */
		void Clear()
		{
			entries.clear();
			setEntries.clear();
		}

		/** Whether both caches contain no rule decisions. */
		bool Empty() const { return entries.empty() && setEntries.empty(); }

	private:
		struct Entry
		{
			Name name;
			int32_t rule = NoMatch;
		};
		ankerl::unordered_dense::map<Texture*, Entry> entries;
		ankerl::unordered_dense::map<const Set*, Entry> setEntries;
	};
}
