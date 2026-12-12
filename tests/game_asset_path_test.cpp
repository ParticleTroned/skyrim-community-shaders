#include "Features/TerrainVariationPolicy.h"
#include "Utils/GameAssetPath.h"

#include <iostream>
#include <stdexcept>

namespace RE
{
	struct BSResourceNiBinaryStream
	{
		static inline unsigned opens = 0;
		explicit BSResourceNiBinaryStream(const std::string&) { ++opens; }
		bool good() const { return true; }
	};
}
namespace WeatherUtils::TexturePath
{
	constexpr std::string_view kTexturePrefix = "textures\\", kResourcePrefix = "Textures\\", kDdsExtension = ".dds";
	std::string BuildResourcePath(std::string_view);
}
#include "weather_texture_path_under_test.h"

namespace
{
	void Require(bool value, const char* message)
	{
		if (!value)
			throw std::runtime_error(message);
	}
}
int main()
try {
	for (std::string_view path : { "textures\\stone.dds", "Textures\\Stone.DDS", "textures\\sub\\caf\xC3\x89.dds",
			 "textures\\stone..old.dds", "textures\\conifer.dds", "textures\\com10.dds" })
		Require(Util::IsValidTexturePath(path), "Valid texture rejected");
	for (std::string_view path : { "", "x", "textures\\", "textures\\.dds", "textures\\.DDS", "stone.dds", "data\\textures\\stone.dds",
			 "textures/stone.dds", "textures\\stone.png", "textures\\..\\stone.dds", "textures\\.\\stone.dds",
			 "textures\\\\stone.dds", "textures\\dir.\\stone.dds", "textures\\dir \\stone.dds",
			 "textures\\con.dds", "textures\\NUL\\stone.dds", "textures\\Com1.dds", "textures\\LPT9.foo.dds",
			 "textures\\COM\xC2\xB9.dds", "textures\\LPT\xC2\xB2.dds", "textures\\com\xC2\xB3.dds",
			 "textures\\COM\xB9.dds", "textures\\LPT\xB2.dds", "textures\\com\xB3.dds",
			 "textures\\aux.dds", "textures\\PRN.dds", "textures\\a:b.dds", "textures\\*.dds",
			 "textures\\a?b.dds", "textures\\a<b.dds", "textures\\a>b.dds", "textures\\a|b.dds",
			 "textures\\a\"b.dds", "textures\\a\nb.dds", "textures\\a\tb.dds", "textures\\stone.dds ",
			 "\\textures\\stone.dds", "C:\\textures\\stone.dds" })
		Require(!Util::IsValidTexturePath(path), "Invalid texture accepted");
	const std::string embeddedNull("textures\\a\0b.dds", 16);
	Require(!Util::IsValidTexturePath(embeddedNull), "Embedded NUL accepted");
	const std::string limit = "textures\\" + std::string(246, 'a') + ".dds";
	Require(limit.size() == 259 && Util::IsValidTexturePath(limit) && !Util::IsValidTexturePath("textures\\a" + limit.substr(9)),
		"Resource buffer boundary is wrong");

	using WeatherUtils::TexturePath::BuildResourcePath;
	Require(BuildResourcePath("Clouds/Storm") == "Textures\\clouds\\storm.dds", "Editor suffix convenience changed");
	Require(BuildResourcePath("textures/Textures/Clouds/Storm.dds") == "Textures\\clouds\\storm.dds", "Editor repeated-prefix handling changed");
	Require(BuildResourcePath("data/Clouds/Storm.dds") == "Textures\\data\\clouds\\storm.dds", "Editor unexpectedly stripped Data");
	Require(BuildResourcePath("CAF\xC3\x89.dds") == "Textures\\caf\xC3\x89.dds", "Non-ASCII filename changed");
	for (std::string_view path : { "../textures/stone.dds", "x/../textures/stone.dds", "./stone.dds",
			 "/textures/stone.dds", "C:/data/textures/stone.dds", "//host/textures/stone.dds",
			 "textures/nul.dds", "textures/dir./stone.dds", "textures/a?b.dds", "textures/a\nb.dds" }) {
		Require(BuildResourcePath(path).empty(), "Editor relaxed its input restrictions");
		Require(!WeatherUtils::TexturePath::ExistsOnDisk(path), "Invalid editor path reached resource lookup");
	}
	Require(RE::BSResourceNiBinaryStream::opens == 0, "Invalid editor paths opened resources");
	Require(WeatherUtils::TexturePath::ExistsOnDisk("clouds/valid.dds") && RE::BSResourceNiBinaryStream::opens == 1,
		"Valid paths no longer use the archive-aware resource stream");
	for (std::string_view path : { "Data/Textures/Landscape/Snow.dds", "Textures/Landscape/Snow.dds",
			 "Data/Landscape/Snow.dds", "landscape/snow.dds" })
		Require(TerrainVariationPolicy::CanonicaliseTexturePath(path) == "landscape/snow.dds", "Terrain texture aliases changed");
	const TerrainVariationPolicy::TexturePathSet landscapePaths{ "landscape/snow.dds" };
	const TerrainVariationPolicy::TexturePathSet landscapeFileNames{ "snow.dds" };
	for (std::string_view path : { "/landscape/snow.dds", "landscape/../snow.dds", "landscape//snow.dds" })
		Require(!TerrainVariationPolicy::IsLandscapeDiffusePath(TerrainVariationPolicy::CanonicaliseTexturePath(path), landscapePaths, landscapeFileNames),
			"Terrain normalization hid a rejected segment");
	std::cout << "Texture validation, editor boundaries, resource lookup and terrain aliases passed\n";
} catch (const std::exception& error) {
	std::cerr << error.what() << '\n';
	return 1;
}
