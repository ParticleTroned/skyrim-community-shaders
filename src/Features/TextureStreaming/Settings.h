#pragma once

#include "Categories.h"
#include "PathExclusions.h"
#include "Policy.h"
#include <algorithm>
#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

namespace StreamingTextures
{
	inline constexpr bool DefaultEnabled = false;
	/** Persistent residency controls shared by the menu, saved configuration and automation. */
	struct Options
	{
		std::uint32_t reserveMiB = Util::TextureMemoryPolicy::DefaultReserveMiB;
		bool rememberedSizes = true;
		std::uint32_t maximumSize = 0;
		std::uint32_t ramCacheMiB = TextureStreamingPolicy::RestorationCacheBytes / TextureStreamingPolicy::MiB;
		std::uint32_t maximumReducedTextures = TextureStreamingPolicy::DefaultReducedTextures;
		std::uint32_t minimumSize = TextureStreamingPolicy::MinimumEdge;
		bool retryOnHeadroom = true;
		bool urgentRestores = true;
		bool adaptiveRestoreHold = true;
		std::uint32_t characterMinimumSize = 0, clothingMinimumSize = 0;
		PathExclusions excludedPaths;
		bool operator==(const Options&) const = default;
	};
	inline void ValidateOptions(const Options& value)
	{
		if (value.reserveMiB < Util::TextureMemoryPolicy::ReserveStepMiB || value.reserveMiB > Util::TextureMemoryPolicy::MaximumReserveMiB ||
			value.reserveMiB % Util::TextureMemoryPolicy::ReserveStepMiB)
			throw std::invalid_argument("reserveMiB must be 256 through 8192 in steps of 256");
		if (std::find(TextureStreamingPolicy::MaximumSizeChoices.begin(), TextureStreamingPolicy::MaximumSizeChoices.end(), value.maximumSize) == TextureStreamingPolicy::MaximumSizeChoices.end())
			throw std::invalid_argument("maximumSize must be 0 (unlimited), 256, 512, 1024, 2048, 4096 or 8192");
		if (value.ramCacheMiB > TextureStreamingPolicy::MaximumRestorationCacheMiB)
			throw std::invalid_argument("ramCacheMiB must be 0 through 16384");
		if (value.maximumReducedTextures > TextureStreamingPolicy::MaximumReducedTextures)
			throw std::invalid_argument("maximumReducedTextures must be 0 (automatic) through 16384");
		if (std::find(TextureStreamingPolicy::MinimumSizeChoices.begin(), TextureStreamingPolicy::MinimumSizeChoices.end(), value.minimumSize) == TextureStreamingPolicy::MinimumSizeChoices.end())
			throw std::invalid_argument("minimumSize must be 256, 512, 1024, 2048 or 4096");
		for (auto minimum : { value.characterMinimumSize, value.clothingMinimumSize })
			if (minimum && std::find(TextureStreamingPolicy::MinimumSizeChoices.begin(), TextureStreamingPolicy::MinimumSizeChoices.end(), minimum) == TextureStreamingPolicy::MinimumSizeChoices.end())
				throw std::invalid_argument("Actor minimum sizes must be 0 (use global), 256, 512, 1024, 2048 or 4096");
	}
	inline Options ParseOptions(const nlohmann::json& value)
	{
		if (!value.is_object() || value.size() != 3u + value.contains("ramCacheMiB") + value.contains("maximumReducedTextures") + value.contains("minimumSize") + value.contains("retryOnHeadroom") + value.contains("urgentRestores") + value.contains("adaptiveRestoreHold") + value.contains("characterMinimumSize") + value.contains("clothingMinimumSize") + value.contains("excludedPaths") ||
			!value.contains("reserveMiB") || !value.contains("maximumSize") ||
			!value.contains("rememberedSizes") || !value.at("reserveMiB").is_number_integer() || !value.at("maximumSize").is_number_integer() ||
			!value.at("rememberedSizes").is_boolean() || value.at("reserveMiB") < 0 || value.at("reserveMiB") > UINT32_MAX ||
			value.at("maximumSize") < 0 || value.at("maximumSize") > UINT32_MAX)
			throw std::invalid_argument("Options requires reserveMiB, rememberedSizes and maximumSize");
		Options result{ value.at("reserveMiB").get<std::uint32_t>(), value.at("rememberedSizes").get<bool>(), value.at("maximumSize").get<std::uint32_t>() };
		for (const auto& [name, target] : { std::pair{ "ramCacheMiB", &result.ramCacheMiB },
				 std::pair{ "maximumReducedTextures", &result.maximumReducedTextures }, std::pair{ "minimumSize", &result.minimumSize }, std::pair{ "characterMinimumSize", &result.characterMinimumSize }, std::pair{ "clothingMinimumSize", &result.clothingMinimumSize } }) {
			if (!value.contains(name))
				continue;
			const auto& number = value.at(name);
			if (!number.is_number_integer() || number < 0 || number > UINT32_MAX)
				throw std::invalid_argument(std::string(name) + " must be a bounded nonnegative integer");
			*target = number.get<std::uint32_t>();
		}
		for (const auto& [name, target] : { std::pair{ "retryOnHeadroom", &result.retryOnHeadroom },
				 std::pair{ "urgentRestores", &result.urgentRestores }, std::pair{ "adaptiveRestoreHold", &result.adaptiveRestoreHold } }) {
			if (!value.contains(name))
				continue;
			if (!value.at(name).is_boolean())
				throw std::invalid_argument(std::string(name) + " must be a boolean");
			*target = value.at(name).get<bool>();
		}
		if (value.contains("excludedPaths")) {
			const auto& entries = value.at("excludedPaths");
			if (!entries.is_array() || entries.size() > PathExclusions::MaximumPatterns)
				throw std::invalid_argument("excludedPaths must be an array of at most 64 path fragments");
			std::vector<std::string> paths;
			std::size_t bytes = 0;
			for (const auto& entry : entries) {
				if (!entry.is_string() || entry.get_ref<const std::string&>().size() > PathExclusions::MaximumPatternLength)
					throw std::invalid_argument("Each excluded path must be a string of at most 260 characters");
				bytes += entry.get_ref<const std::string&>().size() + 1;
				if (bytes > PathExclusions::MaximumTextLength)
					throw std::invalid_argument("excludedPaths exceeds 8192 characters");
				paths.push_back(entry.get<std::string>());
			}
			result.excludedPaths = PathExclusions(std::move(paths));
		}
		ValidateOptions(result);
		return result;
	}
	inline nlohmann::json SerializeOptions(const Options& value)
	{
		return { { "reserveMiB", value.reserveMiB }, { "rememberedSizes", value.rememberedSizes }, { "maximumSize", value.maximumSize },
			{ "ramCacheMiB", value.ramCacheMiB }, { "maximumReducedTextures", value.maximumReducedTextures }, { "minimumSize", value.minimumSize },
			{ "retryOnHeadroom", value.retryOnHeadroom }, { "urgentRestores", value.urgentRestores }, { "adaptiveRestoreHold", value.adaptiveRestoreHold }, { "characterMinimumSize", value.characterMinimumSize },
			{ "clothingMinimumSize", value.clothingMinimumSize }, { "excludedPaths", value.excludedPaths.Paths() } };
	}

	/** Actor overrides replace the global distance floor; shared consumers retain the strongest requirement. */
	inline std::uint32_t MinimumSizeForCategories(const Options& options, std::uint32_t categories)
	{
		std::uint32_t minimum = 0;
		if (categories & Characters)
			minimum = options.characterMinimumSize ? options.characterMinimumSize : options.minimumSize;
		if (categories & Clothing)
			minimum = std::max(minimum, options.clothingMinimumSize ? options.clothingMinimumSize : options.minimumSize);
		return minimum ? minimum : options.minimumSize;
	}

	/** Independent persistent triggers; continuous streaming still respects detail and allocation limits. */
	struct Modes
	{
		bool onPressure = true;
		bool continuous = false;
		bool operator==(const Modes&) const = default;
		[[nodiscard]] bool Enabled() const noexcept { return onPressure || continuous; }
	};
	inline Modes ParseModes(const nlohmann::json& value)
	{
		if (!value.is_object() || value.size() != 2 || !value.contains("onPressure") || !value.contains("continuous") ||
			!value.at("onPressure").is_boolean() || !value.at("continuous").is_boolean())
			throw std::invalid_argument("Modes requires onPressure and continuous booleans");
		return { value.at("onPressure").get<bool>(), value.at("continuous").get<bool>() };
	}
	inline nlohmann::json SerializeModes(const Modes& value)
	{
		return { { "onPressure", value.onPressure }, { "continuous", value.continuous } };
	}
#ifdef DEVBENCH_BRIDGE_ENABLED
	struct PressureSimulationRequest
	{
		std::uint32_t durationMilliseconds = 0, freeMiB = 0;
	};
	/** Reject malformed pressure tests before changing any session state. */
	inline PressureSimulationRequest ParsePressureSimulation(const nlohmann::json& value)
	{
		if (!value.is_object() || !value.contains("durationMilliseconds") || value.size() != 1u + value.contains("freeMiB"))
			throw std::invalid_argument("pressureSimulation requires durationMilliseconds and optional freeMiB");
		const auto integer = [&](const char* name, std::uint32_t maximum) {
			const auto& number = value.at(name);
			if (!number.is_number_integer() || (!number.is_number_unsigned() && number.get<std::int64_t>() < 0) || number.get<std::uint64_t>() > maximum)
				throw std::invalid_argument(std::string(name) + " is outside the bounded integer range");
			return number.get<std::uint32_t>();
		};
		PressureSimulationRequest result;
		result.durationMilliseconds = integer("durationMilliseconds", Util::TextureMemoryPolicy::MaximumPressureSimulationMilliseconds);
		if (bool(result.durationMilliseconds) != value.contains("freeMiB"))
			throw std::invalid_argument("Starting pressure requires freeMiB; clearing accepts only zero durationMilliseconds");
		if (result.durationMilliseconds)
			result.freeMiB = integer("freeMiB", Util::TextureMemoryPolicy::MaximumPressureSimulationHeadroomMiB);
		return result;
	}
	/** Validate the legacy continuous-streaming alias before any DevBench settings mutation. */
	inline std::optional<bool> ParseDebugForceStreaming(const nlohmann::json& args)
	{
		if (!args.contains("debugForceStreaming"))
			return std::nullopt;
		const auto& enabled = args.at("debugForceStreaming");
		if (args.value("action", std::string{}) != "texture_streaming" || !enabled.is_boolean())
			throw std::invalid_argument("debugForceStreaming requires the texture_streaming action and a boolean");
		return enabled.get<bool>();
	}
#endif
	/** Reject fractional, negative and overflowing mip limits before conversion. */
	inline std::uint32_t ParseMaximumMipDrop(const nlohmann::json& value)
	{
		if (!value.is_number_integer() || value < 1 || value > TextureStreamingPolicy::MaximumDrop)
			throw std::invalid_argument("MaximumMipDrop must be an integer between 1 and 6");
		return value.get<std::uint32_t>();
	}
	/** Saved settings may retire obsolete coverage; live requests remain strict. */
	inline Categories ParseCategories(const nlohmann::json& value, bool migrateSaved = false)
	{
		if (!value.is_object())
			throw std::invalid_argument("Texture categories must be an object");
		Categories result{ false, false, false, false, false };
		if (!migrateSaved) {
			result.heightMaps = result.materialProperties = result.glowMaps = result.reflectionMasks = false;
			result.lightingMaps = result.layerMaps = result.characterDetailMaps = result.terrainDetailMaps = false;
		}
		for (const auto& [name, enabled] : value.items()) {
			if (!enabled.is_boolean())
				throw std::invalid_argument("Texture category values must be boolean");
			if (migrateSaved && name == "materialMaps")
				continue;
			if (name == "landscapeStatics")
				result.landscapeStatics = enabled.get<bool>();
			else if (name == "alphaTestedStatics")
				result.alphaTestedStatics = enabled.get<bool>();
			else if (name == "emissiveStatics")
				result.emissiveStatics = enabled.get<bool>();
			else if (name == "terrain")
				result.terrain = enabled.get<bool>();
			else if (name == "parallax")
				result.parallax = enabled.get<bool>();
			else if (name == "characters")
				result.characters = enabled.get<bool>();
			else if (name == "clothing")
				result.clothing = enabled.get<bool>();
			else if (name == "worldObjects")
				result.worldObjects = enabled.get<bool>();
			else if (name == "heightMaps")
				result.heightMaps = enabled.get<bool>();
			else if (name == "materialProperties")
				result.materialProperties = enabled.get<bool>();
			else if (name == "glowMaps")
				result.glowMaps = enabled.get<bool>();
			else if (name == "reflectionMasks")
				result.reflectionMasks = enabled.get<bool>();
			else if (name == "lightingMaps")
				result.lightingMaps = enabled.get<bool>();
			else if (name == "layerMaps")
				result.layerMaps = enabled.get<bool>();
			else if (name == "characterDetailMaps")
				result.characterDetailMaps = enabled.get<bool>();
			else if (name == "terrainDetailMaps")
				result.terrainDetailMaps = enabled.get<bool>();
			else
				throw std::invalid_argument("Unknown texture category: " + name);
		}
		return result;
	}
	inline nlohmann::json SerializeCategories(const Categories& value)
	{
		return { { "landscapeStatics", value.landscapeStatics }, { "alphaTestedStatics", value.alphaTestedStatics },
			{ "emissiveStatics", value.emissiveStatics }, { "terrain", value.terrain }, { "parallax", value.parallax }, { "characters", value.characters }, { "clothing", value.clothing },
			{ "heightMaps", value.heightMaps }, { "materialProperties", value.materialProperties }, { "glowMaps", value.glowMaps }, { "reflectionMasks", value.reflectionMasks }, { "lightingMaps", value.lightingMaps }, { "layerMaps", value.layerMaps }, { "characterDetailMaps", value.characterDetailMaps }, { "terrainDetailMaps", value.terrainDetailMaps }, { "worldObjects", value.worldObjects } };
	}
}
