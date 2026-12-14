#include "ProfilerReport.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <tuple>

namespace CSX::ProfilerRecording::Report
{
	namespace
	{
		using namespace Detail;
		void AddSample(Model& model, Incident* incident, size_t source, const Json& value, const Json& detection, double qpc, uint64_t frame, const Json& accounting = nullptr, const Json& epoch = nullptr)
		{
			const auto ms = Number(value);
			if (!ms || *ms < 0 || !std::isfinite(qpc) || qpc <= 0)
				return;
			model.first = model.first ? std::min(model.first, qpc) : qpc;
			model.last = std::max(model.last, qpc);
			Sample sample{ qpc, *ms, Number(Field(detection, "baselineMs")), Number(Field(detection, "increaseMs")), Flag(Field(detection, "jump")), Flag(Field(detection, "capExceeded")), frame, {}, accounting };
			if (epoch.is_number_unsigned() || (epoch.is_number_integer() && epoch.get<int64_t>() >= 0))
				sample.epoch = Identity(epoch);
			auto& points = model.timeline[source];
			auto& width = model.bucketWidth[source];
			auto& count = model.bucketSamples[source];
			if (count == 0) {
				if (points.size() == kTimelinePoints) {
					for (size_t i = 0; i < points.size() / 2; ++i)
						points[i] = points[2 * i].ms >= points[2 * i + 1].ms ? points[2 * i] : points[2 * i + 1];
					points.resize(points.size() / 2);
					width *= 2;
				}
				points.push_back(sample);
			} else if (sample.ms > points.back().ms) {
				points.back() = sample;
			}
			count = (count + 1) % width;
			if (!incident)
				return;
			incident->peak[source] = std::max(incident->peak[source], sample.ms);
			incident->jumps[source] = incident->jumps[source] || sample.jump;
			incident->caps[source] = incident->caps[source] || sample.cap;
			auto& previous = incident->worst[source];
			const auto score = [](const Sample& s) { return std::tuple{ s.jump || s.cap, s.increase.has_value(), s.increase.value_or(s.ms) }; };
			if (!previous || score(sample) > score(*previous))
				previous = std::move(sample);
		}
		void Passes(Incident& incident, const Json& frame, double qpc)
		{
			const auto& deltas = Field(frame, "passDeltas");
			if (!deltas.is_array())
				return;
			for (const auto& row : deltas) {
				const auto& domain = Field(row, "domain");
				if (domain != "cpu" && domain != "gpu")
					continue;
				const size_t index = domain == "cpu" ? 0 : 1;
				const auto delta = Number(Field(row, "deltaMs"));
				if (!Flag(Field(frame, index == 0 ? "cpuComplete" : "gpuComplete")) || !delta || *delta <= 0 || !Field(row, "pass").is_string() ||
					!Number(Field(row, "ms")) || !Number(Field(row, "baselineMs")))
					continue;
				if (row["pass"].get_ref<const std::string&>().size() > 1024)
					throw std::runtime_error("Pass label exceeds report limits.");
				auto& rows = incident.passes[index];
				auto found = std::find_if(rows.begin(), rows.end(), [&](const Json& r) { return r["pass"] == row["pass"]; });
				if (found != rows.end() && found->at("deltaMs").get<double>() >= *delta)
					continue;
				Json saved{ { "pass", row["pass"] }, { "ms", row["ms"] }, { "baselineMs", row["baselineMs"] }, { "deltaMs", *delta },
					{ "baselineSamples", Field(row, "baselineSamples") }, { "frame", Field(frame, "engineFrame") }, { "qpc", qpc } };
				if (found != rows.end())
					*found = std::move(saved);
				else
					rows.push_back(std::move(saved));
				std::sort(rows.begin(), rows.end(), [](const Json& a, const Json& b) { return a["deltaMs"].get<double>() > b["deltaMs"].get<double>(); });
				if (rows.size() > kPassRows)
					rows.resize(kPassRows);
				if (*delta > incident.detailScore[index]) {
					incident.detailScore[index] = *delta;
					incident.details[index] = { { "frame", Field(frame, "engineFrame") }, { "qpc", qpc }, { "pass", row["pass"] },
						{ "initialBatchesDetail", Field(frame, "initialBatchesDetail") }, { "cubemapDetail", Field(frame, "cubemapDetail") }, { "skylightingDetail", Field(frame, "skylightingDetail") }, { "culling", Field(frame, "culling") }, { "grassUploads", Field(frame, "grassUploads") } };
					if (incident.details[index].dump().size() > 128 * 1024)
						incident.details[index] = { { "omitted", "Detail snapshot exceeds the HTML limit; inspect the JSONL for this frame." }, { "frame", Field(frame, "engineFrame") } };
				}
			}
		}
		void Frame(Model& model, const Json& frame)
		{
			++model.savedFrames;
			const double qpc = Number(Field(frame, "qpc")).value_or(0);
			if (qpc <= 0)
				throw std::runtime_error("Journal frame has no valid clock.");
			if (!model.first)
				model.first = qpc;
			model.last = std::max(model.last, qpc);
			Incident* incident = nullptr;
			if (Flag(Field(frame, "detected"))) {
				++model.triggeredFrames;
				const auto id = Identity(Field(frame, "incident"));
				if (!id)
					throw std::runtime_error("Detected frame has no incident identity.");
				const auto found = std::find_if(model.incidents.begin(), model.incidents.end(), [&](const Incident& i) { return i.id == id; });
				if (found != model.incidents.end())
					incident = &*found;
				else if (model.incidents.size() < kMaximumIncidents) {
					model.incidents.push_back({ .id = id, .first = qpc });
					incident = &model.incidents.back();
				} else {
					model.omittedIncidents = std::max(model.omittedIncidents, id - model.incidents.back().id);
				}
				if (incident) {
					++incident->frames;
					incident->last = qpc;
					if (Flag(Field(frame, "eligible")))
						Passes(*incident, frame, qpc);
				}
			}
			const auto& updates = Field(Field(frame, "engineUpdate"), "updates");
			if (updates.is_array())
				for (const auto& update : updates)
					if (Flag(Field(update, "eligible")))
						AddSample(model, incident, 4, Field(update, "elapsedMs"), Field(update, "detection"), Number(Field(update, "endQpc")).value_or(qpc), Identity(Field(update, "endFrame")), Field(update, "cpuAccounting"));
			const auto engineFrame = Identity(Field(frame, "engineFrame"));
			if (!Flag(Field(frame, "eligible")))
				return;
			for (size_t domain = 0; domain < 2; ++domain) {
				const bool cpu = domain == 0;
				if (Flag(Field(frame, cpu ? "cpuComplete" : "gpuComplete"))) {
					const Json detection{ { "baselineMs", Field(frame, cpu ? "cpuBaselineMs" : "gpuBaselineMs") }, { "increaseMs", Field(frame, cpu ? "cpuIncreaseMs" : "gpuIncreaseMs") },
						{ "jump", Field(frame, cpu ? "cpuJump" : "gpuJump") }, { "capExceeded", Field(frame, cpu ? "cpuCapExceeded" : "gpuCapExceeded") } };
					AddSample(model, incident, domain, Field(frame, cpu ? "cpuSelfMs" : "gpuSelfMs"), detection, qpc, engineFrame);
				}
				const auto& flat = Field(frame, "flat");
				if (Flag(Field(flat, "accepted")))
					AddSample(model, incident, domain + 2, Field(flat, cpu ? "cpuMs" : "gpuMs"), Field(flat, cpu ? "cpuDetection" : "gpuDetection"), qpc, Identity(Field(flat, "presentId")), nullptr, Field(flat, "epoch"));
			}
			const auto& native = Field(frame, "native");
			const auto& observations = Field(native, "frames");
			if (observations.is_array())
				for (const auto& observation : observations) {
					AddSample(model, incident, 2, Field(observation, "cpuMs"), Field(observation, "cpuDetection"), qpc, Identity(Field(observation, "frame")), nullptr, Field(native, "epoch"));
					AddSample(model, incident, 3, Field(observation, "gpuMs"), Field(observation, "gpuDetection"), qpc, Identity(Field(observation, "frame")), nullptr, Field(native, "epoch"));
					if (incident) {
						incident->drops += Identity(Field(observation, "dropped"));
						incident->mispresentations += Flag(Field(observation, "misPresentedJump"));
					}
				}
		}
	}

	Model Read(std::istream& input, std::stop_token stop)
	{
		Model model;
		constexpr size_t maximumLine = 2 * 1024 * 1024, maximumBytes = 256 * 1024 * 1024;
		std::vector<char> line(maximumLine + 1);
		size_t bytes = 0;
		while (input.good()) {
			if (stop.stop_requested())
				throw std::runtime_error("HTML generation cancelled during shutdown.");
			input.getline(line.data(), static_cast<std::streamsize>(line.size()));
			if (input.bad() || (input.fail() && !input.eof()))
				throw std::runtime_error("Journal line exceeds report limits or cannot be read.");
			if (!input.gcount())
				break;
			bytes += static_cast<size_t>(input.gcount());
			if (bytes > maximumBytes)
				throw std::runtime_error("Journal exceeds the 256 MiB report limit.");
			const auto length = static_cast<size_t>(input.gcount()) - (input.eof() ? 0 : 1);
			if (std::memchr(line.data(), '\0', length))
				throw std::runtime_error("Journal contains an unescaped NUL byte.");
			const auto record = Json::parse(line.data(), line.data() + length);
			if (!record.is_object())
				throw std::runtime_error("Journal record must be an object.");
			const auto& kind = Field(record, "kind");
			if (model.header.is_null()) {
				if (kind != "start" || Field(record, "schema") != "csx-profiler-incidents-v3")
					throw std::runtime_error("Unsupported stutter journal schema.");
				model.header = record;
				model.frequency = Number(Field(record, "qpcFrequency")).value_or(0);
				if (model.frequency <= 0)
					throw std::runtime_error("Journal clock frequency is unavailable.");
			} else if (!model.footer.is_null())
				throw std::runtime_error("Unexpected records after the journal footer.");
			else if (kind == "frame")
				Frame(model, record);
			else if (kind == "engine_update_unclassified")
				++model.unclassifiedUpdates;
			else if (kind == "stop")
				model.footer = record;
			else
				throw std::runtime_error("Unexpected journal record kind.");
		}
		if (model.footer.is_null())
			throw std::runtime_error("Journal is incomplete; the JSONL remains available.");
		return model;
	}
}
