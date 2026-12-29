#include "ModlistSettings.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <stdexcept>
#include <utility>

namespace Presets::ModlistSettings
{
	namespace
	{
		const std::map<std::string_view, std::set<std::string_view>> fields{
			{ "Menu", { "AutoHideFeatureList", "CSEditorToggleKey", "EffectToggleKey", "GlobalScale", "HideOverviewTabs",
						  "NeuralRenderingToggleKey", "OverlayToggleKey", "RequireShiftToDock", "ScreenshotKey", "SelectedThemePreset",
						  "ShowCompilationHUDInVR", "SkipClearCacheConfirmation", "SkipConstraintWarning", "ToggleKey", "UseResolutionFont", "Theme" } },
			{ "VR", { "EnableDragToReposition", "EnableWandPointing", "KeepDesktopWindowFocusedForVRMenu", "StabilizeRenderScaleDesktopMirror", "ShowBothWandLasers",
						"UnlockMenuPositionAndSize", "UseRuntimeDefaultMenuNavigation", "VRControllerBindingsVersion", "VRMenuAttachController",
						"VRMenuAutoResetDistance", "VRMenuCloseKeys", "VRMenuControllerOffsetX", "VRMenuControllerOffsetY", "VRMenuControllerOffsetZ",
						"VRMenuOffsetX", "VRMenuOffsetY", "VRMenuOffsetZ", "VRMenuOpenKeys", "VRMenuPositioningMethod", "VRMenuScale",
						"VRNeuralRenderingToggleKeys", "VROverlayCloseKeys", "VROverlayOpenKeys", "WandAimPitchTrimDegrees", "attachMode",
						"comboTimeout", "dragHighlightColor", "kAutoHideSeconds", "menuOverlayPath", "mouseDeadzone", "mouseSpeed" } },
			{ "Performance Overlay", { "BackgroundOpacity", "Position", "PositionSet", "ShowBorder", "ShowCSPasses", "ShowDrawCalls",
										 "ShowFPS", "ShowInOverlay", "ShowPreFGFrameTimeGraph", "ShowRenderTargets", "ShowVRAM", "TextSize" } },
			{ "Weather Picker", { "Enabled", "Position", "PositionSet", "ShowInOverlay" } }
		};

		// Prior VR exports included this inert preference even when the overlay was hidden.
		constexpr auto kRetiredOverlayKey = "ShowPostFGFrameTimeGraph";

		void RemoveRetiredFlag(Json& parent, const char* section, const char* key)
		{
			auto values = parent.find(section);
			if (values == parent.end())
				return;
			const auto flag = values->find(key);
			if (flag == values->end() || !flag->is_boolean())
				return;
			values->erase(flag);
			if (values->empty())
				parent.erase(values);
		}

		void RemoveRetiredThemeFlag(Json& settings)
		{
			auto menu = settings.find("Menu");
			if (menu == settings.end() || !menu->contains("Theme"))
				return;
			RemoveRetiredFlag(*menu, "Theme", "BackgroundBlurEnabled");
			if (menu->empty())
				settings.erase(menu);
		}

		bool Key(const Json& value)
		{
			return value.is_number_integer() && value >= 0 && value <= 0x5ffff;
		}

		bool Bounded(const Json& value, unsigned depth = 0)
		{
			if (depth > 16 || value.size() > 512 || value.is_null())
				return false;
			if (value.is_number())
				return std::isfinite(value.get<double>()) && std::abs(value.get<double>()) <= 1000000;
			if (value.is_string())
				return value.get_ref<const std::string&>().size() <= 256 && value.get_ref<const std::string&>().find('\0') == std::string::npos;
			if (value.is_structured())
				for (const auto& child : value)
					if (!Bounded(child, depth + 1))
						return false;
			return true;
		}
	}

	bool OwnsSection(std::string_view section) { return fields.contains(section); }

	bool Owns(std::string_view section, std::string_view key)
	{
		const auto found = fields.find(section);
		return found != fields.end() && found->second.contains(key);
	}

	Json SelectInterface(const Json& settings)
	{
		Json result = Json::object();
		for (const auto& [section, values] : settings.items())
			if (values.is_object())
				for (const auto& [key, value] : values.items())
					if (Owns(section, key))
						result[section][key] = value;
		RemoveRetiredThemeFlag(result);
		return result;
	}

	bool ValidateInterface(const Json& settings, const Json& schema, std::string& error)
	{
		if (!settings.is_object() || !Bounded(settings)) {
			error = "Interface settings contain unsupported fields or values.";
			return false;
		}
		for (const auto& [section, values] : settings.items()) {
			if (!values.is_object() || values.empty()) {
				error = "Invalid interface section: /" + section;
				return false;
			}
			for (const auto& [key, value] : values.items()) {
				const auto path = "/" + section + "/" + key;
				bool valid = true;
				if (!Owns(section, key)) {
					valid = false;
				} else if (section == "Menu" && key.ends_with("Key")) {
					valid = Key(value) || (value.is_array() && value.size() <= 4 && std::ranges::all_of(value, Key));
				} else if (section == "VR" && key.ends_with("Keys")) {
					valid = Key(value) || (value.is_array() && value.size() <= 4);
					if (valid && value.is_array())
						for (const auto& binding : value)
							valid &= Key(binding) || (binding.is_object() && binding.size() == 2 && binding.contains("Device") && binding.contains("Key") &&
														 (binding["Device"] == "Both" || binding["Device"] == "Primary" || binding["Device"] == "Secondary" ||
															 binding["Device"] == "Keyboard" || binding["Device"] == "Mouse" || binding["Device"] == "Gamepad" ||
															 (binding["Device"].is_number_integer() && binding["Device"] >= 0 && binding["Device"] <= 5)) &&
														 Key(binding["Key"]) && binding["Key"] <= 0xffff);
				} else if (!schema.contains(section) || !schema[section].contains(key)) {
					valid = false;
				} else if (!ValidatePatch(value, schema[section][key], error, path)) {
					return false;
				}
				if (value.is_number() && key == "GlobalScale")
					valid &= value >= -1 && value <= 1;
				if (value.is_number() && (key == "VRMenuScale" || key == "TextSize"))
					valid &= value > 0 && value <= 4;
				if (!valid) {
					error = "Invalid interface preference: " + path;
					return false;
				}
			}
		}
		return true;
	}

	Json ReadInterface(Json settings, const Json& schema)
	{
		RemoveRetiredFlag(settings, "Performance Overlay", kRetiredOverlayKey);
		RemoveRetiredThemeFlag(settings);
		std::string error;
		if (!ValidateInterface(settings, schema, error))
			throw std::runtime_error(error);
		return settings;
	}

	Json PortableInterface(Json settings)
	{
		if (settings.contains("Menu") && settings["Menu"].contains("Theme"))
			settings["Menu"]["SelectedThemePreset"] = "";
		return settings;
	}

	Json Read(const std::filesystem::path& path, const Json& interfaceSchema)
	{
		auto document = ReadProfileDocument(path);
		if (document.value("format", std::string{}) != "CSX.ModlistSettings" || document.value("version", Json{}) != 1)
			throw std::runtime_error("Unsupported modlist settings format.");
		for (const auto& [key, value] : document.items()) {
			(void)value;
			if (key != "format" && key != "version" && key != "visualProfile" && key != "interface")
				throw std::runtime_error("Unknown modlist settings field: " + key);
		}
		const auto id = document.value("visualProfile", std::string{});
		if (!id.empty() && !IsPackId(id))
			throw std::runtime_error("Invalid modlist visual profile identifier.");
		auto preferences = ReadInterface(document.value("interface", Json::object()), interfaceSchema);
		if (id.empty() && preferences.empty())
			throw std::runtime_error("The modlist settings package is empty.");
		if (document.contains("interface"))
			document["interface"] = PortableInterface(std::move(preferences));
		return document;
	}

	bool HasOnlyPreferences(const Json& settings)
	{
		if (!settings.is_object())
			return false;
		for (const auto& [section, values] : settings.items()) {
			if (section == "Version")
				continue;
			if (!fields.contains(section) || !values.is_object())
				return false;
			for (const auto& [key, value] : values.items()) {
				if (section == "Performance Overlay" && key == kRetiredOverlayKey && value.is_boolean())
					continue;
				if (!Owns(section, key) && !(section == "Menu" && key == "FirstTimeSetupCompleted"))
					return false;
			}
		}
		return true;
	}

	void RemoveInherited(Json& settings, const Json& baseline, std::string_view onlySection)
	{
		for (const auto& [section, values] : baseline.items()) {
			if ((!onlySection.empty() && section != onlySection) || !settings.contains(section))
				continue;
			for (const auto& [key, value] : values.items())
				if (settings[section].contains(key) && settings[section][key] == value)
					settings[section].erase(key);
		}
	}
}
