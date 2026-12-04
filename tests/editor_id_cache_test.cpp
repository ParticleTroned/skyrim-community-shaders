#include "Utils/EditorIDCache.h"

#include <atomic>
#include <iostream>
#include <mutex>
#include <shared_mutex>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace logger
{
	template <class... Args>
	void error(const char*, Args&&...)
	{}
}
#include "ui_editor_id_find.h"
#include "ui_editor_id_storage.h"

static void Require(bool condition, const char* message)
{
	if (!condition)
		throw std::runtime_error(message);
}

int main()
{
	try {
		Store(1, "old");
		auto owned = Util::EditorIDCache::Find(1);
		Store(1, "a replacement longer than a small string buffer");
		Require(owned && *owned == "old", "returned IDs must survive later overrides");
		Store(1, {});
		Require(Util::EditorIDCache::Find(1) == std::optional<std::string>(""), "an explicit empty override must not resurrect a stale native ID");
		Require(!Util::EditorIDCache::Find(2), "uncaptured forms retain map fallback");
		Store(0xFF000001, "dynamic");
		Require(!Util::EditorIDCache::Find(0xFF000001), "recycled dynamic IDs must not be cached");
		std::atomic_bool failed{ false };
		{
			std::vector<std::jthread> workers;
			for (std::uint32_t worker = 1; worker <= 8; ++worker) {
				workers.emplace_back([worker, &failed] {
					try {
						for (int generation = 0; generation < 1000; ++generation) {
							const auto name = std::to_string(worker) + ":" + std::to_string(generation);
							Store(worker, name);
							auto copy = Util::EditorIDCache::Find(worker);
							if (!copy || *copy != name)
								failed.store(true);
						}
					} catch (...) {
						failed.store(true);
					}
				});
			}
		}
		Require(!failed.load(), "concurrent publication and owned reads must remain consistent");
		cacheFailed.store(true);
		Require(!Util::EditorIDCache::Find(1), "a failed cache must return control to the fallback");
		std::cout << "Editor-ID ownership and publication checks passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
