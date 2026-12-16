#include "FeaturePresets.h"

#include "Feature.h"
#include "FeatureSettingsScope.h"
#include "Menu/PerformancePage.h"
#include "Menu/SettingsPage.h"
#include "Presets/LookProfiles.h"
#include "Presets/PerformancePolicy.h"
#include "Presets/SettingsDomains.h"
#include <REL/Module.h>
#include <algorithm>
#include <format>
#include <map>
#include <stdexcept>

namespace MenuUI::FeaturePresets
{
	namespace
	{
		// Accessed by the same serialized settings/UI owner as native feature presets.
		std::map<std::string, std::string, std::less<>> selections;

		std::string_view Resolve(Feature& feature, std::string_view name)
		{
			if (name != PerformancePresets::Automatic)
				return name;
			const auto resolved = PerformancePresets::Resolve(feature.GetShortName(), name, *PerformancePresets::Hardware(), REL::Module::IsVR());
			return feature.ResolveAutomaticPerformancePreset(resolved);
		}

		std::string SelectedPreset(Feature& feature, bool native)
		{
			const auto name = feature.GetShortName();
			const auto found = selections.find(name);
			if (found != selections.end() && found->second.empty())
				return {};
			const auto current = feature.GetPerformancePresetName();
			if (found == selections.end())
				return current;
			const auto expected = Resolve(feature, found->second);
			return current == expected ? (native ? current : found->second) : std::string{};
		}
	}

	std::vector<std::string> Names(const Feature& feature)
	{
		auto names = feature.GetPerformancePresetNames();
		if (!names.empty())
			names.insert(names.begin(), std::string(PerformancePresets::Automatic));
		return names;
	}

	bool Apply(Feature& feature, std::string_view name)
	{
		const auto names = Names(feature);
		if (std::ranges::find(names, name) == names.end())
			return false;
		const auto featureName = feature.GetShortName();
		const bool preserveSwitch = Presets::LookProfiles::Get().ControlsFeatureSwitch(featureName);
		const bool wasEnabled = preserveSwitch && feature.IsPerformanceToggleEnabled();
		nlohmann::json before;
		if (Presets::HasProfileSettings(featureName))
			feature.SaveSettings(before);
		if (!feature.ApplyPerformancePreset(Resolve(feature, name)))
			return false;
		if (preserveSwitch && feature.IsPerformanceToggleEnabled() != wasEnabled) {
			feature.SetPerformanceToggleEnabled(wasEnabled);
			if (feature.IsPerformanceToggleEnabled() != wasEnabled)
				return false;
		}
		if (before.is_object()) {
			nlohmann::json after;
			feature.SaveSettings(after);
			const auto appearance = Presets::SelectDomain(featureName, before, Presets::SettingsDomain::Appearance);
			auto retained = Presets::ReplaceAppearance(featureName, after, appearance);
			if (featureName == "ScreenSpaceGI" && (before.value("EnableGI", false) || before.value("EnableExperimentalSpecularGI", false)) && before.contains("ResourceProfile"))
				retained["ResourceProfile"] = before["ResourceProfile"];
			if (retained != after)
				feature.LoadSettings(retained);
		}
		selections[feature.GetShortName()] = name;
		return true;
	}

	std::string Selected(Feature& feature)
	{
		return SelectedPreset(feature, false);
	}

	void Clear(Feature& feature) { selections[feature.GetShortName()].clear(); }

	nlohmann::json Save()
	{
		auto result = nlohmann::json::object();
		for (auto* feature : Feature::GetFeatureList())
			if (const auto found = selections.find(feature->GetShortName()); found != selections.end())
				result[feature->GetName()] = found->second;
		return result;
	}

	nlohmann::json Status()
	{
		auto result = nlohmann::json::object();
		for (auto* feature : Feature::GetFeatureList())
			if (!feature->GetPerformancePresetNames().empty())
				result[feature->GetShortName()] = Selected(*feature);
		return result;
	}

	void Load(const nlohmann::json& values)
	{
		std::map<std::string, std::string, std::less<>> next;
		if (!values.is_object() || values.size() > 128)
			throw std::invalid_argument("Invalid feature preset selections");
		for (auto* feature : Feature::GetFeatureList()) {
			const auto found = values.find(feature->GetName());
			if (found == values.end())
				continue;
			if (!found->is_string())
				throw std::invalid_argument("Invalid feature preset name");
			const auto& name = found->get_ref<const std::string&>();
			if (name.size() > 128)
				throw std::invalid_argument("Feature preset name is too long");
			const auto names = Names(*feature);
			if (names.empty() || (!name.empty() && std::ranges::find(names, name) == names.end()))
				throw std::invalid_argument("Unknown preset for " + feature->GetShortName() + ": " + name);
			next[feature->GetShortName()] = name;
		}
		selections = std::move(next);
	}

	void LoadFeature(Feature& feature, const nlohmann::json& settings)
	{
		auto values = Save();
		if (const auto* value = FeatureSettingsScope::PresetSelection(settings, feature.GetName()))
			values[feature.GetName()] = *value;
		else
			values.erase(feature.GetName());
		Load(values);
	}

	void Draw(Feature& feature, const char* id, Description description)
	{
		const auto names = feature.GetPerformancePresetNames();
		if (names.empty())
			return;
		MenuUI::SectionPanelScope sectionPanels;
		SectionHeading("Quality preset");
		const auto selected = SelectedPreset(feature, true);
		const auto* reason = PerformancePage::FeaturePresetBlockReason(&feature);
		struct CardText
		{
			std::string description, tooltip;
		};
		std::vector<CardText> text;
		text.reserve(names.size());
		for (const auto& name : names) {
			const std::string detail(description ? description(name) : "Apply this quality preset.");
			text.push_back({ detail, std::format("{} Applies once; individual settings remain editable. Click again to deselect and keep its values.", detail) });
		}
		std::vector<Choice> choices;
		choices.reserve(names.size());
		for (std::size_t index = 0; index < names.size(); ++index)
			choices.push_back({ names[index].c_str(), names[index].c_str(), text[index].description.c_str(),
				reason ? reason : text[index].tooltip.c_str(), reason == nullptr, selected == names[index] });
		const int clicked = ChoiceCards(id, -1, choices, nullptr, true);
		if (clicked >= 0) {
			const auto& name = names[clicked];
			const auto result = PerformancePage::ApplyFeaturePreset(feature.GetShortName(), selected == name ? std::string_view{} : name);
			if (!result.value("accepted", false))
				PageNotice(result.value("error", "Could not apply the quality preset."), NoticeKind::Unavailable);
		}
	}
}
