#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>

namespace RE
{
	struct NiPoint3
	{
		float x, y, z;
	};
	struct NiColor
	{
		float red, green, blue;
	};
	struct NiMatrix3
	{
		float entry[3][3]{};
	};
	struct NiUpdateData
	{};
	struct Light
	{
		struct
		{
			NiMatrix3 rotate;
		} local;
		void Update(NiUpdateData&) {}
	};
	struct Sun
	{
		Light* light;
	};
	struct TESWeather
	{
		enum ColorTypes
		{
			kSunlight
		};
	};
	struct Sky
	{
		Sun* sun;
		TESWeather* currentWeather;
		TESWeather* lastWeather = nullptr;
		float flash = 0.0f;
		NiColor skyColor[1]{ { 0.2f, 0.3f, 0.4f } };
	};
	struct Setting
	{
		float value = 1.0f;
		float GetFloat() const { return value; }
	};
	struct Calendar
	{
		float GetHoursPassed() const { return 12.0f; }
		float GetTimescale() const { return 0.0f; }
	};
}
namespace globals::game
{
	RE::Calendar clock;
	RE::Calendar* calendar = &clock;
	float* deltaTime = nullptr;
}

struct SkySync
{
	struct
	{
		bool Enabled = true;
	} settings;
	bool loaded = true;
	bool worldspaceDisabled = false;
	bool directionalFlashActive = false;
	static inline RE::Setting* gWeatherFlashDirectional = nullptr;
	static constexpr float SecondsPerGameHour = 3600.0f;
	static constexpr float DefaultVolumetricLightingIntensityFactor = 1.0f;
	float volumetricLightingIntensityFactor = DefaultVolumetricLightingIntensityFactor;
	enum class Caster
	{
		Sun,
		Masser,
		Secunda,
		None
	};
	struct ShadowFader
	{
		enum class Phase
		{
			None,
			FadeOut,
			FadeIn
		};
		static constexpr float FadeTime = 100.0f;
		Phase fadePhase = Phase::None;
		Caster current = Caster::None;
		Caster target = Caster::None;
		float fadeTimer = 0.0f;
		float previousHoursPassed = 0.0f;
		std::optional<RE::NiPoint3> celestialDirection;
		unsigned clamps = 0;
		float Update(const RE::Sun*, RE::NiPoint3[], float[], bool, float);
		static float SetLighting(const RE::Sun*, RE::NiPoint3, float);
		static void ClampDirection(RE::NiPoint3&);
		static float ComputeVLFactor(const RE::NiPoint3&, const RE::NiPoint3&) { return 1.0f; }
		void LockSunElevation(RE::NiPoint3[], float) {}
		void Reset() { *this = {}; }
	} shadowFader;
	struct Sky_Update
	{
		static void thunk(RE::Sky*);
		static inline void (*func)(RE::Sky*) = nullptr;
	};
	RE::NiPoint3 directions[3]{ { 0.6f, 0.0f, 0.8f }, { 0.0f, 0.6f, 0.8f }, { -0.6f, 0.0f, 0.8f } };
	float intensities[3]{ 1.0f, 0.6f, 0.3f };
	bool day = true;
	void CaptureDirectionalFlash(const RE::Sky*);
	void ResetRuntimeState();
	static float NormalizeVolumetricLightingIntensity(float);
	void RestoreSunlight() {}
	void RestoreWeatherLensFlares() {}
	void UpdateWorldspace() {}
	void ApplyWeatherLensFlareSetting(const RE::Sky*) {}
	void Update(const RE::Sky* sky)
	{
		if (!loaded || !settings.Enabled || worldspaceDisabled || !sky) {
			ResetRuntimeState();
			return;
		}
		volumetricLightingIntensityFactor = shadowFader.Update(sky->sun, directions, intensities, day, 12.0f);
	}
};
namespace globals::features
{
	SkySync skySync;
}
void SkySync::ShadowFader::ClampDirection(RE::NiPoint3&) { ++globals::features::skySync.shadowFader.clamps; }

#include "sky_flash_capture_under_test.h"
#include "sky_flash_caster_under_test.h"
#include "sky_flash_intensity_under_test.h"
#include "sky_flash_lighting_under_test.h"
#include "sky_flash_reset_under_test.h"

void Require(bool value, const char* message)
{
	if (!value)
		throw std::runtime_error(message);
}
bool Same(const RE::NiPoint3& a, const RE::NiPoint3& b) { return a.x == b.x && a.y == b.y && a.z == b.z; }
RE::NiPoint3 Direction(const RE::Light& light)
{
	const auto& m = light.local.rotate;
	return { -m.entry[0][0], -m.entry[1][0], -m.entry[2][0] };
}

int main()
{
	try {
		auto& feature = globals::features::skySync;
		RE::Setting setting;
		SkySync::gWeatherFlashDirectional = &setting;
		RE::Light light;
		RE::Sun sun{ &light };
		RE::TESWeather weather;
		RE::Sky sky{ &sun, &weather };
		SkySync::Sky_Update::func = [](RE::Sky* live) {
			globals::features::skySync.CaptureDirectionalFlash(live);
			live->flash = 0.0f;
		};
		for (const bool day : { true, false }) {
			feature.day = day;
			const auto caster = day ? SkySync::Caster::Sun : SkySync::Caster::Masser;
			const auto expected = feature.directions[static_cast<int>(caster)];
			for (const float flash : { 1.0f, 0.01f, 0.000001f }) {
				sky.flash = flash;
				const auto clamps = feature.shadowFader.clamps;
				SkySync::Sky_Update::thunk(&sky);
				Require(Same(Direction(light), { 0.0f, 0.0f, 1.0f }), "Visible flash must remain overhead after native timer advancement");
				Require(feature.shadowFader.clamps == clamps, "Lightning must bypass celestial elevation clamping");
				Require(feature.shadowFader.current == caster && feature.shadowFader.celestialDirection && Same(*feature.shadowFader.celestialDirection, expected), "Flash must preserve celestial caster tracking");
			}
			SkySync::Sky_Update::thunk(&sky);
			Require(Same(Direction(light), expected), "Flash end must restore the active sun/moon direction");
		}
		for (int scenario = 0; scenario < 12; ++scenario) {
			sky.flash = 1.0f;
			feature.CaptureDirectionalFlash(&sky);
			Require(feature.directionalFlashActive, "Fixture must start with visible lightning");
			const RE::Sky* sampled = &sky;
			switch (scenario) {
			case 0:
				feature.loaded = false;
				break;
			case 1:
				feature.settings.Enabled = false;
				break;
			case 2:
				feature.worldspaceDisabled = true;
				break;
			case 3:
				sampled = nullptr;
				break;
			case 4:
				sky.currentWeather = nullptr;
				break;
			case 5:
				sky.lastWeather = &weather;
				break;
			case 6:
				SkySync::gWeatherFlashDirectional = nullptr;
				break;
			case 7:
				sky.flash = 0.0f;
				break;
			case 8:
				setting.value = -1.0f;
				break;
			case 9:
				sky.flash = std::numeric_limits<float>::infinity();
				break;
			case 10:
				sky.skyColor[0] = {};
				break;
			case 11:
				sky.skyColor[0].red = std::numeric_limits<float>::quiet_NaN();
				break;
			}
			feature.CaptureDirectionalFlash(sampled);
			Require(!feature.directionalFlashActive, "Invalid or inactive flash must clear the previous latch");
			feature.loaded = feature.settings.Enabled = true;
			feature.worldspaceDisabled = false;
			sky.currentWeather = &weather;
			sky.lastWeather = nullptr;
			sky.skyColor[0] = { 0.2f, 0.3f, 0.4f };
			setting.value = 1.0f;
			SkySync::gWeatherFlashDirectional = &setting;
		}
		sky.flash = 1.0f;
		feature.CaptureDirectionalFlash(&sky);
		SkySync::Sky_Update::func = [](RE::Sky*) {};
		SkySync::Sky_Update::thunk(&sky);
		Require(!feature.directionalFlashActive, "Skipped colour stage must not reuse a stale flash");
		feature.CaptureDirectionalFlash(&sky);
		feature.ResetRuntimeState();
		Require(!feature.directionalFlashActive && !feature.shadowFader.celestialDirection, "Runtime reset must clear flash and caster state");
		std::cout << "Sky directional flash checks passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
