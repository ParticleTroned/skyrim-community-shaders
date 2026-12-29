#include "Diagnostics/InitialBatchesDetailJson.h"
#include "Diagnostics/InitialBatchesShaderRuntime.h"
#include <functional>
#include <stdexcept>
#include <thread>

namespace RE
{
	struct BSShader
	{};
	struct BSShaderMaterial
	{};
	struct BSRenderPass
	{
		uint32_t passEnum = 0;
		void* geometry = nullptr;
	};
}
namespace
{
	int64_t ticks = 1;
	unsigned clockReads = 0, calls = 0;
	std::function<void()> operation = [] {};
	int64_t Clock() noexcept
	{
		++clockReads;
		return ticks;
	}
	bool Technique(RE::BSShader*, uint32_t)
	{
		++calls;
		operation();
		ticks += 10;
		return false;
	}
	bool OtherTechnique(RE::BSShader* shader, uint32_t technique)
	{
		Technique(shader, technique);
		return true;
	}
	void Restore(RE::BSShader*, uint32_t)
	{
		++calls;
		ticks += 2;
	}
	void Material(RE::BSShader*, const RE::BSShaderMaterial*)
	{
		++calls;
		ticks += 3;
	}
	void Geometry(RE::BSShader*, RE::BSRenderPass*, uint32_t)
	{
		++calls;
		ticks += 4;
	}
	struct Tables
	{
		void** memory = static_cast<void**>(VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
		Tables()
		{
			if (!memory)
				throw std::runtime_error("test table allocation failed");
			for (size_t shader = 0; shader < 8; ++shader) {
				const std::array<void*, 6> functions{ reinterpret_cast<void*>(Technique), reinterpret_cast<void*>(Restore), reinterpret_cast<void*>(Material), reinterpret_cast<void*>(Material), reinterpret_cast<void*>(Geometry), reinterpret_cast<void*>(Geometry) };
				std::copy(functions.begin(), functions.end(), memory + shader * 8 + 2);
			}
			DWORD old;
			if (!VirtualProtect(memory, 4096, PAGE_READONLY, &old))
				throw std::runtime_error("test table protection failed");
		}
		~Tables() { VirtualFree(memory, 0, MEM_RELEASE); }
	};
	Tables& GetTables()
	{
		static Tables value;
		return value;
	}
}
namespace RE
{
	struct Address
	{
		size_t index;
		uintptr_t address() const { return reinterpret_cast<uintptr_t>(GetTables().memory + index * 8); }
	};
	constexpr std::array VTABLE_BSLightingShader{ Address{ 0 } }, VTABLE_BSGrassShader{ Address{ 1 } }, VTABLE_BSDistantTreeShader{ Address{ 2 } },
		VTABLE_BSEffectShader{ Address{ 3 } }, VTABLE_BSWaterShader{ Address{ 4 } }, VTABLE_BSSkyShader{ Address{ 5 } },
		VTABLE_BSParticleShader{ Address{ 6 } }, VTABLE_BSBloodSplatterShader{ Address{ 7 } };
}
namespace logger
{
	template <class... Args>
	void warn(const char*, Args&&...)
	{}
	template <class... Args>
	void error(const char*, Args&&...)
	{}
}
#include "initial_batch_shader_under_test.h"

void TestInitialBatchShaders()
{
	namespace D = CSX::ProfilerRecording::InitialBatchesDetail;
	namespace W = CSX::ProfilerRecording::WorldDetail;
	const auto check = [](bool ok, const char* message) { if (!ok) throw std::runtime_error(message); };
	W::Start(false);
	D::Capture inactive;
	inactive.clock = Clock;
	{
		D::ShaderObservers observers(&inactive);
	}
	check(clockReads == 0 && !inactive.shaderObserversRequested, "inactive observers touched clocks or tables");
	W::Start(true);
	W::BindOwner();
	auto capture = D::Buffer::Begin(1);
	capture->clock = Clock;
	capture->frequency = 1000;
	capture->start = ticks;
	capture->batchHookAvailable = true;
	const auto call = [&](size_t shader) { return reinterpret_cast<decltype(&Technique)>(GetTables().memory[shader * 8 + 2])(nullptr, 0x10406002); };
	decltype(&Technique) enteredObserver = nullptr;
	{
		D::Activation active(capture.get());
		D::ShaderObservers observers(capture.get());
		enteredObserver = reinterpret_cast<decltype(&Technique)>(GetTables().memory[2]);
		for (const auto& hook : capture->shaderHooks) check(hook.installed && !hook.installError, "observer installation failed");
		RE::BSRenderPass pass{ 0x5840602f, reinterpret_cast<void*>(0x1234) };
		operation = [&] { reinterpret_cast<decltype(&Geometry)>(GetTables().memory[6])(nullptr, &pass, 65); };
		D::Measure<true>(capture.get(), D::Stage::BatchStep, [&] { D::Measure<true>(capture.get(), D::Stage::NativeBatch, [&] { check(!call(0), "observer changed return value"); }); }, 0x5840602f, 0);
		operation = [] {};
		check(capture->stages[3].inclusiveTicks == 14 && capture->stages[3].selfTicks == 10 && capture->stages[7].inclusiveTicks == 4, "shader nesting double counted");
		check(capture->longest[0].shaderStages[0].inclusiveTicks == 14 && capture->longest[0].shaderStages[4].calls == 1, "batch lost shader breakdown");
		const auto scopes = capture->shaderScopes;
		const auto before = clockReads;
		std::thread foreign([&] { call(0); });
		foreign.join();
		check(capture->shaderScopes == scopes && clockReads == before, "foreign thread attributed shader work");
		{
			D::Capture nested;
			nested.clock = Clock;
			D::Activation activeNested(&nested);
			D::ShaderObservers skipped(&nested);
			call(0);
			check(nested.shaderHooks[0].installError == ERROR_BUSY && nested.shaderScopes == 0, "nested root borrowed observers");
		}
		operation = [] { throw std::runtime_error("engine failure"); };
		try {
			call(0);
		} catch (const std::runtime_error&) {}
		operation = [] {};
		check(capture->scope == nullptr, "throw leaked shader timing parent");
		capture->shaderScopes = D::kMaximumShaderScopes;
		const auto saturated = clockReads;
		call(0);
		check(capture->omittedShaderScopes == 1 && clockReads == saturated, "saturated observers kept timing");
		W::enabled.store(false);
		call(0);
		check(clockReads == saturated, "stop during batch kept timing");
	}
	for (size_t shader = 0; shader < 8; ++shader) {
		const std::array<void*, 6> expected{ reinterpret_cast<void*>(Technique), reinterpret_cast<void*>(Restore), reinterpret_cast<void*>(Material), reinterpret_cast<void*>(Material), reinterpret_cast<void*>(Geometry), reinterpret_cast<void*>(Geometry) };
		for (size_t slot = 0; slot < expected.size(); ++slot)
			check(GetTables().memory[shader * 8 + slot + 2] == expected[slot], "observer survived recorded root");
	}
	MEMORY_BASIC_INFORMATION protection{};
	VirtualQuery(GetTables().memory, &protection, sizeof(protection));
	check(protection.Protect == PAGE_READONLY, "observer leaked writable vtable page");
	const auto stoppedReads = clockReads;
	enteredObserver(nullptr, 0);
	check(clockReads == stoppedReads, "call entering during restoration retained diagnostic work");
	capture->end = ticks;
	capture->finished = capture->completed = capture->collectionComplete = true;
	W::enabled.store(true);
	const auto frame = D::Take(1);
	const auto json = D::ToJson(frame, 1)["captures"][0];
	check(json["shaderObservers"]["complete"] == false && json["stages"][3]["inclusiveMs"].is_null(), "partial shader evidence reported complete timing");
	check(!json["longestShaderCalls"].empty() && json["longestBatches"][0]["shaderStages"].size() == 6, "journal omitted shader attribution");
	capture->omittedShaderScopes = 0;
	capture->batchHookAvailable = false;
	const auto withoutBatchHook = D::ToJson(frame, 1)["captures"][0];
	check(withoutBatchHook["stages"][0]["inclusiveMs"].is_null() && withoutBatchHook["stages"][3]["inclusiveMs"] == 14, "Shader timing must remain available when the batch hook is missing");
	capture->shaderHooks[0].installError = ERROR_RETRY;
	const auto unavailable = D::ToJson(frame, 1)["captures"][0];
	check(unavailable["stages"][3]["inclusiveMs"].is_null() && unavailable["shaderObservers"]["unavailableHooks"].size() == 1, "conflicting shader observer looked complete");
	{
		Util::ScopedVirtualFunctionOverride external(GetTables().memory + 2, reinterpret_cast<void*>(Technique), reinterpret_cast<void*>(OtherTechnique));
		check(external.installed, "external hook fixture failed");
		D::Capture partial;
		partial.clock = Clock;
		D::Activation active(&partial);
		{
			D::ShaderObservers observers(&partial);
			check(!partial.shaderHooks[0].installed && partial.shaderHooks[0].installError == ERROR_RETRY, "changed destination was overwritten");
			call(0);
			check(partial.shaderScopes == 0, "conflicting hook was attributed to CSX");
			call(1);
			check(partial.shaderScopes == 1, "partial installation lost available shader observations");
		}
		check(GetTables().memory[2] == reinterpret_cast<void*>(OtherTechnique), "restoration overwrote an external hook");
	}
	VirtualQuery(GetTables().memory, &protection, sizeof(protection));
	check(protection.Protect == PAGE_READONLY, "partial installation leaked writable vtable page");
	W::Start(false);
}
