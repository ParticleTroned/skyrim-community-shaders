#include "HardwareModels.h"
#include "StringUtils.h"

#include <algorithm>
#include <array>
#include <nlohmann/json.hpp>

namespace Util::Hardware
{
	namespace
	{
		constexpr std::size_t MaximumModelNameBytes = 256;
		constexpr std::uint32_t NvidiaRtx3080TwelveGiBDevice = 0x220A;

		using namespace Models;

		std::string Normalize(std::string_view name, bool cpuBrand = false)
		{
			if (name.size() > MaximumModelNameBytes || name.find('\0') != name.npos)
				return {};
			std::string result;
			result.reserve(name.size());
			for (std::size_t i = 0; i < name.size(); ++i) {
				// Intel places this designation before or after the model in different brands.
				if (cpuBrand && (i == 0 || name[i - 1] == ' ' || name[i - 1] == '\t') &&
					IEndsWithAsciiInsensitive(name.substr(i, 9), "processor") &&
					(i + 9 == name.size() || name[i + 9] == ' ' || name[i + 9] == '\t')) {
					i += 8;
					continue;
				}
				if (IEndsWithAsciiInsensitive(name.substr(i, 3), "(R)")) {
					i += 2;
					continue;
				}
				if (IEndsWithAsciiInsensitive(name.substr(i, 4), "(TM)")) {
					i += 3;
					continue;
				}
				if (name.substr(i, 2) == "\xC2\xAE") {
					++i;
					continue;
				}
				if (name.substr(i, 3) == "\xE2\x84\xA2") {
					i += 2;
					continue;
				}
				const char ch = name[i];
				if (ch >= 'A' && ch <= 'Z')
					result += static_cast<char>(ch + ('a' - 'A'));
				else if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
						 ch == '(' || ch == ')' || ch == '+' || ch == '\'')
					result += ch;
				else if (ch != ' ' && ch != '\t' && ch != '-')
					return {};
			}
			return result;
		}
		bool Prefix(std::string_view& text, std::string_view prefix)
		{
			if (!text.starts_with(prefix))
				return false;
			text.remove_prefix(prefix.size());
			return true;
		}
		bool Suffix(std::string_view& text, std::string_view suffix)
		{
			if (!text.ends_with(suffix))
				return false;
			text.remove_suffix(suffix.size());
			return true;
		}
		template <std::size_t N>
		Rating Match(std::string_view name, const Model (&models)[N], Form form = Form::Unknown)
		{
			for (const auto& entry : models)
				if (name == entry.name && (form == Form::Unknown || entry.form == form))
					return { entry.tier, entry.form, true, entry.boundary };
			return { .form = form };
		}
		struct GpuRating
		{
			Rating performance;
			bool discrete = false;
		};
		template <std::size_t N>
		GpuRating RateGpuModel(std::string_view name, const Model (&models)[N], Form form, bool requireForm = false)
		{
			const auto known = Match(name, models);
			// Ambiguous desktop/mobile brands can still identify dedicated memory.
			if (form == Form::Unknown && requireForm)
				return { {}, known.matched && known.form != Form::Integrated };
			const auto rating = Match(name, models, form);
			if (!rating.matched && known.matched)
				return {};
			return { rating, rating.form == Form::Desktop || rating.form == Form::Laptop };
		}
		GpuRating RateGpu(const Gpu& gpu)
		{
			if (!gpu.valid)
				return { { .form = gpu.form } };
			const auto normalized = Normalize(gpu.name);
			std::string_view name = normalized;
			if (gpu.vendor == 0x10DE && Prefix(name, "nvidia")) {
				Prefix(name, "geforce");
				Prefix(name, "rtx");
				const bool mobileName = Suffix(name, "laptopgpu") || Suffix(name, "(notebook)") ||
				                        Suffix(name, "(notebookrefresh)") || Suffix(name, "notebook") || Suffix(name, "mobile") ||
				                        Suffix(name, "withmaxqdesign");
				if (mobileName && gpu.form != Form::Unknown && gpu.form != Form::Laptop)
					return {};
				const auto form = mobileName ? Form::Laptop : gpu.form;
				// These 10/12 GiB models share a DXGI brand; the PCI ID distinguishes the faster chip.
				if ((name == "3080" || name == "3080lhr") && gpu.device == NvidiaRtx3080TwelveGiBDevice)
					name = "308012gb";
				return RateGpuModel(name, nvidia, form, true);
			}
			if (gpu.vendor == 0x1002 && Prefix(name, "amd")) {
				Prefix(name, "radeon");
				Prefix(name, "rx");
				Suffix(name, "graphics");
				return RateGpuModel(name, amdGpu, gpu.form);
			}
			if (gpu.vendor == 0x8086 && Prefix(name, "intel")) {
				if (!Match(name, intelGpu).matched)
					Suffix(name, "graphics");
				return RateGpuModel(name, intelGpu, gpu.form);
			}
			return { { .form = gpu.form }, gpu.form == Form::Desktop || gpu.form == Form::Laptop };
		}
		bool StripCpuClock(std::string_view& brand)
		{
			const auto at = brand.find('@');
			if (at == brand.npos)
				return true;
			auto clock = brand.substr(at + 1);
			if (!IEndsWithAsciiInsensitive(clock, "GHz") && !IEndsWithAsciiInsensitive(clock, "MHz"))
				return false;
			clock.remove_suffix(3);
			bool digit = false, dot = false;
			for (char c : clock) {
				if (c >= '0' && c <= '9')
					digit = true;
				else if (c == '.' && !dot)
					dot = true;
				else if (c != ' ' && c != '\t')
					return false;
			}
			if (!digit)
				return false;
			brand = brand.substr(0, at);
			while (!brand.empty() && (brand.back() == ' ' || brand.back() == '\t')) brand.remove_suffix(1);
			return true;
		}
		Rating RateCpu(const Cpu& cpu)
		{
			if (cpu.name.size() > MaximumModelNameBytes || cpu.name.find('\0') != cpu.name.npos)
				return {};
			std::string_view brand = cpu.name;
			while (!brand.empty() && (brand.back() == ' ' || brand.back() == '\t')) brand.remove_suffix(1);
			if (!StripCpuClock(brand))
				return {};
			if (cpu.vendor == "AuthenticAMD") {
				for (const std::string_view graphics : { "Graphics", "780M Graphics", "890M Graphics", "880M Graphics",
						 "8060S Graphics", "8050S Graphics", "680M Graphics", "660M Graphics", "760M Graphics", "740M Graphics" }) {
					if (!IEndsWithAsciiInsensitive(brand, graphics))
						continue;
					const auto prefixEnd = brand.substr(0, brand.size() - graphics.size());
					for (const std::string_view prefix : { " w/ Radeon ", " with Radeon " }) {
						if (IEndsWithAsciiInsensitive(prefixEnd, prefix)) {
							brand = prefixEnd.substr(0, prefixEnd.size() - prefix.size());
							break;
						}
					}
				}
			}
			for (const auto suffix : { " Dual Edition Desktop Processor", " Extreme Edition Processor", " X-series Processor" }) {
				if (IEndsWithAsciiInsensitive(brand, suffix)) {
					brand.remove_suffix(std::string_view(suffix).size());
					break;
				}
			}
			// The explicit core-count suffix must not consume numeric model digits.
			constexpr std::string_view coreSuffix = "-Core Processor";
			if (IEndsWithAsciiInsensitive(brand, coreSuffix)) {
				const auto coreMarker = brand.size() - coreSuffix.size();
				const auto separator = brand.rfind(' ', coreMarker);
				if (separator != brand.npos && separator + 1 < coreMarker &&
					std::all_of(brand.begin() + separator + 1, brand.begin() + coreMarker,
						[](char c) { return c >= '0' && c <= '9'; }))
					brand = brand.substr(0, separator);
			}
			const auto normalized = Normalize(brand, true);
			std::string_view name = normalized;
			Suffix(name, "processor");
			Suffix(name, "cpu");
			if (cpu.vendor == "AuthenticAMD" && Prefix(name, "amd")) {
				Prefix(name, "ryzen");
				return Match(name, amdCpu);
			}
			if (cpu.vendor == "GenuineIntel") {
				const auto generation = name.find("thgenintelcore");
				if (generation != name.npos && generation > 0 && generation <= 2 &&
					std::all_of(name.begin(), name.begin() + generation, [](char c) { return c >= '0' && c <= '9'; }))
					name.remove_prefix(generation + 5);
				if (Prefix(name, "intel")) {
					Prefix(name, "core");
					return Match(name, intelCpu);
				}
			}
			return {};
		}
	}

	const char* Name(Tier value) noexcept
	{
		switch (value) {
		case Tier::Balanced:
			return TierNames[1].data();
		case Tier::Quality:
			return TierNames[2].data();
		default:
			return TierNames[0].data();
		}
	}
	const char* Name(Form value) noexcept
	{
		switch (value) {
		case Form::Desktop:
			return "Desktop";
		case Form::Laptop:
			return "Laptop";
		case Form::Integrated:
			return "Integrated";
		default:
			return "Unknown";
		}
	}
	Assessment Classify(const Inventory& inventory)
	{
		Assessment result;
		result.inventory = inventory;
		const auto gpu = RateGpu(inventory.gpu);
		result.gpu = gpu.performance;
		result.cpu = RateCpu(inventory.cpu);
		result.rendering = result.gpu.tier;
		if (result.gpu.lowerBoundary && result.cpu.tier < result.gpu.tier) {
			result.rendering = result.gpu.tier == Tier::Quality ? Tier::Balanced : Tier::Performance;
			result.cpuDowngrade = true;
		}
		result.memoryKnown = inventory.gpu.valid && inventory.gpu.dedicatedBytes != 0 && gpu.discrete;
		if (result.memoryKnown)
			result.textureMemory = inventory.gpu.dedicatedBytes <= 12 * GiB ? Tier::Performance :
			                       inventory.gpu.dedicatedBytes <= 16 * GiB ? Tier::Balanced :
			                                                                  Tier::Quality;
		const auto installed = inventory.installedRamBytes;
		const auto usable = inventory.usableRamBytes;
		const auto ram = installed && usable >= installed - std::min(installed / 16, GiB) ? installed : usable;
		result.ramClassGiB = ram >= 64 * GiB ? 64 : ram >= 32 * GiB ? 32 :
		                                        ram >= 16 * GiB     ? 16 :
		                                                              0;
		result.reason = !inventory.gpu.valid            ? "Waiting for the rendering GPU." :
		                !result.gpu.matched             ? "GPU model or desktop/laptop identity is uncertain; using Performance." :
		                result.cpuDowngrade             ? (result.cpu.matched ? "GPU is near its tier boundary; the CPU lowers the recommendation one tier." :
																				"GPU is near its tier boundary; an unclassified CPU selects the conservative lower tier.") :
		                result.gpu.form == Form::Laptop ? "Separate laptop rating; configured power and cooling performance are unverified." :
		                                                  "GPU determines the rendering recommendation; memory is assessed separately.";
		return result;
	}

	nlohmann::json Describe(const Assessment& a)
	{
		const auto rating = [](const Rating& r) {
			return nlohmann::json{ { "tier", Name(r.tier) }, { "form", Name(r.form) }, { "matched", r.matched }, { "lowerBoundary", r.lowerBoundary } };
		};
		return { { "policyVersion", PolicyVersion }, { "ready", a.inventory.hostReady && a.inventory.gpu.valid },
			{ "gpu", { { "name", a.inventory.gpu.name }, { "vendorId", a.inventory.gpu.vendor }, { "deviceId", a.inventory.gpu.device },
						 { "subsystemId", a.inventory.gpu.subsystem }, { "revisionId", a.inventory.gpu.revision }, { "rating", rating(a.gpu) },
						 { "dedicatedBytes", a.inventory.gpu.dedicatedBytes }, { "powerLimitKnown", false } } },
			{ "cpu", { { "name", a.inventory.cpu.name }, { "vendor", a.inventory.cpu.vendor }, { "family", a.inventory.cpu.family },
						 { "model", a.inventory.cpu.model }, { "stepping", a.inventory.cpu.stepping }, { "rating", rating(a.cpu) },
						 { "logicalProcessors", a.inventory.cpu.logicalProcessors }, { "performanceLogicalProcessors", a.inventory.cpu.performanceLogicalProcessors } } },
			{ "memory", { { "installedRamBytes", a.inventory.installedRamBytes }, { "usableRamBytes", a.inventory.usableRamBytes },
							{ "ramClassGiB", a.ramClassGiB }, { "vramKnown", a.memoryKnown } } },
			{ "recommendation", { { "renderingTier", Name(a.rendering) }, { "textureMemoryTier", Name(a.textureMemory) },
									{ "cpuDowngrade", a.cpuDowngrade }, { "reason", a.reason }, { "settingsApplied", false } } } };
	}
	nlohmann::json DescriptionSchema()
	{
		using nlohmann::json;
		const json tier{ { "type", "string" }, { "enum", TierNames } };
		const json rating{ { "type", "object" }, { "properties", { { "tier", tier },
																	 { "form", { { "type", "string" }, { "enum", { "Unknown", "Desktop", "Laptop", "Integrated" } } } },
																	 { "matched", { { "type", "boolean" } } }, { "lowerBoundary", { { "type", "boolean" } } } } } };
		const json number{ { "type", "integer" }, { "minimum", 0 } };
		return { { "type", "object" }, { "properties", { { "policyVersion", { { "type", "integer" }, { "const", PolicyVersion } } }, { "ready", { { "type", "boolean" } } },
														   { "gpu", { { "type", "object" }, { "properties", { { "name", { { "type", "string" } } }, { "vendorId", number },
																												{ "deviceId", number }, { "subsystemId", number }, { "revisionId", number }, { "rating", rating },
																												{ "dedicatedBytes", number }, { "powerLimitKnown", { { "const", false } } } } } } },
														   { "cpu", { { "type", "object" }, { "properties", { { "name", { { "type", "string" } } }, { "vendor", { { "type", "string" } } },
																												{ "family", number }, { "model", number }, { "stepping", number }, { "rating", rating },
																												{ "logicalProcessors", number }, { "performanceLogicalProcessors", number } } } } },
														   { "memory", { { "type", "object" }, { "properties", { { "installedRamBytes", number }, { "usableRamBytes", number },
																												   { "ramClassGiB", { { "type", "integer" }, { "enum", { 0, 16, 32, 64 } }, { "description", "Conservative capacity class. Zero means unknown or below 16 GiB; 64 also covers larger systems." } } }, { "vramKnown", { { "type", "boolean" } } } } } } },
														   { "recommendation", { { "type", "object" }, { "properties", { { "renderingTier", tier }, { "textureMemoryTier", tier },
																														   { "cpuDowngrade", { { "type", "boolean" } } }, { "reason", { { "type", "string" } } }, { "settingsApplied", { { "const", false } } } } } } } } } };
	}
}
