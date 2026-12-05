#include "CSEditor/LightEditorPolicy.h"

#include <cassert>
#include <functional>
#include <numeric>
#include <utility>
#include <vector>

namespace SKSE::stl
{
	template <class Callback>
	struct scope_exit
	{
		Callback callback;
		~scope_exit() { callback(); }
	};
}

struct State
{
	bool blocked = false;
	static State* GetSingleton()
	{
		static State state;
		return &state;
	}
	bool IsPersistentMutationBlocked() const { return blocked; }
};

struct EditorWindow
{
	struct Settings
	{
		bool skipToolDiscardPrompt = false;
	} settings;
	bool persistOK = true;
	static EditorWindow* GetSingleton()
	{
		static EditorWindow editor;
		return &editor;
	}
	bool SetSkipToolDiscardPrompt(bool value)
	{
		if (persistOK)
			settings.skipToolDiscardPrompt = value;
		return persistOK;
	}
};

struct LightEditor
{
	std::function<void()> discardContinuation;
	bool dirty = true, rememberDiscard = false, saveOK = true, saveColorToLP = false, promptReloadPending = false;
	int saves = 0, reloads = 0, failures = 0, waitFrames = 0;
	bool HasDiscardPrompt() const { return static_cast<bool>(discardContinuation); }
	bool HasUnwrittenChanges() const { return dirty; }
	void ResetOverrides()
	{
		dirty = false;
		discardContinuation = {};
	}
	bool SaveToLightPlacer(bool)
	{
		++saves;
		return saveOK;
	}
	void NotifyResult(bool, const char*, const char*) { ++failures; }
	void ScheduleConsoleCommand(const char*) { ++reloads; }
	void QueueReselectCurrentLP() {}
	bool RequestDiscard(std::function<void()> continuation);
	bool ResolveDiscardPrompt(bool save, bool discard, bool remember = false);
};

#include "light_editor_decisions_under_test.h"

int main()
{
	using namespace CSXLightEditorPolicy;
	float output = 7.0f;
	for (double value : { -2147483648.0, -10000.25, 0.0, 10000.25, 2147483520.0 })
		assert(TryPosition(value, output) && output == static_cast<float>(value));
	for (double value : { -2147483649.0, 2147483647.0, 2147483648.0,
			 std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity() }) {
		const float previous = output;
		assert(!TryPosition(value, output) && output == previous);
	}
	for (float total : { 1.0f, 64.0f, 500.0f, 4096.0f }) {
		for (float ratio : { -1.0f, 0.0f, 0.45f, 1.0f, 2.0f, std::numeric_limits<float>::quiet_NaN() }) {
			const float extent = SplitExtent(total, ratio, 96.0f);
			assert(std::isfinite(extent) && extent > 0 && extent < total);
		}
	}
	assert(SplitExtent(-1, 0.5f, 96) == 0);
	for (size_t count = 0; count <= 128; ++count) {
		for (size_t pinned = 0; pinned <= count; ++pinned) {
			std::vector<size_t> expected(count);
			std::iota(expected.begin(), expected.end(), 0);
			if (pinned < count)
				std::rotate(expected.begin(), expected.begin() + pinned, expected.begin() + pinned + 1);
			for (size_t row = 0; row < count; ++row)
				assert(PinnedIndex(row, pinned, count) == expected[row]);
		}
	}

	int continued = 0;
	auto continuation = [&] { ++continued; };
	LightEditor light;
	assert(!light.RequestDiscard(continuation) && light.HasDiscardPrompt());
	assert(!light.RequestDiscard([&] { continued += 100; }));
	light.saveOK = false;
	assert(!light.ResolveDiscardPrompt(true, false, true));
	assert(light.dirty && light.HasDiscardPrompt() && light.failures == 1 && continued == 0);
	assert(!EditorWindow::GetSingleton()->settings.skipToolDiscardPrompt);
	assert(light.ResolveDiscardPrompt(false, false) && light.dirty && continued == 0);
	assert(!light.HasDiscardPrompt());
	light.RequestDiscard(continuation);
	EditorWindow::GetSingleton()->persistOK = false;
	assert(!light.ResolveDiscardPrompt(false, true, true) && light.dirty && continued == 0);
	EditorWindow::GetSingleton()->persistOK = true;
	assert(light.ResolveDiscardPrompt(false, true, true) && !light.dirty && continued == 1);
	assert(EditorWindow::GetSingleton()->settings.skipToolDiscardPrompt);
	light.dirty = true;
	assert(light.RequestDiscard(continuation) && !light.dirty && continued == 2);
	EditorWindow::GetSingleton()->settings.skipToolDiscardPrompt = false;
	light.dirty = true;
	light.saveOK = true;
	light.RequestDiscard([&] { assert(light.promptReloadPending); ++continued; });
	State::GetSingleton()->blocked = true;
	assert(!light.ResolveDiscardPrompt(true, false) && light.dirty && continued == 2);
	State::GetSingleton()->blocked = false;
	assert(light.ResolveDiscardPrompt(true, false, true) && !light.dirty && continued == 3);
	assert(light.reloads == 1 && light.waitFrames == 3 && !light.promptReloadPending);
	assert(!EditorWindow::GetSingleton()->settings.skipToolDiscardPrompt);
	light.dirty = true;
	light.RequestDiscard(continuation);
	light.dirty = false;
	assert(!light.ResolveDiscardPrompt(false, true) && !light.HasDiscardPrompt() && continued == 3);
}
