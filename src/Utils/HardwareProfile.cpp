#include "HardwareProfile.h"
#include "NvidiaApi.h"
#include "SystemMemory.h"
#include "WinApi.h"
#include <nlohmann/json.hpp>

#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <d3d11.h>
#include <dxgi.h>
#include <intrin.h>
#include <mutex>
#include <spdlog/spdlog.h>

namespace Util::Hardware
{
	namespace
	{
		std::atomic<std::shared_ptr<const Assessment>> published;
		std::once_flag hostOnce, graphicsOnce;

		std::optional<bool> ReadUnifiedMemory(ID3D11Device* device)
		{
			D3D11_FEATURE_DATA_D3D11_OPTIONS2 options{};
			if (!device || FAILED(device->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS2, &options, sizeof(options))))
				return std::nullopt;
			return options.UnifiedMemoryArchitecture != FALSE;
		}

		std::string ReadName(const wchar_t* name, std::size_t capacity)
		{
			const auto end = std::find(name, name + capacity, L'\0');
			if (end == name + capacity)
				return {};
			const auto length = static_cast<int>(end - name);
			const auto bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, name, length, nullptr, 0, nullptr, nullptr);
			if (bytes <= 0)
				return {};
			std::string result(bytes, '\0');
			if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, name, length, result.data(), bytes, nullptr, nullptr) != bytes)
				return {};
			return result;
		}
		Cpu ReadCpu()
		{
			Cpu result;
			int info[4]{};
			__cpuid(info, 0);
			const int maximumLeaf = info[0];
			char vendor[13]{};
			std::memcpy(vendor, &info[1], 4);
			std::memcpy(vendor + 4, &info[3], 4);
			std::memcpy(vendor + 8, &info[2], 4);
			result.vendor = vendor;
			if (maximumLeaf >= 1) {
				__cpuid(info, 1);
				const auto signature = static_cast<std::uint32_t>(info[0]);
				const auto baseFamily = (signature >> 8) & 15u;
				result.family = baseFamily + (baseFamily == 15 ? (signature >> 20) & 255u : 0);
				result.model = (signature >> 4) & 15u;
				if (baseFamily == 6 || baseFamily == 15)
					result.model += (signature >> 12) & 240u;
				result.stepping = signature & 15u;
			}
			__cpuid(info, static_cast<int>(0x80000000));
			if (static_cast<unsigned>(info[0]) >= 0x80000004) {
				char name[49]{};
				for (int i = 0; i < 3; ++i) {
					__cpuid(info, static_cast<int>(0x80000002) + i);
					std::memcpy(name + i * 16, info, 16);
				}
				result.name = name;
			}
			result.logicalProcessors = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
			result.performanceLogicalProcessors = GetPerformanceCoreCount();
			return result;
		}

		struct NvidiaSession
		{
			HMODULE module = nullptr;
			decltype(&NvAPI_Unload) unload = nullptr;
			bool initialized = false;
			~NvidiaSession()
			{
				// An unsuccessful unload must retain the matching library reference.
				if (!module)
					return;
				if (initialized && unload() != NVAPI_OK) {
					spdlog::warn("Hardware assessment retained NVAPI after its unload failed.");
					return;
				}
				FreeLibrary(module);
			}
		};
		Form ReadNvidiaForm(const LUID& adapter)
		{
			using namespace NvidiaApi;
			NvidiaSession session;
			session.module = LoadLibraryExW(L"nvapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
			if (!session.module)
				return Form::Unknown;
			const auto query = reinterpret_cast<QueryInterface>(GetProcAddress(session.module, "nvapi_QueryInterface"));
			const auto initialize = Resolve<decltype(&NvAPI_Initialize)>(query, "NvAPI_Initialize");
			session.unload = Resolve<decltype(&NvAPI_Unload)>(query, "NvAPI_Unload");
			const auto enumerate = Resolve<decltype(&NvAPI_EnumLogicalGPUs)>(query, "NvAPI_EnumLogicalGPUs");
			const auto logicalInfo = Resolve<decltype(&NvAPI_GPU_GetLogicalGpuInfo)>(query, "NvAPI_GPU_GetLogicalGpuInfo");
			const auto systemType = Resolve<decltype(&NvAPI_GPU_GetSystemType)>(query, "NvAPI_GPU_GetSystemType");
			if (!initialize || !session.unload || !enumerate || !logicalInfo || !systemType)
				return Form::Unknown;
			session.initialized = initialize() == NVAPI_OK;
			if (!session.initialized)
				return Form::Unknown;
			NvLogicalGpuHandle handles[NVAPI_MAX_LOGICAL_GPUS]{};
			NvU32 count = 0;
			if (enumerate(handles, &count) != NVAPI_OK || count > NVAPI_MAX_LOGICAL_GPUS)
				return Form::Unknown;
			for (NvU32 i = 0; i < count; ++i) {
				if (!handles[i])
					continue;
				LUID id{};
				NV_LOGICAL_GPU_DATA info{};
				info.version = NV_LOGICAL_GPU_DATA_VER;
				info.pOSAdapterId = &id;
				if (logicalInfo(handles[i], &info) != NVAPI_OK || id.LowPart != adapter.LowPart || id.HighPart != adapter.HighPart)
					continue;
				if (info.physicalGpuCount != 1 || !info.physicalGpuHandles[0])
					return Form::Unknown;
				NV_SYSTEM_TYPE type = NV_SYSTEM_TYPE_UNKNOWN;
				if (systemType(info.physicalGpuHandles[0], &type) != NVAPI_OK)
					return Form::Unknown;
				return type == NV_SYSTEM_TYPE_LAPTOP ? Form::Laptop : type == NV_SYSTEM_TYPE_DESKTOP ? Form::Desktop :
				                                                                                       Form::Unknown;
			}
			return Form::Unknown;
		}
	}

	std::shared_ptr<const Assessment> Get()
	{
		return published.load(std::memory_order_acquire);
	}
	nlohmann::json Inspect()
	{
		const auto assessment = Get();
		return { { "hardware", Describe(assessment ? *assessment : Classify({})) } };
	}
	void InitializeHost()
	{
		std::call_once(hostOnce, [] {
			try {
				Inventory inventory;
				inventory.cpu = ReadCpu();
				inventory.installedRamBytes = QueryInstalledPhysicalMemory().value_or(0);
				const auto memory = QuerySystemMemory();
				if (memory.valid)
					inventory.usableRamBytes = memory.physicalTotalBytes;
				inventory.hostReady = true;
				published.store(std::make_shared<const Assessment>(Classify(inventory)), std::memory_order_release);
			} catch (const std::exception& error) {
				spdlog::warn("Hardware assessment unavailable: {}", error.what());
			}
		});
	}
	void InitializeGraphics(const DXGI_ADAPTER_DESC& adapter, ID3D11Device* device)
	{
		InitializeHost();
		try {
			auto name = ReadName(adapter.Description, std::size(adapter.Description));
			if (name.empty() || adapter.VendorId == 0 || adapter.VendorId == 0x1414)
				return;
			// Invalid input must not consume the one successful adapter publication.
			std::call_once(graphicsOnce, [&] {
				const auto previous = Get();
				Inventory inventory = previous ? previous->inventory : Inventory{};
				auto& gpu = inventory.gpu;
				gpu.name = std::move(name);
				gpu.vendor = adapter.VendorId;
				gpu.device = adapter.DeviceId;
				gpu.subsystem = adapter.SubSysId;
				gpu.revision = adapter.Revision;
				gpu.dedicatedBytes = adapter.DedicatedVideoMemory;
				gpu.unifiedMemory = ReadUnifiedMemory(device);
				gpu.valid = true;
				if (gpu.vendor == 0x10DE)
					gpu.form = ReadNvidiaForm(adapter.AdapterLuid);
				const auto assessment = std::make_shared<const Assessment>(Classify(inventory));
				published.store(assessment, std::memory_order_release);
				spdlog::info("[Hardware] GPU={} ({}, {}); CPU={} ({}); rendering={}; texture memory={}; RAM class={} GiB. {}",
					gpu.name, Name(assessment->gpu.form), Name(assessment->gpu.tier), inventory.cpu.name, Name(assessment->cpu.tier),
					Name(assessment->rendering), Name(assessment->textureMemory), assessment->ramClassGiB, assessment->reason);
			});
		} catch (const std::exception& error) {
			spdlog::warn("GPU hardware assessment unavailable: {}", error.what());
		}
	}
}
