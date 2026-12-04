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
	static constexpr int kResourceProfileAOOnly = 0, kResourceProfileFullGI = 1;
#include "ssgi_settings.h"
	Util::RuntimeToggle runtimeToggle{ true };
	bool recompileFlag = false;
	std::atomic_bool queuedResetHistory{ false };
	bool HasGIResources() const { return true; }
	void LoadSettings(json&);
};
#include "ssgi_settings_json.h"

// Platform and profiler effects are boundaries; execute the production reload itself.
void ResetVRSpecificSettings(ScreenSpaceGI::Settings&) {}
void ApplyPlatformSettingOverrides(ScreenSpaceGI::Settings&) {}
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
		for (auto name : { "EnableGI", "EnableExperimentalSpecularGI", "EnableTemporalDenoiser", "EnableAdaptiveSampling", "ExperimentalOCUEffectFoveation" }) {
			ScreenSpaceGI changed;
			json input = changed.settings;
			input[name] = !input[name].get<bool>();
			changed.LoadSettings(input);
			Require(changed.recompileFlag && changed.queuedResetHistory);
		}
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
	std::cout << "SSGI unchanged, pending, shader, visual and normalized reload cases passed\n";
}
