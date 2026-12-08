#include "Utils/ShaderDefines.h"

#include <iostream>
#include <limits>
#include <stdexcept>

namespace
{
	using namespace Util::ShaderDefines;

	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}

	template <class Action>
	void Reject(Action action)
	{
		bool rejected = false;
		try {
			action();
		} catch (const BuildError&) {
			rejected = true;
		}
		Require(rejected, "Invalid macro construction was accepted");
	}

	void TestBoundaries()
	{
		for (std::size_t capacity : { 0u, 1u, 2u, 64u, 128u }) {
			for (std::size_t requested : { 0u, 1u, 63u, 64u, 65u, 127u, 128u, 129u }) {
				std::vector<D3D_SHADER_MACRO> storage(capacity + 2, { "GUARD", "guard" });
				const auto buffer = std::span{ storage }.subspan(1, capacity);
				bool complete = false;
				try {
					Writer writer(buffer);
					for (std::size_t index = 0; index < requested; ++index)
						writer.Append("REPEATED", index % 2 ? "1" : "0");
					Require(writer.Written().size() == requested, "Incorrect populated prefix");
					Require(writer.Finish() == requested, "Incorrect final count");
					Require(TerminatedCount(buffer) == requested, "Missing final terminator");
					for (std::size_t index = 0; index < requested; ++index)
						Require(std::string_view(buffer[index].Definition) == (index % 2 ? "1" : "0"), "Conflicting macro order changed");
					complete = true;
				} catch (const BuildError&) {
					Require(requested >= capacity, "Valid macro construction was rejected");
				}
				Require(complete == (requested < capacity), "Wrong capacity boundary");
				Require(std::string_view(storage.front().Name) == "GUARD" && std::string_view(storage.back().Name) == "GUARD", "Guard overwritten");
			}
		}
		GeneratedArray macros{};
		macros[0] = { "NATIVE", "1" };
		Writer append(macros, TerminatedCount(macros));
		append.Append("ADDED");
		Require(append.Finish() == 2 && std::string_view(macros[0].Name) == "NATIVE", "Native prefix overwritten");
		Reject([&] { append.Append(nullptr); });
		Reject([&] { Writer invalid(macros, macros.size()); });
		for (auto& macro : macros)
			macro = { "UNTERMINATED", nullptr };
		Reject([&] { TerminatedCount(macros); });
	}

	void TestCombinedCount()
	{
		const auto maximum = (std::numeric_limits<std::size_t>::max)();
		const std::array<std::size_t, 9> values{ 0, 1, 4, 32, 127, 128, 1000, maximum - 1, maximum };
		for (auto limit : values) {
			for (auto prefix : values) {
				for (auto users : values) {
					for (auto generated : values) {
						auto remaining = limit;
						bool fits = true;
						for (auto amount : { std::size_t{ 1 }, prefix, users, generated }) {
							if (amount > remaining) {
								fits = false;
								break;
							}
							remaining -= amount;
						}
						if (fits)
							Require(CombinedCount(prefix, users, generated, limit) == limit - remaining, "Combined reservation differs");
						else
							Reject([&] { CombinedCount(prefix, users, generated, limit); });
					}
				}
			}
		}
	}

	void TestIdentity()
	{
		std::array<D3D_SHADER_MACRO, 64> previous{};
		GeneratedArray expanded{};
		Writer before(previous), after(expanded);
		const std::array<D3D_SHADER_MACRO, 4> input{ { { "Z", nullptr }, { "A", "0" }, { "A", "1" }, { "Z", "" } } };
		for (const auto& macro : input) {
			before.Append(macro.Name, macro.Definition);
			after.Append(macro.Name, macro.Definition);
		}
		before.Finish();
		after.Finish();
		const auto original = expanded;
		Require(Serialize(previous) == Serialize(expanded), "Capacity changed cache identity");
		Require(MergeDefinesString(previous, true) == MergeDefinesString(expanded, true), "Capacity changed diagnostic text");
		Require(std::memcmp(original.data(), expanded.data(), sizeof(expanded)) == 0, "Serialization changed compiler input");
		std::vector<std::string> names;
		for (std::size_t index = 0; index < 1000; ++index)
			names.push_back("USER_" + std::to_string(index));
		std::vector<D3D_SHADER_MACRO> combined;
		combined.reserve(CombinedCount(2, names.size(), after.Written().size(), combined.max_size()));
		combined.push_back({ "PSHADER", nullptr });
		combined.push_back({ "VR", nullptr });
		for (const auto& name : names)
			combined.push_back({ name.c_str(), "1" });
		combined.insert(combined.end(), after.Written().begin(), after.Written().end());
		combined.push_back({ nullptr, nullptr });
		Require(TerminatedCount(combined) == 1006, "User macros were truncated");
		const auto identity = Serialize(std::span<const D3D_SHADER_MACRO>{ combined });
		combined[1001].Definition = "2";
		Require(identity != Serialize(std::span<const D3D_SHADER_MACRO>{ combined }), "Late user macro missing from identity");
	}
}

int main()
{
	try {
		TestBoundaries();
		TestCombinedCount();
		TestIdentity();
		std::cout << "Macro bounds, reservation and identity checks passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
