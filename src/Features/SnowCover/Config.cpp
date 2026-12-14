#include "Config.h"
#include "Utils/SettingsValidation.h"
#include "Utils/StringUtils.h"

namespace SnowConfig
{
	void Validate(const json& value, const json& schema, const std::string& path)
	{
		Util::ValidateSettingsSchema<float>(value, schema, path, [](const std::string& text, const json& rule) {
			if (rule.value("format", "") == "worldspace") {
				if (!Util::IsSinglePathComponent(text))
					throw std::invalid_argument("Invalid worldspace editor ID");
			} else {
				Util::JoinRelativePath({}, std::filesystem::path(text));
			}
		});
	}

	const json& Schemas()
	{
		static const json schemas = [] {
			json result;
			result["settings"] = { { "type", "object" }, { "additionalProperties", false }, { "properties", json::object() } };
			result["settings"]["properties"]["Enable"] = json::parse(R"({"type":"integer","minimum":0,"maximum":1})");
			result["settings"]["properties"]["EnableExpensiveFoliage"] = json::parse(R"({"type":"integer","minimum":0,"maximum":1})");
			result["settings"]["properties"]["AffectHavok"] = json::parse(R"({"type":"integer","minimum":0,"maximum":1})");
			result["settings"]["properties"]["AffectFloraTint"] = json::parse(R"({"type":"integer","minimum":0,"maximum":1})");
			result["settings"]["properties"]["EnableGlints"] = json::parse(R"({"type":"integer","minimum":0,"maximum":1})");
			result["settings"]["properties"]["EnableRooftops"] = json::parse(R"({"type":"integer","minimum":0,"maximum":1})");
			result["settings"]["properties"]["EnableFoliageTint"] = json::parse(R"({"type":"integer","minimum":0,"maximum":1})");
			result["settings"]["properties"]["EnableBoundsCulling"] = json::parse(R"({"type":"integer","minimum":0,"maximum":1})");
			result["settings"]["properties"]["SnowHeightOffset"] = json::parse(R"({"type":"number","minimum":-20000,"maximum":20000})");
			result["settings"]["properties"]["RooftopSnow"] = json::parse(R"({"type":"number","minimum":0,"maximum":20000})");
			result["settings"]["properties"]["RooftopHeight"] = json::parse(R"({"type":"number","minimum":32,"maximum":1024})");
			result["settings"]["properties"]["RooftopExposure"] = json::parse(R"({"type":"number","minimum":0,"maximum":0.95})");
			result["settings"]["properties"]["FireMeltRadiusScale"] = json::parse(R"({"type":"number","minimum":1,"maximum":16})");
			result["settings"]["properties"]["FireMeltStrength"] = json::parse(R"({"type":"number","minimum":0,"maximum":1})");
			result["settings"]["properties"]["FireMeltEnabled"] = json::parse(R"({"type":"boolean"})");
			result["settings"]["properties"]["MeltWetnessEnabled"] = json::parse(R"({"type":"boolean","default":false})");
			result["settings"]["properties"]["SurvivalEnabled"] = json::parse(R"({"type":"boolean"})");
			result["world"] = { { "type", "object" }, { "additionalProperties", false }, { "properties", json::object() } };
			result["world"]["properties"]["EnableSnowCover"] = json::parse(R"({"type":"boolean"})");
			result["world"]["properties"]["SnowfallOnly"] = json::parse(R"({"type":"boolean","default":false,"description":"Add snow only from actual snowfall, then use the existing melting controls. Disables automatic altitude, map and seasonal background coverage, including rooftop additions. Weather selection and seasonal foliage tint remain independent; summer snowfall can still accumulate. Existing terrain snow is unchanged."})");
			result["world"]["properties"]["UseLandscapeSnowColor"] = json::parse(R"({"type":"boolean","default":true,"description":"Match installed main/alternate snow textures and seasonal swaps across terrain and coatings, including legacy snow in PBR terrain. Retain configured normal/material maps and tints. Standard snow01/snow02 paths are used when canonical records are unavailable. Failed color loads retain configured color; disabling uses configured color without terrain correction."})");
			result["world"]["properties"]["AffectGrassTint"] = json::parse(R"({"type":"integer","minimum":0,"maximum":1})");
			result["world"]["properties"]["AffectTreeTint"] = json::parse(R"({"type":"integer","minimum":0,"maximum":1})");
			result["world"]["properties"]["MaxSummerMonth"] = json::parse(R"({"type":"integer","minimum":0,"maximum":11})");
			result["world"]["properties"]["MaxWinterMonth"] = json::parse(R"({"type":"integer","minimum":0,"maximum":11})");
			result["world"]["properties"]["FoliageHeightOffset"] = json::parse(R"({"type":"number","minimum":-20000,"maximum":20000})");
			result["world"]["properties"]["UVScale"] = json::parse(R"({"type":"number","minimum":0.01,"maximum":10})");
			result["world"]["properties"]["SummerHeightOffset"] = json::parse(R"({"type":"number","minimum":-20000,"maximum":20000})");
			result["world"]["properties"]["WinterHeightOffset"] = json::parse(R"({"type":"number","minimum":-20000,"maximum":20000})");
			result["world"]["properties"]["MapZscale"] = json::parse(R"({"type":"number","minimum":0.1,"maximum":1000000})");
			result["world"]["properties"]["BlendSmoothness"] = json::parse(R"({"type":"number","minimum":1,"maximum":10000})");
			result["world"]["properties"]["WeatherFadeStart"] = json::parse(R"({"type":"number","minimum":0,"maximum":200000})");
			result["world"]["properties"]["WeatherFadeEnd"] = json::parse(R"({"type":"number","minimum":1,"maximum":300000})");
			result["world"]["properties"]["ObjectFadeStart"] = json::parse(R"({"type":"number","minimum":0,"maximum":40000})");
			result["world"]["properties"]["ObjectFadeEnd"] = json::parse(R"({"type":"number","minimum":1,"maximum":40001})");
			result["world"]["properties"]["ObjectFadeAmount"] = json::parse(R"({"type":"number","minimum":0,"maximum":1,"description":"Distance fade shared by full-detail objects and their distant models. Zero preserves coverage; one removes it beyond ObjectFadeEnd. Saved region values are retained. Terrain and world-map surfaces are exempt."})");
			result["world"]["properties"]["ScreenSpaceScale"] = json::parse(R"({"type":"number","minimum":1,"maximum":3})");
			result["world"]["properties"]["LogMicrofacetDensity"] = json::parse(R"({"type":"number","minimum":0,"maximum":40})");
			result["world"]["properties"]["MicrofacetRoughness"] = json::parse(R"({"type":"number","minimum":0.001,"maximum":1})");
			result["world"]["properties"]["DensityRandomization"] = json::parse(R"({"type":"number","minimum":0.001,"maximum":5})");
			result["world"]["properties"]["SnowingSpeed"] = json::parse(R"({"type":"number","minimum":0.01,"maximum":10})");
			result["world"]["properties"]["MeltingSpeed"] = json::parse(R"({"type":"number","minimum":0.01,"maximum":10})");
			result["world"]["properties"]["PeakMainAngle"] = json::parse(R"({"type":"number","minimum":0,"maximum":1})");
			result["world"]["properties"]["PeakAltAngle"] = json::parse(R"({"type":"number","minimum":0,"maximum":1})");
			result["world"]["properties"]["MinAngle"] = json::parse(R"({"type":"number","minimum":0,"maximum":0.999})");
			result["world"]["properties"]["MaxAngle"] = json::parse(R"({"type":"number","minimum":0.001,"maximum":1})");
			result["world"]["properties"]["MainSpec"] = json::parse(R"({"type":"number","minimum":0,"maximum":1})");
			result["world"]["properties"]["AltSpec"] = json::parse(R"({"type":"number","minimum":0,"maximum":1})");
			result["world"]["properties"]["MapMin"] = json::parse(R"({"type":"array","minItems":2,"maxItems":2,"items":{"type":"number","minimum":-10000000.0,"maximum":10000000.0}})");
			result["world"]["properties"]["MapMax"] = json::parse(R"({"type":"array","minItems":2,"maxItems":2,"items":{"type":"number","minimum":-10000000.0,"maximum":10000000.0}})");
			result["world"]["properties"]["MainTint"] = json::parse(R"({"type":"array","minItems":4,"maxItems":4,"items":{"type":"number","minimum":0,"maximum":1}})");
			result["world"]["properties"]["AltTint"] = json::parse(R"({"type":"array","minItems":4,"maxItems":4,"items":{"type":"number","minimum":0,"maximum":1}})");
			result["world"]["properties"]["MapTexture"] = json::parse(R"({"type":"string","maxLength":255})");
			result["world"]["properties"]["MainTexture"] = json::parse(R"({"type":"string","maxLength":255})");
			result["world"]["properties"]["AltTexture"] = json::parse(R"({"type":"string","maxLength":255})");
			result["global"] = result["world"];
			for (const auto& [key, value] : result["world"]["properties"].items()) {
				(void)value;
				if (IsRegional(key))
					result["global"]["properties"].erase(key);
			}
			result["settings"]["properties"]["Global"] = result["global"];
			result["settings"]["properties"]["Regions"] = {
				{ "type", "array" }, { "maxItems", MaximumRegions },
				{ "items", { { "type", "object" }, { "additionalProperties", false }, { "required", { "Worldspace", "Settings" } },
							   { "properties", { { "Worldspace", { { "type", "string" }, { "minLength", 1 }, { "maxLength", 255 }, { "format", "worldspace" } } },
												   { "Settings", result["world"] } } } } }
			};
			return result;
		}();
		return schemas;
	}

	bool IsRegional(std::string_view key)
	{
		return key == "EnableSnowCover" || key == "MapTexture" || key == "MapMin" || key == "MapMax" || key == "MapZscale";
	}

	namespace
	{
		constexpr std::pair<std::string_view, std::string_view> ranges[] = {
			{ "WeatherFadeStart", "WeatherFadeEnd" }, { "ObjectFadeStart", "ObjectFadeEnd" },
			{ "MinAngle", "MaxAngle" }, { "MapMin", "MapMax" }
		};

		void ValidateRanges(const json& patch, bool complete = false)
		{
			for (const auto& [start, end] : ranges) {
				if (patch.contains(start) != patch.contains(end) || (complete && !patch.contains(start)))
					throw std::invalid_argument("Snow overrides must include both " + std::string(start) + " and " + std::string(end));
				if (!patch.contains(start))
					continue;
				if (start == "MapMin") {
					for (size_t i = 0; i < 2; ++i)
						if (std::abs(patch.at(end).at(i).get<float>() - patch.at(start).at(i).get<float>()) < 1.0f)
							throw std::invalid_argument("Snow map extent must span at least one unit per axis");
				} else if (patch.at(end).get<float>() < patch.at(start).get<float>() + (start == "MinAngle" ? 0.001f : 1.0f)) {
					throw std::invalid_argument("Snow ranges must have a positive width");
				}
			}
		}
	}

	void ValidateWorld(const json& config)
	{
		Validate(config, Schemas().at("world"), "snowWorld");
		ValidateRanges(config, true);
	}

	Overrides Overrides::Load(const json& settings)
	{
		Validate(settings, Schemas().at("settings"), "snowCover");
		Overrides result;
		result.global = settings.value("Global", json::object());
		ValidateRanges(result.global);
		if (settings.contains("Regions"))
			for (const auto& entry : settings.at("Regions")) {
				const auto name = entry.at("Worldspace").get<std::string>();
				ValidateRanges(entry.at("Settings"));
				if (!result.regions.emplace(name, entry.at("Settings")).second)
					throw std::invalid_argument("Duplicate snow region: " + name);
			}
		return result;
	}

	void Overrides::Save(json& settings) const
	{
		settings["Global"] = global;
		settings["Regions"] = json::array();
		for (const auto& [name, values] : regions)
			settings["Regions"].push_back({ { "Worldspace", name }, { "Settings", values } });
	}

	json Overrides::Resolve(const json& base, std::string_view region, bool includeRegion) const
	{
		auto result = base;
		result.update(global);
		if (const auto it = regions.find(region); includeRegion && it != regions.end())
			result.update(it->second);
		return result;
	}

	void Overrides::Edit(std::string_view region, bool globally, const json& before, const json& after)
	{
		json patch = json::object();
		for (const auto& [key, value] : after.items())
			if ((!globally || !IsRegional(key)) && before.at(key) != value)
				patch[key] = value;
		if (patch.empty())
			return;
		for (const auto& [start, end] : ranges)
			if (patch.contains(start) || patch.contains(end)) {
				patch[start] = after.at(start);
				patch[end] = after.at(end);
			}
		if (globally) {
			global.update(patch);
		} else {
			if (!Util::IsSinglePathComponent(region) || region.size() > 255)
				throw std::invalid_argument("Invalid snow region");
			const std::string name(region);
			if (!regions.contains(name) && regions.size() >= MaximumRegions)
				throw std::invalid_argument("Snow region limit reached");
			auto [entry, inserted] = regions.try_emplace(name, json::object());
			(void)inserted;
			entry->second.update(patch);
		}
	}

	void Overrides::UseGlobal(std::string_view region)
	{
		const auto it = regions.find(region);
		if (it == regions.end())
			return;
		for (auto value = it->second.begin(); value != it->second.end();)
			if (!IsRegional(value.key()))
				value = it->second.erase(value);
			else
				++value;
		if (it->second.empty())
			regions.erase(it);
	}
}
