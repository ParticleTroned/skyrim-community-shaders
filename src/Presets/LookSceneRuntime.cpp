#include "LookSceneRuntime.h"

#include "Feature.h"
#include "Globals.h"
#include "LookProfiles.h"
#include "LookScenes.h"
#include "SceneNumericRanges.h"
#include "SceneSettingsManager.h"
#include "State.h"
#include "Utils/Form.h"
#include "Utils/Game.h"
#include "Utils/LocationLayers.h"
#include "WeatherManager.h"
#include "WeatherVariableRegistry.h"
#include <bit>
#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <utility>

namespace Presets::LookSceneRuntime
{
	namespace
	{
		struct PreparedFeature
		{
			Json values;
			bool flattened = false;
			bool hadWeatherOverrides = false;
			/** Prepare fields only after the caller's runtime eligibility checks. */
			const Json& Fields()
			{
				if (!flattened) {
					values = values.flatten();
					flattened = true;
				}
				return values;
			}
		};
		using PreparedFields = std::map<std::string, PreparedFeature>;
		std::map<std::string, Json> layers;
		std::map<std::string, Json> locationOverrides;
		Json packSceneOverrides = Json::object();
		bool locationOverridesChanged = false;
		std::map<std::string, bool> periodicContexts;
		std::optional<LookSceneContext> lastContext;
		LookSceneDependencies contextDependencies;
		Json manifest = Json::object(), saved = Json::object(), transitionFrom = Json::object();
		PreparedFields previousFields;
		// Every saved field keeps its parsed address until profile restoration completes.
		std::map<std::string, Json::json_pointer, std::less<>> fieldAddresses;
		std::set<std::string> features;
		Json previousLocations = Json::object();
		uint32_t lastFrame = ~uint32_t{ 0 };
		std::vector<std::string> lastLocations;
		std::chrono::steady_clock::time_point lastTick{};
		float transitionStart = 0;
		bool locationBlendPending = false;
		Json cachedBase = Json::object(), authoredBase = Json::object();
		unsigned suspended = 0;
		std::string failure;

		const Json::json_pointer& FieldAddress(const std::string& path)
		{
			return fieldAddresses.try_emplace(path, path).first->second;
		}

		PreparedFields PrepareFields(Json resolved)
		{
			PreparedFields fields;
			for (auto& [name, values] : resolved.items()) fields.emplace(name, PreparedFeature{ std::move(values) });
			return fields;
		}

		void RemoveProtectedAppearance(const std::string& feature, Json& values, const Json& base)
		{
			if (packSceneOverrides.contains(feature))
				RemoveCovered(values, packSceneOverrides.at(feature));
			RemoveCovered(values, LookProfiles::Get().PersonalAppearance(feature, base));
		}

		void Restore()
		{
			const auto interior = Util::IsInterior() ? SceneSettingsManager::GetSingleton()->ExportLookLayer() : Json::object();
			for (const auto& [name, fields] : saved.items()) {
				auto* feature = Feature::FindFeatureByShortName(name);
				if (!feature || !feature->loaded)
					continue;
				Json settings;
				feature->SaveSettings(settings);
				for (const auto& [path, value] : fields.items()) settings[fieldAddresses.at(path)] = value;
				if (interior.contains(name) && !SceneSettingsManager::GetSingleton()->IsFeaturePaused(name)) {
					auto layer = interior.at(name);
					RemoveProtectedAppearance(name, layer, settings);
					OverlayScene(settings, layer);
				}
				feature->LoadSettings(settings);
			}
			saved = Json::object();
			previousFields.clear();
			previousLocations = Json::object();
		}

		void ResetResolution()
		{
			lastContext.reset();
			contextDependencies = {};
			cachedBase = Json::object();
			features.clear();
			for (const auto* source : { &layers, &locationOverrides })
				for (const auto& [context, values] : *source)
					for (const auto& [name, settings] : values.items()) features.insert(name);
			lastLocations.clear();
			transitionFrom = Json::object();
			locationBlendPending = false;
			lastTick = {};
			failure.clear();
			lastFrame = ~uint32_t{ 0 };
			locationOverridesChanged = false;
		}

		LookSceneContext Context()
		{
			LookSceneContext context;
			context.interior = Util::IsInterior();
			auto* sky = globals::game::sky;
			std::array<float, 6> starts{ 5, 7.5f, 10, 16, 18.5f, 21 };
			if (sky && sky->currentClimate) {
				const auto& timing = sky->currentClimate->timing;
				const auto dawn = timing.sunrise.begin / 6.f, day = timing.sunrise.end / 6.f;
				const auto sunset = timing.sunset.begin / 6.f, night = timing.sunset.end / 6.f;
				if (dawn < day && day < sunset && sunset < night)
					starts = { dawn, (dawn + day) * .5f, day, sunset, (sunset + night) * .5f, night };
			}
			auto* calendar = globals::game::calendar;
			const auto hour = calendar && calendar->gameHour ? calendar->gameHour->value : sky ? sky->currentGameHour :
			                                                                                     12.f;
			context.periods = ScenePeriodWeights(starts, hour, manifest.value("periodTransitionHours", 1.f), manifest.value("transitionEase", 1.f));
			const auto weather = WeatherManager::GetSingleton()->GetCurrentWeathers();
			context.weather = weather.currentWeather ? SceneFormKey(Util::GetFormFileKey(weather.currentWeather)) : "";
			context.previousWeather = weather.lastWeather ? SceneFormKey(Util::GetFormFileKey(weather.lastWeather)) : context.weather;
			const auto linear = std::clamp(weather.lerpFactor, 0.f, 1.f);
			const auto smooth = linear * linear * linear * (linear * (linear * 6 - 15) + 10);
			context.weatherWeight = std::lerp(linear, smooth, manifest.value("transitionEase", 1.f));
			if (auto* player = RE::PlayerCharacter::GetSingleton()) {
				auto* cell = player->GetParentCell();
				context.cell = cell ? SceneFormKey(Util::GetFormFileKey(cell)) : "";
				context.worldspace = player->GetWorldspace() ? SceneFormKey(Util::GetFormFileKey(player->GetWorldspace())) : "";
				Util::VisitLocationLayers(player->GetWorldspace(), player->GetCurrentLocation(), cell,
					[&](const auto* form) { context.locations.push_back(SceneFormKey(Util::GetFormFileKey(form))); });
			}
			return context;
		}

		// Ownership restores authored types and floating representations exactly.
		bool SameSavedValue(const Json& first, const Json& second)
		{
			if (first.type() != second.type() || first.size() != second.size())
				return false;
			if (first.is_number_float())
				return std::bit_cast<std::uint64_t>(first.get<double>()) == std::bit_cast<std::uint64_t>(second.get<double>());
			if (first.is_structured()) {
				auto right = second.begin();
				for (auto left = first.begin(); left != first.end(); ++left, ++right)
					if ((first.is_object() && left.key() != right.key()) || !SameSavedValue(*left, *right))
						return false;
				return true;
			}
			return first == second;
		}

		void Apply(const Json& base, PreparedFields& fields, bool weatherOnly = false)
		{
			if (weatherOnly && std::ranges::none_of(features, [&](const auto& name) {
					if (WeatherManager::GetSingleton()->HasActiveVariablesForFeature(name))
						return true;
					const auto found = fields.find(name);
					return found != fields.end() && found->second.hadWeatherOverrides;
				}))
				return;
			std::optional<Json> beforeSaved;
			std::map<std::string, Json> snapshots;
			try {
				for (const auto& name : features) {
					const auto found = fields.find(name);
					const bool weatherActive = WeatherManager::GetSingleton()->HasActiveVariablesForFeature(name);
					if (weatherOnly && !weatherActive && (found == fields.end() || !found->second.hadWeatherOverrides))
						continue;
					auto* feature = Feature::FindFeatureByShortName(name);
					if (!feature || !feature->loaded || !base.contains(name))
						continue;
					const auto owned = saved.find(name);
					const bool applyFields = found != fields.end() && !SceneSettingsManager::GetSingleton()->IsFeaturePaused(name);
					Json current;
					// Serializers may normalize live settings even when no scene fields are owned.
					feature->SaveSettings(current);
					const auto& featureBase = base.at(name);
					Json candidate;
					bool candidatePrepared = false;
					const auto restoreCandidate = [&] {
						candidate = current;
						if (owned != saved.end())
							for (const auto& [path, value] : owned->items()) {
								const auto& address = fieldAddresses.at(path);
								candidate[address] = featureBase.contains(address) ? featureBase[address] : value;
							}
						candidatePrepared = true;
					};
					std::map<std::string, const Json*, std::less<>> patch;
					if (owned != saved.end())
						for (const auto& [path, value] : owned->items()) {
							const auto& address = fieldAddresses.at(path);
							patch[path] = featureBase.contains(address) ? &featureBase[address] : &value;
							if (!current.contains(address)) {
								// Structural restoration failures must precede preparation of new fields.
								restoreCandidate();
								break;
							}
						}
					Json nextSaved = Json::object();
					if (applyFields) {
						for (const auto& [path, value] : found->second.Fields().items()) {
							if (path.empty() || value.is_null())
								continue;
							const auto& address = FieldAddress(path);
							if (!featureBase.contains(address))
								continue;
							nextSaved[path] = authoredBase[name][address];
							if (candidatePrepared)
								candidate[address] = value;
							else
								patch[path] = &value;
						}
					}
					if (!candidatePrepared)
						for (const auto& [path, value] : patch) {
							const auto prefix = path + '/';
							const auto descendant = patch.lower_bound(prefix);
							if (!current.contains(fieldAddresses.at(path)) || (descendant != patch.end() && descendant->first.starts_with(prefix))) {
								// Overlaps and missing ancestors can make assignment order affect shape.
								restoreCandidate();
								if (applyFields)
									for (const auto& [field, overlay] : found->second.Fields().items())
										if (!field.empty() && !overlay.is_null() && featureBase.contains(FieldAddress(field)))
											candidate[FieldAddress(field)] = overlay;
								break;
							}
						}
					bool changed = false;
					if (candidatePrepared) {
						changed = candidate != current;
					} else {
						for (const auto& [path, value] : patch)
							if (!(current[fieldAddresses.at(path)] == *value)) {
								changed = true;
								break;
							}
						// Enclosing JSON containers compare unequal when an untouched leaf is NaN.
						if (!changed)
							changed = current != current;
						if (changed) {
							candidate = current;
							for (const auto& [path, value] : patch)
								candidate[fieldAddresses.at(path)] = *value;
						}
					}
					if (changed) {
						snapshots.emplace(name, std::move(current));
						feature->LoadSettings(candidate);
					}
					const bool ownershipChanged = nextSaved.empty() ? owned != saved.end() : owned == saved.end() || !SameSavedValue(*owned, nextSaved);
					if (ownershipChanged) {
						if (!beforeSaved)
							beforeSaved.emplace(saved);
						if (nextSaved.empty())
							saved.erase(name);
						else
							saved[name] = std::move(nextSaved);
					}
					// Native weather release restores its baseline before dropping ownership.
					if (found != fields.end())
						found->second.hadWeatherOverrides = applyFields && weatherActive;
				}
			} catch (const std::exception& failure) {
				std::string message = failure.what();
				for (auto& [name, settings] : snapshots) {
					try {
						Feature::FindFeatureByShortName(name)->LoadSettings(settings);
					} catch (const std::exception& rollback) {
						message += std::string("; rollback failed: ") + rollback.what();
					}
				}
				if (beforeSaved)
					saved = std::move(*beforeSaved);
				throw std::runtime_error(message);
			}
		}
	}

	void Suspend()
	{
		if (!suspended)
			Restore();
		++suspended;
	}
	void Resume()
	{
		if (suspended)
			--suspended;
		lastTick = {};
		lastFrame = ~uint32_t{ 0 };
		lastContext.reset();
		cachedBase = Json::object();
	}
	void UpdateBaseSettings(const std::string& feature, const Json& edits)
	{
		if (auto owned = saved.find(feature); owned != saved.end()) {
			Json base = Json::object();
			OverlayBase(feature, base);
			Overlay(base, edits);
			for (auto entry = owned->begin(); entry != owned->end();) {
				const auto& address = fieldAddresses.at(entry.key());
				if (base.contains(address)) {
					entry.value() = base.at(address);
					++entry;
				} else
					entry = owned->erase(entry);
			}
		}
		lastContext.reset();
		lastTick = {};
		lastFrame = ~uint32_t{ 0 };
	}
	void Use(const LookPack* pack)
	{
		std::map<std::string, Json> preparedLayers;
		std::map<std::string, bool> preparedContexts;
		auto preparedOverrides = pack ? pack->sceneOverrides : Json::object();
		auto preparedManifest = pack ? pack->manifest : Json::object();
		const auto contextKey = [](const std::string& key) {
			if (!key.starts_with("Weather/") && !key.starts_with("Locations/"))
				return key;
			const auto first = key.find('/') + 1;
			const auto last = key.find('/', first);
			return key.substr(0, first) + SceneFormKey(std::string_view(key).substr(first, last - first)) +
			       (last == key.npos ? std::string{} : key.substr(last));
		};
		if (pack)
			for (const auto& [key, values] : pack->scenes)
				if (!preparedLayers.emplace(contextKey(key), values).second)
					throw std::runtime_error("Duplicate scene context: " + key);
		bool adjusted = false;
		for (auto& [key, values] : preparedLayers) adjusted |= SceneNumericRanges::NormalizeLayer(values);
		if (pack)
			for (const auto& [key, enabled] : pack->periodicContexts) preparedContexts.emplace(contextKey(key), enabled);
		Restore();
		fieldAddresses.clear();
		layers = std::move(preparedLayers);
		packSceneOverrides = std::move(preparedOverrides);
		manifest = std::move(preparedManifest);
		periodicContexts = std::move(preparedContexts);
		ResetResolution();
		if (adjusted)
			logger::warn("Scene preset values were limited to supported control ranges; authored files are unchanged");
	}
	void SetLocationOverrides(std::map<std::string, Json> overrides)
	{
		for (auto& [key, values] : overrides) SceneNumericRanges::NormalizeLayer(values);
		if (locationOverrides != overrides) {
			locationOverrides = std::move(overrides);
			locationOverridesChanged = true;
		}
	}
	void OverlayBase(const std::string& feature, Json& settings)
	{
		if (const auto found = saved.find(feature); found != saved.end())
			for (const auto& [path, value] : found->items()) settings[fieldAddresses.at(path)] = value;
	}
	bool Controls(const std::string& feature, const std::string& root)
	{
		const auto found = saved.find(feature);
		if (found == saved.end())
			return false;
		if (SceneSettingsManager::GetSingleton()->IsFeaturePaused(feature))
			return false;
		if (root.empty())
			return !found->empty();
		const auto prefix = "/" + root;
		return std::ranges::any_of(found->items(), [&](const auto& field) { return field.key() == prefix || field.key().starts_with(prefix + "/"); });
	}
	const std::string& Error() { return failure; }
	void Update()
	{
		if (suspended || (!locationOverridesChanged && layers.empty() && locationOverrides.empty()) || globals::state->isMapMenuOpen)
			return;
		try {
			if (locationOverridesChanged) {
				locationOverridesChanged = false;
				Restore();
				ResetResolution();
			}
			if ((layers.empty() && locationOverrides.empty()) || !failure.empty() || lastFrame == globals::state->frameCount)
				return;
			lastFrame = globals::state->frameCount;
			const auto now = std::chrono::steady_clock::now();
			const bool resolveDue = now - lastTick >= std::chrono::milliseconds(33);
			if (!RE::PlayerCharacter::GetSingleton() || globals::state->isLoadingMenuOpen || globals::state->isMainMenuOpen) {
				Restore();
				lastContext.reset();
				return;
			}
			if (!resolveDue && !previousFields.empty()) {
				Apply(cachedBase, previousFields, true);
				return;
			}
			lastTick = now;
			const auto context = Context();
			const auto duration = manifest.value("locationTransitionSeconds", 5.f);
			const auto sinceTransition = globals::state->timer - transitionStart;
			if (lastContext && contextDependencies.Matches(*lastContext, context) && !locationBlendPending && (sinceTransition < 0 || sinceTransition >= duration)) {
				Apply(cachedBase, previousFields, true);
				lastContext = context;
				return;
			}
			// Layer roots stay the same while only period or weather blend weights advance.
			const bool sameRoots = lastContext && LookSceneDependencies{}.Matches(*lastContext, context) &&
			                       (context.interior || (lastContext->previousWeather == context.previousWeather && lastContext->weather == context.weather));
			const auto dependencies = sameRoots ? contextDependencies : GetLookSceneDependencies(layers, context, periodicContexts);
			Json base = Json::object();
			for (const auto& name : features) {
				auto* feature = Feature::FindFeatureByShortName(name);
				if (feature && feature->loaded)
					feature->SaveBaseSettings(base[name]);
			}
			authoredBase = base;
			if (context.interior) {
				auto interior = SceneSettingsManager::GetSingleton()->ExportLookLayer();
				for (auto& [name, values] : interior.items())
					if (base.contains(name))
						RemoveProtectedAppearance(name, values, base.at(name));
				OverlayScene(base, interior);
			}
			auto globalContext = context;
			globalContext.locations.clear();
			auto resolved = ResolveLookScenes(layers, globalContext, base, periodicContexts);
			auto locationBase = base;
			OverlayScene(locationBase, resolved);
			auto locations = ResolveLookLocations(layers, context, locationBase, periodicContexts, locationOverrides);
			cachedBase = base;
			if (lastLocations != context.locations) {
				transitionFrom = previousLocations;
				transitionStart = lastContext && !lastContext->interior && !context.interior && lastContext->worldspace == context.worldspace && lastContext->cell != context.cell ? globals::state->timer : -1000.f;
				lastLocations = context.locations;
			}
			const auto elapsed = globals::state->timer - transitionStart;
			const bool blending = duration > 0 && elapsed >= 0 && elapsed < duration;
			if (blending) {
				const auto progress = std::clamp(elapsed / duration, 0.f, 1.f);
				const auto smooth = progress * progress * progress * (progress * (progress * 6 - 15) + 10);
				locations = BlendSceneLayers(locationBase, transitionFrom, locations, std::lerp(progress, smooth, manifest.value("transitionEase", 1.f)));
			}
			OverlayScene(resolved, locations);
			for (auto& [name, values] : resolved.items()) {
				if (authoredBase.contains(name))
					RemoveProtectedAppearance(name, values, authoredBase.at(name));
			}
			auto fields = PrepareFields(std::move(resolved));
			Apply(base, fields);
			previousLocations = std::move(locations);
			// Weather reapplication consumes prepared fields until the next context resolution.
			previousFields = std::move(fields);
			lastContext = context;
			contextDependencies = dependencies;
			// A previously blended result needs one final resolution after its duration expires.
			locationBlendPending = blending;
		} catch (const std::exception& error) {
			failure = error.what();
			try {
				Restore();
			} catch (const std::exception& rollback) {
				failure += std::string("; restore failed: ") + rollback.what();
			}
			logger::error("Visuals scene profile stopped: {}", failure);
		}
	}
}
