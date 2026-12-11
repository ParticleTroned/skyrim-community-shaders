#include "Utils/HardwareProfile.h"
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
}
int main()
{
	try {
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
		Require(Classify(i).rendering == Tier::Performance, "uncertain mobile power uses conservative boundary rating");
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
		for (const auto name : { "NVIDIA GeForce RTX 6090", "NVIDIA GeForce RTX 5090 SUPER", "NVIDIA GeForce RTX 50900" }) {
			i.gpu.name = name;
			Require(!Classify(i).gpu.matched && Classify(i).rendering == Tier::Performance, "unknown generations and suffixes never inherit a higher model tier");
		}
		i.gpu.name = "NVIDIA GeForce RTX\xE2\x84\xA2 4090";
		Require(Classify(i).gpu.tier == Tier::Quality, "registered branding markers are harmless");
		i.gpu.name = std::string(257, 'x');
		Require(!Classify(i).gpu.matched, "bounded GPU names");
		i = Machine();
		i.gpu.name = "NVIDIA GeForce RTX 4090";
		i.gpu.form = Form::Unknown;
		i.gpu.dedicatedBytes = 24 * GiB;
		Require(!Classify(i).gpu.matched && Classify(i).rendering == Tier::Performance &&
					Classify(i).memoryKnown && Classify(i).textureMemory == Tier::Quality,
			"known discrete VRAM stays independent of unavailable desktop/mobile identification");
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
		std::cout << "Hardware classification checks passed\n";
		return 0;
	} catch (const std::exception& e) {
		std::cerr << e.what() << '\n';
		return 1;
	}
}
