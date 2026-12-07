#include "Features/Skin/Material/Material.h"

#include <iostream>
#include <limits>
#include <stdexcept>

namespace
{
	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}
	template <class Function>
	void Reject(Function function)
	{
		bool failed = false;
		try {
			function();
		} catch (const std::exception&) {
			failed = true;
		}
		Require(failed, "Invalid material input was accepted");
	}
}

int main()
{
	using namespace SkinMaterials;
	try {
		Require(NormalizeTexturePath("Data\\Textures\\Actors\\Skin.DDS") == "textures/actors/skin.dds", "Resource canonicalization changed");
		for (const auto* path : { "C:/skin.dds", "../skin.dds", "textures/../skin.dds", "textures//skin.dds", "textures/./skin.dds", "textures/con.dds", "textures/test.dds:stream", "textures/bad /skin.dds", "textures/lpt1.dds" }) Reject([&] { NormalizeTexturePath(path); });
		Require(TextureKey("generated render target").empty(), "Non-DDS input became a material key");
		Reject([] { DecodeChanges({ { "parameters", { { "Unknown", 1 } } } }); });
		Reject([] { DecodeChanges({ { "paramters", json::object() } }); });
		Reject([] { DecodeChanges({ { "parameters", { { "Roughness", 1e100 } } } }); });
		Reject([] { DecodeChanges({ { "parameters", { { "DetailEnabled", 0.5 } } } }); });
		for (float value : { std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN() }) {
			Changes invalid;
			invalid.parameters[0] = value;
			Reject([&] { Validate(invalid); });
		}
		auto material = Apply({}, DecodeChanges({ { "parameters", { { "Roughness", .4 }, { "DetailStrength", 4 } } }, { "textures", { { "wet", "textures/wet.dds" } } } }));
		auto character = DecodeChanges({ { "parameters", { { "Roughness", .6 } } } });
		auto surface = DecodeChanges({ { "parameters", { { "Roughness", .8 } } }, { "textures", { { "wet", "" } } } });
		const auto resolved = Resolve(Apply(Apply(material, character), surface), {});
		Require(resolved.parameters[Parameter::Roughness] == .8f, "Character texture precedence changed");
		Require(resolved.textures[1].empty(), "Explicit default failed to clear an inherited map");
		Require(Resolve(Apply(material, character), {}).textures[1] == "textures/wet.dds", "Absent texture failed to inherit");
		Require(ScalarsOnly(surface).textures[1].mode == TextureMode::Inherit, "Character scalar projection retained UV-bound data");
		const auto encoded = Encode(material, Fingerprint{ 42, 0x12345678 });
		const auto text = encoded.dump();
		const auto decoded = Parse(std::span(reinterpret_cast<const uint8_t*>(text.data()), text.size()));
		Require(decoded.status == Status::Valid && decoded.material == material && decoded.authoredFor->size == 42, "Material round-trip lost authored data");
		const std::string nested(40, '[');
		Require(Parse(std::span(reinterpret_cast<const uint8_t*>(nested.data()), nested.size())).status == Status::Invalid, "Deep JSON was not rejected");
		std::cout << "Skin material bounds, paths, inheritance and round-trip checks passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
