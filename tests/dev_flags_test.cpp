#include "Diagnostics/DevFlags.h"

#include <stdexcept>
#include <thread>

namespace
{
	namespace Flags = CSX::Diagnostics::DevFlags;
	void Check(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}
	bool ReadCached()
	{
		return DEV_FLAG("test.cached");
	}
	void ExpectRejected(const Flags::Values& values)
	{
		const auto before = Flags::List();
		bool rejected = false;
		try {
			Flags::Set(values);
		} catch (const std::logic_error&) {
			rejected = true;
		}
		Check(rejected && before == Flags::List(), "Rejected batch must preserve names and values");
	}
}

int main()
{
	Check(Flags::List().empty(), "Registry must start empty");
	Check(!ReadCached(), "New bindings default false");
	const auto* cached = &Flags::Bind("test.cached");
	Flags::Set({ { "test.cached", true }, { "test.prebound", true } });
	Check(ReadCached() && Flags::Bind("test.prebound").load(), "Set before/after binding must be visible");
	Check(cached == &Flags::Bind("test.cached"), "Bindings must remain stable");
	for (const auto& invalid : { std::string{}, std::string(129, 'a'), std::string("bad name"), std::string("bad\0name", 8), std::string("bad\xC3\xA9") }) {
		Check(!Flags::IsValidName(invalid), "Invalid names must be rejected");
		ExpectRejected({ { "test.cached", false }, { invalid, true } });
	}
	Check(Flags::IsValidName("A_z.0-9") && Flags::IsValidName(std::string(128, 'a')), "Boundary names must be accepted");
	Flags::Set({ { std::string(128, 'a'), true } });
	std::jthread writer([] {
		for (int i = 0; i < 1000; ++i)
			Flags::Set({ { "test.cached", (i % 2) != 0 } });
	});
	for (int i = 0; i < 1000; ++i) {
		(void)ReadCached();
		Check(cached == &Flags::Bind("test.cached"), "Concurrent writes must preserve binding addresses");
	}
	writer.join();
	Check(ReadCached(), "Completed writer must publish its final value");
	Flags::Values additions;
	const auto available = Flags::MaxFlags - Flags::List().size();
	for (std::size_t i = 0; i < available; ++i)
		additions.emplace("fill." + std::to_string(i), false);
	Flags::Set(additions);
	Check(Flags::List().size() == Flags::MaxFlags, "Exact capacity must be accepted");
	ExpectRejected({ { "test.cached", false }, { "overflow", true } });
	Check(!Flags::Bind("overflow").load() && Flags::BindingFailures() >= 1, "Failed binding must be false and diagnosed");
	Check(&Flags::Bind("test.cached") == cached && ReadCached(), "Full registry must still resolve existing names");
	Flags::Set({ { "test.cached", false } });
	Check(!ReadCached(), "Full registry must still update existing names");
	Flags::Reset();
	Check(Flags::List().size() == Flags::MaxFlags && cached == &Flags::Bind("test.cached"), "Reset must preserve bindings and capacity accounting");
	for (const auto& [name, value] : Flags::List())
		Check(!value, "Reset must disable every flag");
	return 0;
}
