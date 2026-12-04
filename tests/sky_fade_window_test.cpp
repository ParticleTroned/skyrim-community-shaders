#include "Utils/Finite.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <utility>

namespace DirectX
{
	constexpr float XMConvertToRadians(float degrees) { return degrees * 0.017453292519943295f; }
}
namespace RE
{
	struct BSSkyShaderProperty
	{
		struct
		{
			float alpha = 1.0f;
		} kBlendColor;
	};
	template <class T>
	struct Pointer
	{
		T* value = nullptr;
		T* get() const { return value; }
	};
	struct BSTriShape
	{
		struct RuntimeData
		{
			Pointer<BSSkyShaderProperty> shaderProperty;
		} data;
		RuntimeData& GetGeometryRuntimeData() { return data; }
	};
	struct Sun
	{
		Pointer<BSTriShape> sunBase;
		Pointer<BSTriShape> sunGlare;
	};
	struct TESWeather
	{
		struct
		{
			std::int8_t sunGlare = 0;
		} data;
	};
	struct Sky
	{
		Sun* sun = nullptr;
		TESWeather* currentWeather = nullptr;
		TESWeather* lastWeather = nullptr;
		float currentWeatherPct = 1.0f;
	};
	struct Calendar
	{
		float hoursPassed = 12.0f;
		float timescale = 20.0f;
		float* timeScale = &timescale;
		float GetHoursPassed() const { return hoursPassed; }
		float GetTimescale() const { return timescale; }
	};
}
namespace globals::game
{
	inline RE::Calendar* calendar = nullptr;
	inline float* deltaTime = nullptr;
}
template <class T>
T skyrim_cast(RE::BSSkyShaderProperty* property)
{
	return static_cast<T>(property);
}
struct SkySync
{
	static constexpr float SunDiscFadeStartElevation = -2.0f;
	static constexpr float SunDiscFadeElevation = 2.0f;
	static constexpr float SunGlareScale = 1.0f / 255.0f;
	static constexpr float HoursPerDay = 24.0f;
	static constexpr float SecondsPerGameHour = 3600.0f;
	float lastGameHour = -1.0f;
	float lastHoursPassed = -1.0f;
	static void FadeSunAtHorizon(const RE::Sky* sky, float height);
	float UpdateFadeClock(float hour);
};
#include "sky_fade_clock_under_test.h"
#include "sky_fade_window_under_test.h"

void Require(bool condition, const char* message)
{
	if (!condition)
		throw std::runtime_error(message);
}
bool Close(float a, float b) { return std::abs(a - b) < 0.00001f; }
void CheckFadeClock()
{
	RE::Calendar calendar;
	float delta = 0.01f;
	globals::game::calendar = &calendar;
	globals::game::deltaTime = &delta;
	SkySync sync;
	Require(Close(sync.UpdateFadeClock(12.0f), 0.2f), "Normal elapsed time changed");
	calendar.hoursPassed += 0.125f;
	Require(Close(sync.UpdateFadeClock(12.0f), 0.2f), "Coarse calendar ticks accelerated fades");
	calendar.hoursPassed += 24.0f;
	Require(sync.UpdateFadeClock(12.0f) == 86400.0f, "Whole-day wait did not complete fades");
	calendar.hoursPassed -= 24.0f;
	Require(sync.UpdateFadeClock(12.0f) == 86400.0f, "Backward whole-day jump did not complete fades");
	Require(sync.UpdateFadeClock(18.0f) == 21600.0f, "Hour-only console jump did not advance fades");
	sync.lastGameHour = 23.99f;
	const float midnight = sync.UpdateFadeClock(0.01f);
	Require(midnight > 71.9f && midnight < 72.1f, "Midnight wrap became a day-long jump");
	calendar.timeScale = nullptr;
	Require(sync.UpdateFadeClock(0.01f) == 0.0f, "Missing timescale did not retain clock fallback");
	calendar.hoursPassed = std::numeric_limits<float>::quiet_NaN();
	Require(sync.UpdateFadeClock(0.01f) == 0.0f && sync.lastHoursPassed == -1.0f, "Invalid absolute clock was retained");
	calendar.hoursPassed = 900.0f;
	Require(sync.UpdateFadeClock(0.01f) == 0.0f, "Clock recovery caused a false jump");
	globals::game::calendar = nullptr;
	Require(sync.UpdateFadeClock(1.01f) == 3600.0f && sync.lastHoursPassed == -1.0f, "Missing calendar lost hour fallback");
	globals::game::deltaTime = nullptr;
}
int main()
{
	try {
		CheckFadeClock();
		for (uint32_t pattern : { 0x7fc00000u, 0x7f800001u, 0x7f800000u, 0xff800000u }) {
			volatile uint32_t bits = pattern;
			const float invalid = std::bit_cast<float>(static_cast<uint32_t>(bits));
			Require(Util::ClampFinite(invalid, 0.0f, 1.0f, 0.5f) == 0.5f, "Nonfinite clamp lost its fallback");
		}
		RE::BSSkyShaderProperty discProperty, glareProperty;
		RE::BSTriShape disc{ { { &discProperty } } }, glare{ { { &glareProperty } } };
		RE::Sun sun{ { &disc }, { &glare } };
		RE::TESWeather weather, previous;
		RE::Sky sky{ &sun, &weather, nullptr, 1.0f };
		for (const int byte : { 0, 127, 128, 255 }) {
			weather.data.sunGlare = static_cast<std::int8_t>(byte);
			for (const auto [height, alpha] : { std::pair{ -90.0f, 0.0f }, { -2.0f, 0.0f }, { -1.0f, 0.5f }, { 0.0f, 1.0f }, { 90.0f, 1.0f } }) {
				SkySync::FadeSunAtHorizon(&sky, DirectX::XMConvertToRadians(height));
				Require(Close(discProperty.kBlendColor.alpha, alpha), "horizon fade mismatch");
				Require(Close(glareProperty.kBlendColor.alpha, alpha * byte / 255.0f), "unsigned glare mismatch");
			}
		}
		previous.data.sunGlare = 0;
		sky.lastWeather = &previous;
		sky.currentWeatherPct = 0.25f;
		SkySync::FadeSunAtHorizon(&sky, 0.0f);
		Require(Close(glareProperty.kBlendColor.alpha, 0.25f), "weather transition blend mismatch");
		sky.lastWeather = nullptr;
		SkySync::FadeSunAtHorizon(&sky, 0.0f);
		Require(Close(glareProperty.kBlendColor.alpha, 1.0f), "missing previous weather must not dim glare");
		sun.sunBase.value = nullptr;
		SkySync::FadeSunAtHorizon(&sky, DirectX::XMConvertToRadians(-2.0f));
		Require(glareProperty.kBlendColor.alpha == 0.0f, "missing disc prevented glare fade");
		sun.sunBase.value = &disc;
		sun.sunGlare.value = nullptr;
		SkySync::FadeSunAtHorizon(&sky, DirectX::XMConvertToRadians(-2.0f));
		Require(discProperty.kBlendColor.alpha == 0.0f, "missing glare prevented disc fade");
		SkySync::FadeSunAtHorizon(&sky, std::numeric_limits<float>::quiet_NaN());
		Require(discProperty.kBlendColor.alpha == 0.0f, "invalid height changed visibility");
		sky.sun = nullptr;
		SkySync::FadeSunAtHorizon(&sky, 0.0f);
		SkySync::FadeSunAtHorizon(nullptr, 0.0f);
		std::cout << "Horizon fade, glare, weather blend, fade clock and invalid data checks passed\n";
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
