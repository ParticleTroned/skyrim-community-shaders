#include "Utils/RuntimeToggle.h"
#include <algorithm>
#include <atomic>
#include <iostream>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <tuple>

using json = nlohmann::json;
using uint = unsigned;
struct float2
{
	float x, y;
	bool operator==(const float2&) const = default;
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(float2, x, y)
namespace REL
{
	struct Module
	{
		static inline bool vr = false;
		static bool IsVR() { return vr; }
	};
}
struct ScreenSpaceGI
{
#include "ssgi_settings.h"
	Util::RuntimeToggle runtimeToggle{ true };
	bool recompileFlag = false;
	std::atomic_bool queuedResetHistory{ false };
	void LoadSettings(json&);
	void SetGIEnabled(bool);
	void SetGIResourcesRequested(bool);
	bool IsEnabledRequested() const { return runtimeToggle.Get(); }
	void SetEnabled(bool enabled) { runtimeToggle.Set(enabled); }
	void SetPerformanceCostMeasurementEnabled(bool);
	json CapturePerformanceCostMeasurementState() const;
	void RestorePerformanceCostMeasurementState(const json&);
};
#include "ssgi_settings_json.h"

// Rendering and profiler effects are boundaries; settings normalization is production code.
bool IsRuntimeFoveatedActive(const ScreenSpaceGI::Settings&) { return false; }
float GetUpscalingActiveSharedMaskScale() { return 0.0f; }
void ClearScreenSpaceGIProfilerTimersIfDisabled(bool, const ScreenSpaceGI::Settings&) {}
#include "ssgi_settings_reload.h"

void Require(bool condition)
{
	if (!condition)
		throw std::runtime_error("SSGI reload invalidation mismatch");
}
int main()
{
	for (bool vr : { false, true }) {
		REL::Module::vr = vr;
		ScreenSpaceGI effect;
		json same = effect.settings;
		effect.LoadSettings(same);
		Require(!effect.recompileFlag && !effect.queuedResetHistory);
		effect.recompileFlag = true;
		effect.LoadSettings(same);
		Require(effect.recompileFlag && !effect.queuedResetHistory);
		for (auto name : { "EnableGI", "EnableExperimentalSpecularGI", "EnableTemporalDenoiser", "EnableAdaptiveSampling" }) {
			ScreenSpaceGI changed;
			changed.settings.ResourceProfile = changed.kResourceProfileFullGI;
			changed.settings.EnableGI = true;
			changed.LatchResourceProfile();
			json input = changed.settings;
			input[name] = !input[name].get<bool>();
			changed.LoadSettings(input);
			Require(changed.recompileFlag && changed.queuedResetHistory);
		}
		ScreenSpaceGI session;
		Require(!session.resourceProfileLatched && !session.IsResourceProfileRestartPending());
		session.LatchResourceProfile();
		const auto initial = session.activeResourceProfile;
		Require(session.HasGIResources() == !vr);
		session.SetGIResourcesRequested(vr);
		Require(session.IsResourceProfileRestartPending());
		for (int reset = 0; reset < 3; ++reset) {
			session.LatchResourceProfile();
			Require(session.activeResourceProfile == initial);
		}
		if (vr) {
			session.SetGIEnabled(true);
			Require(session.settings.EnableGI && !session.IsGIActive() && !session.recompileFlag);
		} else {
			Require(!session.settings.EnableGI && !session.IsGIActive() && session.HasGIResources());
			session.SetGIEnabled(true);
			Require(session.IsGIActive() && !session.IsResourceProfileRestartPending());
			session.SetGIResourcesRequested(false);
		}
		json saved = session.settings;
		ScreenSpaceGI restarted;
		restarted.LoadSettings(saved);
		restarted.LatchResourceProfile();
		Require(restarted.activeResourceProfile != initial && !restarted.IsResourceProfileRestartPending());
		Require(restarted.IsGIActive() == vr);
		session.SetGIResourcesRequested(!vr);
		Require(!session.IsResourceProfileRestartPending());
		ScreenSpaceGI measured;
		measured.settings.ResourceProfile = measured.kResourceProfileAOOnly;
		measured.SetGIResourcesRequested(false);
		measured.LatchResourceProfile();
		measured.recompileFlag = false;
		measured.settings.ResolutionMode = 2;
		measured.SetPerformanceCostMeasurementEnabled(true);
		Require(measured.settings.ResourceProfile == measured.kResourceProfileAOOnly && !measured.settings.EnableGI &&
				!measured.IsResourceProfileRestartPending() && measured.recompileFlag && measured.queuedResetHistory);
		auto snapshot = measured.CapturePerformanceCostMeasurementState();
		snapshot["ResourceProfile"] = measured.kResourceProfileFullGI;
		snapshot["EnableGI"] = true;
		measured.recompileFlag = false;
		measured.RestorePerformanceCostMeasurementState(snapshot);
		Require(measured.settings.EnableGI && !measured.IsGIActive() && measured.IsResourceProfileRestartPending() && !measured.recompileFlag);
		ScreenSpaceGI full;
		full.settings.ResourceProfile = full.kResourceProfileFullGI;
		full.LatchResourceProfile();
		full.SetGIEnabled(false);
		full.recompileFlag = false;
		auto enabled = full.CapturePerformanceCostMeasurementState();
		enabled["EnableGI"] = true;
		full.RestorePerformanceCostMeasurementState(enabled);
		Require(full.IsGIActive() && full.recompileFlag && full.queuedResetHistory);
		const auto beforeInvalid = full.CapturePerformanceCostMeasurementState();
		full.RestorePerformanceCostMeasurementState(nullptr);
		Require(full.CapturePerformanceCostMeasurementState() == beforeInvalid);
		ScreenSpaceGI visual;
		json input = visual.settings;
		input["AOPower"] = visual.settings.AOPower + 0.25f;
		visual.LoadSettings(input);
		Require(!visual.recompileFlag && visual.queuedResetHistory);
		ScreenSpaceGI normalized;
		normalized.settings.ResolutionMode = 2;
		input = normalized.settings;
		input["ResolutionMode"] = 999;
		normalized.LoadSettings(input);
		Require(!normalized.recompileFlag && !normalized.queuedResetHistory);
	}
	std::cout << "SSGI settings, restart-only resources, cancellation, target rebuilds and pending GI cases passed\n";
}
