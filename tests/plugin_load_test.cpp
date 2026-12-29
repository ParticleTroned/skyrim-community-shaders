#include <cstddef>
#include <format>
#include <initializer_list>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
	struct Fixture
	{
		bool interfacePresent = true;
		bool poolSucceeds = true;
		bool loadResult = true;
		bool initialized = false;
		int loggerInitializations = 0;
		int loggerReplacements = 0;
		int resultsInitializations = 0;
		int hostInitializations = 0;
		int memoryInitializations = 0;
		int initCalls = 0;
		int loadCalls = 0;
		int poolAttempts = 0;
		int poolAllocations = 0;
		int commonlibAllocations = 0;
		std::size_t requestedCapacity = 0;
		std::size_t capacity = 0;
		std::vector<std::string> log;
	} fixture;

	void Check(bool condition, std::string_view message)
	{
		if (!condition)
			throw std::runtime_error(std::string(message));
	}
}

namespace Plugin
{
	constexpr std::string_view NAME = "CommunityShaders";
	constexpr int VERSION = 42;
	constexpr std::string_view BUILD_LABEL = "startup-test";
}

namespace REX::W32
{
	bool IsDebuggerPresent() { return true; }
}

void InitializeLog()
{
	++fixture.loggerInitializations;
	fixture.log.clear();
}

namespace MenuUI::PerformanceResultsPage
{
	struct Store
	{};
	Store& GetStore()
	{
		Check(fixture.loggerInitializations == 1, "The log path must be ready before performance history starts");
		Check(!fixture.initialized, "Performance history must start before SKSE initializes the plugin");
		++fixture.resultsInitializations;
		static Store store;
		return store;
	}
}

namespace logger
{
	template <class... Args>
	void info(std::format_string<Args...> format, Args&&... args)
	{
		fixture.log.push_back(std::format(format, std::forward<Args>(args)...));
	}
}

namespace BuildProvenance
{
	void LogRuntimeIdentity() { fixture.log.emplace_back("Build ID: startup-test-identity"); }
}

namespace Util::Hardware
{
	void InitializeHost() { ++fixture.hostInitializations; }
}

namespace StartupMemoryWarning
{
	void Initialize()
	{
		Check(fixture.hostInitializations == 1, "Memory checks require initialized host capabilities");
		++fixture.memoryInitializations;
	}
}

namespace Util
{
	void LogSystemMemory(const char*) {}

}

namespace SKSE
{
	constexpr int RUNTIME_VR_1_4_15 = 0x010400F0;
	struct PluginInfo
	{
		static constexpr int kVersion = 1;
		int infoVersion = 0;
		const char* name = nullptr;
		int version = 0;
	};
	struct PluginVersionData
	{
		const char* pluginName = nullptr;
		int pluginVersion = 0;
		int runtime = 0;
		constexpr void PluginName(const char* name) { pluginName = name; }
		constexpr void PluginVersion(int version) { pluginVersion = version; }
		constexpr void CompatibleVersions(std::initializer_list<int> versions)
		{
			runtime = versions.size() == 1 ? *versions.begin() : 0;
		}
	};
	struct QueryInterface
	{
		bool editor = false;
		int runtime = 0x010400F1;  // SKSEVR tags the executable version in the low nibble.

		bool IsEditor() const { return editor; }
		int RuntimeVersion() const { return runtime; }
	};
	struct LoadInterface : QueryInterface
	{};
	struct TrampolineInterface
	{
		void* AllocateFromBranchPool(std::size_t capacity) const
		{
			++fixture.poolAttempts;
			fixture.requestedCapacity = capacity;
			return fixture.poolSucceeds ? &fixture : nullptr;
		}
	};
	struct Trampoline
	{
		void set_trampoline(void* memory, std::size_t capacity)
		{
			Check(memory == &fixture, "The SKSE pool allocation must be retained");
			++fixture.poolAllocations;
			fixture.capacity = capacity;
		}
		void create(std::size_t capacity)
		{
			++fixture.commonlibAllocations;
			fixture.capacity = capacity;
		}
	};

	LoadInterface loadInterface;
	const TrampolineInterface* GetTrampolineInterface()
	{
		static const TrampolineInterface interface;
		return fixture.interfacePresent ? &interface : nullptr;
	}
	Trampoline& GetTrampoline()
	{
		static Trampoline trampoline;
		return trampoline;
	}

	struct InitInfo
	{
		bool log{ true };
		bool trampoline{ false };
		std::size_t trampolineSize{ 0 };
	};
	namespace Impl
	{
		struct API
		{
			InitInfo info;
			void InitTrampoline();
		};
#include "commonlib_trampoline_under_test.h"
	}

	void Init(const LoadInterface* interface, InitInfo info)
	{
		Check(interface == &loadInterface, "The SKSE load interface must be forwarded");
		Check(!info.log, "CSX must retain ownership of its startup logger");
		Check(info.trampoline, "Startup must request trampoline storage");
		++fixture.initCalls;
		fixture.initialized = true;
		Impl::API api{ info };
		api.InitTrampoline();
		api.InitTrampoline();
	}

}

namespace REL
{
	struct Module
	{
		int runtime = SKSE::RUNTIME_VR_1_4_15;
		static Module& get()
		{
			static Module instance;
			return instance;
		}
		int version() const { return runtime; }
	};
}

bool Load()
{
	Check(fixture.initialized, "SKSE must be initialized before plugin loading");
	Check(fixture.capacity != 0, "The trampoline must exist before plugin loading");
	++fixture.loadCalls;
	return fixture.loadResult;
}

#define DLLEXPORT
#define SKSE_PLUGIN_LOAD(...) bool SKSEPlugin_Load(__VA_ARGS__)
#define SKSE_PLUGIN_QUERY(...) bool SKSEPlugin_Query(__VA_ARGS__)
#include "plugin_load_under_test.h"

void TestLoad(bool interfacePresent, bool poolSucceeds, bool loadResult)
{
	fixture = {};
	SKSE::PluginInfo info;
	Check(SKSEPlugin_Version.runtime == SKSE::RUNTIME_VR_1_4_15, "Only the VR runtime may be advertised");
	Check(!SKSEPlugin_Query(nullptr, &info) && !SKSEPlugin_Query(&SKSE::loadInterface, nullptr), "Query needs both interfaces");
	Check(!SKSEPlugin_Load(nullptr), "Missing interface must fail before initialization");
	SKSE::loadInterface.editor = true;
	Check(!SKSEPlugin_Query(&SKSE::loadInterface, &info) && !info.name, "Query must reject unsupported hosts without writing metadata");
	Check(!SKSEPlugin_Load(&SKSE::loadInterface), "Editor must fail before initialization");
	SKSE::loadInterface.editor = false;
	// A tagged VR loader cannot make a different patch, SE or AE executable compatible.
	for (const int version : { 0x01040100, 0x01050610, 0x01064920 }) {
		REL::Module::get().runtime = version;
		Check(!SKSEPlugin_Query(&SKSE::loadInterface, &info) && !info.name, "Query must reject unsupported hosts without writing metadata");
		Check(!SKSEPlugin_Load(&SKSE::loadInterface), "Unsupported builds must fail before initialization");
	}
	REL::Module::get().runtime = SKSE::RUNTIME_VR_1_4_15;
	Check(SKSEPlugin_Query(&SKSE::loadInterface, &info) && info.name && info.name == Plugin::NAME &&
			  info.version == Plugin::VERSION && info.infoVersion == SKSE::PluginInfo::kVersion,
		"Query must publish plugin metadata for Skyrim VR");
	Check(!fixture.loggerInitializations && !fixture.initCalls && !fixture.poolAttempts && !fixture.loadCalls &&
			  !fixture.hostInitializations && !fixture.memoryInitializations && !fixture.resultsInitializations,
		"Query and rejected loads must have no startup side effects");
	fixture.interfacePresent = interfacePresent;
	fixture.poolSucceeds = poolSucceeds;
	fixture.loadResult = loadResult;
	Check(SKSEPlugin_Load(&SKSE::loadInterface) == loadResult, "Plugin load failure must propagate");
	Check(fixture.initCalls == 1 && fixture.loadCalls == 1, "Startup must initialize and load once");
	Check(fixture.hostInitializations == 1 && fixture.memoryInitializations == 1, "Startup must initialize host and memory checks once");
	Check(fixture.resultsInitializations == 1, "Performance history must initialize for every startup outcome");
	Check(fixture.loggerInitializations == 1 && fixture.loggerReplacements == 0, "CommonLib must preserve CSX's logger");
	const std::vector<std::string> expectedLog{
		"Loaded CommunityShaders startup-test",
		"Build ID: startup-test-identity"
	};
	Check(fixture.log == expectedLog, "Startup version and Build ID must survive initialization");
	Check(fixture.capacity == kTrampolineCapacity, "The complete hook capacity must be allocated");
	Check(fixture.poolAttempts == (interfacePresent ? 1 : 0), "Only an available SKSE pool may be queried");
	if (interfacePresent)
		Check(fixture.requestedCapacity == kTrampolineCapacity, "SKSE must receive the requested hook capacity");
	Check(fixture.poolAllocations == (interfacePresent && poolSucceeds ? 1 : 0), "Successful SKSE allocations must be reused");
	Check(fixture.commonlibAllocations == (interfacePresent && poolSucceeds ? 0 : 1), "CommonLib must provide the absent or exhausted pool fallback");
}

int main(int argc, char** argv)
{
	try {
		const int scenario = argc == 2 ? std::stoi(argv[1]) : 0;
		Check(scenario >= 0 && scenario < 6, "Startup scenario must be in [0,5]");
		TestLoad(scenario % 3 != 2, scenario % 3 == 0, scenario < 3);
		std::cout << "Plugin startup: scenario " << scenario << " passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
