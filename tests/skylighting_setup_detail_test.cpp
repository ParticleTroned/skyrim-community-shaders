#include "Diagnostics/SkylightingSetupDetailJson.h"
#include "Utils/ScopedVirtualFunctionOverride.h"
#include <iostream>
#include <stdexcept>
#include <thread>
#include <type_traits>

namespace D = CSX::ProfilerRecording::SkylightingSetupDetail;
namespace W = CSX::ProfilerRecording::WorldDetail;
static_assert(std::is_empty_v<D::Scope<false>> && std::is_trivially_destructible_v<D::Scope<false>>);
void TestSkylightingSetupGeometry();
void TestSkylightingSetupRuntime();
namespace
{
	int64_t now = 1;
	uint32_t clocks = 0;
	int64_t Clock() noexcept
	{
		++clocks;
		return now;
	}
	void Check(bool value, const char* message)
	{
		if (!value)
			throw std::runtime_error(message);
	}
	void Timing()
	{
		W::Start(false);
		Check(D::Measure<false>(nullptr, D::Stage::PassBuilder, [] { return 42; }) == 42 && clocks == 0, "disabled path reads clocks or changes results");
		Check(!D::Active(), "disabled path has a context");
		W::Start(true);
		W::BindOwner();
		D::Capture capture;
		capture.clock = Clock;
		capture.generation = W::generation.load();
		capture.requested = capture.completed = capture.collectionComplete = capture.finished = true;
		capture.frequency = 1000;
		capture.start = 1;
		for (auto& hook : capture.hooks) hook.installed = true;
		D::Context context{ capture, &capture, &context };
		{
			D::Activation activation(&context);
			Check(D::Active() == &context, "context not activated");
			bool foreign = true;
			std::thread worker([&] { foreign = D::Active() != nullptr; });
			worker.join();
			Check(!foreign, "worker can mutate owner-thread capture");
			now = 10;
			D::Measure<true>(&capture, D::Stage::SceneCollection, [&] {
				now = 20;
				D::Measure<true>(&capture, D::Stage::PassBuilder, [&] {
					now = 30;
					D::Measure<true>(&capture, D::Stage::GeometryFilter, [&] { now = 50; D::Result<true>(&capture, D::Outcome::SmallBound); });
					now = 60;
				});
				now = 100;
			});
		}
		capture.end = 110;
		const auto json = D::ToJson(capture);
		Check(json["elapsedMs"] == 109 && json["unattributedMs"] == 19, "root or residual time is incorrect");
		Check(json["stages"][0]["selfMs"] == 50 && json["stages"][4]["selfMs"] == 20 && json["stages"][6]["selfMs"] == 20, "nested work counted twice");
		Check(json["geometryOutcomes"]["smallBound"] == 1 && capture.scope == nullptr, "lost rejection or leaked stack");
		capture.hooks[1].installed = false;
		Check(D::ToJson(capture)["stages"][1]["calls"].is_null(), "missing interface reported zero calls");
		capture.collectionComplete = false;
		Check(D::ToJson(capture)["elapsedMs"] == 109 && D::ToJson(capture)["unattributedMs"].is_null(), "interrupted children lost root or fabricated residual");
		capture.collectionComplete = true;
		capture.scopes = D::kMaximumScopes;
		const auto before = clocks;
		unsigned operations = 0;
		D::Measure<true>(&capture, D::Stage::PassBuilder, [&] { ++operations; });
		Check(clocks == before && operations == 1 && capture.omittedScopes == 1 && D::ToJson(capture)["unattributedMs"].is_null(), "scope cap timed or suppressed work");
		capture.scopes = 0;
		{
			D::Activation activation(&context);
			W::Start(true);
			Check(!D::Active(), "restart retained old capture");
			D::Measure<true>(&capture, D::Stage::PassBuilder, [&] { ++operations; });
			Check(clocks == before && operations == 2, "revoked capture read clocks or suppressed work");
		}
		capture.generation = W::generation.load();
		try {
			D::Measure<true>(&capture, D::Stage::PassBuilder, [] { throw std::runtime_error("engine"); });
		} catch (const std::runtime_error&) {}
		Check(!D::Active() && capture.scope == nullptr, "exception leaked scope");
		now = 200;
		D::Measure<true>(&capture, D::Stage::PassBuilder, [] { now = 199; });
		Check(capture.stages[4].invalidIntervals == 1, "regressed clock accepted");
		W::Start(false);
	}
	void SampleAvailability()
	{
		W::Start(true);
		D::Capture capture;
		capture.clock = Clock;
		capture.generation = W::generation.load();
		capture.requested = capture.completed = capture.collectionComplete = capture.finished = true;
		capture.frequency = 1000;
		capture.start = 1;
		for (auto& hook : capture.hooks) hook.installed = true;
		for (unsigned i = 0; i < 32; ++i) {
			now = 10 + i * 10;
			D::PropertySampling sampling(capture, 0);
			D::Measure<true>(&capture, D::Stage::PassBuilder, [&] { now += 5; });
		}
		capture.end = 400;
		const auto json = D::ToJson(capture);
		const auto& builder = json["stages"][D::kPropertyHook];
		Check(builder["calls"] == 32 && builder["timedCalls"] == 2 && builder["timingCoverage"] == "sampled", "sample population missing");
		Check(builder["inclusiveMs"].is_null() && builder["longestMs"].is_null() && json["unattributedMs"].is_null(), "sample reported as complete evidence");
		Check(builder["sampledInclusiveMs"] == 10 && builder["sampledLongestMs"] == 5 && json["elapsedMs"] == 399, "sample or full root interval changed");
		capture.untimedCalls[6] = 1;
		Check(D::ToJson(capture)["stages"][6]["sampledInclusiveMs"].is_null(), "empty sample invented zero cost");
		capture.omittedScopes = 1;
		Check(D::ToJson(capture)["stages"][4]["timingCoverage"] == "unavailable", "saturated collection advertised valid samples");
		capture.omittedScopes = 0;
		const auto before = clocks;
		try {
			D::PropertySampling outer(capture, 1);
			D::PropertySampling inner(capture, 0);
			D::Measure<true>(&capture, D::Stage::GeometryFilter, [] { throw std::runtime_error("engine"); });
		} catch (const std::runtime_error&) {}
		Check(clocks == before && capture.timeProperty && !capture.propertyDepth && !capture.scope, "nested sampling or exception leaked timing");
		W::Start(false);
	}
	int Original() { return 1; }
	int Replacement() { return 2; }
	int Foreign() { return 3; }
	void Slots()
	{
		auto** table = static_cast<void**>(VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
		Check(table != nullptr, "cannot allocate test table");
		table[0] = table[1] = reinterpret_cast<void*>(Original);
		DWORD old{};
		Check(VirtualProtect(table, 4096, PAGE_READONLY, &old), "cannot protect test table");
		{
			Util::ScopedVirtualFunctionOverride first(table, reinterpret_cast<void*>(Original), reinterpret_cast<void*>(Replacement));
			Check(first.installed && table[0] == reinterpret_cast<void*>(Replacement), "did not install expected pointer");
			{
				Util::ScopedVirtualFunctionOverride second(table + 1, reinterpret_cast<void*>(Original), reinterpret_cast<void*>(Replacement));
				Check(second.installed, "shared page nested override failed");
			}
			Check(table[1] == reinterpret_cast<void*>(Original), "nested restore failed");
			first.Restore();
			Check(!first.restoreError && !first.protectionError, "restoration failed");
		}
		MEMORY_BASIC_INFORMATION memory{};
		VirtualQuery(table, &memory, sizeof(memory));
		Check(table[0] == reinterpret_cast<void*>(Original) && memory.Protect == PAGE_READONLY, "pointer or protection remained modified");
		{
			Util::ScopedVirtualFunctionOverride conflict(table, reinterpret_cast<void*>(Foreign), reinterpret_cast<void*>(Replacement));
			Check(!conflict.installed && conflict.installError == ERROR_RETRY && table[0] == reinterpret_cast<void*>(Original), "overwrote foreign hook");
		}
		try {
			Util::ScopedVirtualFunctionOverride scope(table, reinterpret_cast<void*>(Original), reinterpret_cast<void*>(Replacement));
			throw std::runtime_error("engine");
		} catch (const std::runtime_error&) {}
		Check(table[0] == reinterpret_cast<void*>(Original), "exception left hook installed");
		{
			Util::ScopedVirtualFunctionOverride scope(table, reinterpret_cast<void*>(Original), reinterpret_cast<void*>(Replacement));
			InterlockedExchangePointer(table, reinterpret_cast<void*>(Foreign));
			scope.Restore();
			Check(scope.restoreError == ERROR_RETRY && table[0] == reinterpret_cast<void*>(Foreign), "restore clobbered subsequent owner");
		}
		VirtualFree(table, 0, MEM_RELEASE);
	}
}
int main()
{
	try {
		Timing();
		SampleAvailability();
		Slots();
		TestSkylightingSetupGeometry();
		TestSkylightingSetupRuntime();
		std::cout << "Skylighting setup gating, accounting, bounds and scoped hooks passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
