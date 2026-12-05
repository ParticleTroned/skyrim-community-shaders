#include <imgui_internal.h>

#include <array>
#include <iostream>
#include <memory>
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
	std::string title;
	bool open = true;
	bool IsOpen() const { return open; }
	void SetOpen(bool value) { open = value; }
	std::string GetWindowTitle() const { return title; }
	void DrawWidget()
	{
		ImGui::Begin(title.c_str(), &open);
		ImGui::BeginChild("Nested");
		ImGui::TextUnformatted("Record");
		ImGui::EndChild();
		ImGui::End();
	}
};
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
		ImGui::Render();
	};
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
