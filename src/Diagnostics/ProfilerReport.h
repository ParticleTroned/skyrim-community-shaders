#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <istream>
#include <nlohmann/json.hpp>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

namespace CSX::ProfilerRecording::Report
{
	using Json = nlohmann::json;
	namespace Detail
	{
		inline const Json kNull;
		inline const Json& Field(const Json& value, const char* key)
		{
			const auto found = value.is_object() ? value.find(key) : value.end();
			return found == value.end() ? kNull : *found;
		}
		inline std::optional<double> Number(const Json& value)
		{
			if (value.is_number()) {
				const auto n = value.get<double>();
				if (std::isfinite(n))
					return n;
			}
			return {};
		}
		inline bool Flag(const Json& value) { return value.is_boolean() && value.get<bool>(); }
		inline uint64_t Identity(const Json& value)
		{
			return value.is_number_unsigned() ? value.get<uint64_t>() : value.is_number_integer() && value.get<int64_t>() >= 0 ? static_cast<uint64_t>(value.get<int64_t>()) :
			                                                                                                                     0;
		}
	}
	inline constexpr size_t kSources = 5, kMaximumIncidents = 128, kTimelinePoints = 1024, kPassRows = 32;
	inline constexpr size_t kShaderJobRows = 128, kShaderInputBytes = 512 * 1024;
	struct Sample
	{
		double qpc = 0, ms = 0;
		std::optional<double> baseline, increase;
		bool jump = false, cap = false;
		uint64_t frame = 0;
		std::optional<uint64_t> epoch;
		Json accounting;
		Json engineUpdate;
	};
	struct Incident
	{
		uint64_t id = 0, frames = 0, drops = 0, mispresentations = 0;
		double first = 0, last = 0;
		std::array<std::optional<Sample>, kSources> worst;
		std::array<double, kSources> peak{};
		std::array<bool, kSources> jumps{}, caps{};
		std::array<std::vector<Json>, 2> passes;
		std::array<Json, 2> details;
		std::array<double, 2> detailScore{ -1, -1 };
		Json shaderPreparation;
		double shaderPreparationScore = -1;
	};
	struct Model
	{
		Json header, footer;
		uint64_t savedFrames = 0, triggeredFrames = 0, unclassifiedUpdates = 0, omittedIncidents = 0;
		double first = 0, last = 0, frequency = 0;
		std::array<std::vector<Sample>, kSources> timeline;
		std::array<size_t, kSources> bucketWidth{ 1, 1, 1, 1, 1 }, bucketSamples{};
		std::vector<Incident> incidents;
		std::vector<Json> shaderJobs;
		std::uint64_t shaderEvents{}, omittedShaderEvents{};
		std::size_t shaderInputBytes{};
		uint64_t externalGpuSamples{};
		std::vector<Json> externalGpuPeaks;
	};
	/** Parse a bounded finalized journal; aggregate independent sources without inventing frame matches. */
	Model Read(std::istream& input, std::stop_token stop = {});
	/** Render offline CSX charts with exact values and explicit sampling/coverage limits. */
	std::string Html(const Model& model, std::stop_token stop = {});
}
