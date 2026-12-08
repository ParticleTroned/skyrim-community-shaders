
#pragma once

#include "Util.h"
#include "Utils/Form.h"
#include "WidgetViews.h"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include <initializer_list>
#include <type_traits>
#include <utility>
#include <vector>

namespace WidgetUI
{
	// Search bar / dropdown
	constexpr float kSearchBarWidth = 200.0f;
	constexpr float kSearchDropdownWidth = 300.0f;
	constexpr size_t kSearchDropdownMaxResults = 5;

	// Search-result highlight pulse
	constexpr float kHighlightDurationSeconds = 2.0f;
	constexpr float kHighlightMaxAlpha = 0.3f;

	// Icon button spacing
	constexpr float kIconButtonSpacing = 4.0f;
	constexpr float kIconButtonSizeRatio = 0.85f;
}

class Widget
{
public:
	RE::TESForm* form = nullptr;

	virtual ~Widget() { ++viewRevision; }

	static constexpr std::string_view kWeatherFolderName = "Weathers";
	static constexpr std::string_view kLightingTemplateFolderName = "Lighting Templates";
	static constexpr std::string_view kImageSpaceFolderName = "ImageSpaces";
	static constexpr std::string_view kVolumetricLightingFolderName = "Volumetric Lighting";
	static constexpr std::string_view kPrecipitationFolderName = "Precipitation";
	static constexpr std::string_view kVisualEffectsFolderName = "Visual Effects";
	static constexpr std::string_view kCellLightingFolderName = "Cell Lighting";
	static constexpr std::string_view kOtherEditorWidgetsFolderName = "Other Editor Widgets";

	static constexpr std::array kSaveFolderNames = {
		kWeatherFolderName,
		kLightingTemplateFolderName,
		kImageSpaceFolderName,
		kVolumetricLightingFolderName,
		kPrecipitationFolderName,
		kVisualEffectsFolderName,
		kCellLightingFolderName,
		kOtherEditorWidgetsFolderName
	};

	virtual std::string GetEditorID() const
	{
		// Missing names must not trigger global-map scans on each editor frame.
		if (isFallbackEditorID && form) {
			if (auto editorID = Util::GetKnownFormEditorID(form); editorID && !editorID->empty()) {
				cachedEditorID = std::move(*editorID);
				isFallbackEditorID = false;
			}
		}
		return cachedEditorID;
	}

	/// SPID-based key for file save/load operations (load-order-portable).
	std::string GetSaveKey() const
	{
		return cachedSaveKey;
	}

	/// Full path to this widget's save file.
	std::string GetSaveFilePath() const;

	/// Stable identity used for session state such as undo. Unlike a raw pointer,
	/// this remains safe when an on-demand widget is destroyed and recreated.
	std::string GetStableIdentity() const
	{
		return std::format("{}/{}", GetFolderName(), GetSaveKey());
	}

	virtual std::string GetFormID() const
	{
		if (!form)
			return "00000000";
		return std::format("{:08X}", form->GetFormID());
	}

	virtual std::string GetFilename() const
	{
		if (!form)
			return "Invalid";
		if (auto file = form->GetFile())
			return std::format("{}", file->GetFilename());
		return "Generated";
	}

	/// Cache owned names and save keys; the optional batch index is not retained.
	void CacheFormData(Util::FormEditorIDIndex* editorIDs = nullptr)
	{
		if (!form) {
			cachedEditorID = "Invalid";
			cachedSaveKey = "Invalid";
			isFallbackEditorID = false;
			return;
		}

		// Cache the SPID-based save key (always load-order-portable)
		cachedSaveKey = Util::GetFormFileKey(form);

		// Try to resolve EditorID via shared utility
		std::string editorId = Util::GetFormEditorID(form, editorIDs);
		if (!editorId.empty()) {
			cachedEditorID = editorId;
			isFallbackEditorID = false;
			return;
		}

		// Fallback: type prefix + SPID key
		const char* prefix = [&]() -> const char* {
			switch (form->GetFormType()) {
			case RE::FormType::ImageSpace:
				return "IS";
			case RE::FormType::VolumetricLighting:
				return "VL";
			case RE::FormType::ShaderParticleGeometryData:
				return "Particle";
			case RE::FormType::LensFlare:
				return "LensFlare";
			case RE::FormType::ReferenceEffect:
				return "VisualEffect";
			default:
				return "Form";
			}
		}();
		cachedEditorID = std::format("{}_{}", prefix, cachedSaveKey);
		isFallbackEditorID = true;
	}

	virtual void DrawWidget() = 0;

	/// Type name for widget-type-level state sharing (window size, etc.).
	virtual const char* GetWidgetTypeName() const = 0;

	/// Call instead of SetupWidgetWindowDefaults + ImGui::Begin. Tracks per-type window size.
	bool BeginWidgetWindow();

	/// Queue focus on the active or last focused open view.
	void RequestFocus();
	bool IsOpen() const { return views.IsOpen(); }
	void SetOpen(bool state = true);
	/// Opens a shared-record view, or returns false at the per-record limit.
	bool OpenAnotherView();
	bool CanOpenAnotherView() const { return views.CanAdd(); }
	/// Close only the view that currently owns ImGui navigation focus.
	bool CloseFocusedView();
	/// Draw open views and retire closed extra state before drawing begins.
	void DrawViews();
	/// Resolve actual navigation focus, including nested child windows.
	std::optional<unsigned> GetFocusedViewId() const;
	unsigned GetOpenViewCount() const { return views.OpenCount(); }
	/// Bounded view identity for independent transient UI caches.
	unsigned GetInteractionViewId() const { return View().id; }
	/// Changes on view creation/closure to invalidate stale API preflight targets.
	static std::uint64_t GetViewRevision() { return viewRevision; }
	/// Preserve the primary ID; extra views carry a distinct ID and numbered label.
	std::string GetWindowTitle() const;

	void Save();
	void Load(bool showNotification = true, bool applyChanges = true);
	bool HasSavedFile() const;

	// Returns true when the saved file is absent after the operation. Runtime
	// state is reset only after the filesystem operation has succeeded.
	virtual bool Delete();
	virtual void LoadSettings() = 0;
	virtual void SaveSettings() = 0;
	virtual void ApplyChanges() = 0;
	bool CanApplyPersistentChanges() const;
	virtual void RevertChanges() { LoadSettings(); }
	virtual bool HasUnsavedChanges() const { return false; }

	using UndoRestoreAction = std::function<void(Widget&)>;
	// Restore actions update editor-owned state only. EditorWindow decides whether
	// the captured edit was auto-applied and mirrors the undo to runtime once.
	virtual UndoRestoreAction CaptureUndoState() const { return {}; }
	virtual UndoRestoreAction CaptureBaselineState() const { return {}; }
	void RememberBaseline();
	void RestoreRememberedBaseline();

	// Reinitialize weather to apply form refs that are only read at load time.
	static void ForceWeatherReinit(RE::TESWeather* weather);
	// Reinitialize the current sky weather (use when the specific weather is unknown).
	static void ForceCurrentWeatherReinit();
	// Coalesce repeated active-weather reinitializations during startup override loading.
	static void BeginWeatherReinitBatch();
	static void EndWeatherReinitBatch();

	// Override to suppress per-frame auto-apply and show a manual-apply warning in the header.
	virtual bool RequiresManualApply() const { return false; }

	// Draw common header with search bar and action buttons
	void DrawWidgetHeader(const char* searchId, bool showApply = true, bool showSaveLoadRevert = false, bool showForceWeather = false, RE::TESWeather* weather = nullptr);

	// Unified search dropdown + tab navigation + highlight helpers.
	// Widgets supply searchable entries via CollectSearchableSettings(); DrawSearchDropdown()
	// renders the matches and updates navigation state on selection.
	struct SearchResult
	{
		std::string displayName;
		std::string tabName;    // empty if widget has no tabs
		std::string settingId;  // id used for highlight matching
	};
	virtual std::vector<SearchResult> CollectSearchableSettings() const { return {}; }

	// Call immediately after DrawWidgetHeader() to render the search dropdown.
	void DrawSearchDropdown();

	// Returns ImGuiTabItemFlags_SetSelected if the given tab matches the pending
	// navigation request, otherwise 0. Clears the override after the first tab is set.
	int GetTabFlagsForOverride(const std::string& tabName);

	// True if the setting matches the current search query or no search is active.
	// Returns true when no search is active, or when settingId appears in the
	// current filtered results. Use DrawIfMatchesSearch() for simple controls.
	bool MatchesSearch(const std::string& settingId) const;
	bool MatchesAnySearch(std::initializer_list<const char*> settingIds) const;

	template <class DrawFn>
	bool DrawIfMatchesSearch(const char* settingId, DrawFn draw)
	{
		return MatchesSearch(settingId) && draw(settingId);
	}

	template <class DrawFn>
	bool DrawIfMatchesSearch(const std::string& settingId, DrawFn draw)
	{
		return MatchesSearch(settingId) && draw(settingId.c_str());
	}

	template <class DrawFn>
	void DrawSearchSectionIfMatches(const char* settingId, DrawFn draw)
	{
		if (MatchesSearch(settingId))
			draw(settingId);
	}

	template <class DrawFn>
	void DrawSearchSectionIfMatches(const std::string& settingId, DrawFn draw)
	{
		if (MatchesSearch(settingId))
			draw(settingId.c_str());
	}

	bool ShouldOpenSearchSection() const { return !View().searchBuffer.empty() || View().navigatedFromSearch; }

	// True if the given id matches the currently highlighted setting within the
	// animated highlight window.
	bool IsHighlighted(const std::string& settingId) const;

	// Pushes a pulsing highlight style for the next widget; call PopHighlightStyle() after.
	void PushHighlightStyle(const std::string& settingId);
	void PopHighlightStyle(const std::string& settingId);

	bool PushHighlightIfNeeded(const std::string& settingId)
	{
		if (!IsHighlighted(settingId))
			return false;
		PushHighlightStyle(settingId);
		return true;
	}

	void PopHighlightIfNeeded(const std::string& settingId, bool pushed)
	{
		if (pushed)
			PopHighlightStyle(settingId);
	}

	template <class DrawFn>
	auto DrawWithHighlight(const std::string& settingId, DrawFn draw)
	{
		const bool highlighted = PushHighlightIfNeeded(settingId);
		if constexpr (std::is_void_v<std::invoke_result_t<DrawFn>>) {
			draw();
			PopHighlightIfNeeded(settingId, highlighted);
		} else {
			auto result = draw();
			PopHighlightIfNeeded(settingId, highlighted);
			return result;
		}
	}

	void DrawDeleteConfirmationModal(const char* popupId = "DeleteConfirmation");

	json js = json();

protected:
	bool IsPersistentApplySuppressed() const { return suppressPersistentApply; }
	mutable std::string cachedEditorID;
	mutable std::string cachedSaveKey;
	mutable bool isFallbackEditorID = false;
	bool suppressPersistentApply = false;
	// SaveSettings serializes only. Advance the widget's clean baseline after
	// the atomic replacement has actually succeeded.
	virtual void MarkSavedState() = 0;
	virtual void DrawMenu();
	std::string GetFolderName() const;

	struct WidgetView
	{
		unsigned id = 0;
		std::uint64_t token = 0;
		bool open = false;
		bool pendingFocus = false;
		std::optional<ImVec2> spawnPos;
		std::string searchBuffer;
		ImVec2 searchDropdownAnchor{}, searchInputMin{}, searchInputMax{};
		bool dropdownVisible = false;
		std::vector<SearchResult> searchResults;
		std::string activeTabOverride;
		std::string highlightedSetting, highlightedDisplaySetting;
		float highlightStartTime = 0.0f;
		bool scrollToHighlighted = false;
		bool navigatedFromSearch = false;
		std::string searchResultsForQuery;
		int deleteConfirmationFrame = -1;
	};
	WidgetView& View();
	const WidgetView& View() const;

private:
	CSXEditor::WidgetViews<WidgetView> views;
	WidgetView* currentView = nullptr;
	unsigned focusedViewId = 0;
	inline static std::uint64_t viewRevision = 0;
	std::string GetWindowTitle(const WidgetView& view) const;

protected:
	void ClearSearchState(bool clearBuffer);
	void NavigateToSearchResult(const SearchResult& result);
};

// Simple widget for caching form data without full widget functionality
class SimpleFormWidget : public Widget
{
public:
	void DrawWidget() override {}
	const char* GetWidgetTypeName() const override { return ""; }
	void LoadSettings() override {}
	void SaveSettings() override {}
	void MarkSavedState() override {}
	void ApplyChanges() override {}
};
