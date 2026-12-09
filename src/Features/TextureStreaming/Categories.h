#pragma once

#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string_view>

namespace StreamingTextures
{
	enum Category : std::uint32_t
	{
		LandscapeStatics = 1u << 0,
		AlphaTestedStatics = 1u << 1,
		EmissiveStatics = 1u << 2,
		Terrain = 1u << 3,
		Parallax = 1u << 4,
		// Bit 5 stays reserved so old material-map entries cannot become actor textures.
		Characters = 1u << 6,
		Clothing = 1u << 7,
		HeightMaps = 1u << 8,
		MaterialProperties = 1u << 9,
		GlowMaps = 1u << 10,
		ReflectionMasks = 1u << 11,
		LightingMaps = 1u << 12,
		LayerMaps = 1u << 13,
		CharacterDetailMaps = 1u << 14,
		TerrainDetailMaps = 1u << 15,
		WorldObjects = 1u << 16,
		ActorTextures = Characters | Clothing,
		AuxiliaryTextures = HeightMaps | MaterialProperties | GlowMaps | ReflectionMasks | LightingMaps | LayerMaps | CharacterDetailMaps | TerrainDetailMaps,
		KnownCategories = LandscapeStatics | AlphaTestedStatics | EmissiveStatics | Terrain | Parallax | ActorTextures | AuxiliaryTextures | WorldObjects
	};

	/** Optional coverage never overrides DDS, geometry or special-consumer protection. */
	struct Categories
	{
		bool landscapeStatics = true;
		bool alphaTestedStatics = true;
		bool emissiveStatics = true;
		bool terrain = true;
		bool parallax = true;
		bool characters = false;
		bool clothing = false;
		bool heightMaps = true, materialProperties = true, glowMaps = true, reflectionMasks = true;
		bool lightingMaps = true, layerMaps = true, characterDetailMaps = true, terrainDetailMaps = true;
		bool worldObjects = false;
		bool operator==(const Categories&) const = default;

		[[nodiscard]] bool Allows(std::uint32_t required) const noexcept
		{
			const std::uint32_t enabled = (landscapeStatics ? LandscapeStatics : 0u) |
			                              (alphaTestedStatics ? AlphaTestedStatics : 0u) | (emissiveStatics ? EmissiveStatics : 0u) | (terrain ? Terrain : 0u) | (parallax ? Parallax : 0u) | (characters ? Characters : 0u) | (clothing ? Clothing : 0u) |
			                              (heightMaps ? HeightMaps : 0u) | (materialProperties ? MaterialProperties : 0u) |
			                              (glowMaps ? GlowMaps : 0u) | (reflectionMasks ? ReflectionMasks : 0u) |
			                              (lightingMaps ? LightingMaps : 0u) | (layerMaps ? LayerMaps : 0u) |
			                              (characterDetailMaps ? CharacterDetailMaps : 0u) | (terrainDetailMaps ? TerrainDetailMaps : 0u) | (worldObjects ? WorldObjects : 0u);
			return (required & ~enabled) == 0;
		}
	};

	/** Terrain uses its material category; shared static consumers still require landscape coverage. */
	inline std::uint32_t MaterialPathCategories(std::uint32_t pathCategories, std::uint32_t materialCategories)
	{
		return materialCategories & Terrain ? pathCategories & ~LandscapeStatics : pathCategories;
	}

	/** Character paths identify body textures even when their shader uses the ordinary skinned layout. */
	inline std::uint32_t ConsumerCategories(std::uint32_t path, std::uint32_t material)
	{
		if (path & Characters)
			material &= ~Clothing;
		return material | MaterialPathCategories(path, material);
	}

	/** Classify a normalized resource path; LOD atlases and special-purpose textures remain protected. */
	inline std::optional<std::uint32_t> PathCategories(std::string_view path, std::uint32_t materialCategories = 0)
	{
		if (path.size() > 260 || !path.starts_with("textures\\") || !path.ends_with(".dds") ||
			path.find("..") != std::string_view::npos || path.find(':') != std::string_view::npos)
			return std::nullopt;
		const bool character = path.find("actors\\character\\") != std::string_view::npos;
		if (path.find("actors\\") != std::string_view::npos && !character)
			return std::nullopt;
		for (const auto* excluded : { "terrain\\", "effects\\", "interface\\", "cubemaps\\",
				 "water\\", "fonts\\", "book", "\\maps\\", "mapmarker", "\\lod\\", "\\dyndolod\\", "\\sky\\", "_lod", ".objects", ".treelod" })
			if (path.find(excluded) != std::string_view::npos)
				return std::nullopt;
		if (character)
			return Characters;
		if (path.find("armor\\") != std::string_view::npos || path.find("clothes\\") != std::string_view::npos || path.find("clothing\\") != std::string_view::npos)
			return Clothing;
		return MaterialPathCategories(path.find("landscape\\") != std::string_view::npos ? LandscapeStatics : 0u, materialCategories);
	}
}
