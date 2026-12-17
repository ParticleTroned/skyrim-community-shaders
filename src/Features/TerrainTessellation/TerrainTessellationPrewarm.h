#pragma once

#include "Utils/ShaderCompileContext.h"

#include <algorithm>
#include <nlohmann/json.hpp>
#include <stdexcept>

namespace TerrainTessellationPrewarm
{
	inline constexpr size_t MaximumBytes = 1024 * 1024, MaximumRecords = 256;
	struct Record
	{
		std::string shader, profile, entry;
		uint32_t flags;
		std::vector<std::pair<std::string, std::string>> defines;
	};
	/** Validate the entire manifest before warming any fixed, packaged terrain source. */
	inline std::vector<Record> Parse(const nlohmann::json& manifest)
	{
		if (!manifest.is_object() || manifest.size() != 2 || !manifest.at("version").is_number_unsigned() || manifest.at("version") != 1 ||
			!manifest.at("permutations").is_array() || manifest.at("permutations").size() > MaximumRecords)
			throw std::invalid_argument("Invalid terrain prewarm manifest");
		std::vector<Record> result;
		for (const auto& value : manifest.at("permutations")) {
			Record record{ value.at("shader").get<std::string>(), value.at("profile").get<std::string>(),
				value.at("entryPoint").get<std::string>(), 0, {} };
			if (record.shader != "TerrainLighting.hlsl" && record.shader != "TerrainUtility.hlsl" &&
				record.shader != "TerrainDecalLighting.hlsl" && record.shader != "TerrainDecalUtility.hlsl")
				throw std::invalid_argument("Unknown terrain prewarm source");
			if (!((record.profile == "vs_5_0" && record.entry == "TerrainVS") ||
					(record.profile == "hs_5_0" && record.entry == "TerrainHS") ||
					(record.profile == "ds_5_0" && record.entry == "TerrainDS")))
				throw std::invalid_argument("Invalid terrain prewarm stage");
			if (!value.at("flags").is_number_unsigned() || value.at("flags").get<uint64_t>() > UINT32_MAX ||
				!value.at("defines").is_array() || value.at("defines").size() > 256 || value.size() != 5)
				throw std::invalid_argument("Invalid terrain prewarm inputs");
			record.flags = value.at("flags").get<uint32_t>();
			size_t bytes = 0;
			for (const auto& macro : value.at("defines")) {
				if (!macro.is_array() || macro.size() != 2)
					throw std::invalid_argument("Invalid terrain prewarm macro pair");
				auto name = macro.at(0).get<std::string>(), definition = macro.at(1).get<std::string>();
				bytes += name.size() + definition.size();
				if (name.empty() || name.size() > 128 || definition.size() > 4096 || bytes > 65536 ||
					!std::ranges::all_of(name, [](unsigned char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'; }) ||
					definition.find('\0') != std::string::npos)
					throw std::invalid_argument("Invalid terrain prewarm macro");
				record.defines.emplace_back(std::move(name), std::move(definition));
			}
			result.push_back(std::move(record));
		}
		return result;
	}

	/** Recorded work is cache-only; stale runtime or compiler settings are skipped. */
	inline bool Compatible(const Record& record, const Util::ShaderCompileContext& context)
	{
		const auto has = [](const auto& defines, std::string_view name) {
			return std::ranges::any_of(defines, [&](const auto& macro) { return macro.first == name; });
		};
		return record.flags == context.flags && has(record.defines, "VR") == has(context.defines, "VR") &&
		       has(record.defines, "REVERSE_Z") == context.reverseZ;
	}
}
