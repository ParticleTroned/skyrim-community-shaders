#include "../package/Shaders/Common/WetternessDrying.hlsli"
#include "Features/WetternessLightingPolicy.h"
#include "Utils/PrecipitationFade.h"
#include "commonlib_d3d_bridge_fake.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using uint = unsigned int;
struct float2
{
	float x, y;
};
struct float4
{
	float x, y, z, w;
};
namespace WetternessSnowMelt
{
	bool active = false;
	bool HasHistory() { return active; }
}
namespace WaterRainRipples
{
	bool featureEnabled = false, vanillaEnabled = false;
	void UpdateSettings(bool feature, bool vanilla)
	{
		featureEnabled = feature;
		vanillaEnabled = vanilla;
	}
}
namespace REX::W32
{
	struct XMFLOAT4X4
	{
		float data[16]{};
	};
}
#define STATIC_ASSERT_ALIGNAS_16(Type) static_assert(sizeof(Type) % 16 == 0)
unsigned weatherUpdates = 0;
#define CS_PROFILE_CPU_SCOPE(label) ++weatherUpdates

struct ID3D11ShaderResourceView
{};
namespace REL
{
	struct Module
	{
		static inline bool isAE = false;
		static bool IsAE() { return isAE; }
	};
}
namespace RE
{
	template <class T>
	struct Value
	{
		T value{};
		T get() const { return value; }
		bool any(T flag) const { return (static_cast<uint>(value) & static_cast<uint>(flag)) != 0; }
	};
	struct BGSShaderParticleGeometryData
	{
		enum class DataID
		{
			kParticleDensity
		};
		struct Setting
		{
			float f;
		};
		float density = 3.0f;
		Setting GetSettingValue(DataID) const { return { density }; }
	};
	struct TESWeather
	{
		enum class WeatherDataFlag
		{
			kRainy = 1,
			kSnow = 2,
			kCloudy = 4,
			kPleasant = 8
		};
		struct
		{
			Value<WeatherDataFlag> flags;
			std::uint8_t precipitationBeginFadeIn = 0;
			std::uint8_t precipitationEndFadeOut = 255;
		} data;
		BGSShaderParticleGeometryData* precipitationData = nullptr;
	};
	struct BSParticleShaderRainEmitter
	{
		REX::W32::XMFLOAT4X4 occlusionProjection{};
	};
	struct Geometry
	{
		BSParticleShaderRainEmitter* emitter = nullptr;
		BSParticleShaderRainEmitter* get() const { return emitter; }
		explicit operator bool() const { return emitter != nullptr; }
	};
	struct Precipitation
	{
		Geometry currentPrecip, lastPrecip;
	};
	struct Climate
	{
		struct
		{
			struct
			{
				float begin, end;
			} sunrise{ 36, 48 }, sunset{ 108, 120 };
		} timing;
	};
	struct Sky
	{
		enum class Mode
		{
			kFull,
			kInterior
		};
		Value<Mode> mode{ Mode::kFull };
		TESWeather* currentWeather = nullptr;
		TESWeather* lastWeather = nullptr;
		float currentWeatherPct = 1.0f, currentGameHour = 12.0f;
		Climate* currentClimate = nullptr;
		Precipitation* precip = nullptr;
		bool raining = false;
		bool IsRaining() const { return raining; }
	};
	struct Calendar
	{
		static inline Calendar* singleton = nullptr;
		double seconds = 0.0;
		static Calendar* GetSingleton() { return singleton; }
		double GetCurrentGameTime() const { return seconds / 86400.0; }
		uint32_t GetMonth() const { return 6; }
	};
	float frameDelta = 1.0f / 60.0f;
	float GetSecondsSinceLastFrame() { return frameDelta; }
	struct UI
	{
		bool paused = false;
		bool GameIsPaused() const { return paused; }
	};
	enum RENDER_TARGETS_DEPTHSTENCIL
	{
		kPRECIPITATION_OCCLUSION_MAP
	};
	struct Renderer
	{
		struct DepthData
		{
			struct
			{
				ID3D11ShaderResourceView* depthSRV = nullptr;
			} depthStencils[1];
		} depths;
		DepthData& GetDepthStencilData() { return depths; }
	};
}
struct Context
{
	unsigned binds = 0, clears = 0;
	std::array<ID3D11ShaderResourceView*, 2> rainViews{};
	void PSSetShaderResources(uint slot, uint count, ID3D11ShaderResourceView* const* views)
	{
		for (uint i = 0; i < count; ++i)
			rainViews.at(slot + i - 70) = views[i];
		++binds;
		if (count == 2 && !views[0] && !views[1])
			++clears;
	}
};
namespace globals
{
	struct State
	{
		uint32_t frameCount = 0;
	};
	State* state = nullptr;
	namespace game
	{
		RE::Sky* sky = nullptr;
		RE::UI* ui = nullptr;
		RE::Renderer* renderer = nullptr;
	}
	namespace d3d
	{
		Context* context = nullptr;
	}
}
namespace Util
{
	namespace Units
	{
		constexpr float GAME_UNIT_TO_M = 0.01428f;
	}
	bool interior = false;
	bool IsInterior() { return interior; }
	RE::BSParticleShaderRainEmitter* GetRainEmitterFromPrecipGeometry(RE::BSParticleShaderRainEmitter* emitter) { return emitter; }
}

struct Wetterness
{
#include "wetterness_members.h"
#include "wetterness_state.h"
	bool loaded = true;
	struct
	{
		ID3D11ShaderResourceView view;
		ID3D11ShaderResourceView* get() const { return const_cast<ID3D11ShaderResourceView*>(&view); }
		explicit operator bool() const { return true; }
	} puddleMaskSrv;
	static constexpr float MAX_RAIN_PARTICLE_DENSITY = 3.0f;
	bool IsRuntimeActive() const { return loaded && settings.EnableWetterness != 0; }
	void ResetRuntimeState() const;
	void BindRainResources(bool active) const;
	void SetPerformanceToggleEnabled(bool enabled);
	void InvalidateSanitizedSettingsCache();
	void DetectCurrentPreset() {}
	std::vector<std::string> GetPerformancePresetNames() const;
	std::string GetPerformancePresetName() const;
	bool ApplyPerformancePreset(std::string_view name);
	const Settings& GetSanitizedSettings() const;
	bool HasPendingDrying() const;
	void DecayRainHistory(float) const;
	float UpdateRuntimeClock(bool) const;
	PerFrame MakeDryPerFrameData() const;
	bool IsRuntimeProcessingActive() const;
	float4 GetDryingHours(float) const;
	float GetRainFilmPercent() const;
	void SetRainFilmPercent(float percent);
	void Prepass();
};
namespace
{
	// clang-format off
#include "wetterness_constants.h"
#include "wetterness_weather.h"
#include "wetterness_shader_settings.h"
#include "wetterness_packing.h"
#include "wetterness_sanitization.h"
#include "wetterness_preset_definitions.h"
#include "wetterness_reflection_ui.h"
#include "wetterness_presets.h"
	// clang-format on
}
#include "wetterness_activity.h"
#include "wetterness_quality_presets.h"
#include "wetterness_reset.h"
#include "wetterness_update.h"

namespace
{
	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}

	struct Fixture
	{
		Wetterness wetness;
		globals::State state;
		RE::Calendar calendar;
		RE::UI ui;
		RE::Sky sky;
		RE::Climate climate;
		RE::BGSShaderParticleGeometryData particles;
		RE::TESWeather clear, rainy;
		RE::BSParticleShaderRainEmitter emitter;
		RE::Precipitation precip;
		RE::Renderer renderer;
		Context context;

		Fixture()
		{
			globals::state = &state;
			globals::game::sky = &sky;
			globals::game::ui = &ui;
			globals::game::renderer = &renderer;
			globals::d3d::context = &context;
			RE::Calendar::singleton = &calendar;
			RE::frameDelta = 1.0f / 60.0f;
			Util::interior = false;
			weatherUpdates = 0;
			WetternessSnowMelt::active = false;
			wetness.ResetRuntimeState();
			clear.data.flags.value = RE::TESWeather::WeatherDataFlag::kPleasant;
			rainy.data.flags.value = RE::TESWeather::WeatherDataFlag::kRainy;
			rainy.precipitationData = &particles;
			sky.currentWeather = &clear;
			sky.lastWeather = &clear;
			sky.currentClimate = &climate;
			sky.precip = &precip;
		}
		Wetterness::PerFrame Step(double seconds = 1)
		{
			calendar.seconds += seconds;
			++state.frameCount;
			auto data = wetness.GetCommonBufferData();
			if (wetness.loaded)
				wetness.Prepass();
			return data;
		}
		void Rain()
		{
			sky.currentWeather = &rainy;
			sky.raining = true;
			precip.currentPrecip.emitter = &emitter;
		}
		void Dry()
		{
			sky.currentWeather = sky.lastWeather = &clear;
			sky.raining = false;
			precip.currentPrecip.emitter = nullptr;
		}
	};

	void CheckIdleAndRestart()
	{
		Fixture f;
		f.wetness.settings.MaxShoreWetness = 0.63f;
		f.wetness.settings.ShoreRange = 53;
		f.wetness.shorePersistentDarkeningStrength = 1.4f;
		const auto fresh = f.Step();
		Require(!fresh.settings.EnableWetterness && weatherUpdates == 0 && f.context.binds == 0, "Fresh dry weather did rain work");
		f.Rain();
		f.Step();
		const auto raining = f.Step(8 * 3600);
		Require(raining.Raining > 0 && raining.Wetness > 0 && raining.PuddleWetness > 0, "Rain did not accumulate");
		f.Dry();
		f.Step();
		const auto dried = f.Step(16 * 3600);
		Require(!dried.settings.EnableWetterness && dried.Wetness == 0 && dried.PuddleWetness == 0 && dried.GrassWetnessPhase == 0, "Dry storm kept render work active");
		Require(!f.wetness.IsRuntimeProcessingActive() && f.wetness.runtimeState.postRainEventWeight == 0, "Finished drying retained its activity latch");
		Require(f.wetness.runtimeState.rainEventExposure > 0, "Idle transition erased future storm history");
		Require(dried.settings.MaxShoreWetness == fresh.settings.MaxShoreWetness && dried.settings.ShoreRange == fresh.settings.ShoreRange &&
					dried.settings.ShorePersistentDarkeningStrength == fresh.settings.ShorePersistentDarkeningStrength,
			"Drying changed shore controls");
		const auto updates = weatherUpdates, binds = f.context.binds;
		const float exposure = f.wetness.runtimeState.rainEventExposure;
		f.Step(3600);
		Require(weatherUpdates == updates && f.context.binds == binds && f.context.clears == 1, "Idle frames repeated weather or resource work");
		Require(f.wetness.runtimeState.rainEventExposure < exposure, "Idle weather history stopped decaying");
		f.Step(48 * 3600);
		Require(f.wetness.runtimeState.rainEventExposure == 0 && weatherUpdates == updates && f.context.binds == binds, "Exhausted history reactivated dry work");
		f.Rain();
		const auto restarted = f.Step(1);
		Require(restarted.Raining > 0 && restarted.Wetness > 0 && restarted.Wetness < 0.01f, "Rain restart accumulated dry elapsed time or stayed disabled");
		const auto cached = f.wetness.GetCommonBufferData();
		Require(cached.Wetness == restarted.Wetness && weatherUpdates == updates + 1, "Same frame advanced the simulation twice");
	}

	void CheckMasterTransitions()
	{
		for (bool unload : { false, true }) {
			Fixture f;
			f.wetness.InvalidateSanitizedSettingsCache();
			ID3D11ShaderResourceView depth;
			f.renderer.depths.depthStencils[0].depthSRV = &depth;
			f.Step();
			f.Rain();
			const auto rain = f.Step(300);
			Require(rain.Raining > 0 && rain.Wetness > 0 && f.context.rainViews[0] == &depth &&
						f.context.rainViews[1] == f.wetness.puddleMaskSrv.get() && f.context.binds == 1,
				"Rain did not bind precipitation and puddle resources in shader order");

			if (unload)
				f.wetness.loaded = false;
			else
				f.wetness.settings.EnableWetterness = 0;
			f.wetness.InvalidateSanitizedSettingsCache();
			if (unload) {
				// Unloaded features no longer receive a prepass from the renderer.
				globals::d3d::context = nullptr;
				f.wetness.GetCommonBufferData();
				Require(f.context.clears == 0, "A missing context cannot release rain views");
				globals::d3d::context = &f.context;
			} else {
				f.wetness.Prepass();
			}
			const auto disabled = f.wetness.GetCommonBufferData();
			Require(f.context.clears == 1, "Rain views survived a master disable or unload");
			Require(!WaterRainRipples::featureEnabled, "An inactive feature kept suppressing native weather");
			Require(!disabled.settings.EnableWetterness && disabled.Wetness == 0 && disabled.Raining == 0 &&
						disabled.settings.MaxShoreWetness == 0 && !f.wetness.IsRuntimeProcessingActive(),
				"Disabling Wetterness reused rain from earlier in the frame");
			f.Step();
			Require(!f.context.rainViews[0] && !f.context.rainViews[1] && f.context.clears == 1,
				"Inactive Wetterness must release both rain views once");

			f.wetness.loaded = true;
			f.wetness.settings.EnableWetterness = 1;
			f.wetness.InvalidateSanitizedSettingsCache();
			const auto resumed = f.wetness.GetCommonBufferData();
			Require(resumed.settings.EnableWetterness && resumed.Raining > 0 && resumed.Wetness == 0,
				"Re-enabling Wetterness reused disabled output or accumulated inactive time");
			f.wetness.Prepass();
			Require(f.context.rainViews[0] == &depth && f.context.rainViews[1] == f.wetness.puddleMaskSrv.get(),
				"Re-enabling Wetterness failed to rebind rain resources");
		}
	}

	void CheckPrepassTransitions()
	{
		Fixture f;
		f.wetness.Prepass();
		Require(f.context.binds == 0, "A dry prepass without an earlier upload bound rain resources");
		f.Rain();
		f.calendar.seconds += 300;
		++f.state.frameCount;
		f.wetness.Prepass();
		const auto rain = f.wetness.GetCommonBufferData();
		Require(f.context.binds == 1 && rain.Wetness > 0 && weatherUpdates == 1,
			"Prepass and rendering must share the current weather snapshot");
		f.wetness.SetPerformanceToggleEnabled(false);
		f.calendar.seconds += 300;
		f.wetness.SetPerformanceToggleEnabled(true);
		const auto resumed = f.wetness.GetCommonBufferData();
		Require(resumed.Wetness == 0 && resumed.Raining > 0 && weatherUpdates == 2,
			"An off/on cycle between uploads kept stale accumulation");
		globals::game::renderer = nullptr;
		f.wetness.Prepass();
		f.wetness.Prepass();
		Require(f.context.clears == 1, "Renderer loss must release bound views exactly once");
		globals::game::renderer = &f.renderer;
		f.wetness.Prepass();
		Require(f.context.rainViews[1] == f.wetness.puddleMaskSrv.get() && weatherUpdates == 2,
			"Renderer recovery lost the puddle mask or advanced the clock twice");
	}

	void CheckReflectionModes()
	{
		for (bool rainy : { false, true }) {
			Fixture f;
			if (rainy)
				f.Rain();
			auto& wetness = f.wetness;
			wetness.modernWetIndirectSpecularScale = 0.30f;
			wetness.legacyWetIndirectSpecularScale = 0.28f;
			wetness.settings.EnableLegacyWetReflection = 1;
			const auto modern = f.Step().settings;
			Require(modern.EnableModernWetReflection && !modern.EnableLegacyWetReflection &&
						std::abs(modern.WetIndirectSpecularScale - 0.02f) < 1e-6f,
				"Conflicting modes must retain the modern reflection curve");
			wetness.settings.EnableModernWetReflection = 0;
			wetness.settings.EnableLegacyWetReflection = 1;
			wetness.InvalidateSanitizedSettingsCache();
			const auto legacy = f.Step().settings;
			Require(legacy.EnableLegacyWetReflection && !legacy.EnableModernWetReflection &&
						std::abs(legacy.WetIndirectSpecularScale - 0.001f) < 1e-6f,
				"Legacy Wetterness reflection mode lost its own curve");
			wetness.settings.EnableLegacyWetReflection = 0;
			wetness.InvalidateSanitizedSettingsCache();
			Require(f.Step().settings.WetIndirectSpecularScale == 0, "Disabled reflections retained a cached scale");
		}
	}

	void CheckGrassAndClock()
	{
		Fixture f;
		f.wetness.enableWeatherDrivenDryingModel = false;
		f.wetness.settings.StoneDryingMultiplier = f.wetness.settings.DirtDryingMultiplier = 1;
		f.wetness.puddleDryingHours = 1;
		f.wetness.settings.GrassDryingMultiplier = 24;
		f.Step();
		f.Rain();
		f.Step(3600);
		f.Dry();
		f.Step();
		auto data = f.Step(12 * 3600);
		Require(data.Wetness == 0 && data.PuddleWetness == 0 && data.GrassWetnessPhase > 0.49f, "Grass drying was cut off with surface wetness");
		f.ui.paused = true;
		const float phase = data.GrassWetnessPhase;
		data = f.Step(0);
		Require(data.GrassWetnessPhase == phase, "Paused frame advanced drying");
		Util::interior = true;
		f.sky.mode.value = RE::Sky::Mode::kInterior;
		data = f.Step(13 * 3600);
		Require(!data.settings.EnableWetterness && !f.wetness.HasPendingDrying(), "Wait/interior transition prevented dry retirement");
		Util::interior = false;
		f.sky.mode.value = RE::Sky::Mode::kFull;
		f.ui.paused = false;
		f.Rain();
		f.Step(3600);
		f.Dry();
		data = f.Step(-48 * 3600);
		Require(!data.settings.EnableWetterness && f.wetness.runtimeState.rainEventExposure == 0, "Calendar rewind retained wet state");
		RE::Calendar::singleton = nullptr;
		f.Rain();
		data = f.Step();
		Require(data.Wetness > 0, "Missing calendar did not use frame delta");
		const float fallbackDepth = f.wetness.runtimeState.wetnessDepth;
		RE::Calendar::singleton = &f.calendar;
		f.Step(3600);
		Require(f.wetness.runtimeState.wetnessDepth == fallbackDepth, "Returning calendar counted fallback elapsed time twice");
		f.Step(1);
		Require(f.wetness.runtimeState.wetnessDepth > fallbackDepth, "Returning calendar did not resume progression");
		f.calendar.seconds = std::numeric_limits<double>::quiet_NaN();
		f.Step();
		Require(!f.wetness.runtimeState.hasLastGameTime && std::isfinite(f.wetness.runtimeState.wetnessDepth), "Invalid calendar poisoned runtime state");
		RE::frameDelta = std::numeric_limits<float>::infinity();
		const float validDepth = f.wetness.runtimeState.wetnessDepth;
		f.Step();
		Require(f.wetness.runtimeState.wetnessDepth == validDepth, "Invalid frame time advanced wetness");
		f.calendar.seconds = 1000;
		f.Step();
		Require(f.wetness.runtimeState.hasLastGameTime && f.wetness.runtimeState.wetnessDepth == validDepth, "Valid calendar did not recover cleanly");
	}

	void CheckTransitionsAndOverrides()
	{
		Fixture f;
		f.Step();
		f.sky.lastWeather = &f.rainy;
		f.sky.currentWeatherPct = 0.5f;
		f.precip.lastPrecip.emitter = &f.emitter;
		Require(f.wetness.IsRuntimeProcessingActive(), "Activity query missed outgoing rain");
		const auto transition = f.Step(60);
		Require(transition.Raining > 0 && transition.Wetness > 0, "Outgoing rain was skipped when engine flag cleared");
		f.Dry();
		f.sky.currentWeatherPct = 1;
		f.wetness.ResetRuntimeState();
		f.wetness.debugSettings.EnableWetnessOverride = true;
		f.wetness.debugSettings.WetnessOverride.y = 0.4f;
		Require(f.Step().Wetness == 0.4f, "Dry fast path ignored debug override");
		Util::interior = true;
		f.Rain();
		auto& debug = f.wetness.debugSettings;
		debug.EnableIntExOverride = true;
		debug.WetnessOverride.x = 0.2f;
		const auto fullSky = f.Step(300);
		Require(fullSky.Wetness == 0.4f && fullSky.Raining == 0 && fullSky.PuddleWetness == 0 && fullSky.GrassWetnessPhase == 0,
			"An interior with full sky must isolate the override from natural rain");
		f.sky.mode.value = RE::Sky::Mode::kInterior;
		debug.EnableRainOverride = debug.EnablePuddleOverride = true;
		debug.RainOverride = { 0.3f, 0.8f };
		debug.PuddleWetnessOverride = { 0.6f, 0.9f };
		const auto interior = f.Step();
		Require(interior.Wetness == 0.2f && interior.Raining == 0.3f && interior.PuddleWetness == 0.6f && interior.GrassWetnessPhase == 1,
			"Interior overrides must select the interior channel for each effect");
		f.wetness.settings.EnableWetterness = 0;
		const auto disabled = f.Step();
		Require(!disabled.settings.EnableWetterness && disabled.Wetness == 0 && disabled.settings.MaxShoreWetness == 0, "Master disable retained effects");
		const auto binds = f.context.binds;
		f.Step();
		Require(f.context.binds == binds, "Master disable repeated resource clearing");
	}

	void CheckRainMetadata()
	{
		Fixture f;
		f.Step();
		f.Rain();
		Util::interior = true;
		f.sky.mode.value = RE::Sky::Mode::kInterior;
		Require(f.wetness.IsRuntimeProcessingActive(), "Activity query missed indoor weather history");
		auto data = f.Step(3600);
		Require(data.Raining == 0 && data.Wetness == 0 && f.wetness.runtimeState.wetnessDepth > 0, "Interior rain failed to preserve the hidden timeline");
		Util::interior = false;
		f.sky.mode.value = RE::Sky::Mode::kFull;
		data = f.Step(0);
		Require(data.Wetness > 0, "Leaving an interior lost accumulated rain wetness");
		f.wetness.ResetRuntimeState();
		f.particles.density = 0;
		const auto updates = weatherUpdates;
		data = f.Step();
		Require(!f.wetness.IsRuntimeProcessingActive() && !data.settings.EnableWetterness && weatherUpdates == updates, "Zero-density rain kept dry processing active");
		f.particles.density = std::numeric_limits<float>::quiet_NaN();
		data = f.Step();
		Require(!data.settings.EnableWetterness && weatherUpdates == updates, "Invalid precipitation activated rain processing");
		f.wetness.loaded = false;
		data = f.Step();
		Require(data.settings.MaxShoreWetness == 0 && !f.wetness.IsRuntimeProcessingActive(), "Unloaded feature retained effects");
	}

	void CheckPrecipitationFadeBoundaries()
	{
		using namespace Util::PrecipitationFade;
		for (bool isAE : { false, true }) {
			for (unsigned value = 0; value <= 255; ++value) {
				const auto fade = static_cast<std::uint8_t>(value);
				const float start = Threshold(fade, false, isAE);
				const float end = Threshold(fade, true, isAE);
				Require(start >= 0 && start < 1 && end > 0 && end <= 1, "Native fade margins became degenerate");
				Require(Incoming(fade, start, isAE) == 0 && Outgoing(fade, end, isAE) == 0, "Rain crossed its authored boundary");
				Require(Incoming(fade, 1, isAE) == 1 && Outgoing(fade, 0, isAE) == 1, "Completed/current or initial/outgoing rain lost full intensity");
				float previousIncoming = 0, previousOutgoing = 1;
				for (float progress : { -std::numeric_limits<float>::max(), -1.0f, 0.0f, 0.25f, 0.5f, 0.75f, 1.0f, 2.0f, std::numeric_limits<float>::max() }) {
					const float incoming = Incoming(fade, progress, isAE);
					const float outgoing = Outgoing(fade, progress, isAE);
					Require(incoming >= previousIncoming && incoming <= 1 && outgoing <= previousOutgoing && outgoing >= 0,
						"Precipitation weights are unbounded or nonmonotonic");
					previousIncoming = incoming;
					previousOutgoing = outgoing;
				}
				for (float invalid : { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity() })
					Require(Incoming(fade, invalid, isAE) == 0 && Outgoing(fade, invalid, isAE) == 0, "Invalid progress produced rain");
			}
			Require(Incoming(255, 0.9995f, isAE) > 0 && Outgoing(0, 0.0005f, isAE) > 0,
				"Native rain endpoint margins were lost");
		}
		Require(std::bit_cast<std::uint32_t>(Threshold(5, false, false)) == 0x3CA07782U &&
					std::bit_cast<std::uint32_t>(Threshold(5, false, true)) == 0x3CA07783U,
			"AE and SE/VR fade conversion lost their native rounding");
	}

	void CheckAuthoredIncomingRain()
	{
		for (bool emitterPresent : { false, true }) {
			Fixture f;
			f.Rain();
			f.precip.currentPrecip.emitter = emitterPresent ? &f.emitter : nullptr;
			f.rainy.data.precipitationBeginFadeIn = 204;
			f.sky.currentWeatherPct = 0.75f;
			f.wetness.settings.RaindropTransitionFalloff = 1;
			f.wetness.settings.WeatherTransitionSpeed = 1;
			f.Step();
			auto data = f.Step(3600);
			Require(!f.wetness.IsRuntimeProcessingActive() && weatherUpdates == 0 && !data.settings.EnableWetterness,
				"Rain activated before the authored start");
			// Pending snowmelt keeps the full update path active even with no rain history.
			WetternessSnowMelt::active = true;
			data = f.Step(60);
			Require(data.Raining == 0 && data.Wetness == 0 && data.PuddleWetness == 0 && data.GrassWetnessPhase == 0 &&
						f.wetness.runtimeState.rainEventExposure == 0 && !data.settings.EnableRaindropFx,
				"An emitter or engine rain flag bypassed the authored start");
			WetternessSnowMelt::active = false;
			f.sky.currentWeatherPct = 0.9f;
			data = f.Step(60);
			Require(std::abs(f.wetness.runtimeState.wetnessDepth - 0.028406f) < 0.00001f &&
						std::abs(f.wetness.runtimeState.rainEventExposure - 30.1195f) < 0.001f,
				"Incoming accumulation/history used a weather weight or applied the fade twice");
			Require(data.GrassWetnessPhase == 1 && (emitterPresent ? (data.Raining > 0.501f && data.Raining < 0.503f) : data.Raining == 0),
				"Incoming rain lost emitter-independent accumulation or visual gating");
		}
	}

	void CheckAuthoredOutgoingRain(RE::TESWeather::WeatherDataFlag flag)
	{
		Fixture f;
		RE::TESWeather next;
		next.data.flags.value = flag;
		if (flag == RE::TESWeather::WeatherDataFlag::kSnow)
			next.precipitationData = &f.particles;
		f.sky.currentWeather = &next;
		Require(!f.Step().settings.EnableWetterness && weatherUpdates == 0, "Non-rain weather started rain processing");
		f.Rain();
		f.Step(3600);
		f.sky.currentWeather = &next;
		f.sky.lastWeather = &f.rainy;
		f.sky.currentWeatherPct = 0.1f;
		f.rainy.data.precipitationEndFadeOut = 51;
		f.precip.currentPrecip.emitter = nullptr;
		f.precip.lastPrecip.emitter = &f.emitter;
		f.wetness.settings.RaindropTransitionFalloff = 1;
		auto data = f.Step(60);
		Require(data.Raining > 0.501f && data.Raining < 0.503f, "Outgoing rain did not use its authored fade");
		const float depth = f.wetness.runtimeState.puddleDepth;
		const float exposure = f.wetness.runtimeState.rainEventExposure;
		f.sky.currentWeatherPct = 0.5f;
		f.Step();
		data = f.Step(60);
		Require(data.Raining == 0 && !data.settings.EnableRaindropFx && !f.wetness.runtimeState.wasRainingLastFrame &&
					f.wetness.runtimeState.rainEventExposure < exposure && f.wetness.runtimeState.postRainElapsedSeconds > 0,
			"Stale outgoing geometry or engine rain delayed the start of drying");
		Require(data.Wetness > 0 && data.PuddleWetness > 0 && f.wetness.runtimeState.puddleDepth <= depth &&
					data.GrassWetnessPhase > 0 && data.GrassWetnessPhase < 1,
			"Stopping outgoing rain erased persistent wetness or grass drying");
		for (float invalid : { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity() }) {
			f.sky.currentWeatherPct = invalid;
			data = f.Step();
			Require(data.Raining == 0 && std::isfinite(data.Wetness) && std::isfinite(data.PuddleWetness) && std::isfinite(data.GrassWetnessPhase),
				"Invalid transition progress poisoned retained wetness");
		}
	}

	void CheckRainToRainTransition()
	{
		Fixture f;
		f.Rain();
		RE::BGSShaderParticleGeometryData lastParticles;
		lastParticles.density = 1.5f;
		auto lastRain = f.rainy;
		lastRain.precipitationData = &lastParticles;
		f.sky.lastWeather = &lastRain;
		f.sky.currentWeatherPct = 0.5f;
		f.precip.lastPrecip.emitter = &f.emitter;
		f.wetness.settings.RaindropTransitionFalloff = 1;
		f.wetness.settings.WeatherTransitionSpeed = 1;
		f.Step();
		auto data = f.Step(60);
		Require(data.Raining == 0.75f && std::abs(data.Wetness - 0.05f) < 0.00001f &&
					std::abs(data.PuddleWetness - 0.025f) < 0.00001f && f.wetness.runtimeState.rainEventExposure == 45,
			"Rain-to-rain handoff double-weighted or dropped a precipitation contribution");
		f.rainy.data.precipitationBeginFadeIn = 204;
		lastRain.data.precipitationEndFadeOut = 51;
		data = f.Step(60);
		Require(data.Raining == 0 && !f.wetness.runtimeState.wasRainingLastFrame,
			"Rain flags bridged an authored gap between precipitation systems");
		f.wetness.ResetRuntimeState();
		f.sky.currentWeatherPct = 0.1f;
		f.precip.lastPrecip.emitter = nullptr;
		f.Step();
		data = f.Step(60);
		Require(data.Raining == 0 && data.Wetness > 0 && std::abs(f.wetness.runtimeState.rainEventExposure - 15.0598f) < 0.001f,
			"An inactive incoming emitter suppressed outgoing metadata history");
		f.sky.currentWeather = f.sky.lastWeather = nullptr;
		data = f.Step();
		Require(data.Raining == 0 && std::isfinite(data.Wetness) && std::isfinite(data.PuddleWetness),
			"Missing weather invalidated retained wetness");
	}

	void CheckRainSimulationIsolation()
	{
		bool historyIndependent = true;
		for (unsigned emitters = 0; emitters < 4; ++emitters) {
			Fixture f;
			f.Rain();
			auto lastRain = f.rainy;
			f.sky.lastWeather = &lastRain;
			f.sky.currentWeatherPct = 0.5f;
			f.precip.currentPrecip.emitter = (emitters & 1) ? &f.emitter : nullptr;
			f.precip.lastPrecip.emitter = (emitters & 2) ? &f.emitter : nullptr;
			f.Step();
			f.Step(60);
			historyIndependent &= std::abs(f.wetness.runtimeState.rainEventExposure - 60.0f) < 0.0001f;
		}

		bool weakRainConsistent = true;
		for (bool interior : { false, true }) {
			for (bool engineFlag : { false, true }) {
				Fixture f;
				f.Rain();
				f.particles.density = 0.015f;
				f.precip.currentPrecip.emitter = nullptr;
				f.sky.raining = engineFlag;
				Util::interior = interior;
				f.sky.mode.value = interior ? RE::Sky::Mode::kInterior : RE::Sky::Mode::kFull;
				f.Step();
				f.Step(60);
				weakRainConsistent &= f.wetness.runtimeState.wasRainingLastFrame &&
				                      f.wetness.runtimeState.wetnessDepth > 0 &&
				                      std::abs(f.wetness.runtimeState.rainEventExposure - 0.3f) < 0.0001f;
			}
		}

		Fixture f;
		f.Rain();
		auto lastRain = f.rainy;
		RE::BSParticleShaderRainEmitter lastEmitter;
		f.emitter.occlusionProjection.data[0] = 111;
		lastEmitter.occlusionProjection.data[0] = 222;
		f.rainy.data.precipitationBeginFadeIn = 204;
		f.sky.lastWeather = &lastRain;
		f.sky.currentWeatherPct = 0.5f;
		f.precip.lastPrecip.emitter = &lastEmitter;
		f.Step();
		auto data = f.Step(60);
		const bool activeProjectionSelected = data.OcclusionViewProj.data[0] == 222;
		f.sky.currentWeather = &f.clear;
		f.sky.currentWeatherPct = 1;
		for (unsigned frame = 0; frame < 8; ++frame)
			data = f.Step();
		const bool staleProjectionExpired = (data.PackedRainReflectionControl & (1u << 30)) == 0;

		if (!historyIndependent)
			std::cerr << "Rain history changed with partial emitter availability\n";
		if (!weakRainConsistent)
			std::cerr << "Weak rain simulation depended on interior/engine state\n";
		if (!activeProjectionSelected || !staleProjectionExpired)
			std::cerr << "Inactive precipitation selected or refreshed the occlusion projection\n";
		Require(historyIndependent && weakRainConsistent && activeProjectionSelected && staleProjectionExpired,
			"Rain simulation isolation failed");
	}

	void CheckPuddleSlopeToggle()
	{
		Fixture f;
		Require(f.wetness.restrictPuddleSlopes, "Puddle slope restriction must default on");
		f.wetness.restrictPuddleSlopes = false;
		f.Rain();
		f.Step();
		const auto original = f.Step(8 * 3600);
		f.wetness.restrictPuddleSlopes = true;
		const auto restricted = f.Step(0);
		constexpr uint32_t slopeBit = 1u << 31;
		Require((original.PackedRainReflectionControl & slopeBit) == 0 &&
					restricted.PackedRainReflectionControl == (original.PackedRainReflectionControl | slopeBit),
			"Slope toggle corrupted packed reflection or occlusion controls");
		Require(original.Wetness == restricted.Wetness && original.PuddleWetness == restricted.PuddleWetness &&
					original.Raining == restricted.Raining,
			"Slope toggle changed accumulated rain or wetness");
		f.wetness.restrictPuddleSlopes = false;
		Require(f.Step(0).PackedRainReflectionControl == original.PackedRainReflectionControl,
			"Disabling slope restriction did not restore the original shader controls");
	}

	void CheckRainFilmControls()
	{
		Fixture f;
		Require(f.wetness.preserveWetnessHighlights && f.wetness.GetRainFilmPercent() == 70.0f,
			"Rain-film defaults changed the saved ground-film mapping");
		f.wetness.preserveWetnessHighlights = false;
		f.Rain();
		f.Step();
		const auto original = f.Step(8 * 3600);
		f.wetness.preserveWetnessHighlights = true;
		const auto corrected = f.Step(0);
		Require(corrected.PackedPostRainControl == (original.PackedPostRainControl | (1u << 30)) &&
					corrected.PackedRainReflectionControl == original.PackedRainReflectionControl,
			"Rain-film toggle corrupted another packed control");
		for (float percent : { 0.0f, 25.0f, 70.0f, 100.0f }) {
			f.wetness.SetRainFilmPercent(percent);
			const auto changed = f.Step(0);
			Require(f.wetness.GetRainFilmPercent() == percent && changed.RainContactWetnessScale == percent * 0.025f,
				"Rain-film percentage did not update the cached shader settings");
			Require(changed.Wetness == original.Wetness && changed.PuddleWetness == original.PuddleWetness && changed.Raining == original.Raining,
				"Rain-film controls reset accumulated weather");
		}
		f.wetness.SetRainFilmPercent(-1.0f);
		Require(f.wetness.GetRainFilmPercent() == 0.0f, "Negative film percentage was accepted");
		f.wetness.SetRainFilmPercent(101.0f);
		Require(f.wetness.GetRainFilmPercent() == 100.0f, "Excessive film percentage was accepted");
		f.wetness.SetRainFilmPercent(std::numeric_limits<float>::quiet_NaN());
		f.wetness.SetRainFilmPercent(std::numeric_limits<float>::infinity());
		Require(f.wetness.GetRainFilmPercent() == 100.0f, "Nonfinite film input changed the previous setting");
		f.wetness.preserveWetnessHighlights = false;
		Require(f.Step(0).PackedPostRainControl == original.PackedPostRainControl, "Rain-film toggle failed to restore legacy controls");
	}

	void CheckSnowMeltLifecycle()
	{
		Fixture f;
		f.Step();
		WetternessSnowMelt::active = true;
		auto data = f.Step(3600);
		Require(data.settings.EnableWetterness && f.wetness.IsRuntimeProcessingActive(), "Local snowmelt did not keep Wetterness shading available");
		Require(data.Raining == 0 && data.Wetness == 0 && data.PuddleWetness == 0 && data.GrassWetnessPhase == 0 &&
					!data.settings.EnableRaindropFx,
			"Local snowmelt created global rain or grass wetness");
		WetternessSnowMelt::active = false;
		data = f.Step(24 * 3600);
		Require(!data.settings.EnableWetterness && !f.wetness.IsRuntimeProcessingActive(), "Expired snowmelt did not restore dry inactivity");
	}

	void CheckNativeRipplePolicy()
	{
		Wetterness wetness;
		wetness.InvalidateSanitizedSettingsCache();
		Require(WaterRainRipples::featureEnabled && !WaterRainRipples::vanillaEnabled, "Wetterness defaults must suppress the native overlay");
		wetness.SetVanillaRipplesEnabled(true);
		Require(WaterRainRipples::featureEnabled && WaterRainRipples::vanillaEnabled, "Native ripple toggle was not published");
		wetness.settings.EnableWetterness = 0;
		wetness.InvalidateSanitizedSettingsCache();
		Require(!WaterRainRipples::featureEnabled, "Master disable did not restore native weather control");
		wetness.loaded = false;
		wetness.settings.EnableWetterness = 1;
		wetness.SetVanillaRipplesEnabled(false);
		Require(!WaterRainRipples::featureEnabled && WaterRainRipples::vanillaEnabled, "Unloaded Wetterness changed the native ripple policy");
		wetness.loaded = true;
		wetness.InvalidateSanitizedSettingsCache();
		wetness.ResetRuntimeState();
		wetness.loaded = false;
		Require(!wetness.GetCommonBufferData().settings.EnableWetterness && !WaterRainRipples::featureEnabled,
			"Unloading before the first upload left native ripples suppressed");
	}

	void CheckPresetRoundTrips()
	{
		Wetterness wetness;
		for (const auto& preset : WETTERNESS_UI_PRESETS) {
			wetness.settings.EnableWetterness = false;
			wetness.puddleMaskMode = Wetterness::PuddleMaskMode::LegacyProcedural;
			wetness.restrictPuddleSlopes = false;
			wetness.preserveWetnessHighlights = false;
			ApplyWetternessUiPreset(wetness, preset);
			Require(!wetness.settings.EnableWetterness, "Preset enabled a disabled feature");
			Require(wetness.restrictPuddleSlopes && wetness.preserveWetnessHighlights, "Preset omitted the wetness defaults");
			Require(MatchesWetternessUiPresetState(wetness, BuildWetternessUiPresetState(preset)), "Applied preset does not match itself");
			wetness.puddleMaskMode = Wetterness::PuddleMaskMode::Simple;
			Require(!MatchesWetternessUiPresetState(wetness, BuildWetternessUiPresetState(preset)), "Changed puddle mask still matches preset");
			ApplyWetternessUiPreset(wetness, preset);
			wetness.restrictPuddleSlopes = false;
			Require(!MatchesWetternessUiPresetState(wetness, BuildWetternessUiPresetState(preset)), "Changed slope restriction still matches preset");
			ApplyWetternessUiPreset(wetness, preset);
			wetness.preserveWetnessHighlights = false;
			Require(!MatchesWetternessUiPresetState(wetness, BuildWetternessUiPresetState(preset)), "Changed wetness preservation still matches preset");
		}
		const auto climate = BuildClimatePresetState({ 1, 1.7f, 1.7f, .8f, 2.5f, .25f });
		ApplyWetternessUiPresetState(wetness, climate);
		Require(MatchesWetternessUiPresetState(wetness, climate), "Applied climate does not match itself");
		wetness.rainGrassDarkening += .1f;
		Require(!MatchesWetternessUiPresetState(wetness, climate), "Climate ignored modified grass darkening");
		ApplyWetternessUiPresetState(wetness, climate);
		wetness.settings.EnableRipples = false;
		Require(!MatchesWetternessUiPresetState(wetness, climate), "Climate ignored modified ripple settings");
	}
}

int main()
{
	try {
		Wetterness quality;
		quality.settings.EnableWetterness = 0;
		quality.puddleDryingHours = 99;
		Require(quality.ApplyPerformancePreset("Performance") && quality.puddleDryingHours == 99 && !quality.settings.EnableWetterness,
			"hardware quality presets must retain authored appearance and the master switch");
		Require(quality.ApplyPerformancePreset("Hoshipa") && quality.GetPerformancePresetName() == "Hoshipa" && !quality.settings.EnableWetterness,
			"Hoshipa must retain its complete authored appearance without enabling the feature");
		quality.puddleDryingHours = 99;
		Require(quality.GetPerformancePresetName() == "Hoshipa", "appearance edits must not clear the performance preset");
		quality.settings.RaindropGridSize += 1;
		Require(quality.GetPerformancePresetName().empty(), "performance edits must clear the performance preset");
		CheckIdleAndRestart();
		CheckGrassAndClock();
		CheckTransitionsAndOverrides();
		CheckRainMetadata();
		CheckPrecipitationFadeBoundaries();
		for (bool isAE : { false, true }) {
			REL::Module::isAE = isAE;
			CheckAuthoredIncomingRain();
			using Flag = RE::TESWeather::WeatherDataFlag;
			for (auto flag : { Flag::kPleasant, Flag::kCloudy, Flag::kSnow })
				CheckAuthoredOutgoingRain(flag);
			CheckRainToRainTransition();
			CheckRainSimulationIsolation();
		}
		REL::Module::isAE = false;
		CheckPuddleSlopeToggle();
		CheckRainFilmControls();
		CheckSnowMeltLifecycle();
		CheckNativeRipplePolicy();
		CheckMasterTransitions();
		CheckPrepassTransitions();
		CheckReflectionModes();
		CheckPresetRoundTrips();
		std::cout << "Wetterness runtime lifecycle passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
