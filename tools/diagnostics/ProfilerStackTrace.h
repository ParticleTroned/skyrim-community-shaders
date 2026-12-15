#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#	define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#	define NOMINMAX
#endif
#include "ProfilerStackCorrelation.h"
#include <Windows.h>
#include <cstring>
#include <evntcons.h>
#include <evntrace.h>
#include <exception>
#include <filesystem>
#include <optional>
#include <string>

namespace ProfilerStacks
{
	constexpr GUID profileProvider{ 0xce1dbfb4, 0x137e, 0x4da6, { 0x87, 0xb0, 0x3f, 0x59, 0xaa, 0x10, 0x2c, 0xbc } };
	constexpr GUID stackProvider{ 0xdef2fe46, 0x7bd6, 0x4b80, { 0xbd, 0x94, 0xf5, 0x7f, 0xe2, 0x0d, 0x0c, 0xe3 } };
	struct TraceReader
	{
		Correlation& correlation;
		bool stacks = false;
		std::exception_ptr failure;
		std::uint64_t eventsLost{}, buffersLost{}, startUtc{}, endUtc{};
		std::size_t defaultPointerSize{};
		template <class T>
		static std::optional<T> Read(const EVENT_RECORD& event, std::size_t offset)
		{
			if (offset > event.UserDataLength || sizeof(T) > event.UserDataLength - offset || !event.UserData)
				return {};
			T value{};
			std::memcpy(&value, static_cast<const char*>(event.UserData) + offset, sizeof(T));
			return value;
		}
		static void WINAPI Event(EVENT_RECORD* event) noexcept
		{
			auto& reader = *static_cast<TraceReader*>(event->UserContext);
			if (reader.failure)
				return;
			try {
				reader.Observe(*event);
			} catch (...) {
				reader.failure = std::current_exception();
			}
		}
		static ULONG WINAPI Buffer(EVENT_TRACE_LOGFILEW* file) noexcept
		{
			return static_cast<TraceReader*>(file->Context)->failure ? FALSE : TRUE;
		}
		void Observe(const EVENT_RECORD& event)
		{
			const auto opcode = event.EventHeader.EventDescriptor.Opcode;
			const bool profile = !stacks && IsEqualGUID(event.EventHeader.ProviderId, profileProvider) && opcode == 46;
			const bool stack = stacks && IsEqualGUID(event.EventHeader.ProviderId, stackProvider);
			if (!profile && !stack)
				return;
			if (stack && opcode != 32) {
				++correlation.unsupportedStackEvents;
				return;
			}
			const auto width = event.EventHeader.Flags & (EVENT_HEADER_FLAG_32_BIT_HEADER | EVENT_HEADER_FLAG_64_BIT_HEADER);
			const std::size_t pointer = width == 0 ? defaultPointerSize : width == EVENT_HEADER_FLAG_32_BIT_HEADER ? 4 :
			                                                          width == EVENT_HEADER_FLAG_64_BIT_HEADER     ? 8 :
			                                                                                                         0;
			if (pointer != 4 && pointer != 8) {
				++correlation.malformedEvents;
				return;
			}
			if (profile) {
				const auto thread = Read<std::uint32_t>(event, pointer);
				const auto ip = pointer == 8 ? Read<std::uint64_t>(event, 0) : std::optional<std::uint64_t>(Read<std::uint32_t>(event, 0));
				if (!thread || !ip) {
					++correlation.malformedEvents;
					return;
				}
				correlation.Profile(event.EventHeader.TimeStamp.QuadPart, *thread, *ip);
			} else {
				const auto qpc = Read<std::int64_t>(event, 0);
				const auto pid = Read<std::uint32_t>(event, 8), thread = Read<std::uint32_t>(event, 12);
				if (!qpc || !pid || !thread || event.UserDataLength <= 16 || (event.UserDataLength - 16) % pointer) {
					++correlation.malformedEvents;
					return;
				}
				if (*pid != correlation.process)
					return;
				const auto count = (event.UserDataLength - 16) / pointer;
				if (count > Correlation::kMaximumDepth) {
					++correlation.malformedEvents;
					return;
				}
				std::vector<std::uint64_t> addresses;
				addresses.reserve(count);
				for (std::size_t i = 0; i < count; ++i) addresses.push_back(pointer == 8 ? *Read<std::uint64_t>(event, 16 + i * pointer) : *Read<std::uint32_t>(event, 16 + i * pointer));
				correlation.Stack(*qpc, *pid, *thread, std::move(addresses));
			}
		}
		void Run(const std::filesystem::path& path, std::int64_t anchorQpc, std::uint64_t anchorUtc)
		{
			auto name = path.wstring();
			EVENT_TRACE_LOGFILEW file{};
			file.LogFileName = name.data();
			file.Context = this;
			file.ProcessTraceMode = PROCESS_TRACE_MODE_EVENT_RECORD | PROCESS_TRACE_MODE_RAW_TIMESTAMP;
			file.EventRecordCallback = Event;
			file.BufferCallback = Buffer;
			auto trace = OpenTraceW(&file);
			if (trace == INVALID_PROCESSTRACE_HANDLE)
				throw std::runtime_error("OpenTrace failed: " + std::to_string(GetLastError()));
			struct Close
			{
				TRACEHANDLE value;
				~Close() { CloseTrace(value); }
			} close{ trace };
			if (file.LogfileHeader.ReservedFlags != 1 || file.LogfileHeader.PerfFreq.QuadPart <= 0 ||
				static_cast<std::uint64_t>(file.LogfileHeader.PerfFreq.QuadPart) != correlation.frequency)
				throw std::runtime_error("ETL clock must be raw QPC with the recording's frequency");
			eventsLost = file.LogfileHeader.EventsLost;
			buffersLost = file.LogfileHeader.BuffersLost;
			startUtc = static_cast<std::uint64_t>(file.LogfileHeader.StartTime.QuadPart);
			endUtc = static_cast<std::uint64_t>(file.LogfileHeader.EndTime.QuadPart);
			defaultPointerSize = file.LogfileHeader.PointerSize;
			if (defaultPointerSize != 4 && defaultPointerSize != 8)
				throw std::runtime_error("Unsupported ETL pointer size");
			correlation.SetTraceRange(anchorQpc, anchorUtc, startUtc, endUtc);
			const auto result = ProcessTrace(&trace, 1, nullptr, nullptr);
			if (failure)
				std::rethrow_exception(failure);
			if (result != ERROR_SUCCESS)
				throw std::runtime_error("ProcessTrace failed: " + std::to_string(result));
		}
	};
}
