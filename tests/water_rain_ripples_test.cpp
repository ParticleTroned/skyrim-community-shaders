#include <cstdint>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace RE
{
	int heldWaterLocks = 0;
	struct BSSpinLock
	{};
	struct BSSpinLockGuard
	{
		explicit BSSpinLockGuard(BSSpinLock&) { ++heldWaterLocks; }
		~BSSpinLockGuard() { --heldWaterLocks; }
	};
	struct Ripple
	{
		bool culled = false;
		void SetAppCulled(bool value)
		{
			if (heldWaterLocks == 0)
				throw std::runtime_error("Ripple traversal must hold the water system lock");
			culled = value;
		}
	};
	struct WaterObject
	{
		Ripple* waterRippleObject = nullptr;
	};
	struct TESWaterSystem
	{
		std::vector<WaterObject*> waterObjects;
		BSSpinLock lock;
	};
}

namespace
{
	bool externalOwner = false;
	int moduleChecks = 0;
	int installs = 0;
	int nativeCalls = 0;
	int warnings = 0;
	bool nativeEnabled = false;
	float nativeFade = 0.0f;
	bool taskQueueAvailable = true;
	bool rejectTasks = false;
	using NativeFunction = void (*)(RE::TESWaterSystem*, bool, float);
	NativeFunction hook = nullptr;
	std::function<void()> duringNativeUpdate;

	void Native(RE::TESWaterSystem* water, bool enabled, float fade)
	{
		++nativeCalls;
		nativeEnabled = enabled;
		nativeFade = fade;
		if (auto callback = std::exchange(duringNativeUpdate, {}))
			callback();
		// The hook must apply its visibility decision after the engine has updated nodes.
		for (auto* object : water->waterObjects)
			if (object && object->waterRippleObject)
				object->waterRippleObject->culled = false;
	}

	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}
}

void* GetModuleHandleW(const wchar_t*)
{
	++moduleChecks;
	return externalOwner ? &externalOwner : nullptr;
}

namespace logger
{
	template <class... Args>
	void info(const char*, Args&&...)
	{}
	template <class... Args>
	void warn(const char*, Args&&...)
	{
		++warnings;
	}
}

namespace REL
{
	struct ID
	{
		std::uint64_t value;
	};
	struct Offset
	{
		std::uintptr_t value;
	};
	template <class T>
	struct Relocation
	{
		Relocation() = default;
		Relocation(ID id, Offset offset)
		{
			Require(id.value == 25638 && offset.value == 0x238, "Unexpected water ripple hook location");
		}
		std::uintptr_t address() const { return 1; }
		Relocation& operator=(NativeFunction value)
		{
			function = value;
			return *this;
		}
		void operator()(RE::TESWaterSystem* water, bool enabled, float fade) { function(water, enabled, fade); }
		NativeFunction function = nullptr;
	};
}

namespace stl
{
	template <class T>
	void write_thunk_call(std::uintptr_t)
	{
		++installs;
		hook = T::thunk;
		T::func = &Native;
	}
}

namespace globals::game
{
	RE::TESWaterSystem* waterSystem = nullptr;
}

namespace SKSE
{
	struct Tasks
	{
		std::vector<std::function<void()>> queued;
		void AddTask(std::function<void()> task)
		{
			if (rejectTasks)
				throw std::runtime_error("test queue rejection");
			queued.push_back(std::move(task));
		}
		void Run()
		{
			auto pending = std::move(queued);
			queued.clear();
			for (auto& task : pending)
				task();
		}
	} tasks;
	Tasks* GetTaskInterface() { return taskQueueAvailable ? &tasks : nullptr; }
}

#include "Features/Wetterness/WaterRainRipples.cpp"

int main(int argc, char** argv)
{
	try {
		using namespace WaterRainRipples;
		externalOwner = argc > 1 && std::string_view(argv[1]) == "external";
		UpdateSettings(true, false);
		Require(SKSE::tasks.queued.empty(), "Settings before installation must not access the engine");
		Install();
		Install();
		Require(moduleChecks == 1, "Hook installation must be idempotent");
		Require(IsExternallyControlled() == externalOwner, "External ownership was not reported");
		if (externalOwner) {
			UpdateSettings(false, true);
			UpdateSettings(true, false);
			Require(installs == 0 && SKSE::tasks.queued.empty(), "External owner must retain its hook and visibility");
			return 0;
		}
		Require(installs == 1 && hook, "Native hook was not installed exactly once");
		UpdateSettings(false, false);
		SKSE::tasks.Run();
		Require(nativeCalls == 0, "Refresh before the first weather request must not invent weather");

		RE::Ripple ripple;
		RE::WaterObject object{ &ripple }, empty;
		RE::TESWaterSystem water{ { nullptr, &empty, &object } };
		globals::game::waterSystem = &water;
		hook(&water, true, .75f);
		Require(nativeEnabled && !ripple.culled && nativeFade == .75f, "Disabled feature must preserve native rain");
		UpdateSettings(true, false);
		SKSE::tasks.Run();
		Require(!nativeEnabled && ripple.culled && nativeFade == .75f, "Wetterness must suppress the legacy overlay without a weather transition");
		for (int i = 0; i < 1000; ++i)
			UpdateSettings(true, false);
		Require(SKSE::tasks.queued.empty(), "Unchanged settings must not schedule per-frame work");

		UpdateSettings(true, true);
		SKSE::tasks.Run();
		Require(nativeEnabled && !ripple.culled, "Explicit vanilla ripples must restore native rain");
		UpdateSettings(true, false);
		SKSE::tasks.Run();
		UpdateSettings(false, false);
		SKSE::tasks.Run();
		Require(nativeEnabled && !ripple.culled, "Disabling the wetness feature must restore native rain");

		UpdateSettings(true, false);
		for (int i = 0; i < 1000; ++i)
			UpdateSettings(true, i % 2 == 0);
		UpdateSettings(true, false);
		Require(SKSE::tasks.queued.size() == 1, "Rapid toggles must coalesce into one pending refresh");
		hook(&water, false, .2f);
		const int beforeRefresh = nativeCalls;
		SKSE::tasks.Run();
		Require(nativeCalls == beforeRefresh + 1, "Coalesced toggles must perform only one water update");
		Require(!nativeEnabled && ripple.culled && nativeFade == .2f, "Queued work must use current policy and current weather");
		UpdateSettings(false, true);
		SKSE::tasks.Run();
		Require(!nativeEnabled && ripple.culled, "Restoration must not create rain in dry weather");

		globals::game::waterSystem = nullptr;
		UpdateSettings(true, false);
		SKSE::tasks.Run();
		globals::game::waterSystem = &water;
		taskQueueAvailable = false;
		UpdateSettings(false, false);
		hook(&water, true, .4f);
		Require(nativeEnabled && warnings == 1, "Unavailable task queue must retain weather-hook fallback and report it");
		taskQueueAvailable = true;
		rejectTasks = true;
		UpdateSettings(true, false);
		hook(&water, true, .6f);
		Require(!nativeEnabled && ripple.culled && warnings == 2, "Rejected task must retain suppression and report its fallback");
		rejectTasks = false;
		UpdateSettings(false, false);
		Require(SKSE::tasks.queued.size() == 1, "Queue rejection must release the pending refresh claim");
		duringNativeUpdate = [] { UpdateSettings(true, false); };
		SKSE::tasks.Run();
		Require(SKSE::tasks.queued.size() == 1, "A toggle during refresh must schedule its own refresh");
		SKSE::tasks.Run();
		Require(!nativeEnabled && ripple.culled && SKSE::tasks.queued.empty(), "Concurrent refresh must converge to the latest policy");
		Require(RE::heldWaterLocks == 0, "Water object traversal leaked its lock");
		std::cout << "Native rain-ripple ownership, refresh, restoration and failure behavior passed\n";
		return 0;
	} catch (const std::exception& e) {
		std::cerr << e.what() << '\n';
		return 1;
	}
}
