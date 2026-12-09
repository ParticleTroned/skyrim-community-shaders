#include "Presets/LookScenes.h"
#include "Presets/SceneNumericRanges.h"
#include "Presets/SettingsDomains.h"
#include <bit>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>

int main()
{
	using Json = nlohmann::json;
	using namespace Presets::SceneNumericRanges;
	unsigned failures = 0;
	const auto check = [&](bool value, const char* label) {
		if (!value) {
			std::cerr << label << '\n';
			++failures;
		}
	};
	Json authored{ { "CloudShadows", { { "Opacity", 100.0 } } } };
	auto layer = authored;
	NormalizeLayer(layer);
	check(layer["CloudShadows"]["Opacity"] == 1.0 && authored["CloudShadows"]["Opacity"] == 100.0, "Private endpoint clamp");
	Json valid = 0.123456789012345;
	const auto bits = std::bit_cast<std::uint64_t>(valid.get<double>());
	check(!Normalize("/CloudShadows/Opacity", valid) && std::bit_cast<std::uint64_t>(valid.get<double>()) == bits, "Preserve valid representation");
	Json unsignedValue = Json::number_unsigned_t{ 100 };
	Normalize("/CloudShadows/Opacity", unsignedValue);
	check(unsignedValue.is_number_unsigned() && unsignedValue == 1, "Preserve unsigned type");
	Json signedValue = Json::number_integer_t{ -100 };
	Normalize("/CloudShadows/Opacity", signedValue);
	check(signedValue.is_number_integer() && !signedValue.is_number_unsigned() && signedValue == 0, "Preserve signed type");
	Json fractionalBound = 0;
	Normalize("/Skin/FuzzRoughness", fractionalBound);
	check(fractionalBound.is_number_float() && fractionalBound == static_cast<double>(.1f), "Integer JSON syntax must use the fractional bound of a float control");
	Json quality = 100000.0;
	check(!Normalize("/TerrainBlending/TerrainCullDistance", quality) && quality == 100000.0, "Preserve quality ownership");
	Json unknown = 100000.0;
	check(!Normalize("/Unknown/Opacity", unknown) && unknown == 100000.0, "Unknown bounds remain native");
	Json angle = 180.0;
	Normalize("/Skylighting/MaxZenith", angle);
	check(angle.get<double>() > 1.57 && angle.get<double>() < 1.58, "Stored radians, not display degrees");
	bool rejected = false;
	try {
		Json invalid = std::numeric_limits<double>::quiet_NaN();
		Normalize("/CloudShadows/Opacity", invalid);
	} catch (const std::invalid_argument&) {
		rejected = true;
	}
	check(rejected, "Reject non-finite numeric input");
	Presets::LookSceneContext previous, current;
	previous.worldspace = current.worldspace = "world";
	previous.cell = current.cell = "cell";
	check(!Presets::CanEaseLocationChange(previous, current, false), "Same-cell smoothing is opt-in");
	check(Presets::CanEaseLocationChange(previous, current, true), "Enabled same-cell smoothing");
	current.cell = "next";
	check(Presets::CanEaseLocationChange(previous, current, false), "Keep existing cell-crossing fades");
	current.worldspace = "other";
	check(!Presets::CanEaseLocationChange(previous, current, true), "Worldspace changes remain immediate");
	current.worldspace = "world";
	current.interior = true;
	check(!Presets::CanEaseLocationChange(previous, current, true), "Interiors remain immediate");
	Json base{ { "CloudShadows", { { "Opacity", 0.0 } } } };
	const auto blended = Presets::BlendSceneLayers(base, base, layer, .5f);
	check(blended["CloudShadows"]["Opacity"] == .5, "Normalize endpoints before interpolation");
	std::size_t checked = 0;
	for (const auto& field : Entries()) {
		Json lower = field.minimum, upper = field.maximum;
		check(!Normalize(field.path, lower) && !Normalize(field.path, upper), "Retain valid boundaries");
		++checked;
	}
	check(checked >= 200, "Catalog coverage");
	return failures ? 1 : 0;
}
