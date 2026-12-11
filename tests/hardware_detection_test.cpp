#include <SKSE/Impl/PCH.h>

#include "Utils/NvidiaApi.h"
#include <Windows.h>
#include <dxgi.h>
#include <iostream>
#include <latch>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <thread>

namespace
{
#include <nvapi_interface.h>
	bool missingEntry = false, badCount = false, multiplePhysical = false, unloadFailure = false;
	bool startFailure = false, enumerateFailure = false, typeFailure = false, nullPhysical = false;
	unsigned loads = 0, frees = 0, starts = 0, stops = 0, typeQueries = 0;
	void Require(bool condition, const char* reason)
	{
		if (!condition)
			throw std::runtime_error(reason);
	}
	NvAPI_Status __cdecl Start()
	{
		++starts;
		return startFailure ? NVAPI_ERROR : NVAPI_OK;
	}
	NvAPI_Status __cdecl Stop()
	{
		++stops;
		return unloadFailure ? NVAPI_ERROR : NVAPI_OK;
	}
	NvAPI_Status __cdecl Enumerate(NvLogicalGpuHandle* handles, NvU32* count)
	{
		handles[0] = reinterpret_cast<NvLogicalGpuHandle>(1);
		handles[1] = reinterpret_cast<NvLogicalGpuHandle>(2);
		*count = badCount ? NVAPI_MAX_LOGICAL_GPUS + 1 : 2;
		return enumerateFailure ? NVAPI_ERROR : NVAPI_OK;
	}
	NvAPI_Status __cdecl Information(NvLogicalGpuHandle handle, NV_LOGICAL_GPU_DATA* data)
	{
		Require(data->version == NV_LOGICAL_GPU_DATA_VER, "NVAPI version initialized");
		*static_cast<LUID*>(data->pOSAdapterId) = handle == reinterpret_cast<NvLogicalGpuHandle>(2) ? LUID{ 42, 7 } : LUID{ 11, 3 };
		data->physicalGpuCount = multiplePhysical ? 2 : 1;
		data->physicalGpuHandles[0] = nullPhysical ? nullptr : reinterpret_cast<NvPhysicalGpuHandle>(handle);
		return NVAPI_OK;
	}
	NvAPI_Status __cdecl SystemType(NvPhysicalGpuHandle handle, NV_SYSTEM_TYPE* type)
	{
		++typeQueries;
		Require(handle == reinterpret_cast<NvPhysicalGpuHandle>(2), "query the rendering adapter, not the first NVIDIA GPU");
		*type = NV_SYSTEM_TYPE_LAPTOP;
		return typeFailure ? NVAPI_ERROR : NVAPI_OK;
	}
	void* __cdecl Query(unsigned id)
	{
		for (const auto& entry : nvapi_interface_table) {
			if (entry.id != id)
				continue;
			const std::string_view name = entry.func;
			if (name == "NvAPI_Initialize")
				return reinterpret_cast<void*>(&Start);
			if (name == "NvAPI_Unload")
				return reinterpret_cast<void*>(&Stop);
			if (name == "NvAPI_EnumLogicalGPUs")
				return reinterpret_cast<void*>(&Enumerate);
			if (name == "NvAPI_GPU_GetLogicalGpuInfo")
				return missingEntry ? nullptr : reinterpret_cast<void*>(&Information);
			if (name == "NvAPI_GPU_GetSystemType")
				return reinterpret_cast<void*>(&SystemType);
		}
		return nullptr;
	}
	HMODULE WINAPI Load(LPCWSTR name, HANDLE, DWORD flags)
	{
		Require(std::wstring_view(name) == L"nvapi64.dll" && flags == LOAD_LIBRARY_SEARCH_SYSTEM32, "driver loading is restricted to System32");
		++loads;
		return reinterpret_cast<HMODULE>(1);
	}
	FARPROC WINAPI Address(HMODULE, LPCSTR name)
	{
		Require(std::string_view(name) == "nvapi_QueryInterface", "documented interface entry point");
		return reinterpret_cast<FARPROC>(&Query);
	}
	BOOL WINAPI Free(HMODULE)
	{
		++frees;
		return TRUE;
	}
}
namespace Util
{
	std::uint32_t GetPerformanceCoreCount() { return 4; }
}
#define LoadLibraryExW Load
#define GetProcAddress Address
#define FreeLibrary Free
#include "Utils/HardwareProfile.cpp"
#undef LoadLibraryExW
#undef GetProcAddress
#undef FreeLibrary

int main()
{
	using namespace Util::Hardware;
	try {
		Require(!Get() && !Inspect()["hardware"]["ready"].get<bool>(), "inspection cannot initialize hardware");
		Require(ReadNvidiaForm({ 42, 7 }) == Form::Laptop && typeQueries == 1, "match the complete renderer LUID");
		Require(starts == 1 && stops == 1 && loads == frees, "balance NVAPI and module ownership");
		Require(ReadNvidiaForm({ 42, 8 }) == Form::Unknown && typeQueries == 1, "same low LUID is insufficient");
		missingEntry = true;
		const auto previousStarts = starts;
		Require(ReadNvidiaForm({ 42, 7 }) == Form::Unknown && starts == previousStarts && loads == frees, "missing API retains conservative fallback without initialization");
		missingEntry = false;
		badCount = true;
		Require(ReadNvidiaForm({ 42, 7 }) == Form::Unknown, "bound returned handle count");
		badCount = false;
		multiplePhysical = true;
		Require(ReadNvidiaForm({ 42, 7 }) == Form::Unknown, "ambiguous physical GPUs cannot borrow a mobile identity");
		multiplePhysical = false;
		nullPhysical = true;
		const auto previousTypeQueries = typeQueries;
		Require(ReadNvidiaForm({ 42, 7 }) == Form::Unknown && typeQueries == previousTypeQueries,
			"a null physical handle cannot reach the system-type API");
		nullPhysical = false;
		startFailure = true;
		const auto previousStops = stops;
		Require(ReadNvidiaForm({ 42, 7 }) == Form::Unknown && stops == previousStops && loads == frees,
			"failed initialization frees its module without unloading unowned NVAPI state");
		startFailure = false;
		enumerateFailure = true;
		Require(ReadNvidiaForm({ 42, 7 }) == Form::Unknown && loads == frees, "enumeration failure releases owned state");
		enumerateFailure = false;
		typeFailure = true;
		Require(ReadNvidiaForm({ 42, 7 }) == Form::Unknown && loads == frees, "system-type failure releases owned state");
		typeFailure = false;
		unloadFailure = true;
		Require(ReadNvidiaForm({ 42, 7 }) == Form::Laptop && loads == frees + 1, "failed unload retains driver reference");
		unloadFailure = false;
		InitializeHost();
		const auto host = Get();
		Require(host && host->inventory.hostReady && !host->inventory.gpu.valid, "host capture precedes graphics readiness");
		DXGI_ADAPTER_DESC malformed{};
		malformed.VendorId = 0x10DE;
		const auto previousLoads = loads;
		InitializeGraphics(malformed);
		std::fill(std::begin(malformed.Description), std::end(malformed.Description), L'x');
		InitializeGraphics(malformed);
		malformed.Description[0] = static_cast<wchar_t>(0xD800);
		malformed.Description[1] = L'\0';
		InitializeGraphics(malformed);
		Require(Get() == host && loads == previousLoads, "invalid identity never queries drivers or consumes graphics capture");
		std::atomic<bool> invalid = false;
		std::latch readerStarted{ 1 };
		std::jthread reader([&](std::stop_token stop) {
			if (Get() != host)
				invalid = true;
			readerStarted.count_down();
			while (!stop.stop_requested()) {
				const auto sample = Get();
				if (!sample || !sample->inventory.hostReady ||
					(sample->inventory.gpu.valid && sample->inventory.gpu.name != "AMD Radeon RX 7900 XTX"))
					invalid = true;
			}
		});
		readerStarted.wait();
		DXGI_ADAPTER_DESC adapter{};
		wcscpy_s(adapter.Description, L"AMD Radeon RX 7900 XTX");
		adapter.VendorId = 0x1002;
		adapter.DedicatedVideoMemory = 24 * GiB;
		InitializeGraphics(adapter);
		reader.request_stop();
		reader.join();
		const auto completed = Get();
		Require(!invalid && completed && completed->inventory.gpu.valid && completed->textureMemory == Tier::Quality,
			"publish complete immutable host/graphics assessment to concurrent readers");
		InitializeHost();
		InitializeGraphics({});
		Require(Get() == completed && !Inspect()["hardware"]["recommendation"]["settingsApplied"].get<bool>(), "repeated initialization and inspection do not recapture or apply settings");
		std::cout << "Hardware detection checks passed\n";
		return 0;
	} catch (const std::exception& e) {
		std::cerr << e.what() << '\n';
		return 1;
	}
}
