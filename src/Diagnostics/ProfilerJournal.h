#pragma once

#include <cstring>
#include <istream>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <stop_token>
#include <utility>
#include <vector>

namespace CSX::ProfilerRecording::Journal
{
	inline constexpr std::size_t kMaximumLine = 2 * 1024 * 1024, kMaximumBytes = 256 * 1024 * 1024;
	/** Read complete bounded JSON records; callers own schema and finalization policy. */
	template <class Callback>
	void Read(std::istream& input, Callback&& callback, std::stop_token stop = {})
	{
		std::vector<char> line(kMaximumLine + 1);
		std::size_t bytes = 0;
		while (input.good()) {
			if (stop.stop_requested())
				throw std::runtime_error("Journal reading cancelled during shutdown.");
			input.getline(line.data(), static_cast<std::streamsize>(line.size()));
			if (input.bad() || (input.fail() && !input.eof()))
				throw std::runtime_error("Journal line exceeds report limits or cannot be read.");
			if (!input.gcount())
				break;
			bytes += static_cast<std::size_t>(input.gcount());
			if (bytes > kMaximumBytes)
				throw std::runtime_error("Journal exceeds the 256 MiB report limit.");
			const auto length = static_cast<std::size_t>(input.gcount()) - (input.eof() ? 0 : 1);
			if (std::memchr(line.data(), '\0', length))
				throw std::runtime_error("Journal contains an unescaped NUL byte.");
			auto record = nlohmann::json::parse(line.data(), line.data() + length);
			if (!record.is_object())
				throw std::runtime_error("Journal record must be an object.");
			callback(std::move(record));
		}
		if (input.bad() || (input.fail() && !input.eof()))
			throw std::runtime_error("Journal cannot be read.");
	}
}
