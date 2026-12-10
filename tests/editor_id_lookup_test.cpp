#include <cstdint>
#include <iostream>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

namespace RE
{
	using FormID = std::uint32_t;
	enum class FormType
	{
		Other,
		Weather
	};
	struct TESForm
	{
		FormID id;
		const char* native = nullptr;
		FormType type = FormType::Other;
		bool Is(FormType value) const { return type == value; }
		bool IsDynamicForm() const { return (id >> 24) == 0xFF; }
		FormID GetFormID() const { return id; }
		const char* GetFormEditorID() const
		{
			++nativeReads;
			return native;
		}
		static auto GetAllFormsByEditorID()
		{
			++mapReads;
			return std::pair{ &aliases, &lock };
		}
		static inline std::map<std::string, TESForm*> aliases;
		static inline int nativeReads = 0, mapReads = 0, lock = 0;
	};
	struct BSReadLockGuard
	{
		explicit BSReadLockGuard(int*) {}
	};
}
namespace REL
{
	struct Module
	{
		static inline bool ae = false;
		static bool IsAE() { return ae; }
		static Module get() { return {}; }
		int version() const { return 1170; }
	};
}
namespace SKSE
{
	constexpr int RUNTIME_SSE_1_6_1170 = 1170;
}

#include "Utils/EditorIDCache.h"
#include "Utils/Form.h"

namespace Util::EditorIDCache
{
	std::map<std::uint32_t, std::string> captured;
	int reads = 0;
	bool failed = false;
	std::optional<std::string> Find(std::uint32_t id)
	{
		++reads;
		if (failed)
			return std::nullopt;
		if (const auto found = captured.find(id); found != captured.end())
			return found->second;
		return std::nullopt;
	}
}
#include "ui_editor_id_lookup.h"

struct Widget
{
	const RE::TESForm* form;
	mutable bool isFallbackEditorID = true;
	mutable std::string cachedEditorID = "fallback";
#include "ui_widget_editor_id.h"
	virtual ~Widget() = default;
	explicit Widget(const RE::TESForm* value) : form(value) {}
};

static void Require(bool condition, const char* message)
{
	if (!condition)
		throw std::runtime_error(message);
}

static void CheckLookup()
{
	using namespace Util;
	RE::TESForm native{ 1, "native" }, captured{ 2 }, empty{ 3 }, alias{ 4 }, dynamic{ 0xFF000001 }, weather{ 5, "old weather", RE::FormType::Weather };
	EditorIDCache::captured = { { 1, "wrong" }, { 2, "captured" }, { 3, "" }, { dynamic.id, "recycled" }, { 5, "winning weather" } };
	RE::TESForm::aliases = { { "stale alias", &captured }, { "empty alias", &empty }, { "alias only", &alias }, { "dynamic alias", &dynamic } };
	FormEditorIDIndex index;
	Require(!GetKnownFormEditorID(nullptr) && GetFormEditorID(nullptr, &index).empty(), "null forms must not look up aliases");
	Require(GetFormEditorID(&native, &index) == "native" && EditorIDCache::reads == 0, "native material IDs must avoid capture-cache locking");
	Require(GetFormEditorID(&captured, &index) == "captured", "captured IDs must beat global aliases");
	Require(GetKnownFormEditorID(&empty) == std::optional<std::string>(""), "an explicit empty ID must remain distinct from a miss");
	Require(GetFormEditorID(&empty, &index).empty() && RE::TESForm::mapReads == 0, "captured values must not construct the global snapshot");
	Require(GetFormEditorID(&alias, &index) == "alias only" && RE::TESForm::mapReads == 1, "uncaptured forms must retain lazy batch fallback");
	Require(GetFormEditorID(&alias, &index) == "alias only" && RE::TESForm::mapReads == 1, "batch fallback must reuse its snapshot");
	EditorIDCache::captured[captured.id] = "new capture";
	Require(GetFormEditorID(&captured, &index) == "new capture", "an existing batch must not hide a later capture");
	const int reads = EditorIDCache::reads;
	Require(!GetKnownFormEditorID(&dynamic) && EditorIDCache::reads == reads, "dynamic IDs must not reuse static captures");
	Require(GetFormEditorID(&dynamic, &index) == "dynamic alias", "dynamic forms must retain compatibility fallback");
	Require(GetFormEditorID(&alias) == "alias only" && RE::TESForm::mapReads == 2, "unbatched callers must retain global fallback");
	Require(GetFormEditorID(&weather) == (REL::Module::ae ? "winning weather" : "old weather"), "weather priority must match the runtime loader");
	EditorIDCache::captured[weather.id] = "";
	Require(GetFormEditorID(&weather) == (REL::Module::ae ? "" : "old weather"), "AE empty overrides must not resurrect stale native names");
	EditorIDCache::failed = true;
	Require(GetFormEditorID(&captured, &index) == "stale alias", "cache failure must preserve compatibility fallback");
	Require(GetFormEditorID(&weather) == "old weather", "cache failure must retain the native fallback");
	EditorIDCache::failed = false;
	RE::TESForm::aliases.clear();
}

static void CheckWidget()
{
	RE::TESForm missing{ 6 }, weather{ 7, "stale weather", RE::FormType::Weather };
	RE::TESForm::aliases = { { "alias must not trigger a scan", &missing } };
	Widget widget(&missing);
	const int mapReads = RE::TESForm::mapReads;
	for (int frame = 0; frame < 100; ++frame)
		Require(widget.GetEditorID() == "fallback", "missing widget names must retain the fallback");
	Require(RE::TESForm::mapReads == mapReads, "widget retries must never scan the global map");
	Util::EditorIDCache::captured[missing.id] = "arrived";
	Require(widget.GetEditorID() == "arrived" && !widget.isFallbackEditorID, "widget retries must recover captured IDs");
	const int reads = Util::EditorIDCache::reads;
	Require(widget.GetEditorID() == "arrived" && Util::EditorIDCache::reads == reads, "resolved widgets must not keep probing");
	Util::EditorIDCache::captured[weather.id] = "";
	Widget weatherWidget(&weather);
	Require(weatherWidget.GetEditorID() == (REL::Module::ae ? "fallback" : "stale weather"), "widget retries must preserve AE empty overrides");
	Require(RE::TESForm::mapReads == mapReads, "all widget retries must stay bounded");
}

int main(int argc, char**)
{
	try {
		REL::Module::ae = argc > 1;
		CheckLookup();
		CheckWidget();
		std::cout << "Editor-ID lookup precedence and bounded retry checks passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
