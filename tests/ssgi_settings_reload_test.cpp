#include "FeatureSettingsScope.h"
#include "Features/FoveatedCommon.h"
#include "Features/ScreenSpaceGIFoveationPolicy.h"
#include "Utils/RuntimeToggle.h"
#include <algorithm>
#include <atomic>
#include <iostream>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <utility>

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
	void SaveSettings(json&);
	void SetGIEnabled(bool);
	void SetGIResourcesRequested(bool);
	void SetFoveationEnabled(bool);
	bool IsEnabledRequested() const { return runtimeToggle.Get(); }
	void SetEnabled(bool enabled) { runtimeToggle.Set(enabled); }
	void SetPerformanceCostMeasurementEnabled(bool);
	json CapturePerformanceCostMeasurementState() const;
	void RestorePerformanceCostMeasurementState(const json&);
};
#include "ssgi_settings_json.h"

// Rendering inputs are boundaries; eligibility, normalization and setters are production code.
namespace globals::features
{
	struct Upscaling
	{
		bool loaded = true, maskActive = false;
		float visibleScale = 0.8f;
		struct ActiveUpscalingFoveatedProfile
		{
			bool available;
			float sharedVisibleScale;
			float sharedVisibleFeather = 0.0f;
			float centerHorizontalScale = 1.0f;
			std::array<float2, 2> centerOffsets{};
		};
		mutable unsigned profileQueries = 0;
		ActiveUpscalingFoveatedProfile GetActiveUpscalingFoveatedProfile() const
		{
			++profileQueries;
			return { maskActive, visibleScale };
		}
	} upscaling;
}
using Upscaling = globals::features::Upscaling;
void ClearScreenSpaceGIProfilerTimersIfDisabled(bool, const ScreenSpaceGI::Settings&) {}
#include "ssgi_settings_reload.h"

void Require(bool condition)
{
	if (!condition)
		throw std::runtime_error("SSGI reload invalidation mismatch");
}

void TestFoveationPolicy()
{
	using namespace ScreenSpaceGIFoveation;
	REL::Module::vr = true;
	const ScreenSpaceGI::Settings base{};
	Require(Resolve(base, true, true).IsActive());
	for (unsigned flags = 0; flags < 256; ++flags) {
		for (int resolution = 0; resolution < 3; ++resolution) {
			auto settings = base;
			const bool vr = (flags & 1) != 0;
			const bool featureActive = (flags & 2) != 0;
			const bool maskActive = (flags & 4) != 0;
			settings.EnableFoveated = (flags & 8) != 0;
			settings.ExperimentalOCUEffectFoveation = (flags & 16) != 0;
			settings.EnableGI = (flags & 32) != 0;
			settings.EnableTemporalDenoiser = (flags & 64) != 0;
			settings.EnableStereoSync = (flags & 128) != 0;
			settings.ResolutionMode = resolution;
			const auto before = settings;
			const auto status = Resolve(settings, vr, maskActive, featureActive);
			const bool compatible = vr && featureActive && !(flags & 240) && resolution == 0;
			Require(status.requested == settings.EnableFoveated && settings == before);
			Require(status.IsAvailable() == (compatible && maskActive));
			Require(status.IsActive() == (compatible && maskActive && settings.EnableFoveated));
			Require(status.NeedsSharedMask() == (compatible && settings.EnableFoveated));
		}
	}
	for (const auto& [field, reason] : {
			 std::pair{ &ScreenSpaceGI::Settings::ExperimentalOCUEffectFoveation, BlockReason::OCUSelected },
			 std::pair{ &ScreenSpaceGI::Settings::EnableGI, BlockReason::GIRequested },
			 std::pair{ &ScreenSpaceGI::Settings::EnableTemporalDenoiser, BlockReason::TemporalDenoiser },
			 std::pair{ &ScreenSpaceGI::Settings::EnableStereoSync, BlockReason::StereoSync } }) {
		auto settings = base;
		settings.*field = true;
		const auto status = Resolve(settings, true, true);
		Require(!status.IsActive() && status.blockReason == reason);
		Require(status.GetDescription()[0] != '\0');
	}
	auto settings = base;
	settings.ResolutionMode = 1;
	Require(Resolve(settings, true, true).blockReason == BlockReason::ReducedResolution);
	Require(Resolve(base, false, true).blockReason == BlockReason::NotVR);
	Require(Resolve(base, true, true, false).blockReason == BlockReason::FeatureInactive);
	Require(Resolve(base, true, false).blockReason == BlockReason::SharedMaskInactive);
	settings = base;
	settings.EnableBlur = settings.UseStereoReproject = settings.EnableExperimentalSpecularGI = true;
	Require(Resolve(settings, true, true).IsActive());
}

void TestFoveationTransitions()
{
	REL::Module::vr = true;
	auto& upscaling = globals::features::upscaling;
	upscaling.maskActive = true;
	for (float scale : { 0.65f, 0.85f }) {
		upscaling.visibleScale = scale;
		ScreenSpaceGI effect;
		ApplyPlatformSettingOverrides(effect.settings);
		Require(ResolveSharedMask(effect.settings).status.IsActive() && effect.settings.CenterFullResMaskScale == scale);
		const auto before = effect.settings;
		effect.SetFoveationEnabled(false);
		Require(!effect.settings.EnableFoveated && effect.settings.CenterFullResMaskScale == 0.0f);
		Require(effect.queuedResetHistory && !effect.recompileFlag);
		effect.queuedResetHistory = false;
		effect.SetFoveationEnabled(false);
		Require(!effect.queuedResetHistory && !effect.recompileFlag);
		effect.SetFoveationEnabled(true);
		Require(effect.settings == before && effect.queuedResetHistory && !effect.recompileFlag);
	}
	upscaling.visibleScale = 0.8f;
	for (const auto key : { "EnableGI", "EnableTemporalDenoiser", "EnableStereoSync", "ExperimentalOCUEffectFoveation", "ResolutionMode" }) {
		ScreenSpaceGI effect;
		effect.settings.ResourceProfile = effect.kResourceProfileFullGI;
		effect.LatchResourceProfile();
		ApplyPlatformSettingOverrides(effect.settings);
		const json baseline = effect.settings;
		auto selected = baseline;
		if (std::string_view(key) == "ResolutionMode")
			selected[key] = 1;
		else
			selected[key] = true;
		effect.LoadSettings(selected);
		Require(effect.settings.EnableFoveated && !ResolveSharedMask(effect.settings).status.IsActive());
		Require(effect.settings.CenterFullResMaskScale == 0.0f && effect.queuedResetHistory);
		Require(effect.recompileFlag == (std::string_view(key) != "EnableStereoSync"));
		json saved;
		effect.SaveSettings(saved);
		Require(saved[key] == selected[key]);
		Require(saved.at("EnableFoveated") == true && !saved.contains("CenterFullResMaskScale") &&
			!saved.contains("ssgiActive") && !saved.contains("ssgiBlockReason"));
		effect.recompileFlag = false;
		effect.queuedResetHistory = false;
		effect.LoadSettings(saved);
		Require(!effect.recompileFlag && !effect.queuedResetHistory);
		effect.SetFoveationEnabled(false);
		effect.SetFoveationEnabled(true);
		Require(json(effect.settings) == saved && !effect.recompileFlag);
		auto restored = baseline;
		effect.LoadSettings(restored);
		Require(ResolveSharedMask(effect.settings).status.IsActive() && effect.settings.EnableFoveated);
		Require(effect.settings.CenterFullResMaskScale == upscaling.visibleScale && effect.queuedResetHistory);
	}
	ScreenSpaceGI pending;
	pending.LatchResourceProfile();
	pending.SetGIEnabled(true);
	Require(pending.settings.EnableGI && !pending.IsGIActive() && pending.IsResourceProfileRestartPending());
	Require(!ResolveSharedMask(pending.settings).status.IsActive() && pending.settings.EnableFoveated && !pending.recompileFlag);
	pending.SetGIEnabled(false);
	ApplyPlatformSettingOverrides(pending.settings);
	Require(ResolveSharedMask(pending.settings).status.IsActive() && pending.settings.CenterFullResMaskScale == upscaling.visibleScale);
	upscaling.maskActive = false;
	SyncResolvedSharedMaskScale(pending.settings);
	Require(!ResolveSharedMask(pending.settings).status.IsActive() && pending.settings.CenterFullResMaskScale == 0.0f && pending.settings.EnableFoveated);
	upscaling.maskActive = true;
	SyncResolvedSharedMaskScale(pending.settings);
	Require(ResolveSharedMask(pending.settings).status.IsActive() && pending.settings.CenterFullResMaskScale == upscaling.visibleScale);
	ScreenSpaceGI normalized;
	auto input = json(normalized.settings);
	input["EnableGI"] = true;
	normalized.LoadSettings(input);
	Require(!normalized.settings.EnableGI && ResolveSharedMask(normalized.settings).status.IsActive());
	Require(normalized.settings.CenterFullResMaskScale == upscaling.visibleScale);
	upscaling.maskActive = false;
}

void TestLegacySaveRoundTrips()
{
	for (bool vr : { false, true })
		for (int legacyMode : { 0, 1, 2 })
			for (bool gi : { false, true })
				for (bool temporal : { false, true })
					for (int resolution : { 0, 1, 2 })
						for (bool mask : { false, true }) {
							REL::Module::vr = vr;
							globals::features::upscaling.maskActive = mask;
							json legacy{ { "Enabled", true }, { "EnableGI", gi }, { "EnableTemporalDenoiser", temporal },
								{ "ResolutionMode", resolution }, { "FoveatedPresetMode", legacyMode }, { "InteriorsOnly", false } };
							ScreenSpaceGI effect;
							effect.LoadSettings(legacy);
							Require(effect.settings.EnableFoveated == (vr && legacyMode != 0));
							Require(effect.settings.EnableGI == gi && effect.settings.EnableTemporalDenoiser == temporal &&
								effect.settings.ResolutionMode == resolution && !effect.settings.AOInteriorsOnly && !effect.settings.ILInteriorsOnly);
							Require(effect.settings.ResourceProfile == (vr && !gi ? effect.kResourceProfileAOOnly : effect.kResourceProfileFullGI));
							effect.settings.NumSlices = 9;
							effect.settings.NumSteps = 11;
							effect.settings.AOPower = 2.1f;
							effect.SetEnabled(legacyMode != 1);
							json saved;
							effect.SaveSettings(saved);
							Require(saved.at("Enabled") == json(legacyMode != 1));
							Require(!saved.contains("CenterFullResMaskScale") && !saved.contains("FoveatedPresetMode") && !saved.contains("InteriorsOnly"));
							Require(saved.at("EnableGI") == json(gi) && saved.at("EnableTemporalDenoiser") == json(temporal));
							Require(saved.at("NumSlices") == 9 && saved.at("NumSteps") == 11 && saved.at("AOPower") == effect.settings.AOPower);
							Require(vr ? saved.at("EnableFoveated") == json(legacyMode != 0) : !saved.contains("EnableFoveated"));
							ScreenSpaceGI reloaded;
							reloaded.LoadSettings(saved);
							json again;
							reloaded.SaveSettings(again);
							Require(again == saved);
							reloaded.recompileFlag = false;
							reloaded.queuedResetHistory = false;
							reloaded.LoadSettings(again);
							Require(!reloaded.recompileFlag && !reloaded.queuedResetHistory);
						}
	REL::Module::vr = true;
	ScreenSpaceGI canonical;
	json precedence{ { "EnableFoveated", false }, { "FoveatedPresetMode", 2 } };
	canonical.LoadSettings(precedence);
	Require(!canonical.settings.EnableFoveated);
	globals::features::upscaling.maskActive = false;
}

void TestFoveationScopedPersistence()
{
	REL::Module::vr = true;
	globals::features::upscaling.maskActive = true;
	ScreenSpaceGI effect;
	json selected{ { "Enabled", true }, { "EnableGI", true }, { "ResourceProfile", effect.kResourceProfileFullGI },
		{ "EnableTemporalDenoiser", true }, { "ResolutionMode", 2 }, { "EnableStereoSync", true },
		{ "EnableFoveated", true }, { "ExperimentalOCUEffectFoveation", false }, { "NumSteps", 11 }, { "GIStrength", 2.5f } };
	effect.LoadSettings(selected);
	json saved;
	effect.SaveSettings(saved);
	auto incoming = saved;
	incoming["EnableFoveated"] = false;
	incoming["ExperimentalOCUEffectFoveation"] = true;
	incoming["EnableGI"] = false;
	incoming["EnableTemporalDenoiser"] = false;
	incoming["ResolutionMode"] = 0;
	incoming["NumSteps"] = 3;
	auto loaded = FeatureSettingsScope::MergeSection("VR", "Screen Space GI", saved, incoming);
	effect.LoadSettings(loaded);
	json actual;
	effect.SaveSettings(actual);
	auto expected = saved;
	expected["EnableFoveated"] = false;
	expected["ExperimentalOCUEffectFoveation"] = true;
	Require(actual == expected);
	auto restored = FeatureSettingsScope::MergeSection("VR", "Screen Space GI", actual, saved);
	effect.LoadSettings(restored);
	effect.SaveSettings(actual);
	Require(actual == saved && !ResolveSharedMask(effect.settings).status.IsActive());
	auto defaults = FeatureSettingsScope::MergeSection("VR", "Screen Space GI", expected, json::object());
	effect.LoadSettings(defaults);
	effect.SaveSettings(actual);
	Require(actual == saved && !ResolveSharedMask(effect.settings).status.IsActive());
	globals::features::upscaling.maskActive = false;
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
	TestFoveationPolicy();
	TestFoveationTransitions();
	TestLegacySaveRoundTrips();
	TestFoveationScopedPersistence();
	std::cout << "SSGI settings, restart-only resources, foveation transitions, 144 legacy save round trips and scoped persistence passed\n";
}
