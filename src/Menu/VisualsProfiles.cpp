#include "VisualsProfiles.h"

#include "Presets/LookProfiles.h"
#include "Presets/LookSceneRuntime.h"
#include "ProfileExchange.h"
#include "SettingsPage.h"
#include "Utils/UI.h"

namespace MenuUI
{
	namespace
	{
		constexpr const char* importExportInstructions = R"(Import:
- Compatible CSX settings JSON: extract Visuals, Interface & controls, or both. Importing saved Visuals requires the matching Presets folder beside the JSON. Interface-only imports combine saved preferences with available companion defaults without requiring visual assets; use Export mod folder for a complete transferable copy.
- Neural Rendering is optional. Its settings are skipped without the runtime DLL. With the DLL installed, supported tuning is applied; rejected NR settings or activation do not block the rest of the preset. See warnings for skipped settings.
- Visuals pack: choose its folder, preset.json or <folder-name>.json. Keep all companion files together.
- Older Visuals / Adaptive Balance JSON: full or partial appearance profiles, including saved places. Turn off Interface & controls for these or packs that contain no interface preferences.
- Exported mod folder or SettingsModlist.json: choose only the settings included in the package. Keep its Presets folder beside the JSON when visuals are included. Extract ZIP/7z archives first.
- After Import settings, review the result. Save settings keeps it for future sessions.
- Import different names to keep multiple presets. Click a tile to switch with its personal edits. Its restore icon recovers supplied appearance, feature switches and any included interface preferences. Restore CSX defaults is a separate action.

Contents:
- Visuals: supported appearance across CSX, saved places, profile scene rules and visual feature switches. These switches can affect performance.
- Interface & controls: supported theme/menu preferences, keyboard/VR bindings, VR menu placement and overlay appearance.
- Excluded: hardware selection, performance preset/tuning choices, shader compilation settings, diagnostic state, first-time setup and separate editor weather/form attachments.

Export:
- Visuals and Interface & controls are selected by default. Choose a destination and a new name; deselect a domain to transfer only the other. Export mod folder captures only those settings under <name>/SKSE/Plugins/CommunityShaders/: SettingsModlist.json plus Presets/<name>/ when Visuals is selected. It creates no full SettingsUser.json or ZIP.
- Open folder opens the export destination. Open <name>, then zip its SKSE folder. Install and enable the ZIP as a mod.
- On startup, the winning SettingsModlist.json supplies defaults; packages are not combined. Personal settings take precedence.)";
	}

	ProfileExchangeState& VisualsProfileExchange()
	{
		static ProfileExchangeState exchange;
		return exchange;
	}

	void DrawVisualsProfiles()
	{
		auto& exchange = VisualsProfileExchange();
		static ActionFeedback feedback;
		static auto catalog = nlohmann::json::object();
		auto& profiles = Presets::LookProfiles::Get();
		const auto refresh = [&] { catalog = profiles.Inspect(); };
		if (catalog.empty())
			refresh();
		InstructionsPanel("Import / Export Instructions", "##VisualsImportExportInstructions", importExportInstructions);
		MenuUI::SectionPanelScope sectionPanels;
		SectionHeading("Visuals profile");
		Util::AddTooltip("Profiles preserve appearance and supported feature switches across CSX when performance presets change. Save settings keeps your selection and edits. Export includes saved places and profile scene rules; separate editor weather and form attachments are not included.");
		if (ImGui::Button("Refresh profiles"))
			refresh();
		Util::AddTooltip("Refresh the installed Visuals profile library.");
		const auto* blocked = profiles.MutationBlockReason();
		struct Card
		{
			std::string id, name, detail, help;
			bool enabled;
		};
		std::vector<Card> text{ { "", "Installed settings", "Your original appearance settings.", "Restore the installed appearance and its personal edits.", !blocked } };
		int selected = profiles.ActiveId().empty() ? 0 : -1;
		for (const auto& pack : catalog.value("packs", nlohmann::json::array())) {
			const auto description = pack["manifest"].find("description");
			std::string help = description != pack["manifest"].end() && description->is_string() ? description->get<std::string>() : "";
			for (const auto* key : { "errors", "unavailable", "notices" })
				for (const auto& message : pack[key]) help += "\n" + message.get<std::string>();
			const bool compatible = pack["compatible"].get<bool>();
			text.push_back({ pack["id"], pack["name"], pack["summary"], help, !blocked && compatible });
			if (pack["id"] == profiles.ActiveId())
				selected = static_cast<int>(text.size()) - 1;
		}
		std::vector<Choice> cards;
		for (const auto& item : text) {
			auto& card = cards.emplace_back(item.id.c_str(), item.name.c_str(), item.detail.c_str(), item.help.c_str(), item.enabled);
			if (!item.id.empty())
				card.restoreTooltip = blocked ? blocked : !item.enabled ? item.help.c_str() :
				                                                          "Restore supplied preset: select this preset and restore its supplied appearance, scenes, feature switches and included interface preferences. Save settings to keep the restored values.";
		}
		if (selected == -1)
			PageNotice("Active profile is not listed. Refresh profiles.", NoticeKind::Unavailable);
		int restored = -1;
		const int clicked = ChoiceCards("Visuals profiles", selected, cards, nullptr, false, &restored);
		if (restored >= 0) {
			feedback.error = !profiles.Restore(feedback.message, text[restored].id);
			if (!feedback.error)
				feedback.message = "Supplied preset restored. Save settings to keep it.";
		} else if (clicked >= 0 && clicked != selected) {
			feedback.error = !(clicked == 0 ? profiles.Clear(feedback.message) : profiles.Select(text[clicked].id, feedback.message));
			if (!feedback.error)
				feedback.message = "Profile applied. Save settings to keep it.";
		}
		static const auto exportPath = Presets::LookProfiles::ExportPath();
		DrawProfileExchange(exchange, "Import / export", Presets::LookProfiles::RootPath(), true, blocked, [&](const auto& source, const auto& name) {
				feedback.error = !profiles.ImportModlist(source, name, feedback.message, exchange.includeVisuals, exchange.includeInterface);
				if (feedback.error) feedback.message = "Import failed: " + feedback.message;
				if (!feedback.error) { feedback.message.clear(); refresh(); } }, [&](const auto& folder, const auto& name) {
				feedback.error = !profiles.ExportModlist(name, feedback.message, folder, exchange.includeVisuals, exchange.includeInterface);
				if (feedback.error) feedback.message = "Export failed: " + feedback.message;
				if (!feedback.error) { feedback.message = "Mod folder exported. Zip its contents to share it."; refresh(); } }, exportPath);
		if (profiles.HasUnsavedImport())
			PageNotice("Imported settings are not yet saved. Save settings to keep your profile and changes.", NoticeKind::Pending);
		if (!profiles.GetModlistError().empty())
			PageNotice("Modlist settings unavailable.", NoticeKind::Error, profiles.GetModlistError());
		if (!profiles.GetOptionalSettingsWarning().empty())
			PageNotice("Some Neural Rendering settings were skipped.", NoticeKind::Unavailable, profiles.GetOptionalSettingsWarning());
		if (!profiles.GetLoadError().empty())
			PageNotice("Saved Visuals profile unavailable.", NoticeKind::Unavailable, profiles.GetLoadError());
		if (profiles.IndirectLightingRestartPending())
			PageNotice("Restart needed for the visual profile's indirect lighting.", NoticeKind::Pending,
				"Save CSX settings and restart the game to allocate the required Screen Space GI resources.");
		const auto overrides = profiles.VisualFeatureOverrides();
		if (!overrides.empty()) {
			std::string names;
			for (const auto& feature : overrides) {
				if (!names.empty())
					names += ", ";
				names += feature.get<std::string>();
			}
			PageNotice("Your feature choices differ from the visual profile.", NoticeKind::Information, names);
		}
		if (catalog.contains("discoveryError"))
			PageNotice("Could not read the profile library.", NoticeKind::Error, catalog["discoveryError"].get<std::string>());
		if (!Presets::LookSceneRuntime::Error().empty())
			PageNotice("Visuals scene rules stopped.", NoticeKind::Error, Presets::LookSceneRuntime::Error());
		const auto summary = std::string_view(feedback.message).substr(0, feedback.message.find('\n'));
		PageNotice(summary, feedback.error ? NoticeKind::Error : NoticeKind::Information, feedback.message);
	}
}
