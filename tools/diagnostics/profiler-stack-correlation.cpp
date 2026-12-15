#include "Diagnostics/ProfilerJournal.h"
#include "Diagnostics/ProfilerReport.h"
#include "ProfilerStackTrace.h"
#include <Windows.h>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>

namespace
{
	using namespace ProfilerStacks;
	namespace JournalFormat = CSX::ProfilerRecording::Journal;
	using InputLease = std::unique_ptr<void, decltype(&CloseHandle)>;
	InputLease OpenSavedInput(const std::filesystem::path& path)
	{
		if (!std::filesystem::is_regular_file(path))
			throw std::runtime_error("Input must be a saved regular file");
		const auto handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (handle == INVALID_HANDLE_VALUE)
			throw std::runtime_error("Cannot hold saved input unchanged: " + std::to_string(GetLastError()));
		return InputLease(handle, &CloseHandle);
	}
	template <class Function>
	void Journal(const std::filesystem::path& path, Function&& function)
	{
		std::ifstream input(path, std::ios::binary);
		if (!input)
			throw std::runtime_error("Cannot open recording");
		JournalFormat::Read(input, std::forward<Function>(function));
	}
	void Run(const std::filesystem::path& recording, const std::filesystem::path& etl, const std::filesystem::path& output, double minimum)
	{
		const auto htmlPath = std::filesystem::path(output).replace_extension("html");
		if (std::filesystem::exists(output) || std::filesystem::exists(htmlPath) || output == htmlPath)
			throw std::runtime_error("Choose new JSONL and HTML output paths");
		const auto recordingLease = OpenSavedInput(recording);
		const auto traceLease = OpenSavedInput(etl);
		Correlation correlation;
		bool header = false, finalized = false;
		std::int64_t anchorQpc = 0;
		std::uint64_t anchorUtc = 0;
		Journal(recording, [&](const Json& record) {
			const auto kind = record.at("kind").get<std::string>();
			if (!header) {
				if (kind != "start" || record.at("schema") != "csx-profiler-incidents-v3")
					throw std::runtime_error("Unsupported recording");
				correlation.process = Identity<std::uint32_t>(record.at("processId"));
				correlation.frequency = Identity<std::uint64_t>(record.at("qpcFrequency"));
				if (!correlation.process || !correlation.frequency)
					throw std::runtime_error("Recording lacks process/QPC identity");
				anchorQpc = Identity<std::int64_t>(record.at("clockAnchor").at("qpc"));
				anchorUtc = Identity<std::uint64_t>(record.at("clockAnchor").at("utcFileTime"));
				if (anchorQpc <= 0 || !anchorUtc)
					throw std::runtime_error("Recording lacks a clock anchor");
				header = true;
				return;
			}
			if (finalized || kind == "start")
				throw std::runtime_error("Invalid journal record order");
			if (kind != "frame" && kind != "stop" && kind != "engine_update_unclassified" && kind != "shader_job" && kind != "external_gpu")
				throw std::runtime_error("Unknown journal record kind");
			if (kind == "stop")
				finalized = true;
			if (kind != "frame" || !record.contains("engineUpdate") || !record["engineUpdate"].is_object())
				return;
			if (!record["engineUpdate"].at("updates").is_array())
				throw std::runtime_error("Engine updates must be an array");
			for (const auto& update : record["engineUpdate"].at("updates")) {
				if (update.value("eligible", Json{}) != true || !update.at("elapsedMs").is_number())
					continue;
				const auto elapsed = update["elapsedMs"].get<double>();
				if (std::isfinite(elapsed) && elapsed >= minimum)
					correlation.Add(Identity<std::int64_t>(update.at("startQpc")), Identity<std::int64_t>(update.at("endQpc")), Identity<std::uint32_t>(update.at("threadId")));
			}
		});
		if (correlation.windows.empty())
			throw std::runtime_error("No eligible engine updates meet the threshold");
		TraceReader reader{ correlation };
		reader.Run(etl, anchorQpc, anchorUtc);
		reader.stacks = true;
		reader.Run(etl, anchorQpc, anchorUtc);
		std::size_t retainedSamples = 0, matchedSamples = 0;
		for (const auto& window : correlation.windows)
			for (const auto& [qpc, sample] : window.samples) {
				++retainedSamples;
				matchedSamples += !sample.stacks.empty();
			}
		const auto traceName = etl.filename().u8string();
		Json health{ { "selectedUpdates", correlation.windows.size() }, { "retainedSamples", retainedSamples }, { "samplesWithStacks", matchedSamples }, { "minimumMs", minimum }, { "eventsLost", reader.eventsLost }, { "buffersLost", reader.buffersLost },
			{ "malformedEvents", correlation.malformedEvents }, { "unsupportedStackEvents", correlation.unsupportedStackEvents },
			{ "sourceFinalized", finalized }, { "sameSessionRequired", true }, { "sourceTrace", std::string(traceName.begin(), traceName.end()) },
			{ "traceStartUtcFileTime", reader.startUtc }, { "traceEndUtcFileTime", reader.endUtc } };
		std::ofstream saved(output, std::ios::binary | std::ios::noreplace);
		if (!saved)
			throw std::runtime_error("Cannot exclusively create correlated JSONL");
		saved.exceptions(std::ios::badbit | std::ios::failbit);
		if (!std::filesystem::is_regular_file(output))
			throw std::runtime_error("Output must be a regular file");
		std::size_t outputBytes = 0;
		Journal(recording, [&](Json record) {
			if (record.at("kind") == "start")
				record["sampledStackCorrelation"] = health;
			if (record.at("kind") == "frame" && record.contains("engineUpdate") && record["engineUpdate"].is_object()) {
				for (auto& update : record["engineUpdate"].at("updates")) {
					for (const auto& window : correlation.windows) {
						if (update.at("threadId") == window.thread && update.at("startQpc") == window.start && update.at("endQpc") == window.end) {
							update["sampledStacks"] = correlation.Result(window);
							break;
						}
					}
				}
			}
			const auto line = record.dump();
			if (line.size() > JournalFormat::kMaximumLine)
				throw std::runtime_error("Correlated record exceeds the report line limit; partial output retained");
			if (outputBytes + line.size() + 1 > 4 * JournalFormat::kMaximumBytes)
				throw std::runtime_error("Correlated journal exceeds 1 GiB; partial output retained");
			outputBytes += line.size() + 1;
			saved << line << '\n';
		});
		saved.close();
		health["outputBytes"] = outputBytes;
		health["htmlReportState"] = !finalized ? "source_incomplete" : outputBytes > JournalFormat::kMaximumBytes ? "journal_exceeds_html_limit" :
		                                                                                                            "ready";
		if (finalized && outputBytes <= JournalFormat::kMaximumBytes) {
			std::ifstream input(output, std::ios::binary);
			const auto report = CSX::ProfilerRecording::Report::Html(CSX::ProfilerRecording::Report::Read(input));
			std::ofstream html(htmlPath, std::ios::binary | std::ios::noreplace);
			html.exceptions(std::ios::badbit | std::ios::failbit);
			html << report;
			html.close();
		}
		std::cout << health.dump(2) << '\n';
	}
}

int wmain(int argc, wchar_t** argv)
try {
	if (argc != 5)
		throw std::runtime_error("Usage: profiler-stack-correlation recording.jsonl trace.etl new-output.jsonl minimum-update-ms");
	std::size_t consumed = 0;
	const std::wstring threshold(argv[4]);
	const double minimum = std::stod(threshold, &consumed);
	if (consumed != threshold.size() || !std::isfinite(minimum) || minimum < 1 || minimum > 10000)
		throw std::runtime_error("Threshold must be 1..10000 ms");
	Run(argv[1], argv[2], argv[3], minimum);
	return 0;
} catch (const std::exception& error) {
	std::cerr << error.what() << '\n';
	return 1;
}
