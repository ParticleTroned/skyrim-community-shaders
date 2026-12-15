#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <vector>

namespace ProfilerStacks
{
	using Json = nlohmann::json;
	inline constexpr std::size_t kSampleBins = 128;
	/** Reject negative, fractional and overflowing identities before narrowing. */
	template <class T>
	T Identity(const Json& value)
	{
		if (!value.is_number_integer() || (value.is_number_integer() && !value.is_number_unsigned() && value.get<std::int64_t>() <= 0))
			throw std::runtime_error("Identity must be a positive integer");
		const auto number = value.get<std::uint64_t>();
		if (!number || number > static_cast<std::uint64_t>(std::numeric_limits<T>::max()))
			throw std::runtime_error("Identity exceeds its supported range");
		return static_cast<T>(number);
	}
	struct Sample
	{
		std::uint64_t instruction{};
		std::vector<std::vector<std::uint64_t>> stacks;
	};
	struct Window
	{
		std::int64_t start{}, end{};
		std::uint32_t thread{};
		std::map<std::int64_t, Sample> samples;
		std::array<std::optional<std::int64_t>, kSampleBins> bins{};
		std::uint32_t omittedSamples{}, omittedStacks{};
	};
	/** Exact QPC/thread joins; CPU samples never stand in for blocked-time stacks. */
	class Correlation
	{
	public:
		static constexpr std::size_t kMaximumWindows = 1024, kMaximumSamples = kSampleBins, kMaximumDepth = 192;
		std::vector<Window> windows;
		std::uint32_t process{};
		std::uint64_t frequency{}, malformedEvents{}, unsupportedStackEvents{};
		/** UTC-derived bounds describe trace overlap, not loss-free sampling coverage. */
		void SetTraceRange(std::int64_t anchorQpc, std::uint64_t anchorUtc, std::uint64_t startUtc, std::uint64_t endUtc)
		{
			if (anchorQpc <= 0 || !anchorUtc || !startUtc || endUtc <= startUtc || !frequency)
				throw std::runtime_error("Invalid trace clock interval");
			const auto ticks = [&](std::uint64_t utc) { return anchorQpc + (static_cast<long double>(utc) - anchorUtc) * frequency / 10000000.0L; };
			traceStart = ticks(startUtc);
			traceEnd = ticks(endUtc);
			if (std::none_of(windows.begin(), windows.end(), [&](const auto& window) { return window.start < *traceEnd && window.end > *traceStart; }))
				throw std::runtime_error("ETL and recording wall-clock intervals do not overlap");
		}
		[[nodiscard]] const char* TraceCoverage(const Window& window) const noexcept
		{
			if (!traceStart || !traceEnd)
				return "trace_range_unavailable";
			if (window.start >= *traceEnd || window.end <= *traceStart)
				return "outside_trace_range";
			return window.start >= *traceStart && window.end <= *traceEnd ? "within_trace_range" : "partial_overlap";
		}
		void Add(std::int64_t start, std::int64_t end, std::uint32_t thread)
		{
			if (start <= 0 || end <= start || !thread)
				throw std::runtime_error("Invalid engine-update identity or QPC span");
			if (std::any_of(windows.begin(), windows.end(), [&](const auto& w) { return w.start == start && w.end == end && w.thread == thread; }))
				return;
			if (windows.size() == kMaximumWindows)
				throw std::runtime_error("Too many engine-update windows; raise the minimum-update-ms argument");
			windows.push_back({ start, end, thread });
			auto& entries = index[thread];
			auto position = entries.insert(std::upper_bound(entries.begin(), entries.end(), start,
											   [](auto value, const auto& entry) { return value < entry.start; }),
				{ start, end, windows.size() - 1 });
			for (; position != entries.end(); ++position)
				position->maximumEnd = std::max(windows[position->window].end, position == entries.begin() ? 0 : (position - 1)->maximumEnd);
		}
		void Profile(std::int64_t qpc, std::uint32_t thread, std::uint64_t instruction)
		{
			Visit(qpc, thread, [&](auto& window) {
				if (window.samples.contains(qpc))
					return;
				const auto bin = std::min(kMaximumSamples - 1, static_cast<std::size_t>(
																   static_cast<long double>(qpc - window.start) * kMaximumSamples / (window.end - window.start)));
				auto& selected = window.bins[bin];
				if (selected) {
					++window.omittedSamples;
					if (*selected < qpc)
						return;
					window.samples.erase(*selected);
				}
				selected = qpc;
				window.samples.emplace(qpc, Sample{ instruction });
			});
		}
		void Stack(std::int64_t qpc, std::uint32_t pid, std::uint32_t thread, std::vector<std::uint64_t> addresses)
		{
			if (pid != process)
				return;
			if (addresses.empty() || addresses.size() > kMaximumDepth) {
				++malformedEvents;
				return;
			}
			Visit(qpc, thread, [&](auto& window) {
				const auto found = window.samples.find(qpc);
				if (found == window.samples.end())
					return;
				auto& stacks = found->second.stacks;
				if (std::find(stacks.begin(), stacks.end(), addresses) != stacks.end())
					return;
				if (stacks.size() == 2)
					++window.omittedStacks;
				else
					stacks.push_back(addresses);
			});
		}
		Json Result(const Window& window) const
		{
			Json samples = Json::array();
			std::size_t matched = 0;
			for (const auto& [qpc, sample] : window.samples) {
				matched += !sample.stacks.empty();
				samples.push_back({ { "qpc", qpc }, { "instructionPointer", sample.instruction }, { "stackFragments", sample.stacks }, { "processIdentityConfirmed", !sample.stacks.empty() } });
			}
			return { { "state", matched ? "matched_samples" : "no_matching_stacks" }, { "processId", process }, { "threadId", window.thread },
				{ "traceTimeRangeCoverage", TraceCoverage(window) }, { "sampleSelection", "Earliest sample in each of 128 equal-duration bins across the complete update; counts are bounded attribution evidence, not a statistical CPU profile." },
				{ "startQpc", window.start }, { "endQpc", window.end }, { "sampleCount", window.samples.size() }, { "samplesWithStacks", matched },
				{ "omittedSamples", window.omittedSamples }, { "omittedStackFragments", window.omittedStacks }, { "samples", std::move(samples) },
				{ "coverage", "SampledProfile events joined to StackWalk by original raw QPC, process and thread. Unmatched thread-only samples have unconfirmed process identity. Half-open engine-update interval. Stack fragments are retained separately; no guessed concatenation or symbol names. Samples measure observed CPU execution, not time blocked. Missing samples do not prove waiting; use the original trace's CSwitch/ReadyThread evidence. Addresses require symbols from the recorded build." } };
		}

	private:
		struct Entry
		{
			std::int64_t start, maximumEnd;
			std::size_t window;
		};
		std::map<std::uint32_t, std::vector<Entry>> index;
		std::optional<long double> traceStart, traceEnd;
		template <class Callback>
		void Visit(std::int64_t qpc, std::uint32_t thread, Callback&& callback)
		{
			const auto found = index.find(thread);
			if (found == index.end())
				return;
			const auto& entries = found->second;
			auto position = std::upper_bound(entries.begin(), entries.end(), qpc,
				[](auto value, const auto& entry) { return value < entry.start; });
			while (position != entries.begin()) {
				--position;
				if (position->maximumEnd <= qpc)
					break;
				auto& window = windows[position->window];
				if (qpc < window.end)
					callback(window);
			}
		}
	};
}
