#include "GoToPalette.h"
#include "CSEditor/EditorWindow.h"
#include "FeatureListRenderer.h"
#include "Features/CSEditor.h"
#include "Globals.h"
#include "Menu.h"
#include "PerformanceTuningRenderer.h"
#include "SettingsActions.h"
#include "SettingsSearch.h"
#include "SettingsSearchPolicy.h"
#include "Utils/Notifications.h"
#include "Utils/StringUtils.h"
#include "Utils/UI.h"
#include "Utils/UIAnim.h"
#include "Utils/UISurface.h"
#include <algorithm>
#include <array>
#include <imgui_internal.h>
#include <utility>
namespace MenuUI::GoToPalette
{
	namespace
	{
		constexpr size_t MaxRecent = 12, MaxPins = 12;
		constexpr const char* Popup = "Go to###CSXGoTo";
		bool requested = false;
		ImGuiID popupId = 0;
		std::vector<std::string> recent;
		std::string pending;
		std::array<char, SettingsSearch::Policy::MaxQueryBytes + 1> query{};
		int scope = 0, selected = 0;
		bool alphabetical = false;
		std::vector<SettingsSearch::Result> results;
		double nextRefresh = 0;
		struct Command
		{
			const char* id;
			const char* title;
			GlobalSettingsAction action;
		};
		constexpr std::array commands{
			Command{ "command:save", "Save settings", GlobalSettingsAction::Save },
			Command{ "command:load", "Load saved settings", GlobalSettingsAction::Load },
			Command{ "command:defaults", "Restore defaults", GlobalSettingsAction::RestoreDefaults },
			Command{ "command:cache", "Clear shader cache", GlobalSettingsAction::ClearShaderCache },
			Command{ "command:editor", "Open CSX Editor", GlobalSettingsAction::None }
		};
		const char* BlockReason()
		{
			if (!globals::menu || !globals::menu->IsEnabled || !ImGui::GetCurrentContext())
				return "Open the CSX menu first.";
			if (EditorWindow::GetSingleton()->open)
				return "Return to the CSX settings menu before opening Go to.";
			if (PerformanceTuningRenderer::HasActiveMeasurements())
				return "Finish or cancel the performance comparison first.";
			if (ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel))
				return "Finish or cancel the open dialog first.";
			return nullptr;
		}
		void Refresh()
		{
			results.clear();
			if (scope != 4) {
				results = SettingsSearch::Find(query.data(), static_cast<SettingsSearch::Kind>(scope));
				std::erase_if(results, [](const auto& result) { return result.id == "page:CSEditor"; });
				if (!query[0] && scope == 0) {
					std::vector<SettingsSearch::Result> ordered;
					for (const auto& id : recent) {
						SettingsSearch::Result result;
						if (SettingsSearch::Describe(id, result))
							ordered.push_back(std::move(result));
					}
					for (auto& result : results)
						if (std::ranges::none_of(ordered, [&](const auto& item) { return item.id == result.id; }))
							ordered.push_back(std::move(result));
					results = std::move(ordered);
				}
			}
			if (scope == 0 || scope == 4) {
				const auto folded = Util::ToLowerAscii(query.data());
				const auto words = SettingsSearch::Policy::Words(folded);
				for (const auto& command : commands)
					if (words.empty() || SettingsSearch::Policy::Score(Util::ToLowerAscii(command.title), "command", words) >= 0)
						results.push_back({ command.id, command.title, "Command", SettingsSearch::Kind::All });
			}
			if (alphabetical)
				std::ranges::sort(results, {}, &SettingsSearch::Result::title);
			selected = std::clamp(selected, 0, std::max(0, static_cast<int>(results.size()) - 1));
			nextRefresh = ImGui::GetTime() + .25;
		}
		bool Execute(std::string_view id, std::string& error)
		{
			if (const char* reason = BlockReason()) {
				error = reason;
				return false;
			}
			for (const auto& command : commands)
				if (id == command.id) {
					if (const auto* reason = GetGlobalSettingsActionBlockReason(command.action)) {
						error = reason;
						return false;
					}
					if (id == "command:editor") {
						if (!globals::features::csEditor.loaded || !CSEditor::CanOpenEditorNow()) {
							error = "CSX Editor is unavailable until its feature is loaded and the game world is ready.";
							return false;
						}
						if (const auto* reason = GetGlobalSettingsActionBlockReason(GlobalSettingsAction::Save)) {
							error = reason;
							return false;
						}
						CSEditor::OpenEditorWindow();
					} else
						InvokeGlobalSettingsAction(command.action);
					return true;
				}
			return Navigate(id, error);
		}
	}
	bool Open(std::string& error)
	{
		if (const char* reason = BlockReason()) {
			error = reason;
			return false;
		}
		requested = true;
		error.clear();
		return true;
	}
	void Close()
	{
		if (auto* context = ImGui::GetCurrentContext(); context && popupId) {
			for (int i = 0; i < context->OpenPopupStack.Size; ++i) {
				if (context->OpenPopupStack[i].PopupId == popupId) {
					ImGui::ClosePopupToLevel(i, false);
					break;
				}
			}
		}
		requested = false;
		pending.clear();
		results.clear();
	}
	const std::vector<std::string>& Recent() { return recent; }
	bool Navigate(std::string_view id, std::string& error)
	{
		if (!SettingsSearch::Navigate(id, error))
			return false;
		Remember(id);
		return true;
	}
	void Remember(std::string_view id)
	{
		if (id.empty() || id.size() > SettingsSearch::Policy::MaxQueryBytes || id == "page:Home" || id == "page:CSEditor")
			return;
		std::erase(recent, id);
		recent.insert(recent.begin(), std::string(id));
		if (recent.size() > MaxRecent)
			recent.resize(MaxRecent);
	}
	bool IsPinned(std::string_view id)
	{
		const auto& pins = globals::menu->GetSettings().PinnedNavigation;
		return std::ranges::find(pins, id) != pins.end();
	}
	bool TogglePin(std::string_view id, std::string& error)
	{
		SettingsSearch::Result result;
		if (!globals::menu || (!IsPinned(id) && !SettingsSearch::Describe(id, result))) {
			error = "That destination is unavailable.";
			return false;
		}
		if (const auto* reason = GetGlobalSettingsActionBlockReason(GlobalSettingsAction::Save)) {
			error = reason;
			return false;
		}
		auto& pins = globals::menu->GetSettings().PinnedNavigation;
		if (!IsPinned(id) && pins.size() >= MaxPins) {
			error = "Unpin a destination before adding another (limit 12).";
			return false;
		}
		if (!globals::menu->PrepareSettingsMutation()) {
			error = globals::menu->GetSettingsSaveMessage();
			return false;
		}
		if (IsPinned(id))
			std::erase(pins, id);
		else
			pins.push_back(std::string(id));
		globals::menu->RequestSettingsDirtyCheck();
		error.clear();
		return true;
	}
	void Draw()
	{
		popupId = ImGui::GetID(Popup);
		if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && ImGui::GetIO().KeyCtrl &&
			!ImGui::GetIO().KeyAlt && !ImGui::GetIO().KeyShift && ImGui::IsKeyPressed(ImGuiKey_K, false)) {
			std::string error;
			if (!Open(error))
				Util::Notifications::Show(error, Util::Colors::GetWarning());
		}
		if (requested) {
			requested = false;
			if (!BlockReason()) {
				ImGui::OpenPopup(Popup);
				query.fill(0);
				selected = 0;
				Refresh();
			}
		}
		auto* viewport = ImGui::GetMainViewport();
		const float width = std::max(1.0f, std::min(ImGui::GetFontSize() * 32, viewport->WorkSize.x * .9f));
		const float height = std::max(1.0f, std::min(ImGui::GetFontSize() * 24, viewport->WorkSize.y * .85f));
		ImGui::SetNextWindowSize({ width, height }, ImGuiCond_Always);
		ImGui::SetNextWindowPos({ viewport->WorkPos.x + viewport->WorkSize.x * .5f, viewport->WorkPos.y + viewport->WorkSize.y * .5f }, ImGuiCond_Appearing, { .5f, .5f });
		if (ImGui::BeginPopupModal(Popup, nullptr, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoBackground)) {
			const SKSE::stl::scope_exit endPopup([] { ImGui::EndPopup(); });
			const Util::Anim::PageFade fade(ImGui::GetID("Palette"));
			const auto position = ImGui::GetWindowPos(), size = ImGui::GetWindowSize();
			Util::Surface::Draw(ImGui::GetWindowDrawList(), position, { position.x + size.x, position.y + size.y }, Util::Surface::Role::Palette);
			const bool appearing = ImGui::IsWindowAppearing();
			if (appearing)
				ImGui::SetKeyboardFocusHere();
			bool refresh = ImGui::InputTextWithHint("##Query", "Search pages, features, settings or commands", query.data(), query.size());
			constexpr const char* scopes[]{ "All", "Pages", "Features", "Settings", "Commands" };
			refresh |= Util::Widgets::Combo("Scope", &scope, scopes, 5);
			refresh |= Util::Widgets::Checkbox("Sort alphabetically", &alphabetical);
			if (refresh) {
				selected = 0;
				nextRefresh = 0;
			}
			if (ImGui::GetTime() >= nextRefresh)
				Refresh();
			const auto* context = ImGui::GetCurrentContext();
			const bool ownsKeys = context->OpenPopupStack.Size == context->BeginPopupStack.Size &&
			                      ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
			const bool down = ownsKeys && ImGui::IsKeyPressed(ImGuiKey_DownArrow), up = ownsKeys && ImGui::IsKeyPressed(ImGuiKey_UpArrow);
			if (!results.empty()) {
				if (down)
					selected = (selected + 1) % results.size();
				if (up)
					selected = (selected + static_cast<int>(results.size()) - 1) % results.size();
			}
			if (ImGui::BeginChild("Results", { 0, -ImGui::GetFrameHeightWithSpacing() * 2 })) {
				for (size_t i = 0; i < results.size(); ++i) {
					const auto& result = results[i];
					ImGui::PushID(result.id.c_str());
					if (ImGui::Selectable(result.title.c_str(), static_cast<int>(i) == selected))
						pending = result.id;
					if (static_cast<int>(i) == selected && (up || down))
						ImGui::SetScrollHereY();
					ImGui::TextDisabled("%s", result.breadcrumb.c_str());
					ImGui::PopID();
				}
				if (results.empty())
					ImGui::TextUnformatted("No matching destinations.");
			}
			ImGui::EndChild();
			ImGui::TextDisabled("Enter: open    Up / Down: choose    Esc: close");
			Util::AddTooltip("Search returns up to 64 catalog matches. Refine the query to find a more specific setting.");
			if (!results.empty() && ownsKeys && ImGui::IsKeyPressed(ImGuiKey_Enter, false))
				pending = results[selected].id;
			if (ImGui::Button("Close") || (ownsKeys && ImGui::IsKeyPressed(ImGuiKey_Escape, false))) {
				pending.clear();
				ImGui::CloseCurrentPopup();
			} else if (!pending.empty())
				ImGui::CloseCurrentPopup();
		}
		if (!pending.empty() && !ImGui::IsPopupOpen(Popup)) {
			const auto id = std::exchange(pending, {});
			std::string error;
			if (!Execute(id, error))
				Util::Notifications::Show(error, Util::Colors::GetError());
		}
	}
}
