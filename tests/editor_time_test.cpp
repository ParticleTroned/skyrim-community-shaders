#include <algorithm>
#include <atomic>
#include <cmath>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string_view>

namespace RE
{
	struct Global
	{
		float value = 20.0f;
	};
	struct Calendar
	{
		Global* timeScale = nullptr;
		inline static Calendar* singleton = nullptr;
		static Calendar* GetSingleton() { return singleton; }
	};
}
namespace globals
{
	namespace game
	{
		inline RE::Calendar* calendar = nullptr;
		inline bool isVR = false;
	}
	namespace features
	{
		inline struct
		{
			void ResetMenuInputRuntimeState() {}
			void InvalidatePresentedMenuSurfaces() {}
		} vr;
	}
	struct Menu
	{
		bool IsEnabled = false;
		void SaveUIPreferences() {}
	};
	inline Menu* menu = nullptr;
}
namespace logger
{
	inline unsigned closeMessages = 0;
	template <class... Args>
	void info(std::string_view message, Args...)
	{
		if (message == "[CSEditor] Closed with time still manually paused")
			++closeMessages;
	}
}

struct EditorWindow
{
	static constexpr float kVanillaTimeScale = 20.0f;
	mutable bool timePaused = false;
	float savedTimeScale = kVanillaTimeScale;
	float timeScaleSlider = kVanillaTimeScale;
	bool timeRunningForMenu = false;
	bool restorePauseAfterMenu = false;
	bool open = true, wasOpen = true, suppressNextEditorEscape = false;
	std::atomic<bool> previewResourceReleasePending = false;
	enum class PreviewMode
	{
		None,
		Other
	} previewMode = PreviewMode::None;
	struct
	{
		void ResetOverrides() {}
	} lightEditor;
	struct
	{
	} viewportImageRect;
	void ExitPreviewMode() { previewMode = PreviewMode::None; }
	void DisableVanityCamera() {}
	void RestoreVanityCamera() {}
	void PauseTime();
	void ResumeTime();
	void TogglePause();
	void ResetTimeScale();
	bool IsTimePaused() const;
	void SetTimeRunningForMenu(bool);
	void UpdateOpenState();
};
#include "editor_time_actions.h"
#include "editor_time_close.h"
#include "editor_time_menu.h"

void Require(bool condition, const char* message)
{
	if (!condition)
		throw std::runtime_error(message);
}

int main()
try {
	RE::Global scale;
	RE::Calendar calendar{ &scale };
	globals::game::calendar = &calendar;
	EditorWindow editor;
	editor.PauseTime();
	editor.PauseTime();
	Require(editor.IsTimePaused() && editor.savedTimeScale == 20.0f, "Repeated pause retains the running speed");
	scale.value = 37.0f;
	editor.PauseTime();
	Require(editor.IsTimePaused() && editor.savedTimeScale == 37.0f, "A direct pause repairs stale ownership without drawing the pane");
	scale.value = 41.0f;
	editor.ResumeTime();
	Require(scale.value == 41.0f && !editor.timePaused, "Stale resume cannot overwrite an external running speed");
	editor.PauseTime();
	scale.value = 57.0f;
	editor.TogglePause();
	Require(editor.IsTimePaused() && editor.savedTimeScale == 57.0f, "Toggle uses the actual clock");
	editor.ResumeTime();
	Require(scale.value == 57.0f, "Resume uses the most recently captured speed");
	editor.PauseTime();
	scale.value = 61.0f;
	Require(!editor.IsTimePaused(), "An external resume invalidates observed ownership");
	scale.value = 0.0f;
	Require(!editor.IsTimePaused(), "A later external pause does not reacquire ownership");

	editor.SetTimeRunningForMenu(true);
	Require(scale.value >= 20.0f && !editor.restorePauseAfterMenu, "Recover an external stopped clock without claiming it");
	editor.SetTimeRunningForMenu(false);
	Require(scale.value > 0.0f, "An external stopped clock cannot be re-paused on menu close");
	for (const bool initiallyPaused : { false, true }) {
		for (const bool cancel : { false, true }) {
			scale.value = 7.0f;
			if (initiallyPaused)
				editor.PauseTime();
			editor.SetTimeRunningForMenu(true);
			editor.PauseTime();
			Require(scale.value == 7.0f && !editor.IsTimePaused(), "A pause during a protected menu keeps its clock running");
			editor.SetTimeRunningForMenu(true);
			if (cancel)
				editor.TogglePause();
			editor.SetTimeRunningForMenu(true);
			editor.SetTimeRunningForMenu(false);
			Require(editor.IsTimePaused() == !cancel, "Overlapping menus preserve intent and explicit cancellation");
			editor.ResumeTime();
			Require(scale.value == 7.0f, "Menu guard preserves a valid sub-vanilla speed");
		}
	}
	editor.PauseTime();
	scale.value = 31.0f;
	editor.SetTimeRunningForMenu(true);
	editor.SetTimeRunningForMenu(false);
	Require(scale.value == 31.0f, "Entering a menu cannot restore stale pause ownership");
	editor.SetTimeRunningForMenu(true);
	scale.value = 0.0f;
	editor.PauseTime();
	Require(scale.value > 0.0f, "A repeated menu action repairs a newly stopped clock");
	scale.value = 0.0f;
	editor.ResumeTime();
	Require(scale.value > 0.0f, "Resume also repairs a newly stopped protected clock");
	editor.SetTimeRunningForMenu(false);
	Require(scale.value > 0.0f, "Explicit resume cancels a deferred pause");

	editor.PauseTime();
	scale.value = 99.0f;
	editor.ResetTimeScale();
	Require(scale.value == 20.0f && !editor.timePaused, "Reset speed repairs stale ownership");
	editor.PauseTime();
	editor.ResetTimeScale();
	Require(editor.IsTimePaused(), "Reset speed preserves an actual pause");
	editor.ResumeTime();
	for (float invalid : { 0.0f, -1.0f, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN() }) {
		scale.value = invalid;
		editor.PauseTime();
		editor.ResumeTime();
		Require(scale.value == 20.0f, "An invalid or stopped input cannot become a permanently stopped resume speed");
	}

	globals::game::calendar = nullptr;
	editor.PauseTime();
	Require(!editor.IsTimePaused() && !editor.timePaused, "An unavailable clock cannot report successful pause");
	editor.SetTimeRunningForMenu(true);
	editor.PauseTime();
	editor.ResumeTime();
	RE::Calendar::singleton = &calendar;
	editor.SetTimeRunningForMenu(true);
	editor.SetTimeRunningForMenu(false);
	Require(!editor.IsTimePaused() && scale.value > 0.0f, "A missing-calendar cancellation cannot re-pause after recovery");
	editor.PauseTime();
	calendar.timeScale = nullptr;
	Require(!editor.IsTimePaused(), "An absent timeScale cannot report an actual pause");
	calendar.timeScale = &scale;
	Require(editor.IsTimePaused(), "Temporary clock unavailability retains valid ownership");
	calendar.timeScale = nullptr;
	editor.SetTimeRunningForMenu(true);
	calendar.timeScale = &scale;
	editor.ResetTimeScale();
	Require(scale.value == 20.0f, "Reset after calendar recovery cannot leave a protected menu paused");
	editor.SetTimeRunningForMenu(false);
	Require(editor.IsTimePaused(), "Reset during a protected menu retains the deferred request");

	globals::game::isVR = true;
	editor.open = false;
	editor.UpdateOpenState();
	editor.UpdateOpenState();
	Require(editor.IsTimePaused() && logger::closeMessages == 1, "Closing preserves the manual pause and logs only its transition");
	editor.open = true;
	editor.UpdateOpenState();
	scale.value = 47.0f;
	editor.open = false;
	editor.UpdateOpenState();
	Require(logger::closeMessages == 1 && scale.value == 47.0f, "Closing after an external resume neither warns nor overwrites the clock");
	std::cout << "Editor time control tests passed\n";
	return 0;
} catch (const std::exception& error) {
	std::cerr << error.what() << '\n';
	return 1;
}
