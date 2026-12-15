#include "Diagnostics/ProfilerJournalWriter.h"
#include "Diagnostics/ProfilerReport.h"
#include <iostream>
#include <limits>
#include <stdexcept>

namespace J = CSX::ProfilerRecording::Journal;
namespace R = CSX::ProfilerRecording::Report;
using Json = nlohmann::json;
namespace
{
	constexpr uint64_t GiB = 1024ull * 1024 * 1024;
	void Check(bool value, const char* message)
	{
		if (!value)
			throw std::runtime_error(message);
	}
	template <class F>
	void Reject(F operation, const char* message)
	{
		try {
			operation();
		} catch (const std::exception&) {
			return;
		}
		throw std::runtime_error(message);
	}
	Json Header() { return { { "kind", "start" }, { "schema", "csx-profiler-incidents-v3" }, { "qpcFrequency", 1000 }, { "processId", 42 } }; }
	Json Footer(const char* reason) { return { { "kind", "stop" }, { "reason", reason }, { "failure", nullptr } }; }
	Json Record(unsigned ordinal, size_t bytes = 8192)
	{
		return { { "kind", "frame" }, { "ordinal", ordinal }, { "engineFrame", ordinal }, { "qpc", ordinal * 100 },
			{ "eligible", true }, { "detected", false }, { "payload", std::string(bytes, 'x') } };
	}
	std::vector<Json> Read(const std::filesystem::path& path)
	{
		std::ifstream input(path, std::ios::binary);
		std::vector<Json> records;
		J::Read(input, [&](Json record) { records.push_back(std::move(record)); });
		return records;
	}
	void Continuation(const std::filesystem::path& directory)
	{
		unsigned probes = 0;
		J::Writer writer({ 256 * 1024, 8, 5 * GiB }, [&](const auto&) { ++probes; return 20 * GiB; });
		Check(probes == 0, "inactive writer probed disk");
		const auto path = directory / "walk.jsonl";
		writer.Open(path);
		writer.Begin(Header());
		for (unsigned i = 1; i <= 70; ++i) Check(writer.Append(Record(i), Footer), "rollover stopped recording");
		writer.Finish(Footer("requested"));
		const auto status = writer.Status();
		Check(status.completedParts >= 3 && status.completedParts == status.part && !status.stopReason && !status.rejectedRecords, "continuation status is incomplete");
		unsigned ordinal = 1;
		uint64_t total = 0;
		for (uint32_t part = 1; part <= status.part; ++part) {
			const auto current = J::PartPath(path, part);
			const auto size = std::filesystem::file_size(current);
			Check(size <= 256 * 1024, "part exceeded hard byte limit");
			total += size;
			const auto records = Read(current);
			Check(records.front()["kind"] == "start" && records.back()["kind"] == "stop", "part not independently finalized");
			Check(records.front()["part"]["number"] == part && records.front()["processId"] == 42, "part lost session identity");
			Check(records.back()["reason"] == (part == status.part ? "requested" : "continued"), "continuation mistaken for session stop");
			Check(records.back()["part"]["frameRecords"] == records.size() - 2, "part record count is incorrect");
			Check(records.back()["part"]["recordCountScope"] == "this_part" && records.back()["part"]["rejectedRecordsScope"] == "session_cumulative", "local and cumulative counters are ambiguous");
			for (size_t i = 1; i + 1 < records.size(); ++i) Check(records[i]["ordinal"] == ordinal++, "rollover dropped, duplicated or reordered a record");
			std::ifstream input(current, std::ios::binary);
			const auto html = R::Html(R::Read(input));
			Check(html.find("Recording part " + std::to_string(part)) != std::string::npos, "HTML lost part identity");
			if (part < status.part)
				Check(html.find("./walk-part" + std::to_string(part + 1) + ".html") != std::string::npos, "HTML lost next-part link");
		}
		Check(ordinal == 71 && total == status.bytes, "session total or records changed across parts");
		Check(probes < 15, "disk probe ran for every record");
	}
	void StorageStops(const std::filesystem::path& directory)
	{
		J::StorageLimits limits{ 256 * 1024, 2, 5 * GiB };
		for (const bool lowSpace : { false, true }) {
			uint64_t available = 20 * GiB;
			J::Writer writer(limits, [&](const auto&) { return available; });
			const auto path = directory / (lowSpace ? "space.jsonl" : "limit.jsonl");
			writer.Open(path);
			writer.Begin(Header());
			Check(writer.Append(Record(1, 120 * 1024), Footer), "first record rejected");
			if (lowSpace)
				available = 5 * GiB - 1;
			else
				Check(writer.Append(Record(2, 120 * 1024), Footer), "second part rejected");
			Check(!writer.Append(Record(3, 120 * 1024), Footer), "storage limit ignored");
			Check(!writer.Append(Record(4), Footer), "blocked recording resumed writing");
			const auto status = writer.Status();
			Check(std::string(status.stopReason) == (lowSpace ? "disk_space_reserve" : "session_size_limit"), "wrong storage stop reason");
			writer.Finish(Footer(status.stopReason));
			const auto saved = Read(J::PartPath(path, status.part));
			Check(saved.back()["part"]["rejectedRecords"] == 2 && saved.back()["part"]["recordingContinues"] == false, "unsaved tail was hidden");
			Check(writer.Status().completedParts == status.part && !std::filesystem::exists(J::PartPath(path, status.part + 1)), "storage stop created another part or failed to close");
			available = 5 * GiB + 100;
			Check(writer.AllowsReport(100) && !writer.AllowsReport(101), "HTML bypassed free-space reserve");
		}
	}
	void PeriodicSpace(const std::filesystem::path& directory)
	{
		unsigned probes = 0;
		uint64_t available = 20 * GiB;
		J::Writer writer({ 16 * 1024 * 1024, 2, 5 * GiB }, [&](const auto&) { ++probes; return available; });
		writer.Open(directory / "periodic.jsonl");
		writer.Begin(Header());
		const auto before = probes;
		available = 5 * GiB - 1;
		unsigned saved = 0;
		while (writer.Append(Record(++saved, 512 * 1024), Footer)) Check(saved < 10, "free space never rechecked within a part");
		Check(probes == before + 1 && saved <= 9, "periodic disk budget exceeded");
		writer.Finish(Footer(writer.Status().stopReason));
	}
	void Failures(const std::filesystem::path& directory)
	{
		const J::StorageLimits limits{ 256 * 1024, 2, 5 * GiB };
		const auto path = directory / "collision.jsonl";
		const auto next = J::PartPath(path, 2);
		{
			std::ofstream sentinel(next);
			sentinel << "preserved";
		}
		J::Writer writer(limits, [](const auto&) { return 20 * GiB; });
		writer.Open(path);
		writer.Begin(Header());
		Check(writer.Append(Record(1, 120 * 1024), Footer), "collision fixture failed");
		Check(!writer.Append(Record(2, 120 * 1024), Footer), "existing continuation file was replaced");
		Check(std::string(writer.Status().stopReason) == "continuation_open_failed" && !writer.Status().error.empty(), "continuation failure was swallowed");
		writer.Finish(Footer(writer.Status().stopReason));
		Check(std::filesystem::file_size(next) == 9 && Read(path).back()["kind"] == "stop", "collision damaged existing evidence or footer");
		Reject([&] { writer.Open(next); }, "existing first file was replaced");
		Check(std::filesystem::file_size(next) == 9, "first-file collision changed bytes");
		J::Writer unknown(limits, [](const auto&) { return std::numeric_limits<uint64_t>::max(); });
		Reject([&] { unknown.Open(directory / "unknown.jsonl"); }, "unknown disk space was treated as unlimited");
		Check(!std::filesystem::exists(directory / "unknown.jsonl"), "failed disk admission created a file");
		J::Writer failed(limits, [](const auto&) -> uint64_t { throw std::runtime_error("disk unavailable"); });
		Reject([&] { failed.Open(directory / "failed.jsonl"); }, "disk query failure was ignored");
		Check(failed.Status().error == "disk unavailable", "disk query error lost");
		bool failedQuery = false;
		J::Writer interrupted(limits, [&](const auto&) {
			if (failedQuery)
				throw std::runtime_error("disk disconnected");
			return 20 * GiB;
		});
		const auto interruptedPath = directory / "interrupted.jsonl";
		interrupted.Open(interruptedPath);
		interrupted.Begin(Header());
		Check(interrupted.Append(Record(1, 120 * 1024), Footer), "disk interruption fixture failed");
		failedQuery = true;
		Check(!interrupted.Append(Record(2, 120 * 1024), Footer), "failed space query continued writing");
		interrupted.Finish(Footer(interrupted.Status().stopReason));
		Check(Read(interruptedPath).back()["reason"] == "disk_space_check_failed" && interrupted.Status().error == "disk disconnected", "disk query failure lost the valid footer or error");
		for (const auto bytes : { limits.partBytes, uint64_t(J::kMaximumLine) }) {
			J::Writer oversized(limits, [](const auto&) { return 20 * GiB; });
			const auto oversizedPath = directory / ("oversized-" + std::to_string(bytes) + ".jsonl");
			oversized.Open(oversizedPath);
			oversized.Begin(Header());
			Check(oversized.Append(Record(1), Footer), "oversized record fixture failed");
			Check(!oversized.Append(Record(2, bytes), Footer), "unreadable JSONL record was accepted");
			Check(std::string(oversized.Status().stopReason) == "record_size_limit" && !oversized.Status().error.empty(), "oversized record lost its storage stop reason");
			oversized.Finish(Footer(oversized.Status().stopReason));
			Check(oversized.Status().completedParts == 1 && !std::filesystem::exists(J::PartPath(oversizedPath, 2)), "oversized record created another part or lost finalization");
			const auto records = Read(oversizedPath);
			Check(records.size() == 3 && records[1]["ordinal"] == 1 && records.back()["part"]["rejectedRecords"] == 1, "oversized record damaged saved data or hid the loss");
		}
	}
	void Links()
	{
		R::Model model;
		model.header = Header();
		model.frequency = model.header.at("qpcFrequency").get<double>();
		model.header["part"] = { { "number", 2 }, { "previousFile", "walk #1%.jsonl" } };
		model.footer = Footer("requested");
		Check(R::Html(model).find("./walk%20%231%25.html") != std::string::npos, "part filename was not URL encoded");
		for (const auto* hostile : { "../outside.jsonl", "https://example.org/x.jsonl", "C:\\x.jsonl", "\" onmouseover=\"x.jsonl" }) {
			model.header["part"]["previousFile"] = hostile;
			Check(R::Html(model).find(">Previous part</a>") == std::string::npos, "untrusted part path became a navigable link");
		}
	}
	void ExactLineLimit(const std::filesystem::path& directory)
	{
		auto record = Record(1, 0);
		record["payload"] = std::string(J::kMaximumLine - record.dump().size(), 'x');
		Check(record.dump().size() == J::kMaximumLine, "line boundary fixture has the wrong size");
		const auto path = directory / "exact-line-limit.jsonl";
		J::Writer writer({}, [](const auto&) { return 20 * GiB; });
		writer.Open(path);
		writer.Begin(Header());
		Check(writer.Append(record, Footer), "readable maximum-sized record was rejected");
		record["payload"].get_ref<std::string&>() += 'x';
		Check(!writer.Append(record, Footer), "record one byte beyond the line limit was accepted");
		writer.Finish(Footer(writer.Status().stopReason));
		const auto records = Read(path);
		Check(records.size() == 3 && records[1].dump().size() == J::kMaximumLine, "line limit differs between recording and reading");
	}
}

int main()
{
	try {
		const auto directory = std::filesystem::temp_directory_path() / ("csx-journal-writer-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
		std::filesystem::create_directory(directory);
		Continuation(directory);
		StorageStops(directory);
		PeriodicSpace(directory);
		Failures(directory);
		ExactLineLimit(directory);
		Links();
		for (const auto& entry : std::filesystem::directory_iterator(directory)) std::filesystem::remove(entry.path());
		std::filesystem::remove(directory);
		std::cout << "Journal continuation, disk bounds, preservation and report links passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
