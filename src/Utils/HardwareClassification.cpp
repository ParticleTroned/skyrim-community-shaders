#include "HardwareProfile.h"
#include "StringUtils.h"

#include <algorithm>
#include <array>
#include <nlohmann/json.hpp>

namespace Util::Hardware
{
	namespace
	{
		constexpr std::size_t MaximumModelNameBytes = 256;

		struct Model
		{
			std::string_view name;
			Tier tier;
			Form form;
			bool boundary = false;
		};
		// GPU bands follow UL Steel Nomad medians and CSX desktop anchors.
		// Mobile parts never inherit desktop entries or gain compute tiers from VRAM.
		constexpr Model nvidia[]{
			{ "5090", Tier::Quality, Form::Desktop },
			{ "5080", Tier::Quality, Form::Desktop, true },
			{ "4090", Tier::Quality, Form::Desktop, true },
			{ "4080super", Tier::Balanced, Form::Desktop }, { "4080", Tier::Balanced, Form::Desktop },
			{ "5070ti", Tier::Balanced, Form::Desktop }, { "5070", Tier::Balanced, Form::Desktop, true },
			{ "4070tisuper", Tier::Balanced, Form::Desktop }, { "4070ti", Tier::Balanced, Form::Desktop, true },
			{ "3090ti", Tier::Balanced, Form::Desktop }, { "3090", Tier::Balanced, Form::Desktop, true },
			{ "3080ti", Tier::Balanced, Form::Desktop, true },
			{ "3080", Tier::Performance, Form::Desktop }, { "3070ti", Tier::Performance, Form::Desktop },
			{ "3070", Tier::Performance, Form::Desktop }, { "3060ti", Tier::Performance, Form::Desktop },
			{ "3060", Tier::Performance, Form::Desktop }, { "3050", Tier::Performance, Form::Desktop },
			{ "4070super", Tier::Performance, Form::Desktop }, { "4070", Tier::Performance, Form::Desktop },
			{ "4060ti", Tier::Performance, Form::Desktop }, { "4060", Tier::Performance, Form::Desktop },
			{ "5060ti", Tier::Performance, Form::Desktop }, { "5060", Tier::Performance, Form::Desktop },
			{ "5050", Tier::Performance, Form::Desktop },
			{ "5090", Tier::Balanced, Form::Laptop, true },
			// Unknown configured power warrants the lower class for boundary mobile models.
			{ "5080", Tier::Performance, Form::Laptop }, { "5070ti", Tier::Performance, Form::Laptop },
			{ "5070", Tier::Performance, Form::Laptop }, { "5060", Tier::Performance, Form::Laptop },
			{ "5050", Tier::Performance, Form::Laptop }, { "4090", Tier::Performance, Form::Laptop },
			{ "4080", Tier::Performance, Form::Laptop }, { "4070", Tier::Performance, Form::Laptop },
			{ "4060", Tier::Performance, Form::Laptop }, { "4050", Tier::Performance, Form::Laptop },
			{ "3080ti", Tier::Performance, Form::Laptop }, { "3080", Tier::Performance, Form::Laptop },
			{ "3070ti", Tier::Performance, Form::Laptop }, { "3070", Tier::Performance, Form::Laptop },
			{ "3060", Tier::Performance, Form::Laptop }, { "3050ti", Tier::Performance, Form::Laptop },
			{ "3050", Tier::Performance, Form::Laptop }
		};
		constexpr Model amdGpu[]{
			{ "9070xt", Tier::Balanced, Form::Desktop }, { "9070", Tier::Balanced, Form::Desktop },
			{ "9070gre", Tier::Balanced, Form::Desktop, true },
			{ "7900xtx", Tier::Balanced, Form::Desktop }, { "7900xt", Tier::Balanced, Form::Desktop },
			{ "7900gre", Tier::Performance, Form::Desktop }, { "7800xt", Tier::Performance, Form::Desktop },
			{ "7700xt", Tier::Performance, Form::Desktop }, { "7600xt", Tier::Performance, Form::Desktop },
			{ "7600", Tier::Performance, Form::Desktop }, { "9060xt", Tier::Performance, Form::Desktop },
			{ "9060", Tier::Performance, Form::Desktop }, { "6950xt", Tier::Performance, Form::Desktop },
			{ "6900xt", Tier::Performance, Form::Desktop }, { "6800xt", Tier::Performance, Form::Desktop },
			{ "6800", Tier::Performance, Form::Desktop }, { "6750xt", Tier::Performance, Form::Desktop },
			{ "6700xt", Tier::Performance, Form::Desktop }, { "6700", Tier::Performance, Form::Desktop },
			{ "6650xt", Tier::Performance, Form::Desktop }, { "6600xt", Tier::Performance, Form::Desktop },
			{ "6600", Tier::Performance, Form::Desktop }, { "6500xt", Tier::Performance, Form::Desktop },
			{ "6400", Tier::Performance, Form::Desktop },
			{ "7900m", Tier::Performance, Form::Laptop }, { "7800m", Tier::Performance, Form::Laptop },
			{ "7600mxt", Tier::Performance, Form::Laptop }, { "7600m", Tier::Performance, Form::Laptop },
			{ "7700s", Tier::Performance, Form::Laptop }, { "7600s", Tier::Performance, Form::Laptop },
			{ "6850mxt", Tier::Performance, Form::Laptop }, { "6800m", Tier::Performance, Form::Laptop },
			{ "6700m", Tier::Performance, Form::Laptop }, { "6600m", Tier::Performance, Form::Laptop },
			{ "6800s", Tier::Performance, Form::Laptop }, { "6700s", Tier::Performance, Form::Laptop },
			{ "6600s", Tier::Performance, Form::Laptop }, { "6500m", Tier::Performance, Form::Laptop }
		};
		constexpr Model amdCpu[]{
			{ "77800x3d", Tier::Quality, Form::Desktop }, { "97950x3d", Tier::Quality, Form::Desktop },
			{ "79800x3d", Tier::Quality, Form::Desktop },
			{ "99950x3d", Tier::Quality, Form::Desktop }, { "99900x3d", Tier::Quality, Form::Desktop },
			{ "75800x3d", Tier::Balanced, Form::Desktop }, { "75700x3d", Tier::Balanced, Form::Desktop },
			{ "57600x3d", Tier::Balanced, Form::Desktop }, { "97900x3d", Tier::Balanced, Form::Desktop },
			{ "57600", Tier::Balanced, Form::Desktop }, { "57600x", Tier::Balanced, Form::Desktop },
			{ "77700", Tier::Balanced, Form::Desktop }, { "77700x", Tier::Balanced, Form::Desktop },
			{ "97900", Tier::Balanced, Form::Desktop }, { "97900x", Tier::Balanced, Form::Desktop },
			{ "97950x", Tier::Balanced, Form::Desktop }, { "59600x", Tier::Balanced, Form::Desktop },
			{ "79700x", Tier::Balanced, Form::Desktop }, { "99900x", Tier::Balanced, Form::Desktop },
			{ "99950x", Tier::Balanced, Form::Desktop },
			{ "55600", Tier::Performance, Form::Desktop }, { "55600x", Tier::Performance, Form::Desktop },
			{ "75700x", Tier::Performance, Form::Desktop }, { "75800x", Tier::Performance, Form::Desktop },
			{ "95900x", Tier::Performance, Form::Desktop }, { "95950x", Tier::Performance, Form::Desktop },
			{ "99955hx3d", Tier::Quality, Form::Laptop }, { "99955hx", Tier::Balanced, Form::Laptop },
			{ "97945hx3d", Tier::Balanced, Form::Laptop }, { "97945hx", Tier::Balanced, Form::Laptop },
			{ "97940hs", Tier::Balanced, Form::Laptop }, { "77840hs", Tier::Balanced, Form::Laptop },
			{ "78845hs", Tier::Balanced, Form::Laptop }
		};
		constexpr Model intelCpu[]{
			{ "i914900k", Tier::Quality, Form::Desktop }, { "i914900kf", Tier::Quality, Form::Desktop },
			{ "i914900ks", Tier::Quality, Form::Desktop }, { "i913900k", Tier::Quality, Form::Desktop },
			{ "i913900kf", Tier::Quality, Form::Desktop }, { "i913900ks", Tier::Quality, Form::Desktop },
			{ "i714700k", Tier::Quality, Form::Desktop }, { "i714700kf", Tier::Quality, Form::Desktop },
			{ "i713700k", Tier::Quality, Form::Desktop }, { "i713700kf", Tier::Quality, Form::Desktop },
			{ "i514600k", Tier::Balanced, Form::Desktop }, { "i514600kf", Tier::Balanced, Form::Desktop },
			{ "i513600k", Tier::Balanced, Form::Desktop }, { "i513600kf", Tier::Balanced, Form::Desktop },
			{ "i712700k", Tier::Balanced, Form::Desktop }, { "i712700kf", Tier::Balanced, Form::Desktop },
			{ "i712700", Tier::Balanced, Form::Desktop }, { "i712700f", Tier::Balanced, Form::Desktop },
			{ "i512600k", Tier::Balanced, Form::Desktop }, { "i512600kf", Tier::Balanced, Form::Desktop },
			{ "i912900k", Tier::Balanced, Form::Desktop }, { "i912900kf", Tier::Balanced, Form::Desktop },
			{ "ultra9285k", Tier::Balanced, Form::Desktop }, { "ultra7265k", Tier::Balanced, Form::Desktop },
			{ "ultra7265kf", Tier::Balanced, Form::Desktop }, { "ultra5245k", Tier::Balanced, Form::Desktop },
			{ "i512400", Tier::Performance, Form::Desktop }, { "i512400f", Tier::Performance, Form::Desktop },
			{ "i913980hx", Tier::Balanced, Form::Laptop }, { "i914900hx", Tier::Balanced, Form::Laptop },
			{ "i913900hx", Tier::Balanced, Form::Laptop }, { "i714700hx", Tier::Balanced, Form::Laptop },
			{ "ultra9285hx", Tier::Balanced, Form::Laptop }, { "ultra9275hx", Tier::Balanced, Form::Laptop }
		};

		std::string Normalize(std::string_view name)
		{
			if (name.size() > MaximumModelNameBytes || name.find('\0') != name.npos)
				return {};
			std::string result;
			result.reserve(name.size());
			for (std::size_t i = 0; i < name.size(); ++i) {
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
				else if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9'))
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
		GpuRating RateGpu(const Gpu& gpu)
		{
			if (!gpu.valid || gpu.form == Form::Integrated)
				return { { .form = gpu.form } };
			const auto normalized = Normalize(gpu.name);
			std::string_view name = normalized;
			if (gpu.vendor == 0x10DE && (Prefix(name, "nvidiageforcertx") || Prefix(name, "nvidiartx"))) {
				const bool mobileName = Suffix(name, "laptopgpu") || Suffix(name, "notebook") || Suffix(name, "mobile");
				if (mobileName && gpu.form == Form::Desktop)
					return {};
				const auto form = mobileName ? Form::Laptop : gpu.form;
				// Desktop/mobile uncertainty changes compute guidance, not known discrete VRAM.
				if (form == Form::Unknown)
					return { {}, Match(name, nvidia).matched };
				return { Match(name, nvidia, form), form == Form::Desktop || form == Form::Laptop };
			}
			if (gpu.vendor == 0x1002 && Prefix(name, "amdradeonrx")) {
				Suffix(name, "graphics");
				const auto rating = Match(name, amdGpu, gpu.form);
				return { rating, rating.form == Form::Desktop || rating.form == Form::Laptop };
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
				for (const auto suffix : { " w/ Radeon 780M Graphics", " with Radeon 780M Graphics",
						 " w/ Radeon Graphics", " with Radeon Graphics" }) {
					if (IEndsWithAsciiInsensitive(brand, suffix)) {
						brand.remove_suffix(std::string_view(suffix).size());
						break;
					}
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
			const auto normalized = Normalize(brand);
			std::string_view name = normalized;
			Suffix(name, "processor");
			Suffix(name, "cpu");
			if (cpu.vendor == "AuthenticAMD" && Prefix(name, "amdryzen")) {
				return Match(name, amdCpu);
			}
			if (cpu.vendor == "GenuineIntel") {
				const auto generation = name.find("thgenintelcore");
				if (generation != name.npos && generation > 0 && generation <= 2 &&
					std::all_of(name.begin(), name.begin() + generation, [](char c) { return c >= '0' && c <= '9'; }))
					name.remove_prefix(generation + 5);
				if (Prefix(name, "intelcore"))
					return Match(name, intelCpu);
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
