#include "Features/DetailMaps/RuleCache.h"

#include <atomic>
#include <cstdlib>
#include <iostream>
#include <new>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
	std::atomic_size_t allocations{};
}
void* operator new(std::size_t size)
{
	++allocations;
	if (auto* memory = std::malloc(size ? size : 1))
		return memory;
	throw std::bad_alloc{};
}
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }

namespace
{
	struct Texture
	{};
	struct Set
	{};
	using Cache = DetailMapsRules::RuleCache<Texture, Set, std::string>;
	using DetailMapsRules::Excluded;
	using DetailMapsRules::NoMatch;

	void Require(bool value, const char* message)
	{
		if (!value)
			throw std::runtime_error(message);
	}

	struct Matcher
	{
		unsigned calls = 0;
		int32_t operator()(const char* path)
		{
			++calls;
			const std::string_view text(path);
			if (text.find("excluded") != text.npos)
				return Excluded;
			if (text.find("stone") != text.npos)
				return 0;
			if (text.find("wood") != text.npos)
				return 1;
			return NoMatch;
		}
	};

	void CheckAlternatingSets()
	{
		Cache cache;
		Texture texture;
		Set stone, wood, unknown;
		Matcher match;
		const std::string name = "textures\\replacement-with-no-rule.dds";
		for (int i = 0; i < 100; ++i) {
			Require(cache.Find(&texture, name, &stone, "textures\\original-stone.dds", match) == 0, "Stone fallback changed");
			Require(cache.Find(&texture, name, &wood, "textures\\original-wood.dds", match) == 1, "Wood fallback changed");
			Require(cache.Find(&texture, name, &unknown, "textures\\unknown.dds", match) == NoMatch, "Negative fallback changed");
		}
		Require(match.calls == 4, "Alternating sets must match the name once and each fallback once");
		const auto before = allocations.load();
		for (int i = 0; i < 1000; ++i) {
			cache.Find(&texture, name, &stone, "textures\\original-stone.dds", match);
			cache.Find(&texture, name, &wood, "textures\\original-wood.dds", match);
		}
		Require(allocations.load() == before && match.calls == 4, "Warm alternating draws allocated or rematched");
		cache.Clear();
		Require(cache.Empty(), "Reload must clear both caches");
		Require(cache.Find(&texture, name, &stone, "textures\\original-stone.dds", match) == 0 && match.calls == 6, "Reload retained a rule decision");
	}

	void CheckExclusionsAndAliases()
	{
		Cache cache;
		Texture texture;
		Set set;
		Matcher match;
		std::string name = "textures\\excluded.dds";
		for (int i = 0; i < 3; ++i)
			Require(cache.Find(&texture, name, &set, "textures\\stone.dds", match) == Excluded, "Excluded texture fell through to a matching set");
		Require(match.calls == 1, "Exclusion was not cached");
		name = "textures\\stone.dds";
		Require(cache.Find(&texture, name, &set, "textures\\excluded.dds", match) == 0, "A name match must precede the fallback");
		name = "textures\\unknown.dds";
		Require(cache.Find(&texture, name, &set, "textures\\excluded.dds", match) == Excluded, "Fallback exclusion was lost");
		for (const char* alias : { "Textures/Unknown.dds", "DATA\\TEXTURES\\UNKNOWN.DDS", "data/unknown.dds" }) {
			const auto before = match.calls;
			Require(cache.Find(&texture, name, &set, alias, match) == NoMatch && match.calls == before, "Equivalent fallback rematched or reused another path's exclusion");
		}
		Require(cache.Find(&texture, name, nullptr, nullptr, match) == NoMatch, "Missing set retained a fallback");
		Require(cache.Find(&texture, name, &set, nullptr, match) == NoMatch, "Null fallback was dereferenced");
	}

	void CheckMutationAndOwnership()
	{
		Cache cache;
		Texture texture;
		Set set;
		Matcher match;
		std::string name;
		std::string path = "textures\\stone.dds";
		path.reserve(128);
		cache.Find(&texture, name, &set, path.c_str(), match);
		const auto* storage = path.c_str();
		path = "textures\\wood.dds";
		Require(storage == path.c_str(), "Fixture must mutate the same path buffer");
		Require(cache.Find(&texture, name, &set, path.c_str(), match) == 1 && match.calls == 3, "Same-set path mutation returned a stale result");
		name = "textures\\excluded.dds";
		Require(cache.Find(&texture, name, &set, path.c_str(), match) == Excluded && match.calls == 4, "Consecutive texture rename bypassed validation");
		name.clear();
		Require(cache.Find(&texture, name, &set, path.c_str(), match) == 1 && match.calls == 5, "Unnamed texture must retain independent fallback caching");
		path.clear();
		Require(cache.Find(&texture, name, &set, path.c_str(), match) == NoMatch, "Empty fallback retained a result");
	}

	void CheckCapacity()
	{
		Cache cache;
		Matcher match;
		std::vector<Texture> textures(Cache::MaxEntries + 1);
		const std::string name = "textures\\unknown.dds";
		for (auto& texture : textures)
			cache.Find(&texture, name, nullptr, nullptr, match);
		const auto before = match.calls;
		cache.Find(&textures.front(), name, nullptr, nullptr, match);
		Require(match.calls == before + 1, "Texture cache did not evict at its bound");
		cache.Clear();
		Texture texture;
		std::vector<Set> sets(Cache::MaxEntries + 1);
		for (const auto& set : sets)
			cache.Find(&texture, name, &set, "textures\\stone.dds", match);
		const auto fallbackBefore = match.calls;
		Require(cache.Find(&texture, name, &sets.front(), "textures\\stone.dds", match) == 0 && match.calls == fallbackBefore + 1, "Fallback cache did not evict independently");
	}
}

int main()
try {
	CheckAlternatingSets();
	CheckExclusionsAndAliases();
	CheckMutationAndOwnership();
	CheckCapacity();
	std::cout << "Rule precedence, mutation, ownership, bounded caches and allocation-free warm draws passed\n";
} catch (const std::exception& error) {
	std::cerr << error.what() << '\n';
	return 1;
}
