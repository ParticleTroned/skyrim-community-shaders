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
					return { entry.tier, entry.form, true, entry.boundary, RatingBasis::ExactModel };
			return { .form = form };
		}
		struct GpuRating
		{
			Rating performance;
			bool discrete = false;
		};
		bool HasMobileName(std::string_view name)
		{
			for (std::size_t i = 0; i < name.size(); ++i) {
				for (const std::string_view marker : { "laptop", "notebook", "mobile", "max-q", "max q", "maxq" })
					if (IEndsWithAsciiInsensitive(name.substr(i, marker.size()), marker))
						return true;
				if (i == 0 || name[i - 1] < '0' || name[i - 1] > '9' ||
					(name[i] != 'm' && name[i] != 'M' && name[i] != 's' && name[i] != 'S'))
					continue;
				auto end = i + 1;
				if (IEndsWithAsciiInsensitive(name.substr(end, 2), "xt"))
					end += 2;
				// Preserve token boundaries so SUPER and board names cannot imply a laptop.
				if (end == name.size() || name[end] == ' ' || name[end] == '\t' || name[end] == '-' || name[end] == '(')
					return true;
			}
			return false;
		}
		std::size_t MemorySuffixEnd(std::string_view suffix)
		{
			const auto digits = suffix.find_first_not_of("0123456789");
			return digits != 0 && digits != suffix.npos && suffix.substr(digits).starts_with("gb") ? digits + 2 : 0;
		}
		GpuRating EstimateMemory(const Gpu& gpu, Form form, bool family)
		{
			if (form == Form::Integrated || !gpu.dedicatedBytes)
				return { { .form = form } };
			const auto tier = gpu.dedicatedBytes < 12 * GiB  ? Tier::Performance :
			                  gpu.dedicatedBytes <= 20 * GiB ? Tier::Balanced :
			                                                   Tier::Quality;
			return { { tier, form, false, false, family ? RatingBasis::FamilyMemory : RatingBasis::DedicatedMemory }, true };
		}
		bool IsVariantSuffix(std::string_view suffix)
		{
			if (suffix.empty())
				return false;
			if ((suffix.front() >= 'a' && suffix.front() <= 'z') || suffix.front() == '(')
				return true;
			return MemorySuffixEnd(suffix) != 0;
		}
		template <std::size_t N>
		std::string_view VariantBase(std::string_view name, const Model (&models)[N])
		{
			std::string_view base;
			for (const auto& entry : models) {
				if (entry.name.size() <= base.size() || !name.starts_with(entry.name) || entry.name == name)
					continue;
				const auto suffix = name.substr(entry.name.size());
				if (suffix == "lhr" || MemorySuffixEnd(suffix) == suffix.size())
					base = entry.name;
			}
			return base.empty() ? name : base;
		}
		template <std::size_t N>
		Rating ConservativeModel(std::string_view name, const Model (&models)[N])
		{
			Rating result;
			bool found = false, mobile = false;
			for (const auto& entry : models) {
				if (entry.name != name || entry.form == Form::Integrated)
					continue;
				mobile |= entry.form == Form::Laptop;
				if (!found || entry.tier < result.tier) {
					result = { entry.tier, Form::Unknown, false, entry.boundary, RatingBasis::KnownVariant };
					found = true;
				} else if (entry.tier == result.tier)
					result.lowerBoundary |= entry.boundary;
			}
			if (found && !mobile) {
				result.tier = Tier::Performance;
				result.lowerBoundary = false;
			}
			return result;
		}
		template <std::size_t N>
		GpuRating RateGpuModel(std::string_view name, const Model (&models)[N], const Gpu& gpu, bool family, bool requireForm = false)
		{
			const auto known = Match(name, models);
			auto form = gpu.unifiedMemory.value_or(false) ? Form::Integrated : gpu.form;
			if (form != Form::Integrated && known.form != Form::Integrated && HasMobileName(gpu.name)) {
				if (form == Form::Desktop)
					return {};
				form = Form::Laptop;
			}
			if (known.matched) {
				if (form == Form::Unknown && requireForm)
					return { ConservativeModel(name, models), known.form != Form::Integrated };
				const auto rating = Match(name, models, form);
				if (!rating.matched)
					return {};
				return { rating, rating.form != Form::Integrated };
			}
			std::string_view base;
			for (const auto& entry : models)
				if (entry.name.size() > base.size() && name.starts_with(entry.name) && IsVariantSuffix(name.substr(entry.name.size())))
					base = entry.name;
			if (!base.empty()) {
				const auto source = Match(base, models);
				if (source.form == Form::Integrated || form == Form::Integrated)
					return { { .form = Form::Integrated } };
				base = VariantBase(base, models);
				auto rating = form == Form::Unknown && requireForm ? ConservativeModel(base, models) : Match(base, models, form);
				if (!rating.matched && rating.basis == RatingBasis::Unclassified)
					rating.form = form;
				else if (!(form == Form::Unknown && requireForm) && gpu.dedicatedBytes && gpu.dedicatedBytes % GiB == 0) {
					const auto peer = Match(std::string(base) + std::to_string(gpu.dedicatedBytes / GiB) + "gb", models, rating.form);
					if (peer.matched)
						rating = peer;
				}
				rating.matched = false;
				rating.basis = RatingBasis::KnownVariant;
				return { rating, true };
			}
			return EstimateMemory(gpu, form, family);
		}
		GpuRating RateGpu(const Gpu& gpu)
		{
			if (!gpu.valid || !gpu.vendor || gpu.vendor == 0x1414)
				return { { .form = gpu.form } };
			const auto normalized = Normalize(gpu.name);
			if (normalized.empty())
				return { { .form = gpu.form } };
			if ((normalized.starts_with("nvidia") && gpu.vendor != 0x10DE) ||
				(normalized.starts_with("amd") && gpu.vendor != 0x1002) ||
				(normalized.starts_with("intel") && gpu.vendor != 0x8086))
				return {};
			std::string_view name = normalized;
			if (gpu.vendor == 0x10DE && Prefix(name, "nvidia")) {
				const bool geforce = Prefix(name, "geforce");
				const bool family = Prefix(name, "rtx") || geforce;
				for (const auto suffix : { "laptopgpu", "(notebook)", "(notebookrefresh)", "notebook", "mobile", "withmaxqdesign" })
					if (Suffix(name, suffix))
						break;
				// These 10/12 GiB models share a DXGI brand; the PCI ID distinguishes the faster chip.
				if ((name == "3080" || name == "3080lhr") && gpu.device == NvidiaRtx3080TwelveGiBDevice)
					name = "308012gb";
				return RateGpuModel(name, nvidia, gpu, family, true);
			}
			if (gpu.vendor == 0x1002 && Prefix(name, "amd")) {
				Prefix(name, "radeon");
				const bool family = Prefix(name, "rx");
				Suffix(name, "graphics");
				if (name.empty() && gpu.unifiedMemory != false)
					return { { .form = Form::Integrated } };
				if (gpu.unifiedMemory != false && !family && !Match(name, amdGpu).matched && !name.empty() && name.front() >= '0' && name.front() <= '9' &&
					(name.ends_with('m') || name.ends_with('s')))
					return { { .form = Form::Integrated } };
				return RateGpuModel(name, amdGpu, gpu, family);
			}
			if (gpu.vendor == 0x8086 && Prefix(name, "intel")) {
				if (!Match(name, intelGpu).matched)
					Suffix(name, "graphics");
				if (gpu.unifiedMemory != false && !Match(name, intelGpu).matched && (name.empty() || name.starts_with("uhd") || name.starts_with("hd") || name.starts_with("iris") || (name.starts_with("arc") && name.size() > 3 && name[3] >= '0' && name[3] <= '9')))
					return { { .form = Form::Integrated } };
				return RateGpuModel(name, intelGpu, gpu, name.starts_with("arc"));
			}
			return EstimateMemory(gpu, gpu.unifiedMemory.value_or(false) ? Form::Integrated : gpu.form, false);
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
	const char* Name(RatingBasis value) noexcept
	{
		const auto index = static_cast<unsigned>(value);
		return RatingBasisNames[index < RatingBasisNames.size() ? index : 0].data();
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
		result.memoryKnown = inventory.gpu.valid && inventory.gpu.dedicatedBytes != 0 && gpu.discrete && !inventory.gpu.unifiedMemory.value_or(false);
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
		                result.gpu.IsEstimated()        ? (result.gpu.basis == RatingBasis::KnownVariant ?
																  "Estimated from a known model variant and its desktop/laptop rating; a catalog variant with the same VRAM takes precedence." :
																  "Estimated from dedicated VRAM: below 12 GiB is Performance, 12 through 20 GiB is Balanced, above 20 GiB is Quality.") :
		                !result.gpu.matched             ? "GPU identity or dedicated memory is unavailable or conflicting; using Performance." :
		                result.cpuDowngrade             ? (result.cpu.matched ? "GPU is near its tier boundary; the CPU lowers the recommendation one tier." :
																				"GPU is near its tier boundary; an unclassified CPU selects the conservative lower tier.") :
		                result.gpu.form == Form::Laptop ? "Separate laptop rating; configured power and cooling performance are unverified." :
		                                                  "GPU determines the rendering recommendation; memory is assessed separately.";
		if (result.gpu.IsEstimated() && result.cpuDowngrade)
			result.reason += " The CPU lowers the boundary recommendation one tier.";
		return result;
	}

	nlohmann::json Describe(const Assessment& a)
	{
		const auto rating = [](const Rating& r) {
			return nlohmann::json{ { "tier", Name(r.tier) }, { "form", Name(r.form) }, { "matched", r.matched }, { "lowerBoundary", r.lowerBoundary },
				{ "estimated", r.IsEstimated() }, { "basis", Name(r.basis) } };
		};
		return { { "policyVersion", PolicyVersion }, { "ready", a.inventory.hostReady && a.inventory.gpu.valid },
			{ "gpu", { { "name", a.inventory.gpu.name }, { "vendorId", a.inventory.gpu.vendor }, { "deviceId", a.inventory.gpu.device },
						 { "subsystemId", a.inventory.gpu.subsystem }, { "revisionId", a.inventory.gpu.revision }, { "rating", rating(a.gpu) },
						 { "dedicatedBytes", a.inventory.gpu.dedicatedBytes },
						 { "unifiedMemory", a.inventory.gpu.unifiedMemory ? nlohmann::json(*a.inventory.gpu.unifiedMemory) : nlohmann::json(nullptr) },
						 { "powerLimitKnown", false } } },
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
																	 { "matched", { { "type", "boolean" } } }, { "lowerBoundary", { { "type", "boolean" } } },
																	 { "estimated", { { "type", "boolean" } } }, { "basis", { { "type", "string" }, { "enum", RatingBasisNames } } } } } };
		const json number{ { "type", "integer" }, { "minimum", 0 } };
		return { { "type", "object" }, { "properties", { { "policyVersion", { { "type", "integer" }, { "const", PolicyVersion } } }, { "ready", { { "type", "boolean" } } },
														   { "gpu", { { "type", "object" }, { "properties", { { "name", { { "type", "string" } } }, { "vendorId", number },
																												{ "deviceId", number }, { "subsystemId", number }, { "revisionId", number }, { "rating", rating },
																												{ "dedicatedBytes", number }, { "unifiedMemory", { { "type", { "boolean", "null" } } } }, { "powerLimitKnown", { { "const", false } } } } } } },
														   { "cpu", { { "type", "object" }, { "properties", { { "name", { { "type", "string" } } }, { "vendor", { { "type", "string" } } },
																												{ "family", number }, { "model", number }, { "stepping", number }, { "rating", rating },
																												{ "logicalProcessors", number }, { "performanceLogicalProcessors", number } } } } },
														   { "memory", { { "type", "object" }, { "properties", { { "installedRamBytes", number }, { "usableRamBytes", number },
																												   { "ramClassGiB", { { "type", "integer" }, { "enum", { 0, 16, 32, 64 } }, { "description", "Conservative capacity class. Zero means unknown or below 16 GiB; 64 also covers larger systems." } } }, { "vramKnown", { { "type", "boolean" } } } } } } },
														   { "recommendation", { { "type", "object" }, { "properties", { { "renderingTier", tier }, { "textureMemoryTier", tier },
																														   { "cpuDowngrade", { { "type", "boolean" } } }, { "reason", { { "type", "string" } } }, { "settingsApplied", { { "const", false } } } } } } } } } };
	}
}
