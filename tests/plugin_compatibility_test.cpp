#include <Windows.h>
#include <string>

namespace
{
	bool denyInspection{};
	bool denyDetailInspection{};
	std::wstring simulatedLoadedModule;
	HMODULE ProbeModuleHandle(LPCWSTR name)
	{
		if (!simulatedLoadedModule.empty() && CompareStringOrdinal(name, -1, simulatedLoadedModule.c_str(), -1, TRUE) == CSTR_EQUAL)
			return GetModuleHandleW(L"kernel32.dll");
		return GetModuleHandleW(name);
	}

	DWORD ProbeAttributes(LPCWSTR path)
	{
		const std::wstring_view pathView(path);
		const bool detail = pathView.ends_with(L"CREDITS.md");
		if (!(detail ? denyDetailInspection : denyInspection))
			return GetFileAttributesW(path);
		SetLastError(ERROR_ACCESS_DENIED);
		return INVALID_FILE_ATTRIBUTES;
	}
}

#define GetFileAttributesW ProbeAttributes
#define GetModuleHandleW ProbeModuleHandle
#include "Compatibility.h"
#undef GetModuleHandleW
#undef GetFileAttributesW
#include <algorithm>
#include <format>
#include <fstream>
#include <iostream>
#include <iterator>
#include <list>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

using namespace std::literals;
namespace fs = std::filesystem;

namespace
{
	std::list<std::string> errors;
	std::vector<std::string> logged;
	fs::path gameData;

	struct StartupFailure : std::runtime_error
	{
		using std::runtime_error::runtime_error;
	};

	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}
}

namespace logger
{
	void error(std::string_view, const std::string& message) { logged.push_back(message); }
}
namespace stl
{
	[[noreturn]] void report_and_fail(std::string_view message)
	{
		throw StartupFailure(std::string(message));
	}

	std::optional<std::string> utf16_to_utf8(const wchar_t* name)
	{
		std::string result;
		while (*name)
			result += static_cast<char>(*name++);
		return result;
	}
}
namespace Util::PathHelpers
{
	fs::path GetDataPath() { return gameData; }
}

namespace
{
#include "plugin_compatibility_under_test.h"

	struct Fixture
	{
		fs::path root, oldCurrentPath;
		Fixture()
		{
			wchar_t temporary[MAX_PATH]{};
			const auto length = GetTempPathW(MAX_PATH, temporary);
			Require(length > 0 && length < MAX_PATH, "temporary path unavailable or truncated");
			root = fs::path(temporary) / std::format("csx-plugin-compatibility-{}-{}", GetCurrentProcessId(), GetTickCount64());
			Require(fs::create_directory(root), "test fixture must be newly created");
			gameData = root / L"Game with spaces" / L"Data";
			fs::create_directories(gameData / L"SKSE" / L"Plugins");
			fs::create_directory(root / L"unrelated working directory");
			oldCurrentPath = fs::current_path();
			fs::current_path(root / L"unrelated working directory");
		}
		~Fixture()
		{
			std::error_code error;
			fs::current_path(oldCurrentPath, error);
			fs::remove_all(root, error);
		}
	};

	template <class Action>
	void ExpectStartupFailure(Action action, std::string_view expected)
	{
		bool reported{};
		try {
			action();
		} catch (const StartupFailure& error) {
			const std::string_view text(error.what());
			reported = text.find(expected) != std::string_view::npos &&
			           text.find("CSX cannot start") != std::string_view::npos &&
			           text.find("restart Skyrim") != std::string_view::npos;
		}
		Require(reported, "startup errors must immediately use the native fatal-reporting path");
	}

	void ExpectBlockedPlugin(const Compatibility::IncompatiblePlugin& plugin)
	{
		errors.clear();
		logged.clear();
		ExpectStartupFailure([] { CheckIncompatiblePlugins(); }, plugin.reason.empty() ? "Incompatible DLL" : plugin.reason);
		Require(errors.size() == 1 && logged.size() == 1, "each blacklisted DLL must stop startup immediately");
		Require(errors.front().find(stl::utf16_to_utf8(plugin.dll).value()) != std::string::npos,
			"startup failure must identify the conflicting plugin path");
		if (std::wstring_view(plugin.dll) == L"CSSpotlightFix.dll") {
			for (const auto* instruction : {
					 "Disable CS Spotlight Fade Fix in your mod manager, then restart Skyrim",
					 "superseded by CSX Visuals",
					 "Visuals > Global > Lighting",
					 "enable Show Detailed Lighting Controls",
					 "Spotlights and Linear Spotlights" })
				Require(errors.front().find(instruction) != std::string::npos,
					"spotlight conflict must explain disabling the mod and finding the replacement controls");
		}
		if (std::wstring_view(plugin.dll) == L"HorizonFix.dll") {
			Require(errors.front().find("superseded by CSX's built-in Water Horizon implementation") != std::string::npos &&
						errors.front().find("Disable HorizonFix in your mod manager, then restart Skyrim") != std::string::npos &&
						errors.front().find("Visuals > Global > Water > Water Horizon") != std::string::npos,
				"horizon conflict must explain disabling the mod and finding the shared replacement controls");
		}
	}

	void Run()
	{
		const auto bundledCredits = fs::current_path() / L"features" / L"Detail Maps" / L"Shaders" / L"DetailMaps" / L"Sets" / L"CSX-CREDITS.md";
		Fixture fixture;
		const auto plugins = gameData / L"SKSE" / L"Plugins";
		const Compatibility::IncompatiblePlugin blocked{ L"ShaderTools.dll" };
		for (const auto* required : { blocked.dll, Compatibility::externalReverseZ.dll, L"CSSpotlightFix.dll", L"HorizonFix.dll" })
			Require(std::ranges::count_if(Compatibility::incompatiblePlugins, [&](const auto& plugin) {
				return std::wstring_view(plugin.dll) == required;
			}) == 1,
				"each required incompatible plugin must have exactly one blacklist entry");
		auto probe = Compatibility::ProbePlugin(blocked, plugins);
		Require(!probe.present && !probe.error, "absent plugin reported as conflict or probe failure");
		probe = Compatibility::ProbePlugin(blocked, fixture.root / L"absent" / L"plugins");
		Require(!probe.present && !probe.error, "missing parent directory is not a probe failure");
		{
			std::ofstream stream(plugins / L"CSSpotLightFix.ini");
			stream << "retained spotlight settings";
			Require(stream.good(), "could not create the retained spotlight settings fixture");
		}
		CheckIncompatiblePlugins();
		Require(errors.empty() && logged.empty(), "retained spotlight settings without the DLL must not block startup");
		const auto detailSets = gameData / L"Shaders" / L"DetailMaps" / L"Sets";
		fs::create_directories(detailSets);
		const auto credits = detailSets / L"CREDITS.md";
		{
			std::ofstream file(credits);
			file << "# Other detail maps\nambientCG.com Rock050 Wood058";
		}
		CheckIncompatiblePlugins();
		Require(errors.empty(), "unrelated detail credits must not block startup");
		fs::copy_file(bundledCredits, credits, fs::copy_options::overwrite_existing);
		ExpectStartupFailure([] { CheckIncompatiblePlugins(); }, "standalone Detail Maps texture pack");
		Require(errors.back().find("Disable or uninstall Detail Maps") != std::string::npos,
			"standalone pack conflict must explain how to use the bundled feature");
		fs::rename(credits, detailSets / L"CSX-CREDITS.md");
		errors.clear();
		logged.clear();
		CheckIncompatiblePlugins();
		Require(errors.empty(), "bundled credits must not trigger the standalone pack check");
		denyDetailInspection = true;
		ExpectStartupFailure([] { CheckIncompatiblePlugins(); }, "Cannot check for the standalone Detail Maps texture pack");
		denyDetailInspection = false;
		errors.clear();
		logged.clear();
		for (const auto* module : { Compatibility::shadowFixes.dll, L"SPS.dll", L"po3_MoonMod.dll", L"po3_SplashesOfStorms.dll" }) {
			const auto file = plugins / module;
			{
				std::ofstream stream(file);
				stream << "feature-local compatibility fixture";
				Require(stream.good(), "could not create the companion plugin fixture");
			}
			for (bool loaded : { false, true }) {
				simulatedLoadedModule = loaded ? module : L"";
				Require(Compatibility::IsLoaded({ module }) == loaded,
					"feature-local ownership must distinguish an installed DLL from a loaded module");
				CheckIncompatiblePlugins();
				Require(errors.empty() && logged.empty(), "feature-local or supported companion DLL must not block CSX startup");
			}
			fs::remove(file);
			CheckIncompatiblePlugins();
			Require(errors.empty() && logged.empty(), "a loaded companion DLL outside the plugins directory must not block startup");
			simulatedLoadedModule.clear();
		}

		const auto installed = plugins / L"sHaDeRtOoLs.DlL";
		fs::create_directory(installed);
		probe = Compatibility::ProbePlugin(blocked, plugins);
		Require(!probe.present && !probe.error, "directory with a DLL name must not be blacklisted");
		fs::remove(installed);
		std::ofstream(installed) << "Not a loadable DLL";
		DWORD previousErrorMode{};
		// The intentionally invalid image must return an error without opening a modal dialog.
		Require(SetThreadErrorMode(GetThreadErrorMode() | SEM_FAILCRITICALERRORS, &previousErrorMode),
			"cannot suppress expected loader dialogs");
		const auto invalidModule = LoadLibraryW(installed.c_str());
		const auto restoredErrorMode = SetThreadErrorMode(previousErrorMode, nullptr);
		if (invalidModule)
			FreeLibrary(invalidModule);
		Require(restoredErrorMode, "cannot restore the thread error mode");
		Require(!invalidModule, "legacy probe must miss an unloadable DLL");
		ExpectStartupFailure([] { CheckIncompatiblePlugins(); }, "Incompatible DLL");
		Require(errors.size() == 1 && logged.size() == 1, "installed mixed-case DLL was missed from another CWD");
		Require(!Compatibility::IsLoaded(blocked), "detection must never load the conflicting DLL");
		Require(errors.front().find("ShaderTools.dll") != std::string::npos &&
					errors.front().find("Remove it to use CSX") != std::string::npos,
			"conflict must name the plugin and removal instruction");
		CheckIncompatiblePlugins();
		Require(errors.size() == 1 && logged.size() == 1, "rechecks duplicated the retained conflict");
		fs::remove(installed);
		errors.clear();
		logged.clear();

		const Compatibility::IncompatiblePlugin loaded{ L"KeRnEl32.DlL" };
		const auto legacy = LoadLibraryW((fixture.root / L"missing" / loaded.dll).c_str());
		if (legacy)
			FreeLibrary(legacy);
		Require(!legacy, "legacy path probe should miss an already-loaded module outside that path");
		denyInspection = true;
		probe = Compatibility::ProbePlugin(loaded, fixture.root / L"missing");
		Require(probe.present && !probe.error, "loaded modules must take precedence over file-inspection errors");
		for (const auto* relativePath : { L"skyrim-runtime-extender/KeRnEl32.DlL", L"skyrim-runtime-extender\\KeRnEl32.DlL" }) {
			const Compatibility::IncompatiblePlugin nestedLoaded{ relativePath };
			probe = Compatibility::ProbePlugin(nestedLoaded, fixture.root / L"missing");
			Require(probe.present && !probe.error, "nested plugin paths must detect loaded modules by basename");
		}
		probe = Compatibility::ProbePlugin(blocked, plugins);
		Require(!probe.present && probe.error, "inspection failure must not masquerade as absence");
		ExpectStartupFailure([] { CheckIncompatiblePlugins(); }, "Cannot check incompatible DLL");
		Require(errors.size() == 1 && logged.size() == 1, "inspection failure must be logged before stopping startup");
		denyInspection = false;

		for (const auto& plugin : Compatibility::incompatiblePlugins) {
			const auto file = plugins / plugin.dll;
			fs::create_directories(file.parent_path());
			fs::create_directory(file);
			probe = Compatibility::ProbePlugin(plugin, plugins);
			Require(!probe.present && !probe.error, "a plugin-named directory is not an installed DLL");
			fs::remove(file);
			{
				std::ofstream stream(file);
				stream << "unloadable conflict";
				Require(stream.good(), "could not create the installed conflict fixture");
			}
			ExpectBlockedPlugin(plugin);
			Require(!Compatibility::IsLoaded(plugin), "detection must never load an installed conflict");
			const fs::path disabledFile = file.wstring() + L".disabled";
			fs::rename(file, disabledFile);
			errors.clear();
			logged.clear();
			CheckIncompatiblePlugins();
			Require(errors.empty() && logged.empty(), "a fresh startup with the DLL disabled must not be blocked");
			fs::remove(disabledFile);
			simulatedLoadedModule = file.filename().wstring();
			ExpectBlockedPlugin(plugin);
			simulatedLoadedModule.clear();
		}
	}

}

int main()
{
	try {
		Run();
		std::cout << "Plugin compatibility detection and immediate startup reporting tests passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
