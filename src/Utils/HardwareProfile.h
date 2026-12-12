#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <nlohmann/json_fwd.hpp>
#include <string>
#include <string_view>

struct DXGI_ADAPTER_DESC;

namespace Util::Hardware
{
	inline constexpr std::uint32_t PolicyVersion = 2;
	inline constexpr std::uint64_t GiB = 1024ull * 1024 * 1024;

	inline constexpr std::array<std::string_view, 3> TierNames{ "Performance", "Balanced", "Quality" };

	enum class Tier
	{
		Performance,
		Balanced,
		Quality
	};
	enum class Form
	{
		Unknown,
		Desktop,
		Laptop,
		Integrated
	};

	struct Gpu
	{
		bool valid = false;
		std::string name;
		std::uint32_t vendor = 0, device = 0, subsystem = 0, revision = 0;
		std::uint64_t dedicatedBytes = 0;
		Form form = Form::Unknown;
	};
	struct Cpu
	{
		std::string name, vendor;
		std::uint32_t family = 0, model = 0, stepping = 0;
		std::uint32_t logicalProcessors = 0, performanceLogicalProcessors = 0;
	};
	struct Inventory
	{
		bool hostReady = false;
		Gpu gpu;
		Cpu cpu;
		std::uint64_t installedRamBytes = 0, usableRamBytes = 0;
	};
	struct Rating
	{
		Tier tier = Tier::Performance;
		Form form = Form::Unknown;
		bool matched = false;
		bool lowerBoundary = false;
	};
	struct Assessment
	{
		Inventory inventory;
		Rating gpu, cpu;
		Tier rendering = Tier::Performance, textureMemory = Tier::Performance;
		bool cpuDowngrade = false, memoryKnown = false;
		std::uint32_t ramClassGiB = 0;
		std::string reason;
	};

	[[nodiscard]] const char* Name(Tier value) noexcept;
	[[nodiscard]] const char* Name(Form value) noexcept;
	/** Pure, versioned policy; unknown hardware never gains a tier from its name or memory size. */
	[[nodiscard]] Assessment Classify(const Inventory& inventory);
	/** Portable inspection data; includes no adapter LUID, machine identity or live-memory samples. */
	[[nodiscard]] nlohmann::json Describe(const Assessment& assessment);
	/** Shared schema for the read-only hardware assessment. */
	[[nodiscard]] nlohmann::json DescriptionSchema();
	/** Inspect the current assessment without hardware queries or setting changes. */
	[[nodiscard]] nlohmann::json Inspect();
	/** Read the last immutable publication; never queries hardware or applies settings. */
	[[nodiscard]] std::shared_ptr<const Assessment> Get();
	/** Capture CPU and RAM during plugin startup, after static initialization. */
	void InitializeHost();
	/** Complete the assessment with the actual D3D renderer adapter, independent of logging. */
	void InitializeGraphics(const DXGI_ADAPTER_DESC& adapter);
}
