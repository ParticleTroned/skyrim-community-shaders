#pragma once

#include "Diagnostics/ProfilerJournal.h"
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>

namespace CSX::ProfilerRecording::Journal
{
	inline constexpr uint32_t kMaximumParts = 8;
	inline constexpr uint64_t kMinimumFreeBytes = 5ull * 1024 * 1024 * 1024;
	inline constexpr uint64_t kFooterReserve = 64 * 1024, kSpaceCheckBytes = 4 * 1024 * 1024;
	struct StorageLimits
	{
		uint64_t partBytes = kMaximumBytes;
		uint32_t parts = kMaximumParts;
		uint64_t minimumFreeBytes = kMinimumFreeBytes;
	};
	struct WriterStatus
	{
		uint32_t part = 0, completedParts = 0;
		uint64_t partBytes = 0, bytes = 0, rejectedRecords = 0;
		const char* stopReason = nullptr;
		std::string error;
	};
	/** Keep the original first filename; continuation names stay in its directory. */
	inline std::filesystem::path PartPath(const std::filesystem::path& first, uint32_t part)
	{
		if (part == 1)
			return first;
		auto name = first.stem();
		name += "-part" + std::to_string(part);
		name += first.extension();
		return first.parent_path() / name;
	}

	/** Worker-owned bounded parts; only Status may be called concurrently. No automatic deletion. */
	class Writer
	{
	public:
		using Json = nlohmann::json;
		using SpaceReader = std::function<uint64_t(const std::filesystem::path&)>;
		using Footer = std::function<Json(const char*)>;
		explicit Writer(StorageLimits limits = {}, SpaceReader spaceReader = {});
		void Open(const std::filesystem::path& destination);
		void Begin(Json header);
		/** Return false after a controlled storage stop; count every rejected record. */
		bool Append(const Json& record, const Footer& footer);
		void Finish(Json footer);
		void Close() noexcept;
		WriterStatus Status() const;
		StorageLimits Limits() const noexcept { return limits; }
		/** Fresh disk check for deferred HTML writes, using the same free-space reserve. */
		bool AllowsReport(uint64_t bytes) const;

	private:
		Json Header(uint32_t part) const;
		Json Seal(Json footer, bool continues) const;
		bool CheckSpace(uint64_t bytes, bool force);
		bool Rotate(const std::string& line, const Footer& footer);
		bool Block(const char* reason, std::string error = {});
		void WriteLine(const std::string& line);
		void FinishPart(Json footer, bool continues);
		void Publish();
		static std::string Line(const Json& record);
		StorageLimits limits;
		SpaceReader spaceReader;
		std::filesystem::path first;
		std::ofstream output;
		Json header;
		WriterStatus state;
		uint64_t records = 0, frameRecords = 0, shaderEvents = 0;
		uint64_t available = 0, checkedBytes = 0;
		std::chrono::steady_clock::time_point nextSpaceCheck{};
		mutable std::mutex statusMutex;
		WriterStatus published;
	};
}
