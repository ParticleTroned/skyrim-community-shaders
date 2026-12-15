#include "ProfilerReport.h"
#include "Diagnostics/ProfilerJournal.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <tuple>

namespace CSX::ProfilerRecording::Report
{
	namespace
	{
		using namespace Detail;
		void ExternalGpu(Model& model, const Json& record)
		{
			const auto& name = Field(record, "pass");
			const auto ms = Number(Field(record, "gpuMs"));
			if (!name.is_string() || name.get_ref<const std::string&>().empty() || name.get_ref<const std::string&>().size() > 1024 ||
				!ms || *ms < 0 || !Identity(Field(record, "completion")) || !Identity(Field(record, "captureEpoch")) ||
				!Field(record, "frame").is_number_integer() || Field(record, "frame") < 0 || Field(record, "frame") > UINT32_MAX ||
				Field(record, "aggregation") != "sum_queue_contributions_per_source_frame")
				throw std::runtime_error("Invalid external GPU completion.");
			++model.externalGpuSamples;
			model.externalGpuPeaks.push_back({ { "completion", record.at("completion") }, { "pass", name }, { "frame", record.at("frame") },
				{ "captureEpoch", record.at("captureEpoch") }, { "gpuMs", *ms } });
			std::stable_sort(model.externalGpuPeaks.begin(), model.externalGpuPeaks.end(), [](const Json& a, const Json& b) { return a["gpuMs"] > b["gpuMs"]; });
			if (model.externalGpuPeaks.size() > kPassRows)
				model.externalGpuPeaks.pop_back();
		}
		Json ShaderScalar(const Json& value, bool integral = false)
		{
			if (value.is_null())
				return nullptr;
			const auto number = Number(value);
			if (!number || *number < 0 || (integral && !value.is_number_integer()))
				throw std::runtime_error("Invalid shader job numeric field.");
			return value;
		}
		Json ShaderFlag(const Json& value)
		{
			if (!value.is_null() && !value.is_boolean())
				throw std::runtime_error("Invalid shader job boolean field.");
			return value;
		}
		Json ShaderTag(const Json& value)
		{
			if (!value.is_null() && (!value.is_string() || value.get_ref<const std::string&>().size() > 64))
				throw std::runtime_error("Invalid shader job tag.");
			return value;
		}
		Json ShaderResult(const Json& result)
		{
			const auto& phases = Field(result, "cpuPhasesMs");
			if (!phases.is_null() && !phases.is_object())
				throw std::runtime_error("Invalid shader job phases.");
			return { { "elapsedMs", ShaderScalar(Field(result, "elapsedMs")) }, { "compilerCalls", ShaderScalar(Field(result, "compilerCalls"), true) },
				{ "consumerCalls", ShaderScalar(Field(result, "consumerCalls"), true) }, { "consumerRejections", ShaderScalar(Field(result, "consumerRejections"), true) },
				{ "cpuPhasesMs", { { "compiler", ShaderScalar(Field(phases, "compiler")) }, { "bytecodeConsumer", ShaderScalar(Field(phases, "bytecodeConsumer")) } } },
				{ "bytecodeSource", ShaderTag(Field(result, "bytecodeSource")) }, { "completedNormally", ShaderFlag(Field(result, "completedNormally")) },
				{ "succeeded", ShaderFlag(Field(result, "succeeded")) }, { "metadataFailed", ShaderFlag(Field(result, "metadataFailed")) } };
		}
		void ShaderJob(Model& model, const Json& record)
		{
			++model.shaderEvents;
			const auto id = Identity(Field(record, "job"));
			const auto& qpc = Field(record, "qpc");
			if (!id || !qpc.is_number_integer() || Identity(qpc) == 0 || Identity(qpc) > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()))
				throw std::runtime_error("Invalid shader job identity or timestamp.");
			const auto& state = Field(record, "state");
			if (state != "queued" && state != "observed" && state != "started" && state != "inputs" &&
				state != "completed" && state != "failed" && state != "cancelled")
				throw std::runtime_error("Unknown shader job state.");
			auto job = std::find_if(model.shaderJobs.begin(), model.shaderJobs.end(), [&](const auto& entry) { return Identity(Field(entry, "job")) == id; });
			if (job == model.shaderJobs.end()) {
				if (model.shaderJobs.size() == kShaderJobRows) {
					++model.omittedShaderEvents;
					return;
				}
				model.shaderJobs.push_back({ { "job", id }, { "task", ShaderScalar(Field(record, "task"), true) }, { "generation", ShaderScalar(Field(record, "generation"), true) },
					{ "captureGeneration", ShaderScalar(Field(record, "captureGeneration"), true) },
					{ "origin", ShaderTag(Field(record, "origin")) }, { "queueObserved", ShaderFlag(Field(record, "queueObserved")) }, { "queuedQpc", ShaderScalar(Field(record, "queuedQpc"), true) } });
				job = std::prev(model.shaderJobs.end());
			}
			(*job)["state"] = state;
			if (state == "started") {
				(*job)["startQpc"] = Field(record, "qpc");
				(*job)["threadId"] = ShaderScalar(Field(record, "threadId"), true);
			} else if (state == "inputs") {
				const auto& inputs = Field(record, "preparation");
				if (!inputs.is_object())
					throw std::runtime_error("Invalid shader job inputs.");
				const auto bytes = inputs.dump().size();
				const auto previousBytes = Field(*job, "inputs").is_null() ? 0 : (*job)["inputs"].dump().size();
				if (bytes <= kShaderInputBytes - model.shaderInputBytes + previousBytes) {
					(*job)["inputs"] = inputs;
					model.shaderInputBytes = model.shaderInputBytes - previousBytes + bytes;
				} else {
					(*job)["inputsOmitted"] = true;
					++model.omittedShaderEvents;
				}
			} else if (state == "completed" || state == "failed" || state == "cancelled") {
				(*job)["endQpc"] = Field(record, "qpc");
				const auto& result = Field(record, "preparation");
				if (!result.is_null()) {
					if (!result.is_object())
						throw std::runtime_error("Invalid shader job result.");
					(*job)["result"] = ShaderResult(result);
				}
			}
		}
		void AddSample(Model& model, Incident* incident, size_t source, const Json& value, const Json& detection, double qpc, uint64_t frame, const Json& accounting = nullptr, const Json& epoch = nullptr, const Json& engineUpdate = nullptr)
		{
			const auto ms = Number(value);
			if (!ms || *ms < 0 || !std::isfinite(qpc) || qpc <= 0)
				return;
			model.first = model.first ? std::min(model.first, qpc) : qpc;
			model.last = std::max(model.last, qpc);
			Sample sample{ qpc, *ms, Number(Field(detection, "baselineMs")), Number(Field(detection, "increaseMs")), Flag(Field(detection, "jump")), Flag(Field(detection, "capExceeded")), frame, {}, accounting, {} };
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
			if (!previous || score(sample) > score(*previous)) {
				sample.engineUpdate = engineUpdate;
				if (sample.engineUpdate.dump().size() > 128 * 1024) {
					const auto& stacks = Field(engineUpdate, "sampledStacks");
					sample.engineUpdate = { { "threadId", Field(engineUpdate, "threadId") }, { "startQpc", Field(engineUpdate, "startQpc") }, { "endQpc", Field(engineUpdate, "endQpc") },
						{ "sampledStacks", { { "state", "report_details_omitted_see_jsonl" }, { "samplesWithStacks", Field(stacks, "samplesWithStacks") }, { "sampleCount", Field(stacks, "sampleCount") } } } };
				}
				previous = std::move(sample);
			}
		}
		void Passes(Incident& incident, const Json& frame, double qpc)
		{
			const auto& runtime = Field(frame, "runtimeDetail");
			const auto& shaders = Field(runtime, "shaderPreparation");
			const auto elapsed = Number(Field(shaders, "elapsedMs"));
			if (Flag(Field(runtime, "available")) && Field(runtime, "frame").is_number_integer() && Field(runtime, "frame") == Field(frame, "engineFrame") &&
				Identity(Field(shaders, "requests")) > 0 && elapsed && *elapsed > incident.shaderPreparationScore) {
				incident.shaderPreparationScore = *elapsed;
				incident.shaderPreparation = { { "frame", Field(frame, "engineFrame") }, { "qpc", qpc }, { "work", shaders } };
				auto& retained = incident.shaderPreparation["work"]["requestsDetail"];
				if (retained.is_array()) {
					std::stable_sort(retained.begin(), retained.end(), [](const Json& a, const Json& b) {
						return Number(Field(a, "elapsedMs")).value_or(0) > Number(Field(b, "elapsedMs")).value_or(0);
					});
					if (retained.size() > 8)
						retained.erase(retained.begin() + 8, retained.end());
				}
				if (incident.shaderPreparation.dump().size() > 128 * 1024)
					incident.shaderPreparation = { { "frame", Field(frame, "engineFrame") }, { "omitted", "Shader preparation exceeds the HTML limit; inspect the JSONL for this frame." } };
			}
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
						{ "initialBatchesDetail", Field(frame, "initialBatchesDetail") }, { "cubemapDetail", Field(frame, "cubemapDetail") }, { "skylightingDetail", Field(frame, "skylightingDetail") }, { "culling", Field(frame, "culling") }, { "grassUploads", Field(frame, "grassUploads") }, { "runtimeDetail", Field(frame, "runtimeDetail") } };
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
						AddSample(model, incident, 4, Field(update, "elapsedMs"), Field(update, "detection"), Number(Field(update, "endQpc")).value_or(qpc), Identity(Field(update, "endFrame")), Field(update, "cpuAccounting"), nullptr, update);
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
		Journal::Read(input, [&](const Json& record) {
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
			else if (kind == "shader_job")
				ShaderJob(model, record);
			else if (kind == "external_gpu")
				ExternalGpu(model, record);
			else if (kind == "engine_update_unclassified")
				++model.unclassifiedUpdates;
			else if (kind == "stop")
				model.footer = record;
			else
				throw std::runtime_error("Unexpected journal record kind."); }, stop);
		if (model.footer.is_null())
			throw std::runtime_error("Journal is incomplete; the JSONL remains available.");
		return model;
	}
}
