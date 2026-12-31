#include "Features/Upscaling/VRStartupTargetLeftovers.h"

#include <array>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace
{
	void Require(bool a_condition, const char* a_message)
	{
		if (!a_condition)
			throw std::runtime_error(a_message);
	}

	constexpr auto kDepthStart = VRStartupTargetLeftovers::kPointersPerRenderTarget;
	constexpr auto kUAV = VRStartupTargetLeftovers::kUAVOffset;
	static_assert(!VRStartupTargetLeftovers::IsSkippedByCleanup(0, kDepthStart));
	static_assert(!VRStartupTargetLeftovers::IsSkippedByCleanup(kUAV - 1, kDepthStart));
	static_assert(VRStartupTargetLeftovers::IsSkippedByCleanup(kUAV, kDepthStart));
	static_assert(VRStartupTargetLeftovers::IsSkippedByCleanup(kDepthStart, kDepthStart));

	struct Table
	{
		struct Output
		{
			void* address = nullptr;
			void* pointer = nullptr;
		};
		struct Slot
		{
			void* address;
			void* previous;
			void* provenReference;
			size_t provenanceIndex;
			static void* read(void* a_address) { return *static_cast<void**>(a_address); }
		};
		static constexpr size_t count = kDepthStart + 2;
		std::array<void*, count> live{};
		std::array<Output, count> provenance{};
		std::array<Slot, count> slots{};
		const void* renderer = &live;
		const void* device = &slots;
		size_t provenPointerCount = 0;
		size_t aliasedPointerCount = 0;
		VRStartupTargetLeftovers cleanup;

		void Capture()
		{
			Require(cleanup.Begin(true), "startup capture");
			provenPointerCount = 0;
			aliasedPointerCount = 0;
			for (size_t i = 0; i < count; ++i) {
				auto& prior = provenance[i];
				if (prior.address != &live[i] || prior.pointer != live[i])
					prior = {};
				slots[i] = { &live[i], live[i], prior.pointer, i };
				provenPointerCount += prior.pointer != nullptr;
				aliasedPointerCount += live[i] && std::count(live.begin(), live.begin() + i, live[i]) != 0;
			}
		}

		bool Record()
		{
			if (cleanup.Record(*this, provenance, kDepthStart))
				return true;
			cleanup.Abandon();
			return false;
		}
	};

	void StartupAndFirstRebuild()
	{
		int uav, depth, replacementUAV, replacementDepth, external, cleared;
		Table table;
		table.Capture();
		table.live[kUAV] = &uav;
		table.live[kDepthStart] = &depth;
		table.live[0] = &cleared;
		Require(table.Record() && !table.cleanup.Pending(), "cold startup only establishes ownership");
		table.live[1] = &external;
		table.Capture();
		table.live[0] = nullptr;
		table.live[1] = &cleared;
		table.live[kUAV] = &replacementUAV;
		table.live[kDepthStart] = &replacementDepth;
		Require(table.Record(), "known cleanup pattern");
		Require(!table.live[0] && !table.provenance[0].pointer, "cleared slots must not be restored");
		Require(table.provenance[1].pointer == &cleared && table.provenance[kUAV].pointer == &replacementUAV &&
					table.provenance[kDepthStart].pointer == &replacementDepth,
			"first render-scale rebuild needs the current slot owners");
		Require(table.cleanup.Take().empty(), "no handoff before data loaded");
		std::jthread([&] { table.cleanup.Seal(); }).join();
		Require(table.cleanup.IsSettled() && table.cleanup.Pending(), "one batch is ready");
		Require(table.cleanup.Matches(table.renderer, table.device) && !table.cleanup.Matches(&external, table.device) &&
					!table.cleanup.Matches(table.renderer, &external),
			"retirement is bound to the startup renderer and device");
		Require(table.cleanup.Take() == std::vector<void*>{ &uav, &depth }, "only displaced creator references are transferred");
		table.cleanup.Seal();
		Require(!table.cleanup.Pending() && table.cleanup.Take().empty() && !table.cleanup.Begin(true), "never repeat startup retirement");
	}

	void RejectUncertainOwnership()
	{
		enum Scenario
		{
			UnexpectedSlot,
			AliasedThenCleared,
			Moved,
			DuplicateOutput,
			DeviceChanged,
			ThirdCreation
		};
		for (auto scenario : { UnexpectedSlot, AliasedThenCleared, Moved, DuplicateOutput, DeviceChanged, ThirdCreation }) {
			int old, next, other, replacement;
			Table table;
			table.Capture();
			table.live[kUAV] = &old;
			if (scenario == UnexpectedSlot)
				table.live[0] = &other;
			Require(table.Record(), "initial output");
			if (scenario == AliasedThenCleared)
				table.live[kDepthStart] = &old;
			table.Capture();
			table.live[kUAV] = &next;
			if (scenario == UnexpectedSlot)
				table.live[0] = &replacement;
			if (scenario == AliasedThenCleared)
				table.live[kDepthStart] = nullptr;
			if (scenario == Moved)
				table.live[kDepthStart] = &old;
			if (scenario == DuplicateOutput)
				table.live[kDepthStart] = &next;
			if (scenario == DeviceChanged)
				table.device = &other;
			if (scenario == ThirdCreation) {
				Require(table.Record(), "second startup capture");
				Require(!table.cleanup.Begin(true), "unexpected third creation");
			} else {
				Require(!table.Record(), "unexpected replacement, duplicate or still-live reference");
			}
			table.cleanup.Seal();
			Require(table.cleanup.IsAbandoned() && !table.cleanup.Pending() && table.cleanup.Take().empty(),
				"uncertain ownership must keep every reference");
		}

		VRStartupTargetLeftovers disabled;
		Require(!disabled.Begin(false) && !disabled.Begin(true), "changes require restart");
		disabled.Seal();
		Require(!disabled.Pending(), "disabled cleanup cannot release anything");
	}
}

int main()
{
	try {
		StartupAndFirstRebuild();
		RejectUncertainOwnership();
	} catch (const std::exception& e) {
		std::cerr << e.what() << '\n';
		return 1;
	}
	return 0;
}
