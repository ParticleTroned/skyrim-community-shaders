#include "Diagnostics/DevelopmentConditionsPolicy.h"

#include <array>
#include <thread>

namespace
{
	using namespace CSX::Diagnostics::DevelopmentConditions;
	using json = nlohmann::json;
	void Check(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}
	void Reject(const json& args)
	{
		bool rejected = false;
		try {
			(void)ParseRequest(args);
		} catch (const std::exception&) {
			rejected = true;
		}
		Check(rejected, "Invalid request must fail before dispatch");
	}
}

int main()
{
	const json apply{ { "action", "apply" }, { "expectedGeneration", 1 } };
	const auto defaults = ParseRequest(apply);
	Check(defaults.action == Action::Apply && defaults.generation == 1, "Apply must require the observed generation");
	Check(!defaults.toggleAI && !defaults.togglePlayerCollision && defaults.suppressIdleCamera, "Blind toggles must be opt-in");
	Check(ParseRequest({ { "action", "status" } }).action == Action::Status, "Status must not require a generation");
	Check(ParseRequest({ { "action", "release" }, { "expectedGeneration", 1 } }).action == Action::Release, "Release must accept a generation");
	Reject({ { "action", "apply" } });
	Reject({ { "action", "release" } });
	Reject({ { "action", "status" }, { "expectedGeneration", 1 } });
	Reject({ { "action", "unknown" } });
	Reject(json::array());
	for (const json invalid : { json(0), json(-1), json(1.0), json(true), json("1"), json(nullptr), json::parse("18446744073709551616") }) {
		auto request = apply;
		request["expectedGeneration"] = invalid;
		Reject(request);
	}
	for (const auto* option : { "toggleAI", "togglePlayerCollision", "suppressIdleCamera" }) {
		for (const auto value : { false, true }) {
			auto request = apply;
			request[option] = value;
			const auto parsed = ParseRequest(request);
			Check((option == std::string("toggleAI") ? parsed.toggleAI : option == std::string("togglePlayerCollision") ? parsed.togglePlayerCollision :
																														  parsed.suppressIdleCamera) == value,
				"Explicit Boolean must survive parsing");
			request["action"] = "release";
			Reject(request);
		}
		for (const json value : { json(0), json(1), json("false"), json(nullptr), json::object() }) {
			auto request = apply;
			request[option] = value;
			Reject(request);
		}
	}
	auto invalid = apply;
	invalid["unknownOption"] = false;
	Reject(invalid);
	invalid = apply;
	invalid["contractMinor"] = 1;
	Reject(invalid);
	invalid["contractMinor"] = 0.0;
	Reject(invalid);
	invalid["contractMinor"] = 0;
	(void)ParseRequest(invalid);

	LoadGeneration generation;
	Session session;
	session.Observe(generation.Current());
	Check(generation.Matches(1) && !generation.Matches(0), "Initial generation must be usable and nonzero");
	Check(Session::Claim(session.ai), "First request must claim AI");
	session.Observe(generation.Current());
	Check(!Session::Claim(session.ai) && session.ai == Toggle::Attempted, "Unknown dispatch outcome must consume the toggle across retries");
	Check(Session::Claim(session.collision), "Collision must have independent ownership");
	session.collision = Toggle::Dispatched;
	Check(!Session::Claim(session.collision), "Completed toggles must not repeat");
	generation.Invalidate();
	Check(!generation.Matches(1), "Queued work must become stale before session reconciliation");
	session.Observe(generation.Current());
	Check(Session::Claim(session.ai) && Session::Claim(session.collision), "A new loaded game must allow fresh explicit toggles");

	const auto before = generation.Current();
	std::array<std::jthread, 4> resets;
	for (auto& reset : resets)
		reset = std::jthread([&] {
			for (int i = 0; i < 1000; ++i)
				generation.Invalidate();
		});
	for (auto& reset : resets)
		reset.join();
	Check(generation.Current() == before + 4000, "Concurrent reset notifications must not lose generations");
	LoadGeneration last(std::numeric_limits<std::uint64_t>::max());
	Check(last.Matches(std::numeric_limits<std::uint64_t>::max()), "Last valid generation must remain usable");
	last.Invalidate();
	last.Invalidate();
	Check(last.Current() == 0 && !last.Matches(0), "Exhaustion must permanently fail closed without wrapping");
	return 0;
}
