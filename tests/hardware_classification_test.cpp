#include "Utils/HardwareProfile.h"
#include "hardware_model_coverage.h"
#include <iostream>
#include <limits>
#include <nlohmann/json.hpp>
#include <stdexcept>

using namespace Util::Hardware;
namespace
{
	void Require(bool condition, const char* reason)
	{
		if (!condition)
			throw std::runtime_error(reason);
	}
	Inventory Machine()
	{
		Inventory i;
		i.hostReady = true;
		i.cpu.name = "AMD Ryzen 7 9800X3D 8-Core Processor";
		i.cpu.vendor = "AuthenticAMD";
		i.gpu = { true, "NVIDIA GeForce RTX 3080 Ti", 0x10DE, 1, 0, 0, 12 * GiB, Form::Desktop };
		i.installedRamBytes = 32 * GiB;
		i.usableRamBytes = 32 * GiB - GiB / 4;
		return i;
	}
	void CheckEstimatedGpuRatings()
	{
		const struct
		{
			const char* name;
			unsigned vendor;
			Form form;
			RatingBasis basis;
		} unknowns[]{
			{ "NVIDIA GeForce RTX 6090", 0x10DE, Form::Desktop, RatingBasis::FamilyMemory },
			{ "AMD Radeon RX 10080", 0x1002, Form::Unknown, RatingBasis::FamilyMemory },
			{ "Intel Arc C999 Graphics", 0x8086, Form::Unknown, RatingBasis::FamilyMemory },
			{ "AMD RDNA 99 GPU", 0x1002, Form::Unknown, RatingBasis::DedicatedMemory },
			{ "Future discrete GPU", 0x1234, Form::Unknown, RatingBasis::DedicatedMemory }
		};
		for (const auto& entry : unknowns) {
			for (const auto& [bytes, tier] : { std::pair{ 8 * GiB, Tier::Performance }, { 12 * GiB - 1, Tier::Performance },
					 { 12 * GiB, Tier::Balanced }, { 16 * GiB, Tier::Balanced }, { 20 * GiB, Tier::Balanced },
					 { 20 * GiB + 1, Tier::Quality }, { 24 * GiB, Tier::Quality } }) {
				auto i = Machine();
				i.gpu = { true, entry.name, entry.vendor, 1, 0, 0, bytes, entry.form };
				const auto a = Classify(i);
				Require(!a.gpu.matched && a.gpu.IsEstimated() && a.gpu.basis == entry.basis && a.rendering == tier && a.memoryKnown,
					"unrecognized chips use the explicit VRAM bands and report estimated evidence");
				const auto described = Describe(a);
				Require(described["gpu"]["rating"]["estimated"] == true && described["gpu"]["rating"]["basis"] == Name(entry.basis),
					"inspection exposes the estimate and its basis");
				i.gpu.name = "NVIDIA GeForce RTX 3090";
				i.gpu.vendor = 0x10DE;
				i.gpu.form = Form::Desktop;
				const auto known = Classify(i);
				Require(known.gpu.matched && !known.gpu.IsEstimated() && known.rendering == Tier::Balanced && known.textureMemory == a.textureMemory,
					"exact ratings stay authoritative and equal VRAM gets equal texture guidance");
			}
			auto i = Machine();
			i.gpu = { true, entry.name, entry.vendor, 1, 0, 0, 0, entry.form };
			Require(Classify(i).rendering == Tier::Performance && !Classify(i).memoryKnown && !Classify(i).gpu.IsEstimated(),
				"missing capacity cannot establish a memory estimate");
		}
		auto i = Machine();
		i.gpu.name = "NVIDIA GeForce RTX 3080 Custom";
		auto a = Classify(i);
		Require(a.gpu.IsEstimated() && a.gpu.basis == RatingBasis::KnownVariant && a.rendering == Tier::Balanced,
			"an unfamiliar variant inherits the known 12 GiB variant's rating");
		for (const auto bytes : { 10 * GiB, 24 * GiB }) {
			i.gpu.dedicatedBytes = bytes;
			Require(Classify(i).rendering == Tier::Performance, "more memory alone cannot promote a known chip without a matching catalog variant");
		}
		i.gpu.name = "NVIDIA GeForce RTX 5090 Custom Laptop GPU";
		i.gpu.form = Form::Unknown;
		Require(Classify(i).rendering == Tier::Balanced && Classify(i).gpu.form == Form::Laptop && Classify(i).gpu.IsEstimated(),
			"an unfamiliar laptop variant uses the laptop rating despite large VRAM");
		i.gpu.name = "NVIDIA GeForce RTX 50900";
		i.gpu.form = Form::Desktop;
		i.gpu.dedicatedBytes = 12 * GiB;
		Require(Classify(i).rendering == Tier::Balanced && Classify(i).gpu.basis == RatingBasis::FamilyMemory,
			"a longer model number cannot inherit a known chip by prefix");
		for (const auto& entry : { Gpu{ true, "AMD Radeon 990M Graphics", 0x1002, 1, 0, 0, 64 * GiB },
				 Gpu{ true, "Intel Arc 999V Graphics", 0x8086, 1, 0, 0, 64 * GiB },
				 Gpu{ true, "Intel Graphics", 0x8086, 1, 0, 0, 64 * GiB },
				 Gpu{ true, "Future GPU", 0x1234, 1, 0, 0, 64 * GiB, Form::Integrated },
				 Gpu{ true, "NVIDIA GeForce RTX 5090", 0x1002, 1, 0, 0, 64 * GiB } }) {
			i.gpu = entry;
			Require(Classify(i).rendering == Tier::Performance && !Classify(i).memoryKnown,
				"integrated memory and conflicting vendor evidence cannot promote an estimate");
		}
	}
	void CheckVariantEvidence()
	{
		auto i = Machine();
		i.gpu = { true, "AMD Radeon RX 9070M OC", 0x1002, 1, 0, 0, 24 * GiB };
		auto a = Classify(i);
		Require(a.gpu.IsEstimated() && a.gpu.form == Form::Laptop && a.rendering == Tier::Performance,
			"an unfamiliar mobile variant cannot inherit a desktop-only model rating");
		i.gpu = { true, "NVIDIA GeForce RTX 5090 Laptop GPU OC", 0x10DE, 1, 0, 0, 24 * GiB, Form::Desktop };
		Require(Classify(i).rendering == Tier::Performance && !Classify(i).memoryKnown,
			"a trailing board label cannot hide conflicting mobile evidence");
		i.gpu.form = Form::Unknown;
		Require(Classify(i).rendering == Tier::Balanced && Classify(i).gpu.form == Form::Laptop && Classify(i).gpu.IsEstimated(),
			"a mobile marker before a board label still selects the laptop rating");
		for (const auto name : { "NVIDIA GeForce RTX 3080 12GB Custom", "NVIDIA GeForce RTX 3080 LHR Custom" }) {
			i.gpu = { true, name, 0x10DE, 1, 0, 0, 10 * GiB, Form::Desktop };
			Require(Classify(i).rendering == Tier::Performance, "a variant suffix cannot override detected VRAM evidence");
			i.gpu.dedicatedBytes = 12 * GiB;
			Require(Classify(i).rendering == Tier::Balanced && Classify(i).gpu.IsEstimated(),
				"memory and LHR suffixes resolve to the same matching-VRAM catalog variant");
		}
		for (const auto name : { "AMD Radeon RX 9070S OC", "AMD Radeon RX 9070M XT", "AMD Radeon RX 9070MXT OC" }) {
			i.gpu = { true, name, 0x1002, 1, 0, 0, 24 * GiB };
			Require(Classify(i).gpu.form == Form::Laptop && Classify(i).rendering == Tier::Performance,
				"mobile chip suffixes remain mobile with board and XT labels");
		}
		for (const auto name : { "AMD Radeon RX 9070SUPER", "AMD Radeon RX 9070Mercury" }) {
			i.gpu.name = name;
			Require(Classify(i).gpu.form == Form::Desktop && Classify(i).rendering == Tier::Balanced,
				"alphabetic board labels do not invent mobile evidence");
		}
	}
	void CheckMemoryArchitecture()
	{
		auto i = Machine();
		for (const auto& entry : { Gpu{ true, "Future GPU", 0x1234, 1, 0, 0, 64 * GiB },
				 Gpu{ true, "AMD Radeon RX 10080", 0x1002, 1, 0, 0, 64 * GiB },
				 Gpu{ true, "Intel Arc C999 Graphics", 0x8086, 1, 0, 0, 64 * GiB },
				 Gpu{ true, "NVIDIA GeForce RTX 6090", 0x10DE, 1, 0, 0, 64 * GiB } }) {
			i.gpu = entry;
			i.gpu.unifiedMemory = true;
			const auto a = Classify(i);
			Require(a.rendering == Tier::Performance && !a.memoryKnown && a.textureMemory == Tier::Performance,
				"renderer-confirmed UMA reservations cannot promote unknown GPUs");
			Require(Describe(a)["gpu"]["unifiedMemory"] == true, "inspection reports confirmed UMA");
			i.gpu.unifiedMemory = false;
			Require(Classify(i).rendering == Tier::Quality && Classify(i).memoryKnown,
				"confirmed separate VRAM uses the requested fallback bands");
			Require(Describe(Classify(i))["gpu"]["unifiedMemory"] == false, "confirmed separate memory is distinct from unknown");
			i.gpu.unifiedMemory.reset();
			Require(Describe(Classify(i))["gpu"]["unifiedMemory"].is_null(), "unavailable capability is explicitly unknown");
		}
		for (const auto& entry : { Gpu{ true, "AMD Radeon 990M Graphics", 0x1002, 1, 0, 0, 24 * GiB },
				 Gpu{ true, "Intel Arc 999V Graphics", 0x8086, 1, 0, 0, 24 * GiB } }) {
			i.gpu = entry;
			i.gpu.unifiedMemory = false;
			Require(Classify(i).rendering == Tier::Quality && Classify(i).memoryKnown,
				"actual separate memory takes precedence over speculative unknown-name heuristics");
		}
		i = Machine();
		i.gpu.unifiedMemory = true;
		Require(Classify(i).rendering == Tier::Performance && !Classify(i).memoryKnown,
			"conflicting exact discrete identity and UMA cannot establish a higher tier");
		i.gpu = { true, "AMD Radeon 8060S Graphics", 0x1002, 1, 0, 0, 64 * GiB };
		i.gpu.unifiedMemory = true;
		Require(Classify(i).gpu.matched && Classify(i).gpu.form == Form::Integrated && !Classify(i).memoryKnown,
			"known integrated models retain their catalog rating independently of reserved capacity");
	}
	void CheckBalancedGpuBoundaries()
	{
		const struct
		{
			const char* name;
			unsigned int vendor;
			Form form;
		} boundaryGpus[]{
			{ "NVIDIA GeForce RTX 4090 Laptop GPU", 0x10DE, Form::Laptop },
			{ "NVIDIA GeForce RTX 5080 Laptop GPU", 0x10DE, Form::Laptop },
			{ "NVIDIA GeForce RTX 4070 SUPER", 0x10DE, Form::Desktop },
			{ "NVIDIA GeForce RTX 3080 12 GB", 0x10DE, Form::Desktop },
			{ "NVIDIA Quadro RTX A6000", 0x10DE, Form::Desktop },
			{ "NVIDIA RTX A6000", 0x10DE, Form::Desktop },
			{ "AMD Radeon RX 7900 GRE", 0x1002, Form::Desktop }
		};
		for (const auto& entry : boundaryGpus) {
			auto i = Machine();
			i.gpu = { true, entry.name, entry.vendor, 1, 0, 0, 16 * GiB, entry.form };
			i.cpu = entry.form == Form::Laptop ? Cpu{ "Intel(R) Core(TM) i9-13900HX", "GenuineIntel" } :
			                                     Cpu{ "AMD Ryzen 7 5800X3D 8-Core Processor", "AuthenticAMD" };
			auto a = Classify(i);
			Require(a.gpu.matched && a.gpu.tier == Tier::Balanced && a.gpu.lowerBoundary &&
						a.cpu.tier == Tier::Balanced && a.rendering == Tier::Balanced && !a.cpuDowngrade,
				"lower Balanced GPU paired with a Balanced CPU remains Balanced");
			Require(a.textureMemory == Tier::Balanced, "16 GiB texture guidance remains independent");
			i.cpu = entry.form == Form::Laptop ? Cpu{ "AMD Ryzen 9 9955HX3D", "AuthenticAMD" } : Machine().cpu;
			Require(Classify(i).rendering == Tier::Balanced, "Quality CPU cannot promote a Balanced GPU");
			i.cpu = { "Intel Core i7-11800H", "GenuineIntel" };
			a = Classify(i);
			Require(a.cpu.matched && a.cpu.tier == Tier::Performance && a.rendering == Tier::Performance && a.cpuDowngrade,
				"weak CPU lowers a boundary GPU to Performance");
			i.cpu.name = "Unrated CPU";
			Require(Classify(i).rendering == Tier::Performance && Classify(i).cpuDowngrade, "unknown CPU retains conservative boundary behavior");
		}
		auto i = Machine();
		i.cpu = { "Intel(R) Core(TM) i9-13900HX", "GenuineIntel" };
		i.gpu.name = "NVIDIA GeForce RTX 4090 Laptop GPU";
		i.gpu.form = Form::Unknown;
		Require(Classify(i).rendering == Tier::Balanced, "4090 Laptop plus 13900HX works without a driver form query");
		i.gpu.name = "NVIDIA GeForce RTX 4090";
		i.gpu.form = Form::Laptop;
		Require(Classify(i).rendering == Tier::Balanced, "driver-confirmed laptop identity works without a laptop suffix");
		i.gpu.form = Form::Unknown;
		Require(!Classify(i).gpu.matched, "laptop CPU cannot establish GPU form for an ambiguous brand");
		i.gpu = { true, "NVIDIA GeForce RTX 5090 Laptop GPU", 0x10DE, 1, 0, 0, 24 * GiB, Form::Laptop };
		i.cpu.name = "Intel Core i7-11800H";
		Require(Classify(i).rendering == Tier::Balanced && !Classify(i).cpuDowngrade && !Classify(i).gpu.lowerBoundary,
			"5090 Laptop is above the lower Balanced band and does not receive a blanket mobile penalty");
		for (const auto name : { "NVIDIA GeForce RTX 4080 Laptop GPU", "NVIDIA GeForce RTX 5070 Ti Laptop GPU" }) {
			i.gpu.name = name;
			i.cpu = { "AMD Ryzen 9 9955HX3D", "AuthenticAMD" };
			Require(Classify(i).gpu.matched && Classify(i).rendering == Tier::Performance,
				"slower mobile GPUs remain Performance even with a Quality CPU");
		}
		i = Machine();
		i.gpu = { true, "NVIDIA GeForce RTX 3080", 0x10DE, 0x220A, 0, 0, 12 * GiB, Form::Desktop };
		Require(Classify(i).rendering == Tier::Balanced && Classify(i).textureMemory == Tier::Performance,
			"3080 12 GiB PCI identity selects its compute tier independently of the shared driver name and memory tier");
		for (const auto device : { 0x2206u, 0x2216u, 0u }) {
			i.gpu.device = device;
			i.gpu.dedicatedBytes = 24 * GiB;
			Require(Classify(i).rendering == Tier::Performance, "3080 memory capacity cannot substitute for the faster chip's identity");
		}
		i.gpu.device = 0x220A;
		i.gpu.form = Form::Laptop;
		Require(!Classify(i).gpu.matched, "desktop variant PCI identity cannot promote a conflicting laptop identity");
	}
}
int main()
{
	try {
		CheckBalancedGpuBoundaries();
		CheckEstimatedGpuRatings();
		CheckVariantEvidence();
		CheckMemoryArchitecture();
		auto i = Machine();
		auto a = Classify(i);
		Require(a.rendering == Tier::Balanced && a.gpu.matched && a.cpu.tier == Tier::Quality,
			"3080 Ti is Balanced with a strong CPU; a strong CPU never promotes it");
		Require(a.textureMemory == Tier::Performance && a.ramClassGiB == 32, "memory tiers are independent and reserved RAM retains the installed class");
		for (const auto name : { "NVIDIA GeForce RTX 5090", "NVIDIA GeForce RTX 5080", "NVIDIA GeForce RTX 4090" }) {
			i.gpu.name = name;
			Require(Classify(i).rendering == Tier::Quality, "desktop Quality anchors");
		}
		i.cpu.name = "AMD Ryzen 7 5800X3D 8-Core Processor";
		Require(Classify(i).rendering == Tier::Balanced && Classify(i).cpuDowngrade, "lower Quality GPU drops once with a Balanced CPU");
		i.gpu.name = "NVIDIA GeForce RTX 5090";
		i.cpu.name = "AMD Ryzen 5 5600X 6-Core Processor";
		Require(Classify(i).rendering == Tier::Quality && !Classify(i).cpuDowngrade, "CPU downgrade is restricted to boundary GPUs");
		i.gpu.name = "NVIDIA GeForce RTX 3080 Ti";
		Require(Classify(i).rendering == Tier::Performance, "weak CPU downgrades lower Balanced");
		i = Machine();
		i.gpu.name = "NVIDIA GeForce RTX 5090 Laptop GPU";
		i.gpu.form = Form::Laptop;
		i.gpu.dedicatedBytes = 24 * GiB;
		a = Classify(i);
		Require(a.rendering == Tier::Balanced && a.textureMemory == Tier::Quality && a.gpu.form == Form::Laptop,
			"laptop 5090 uses mobile capability despite its large VRAM allocation");
		i.gpu.form = Form::Unknown;
		Require(Classify(i).rendering == Tier::Balanced, "explicit mobile name survives unavailable driver classification");
		i.gpu.form = Form::Desktop;
		Require(!Classify(i).gpu.matched && Classify(i).rendering == Tier::Performance, "conflicting mobile evidence fails conservatively");
		i.gpu.name = "NVIDIA GeForce RTX 5090";
		i.gpu.form = Form::Unknown;
		Require(!Classify(i).gpu.matched, "suffix-free name cannot establish desktop identity");
		i.gpu.form = Form::Laptop;
		Require(Classify(i).rendering == Tier::Balanced, "driver-confirmed mobile GPU uses mobile table without a name suffix");
		i.gpu.name = "NVIDIA GeForce RTX 5080 Laptop GPU";
		Require(Classify(i).rendering == Tier::Balanced, "5080 Laptop uses its benchmark-based mobile rating");
		i = Machine();
		i.gpu.vendor = 0x1002;
		i.gpu.form = Form::Unknown;
		i.gpu.name = "AMD Radeon RX 7900 XTX";
		Require(Classify(i).rendering == Tier::Balanced, "AMD desktop equivalence");
		i.gpu.name = "AMD Radeon RX 7900M";
		Require(Classify(i).gpu.form == Form::Laptop && Classify(i).rendering == Tier::Performance, "AMD mobile identity remains distinct");
		i.gpu.name = "AMD Radeon RX 9070 XT";
		i.gpu.form = Form::Laptop;
		Require(!Classify(i).gpu.matched, "desktop AMD entry cannot match confirmed laptop form");
		i = Machine();
		for (const auto name : { "NVIDIA GeForce RTX 6090", "NVIDIA GeForce RTX 50900" }) {
			i.gpu.name = name;
			Require(!Classify(i).gpu.matched && Classify(i).rendering == Tier::Balanced && Classify(i).gpu.IsEstimated(), "unknown generations use the 12 GiB memory estimate");
		}
		i.gpu.name = "NVIDIA GeForce RTX 5090 SUPER";
		Require(!Classify(i).gpu.matched && Classify(i).rendering == Tier::Quality && Classify(i).gpu.basis == RatingBasis::KnownVariant,
			"unfamiliar suffixes inherit a known model conservatively and remain estimated");
		i.gpu.name = "NVIDIA GeForce RTX\xE2\x84\xA2 4090";
		Require(Classify(i).gpu.tier == Tier::Quality, "registered branding markers are harmless");
		i.gpu.name = std::string(257, 'x');
		Require(!Classify(i).gpu.matched, "bounded GPU names");
		i = Machine();
		i.gpu.name = "NVIDIA GeForce RTX 4090";
		i.gpu.form = Form::Unknown;
		i.gpu.dedicatedBytes = 24 * GiB;
		Require(!Classify(i).gpu.matched && Classify(i).rendering == Tier::Balanced && Classify(i).gpu.IsEstimated() &&
					Classify(i).memoryKnown && Classify(i).textureMemory == Tier::Quality,
			"ambiguous desktop/mobile identity uses the lower known model rating and retains separate VRAM guidance");
		i = Machine();
		for (const auto name : { "NVIDIA GeForce RTX 5090@Laptop GPU", "NVIDIA GeForce RTX 50/90", "NVIDIA GeForce RTX 5090?" }) {
			i.gpu.name = name;
			Require(!Classify(i).gpu.matched, "unexpected GPU syntax cannot be silently normalized into a higher tier");
		}
		i = Machine();
		i.cpu.vendor = "GenuineIntel";
		i.cpu.name = "13th Gen Intel(R) Core(TM) i9-13900K";
		Require(Classify(i).cpu.tier == Tier::Quality && Classify(i).cpu.form == Form::Desktop, "Intel generation and trademark normalization");
		i.cpu.name = "Intel(R) Core(TM) i9-14900HX";
		Require(Classify(i).cpu.tier == Tier::Balanced && Classify(i).cpu.form == Form::Laptop, "mobile Intel suffix never matches desktop K");
		i.cpu.name = "Intel(R) Core(TM) i5-12600K CPU @ 3.70GHz";
		Require(Classify(i).cpu.tier == Tier::Balanced, "clock suffix is not a performance score");
		i.cpu.name = "Intel(R) Core(TM) i9-15900K";
		Require(!Classify(i).cpu.matched && Classify(i).cpuDowngrade, "unknown CPU selects conservative boundary result");
		i = Machine();
		i.cpu.name = "AMD Ryzen 5 7600 6-Core Processor";
		Require(Classify(i).cpu.tier == Tier::Balanced, "core-count suffix does not consume a numeric CPU model");
		i.cpu.vendor = "GenuineIntel";
		Require(!Classify(i).cpu.matched, "CPU vendor must match model family");
		i = Machine();
		for (const auto name : { "AMD Ryzen 7 7840HS w/ Radeon 780M Graphics", "AMD Ryzen 9 7945HX with Radeon Graphics", "AMD Ryzen 7 8845HS w/ Radeon 780M Graphics" }) {
			i.cpu.name = name;
			Require(Classify(i).cpu.matched && Classify(i).cpu.form == Form::Laptop && Classify(i).cpu.tier == Tier::Balanced,
				"mobile AMD graphics branding must not make a supported CPU unknown");
		}
		i.cpu.name = "AMD Ryzen 7 9800X3D 8-core processor";
		Require(Classify(i).cpu.tier == Tier::Quality, "core-count suffix recognition is case insensitive");
		i.cpu.name = "AMD Ryzen 7 9800X3D @ unknown";
		Require(!Classify(i).cpu.matched, "only a valid clock suffix is ignored");
		i = Machine();
		for (const auto name : { "AMD Ryzen 7 9800X3D 8-Core Processorz", "AMD Ryzen 7 9800X3D X-Core Processor" }) {
			i.cpu.name = name;
			Require(!Classify(i).cpu.matched, "malformed core-count suffix cannot disguise an unknown CPU");
		}
		i.cpu.name = "AMD Ryzen 7 9800X3D " + std::string(300, '8') + "-Core Processor";
		Require(!Classify(i).cpu.matched, "CPU name is bounded before parsing");
		i = Machine();
		i.gpu = { true, "AMD Radeon Graphics", 0x1002, 1, 0, 0, 32 * GiB };
		Require(!Classify(i).memoryKnown && Classify(i).textureMemory == Tier::Performance,
			"unknown integrated GPU reservation cannot become discrete VRAM guidance");
		i = Machine();
		for (const auto& [bytes, tier] : { std::pair{ 12 * GiB, Tier::Performance }, { 12 * GiB + 1, Tier::Balanced },
				 { 16 * GiB, Tier::Balanced }, { 16 * GiB + 1, Tier::Quality } }) {
			i.gpu.dedicatedBytes = bytes;
			Require(Classify(i).textureMemory == tier && Classify(i).rendering == Tier::Balanced, "exact VRAM boundaries never alter rendering tier");
		}
		i.gpu.dedicatedBytes = 0;
		Require(!Classify(i).memoryKnown && Classify(i).textureMemory == Tier::Performance, "missing VRAM does not become Quality");
		i.gpu.form = Form::Integrated;
		i.gpu.dedicatedBytes = 32 * GiB;
		Require(!Classify(i).memoryKnown, "integrated/shared capacity is not a discrete VRAM tier");
		i = Machine();
		for (auto capacity : { 16u, 32u, 64u, 128u }) {
			i.installedRamBytes = capacity * GiB;
			i.usableRamBytes = capacity * GiB - GiB / 4;
			Require(Classify(i).ramClassGiB == std::min(capacity, 64u), "supported RAM tiers account for ordinary reservation");
		}
		i.installedRamBytes = 64 * GiB;
		i.usableRamBytes = 16 * GiB;
		Require(Classify(i).ramClassGiB == 16, "unusable installed capacity cannot inflate cache guidance");
		i.installedRamBytes = 0;
		i.usableRamBytes = 48 * GiB;
		Require(Classify(i).ramClassGiB == 32, "intermediate RAM rounds down to configured tier");
		i.installedRamBytes = i.usableRamBytes = std::numeric_limits<std::uint64_t>::max();
		Require(Classify(i).ramClassGiB == 64, "RAM classification cannot overflow");
		a = Classify({});
		const auto json = Describe(a);
		Require(!json["ready"].get<bool>() && !json["recommendation"]["settingsApplied"].get<bool>() && a.ramClassGiB == 0,
			"uninitialized inspection is explicit and never applies presets");
		const auto schema = DescriptionSchema();
		for (const auto& [key, value] : json.items())
			Require(schema["properties"].contains(key), "shared schema describes every assessment section");
		for (const auto& [key, value] : json["gpu"]["rating"].items())
			Require(schema["properties"]["gpu"]["properties"]["rating"]["properties"].contains(key), "shared schema describes rating confidence and evidence");
		for (const auto& [key, value] : json["gpu"].items())
			Require(schema["properties"]["gpu"]["properties"].contains(key), "shared schema describes every GPU field including memory architecture");
		for (const auto& entry : HardwareCoverage::gpus) {
			i = Machine();
			i.gpu = { true, entry.name, entry.vendor, 1, 0, 0, 24 * GiB, entry.form };
			a = Classify(i);
			if (!a.gpu.matched || a.gpu.tier != entry.tier || a.gpu.form != entry.form)
				throw std::runtime_error(std::string("GPU catalog label: ") + entry.name);
			Require(a.memoryKnown == (entry.form != Form::Integrated), "catalog iGPUs never supply discrete VRAM guidance");
			i.gpu.form = Form::Unknown;
			a = Classify(i);
			if (entry.vendor != 0x10DE) {
				Require(a.gpu.matched && a.gpu.form == entry.form && a.gpu.tier == entry.tier,
					"unambiguous AMD/Intel models classify without NVIDIA driver APIs");
				Require(a.memoryKnown == (entry.form != Form::Integrated), "unconfirmed iGPUs cannot inflate texture memory tier");
			}
		}
		for (const auto& entry : HardwareCoverage::cpus) {
			i = Machine();
			i.cpu.name = entry.name;
			i.cpu.vendor = entry.vendor;
			a = Classify(i);
			if (!a.cpu.matched || a.cpu.tier != entry.tier || a.cpu.form != entry.form)
				throw std::runtime_error(std::string("CPU catalog label: ") + entry.name);
		}
		i = Machine();
		i.cpu = { "Intel(R) Core(TM) i9-13900HX", "GenuineIntel" };
		Require(Classify(i).cpu.matched && Classify(i).cpu.tier == Tier::Balanced && Classify(i).cpu.form == Form::Laptop,
			"13900HX CPUID brand is a matched Balanced laptop CPU");
		i.cpu.name = "Intel(R) Core(TM) Ultra 9 Processor 285HX";
		Require(Classify(i).cpu.matched && Classify(i).cpu.form == Form::Laptop, "middle Processor designation is normalized");
		i.cpu = { "AMD Ryzen AI 9 HX 370 w/ Radeon 890M Graphics", "AuthenticAMD" };
		Require(Classify(i).cpu.matched && Classify(i).cpu.tier == Tier::Balanced, "AI mobile CPU graphics suffix");
		i.cpu.name = "AMD Ryzen AI Max+ 395";
		Require(Classify(i).cpu.matched && Classify(i).cpu.form == Form::Laptop, "plus is a significant model character");
		i.cpu.name = "AMD Ryzen AI Max 395";
		Require(!Classify(i).cpu.matched, "unknown AI variants cannot inherit a plus model");
		i.cpu.name = "AMD Ryzen 9 9950X3D2 16-Core Processor";
		Require(Classify(i).cpu.tier == Tier::Quality, "extended X3D CPUID model matches its catalog label");
		i = Machine();
		i.gpu.name = "NVIDIA GeForce RTX 5090 (notebook)";
		i.gpu.form = Form::Unknown;
		Require(Classify(i).gpu.tier == Tier::Balanced && Classify(i).gpu.form == Form::Laptop,
			"benchmark notebook identity cannot select desktop Quality");
		i.gpu.name = "NVIDIA GeForce RTX 2080 with Max-Q Design";
		Require(Classify(i).gpu.matched && Classify(i).gpu.form == Form::Laptop, "Max-Q is mobile evidence");
		i.gpu.name = "NVIDIA GeForce RTX 50(90)";
		i.gpu.form = Form::Desktop;
		Require(!Classify(i).gpu.matched, "preserved punctuation cannot join model digits");
		i.gpu = { true, "Intel(R) Arc(TM) B580 Graphics", 0x8086, 1, 0, 0, 12 * GiB };
		Require(Classify(i).gpu.matched && Classify(i).memoryKnown, "Intel discrete driver brand");
		i.gpu = { true, "AMD Radeon 8060S Graphics", 0x1002, 1, 0, 0, 64 * GiB };
		Require(Classify(i).gpu.matched && !Classify(i).memoryKnown, "large unified RAM is not dedicated VRAM");
		i.gpu.form = Form::Desktop;
		Require(!Classify(i).gpu.matched && !Classify(i).memoryKnown, "conflicting integrated identity fails conservatively");
		std::cout << "Hardware classification checks passed\n";
		return 0;
	} catch (const std::exception& e) {
		std::cerr << e.what() << '\n';
		return 1;
	}
}
