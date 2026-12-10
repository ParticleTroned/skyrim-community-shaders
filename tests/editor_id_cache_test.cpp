#include "Utils/EditorIDCache.h"

#include <atomic>
#include <cstring>
#include <iostream>
#include <mutex>
#include <shared_mutex>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace logger
{
	inline int warnings = 0;
	template <class... Args>
	void warn(const char*, Args&&...)
	{
		++warnings;
	}
	template <class... Args>
	void error(const char*, Args&&...)
	{}
}
#include "ui_editor_id_storage.h"

// The extracted lookup definition requires its storage to be declared first.
#include "ui_editor_id_find.h"

namespace RE
{
	struct TESForm
	{
		std::uint32_t id;
		bool IsDynamicForm() const { return (id >> 24) == 0xFF; }
		std::uint32_t GetFormID() const { return id; }
	};
	struct TESFile
	{
		struct
		{
			std::uint32_t formID;
		} currentform;
	};
}
namespace REL
{
	template <class T>
	struct Relocation
	{
		std::add_pointer_t<T> target{};
		template <class... Args>
		decltype(auto) operator()(Args&&... args) const
		{
			return target(std::forward<Args>(args)...);
		}
	};
}
#include "ui_editor_id_hooks.h"

static void Require(bool condition, const char* message)
{
	if (!condition)
		throw std::runtime_error(message);
}

static void CheckHooks()
{
	struct First
	{};
	struct Second
	{};
	static int firstCalls = 0, secondCalls = 0;
	SetFormEditorID<First>::func.target = [](RE::TESForm*, const char*) { ++firstCalls; return false; };
	SetFormEditorID<Second>::func.target = [](RE::TESForm*, const char*) { ++secondCalls; return true; };
	RE::TESForm form{ 20 }, dynamic{ 0xFF000020 };
	Require(!SetFormEditorID<First>::thunk(&form, "first"), "setter return must be retained");
	Require(SetFormEditorID<Second>::thunk(&form, "second"), "separate setter return must be retained");
	Require(firstCalls == 1 && secondCalls == 1, "each form type must call its own original hook");
	Require(Util::EditorIDCache::Find(20) == "second", "later static IDs must replace earlier captures");
	SetFormEditorID<First>::thunk(&dynamic, "dynamic");
	SetFormEditorID<First>::thunk(&form, nullptr);
	Require(!Util::EditorIDCache::Find(dynamic.id) && Util::EditorIDCache::Find(20) == "second", "dynamic or null names must not overwrite captures");
	static bool readSuccess = true;
	static int readCalls = 0;
	TESWeather_Load_ReadEditorID::func.target = [](RE::TESFile*, void*, std::uint32_t) { ++readCalls; return readSuccess; };
	RE::TESFile file{ { 21 } };
	char valid[] = "weather";
	Require(TESWeather_Load_ReadEditorID::thunk(&file, valid, sizeof(valid)), "weather reader result must be retained");
	Require(Util::EditorIDCache::Find(21) == "weather", "bounded weather ID must be captured");
	readSuccess = false;
	Require(!TESWeather_Load_ReadEditorID::thunk(&file, nullptr, 0) && Util::EditorIDCache::Find(21) == "weather", "failed reads must not publish data");
	readSuccess = true;
	char unterminated[] = { 'b', 'a', 'd', '\0' };
	TESWeather_Load_ReadEditorID::thunk(&file, unterminated, 3);
	Require(Util::EditorIDCache::Find(21) == "", "terminators outside the read must not be consumed");
	TESWeather_Load_ReadEditorID::thunk(&file, nullptr, 0);
	Require(logger::warnings == 1 && readCalls == 4, "invalid reads must warn once and retain every original call");
}

int main()
{
	try {
		CheckHooks();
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
