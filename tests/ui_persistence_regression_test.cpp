#define NOMINMAX
#include "Utils/StringUtils.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <imgui.h>
#include <iostream>
#include <limits>
#include <map>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <windows.h>

using json = nlohmann::json;
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(ImVec4, x, y, z, w)
static void Require(bool value, const char* message)
{
	if (!value)
		throw std::runtime_error(message);
}
namespace logger
{
	template <class... T>
	void warn(const char*, T&&...)
	{}
	template <class... T>
	void info(const char*, T&&...)
	{}
}
namespace Util
{
	struct SpidComponents
	{
		uint32_t localFormId = 0;
		std::string pluginName;
	};
	SpidComponents ParseSpid(const std::string&);
	bool IEquals(const std::string& left, const std::string& right) { return _stricmp(left.c_str(), right.c_str()) == 0; }
}
#include "ui_spid_parse.h"
namespace Util::FileHelpers
{
	enum class JsonFileReadResult
	{
		Success,
		NotFound,
		Error
	};
#include "ui_json_read.h"
	int directWriteAttempts = 0;
	bool WriteTextFileDirect(const std::filesystem::path&, std::string_view, std::string&)
	{
		++directWriteAttempts;
		throw std::runtime_error("Theme writes must never truncate the destination as a fallback");
	}
	bool WriteTextFileAtomic(const std::filesystem::path&, std::string_view, std::string&, bool = true, bool = true);
#include "ui_atomic_write.h"
#include "ui_filename.h"
}
#include "ui_unique_json.h"
namespace SettingsSerialization
{
	std::string Serialize(const json& values) { return values.dump(1); }
	bool WriteCheckedPatchAtomic(const std::filesystem::path&, const json&, const json&, std::string&);
	bool WriteMigratedFileAtomic(const std::filesystem::path&, const json&, const json&, std::string&);
}
#include "ui_settings_migration.h"
struct ThemeManager
{
	std::filesystem::path directory;
	int refreshes = 0;
	bool failRefresh = false;
	bool IsPresetTheme(const std::string& name) const { return _stricmp(name.c_str(), "Default") == 0; }
	std::filesystem::path GetThemesDirectory() const { return directory; }
	void RefreshThemes()
	{
		if (failRefresh)
			throw std::runtime_error("Discovery failed");
		++refreshes;
	}
	bool SaveTheme(const std::string&, const json&, const std::string&, const std::string&, std::string&, bool = true);
};
#include "ui_theme_save.h"
struct EditorWindow
{
	static constexpr std::size_t maxRecordMarkers = 10;
#include "ui_editor_settings.h"
	Settings settings;
	json j;
	std::unordered_map<std::string, std::string> markerLabelBuffers;
	int saves = 0;
	void Save() { ++saves; }
	void SaveSettings();
	void LoadSettings();
	void SanitizeSettings();
	bool AddRecordMarker();
	std::string RenameRecordMarker(const std::string&, const std::string&);
	void DeleteRecordMarker(const std::string&);
};
#include "ui_editor_serialization.h"
static json GetWidgetTypeSizesJson() { return json::object(); }
static void SetWidgetTypeSizesFromJson(const json&) {}
#include "ui_editor_persistence.h"
#include "ui_markers.h"
static std::string Bytes(const std::filesystem::path& file)
{
	std::ifstream input(file, std::ios::binary);
	return { std::istreambuf_iterator<char>(input), {} };
}
static void CheckThemes()
{
	const auto directory = std::filesystem::temp_directory_path() / std::format("csx-theme-test-{}-{}", GetCurrentProcessId(), GetTickCount64());
	ThemeManager manager{ directory };
	const auto file = directory / "Custom.json";
	std::string error;
	Require(manager.SaveTheme("Custom", { { "scale", 1 } }, "Custom", "Description", error), "initial theme save succeeds");
	Require(error.empty() && manager.refreshes == 1, "successful save refreshes discovery");
	const auto original = Bytes(file);
	Require(json::parse(original)["Theme"]["scale"] == 1, "saved theme is complete JSON");
	Require(SetFileAttributesW(file.c_str(), FILE_ATTRIBUTE_READONLY), "mark destination read-only");
	const bool saved = manager.SaveTheme("Custom", { { "scale", 2 } }, "Custom", "Changed", error);
	const auto retained = Bytes(file);
	SetFileAttributesW(file.c_str(), FILE_ATTRIBUTE_NORMAL);
	Require(!saved && !error.empty(), "replacement failure is reported");
	Require(retained == original && manager.refreshes == 1, "failed save retains exact original and discovery");
	Require(Util::FileHelpers::directWriteAttempts == 0, "theme saves explicitly disable destructive write fallback");
	Require(manager.SaveTheme("Custom", { { "scale", 3 } }, "Custom", "Updated", error), "subsequent save recovers");
	Require(json::parse(Bytes(file))["Theme"]["scale"] == 3, "successful replacement contains new values");
	Require(!manager.SaveTheme("default", {}, "", "", error), "built-in names are protected");
	Require(!manager.SaveTheme("", {}, "", "", error), "empty names are rejected");
	Require(!manager.SaveTheme(" default. ", {}, "", "", error), "sanitized built-in names are protected");
	const auto savedCustom = Bytes(file);
	Require(!manager.SaveTheme("custom", {}, "", "", error, false), "creation never overwrites an existing case-insensitive name");
	Require(Bytes(file) == savedCustom, "failed creation retains the prior theme bytes");
	Require(manager.SaveTheme("Fresh", {}, "", "", error, false), "creation succeeds for a new file");
	Require(!Util::FileHelpers::WriteTextFileAtomic(file, "truncated", error, true, false) && Bytes(file) == savedCustom, "create-only policy also prevents destructive fallback");
	Require(Util::FileHelpers::directWriteAttempts == 0, "create-only writes never enter fallback");
	manager.failRefresh = true;
	Require(!manager.SaveTheme("Other", {}, "", "", error) && !error.empty(), "discovery exceptions become feedback");
	for (const auto& entry : std::filesystem::directory_iterator(directory))
		Require(entry.path().extension() == ".json", "no staging files remain");
	std::filesystem::remove_all(directory);
}
static void CheckAtomicJsonWrites()
{
	const auto root = std::filesystem::temp_directory_path() / std::format("csx-json-write-test-{}-{}", GetCurrentProcessId(), GetTickCount64());
	const auto directory = root / std::filesystem::path(u8"Shared_\u00e9_\u6f22");
	Require(std::filesystem::create_directories(directory), "JSON writes own a fresh Unicode test directory");
	const auto file = directory / "Settings.json";
	auto temporary = file;
	temporary += ".tmp";
	auto backup = file;
	backup += ".bak";
	std::ofstream(temporary) << "user temporary bytes";
	std::ofstream(backup) << "user backup bytes";
	std::string error;
	Require(Util::FileHelpers::WriteTextFileAtomic(file, json{ { "revision", 1 } }.dump(), error, false), "atomic JSON writes support Unicode destinations");
	Require(json::parse(Bytes(file))["revision"] == 1 && error.empty(), "atomic writes produce complete JSON");
	Require(Util::FileHelpers::WriteTextFileAtomic(file, json{ { "revision", 2 } }.dump(), error, false), "atomic JSON writes replace existing settings");
	const auto original = Bytes(file);
	Require(SetFileAttributesW(file.c_str(), FILE_ATTRIBUTE_READONLY), "mark saved JSON read-only");
	const bool saved = Util::FileHelpers::WriteTextFileAtomic(file, json{ { "revision", 3 } }.dump(), error, false);
	const auto retained = Bytes(file);
	SetFileAttributesW(file.c_str(), FILE_ATTRIBUTE_NORMAL);
	Require(!saved && !error.empty() && retained == original, "a failed write preserves existing JSON and reports the error");
	Require(Bytes(temporary) == "user temporary bytes" && Bytes(backup) == "user backup bytes", "atomic writes never touch unrelated .tmp or .bak files");
	Require(Util::FileHelpers::directWriteAttempts == 0, "disabling direct fallback prevents destructive writes");
	for (const auto& entry : std::filesystem::directory_iterator(directory))
		Require(entry.path() == file || entry.path() == temporary || entry.path() == backup, "atomic writes leave no staging files after success or failure");
	std::filesystem::remove_all(root);
}

static void CheckSettingsMigration()
{
	const auto root = std::filesystem::temp_directory_path() / std::format("csx-migration-{}-{}", GetCurrentProcessId(), GetTickCount64());
	Require(std::filesystem::create_directories(root), "migration owns a fresh test directory");
	const auto path = root / "SettingsUser.json";
	const auto backup = root / "SettingsUser.json.legacy.bak";
	std::string error;
	const std::string ambiguous = R"({"Disable at Boot":{"Upscaling":true},"Disable at Boot":null,"enabled":false,"unknown":[0,null]})";
	std::ofstream(path, std::ios::binary) << ambiguous;
	const auto recoverable = json::parse(ambiguous);
	auto source = recoverable;
	source["Menu"] = { { "FirstTimeSetupCompleted", true }, { "ToggleKey", 35 }, { "CSEditorToggleKey", 0 } };
	Require(!SettingsSerialization::WriteCheckedPatchAtomic(path, recoverable, source, error) && !error.empty() && Bytes(path) == ambiguous,
		"setup cannot collapse duplicate boot sections before migration");
	std::ofstream(path, std::ios::binary) << recoverable;
	Require(SettingsSerialization::WriteCheckedPatchAtomic(path, recoverable, source, error) &&
				json::parse(Bytes(path)) == source && !std::filesystem::exists(backup),
		"checked setup preserves the boot section and defers the backup to migration");
	const auto original = Bytes(path);
	Require(!SettingsSerialization::WriteCheckedPatchAtomic(path, recoverable, source, error) && Bytes(path) == original,
		"setup must reject a stale source");
	auto converted = source;
	converted["Disable at Boot"] = json::object();
	Require(SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_READONLY), "make migration replacement fail");
	const bool failedWrite = SettingsSerialization::WriteMigratedFileAtomic(path, source, converted, error);
	SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
	Require(!failedWrite && Bytes(path) == original && Bytes(backup) == original,
		"failed migration preserves source bytes and a verified backup without a direct-write fallback");
	Require(SettingsSerialization::WriteMigratedFileAtomic(path, source, converted, error) && json::parse(Bytes(path)) == converted,
		"migration retries using the identical verified backup");
	Require(Bytes(backup) == original && !std::filesystem::exists(root / "SettingsUser.json.legacy.1.bak"),
		"retry neither replaces nor duplicates the original backup");
	Require(!SettingsSerialization::WriteMigratedFileAtomic(path, source, converted, error) && json::parse(Bytes(path)) == converted,
		"a source changed since preparation cannot be overwritten");
	std::ofstream(path, std::ios::binary | std::ios::trunc) << "{\"enabled\": true}";
	Require(SettingsSerialization::WriteMigratedFileAtomic(path, json{ { "enabled", true } }, converted, error) &&
				Bytes(backup) == original && Bytes(root / "SettingsUser.json.legacy.1.bak") == "{\"enabled\": true}",
		"a different legacy source receives a new backup without replacing the prior one");
	const std::string duplicate = "{\"enabled\": true, \"enabled\": false}";
	std::ofstream(path, std::ios::binary | std::ios::trunc) << duplicate;
	Require(!SettingsSerialization::WriteMigratedFileAtomic(path, json::parse(duplicate), converted, error) && Bytes(path) == duplicate,
		"ambiguous duplicate keys are retained instead of collapsed by migration");
	const auto chunked = source.dump() + "\r\n" + std::string(8192, ' ');
	std::ofstream(path, std::ios::binary | std::ios::trunc) << chunked;
	Require(SettingsSerialization::WriteMigratedFileAtomic(path, source, converted, error) &&
				Bytes(root / "SettingsUser.json.legacy.2.bak") == chunked,
		"bounded reads preserve exact source bytes across multiple chunks");
	const auto oversized = std::string("{}") + std::string(16 * 1024 * 1024 - 1, ' ');
	std::ofstream(path, std::ios::binary | std::ios::trunc) << oversized;
	Require(!SettingsSerialization::WriteMigratedFileAtomic(path, json::object(), converted, error) && Bytes(path) == oversized &&
				!std::filesystem::exists(root / "SettingsUser.json.legacy.3.bak"),
		"the byte limit rejects growth before backing up or replacing settings");
	Require(Util::FileHelpers::directWriteAttempts == 0, "migration always requires atomic replacement");
	std::filesystem::remove_all(root);
}

static void CheckMarkers()
{
	EditorWindow editor;
	auto& markers = editor.settings.recordMarkers;
	markers.clear();
	Require(editor.AddRecordMarker() && editor.AddRecordMarker() && editor.AddRecordMarker(), "create markers");
	markers["New marker 2"] = { 1, 0, 0, 1 };
	editor.DeleteRecordMarker("New marker 1");
	Require(editor.AddRecordMarker() && markers.size() == 3, "add after deletion fills unused name");
	Require(markers.at("New marker 2").x == 1, "existing marker is not overwritten");
	editor.settings.markedRecords["record"] = "New marker 0";
	editor.markerLabelBuffers["New marker 0"] = "stale old";
	editor.markerLabelBuffers["Renamed"] = "stale destination";
	Require(editor.RenameRecordMarker("New marker 0", "Renamed").empty(), "rename succeeds");
	Require(editor.settings.markedRecords.at("record") == "Renamed", "rename updates record references");
	Require(!editor.markerLabelBuffers.contains("Renamed") && !editor.markerLabelBuffers.contains("New marker 0"), "rename invalidates both edit buffers");
	Require(!editor.RenameRecordMarker("Renamed", "New marker 2").empty(), "duplicate rename rejected");
	Require(!editor.RenameRecordMarker("Renamed", "").empty(), "empty rename rejected");
	Require(editor.RenameRecordMarker("Renamed", "New marker 0").empty(), "rename back succeeds without stale draft");
	editor.DeleteRecordMarker("New marker 0");
	Require(editor.settings.markedRecords.empty(), "deletion removes dangling references");
	while (markers.size() < EditorWindow::maxRecordMarkers) Require(editor.AddRecordMarker(), "fill marker capacity");
	Require(!editor.AddRecordMarker(), "marker capacity enforced");
}
static void CheckEditorScale()
{
	for (const float scale : { 0.5f, 0.75f, 1.0f, 1.35f, 2.0f }) {
		EditorWindow editor;
		editor.settings.editorUIScale = scale;
		editor.SaveSettings();
		EditorWindow reopened;
		reopened.j = json::parse(editor.j.dump());
		reopened.LoadSettings();
		Require(reopened.settings.editorUIScale == scale, "editor scale survives serialized settings reload");
	}
	EditorWindow editor;
	editor.j = { { "autoApplyChanges", false } };
	editor.LoadSettings();
	Require(editor.settings.editorUIScale == 1.0f, "legacy editor settings default to 100 percent");
	for (const auto [saved, expected] : { std::pair{ -1.0f, 0.5f }, std::pair{ 9.0f, 2.0f } }) {
		editor.j = { { "editorUIScale", saved } };
		editor.LoadSettings();
		Require(editor.settings.editorUIScale == expected, "editor scale is clamped on load");
	}
	editor.settings.editorUIScale = std::numeric_limits<float>::quiet_NaN();
	editor.SanitizeSettings();
	Require(editor.settings.editorUIScale == 1.0f, "non-finite editor scale falls back to 100 percent");
}
static void CheckInputBoundaries()
{
	for (const auto* invalid : { "12junk~Skyrim.esm", "-1~A.esp", "+1", " 1", "1~", "1~A~B", "100000000", "0x", "" })
		Require(Util::ParseSpid(invalid).localFormId == 0, "malformed IDs must not resolve a partial form");
	const auto valid = Util::ParseSpid("0X12ab~Skyrim.esm");
	Require(valid.localFormId == 0x12AB && valid.pluginName == "Skyrim.esm", "valid portable IDs retain their plugin");
	Require(Util::ParseSpid("FFFFFFFF").localFormId == 0xFFFFFFFF, "bare full-width IDs remain supported");
	for (const auto* empty : { ".", "..", " - . ", "...", "---" })
		Require(Util::FileHelpers::SanitizeFileName(empty).empty(), "trimmed dot-only names must be rejected");
	for (const std::string character : { "\xC3\xA9", "\xE6\xBC\xA2", "\xF0\x9F\x98\x80" }) {
		for (std::size_t prefix = 251; prefix < 256; ++prefix) {
			const auto original = std::string(prefix, 'x') + character + "tail";
			const auto result = Util::FileHelpers::SanitizeFileName(original);
			const auto expectedSize = prefix + character.size() <= 255 ? 255 : prefix;
			Require(result == original.substr(0, expectedSize), "truncation preserves a complete UTF-8 prefix");
		}
	}
	const auto directory = std::filesystem::temp_directory_path() / std::format("csx-bounded-read-{}-{}", GetCurrentProcessId(), GetTickCount64());
	std::filesystem::create_directories(directory);
	const auto file = directory / "input.json";
	const auto write = [&](const std::string& bytes) { std::ofstream out(file, std::ios::binary | std::ios::trunc); out << bytes; };
	json result = { { "retained", true } };
	std::string error;
	write("{\"ok\":1}");
	Require(Util::FileHelpers::ReadJsonFile(file, result, error, 8) == Util::FileHelpers::JsonFileReadResult::Success && result["ok"] == 1, "exact-limit JSON succeeds");
	const auto previous = result;
	for (const auto& bytes : { std::string("{\"ok\":1} "), std::string("{broken}"), std::string("{} junk") }) {
		write(bytes);
		Require(Util::FileHelpers::ReadJsonFile(file, result, error, 8) == Util::FileHelpers::JsonFileReadResult::Error && result == previous && !error.empty(), "oversize or malformed reads preserve the previous document");
	}
	Require(Util::FileHelpers::ReadJsonFile(file, result, error, (std::numeric_limits<std::size_t>::max)()) == Util::FileHelpers::JsonFileReadResult::Error, "overflowing limits fail before allocation");
	std::filesystem::remove(file);
	Require(Util::FileHelpers::ReadJsonFile(file, result, error, 8) == Util::FileHelpers::JsonFileReadResult::NotFound && result == previous, "missing input retains prior state");
	std::filesystem::remove(directory);
}

int main()
{
	try {
		CheckThemes();
		CheckAtomicJsonWrites();
		CheckSettingsMigration();
		CheckMarkers();
		CheckEditorScale();
		CheckInputBoundaries();
		std::cout << "UI persistence regressions passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
