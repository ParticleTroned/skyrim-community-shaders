#include "Utils/TexturePath.h"

#include <array>
#include <atomic>
#include <cstdlib>
#include <iostream>
#include <new>
#include <stdexcept>
#include <unordered_map>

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
	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}

	using Cache = std::unordered_map<std::string, unsigned, Util::TexturePathHash, Util::TexturePathEqual>;
	constexpr std::array<std::string_view, 6> aliases{
		"textures\\actors\\character\\female\\body",
		"Textures/Actors/Character/Female/Body",
		"DATA\\TEXTURES\\ACTORS\\CHARACTER\\FEMALE\\BODY",
		"data/Textures\\Actors/Character\\Female/Body",
		"actors\\character\\female\\body",
		"Data/Actors/Character/Female/Body"
	};

	void CheckEquivalentPaths()
	{
		const Util::TexturePathHash hash;
		const Util::TexturePathEqual equal;
		for (const auto left : aliases)
			for (const auto right : aliases) {
				Require(equal(left, right) && equal(right, left), "Equivalent texture paths must compare symmetrically");
				Require(hash(left) == hash(right), "Equivalent texture paths must use the same hash bucket");
				Require(Util::NormalizeTexturePath(std::string(left)) == Util::NormalizeTexturePath(std::string(right)),
					"Cache identity must agree with the resource path supplied to the DDS loader");
			}
	}

	void CheckDistinctPaths()
	{
		const Util::TexturePathEqual equal;
		for (std::string_view other : {
				 "textures\\actors\\character\\male\\body",
				 "textures\\actors\\character\\female\\body_wet",
				 "textures\\actors\\character\\female\\body_rfaos",
				 "textures\\actors\\character\\female\\body.dds",
				 "textures2\\actors\\character\\female\\body",
				 "database\\textures\\actors\\character\\female\\body",
				 "textures\\textures\\actors\\character\\female\\body",
				 "textures\\actors\\character\\female\\other\\..\\body",
				 "textures\\actors\\character\\female\\\\body" })
			Require(!equal(aliases.front(), other), "Different texture names or path segments must not share maps");
		Require(!equal("textures\\caf\xC3\x89", "textures\\caf\xC3\xA9"), "Non-ASCII path bytes must not be folded as ASCII");
		Require(Util::NormalizeTexturePath("Data/Textures/CAF\xC3\x89") == "textures\\caf\xC3\x89",
			"Loading must preserve the non-ASCII bytes used by cache identity");
	}

	void CheckPathBoundaries()
	{
		const Util::TexturePathHash hash;
		const Util::TexturePathEqual equal;
		for (std::string_view path : { "", "d", "data", "Data/", "textures", "textures/", "DATA/TEXTURES/",
				 "Data/textures", "Data/Data/Body", "textures/Data/Body", "Data/Textures/Textures/Body",
				 "Textures2/Body", "/Textures/Body", "./Textures/Body", "Actors/Character/Body" }) {
			const auto normalized = Util::NormalizeTexturePath(std::string(path));
			Require(equal(path, normalized) && hash(path) == hash(normalized),
				"Empty, partial and repeated prefixes must agree with the DDS resource path");
			Require(Util::NormalizeTexturePath(normalized) == normalized, "Normalized texture paths must be stable");
		}
		Require(!equal("data", "Data/"), "A directory name without a separator is not a prefix");
		Require(!equal("textures", "textures/"), "The textures prefix requires its separator");
		const std::string materialPath = "Data/Textures/Actors/Character/Female/Body_msn.dds";
		const std::string_view base(materialPath.data(), materialPath.size() - 8);
		Require(equal(base, aliases.front()) && hash(base) == hash(aliases.front()),
			"Material base views must ignore the suffix beyond their length");
	}

	void CheckCacheReuse()
	{
		for (const auto first : aliases) {
			Cache cache;
			cache.emplace(std::string(first), 7);
			for (const auto alias : aliases) {
				const auto found = cache.find(alias);
				Require(found != cache.end() && found->second == 7, "Every spelling must find the existing texture pair");
				Require(!cache.try_emplace(std::string(alias), 9).second, "Aliases must not admit duplicate texture pairs");
			}
			Require(cache.size() == 1, "Alias paths must consume only one cache admission");
			cache.begin()->second = 0;
			cache.rehash(512);
			Require(cache.find(aliases.back())->second == 0, "Missing-file results must stay shared after rehashing");
			cache.erase(cache.find(aliases.front()));
			Require(cache.empty() && cache.find(first) == cache.end(), "Eviction must remove every alias without stale pointers");
		}
	}

	void CheckLookupAllocations()
	{
		Cache cache;
		cache.emplace(std::string(aliases.front()), 1);
		const std::string longName = "textures\\" + std::string(4096, 'a') + "\\body";
		std::string longAlias = "DATA/" + longName;
		for (auto& c : longAlias)
			if (c == 'a')
				c = 'A';
		cache.emplace(longName, 2);
		const auto before = allocations.load();
		bool valid = true;
		for (int repeat = 0; repeat < 1000; ++repeat) {
			for (const auto alias : aliases) {
				const auto found = cache.find(alias);
				valid &= found != cache.end() && found->second == 1;
			}
			const auto found = cache.find(std::string_view(longAlias));
			valid &= found != cache.end() && found->second == 2;
			valid &= cache.find(std::string_view("textures/actors/character/missing/body")) == cache.end();
		}
		const auto after = allocations.load();
		Require(valid, "Warm texture lookups must preserve both hits and misses");
		Require(after == before, "Texture lookups must not allocate, including paths longer than MAX_PATH");
	}
}

int main()
{
	try {
		CheckEquivalentPaths();
		CheckDistinctPaths();
		CheckPathBoundaries();
		CheckCacheReuse();
		CheckLookupAllocations();
		std::cout << "Texture aliases share cache entries with allocation-free lookups\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
