#pragma once

#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

namespace LegacyPresetFixtures
{
	/** Read historical documents unchanged; fixture hashes are checked by the compatibility contract test. */
	template <class Callback>
	void ForEach(Callback&& callback)
	{
		const auto root = std::filesystem::path(__FILE__).parent_path() / "data/legacy-presets";
		std::ifstream manifestInput(root / "manifest.json");
		if (!manifestInput)
			throw std::runtime_error("Legacy preset fixture manifest is missing");
		const auto manifest = nlohmann::json::parse(manifestInput);
		if (manifest.at("profiles").empty())
			throw std::runtime_error("Legacy preset fixtures are empty");
		for (const auto& fixture : manifest.at("profiles")) {
			const auto path = root / fixture.at("file").get<std::string>();
			std::ifstream input(path);
			if (!input)
				throw std::runtime_error("Legacy preset fixture is missing: " + path.string());
			callback(path, nlohmann::json::parse(input), fixture);
		}
	}
}
