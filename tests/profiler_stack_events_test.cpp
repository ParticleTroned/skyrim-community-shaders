#include "../tools/diagnostics/ProfilerStackTrace.h"
#include <iostream>

namespace
{
	void Check(bool value, const char* message)
	{
		if (!value)
			throw std::runtime_error(message);
	}
	template <class T>
	void Store(std::vector<unsigned char>& bytes, std::size_t offset, T value)
	{
		std::memcpy(bytes.data() + offset, &value, sizeof(value));
	}
}
int main()
try {
	using namespace ProfilerStacks;
	for (bool narrow : { false, true }) {
		Correlation c;
		c.process = 42;
		c.frequency = 10000;
		c.Add(100, 200, 7);
		TraceReader reader{ c };
		const unsigned pointer = narrow ? 4 : 8;
		std::vector<unsigned char> profile(pointer + 8);
		if (narrow)
			Store<std::uint32_t>(profile, 0, 123);
		else
			Store<std::uint64_t>(profile, 0, 123);
		Store<std::uint32_t>(profile, pointer, 7);
		EVENT_RECORD event{};
		event.EventHeader.ProviderId = profileProvider;
		event.EventHeader.EventDescriptor.Opcode = 46;
		event.EventHeader.TimeStamp.QuadPart = 150;
		event.EventHeader.Flags = narrow ? EVENT_HEADER_FLAG_32_BIT_HEADER : EVENT_HEADER_FLAG_64_BIT_HEADER;
		event.UserData = profile.data();
		event.UserDataLength = static_cast<USHORT>(profile.size());
		reader.Observe(event);
		reader.defaultPointerSize = pointer;
		event.EventHeader.Flags = 0;
		reader.Observe(event);
		Check(c.windows[0].samples.size() == 1, "profile layout lost IP or thread");
		reader.stacks = true;
		std::vector<unsigned char> stack(16 + 2 * pointer);
		Store<std::int64_t>(stack, 0, 150);
		Store<std::uint32_t>(stack, 8, 42);
		Store<std::uint32_t>(stack, 12, 7);
		if (narrow) {
			Store<std::uint32_t>(stack, 16, 123);
			Store<std::uint32_t>(stack, 20, 456);
		} else {
			Store<std::uint64_t>(stack, 16, 123);
			Store<std::uint64_t>(stack, 24, 456);
		}
		event.EventHeader.ProviderId = stackProvider;
		event.EventHeader.EventDescriptor.Opcode = 32;
		event.EventHeader.TimeStamp.QuadPart = 999;
		event.UserData = stack.data();
		event.UserDataLength = static_cast<USHORT>(stack.size());
		reader.Observe(event);
		Check(c.Result(c.windows[0])["samples"][0]["stackFragments"][0] == Json::array({ 123, 456 }), "stack joined by arrival timestamp or wrong pointer width");
		event.UserDataLength = 15;
		reader.Observe(event);
		event.UserDataLength = static_cast<USHORT>(stack.size() - 1);
		reader.Observe(event);
		event.UserDataLength = static_cast<USHORT>(stack.size());
		event.UserData = nullptr;
		reader.Observe(event);
		Check(c.malformedEvents == 3, "truncated or null payload was not rejected");
		event.EventHeader.EventDescriptor.Opcode = 37;
		reader.Observe(event);
		event.EventHeader.EventDescriptor.Opcode = 32;
		event.EventHeader.Flags = EVENT_HEADER_FLAG_32_BIT_HEADER | EVENT_HEADER_FLAG_64_BIT_HEADER;
		reader.Observe(event);
		Check(c.malformedEvents == 4, "conflicting pointer-width flags accepted");
		EVENT_TRACE_LOGFILEW file{};
		file.Context = &reader;
		Check(TraceReader::Buffer(&file), "healthy reader cancelled trace");
		reader.failure = std::make_exception_ptr(std::runtime_error("synthetic callback failure"));
		Check(!TraceReader::Buffer(&file), "failed callback kept scanning trace");
		Check(c.unsupportedStackEvents == 1, "compressed/unsupported stack event was silently ignored");
	}
	std::cout << "Stack event payload tests passed\n";
	return 0;
} catch (const std::exception& e) {
	std::cerr << e.what() << '\n';
	return 1;
}
