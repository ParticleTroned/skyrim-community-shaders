#pragma once

#include "LookPack.h"
#include <functional>

struct Feature;

namespace Presets
{
	/** Owns selected Look baselines; feature serializers remain the source of settings values. */
	class LookProfiles
	{
	public:
		static LookProfiles& Get();
		/** Captures code defaults once, before settings or overrides have been loaded. */
		void CaptureFactorySettings();
		/** Hydrates selection and edits; temporary snapshots retain pending import feedback. */
		void Load(const Json& installedDefaults, const Json& userSettings, bool fromSavedSettings = true);
		/** Adds selection to full snapshots, including dirty-state snapshots. */
		void SaveSelection(Json& settings) const;
		/** Converts appearance to edits relative to the active pack without changing other fields. */
		bool PrepareSave(Json& settings, std::string& error, Feature* feature = nullptr) const;
		/** Retains the loaded saved state so migration never captures unrelated pending edits. */
		void StageLegacySettings(const Json& source, const Json& effective);
		/** Keeps the migration baseline synchronized with this session's narrow preference saves. */
		void AcceptLegacySettingsPatch(const Json& previous, const Json& saved);
		/** Seeds the first legacy save from its saved state, rejecting a replaced source file. */
		bool PrepareLegacySave(Json& settings, std::string& error) const;
		/** Adopts successfully written profile metadata without reloading any feature values. */
		bool AcceptSavedSettings(const Json& settings, std::string& error);
		/** Clears import feedback only after every part of a full user save succeeds. */
		void OnSettingsSaved(Feature* feature = nullptr)
		{
			if (!feature)
				importPendingSave = false;
		}
		/** Whether imported settings still require a full Save settings action. */
		bool HasUnsavedImport() const { return importPendingSave; }
		bool IsManaged() const { return managed; }
		/** Explicit default restoration clears pack ownership while retaining the new save contract. */
		void OnDefaultsRestored();
		/** Inspects installed packs without applying them. */
		Json Inspect();
		/** Selects one Look with its personal appearance, feature-switch and interface edits. */
		bool Select(const std::string& id, std::string& error, bool resetEdits = false);
		/** Returns to installed appearance and its saved personal edits. */
		bool Clear(std::string& error);
		/** Exports authored appearance and scene rules as a new upstream-shaped pack. */
		bool Export(const std::string& id, std::string& error, const std::filesystem::path& folder = {});
		/** Writes an installable mod folder with independently optional visuals and interface defaults. */
		bool ExportModlist(const std::string& id, std::string& error, const std::filesystem::path& folder = {}, bool visuals = true, bool includeInterface = true);
		/** Imports selected domains from a mod folder, descriptor, or original user settings JSON. */
		bool ImportModlist(const std::filesystem::path& source, const std::string& id, std::string& error, bool visuals = true, bool includeInterface = false);
		/** Reads the winning installed descriptor before user settings are overlaid. */
		void LoadModlistDefaults(Json& defaults);
		bool HasModlistDefaults() const { return !modlistDefaults.empty(); }
		const std::string& GetModlistError() const { return modlistError; }
		/** Default export folder under the runtime-specific SKSE log directory. */
		static std::filesystem::path ExportPath();
		/** Imports a pack folder or a legacy Visuals file, preserving the source. */
		bool Import(const std::filesystem::path& source, const std::string& id, std::string& error);
		/** Restores supplied appearance, switches and optional interface; an empty ID targets the active profile. */
		bool Restore(std::string& error, const std::string& id = {});
		/** Shared UI/API availability, including saves, comparisons and rejected full presets. */
		const char* MutationBlockReason() const;
		const std::string& GetLoadError() const { return loadError; }
		/** Reports optional settings skipped by the last profile application. */
		const std::string& GetOptionalSettingsWarning() const { return optionalSettingsWarning; }
		std::string ActiveName() const;
		std::string ActiveId() const { return selected.empty() ? std::string{} : selected.front().id; }
		/** Whether the selected visual profile owns this feature switch. */
		bool ControlsFeatureSwitch(std::string_view feature) const;
		Json VisualFeatureOverrides() const;
		bool IndirectLightingRestartPending() const;
		/** Records explicit user edits so scene layers cannot replace them. */
		void RecordUserEdits(const std::string& feature, const Json& before, const Json& after);
		/** Returns appearance values explicitly or individually changed from the active baseline. */
		Json PersonalAppearance(const std::string& feature, const Json& values) const;
		static std::filesystem::path RootPath();

	private:
		static bool HasVisualConflict(const Feature& feature, std::string_view name);
		Json Capture() const;
		Json Schemas() const { return Schemas(Capture()); }
		Json Schemas(Json schemas) const;
		bool Apply(const Json& candidate, std::string& error);
		Json Appearance(const Json& values) const;
		Json DocumentAppearance(const Json& settings) const;
		void PreparePersonalSettings(Json& settings, Feature* onlyFeature) const;
		Json BuildBase(const std::vector<LookPack>& packs) const;
		LookPack ReadInstalledPack(const std::string& id, const Json& schemas) const;
		LookPack ReadSavedSettings(const Json& document, const std::filesystem::path& source) const;
		Json ReadSavedInterface(const Json& document, const std::filesystem::path& source, const LookPack* pack = nullptr) const;
		void StoreSelectionEdits(Json& state, const Json& current, const Json& preferences, const Json& interior) const;
		static Json PresetInterface(const LookPack& pack, const Json& personal, const Json& userSettings = Json::object());
		bool Change(const std::vector<LookPack>& packs, bool resetEdits, std::string& error);
		bool ExportPack(const std::string& id, std::string& error, const std::filesystem::path& folder, const Json& preferences);
		bool InstallAndSelect(LookPack pack, const std::string& id, std::string& error);
		static Json CaptureInterface();
		static std::function<void()> CaptureInterfaceRollback();
		static void ApplyInterface(const Json& preferences);
		void ApplyModlistSwitches(const Json& switches, const Json& userSettings, Json& candidate);
		Json modlistDefaults = Json::object();
		Json interfaceBaseline = Json::object();
		bool followsModlist = false;
		bool importPendingSave = false;
		std::string modlistError;
		Json factory = Json::object();
		Json installed = Json::object();
		Json activeBase = Json::object();
		std::vector<LookPack> selected;
		Json savedSelection = Json::object();
		Json legacySource;
		Json legacySavedSettings;
		bool managed = false;
		bool ready = false;
		std::string loadError;
		std::string optionalSettingsWarning;
	};
}
