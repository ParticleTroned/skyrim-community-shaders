#include "Features/SnowCover/ColorSource.h"
#include "Features/SnowCover/SourceColorPolicy.h"
#include "Utils/StringUtils.h"
#include "Utils/TexturePath.h"

#include <algorithm>
#include <array>
#include <format>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>

namespace
{
	constexpr int Linear = 1, Srgb = 2, Grayscale = 3;
	struct Asset
	{
		int format = Linear;
		bool failCreation = false;
		unsigned reads = 0;
	};
	std::map<std::string, Asset> assets;
	std::array<SnowCoverColorSource::Source, 2> landscapeSources;
	unsigned textureCreations = 0, heightDecodes = 0;
	std::string Key(std::string path)
	{
		std::ranges::replace(path, '/', '\\');
		return Util::ToLowerAscii(path);
	}
	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}
	void AddSet(std::string path, int format = Linear)
	{
		for (const auto* suffix : { ".dds", "_n.dds", "_rmaos.dds" })
			assets.emplace(Key(path + suffix), Asset{ format });
	}
	void Reset()
	{
		assets.clear();
		landscapeSources = {};
		textureCreations = heightDecodes = 0;
		AddSet("Shaders/SnowCover/default/main");
	}
}

struct ID3D11ShaderResourceView
{
	int format = Linear;
};
namespace winrt
{
	template <class T>
	using com_ptr = std::shared_ptr<T>;
}
namespace RE
{
	using BSFixedString = std::string;
}
namespace DirectX
{
	struct ScratchImage
	{
		struct Metadata
		{
			int format = Linear;
		} metadata;
		Asset* asset = nullptr;
		const Metadata& GetMetadata() const { return metadata; }
		bool OverrideFormat(int format)
		{
			metadata.format = format;
			return true;
		}
	};
	int MakeLinear(int format) { return format == Srgb ? Linear : format; }
	int MakeSRGB(int format) { return format == Linear ? Srgb : format; }
	bool IsSRGB(int format) { return format == Srgb; }
}
namespace globals::d3d
{
	void* device = nullptr;
}
namespace DX
{
	void ThrowIfFailed(bool success)
	{
		if (!success)
			throw std::runtime_error("DDS load failed");
	}
}
namespace logger
{
	void warn(auto&&...) {}
}
namespace Util
{
	class HeightMap
	{
	public:
		bool decoded = false;
		float constant = 0;
		void SetConstant(float value) { constant = value; }
	};
	namespace PathHelpers
	{
		std::filesystem::path GetDataPath() { return "Data"; }
		std::filesystem::path GetShadersPath() { return "Data/Shaders"; }
	}
	bool LoadDDSImageFromResource(const char* path, DirectX::ScratchImage& image)
	{
		const auto it = assets.find(Key(path));
		if (it == assets.end())
			return false;
		++it->second.reads;
		image.asset = &it->second;
		image.metadata.format = it->second.format;
		return true;
	}
	winrt::com_ptr<ID3D11ShaderResourceView> CreateDDSTextureFromImage(void*, const DirectX::ScratchImage& image, const char*)
	{
		if (image.asset->failCreation)
			throw std::runtime_error("GPU allocation failed");
		++textureCreations;
		return std::make_shared<ID3D11ShaderResourceView>(image.metadata.format);
	}
	bool LoadR8HeightMapFromDDS(const DirectX::ScratchImage& image, HeightMap& map)
	{
		++heightDecodes;
		return map.decoded = image.metadata.format == Grayscale;
	}
	winrt::com_ptr<ID3D11ShaderResourceView> CreateConstantFloatTexture(void*, float, const char*)
	{
		++textureCreations;
		return std::make_shared<ID3D11ShaderResourceView>();
	}
}
std::array<SnowCoverColorSource::Source, 2> SnowCoverColorSource::Resolve() { return landscapeSources; }

struct SnowCover
{
	std::filesystem::path mainTexture, alternateTexture, mapTexture;
	bool useLandscapeSnowColor = false;
	struct WorldSettings
	{
		uint32_t LandscapeSnowColorMask = 0;
	} wsettings;
	std::array<std::string, 2> landscapeSnowColorPaths;
	std::optional<std::array<RE::BSFixedString, 2>> landscapeSnowColorKeys;
	std::array<winrt::com_ptr<ID3D11ShaderResourceView>, 7> views;
	Util::HeightMap snowMap;
	bool LoadTextures();
};
#include "snow_textures_under_test.h"

int main()
{
	try {
		Reset();
		AddSet("textures/snow/main");
		SnowCover same;
		Require(!same.landscapeSnowColorKeys, "A query-only host must never own game string keys");
		same.mainTexture = "textures/snow/main";
		same.alternateTexture = "TEXTURES/SNOW/MAIN";
		Require(same.LoadTextures(), "Alias textures failed to load");
		for (size_t i = 0; i < 3; ++i)
			Require(same.views[i] == same.views[i + 3] && same.views[i].use_count() == 2,
				"Aliases must share one view with no surviving load-cache owner");
		Require(textureCreations == 4 && same.views[0] != same.views[1], "Aliases duplicated resources or merged different map types");
		const auto old = std::weak_ptr(same.views[0]);
		Require(same.LoadTextures() && textureCreations == 7 && old.expired(), "A new load reused stale color resources or replaced the retained neutral altitude map");

		Reset();
		AddSet("textures/Shaders/SnowCover/default/main");
		SnowCover distinct;
		distinct.mainTexture = "Shaders/SnowCover/default/main";
		distinct.alternateTexture = "textures/Shaders/SnowCover/default/main";
		Require(distinct.LoadTextures() && textureCreations == 7, "Data-relative paths were incorrectly merged by stripping directory prefixes");
		for (size_t i = 0; i < 3; ++i)
			Require(distinct.views[i] != distinct.views[i + 3], "Different resource paths shared a GPU view");

		for (bool mixedInterpretation : { false, true }) {
			Reset();
			assets.emplace(Key("textures/snow/color.dds"), Asset{ Srgb });
			landscapeSources = { SnowCoverColorSource::Source{ "textures/snow/color.dds", true },
				SnowCoverColorSource::Source{ "TEXTURES/SNOW/COLOR.DDS", !mixedInterpretation } };
			SnowCover landscape;
			landscape.useLandscapeSnowColor = true;
			Require(landscape.LoadTextures(), "Landscape colors failed to load");
			Require((landscape.views[0] == landscape.views[3]) != mixedInterpretation,
				"Landscape color sharing ignored the requested format interpretation");
			Require(landscape.views[0]->format == Srgb && landscape.views[3]->format == (mixedInterpretation ? Linear : Srgb),
				"Sharing changed linear or sRGB sampling");
			Require(assets.at(Key("textures/snow/color.dds")).reads == (mixedInterpretation ? 2u : 1u),
				"Identical landscape colors repeated the DDS read");
			Require(landscape.wsettings.LandscapeSnowColorMask == (mixedInterpretation ? 7u : 15u), "Sharing changed landscape color flags");
			const auto& keys = landscape.landscapeSnowColorKeys.value();
			Require(keys[0] == Util::NormalizeTexturePath("textures/snow/color.dds") && keys[0] == keys[1],
				"Terrain keys must retain the loaded normalized source identity");
			landscape.useLandscapeSnowColor = false;
			Require(landscape.LoadTextures() && landscape.wsettings.LandscapeSnowColorMask == 0 &&
						!landscape.landscapeSnowColorKeys,
				"Turning matching off retained stale terrain correction");
		}

		Reset();
		assets.emplace(Key("textures/snow/main.dds"), Asset{});
		assets.emplace(Key("textures/snow/alternate.dds"), Asset{});
		landscapeSources = { SnowCoverColorSource::Source{ "textures/snow/main.dds", false },
			SnowCoverColorSource::Source{ "textures/snow/alternate.dds", false } };
		SnowCover refreshed;
		refreshed.useLandscapeSnowColor = true;
		Require(refreshed.LoadTextures() && refreshed.wsettings.LandscapeSnowColorMask == 3u, "Initial landscape source load failed");
		const auto staleKey = refreshed.landscapeSnowColorKeys.value()[0];
		assets.erase(Key("textures/snow/main.dds"));
		Require(refreshed.LoadTextures() && refreshed.wsettings.LandscapeSnowColorMask == 2u &&
					refreshed.landscapeSnowColorKeys.value()[0].empty() && refreshed.landscapeSnowColorPaths[0].empty(),
			"Failed source reload retained a matching identity or disabled the valid alternate");
		Require(!SnowSourceColor::MatchesLegacy(staleKey, refreshed.landscapeSnowColorKeys.value(), refreshed.wsettings.LandscapeSnowColorMask),
			"A failed source inherited matching from the remaining alternate");
		assets.emplace(Key("textures/snow/winter.dds"), Asset{});
		landscapeSources[0].path = "textures/snow/winter.dds";
		Require(refreshed.LoadTextures() && refreshed.wsettings.LandscapeSnowColorMask == 3u &&
					!SnowSourceColor::MatchesLegacy(staleKey, refreshed.landscapeSnowColorKeys.value(), refreshed.wsettings.LandscapeSnowColorMask) &&
					SnowSourceColor::MatchesLegacy(Util::NormalizeTexturePath("textures/snow/winter.dds"), refreshed.landscapeSnowColorKeys.value(), refreshed.wsettings.LandscapeSnowColorMask),
			"A seasonal reload retained an old terrain identity or failed to publish the replacement");

		Reset();
		AddSet("textures/broken");
		for (const auto* suffix : { ".dds", "_n.dds", "_rmaos.dds" })
			assets.at(Key(std::string("textures/broken") + suffix)).failCreation = true;
		SnowCover fallback;
		fallback.mainTexture = fallback.alternateTexture = "textures/broken";
		Require(fallback.LoadTextures() && textureCreations == 4, "Failed allocations prevented the existing fallback textures from loading");
		for (size_t i = 0; i < 3; ++i)
			Require(fallback.views[i] == fallback.views[i + 3], "Failed texture loads broke fallback sharing");

		Reset();
		SnowCover missing;
		missing.mainTexture = missing.alternateTexture = "textures/missing";
		Require(missing.LoadTextures() && textureCreations == 4, "Missing files broke the bounded default texture fallback");
		assets.clear();
		SnowCover unavailable;
		unavailable.mainTexture = unavailable.alternateTexture = "textures/missing";
		Require(!unavailable.LoadTextures(), "A previous load's cache concealed missing required textures");

		for (bool legacyFirst : { false, true }) {
			Reset();
			assets.emplace(Key("textures/snow/gray.dds"), Asset{ Grayscale });
			landscapeSources = { SnowCoverColorSource::Source{ "textures/snow/gray.dds", !legacyFirst },
				SnowCoverColorSource::Source{ "TEXTURES/SNOW/GRAY.DDS", legacyFirst } };
			SnowCover rejectedLegacy;
			rejectedLegacy.useLandscapeSnowColor = true;
			Require(rejectedLegacy.LoadTextures(), "Rejected landscape formats did not preserve configured fallbacks");
			Require(rejectedLegacy.views[0] != rejectedLegacy.views[3] &&
						rejectedLegacy.views[legacyFirst ? 3 : 0]->format == Grayscale &&
						rejectedLegacy.views[legacyFirst ? 0 : 3]->format == Linear &&
						rejectedLegacy.wsettings.LandscapeSnowColorMask == (legacyFirst ? 10u : 5u),
				"Texture reuse bypassed format validation or poisoned a valid alternate interpretation");
		}

		Reset();
		AddSet("textures/height", Grayscale);
		SnowCover height;
		height.mainTexture = height.alternateTexture = height.mapTexture = "textures/height";
		Require(height.LoadTextures() && heightDecodes == 1 && height.snowMap.decoded,
			"Reusing a color texture skipped the altitude map's CPU decode");
		Require(height.views.back() != height.views[0] && textureCreations == 4, "Altitude maps entered the color-only sharing cache");
		std::cout << "Snow texture sharing, format isolation, fallback and altitude decoding passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
