#include "Diagnostics/ProfilerJournalWriter.h"
#include "Utils/StringUtils.h"
#include <algorithm>
#include <limits>

namespace CSX::ProfilerRecording::Journal
{
	Writer::Writer(StorageLimits limits, SpaceReader spaceReader) : limits(limits), spaceReader(std::move(spaceReader))
	{
		if (limits.partBytes <= 2 * kFooterReserve || limits.partBytes > kMaximumBytes || !limits.parts || limits.parts > kMaximumParts)
			throw std::invalid_argument("Invalid stutter recording storage limits");
		if (!this->spaceReader)
			this->spaceReader = [](const std::filesystem::path& directory) { return std::filesystem::space(directory).available; };
	}

	void Writer::Publish()
	{
		std::lock_guard lock(statusMutex);
		published = state;
	}

	WriterStatus Writer::Status() const
	{
		std::lock_guard lock(statusMutex);
		return published;
	}

	bool Writer::Block(const char* reason, std::string error)
	{
		state.stopReason = reason;
		state.error = std::move(error);
		Publish();
		return false;
	}

	bool Writer::CheckSpace(uint64_t bytes, bool force)
	{
		const auto now = std::chrono::steady_clock::now();
		const auto unchecked = state.bytes - checkedBytes;
		if (force || unchecked >= kSpaceCheckBytes || bytes >= kSpaceCheckBytes - unchecked || now >= nextSpaceCheck) {
			try {
				available = spaceReader(first.parent_path().empty() ? std::filesystem::path(".") : first.parent_path());
				if (available == std::numeric_limits<uint64_t>::max())
					throw std::runtime_error("Available disk space is unknown");
			} catch (const std::exception& error) {
				return Block("disk_space_check_failed", error.what());
			}
			checkedBytes = state.bytes;
			nextSpaceCheck = now + std::chrono::seconds(2);
		}
		return available >= limits.minimumFreeBytes && available - limits.minimumFreeBytes >= bytes + kFooterReserve ? true : Block("disk_space_reserve");
	}

	bool Writer::AllowsReport(uint64_t bytes) const
	{
		const auto free = spaceReader(first.parent_path().empty() ? std::filesystem::path(".") : first.parent_path());
		return free != std::numeric_limits<uint64_t>::max() && free >= limits.minimumFreeBytes && free - limits.minimumFreeBytes >= bytes;
	}

	void Writer::Open(const std::filesystem::path& destination)
	{
		Close();
		first = destination;
		state = {};
		header = nullptr;
		records = frameRecords = shaderEvents = 0;
		available = checkedBytes = 0;
		nextSpaceCheck = {};
		Publish();
		if (!CheckSpace(kFooterReserve, true))
			throw std::runtime_error(state.error.empty() ? "Stutter recording cannot start: free-space reserve would be crossed" : state.error);
		output.clear();
		output.exceptions(std::ios::failbit | std::ios::badbit);
		output.open(first, std::ios::out | std::ios::binary | std::ios::noreplace);
		state.part = 1;
		Publish();
	}

	std::string Writer::Line(const Json& record)
	{
		auto line = record.dump(-1, ' ', false, Json::error_handler_t::replace);
		line += '\n';
		return line;
	}

	Writer::Json Writer::Header(uint32_t part) const
	{
		auto result = header;
		result["part"] = { { "number", part }, { "sessionFile", Util::PathToUtf8(first.filename()) },
			{ "previousFile", part > 1 ? Json(Util::PathToUtf8(PartPath(first, part - 1).filename())) : Json(nullptr) },
			{ "maximumParts", limits.parts }, { "maximumSessionBytes", limits.partBytes * limits.parts }, { "minimumFreeBytes", limits.minimumFreeBytes },
			{ "footerCounterScope", "session_cumulative" }, { "continuity", "Frame ordinals, incident IDs, clocks, shader job IDs and detection baselines continue across parts. Events for one incident or shader job can span files." } };
		result["maximumBytes"] = limits.partBytes;
		return result;
	}

	void Writer::Begin(Json value)
	{
		header = std::move(value);
		const auto line = Line(Header(1));
		if (line.size() > kMaximumLine + 1)
			throw std::runtime_error("Stutter header exceeds the JSONL line limit");
		if (line.size() + kFooterReserve >= limits.partBytes)
			throw std::runtime_error("Stutter header leaves no room for recording data");
		if (!CheckSpace(line.size(), true))
			throw std::runtime_error(state.error.empty() ? "Stutter recording cannot write its header within the disk reserve" : state.error);
		WriteLine(line);
		Publish();
	}

	void Writer::WriteLine(const std::string& line)
	{
		output.write(line.data(), static_cast<std::streamsize>(line.size()));
		state.partBytes += line.size();
		state.bytes += line.size();
		available -= std::min<uint64_t>(available, line.size());
	}

	Writer::Json Writer::Seal(Json footer, bool continues) const
	{
		footer["part"] = { { "number", state.part }, { "records", records }, { "frameRecords", frameRecords }, { "shaderEvents", shaderEvents },
			{ "recordingContinues", continues }, { "nextFile", continues ? Json(Util::PathToUtf8(PartPath(first, state.part + 1).filename())) : Json(nullptr) },
			{ "recordCountScope", "this_part" }, { "rejectedRecords", state.rejectedRecords }, { "rejectedRecordsScope", "session_cumulative" } };
		return footer;
	}

	void Writer::FinishPart(Json footer, bool continues)
	{
		const auto line = Line(Seal(std::move(footer), continues));
		if (line.size() > kFooterReserve || state.partBytes + line.size() > limits.partBytes)
			throw std::runtime_error("Stutter footer exceeds its reserved space");
		WriteLine(line);
		output.flush();
		output.close();
		++state.completedParts;
		Publish();
	}

	bool Writer::Rotate(const std::string& line, const Footer& footer)
	{
		if (state.part == limits.parts)
			return Block("session_size_limit");
		const auto nextHeader = Line(Header(state.part + 1));
		if (nextHeader.size() > kMaximumLine + 1 || nextHeader.size() + line.size() + kFooterReserve > limits.partBytes)
			return Block("record_size_limit", "Stutter record cannot fit in a recording part");
		if (!CheckSpace(nextHeader.size() + line.size() + kFooterReserve, true))
			return false;
		std::ofstream next;
		next.exceptions(std::ios::failbit | std::ios::badbit);
		try {
			next.open(PartPath(first, state.part + 1), std::ios::out | std::ios::binary | std::ios::noreplace);
		} catch (const std::exception& error) {
			return Block("continuation_open_failed", error.what());
		}
		FinishPart(footer("continued"), true);
		output = std::move(next);
		++state.part;
		state.partBytes = 0;
		records = frameRecords = shaderEvents = 0;
		Publish();
		WriteLine(nextHeader);
		return true;
	}

	bool Writer::Append(const Json& record, const Footer& footer)
	{
		if (!state.stopReason) {
			const auto line = Line(record);
			if (line.size() > kMaximumLine + 1)
				Block("record_size_limit", "Stutter record exceeds the JSONL line limit");
			else if ((state.partBytes + line.size() + kFooterReserve <= limits.partBytes || Rotate(line, footer)) && CheckSpace(line.size(), false)) {
				WriteLine(line);
				++records;
				frameRecords += record.value("kind", "") == "frame";
				shaderEvents += record.value("kind", "") == "shader_job";
				Publish();
				return true;
			}
		}
		++state.rejectedRecords;
		Publish();
		return false;
	}

	void Writer::Finish(Json footer) { FinishPart(std::move(footer), false); }
	void Writer::Close() noexcept
	{
		output.exceptions(std::ios::goodbit);
		if (output.is_open())
			output.close();
	}
}
