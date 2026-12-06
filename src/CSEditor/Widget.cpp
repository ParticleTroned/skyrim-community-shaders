#include "Widget.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <optional>

#include "EditorWindow.h"
#include "State.h"
#include "Util.h"
#include "Utils/FileSystem.h"
#include "Utils/ImGuiWindowOrder.h"
#include "Utils/UI.h"
#include "WeatherUtils.h"
#include "imgui_internal.h"

#include <unordered_map>

namespace
{
	std::string ToString(std::string_view value)
	{
		return std::string(value.data(), value.size());
	}

	std::unordered_map<std::string, Widget::UndoRestoreAction>& GetBaselineSnapshots()
	{
		static std::unordered_map<std::string, Widget::UndoRestoreAction> snapshots;
		return snapshots;
	}

	std::uint32_t weatherReinitBatchDepth = 0;
	RE::TESWeather* pendingWeatherReinit = nullptr;

	void ReinitializeActiveWeather(RE::TESWeather* weather)
	{
		auto* sky = globals::game::sky;
		if (!weather || !sky || sky->currentWeather != weather)
			return;

		auto* editor = EditorWindow::GetSingleton();
		auto* lockedWeather = editor && editor->IsWeatherLocked() ?
		                          editor->GetLockedWeather() :
		                          nullptr;

		EditorWindow::ForceWeather(sky, weather, true);
		sky->ReleaseWeatherOverride();

		if (lockedWeather)
			EditorWindow::MaintainWeatherLock();
	}
}

void Widget::Save()
{
	try {
		SaveSettings();
		const auto file = GetSaveFilePath();

		// Validate that we have valid JSON to write
		if (js.is_null()) {
			logger::warn("{}: Cannot save - JSON data is null", GetEditorID());
			return;
		}

		std::string errorMessage;
		if (!Util::FileHelpers::WriteTextFileAtomic(file, js.dump(2), errorMessage)) {
			logger::error("{}: Failed to save settings to {}: {}", GetEditorID(), file, errorMessage);
			return;
		}

		MarkSavedState();
		EditorWindow::GetSingleton()->OnWidgetJsonAttachmentChanged(this);

	} catch (const nlohmann::json::exception& e) {
		logger::error("{}: JSON error while saving settings: {}", GetEditorID(), e.what());
	} catch (const std::exception& e) {
		logger::error("{}: Unexpected error saving settings file: {}", GetEditorID(), e.what());
	}
}

void Widget::RememberBaseline()
{
	auto restore = CaptureBaselineState();
	if (restore)
		GetBaselineSnapshots().try_emplace(GetStableIdentity(), std::move(restore));
}

void Widget::RestoreRememberedBaseline()
{
	const auto it = GetBaselineSnapshots().find(GetStableIdentity());
	if (it != GetBaselineSnapshots().end())
		it->second(*this);
}

void Widget::Load(bool showNotification, bool applyChanges)
{
	const bool previousSuppression = suppressPersistentApply;
	suppressPersistentApply = previousSuppression || !applyChanges;
	const SKSE::stl::scope_exit restoreSuppression([&]() noexcept {
		suppressPersistentApply = previousSuppression;
	});

	const auto filePath = std::filesystem::path(GetSaveFilePath());
	auto resetToBaseline = [&]() {
		js = json();
		try {
			LoadSettings();
		} catch (const std::exception& e) {
			logger::error("Failed to restore baseline settings for {}: {}", GetEditorID(), e.what());
		}
	};

	json loaded;
	std::string errorMessage;
	const auto result = Util::FileHelpers::ReadJsonFile(filePath, loaded, errorMessage);
	if (result == Util::FileHelpers::JsonFileReadResult::NotFound) {
		resetToBaseline();
		if (showNotification) {
			EditorWindow::GetSingleton()->ShowNotification(
				std::format("No saved file - reset {} to vanilla values", GetEditorID()),
				Util::Colors::GetInfo(),
				3.0f);
		}
		return;
	}

	if (result == Util::FileHelpers::JsonFileReadResult::Error) {
		logger::warn("Failed to load settings file ({}): {}", filePath.string(), errorMessage);
		resetToBaseline();
		if (showNotification) {
			EditorWindow::GetSingleton()->ShowNotification(
				std::format("Invalid file for {} - reset to vanilla", GetEditorID()),
				Util::Colors::GetError(),
				3.0f);
		}
		return;
	}

	try {
		if (!loaded.is_object())
			throw std::runtime_error("root value is not a JSON object");
		js = std::move(loaded);
		LoadSettings();

		if (showNotification) {
			EditorWindow::GetSingleton()->ShowNotification(
				std::format("Loaded saved settings for {}", GetEditorID()),
				Util::Colors::GetSuccess(),
				3.0f);
		}
	} catch (const std::exception& e) {
		logger::error("Invalid settings file ({}): {}", filePath.string(), e.what());
		resetToBaseline();
		if (showNotification) {
			EditorWindow::GetSingleton()->ShowNotification(
				std::format("Invalid settings for {} - reset to vanilla", GetEditorID()),
				Util::Colors::GetError(),
				3.0f);
		}
	}
}

bool Widget::Delete()
{
	const auto filePath = std::filesystem::path(GetSaveFilePath());
	std::error_code ec;
	const bool fileExists = std::filesystem::exists(filePath, ec);
	if (ec) {
		logger::warn(
			"Failed to inspect settings file before deletion ({}): {}",
			filePath.string(), ec.message());
		EditorWindow::GetSingleton()->ShowNotification(
			std::format("Could not inspect saved settings for {}", GetEditorID()),
			Util::Colors::GetError(),
			3.0f);
		return false;
	}

	if (fileExists && !std::filesystem::remove(filePath, ec) && ec) {
		logger::warn(
			"Failed to delete settings file ({}): {}",
			filePath.string(), ec.message());
		EditorWindow::GetSingleton()->ShowNotification(
			std::format("Could not delete saved settings for {}", GetEditorID()),
			Util::Colors::GetError(),
			3.0f);
		return false;
	}

	js = json();
	try {
		// Reload settings from vanilla/mod defaults only after persistence is gone.
		LoadSettings();
	} catch (const std::exception& e) {
		logger::warn(
			"Deleted settings file ({}), but failed to restore game values: {}",
			filePath.string(), e.what());
		EditorWindow::GetSingleton()->ShowNotification(
			std::format("Deleted {}, but failed to restore game values", GetEditorID()),
			Util::Colors::GetError(),
			3.0f);
		EditorWindow::GetSingleton()->OnWidgetJsonAttachmentChanged(this);
		return true;
	}

	EditorWindow::GetSingleton()->OnWidgetJsonAttachmentChanged(this);
	EditorWindow::GetSingleton()->ShowNotification(
		std::format("Deleted {} - reverted to vanilla values", GetEditorID()),
		Util::Colors::GetSuccess(),
		3.0f);
	return true;
}

bool Widget::HasSavedFile() const
{
	const auto filePath = std::filesystem::path(GetSaveFilePath());
	std::error_code ec;
	const bool exists = std::filesystem::exists(filePath, ec);
	if (ec) {
		logger::warn(
			"Failed to inspect settings file ({}): {}",
			filePath.string(), ec.message());
		return false;
	}
	return exists;
}

bool Widget::CanApplyPersistentChanges() const
{
	if (suppressPersistentApply)
		return false;

	auto* state = State::GetSingleton();
	return !state || !state->IsPersistentMutationBlocked();
}

void Widget::DrawMenu()
{
	if (ImGui::BeginMenuBar()) {
		if (ImGui::BeginMenu("Menu")) {
			if (ImGui::MenuItem("Save")) {
				Save();
			}
			if (ImGui::MenuItem("Load")) {
				Load();
			}
			if (ImGui::MenuItem("Delete Saved File")) {
				ImGui::OpenPopup("DeleteConfirmation");
			}
			if (ImGui::MenuItem("Revert to Game Values")) {
				RevertChanges();
			}

			ImGui::EndMenu();
		}
		ImGui::EndMenuBar();
	}

	DrawDeleteConfirmationModal();
}

void Widget::DrawDeleteConfirmationModal(const char* popupId)
{
	if (!ImGui::IsPopupOpen(popupId))
		return;
	if (View().deleteConfirmationFrame == ImGui::GetFrameCount())
		return;

	if (auto popup = Util::CenteredPopupModal(popupId)) {
		View().deleteConfirmationFrame = ImGui::GetFrameCount();
		ImGui::Text("Are you sure you want to delete the saved settings file?");
		ImGui::Spacing();
		ImGui::Separator();
		ImGui::Spacing();

		const float scale = Util::GetUIScale();
		const float buttonWidth = 120.0f * scale;
		const float spacing = ImGui::GetStyle().ItemSpacing.x;
		const float totalWidth = (buttonWidth * 2) + spacing;
		const float cursorX = (ImGui::GetWindowWidth() - totalWidth) / 2.0f;

		ImGui::SetCursorPosX(cursorX);

		if (ImGui::Button("Yes, Delete", ImVec2(buttonWidth, 0)) && Delete()) {
			ImGui::CloseCurrentPopup();
		}
		ImGui::SameLine();

		if (ImGui::Button("Cancel", ImVec2(buttonWidth, 0))) {
			ImGui::CloseCurrentPopup();
		}
		ImGui::SetItemDefaultFocus();
	}
}

std::string Widget::GetSaveFilePath() const
{
	return std::format("{}\\{}\\{}.json", Util::PathHelpers::GetCommunityShaderPath().string(), GetFolderName(), GetSaveKey());
}

std::string Widget::GetFolderName() const
{
	switch (form->GetFormType()) {
	case RE::FormType::Weather:
		return ToString(kWeatherFolderName);
	case RE::FormType::LightingMaster:
		return ToString(kLightingTemplateFolderName);
	case RE::FormType::ImageSpace:
		return ToString(kImageSpaceFolderName);
	case RE::FormType::VolumetricLighting:
		return ToString(kVolumetricLightingFolderName);
	case RE::FormType::ShaderParticleGeometryData:
		return ToString(kPrecipitationFolderName);
	case RE::FormType::ReferenceEffect:
		return ToString(kVisualEffectsFolderName);
	case RE::FormType::Cell:
		return ToString(kCellLightingFolderName);
	default:
		return ToString(kOtherEditorWidgetsFolderName);
	}
}

Widget::WidgetView& Widget::View()
{
	return currentView ? *currentView : *views.Find(views.Preferred(focusedViewId).id);
}

const Widget::WidgetView& Widget::View() const
{
	return currentView ? *currentView : views.Preferred(focusedViewId);
}

void Widget::RequestFocus()
{
	View().pendingFocus = true;
}

void Widget::SetOpen(bool state)
{
	if (state) {
		if (!View().open) {
			View().open = true;
			++viewRevision;
		}
	} else if (IsOpen()) {
		views.CloseAll();
		if (!currentView)
			views.PruneClosed();
		++viewRevision;
	}
}

std::string Widget::GetWindowTitle(const WidgetView& view) const
{
	if (view.id == 0)
		return std::format("{}###{}", GetEditorID(), GetFormID());
	return std::format("{} ({})###{}_{}", GetEditorID(), view.id + 1, GetFormID(), view.id);
}

std::string Widget::GetWindowTitle() const
{
	return GetWindowTitle(View());
}

std::optional<unsigned> Widget::GetFocusedViewId() const
{
	const auto* context = ImGui::GetCurrentContext();
	if (!IsOpen() || !context || !context->NavWindow)
		return std::nullopt;
	std::optional<unsigned> focused;
	views.ForEachOpen([&](const WidgetView& view) {
		if (focused)
			return;
		const auto* window = ImGui::FindWindowByName(GetWindowTitle(view).c_str());
		if (window && (window->Active || window->WasActive) && context->NavWindow->RootWindow == window->RootWindow)
			focused = view.id;
	});
	return focused;
}

bool Widget::CloseFocusedView()
{
	const auto focused = GetFocusedViewId();
	if (!focused)
		return false;
	views.Find(*focused)->open = false;
	if (!currentView)
		views.PruneClosed();
	++viewRevision;
	return true;
}

bool Widget::OpenAnotherView()
{
	if (!IsOpen() || !ImGui::GetCurrentContext())
		return false;
	if (!currentView)
		if (const auto focused = GetFocusedViewId())
			focusedViewId = *focused;
	const auto* viewport = ImGui::GetMainViewport();
	if (!std::isfinite(viewport->WorkPos.x) || !std::isfinite(viewport->WorkPos.y) || !std::isfinite(viewport->WorkSize.x) || !std::isfinite(viewport->WorkSize.y) ||
		viewport->WorkSize.x <= 0 || viewport->WorkSize.y <= 0)
		return false;
	std::optional<ImVec2> spawn = viewport->WorkPos;
	if (const auto* source = ImGui::FindWindowByName(GetWindowTitle().c_str()); source &&
																				std::isfinite(source->Pos.x) && std::isfinite(source->Pos.y) &&
																				std::isfinite(source->Size.x) && std::isfinite(source->Size.y)) {
		const float cascade = ImGui::GetFrameHeight();
		const ImVec2 min = viewport->WorkPos;
		const ImVec2 max{ min.x + std::max(0.0f, viewport->WorkSize.x - source->Size.x),
			min.y + std::max(0.0f, viewport->WorkSize.y - source->Size.y) };
		spawn = ImVec2(std::clamp(source->Pos.x + cascade, min.x, max.x), std::clamp(source->Pos.y + cascade, min.y, max.y));
	}
	try {
		if (auto* view = views.Add()) {
			view->token = ++viewRevision;
			view->pendingFocus = true;
			view->spawnPos = spawn;
			return true;
		}
	} catch (const std::exception& error) {
		logger::error("Could not open another editor view: {}", error.what());
	}
	return false;
}

void Widget::DrawViews()
{
	if (currentView)
		return;
	views.PruneClosed();
	const SKSE::stl::scope_exit restore([this] {
		currentView = nullptr;
		WeatherUtils::SetCurrentWidget(nullptr);
	});
	views.ForEachOpen([this](WidgetView& view) {
		currentView = &view;
		DrawWidget();
	});
	currentView = nullptr;
	views.PruneClosed();
}

bool Widget::BeginWidgetWindow()
{
	auto& view = View();
	SetupWidgetWindowDefaults(GetWidgetTypeName());
	if (view.spawnPos) {
		const auto* viewport = ImGui::GetMainViewport();
		const ImVec2 maxPos{ viewport->WorkPos.x + std::max(0.0f, viewport->WorkSize.x - ImGui::GetStyle().WindowMinSize.x),
			viewport->WorkPos.y + std::max(0.0f, viewport->WorkSize.y - ImGui::GetStyle().WindowMinSize.y) };
		const ImVec2 position{ std::clamp(view.spawnPos->x, viewport->WorkPos.x, maxPos.x),
			std::clamp(view.spawnPos->y, viewport->WorkPos.y, maxPos.y) };
		ImGui::SetNextWindowSizeConstraints(ImVec2(1, 1), ImVec2(
															  std::max(1.0f, viewport->WorkPos.x + viewport->WorkSize.x - position.x),
															  std::max(1.0f, viewport->WorkPos.y + viewport->WorkSize.y - position.y)));
		ImGui::SetNextWindowPos(position, ImGuiCond_Always);
		view.spawnPos.reset();
	}
	if (view.pendingFocus) {
		ImGui::SetNextWindowFocus();
		view.pendingFocus = false;
	}
	const bool wasOpen = view.open;
	const bool result = Util::BeginWithRoundedClose(GetWindowTitle().c_str(), &view.open, ImGuiWindowFlags_NoSavedSettings | kStickyHeaderFlags);
	if (wasOpen != view.open)
		++viewRevision;
	if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows))
		focusedViewId = view.id;
	UpdateWidgetTypeSize(GetWidgetTypeName());
	return result;
}

void Widget::ForceWeatherReinit(RE::TESWeather* weather)
{
	auto* sky = globals::game::sky;
	if (!weather || !sky || sky->currentWeather != weather)
		return;

	if (weatherReinitBatchDepth != 0) {
		pendingWeatherReinit = weather;
		return;
	}

	ReinitializeActiveWeather(weather);
}

void Widget::ForceCurrentWeatherReinit()
{
	auto* sky = globals::game::sky;
	if (sky)
		ForceWeatherReinit(sky->currentWeather);
}

void Widget::BeginWeatherReinitBatch()
{
	weatherReinitBatchDepth++;
}

void Widget::EndWeatherReinitBatch()
{
	if (weatherReinitBatchDepth == 0) {
		logger::warn("Unbalanced weather reinitialization batch");
		return;
	}

	weatherReinitBatchDepth--;
	if (weatherReinitBatchDepth != 0)
		return;

	auto* weather = pendingWeatherReinit;
	pendingWeatherReinit = nullptr;
	ReinitializeActiveWeather(weather);
}

void Widget::DrawWidgetHeader(const char* searchId, bool showApply, bool showSaveLoadRevert, bool showForceWeather, RE::TESWeather* weather)
{
	auto editorWindow = EditorWindow::GetSingleton();
	auto menu = globals::menu;
	bool useIcons = !editorWindow->settings.useTextButtons && menu && menu->GetSettings().Theme.ShowActionIcons;
	const float scale = Util::GetUIScale();
	if (View().navigatedFromSearch) {
		ClearSearchState(true);
		View().navigatedFromSearch = false;
	}

	auto drawSearchBar = [&]() {
		ImGui::SetNextItemWidth(WidgetUI::kSearchBarWidth * scale);
		bool ctrlF = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
		             ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_F, false);
		if (ctrlF) {
			ClearSearchState(true);
			ImGui::SetKeyboardFocusHere();
		}
		const bool changed = Util::DrawEditorSearchInput(searchId, "Search settings (Ctrl+F)", View().searchBuffer);
		View().searchInputMin = ImGui::GetItemRectMin();
		View().searchInputMax = ImGui::GetItemRectMax();
		if (changed)
			View().dropdownVisible = true;
	};

	auto drawForceWeatherButton = [&]() {
		if (!showForceWeather || !weather)
			return;
		ImGui::SameLine();
		bool isLocked = editorWindow->IsWeatherLocked() && editorWindow->GetLockedWeather() == weather;
		const char* lockLabel = isLocked ? "Unlock" : "Force Weather";

		auto drawButton = [&]() {
			if (ImGui::Button(lockLabel)) {
				if (isLocked)
					editorWindow->UnlockWeather();
				else
					editorWindow->LockWeather(weather);
			}
		};

		if (isLocked) {
			auto lockedButtonStyle = Util::SuccessButtonStyle();
			drawButton();
		} else {
			drawButton();
		}
		if (isLocked && !EditorWindow::AreWeatherLockHooksInstalled())
			Util::AddTooltip("Unlock Weather (weather-lock hooks unavailable; weather may briefly flash before correction)");
		else
			Util::AddTooltip(isLocked ? "Unlock Weather" : "Force This Weather");
	};

	std::optional<bool> unsavedChanges;
	auto hasUnsavedChanges = [&]() {
		if (!unsavedChanges.has_value())
			unsavedChanges = HasUnsavedChanges();
		return *unsavedChanges;
	};

	auto drawUnsavedIndicator = [&]() {
		if (!hasUnsavedChanges() || !menu)
			return;
		ImGui::SameLine();
		ImGui::TextColored(Util::Colors::GetWarning(), "(UNSAVED CHANGES)");
		Util::AddTooltip("Unsaved changes - click save to keep");
	};

	auto drawSaveButton = [&](auto drawButton) {
		if (!hasUnsavedChanges())
			return drawButton(ImVec4(1, 1, 1, 1));
		constexpr float kUnsavedHoverAlpha = 0.4f;
		constexpr float kUnsavedPressAlpha = 0.6f;
		const auto color = Util::Colors::GetWarning();
		auto tint = Util::StyledButtonWrapper(ImGui::GetStyleColorVec4(ImGuiCol_Button),
			Util::Color::WithAlpha(color, color.w * kUnsavedHoverAlpha),
			Util::Color::WithAlpha(color, color.w * kUnsavedPressAlpha));
		ImGui::PushStyleColor(ImGuiCol_Text, color);
		const SKSE::stl::scope_exit restoreText([] { ImGui::PopStyleColor(); });
		return drawButton(color);
	};

	if (useIcons) {
		const float iconSize = ImGui::GetFrameHeight() * WidgetUI::kIconButtonSizeRatio;
		const ImVec2 buttonSize(iconSize, iconSize);

		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(WidgetUI::kIconButtonSpacing * scale, ImGui::GetStyle().ItemSpacing.y));

		drawSearchBar();
		drawForceWeatherButton();

		// Transparent icon button style
		ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
		auto iconButtonStyle = Util::TransparentIconButtonStyle();

		auto iconButton = [&](const char* suffix, void* texture, const char* tooltip, auto callback, bool save = false) {
			if (!texture)
				return;
			ImGui::SameLine();
			const auto drawButton = [&](const ImVec4& tint) {
				return ImGui::ImageButton((std::string(searchId) + suffix).c_str(), texture, buttonSize,
					ImVec2(0, 0), ImVec2(1, 1), ImVec4(0, 0, 0, 0), tint);
			};
			if (save ? drawSaveButton(drawButton) : drawButton(ImVec4(1, 1, 1, 1))) {
				callback();
				unsavedChanges.reset();
			}
			if (ImGui::IsItemHovered())
				ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
			Util::AddTooltip(tooltip);
		};

		// Apply button
		if (showApply && (!editorWindow->settings.autoApplyChanges || RequiresManualApply())) {
			if (menu->uiIcons.applyToGame.texture) {
				iconButton("_Apply", menu->uiIcons.applyToGame.texture, "Apply changes to the game", [&]() { ApplyChanges(); });
			} else {
				ImGui::SameLine();
				if (ImGui::Button("Apply"))
					ApplyChanges();
				Util::AddTooltip("Apply changes to the game");
			}
		}

		// Save/Load/Revert/Delete group
		if (showSaveLoadRevert) {
			iconButton("_Save", menu->uiIcons.saveSettings.texture, "Save to file", [&]() { Save(); }, true);
			iconButton("_Load", menu->uiIcons.loadSettings.texture, "Load saved file (or reset to vanilla if no file)", [&]() { Load(); });
			iconButton("_Revert", menu->uiIcons.featureSettingRevert.texture, "Revert to original game values", [&]() { RevertChanges(); });

			if (HasSavedFile() && menu->uiIcons.deleteSettings.texture) {
				ImGui::SameLine();
				if (Util::ErrorImageButton((std::string(searchId) + "_Delete").c_str(), menu->uiIcons.deleteSettings.texture, buttonSize))
					ImGui::OpenPopup("DeleteConfirmation");
				Util::AddTooltip("Delete saved file");
			}
		}

		drawUnsavedIndicator();
		ImGui::PopStyleVar(2);
	} else {
		if (!menu) {
			drawSearchBar();
			drawForceWeatherButton();
		} else {
			drawSearchBar();
			drawForceWeatherButton();

			auto textButton = [&](const char* label, const char* tooltip, auto callback, bool save = false) {
				ImGui::SameLine();
				if (save ? drawSaveButton([&](const ImVec4&) { return Util::ButtonWithFlash(label); }) : Util::ButtonWithFlash(label)) {
					callback();
					unsavedChanges.reset();
				}
				if (ImGui::IsItemHovered())
					ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
				Util::AddTooltip(tooltip);
			};

			// Apply button
			if (showApply && (!editorWindow->settings.autoApplyChanges || RequiresManualApply())) {
				ImGui::SameLine();
				if (Util::SuccessButton("Apply"))
					ApplyChanges();
				Util::AddTooltip("Apply changes to the game");
			}

			// Save/Load/Revert/Delete group
			if (showSaveLoadRevert) {
				textButton("Save", "Save to file", [&]() { Save(); }, true);
				textButton("Load", "Load saved file (or reset to vanilla if no file)", [&]() { Load(); });
				ImGui::SameLine();
				if (Util::WarningButton("Revert")) {
					RevertChanges();
					unsavedChanges.reset();
				}
				Util::AddTooltip("Revert to original game values");

				if (HasSavedFile()) {
					ImGui::SameLine();
					if (Util::ErrorTextButton("Delete"))
						ImGui::OpenPopup("DeleteConfirmation");
					Util::AddTooltip("Delete saved file");
				}
			}

			drawUnsavedIndicator();
		}
	}

	DrawDeleteConfirmationModal();

	{
		const Util::DisableGuard limit(!CanOpenAnotherView());
		const float width = ImGui::CalcTextSize("New Window").x + 2.0f * ImGui::GetStyle().FramePadding.x;
		if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + width <= ImGui::GetCurrentWindow()->WorkRect.Max.x)
			ImGui::SameLine();
		if (ImGui::Button("New Window") && !OpenAnotherView())
			editorWindow->ShowNotification("Could not open another window. Existing edits are kept.", Util::Colors::GetWarning());
		if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
			ImGui::SetTooltip("Open another view of this record with its own tabs and search. Edits are shared. Maximum %u views per record.", CSXEditor::WidgetViews<WidgetView>::MaxViews);
	}

	if (showApply && RequiresManualApply() && editorWindow->settings.autoApplyChanges && menu) {
		ImGui::SameLine();
		ImGui::TextColored(Util::Colors::GetWarning(), "(Manual apply only)");
		Util::AddTooltip("The engine rereads this form only on weather reinit. Auto-apply is disabled; use Apply.");
	}

	ImGui::Separator();

	// Remember where the dropdown should appear so DrawSearchDropdown()
	// (called after this function) can anchor itself below the search bar.
	View().searchDropdownAnchor = ImGui::GetCursorScreenPos();

	// Rebuild match list only when the query changed; this gates per-frame
	// CollectSearchableSettings() walks plus three case-insensitive searches per entry.
	if (!View().searchBuffer.empty()) {
		if (View().searchResultsForQuery != View().searchBuffer) {
			View().searchResults = CollectSearchableSettings();
			std::erase_if(View().searchResults, [&](const SearchResult& r) {
				return !ContainsStringIgnoreCase(r.displayName, View().searchBuffer) &&
				       !ContainsStringIgnoreCase(r.tabName, View().searchBuffer) &&
				       !ContainsStringIgnoreCase(r.settingId, View().searchBuffer);
			});
			View().searchResultsForQuery = View().searchBuffer;
		}
	} else {
		ClearSearchState(false);
	}
}

void Widget::DrawSearchDropdown()
{
	if (!View().dropdownVisible || View().searchResults.empty())
		return;

	const float scale = Util::GetUIScale();
	ImGui::SetNextWindowPos(View().searchDropdownAnchor, ImGuiCond_Always);
	ImGui::SetNextWindowSize(ImVec2(WidgetUI::kSearchDropdownWidth * scale, 0));
	ImGui::PushStyleVar(ImGuiStyleVar_Alpha, 1.0f);
	const ImVec4 dropdownBg = ImGui::GetStyleColorVec4(ImGuiCol_PopupBg);
	ImGui::PushStyleColor(ImGuiCol_WindowBg, dropdownBg);
	const std::string dropdownWindowId = std::format("##SearchDropdown_{}_{}", static_cast<const void*>(this), View().id);
	if (ImGui::Begin(dropdownWindowId.c_str(), nullptr,
			ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
				ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
				ImGuiWindowFlags_NoFocusOnAppearing)) {
		Util::ImGuiWindowOrder::BringCurrentWindowToDisplayFront();

		// Treat clicks on the search input itself as "inside" so typing/cursor
		// positioning in the input doesn't dismiss the dropdown.
		const ImRect searchInputRect(View().searchInputMin, View().searchInputMax);
		const bool clickedOutside = ImGui::GetIO().MouseClicked[0] &&
		                            !ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
		                            !searchInputRect.Contains(ImGui::GetIO().MousePos);
		if (clickedOutside || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
			View().dropdownVisible = false;
		} else {
			const size_t shown = std::min(WidgetUI::kSearchDropdownMaxResults, View().searchResults.size());
			for (size_t i = 0; i < shown; ++i) {
				const auto& result = View().searchResults[i];
				std::string label = result.tabName.empty() ? result.displayName : std::format("{} ({})", result.displayName, result.tabName);

				ImGui::PushID(static_cast<int>(i));
				if (ImGui::Selectable(label.c_str(), false, ImGuiSelectableFlags_NoAutoClosePopups)) {
					NavigateToSearchResult(result);
					View().navigatedFromSearch = true;
				}
				ImGui::PopID();
			}

			if (View().searchResults.size() > WidgetUI::kSearchDropdownMaxResults) {
				ImGui::Separator();
				ImGui::TextDisabled("... %zu more results", View().searchResults.size() - WidgetUI::kSearchDropdownMaxResults);
			}
		}
	}
	ImGui::End();
	ImGui::PopStyleColor();
	ImGui::PopStyleVar();
}

void Widget::ClearSearchState(bool clearBuffer)
{
	if (clearBuffer)
		View().searchBuffer.clear();
	View().searchResults.clear();
	View().searchResultsForQuery.clear();
	View().dropdownVisible = false;
}

void Widget::NavigateToSearchResult(const SearchResult& result)
{
	View().activeTabOverride = result.tabName;
	View().highlightedSetting = result.settingId;
	View().highlightedDisplaySetting = result.displayName;
	View().highlightStartTime = static_cast<float>(ImGui::GetTime());
	View().scrollToHighlighted = true;
}

int Widget::GetTabFlagsForOverride(const std::string& tabName)
{
	if (View().activeTabOverride.empty() || View().activeTabOverride != tabName)
		return 0;
	View().activeTabOverride.clear();
	return ImGuiTabItemFlags_SetSelected;
}

bool Widget::MatchesSearch(const std::string& settingId) const
{
	if (View().searchBuffer.empty())
		return true;
	return std::any_of(View().searchResults.begin(), View().searchResults.end(),
		[&](const SearchResult& r) { return r.settingId == settingId; });
}

bool Widget::MatchesAnySearch(std::initializer_list<const char*> settingIds) const
{
	return std::any_of(settingIds.begin(), settingIds.end(), [&](const char* settingId) {
		return MatchesSearch(settingId);
	});
}

bool Widget::IsHighlighted(const std::string& settingId) const
{
	if (View().highlightedSetting != settingId && View().highlightedDisplaySetting != settingId)
		return false;
	const float elapsed = static_cast<float>(ImGui::GetTime()) - View().highlightStartTime;
	return elapsed < WidgetUI::kHighlightDurationSeconds;
}

void Widget::PushHighlightStyle(const std::string& settingId)
{
	if (!IsHighlighted(settingId))
		return;
	const float elapsed = static_cast<float>(ImGui::GetTime()) - View().highlightStartTime;
	const float normalized = std::clamp(elapsed / WidgetUI::kHighlightDurationSeconds, 0.0f, 1.0f);
	const float triangularFade = 1.0f - std::abs(normalized * 2.0f - 1.0f);
	const float alpha = std::clamp(WidgetUI::kHighlightMaxAlpha * triangularFade, 0.0f, WidgetUI::kHighlightMaxAlpha);
	const auto* menu = globals::menu;
	const ImVec4 highlight = menu ? menu->GetTheme().StatusPalette.InfoColor : ImVec4(0.98f, 0.73f, 0.22f, 1.0f);
	ImGui::PushStyleColor(ImGuiCol_FrameBg, Util::Color::WithAlpha(highlight, alpha));
	ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, Util::Color::WithAlpha(highlight, std::min(alpha * 1.35f, WidgetUI::kHighlightMaxAlpha)));
}

void Widget::PopHighlightStyle(const std::string& settingId)
{
	if (!IsHighlighted(settingId))
		return;
	ImGui::PopStyleColor(2);
	if (View().scrollToHighlighted) {
		ImGui::SetScrollHereY(0.5f);
		View().scrollToHighlighted = false;
	}
}
