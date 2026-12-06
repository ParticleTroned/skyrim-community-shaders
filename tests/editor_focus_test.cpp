#include <imgui_internal.h>

#include "CSEditor/WidgetViews.h"

#include <array>
#include <cstdint>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

void Require(bool condition, const char* message)
{
	if (!condition)
		throw std::runtime_error(message);
}

struct Widget
{
	struct WidgetView
	{
		unsigned id = 0;
		bool open = false;
	};
	CSXEditor::WidgetViews<WidgetView> views;
	WidgetView* currentView = nullptr;
	std::string title;
	inline static std::uint64_t viewRevision = 0;
	bool& open = views.primary.open;
	explicit Widget(std::string name) : title(std::move(name)) { open = true; }
	bool IsOpen() const { return views.IsOpen(); }
	void SetOpen(bool value)
	{
		if (value)
			open = true;
		else
			views.CloseAll();
	}
	std::string GetWindowTitle(const WidgetView& view) const { return view.id == 0 ? title : title + "_" + std::to_string(view.id); }
	std::optional<unsigned> GetFocusedViewId() const;
	bool CloseFocusedView();
	void DrawViews()
	{
		views.PruneClosed();
		views.ForEachOpen([&](WidgetView& view) {
			ImGui::Begin(GetWindowTitle(view).c_str(), &view.open);
			ImGui::BeginChild("Nested");
			ImGui::TextUnformatted("Record");
			ImGui::EndChild();
			ImGui::End();
		});
	}
};
#include "editor_view_focus.h"
namespace WidgetFactory
{
	bool IsWidgetFocused(const Widget& widget);
#include "editor_widget_draw.h"
}
#include "editor_widget_focus.h"

struct EditorWindow
{
	bool open = true, flying = false;
	struct
	{
		bool prompt = false;
		bool HasDiscardPrompt() const { return prompt; }
	} lightEditor;
	std::vector<std::unique_ptr<Widget>> widgets;
	std::unique_ptr<Widget> currentCellLightingWidget;
	unsigned undos = 0;
	bool IsPreviewFlying() const { return flying; }
	auto GetWidgetCollections() { return std::array{ &widgets }; }
	bool CanUndo() const { return true; }
	void PerformUndo() { ++undos; }
	bool CanUseEditorShortcuts() const;
	Widget* GetFocusedRecordWidget();
	void ShowWidgetWindow();
	void HandleUndo()
	{
		const auto& io = ImGui::GetIO();
#include "editor_undo_dispatch.h"
	}
};
#include "editor_focus_dispatch.h"

int main()
try {
	EditorWindow editor;
	Require(!editor.CanUseEditorShortcuts(), "An absent ImGui context cannot accept shortcuts");
	ImGui::CreateContext();
	auto& io = ImGui::GetIO();
	io.IniFilename = nullptr;
	io.DisplaySize = { 1200, 900 };
	io.DeltaTime = 1.0f / 90.0f;
	io.Fonts->AddFontDefault();
	io.Fonts->Build();
	editor.widgets.push_back(std::make_unique<Widget>("A###1"));
	editor.widgets.push_back(std::make_unique<Widget>("B###2"));
	editor.currentCellLightingWidget = std::make_unique<Widget>("Cell###3");
	editor.widgets[0]->views.Add();
	ImGui::NewFrame();
	editor.ShowWidgetWindow();
	ImGui::Begin("Browser");
	ImGui::End();
	ImGui::Render();
	auto* a = ImGui::FindWindowByName("A###1");
	auto* b = ImGui::FindWindowByName("B###2");
	auto* browser = ImGui::FindWindowByName("Browser");
	Require(a && b && browser, "Real ImGui windows must exist");
	const auto press = [&](ImGuiKey key, ImGuiWindow* focus, bool text, bool popup) {
		io.AddKeyEvent(ImGuiMod_Ctrl, true);
		io.AddKeyEvent(key, true);
		ImGui::NewFrame();
		ImGui::FocusWindow(focus);
		io.WantTextInput = text;
		if (popup)
			ImGui::OpenPopup("Confirmation");
		editor.HandleUndo();
		editor.ShowWidgetWindow();
		if (popup)
			ImGui::ClosePopupToLevel(0, true);
		ImGui::Render();
		io.AddKeyEvent(key, false);
		io.AddKeyEvent(ImGuiMod_Ctrl, false);
		ImGui::NewFrame();
		editor.ShowWidgetWindow();
		ImGui::Begin("Browser");
		ImGui::End();
		ImGui::Render();
	};
	auto* extra = ImGui::FindWindowByName("A###1_1");
	Require(extra, "Extra views have unique windows");
	press(ImGuiKey_W, extra, false, false);
	Require(editor.widgets[0]->open && editor.widgets[0]->views.OpenCount() == 1, "Closing an extra view preserves the shared record and primary view");
	press(ImGuiKey_W, browser, false, false);
	Require(editor.widgets[0]->open && editor.widgets[1]->open, "Browser focus cannot close a previously focused record");
	press(ImGuiKey_W, b, true, false);
	press(ImGuiKey_W, b, false, true);
	Require(editor.widgets[1]->open, "Text and popups retain close shortcuts");
	editor.lightEditor.prompt = true;
	press(ImGuiKey_W, b, false, false);
	editor.lightEditor.prompt = false;
	Require(editor.widgets[1]->open, "A pending light decision blocks shortcuts before its popup is drawn");
	press(ImGuiKey_W, b, false, false);
	Require(editor.widgets[0]->open && !editor.widgets[1]->open, "Close must target current navigation focus after other windows have ended");
	press(ImGuiKey_Z, a, true, false);
	press(ImGuiKey_Z, a, false, true);
	Require(editor.undos == 0, "Typing and popup shortcuts must not mutate record history");
	press(ImGuiKey_Z, a, false, false);
	Require(editor.undos == 1, "Normal editor undo remains available");
	editor.flying = true;
	press(ImGuiKey_W, a, false, false);
	editor.flying = false;
	Require(editor.widgets[0]->open, "Game-input preview modes cannot close records");
	ImGui::NewFrame();
	ImGui::Begin("A###1");
	ImGui::BeginChild("Nested");
	ImGui::FocusWindow(ImGui::GetCurrentWindow());
	ImGui::EndChild();
	ImGui::End();
	Require(editor.GetFocusedRecordWidget() == editor.widgets[0].get(), "Child navigation focus resolves to its record");
	editor.widgets.erase(editor.widgets.begin());
	Require(!editor.GetFocusedRecordWidget(), "Destroyed widgets cannot be reached through remembered pointers");
	ImGui::FocusWindow(ImGui::FindWindowByName("Cell###3"));
	Require(editor.GetFocusedRecordWidget() == editor.currentCellLightingWidget.get(), "Current cell lighting uses the same focus policy");
	ImGui::Render();
	ImGui::DestroyContext();
	std::cout << "Editor focus contracts passed\n";
	return 0;
} catch (const std::exception& error) {
	std::cerr << error.what() << '\n';
	if (ImGui::GetCurrentContext())
		ImGui::DestroyContext();
	return 1;
}
