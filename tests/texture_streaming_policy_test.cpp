#include "Features/TextureStreaming/ConsumerInventory.h"
#include "Features/TextureStreaming/Diagnostics.h"
#include "Features/TextureStreaming/Policy.h"
#include "Features/TextureStreaming/Settings.h"
#include "Utils/GpuMemoryBudget.h"
#include <cmath>
#include <iostream>
#include <memory>
#include <stdexcept>

namespace P = TextureStreamingPolicy;
using Memory = Util::GpuMemoryBudget;
void Require(bool condition, const char* message)
{
	if (!condition)
		throw std::runtime_error(message);
}
void CheckTextureCoverageOptions()
{
	using namespace StreamingTextures;
	const auto paths = PathExclusions::FromText(" Data/Textures/Actors/Character/Face \nactors\\character\\face\n\nARMOR/MyPack");
	Require(paths.Paths().size() == 2 && paths.Matches("textures\\actors\\character\\face.dds") && paths.Matches("textures\\armor\\mypack\\mail.dds") &&
				!paths.Matches("textures\\architecture\\wall.dds"),
		"Exclusion normalization, duplicate removal or fragment matching failed");
	Require(PathExclusions::FromText("\n \r\n").Paths().empty(), "Blank exclusion lines became catch-all patterns");
	Options options;
	options.excludedPaths = paths;
	const auto snapshot = options;
	options.excludedPaths = {};
	Require(!options.excludedPaths.Matches("textures\\armor\\mypack\\mail.dds") && snapshot.excludedPaths == paths,
		"Changing exclusions mutated an in-flight immutable settings snapshot");
	Require(ParseOptions(SerializeOptions(snapshot)) == snapshot, "Custom exclusions did not round-trip");
	for (const auto global : P::MinimumSizeChoices) {
		options.minimumSize = global;
		for (const auto character : { 0u, 256u, 512u, 1024u, 2048u, 4096u })
			for (const auto clothing : { 0u, 256u, 512u, 1024u, 2048u, 4096u }) {
				options.characterMinimumSize = character;
				options.clothingMinimumSize = clothing;
				Require(ParseOptions(SerializeOptions(options)) == options &&
							MinimumSizeForCategories(options, Characters) == (character ? character : global) &&
							MinimumSizeForCategories(options, Clothing) == (clothing ? clothing : global) &&
							MinimumSizeForCategories(options, Characters | Clothing) == std::max(character ? character : global, clothing ? clothing : global) &&
							MinimumSizeForCategories(options, LandscapeStatics) == global,
					"Actor floor selection failed inheritance, shared-category maximum or persistence");
			}
	}
	const auto rejects = [](const nlohmann::json& paths) {
		auto serialized = SerializeOptions({});
		serialized["excludedPaths"] = paths;
		try {
			(void)ParseOptions(serialized);
		} catch (const std::invalid_argument&) {
			return true;
		}
		return false;
	};
	for (const auto& value : { nlohmann::json(nullptr), nlohmann::json(true), nlohmann::json("armor"), nlohmann::json::object(),
			 nlohmann::json::array({ true }), nlohmann::json::array({ "" }), nlohmann::json::array({ " " }),
			 nlohmann::json::array({ "../armor" }), nlohmann::json::array({ "*.dds" }), nlohmann::json::array({ "C:/textures" }),
			 nlohmann::json::array({ "/armor" }), nlohmann::json::array({ "textures/" }), nlohmann::json::array({ "a\nb" }),
			 nlohmann::json::array({ std::string("a\0b", 3) }), nlohmann::json::array({ std::string(261, 'a') }) })
		Require(rejects(value), "Malformed exclusion crossed the settings boundary");
	Require(rejects(std::vector<std::string>(65, "armor")) && rejects(std::vector<std::string>(32, std::string(260, 'a'))),
		"Exclusion count or aggregate-size limit was bypassed");
	Require(!rejects(std::vector<std::string>(64, "armor")) && !rejects(std::vector<std::string>{ std::string(260, 'a') }),
		"Valid exclusion limits were rejected");
	bool textRejected = false;
	try {
		(void)PathExclusions::FromText(std::string(PathExclusions::MaximumTextLength + 1, '\n'));
	} catch (const std::invalid_argument&) {
		textRejected = true;
	}
	Require(textRejected, "Oversized editor input crossed its bound");
}

void CheckRestorationPolicies()
{
	constexpr auto m = P::MiB;
	constexpr auto reserve = 1024 * m;
	const auto fits = [&](std::uint64_t free, std::uint64_t pending, bool required, bool urgent, bool priority = false) {
		return Memory::StreamingFits(8192 * m, 8192 * m - free, pending, 128 * m, true, required, priority, 0, reserve, urgent);
	};
	Require(!fits(1024 * m, 0, true, false) && fits(1024 * m, 0, true, true), "Urgent detail did not receive its bounded allowance");
	Require(!fits(896 * m, 0, true, true), "Urgent detail crossed its remaining reserve");
	Require(!fits(1024 * m, 128 * m, true, true), "Separate urgent restores spent the allowance twice");
	Require(!fits(1024 * m, 0, false, true) && !fits(1024 * m, 0, true, true, true), "Urgency bypassed optional refill or priority constraints");
	Require(!Memory::StreamingFits(8192 * m, 7808 * m, 0, 128 * m, true, true, false, 0, 256 * m, true),
		"Minimum reserve was borrowable");
	Require(!Memory::StreamingFits(UINT64_MAX, UINT64_MAX - 1, 2, m, true, true, false, 0, reserve, true),
		"Urgent overlap overflow was admitted");
	Require(P::UrgentRestore(true, false, 2.0) && P::UrgentRestore(true, true, 1.0), "Urgent demand or preview was missed");
	Require(!P::UrgentRestore(false, true, 64) && !P::UrgentRestore(true, false, 1.999) &&
				!P::UrgentRestore(true, false, std::numeric_limits<double>::infinity()) &&
				!P::UrgentRestore(true, false, std::numeric_limits<double>::quiet_NaN()),
		"Nonurgent or invalid demand authorized reserve spending");

	Memory::Snapshot memory;
	memory.result = S_OK;
	memory.local.Budget = 8192 * m;
	memory.local.CurrentUsage = 6144 * m;
	memory.pendingBytes = 512 * m;
	memory.generation = 1;
	memory.sequence = 7;
	memory.sampledAtMs = 1000;
	P::AdmissionRetry retry;
	retry.Block(1000, memory);
	Require(!retry.Ready(1100, memory, true, true), "Unchanged capacity caused an early retry");
	++memory.sequence;
	Require(!retry.Ready(1100, memory, true, true), "A new sample alone caused an early retry");
	memory.pendingBytes = 0;
	Require(retry.Ready(1100, memory, true, true), "Retired pending allocation did not unblock restoration");
	Require(!retry.Ready(1100, memory, false, true) && !retry.Ready(1100, memory, true, false),
		"Disabled early retry or insufficient capacity bypassed the wait");
	memory.generation = 2;
	Require(!retry.Ready(1100, memory, true, true), "Another device generation authorized an early retry");
	memory.generation = 1;
	memory.sequence = 6;
	Require(!retry.Ready(1100, memory, true, true), "An older sample authorized an early retry");
	memory.sequence = 8;
	Require(!retry.Ready(1501, memory, true, true) && retry.Ready(2000, memory, false, false),
		"Stale capacity authorized an early retry or normal retry never expired");
	retry.Block(UINT64_MAX - 10, memory);
	Require(retry.afterMs == UINT64_MAX, "Memory retry overflowed its deadline");

	P::RestorationHold hold;
	hold.Published(2, 0, 1000);
	const auto held = [&](std::uint64_t now, bool pressure = false, unsigned cap = 0) {
		memory.sampledAtMs = now;
		return hold.Limit(now, memory, reserve, pressure, 0, 2, cap) < 2;
	};
	Require(held(30999) && !held(31000) && !held(999), "Restoration hold exceeded its 30-second lifetime");
	memory.pendingBytes = 512 * m;
	Require(held(15999) && !held(16000), "Pending allocations did not shorten the hold to 15 seconds");
	memory.recoveryDemandBytes = 512 * m;
	Require(!held(1001), "Soft recovery demand did not release the hold at reserve");
	memory.pendingBytes = memory.recoveryDemandBytes = 0;
	Require(!held(1001, true) && held(1001, false, 1) &&
				hold.Limit(1001, memory, reserve, false, 0, 2, 1) == 1,
		"Pressure blocked reclamation or a cap authorized excessive distance reduction");
	memory.priorityWork = true;
	Require(!held(1001), "Priority rendering retained the hold");
	memory.priorityWork = false;
	memory.result = E_FAIL;
	Require(!held(1001), "Unknown capacity retained the hold");
	memory.result = S_OK;
	hold.Published(0, 1, 1001);
	Require(hold.restoredAtMs == 1000 && held(1002) &&
				hold.Limit(1002, memory, reserve, false, 1, 2, 1) == 1 && !held(31000),
		"A cap reduction erased or renewed restoration protection");

	auto options = StreamingTextures::SerializeOptions({});
	for (const auto* key : { "retryOnHeadroom", "urgentRestores", "adaptiveRestoreHold" }) {
		options[key] = false;
		Require(StreamingTextures::SerializeOptions(StreamingTextures::ParseOptions(options)) == options, "Restoration switch did not round-trip");
		options[key] = 1;
		bool rejected = false;
		try {
			(void)StreamingTextures::ParseOptions(options);
		} catch (const std::invalid_argument&) {
			rejected = true;
		}
		Require(rejected, "Restoration switch accepted a numeric value");
		options[key] = true;
	}
}
void CheckConsumerOwnership()
{
	StreamingTextures::ConsumerInventory<std::shared_ptr<int>> inventory;
	inventory.Observe(1, 0);
	inventory.scanning.push_back(std::make_shared<int>(10));
	std::weak_ptr<int> first = inventory.scanning.front();
	inventory.Promote(0);
	Require(inventory.committed.empty() && first.use_count() == 1, "Incomplete scan lost ownership or became visible");
	inventory.Observe(2, 1);
	Require(inventory.verified == 1 && first.use_count() == 1 && inventory.scanning.empty(), "Lazy promotion changed consumer ownership");
	inventory.scanning.push_back(inventory.committed.front());
	Require(first.use_count() == 2, "Rescan did not retain the shared consumer");
	const auto firstCapacity = inventory.committed.capacity();
	const auto secondCapacity = inventory.scanning.capacity();
	inventory.Promote(2);
	Require(first.use_count() == 1 && inventory.scanning.empty(), "Promotion retained the old reference to a shared consumer");
	Require(inventory.committed.capacity() == secondCapacity && inventory.scanning.capacity() == firstCapacity,
		"Promotion discarded naturally grown consumer capacity");
	const auto* committedBuffer = inventory.committed.data();
	inventory.Promote(2);
	Require(first.use_count() == 1 && inventory.committed.data() == committedBuffer, "Repeated promotion changed the committed scan");

	inventory.Observe(3, 2);
	inventory.scanning.push_back(std::make_shared<int>(30));
	std::weak_ptr<int> abandoned = inventory.scanning.front();
	const auto* scanBuffer = inventory.scanning.data();
	inventory.Promote(2);
	Require(first.use_count() == 1 && abandoned.use_count() == 1, "Incomplete rescan replaced committed ownership");
	inventory.Observe(4, 2);
	Require(abandoned.expired() && first.use_count() == 1 && inventory.verified == 2, "Interrupted scan leaked consumers or replaced the committed scan");
	inventory.scanning.push_back(std::make_shared<int>(40));
	std::weak_ptr<int> replacement = inventory.scanning.front();
	Require(inventory.scanning.data() == scanBuffer, "Interrupted scan discarded reusable storage");
	inventory.Promote(4);
	Require(first.expired() && replacement.use_count() == 1 && inventory.scanning.empty(), "Retired consumers survived completed replacement");
	Require(inventory.committed.data() == scanBuffer, "Promotion copied consumers into another allocation");
	inventory.Observe(5, 4);
	inventory.scanning.push_back(std::make_shared<int>(50));
	std::weak_ptr<int> pending = inventory.scanning.front();
	Require(inventory.scanning.data() == committedBuffer, "Next scan did not reuse retired committed storage");
	const auto committedCapacity = inventory.committed.capacity();
	const auto scanningCapacity = inventory.scanning.capacity();
	inventory.Clear();
	Require(replacement.expired() && pending.expired() && !inventory.seen && !inventory.verified,
		"Clear retained consumers or scan generations");
	Require(inventory.committed.capacity() == committedCapacity && inventory.scanning.capacity() == scanningCapacity,
		"Clear changed the capacity retention policy");
	inventory.Observe(6, 0);
	inventory.scanning.push_back(std::make_shared<int>(60));
	std::weak_ptr<int> restarted = inventory.scanning.front();
	inventory.Promote(6);
	Require(restarted.use_count() == 1 && inventory.verified == 6, "Restart failed to publish new consumers");
	inventory.Observe(7, 6);
	inventory.Promote(7);
	Require(restarted.expired() && inventory.committed.empty() && inventory.verified == 7,
		"Empty completed scan retained retired consumers");
}

void CheckConsumerBufferReuse()
{
	StreamingTextures::ConsumerInventory<std::shared_ptr<int>> inventory;
	const auto consumer = std::make_shared<int>(1);
	constexpr std::array<std::size_t, 3> smallerScans{ 3, 0, 11 };
	std::size_t warmedCapacity = 0;
	for (std::uint64_t scan = 1; scan <= 14; ++scan) {
		const std::size_t count = scan <= 2 ? 17 : smallerScans[scan % smallerScans.size()];
		inventory.Observe(scan, scan - 1);
		for (std::size_t i = 0; i < count; ++i)
			inventory.scanning.push_back(consumer);
		Require(static_cast<std::size_t>(consumer.use_count()) == 1 + inventory.committed.size() + count,
			"Changing scan size released committed consumers before promotion");
		inventory.Promote(scan);
		Require(inventory.committed.size() == count && inventory.scanning.empty() &&
					static_cast<std::size_t>(consumer.use_count()) == 1 + count,
			"Changing scan size retained retired references or published the wrong consumers");
		const auto capacity = inventory.committed.capacity() + inventory.scanning.capacity();
		if (scan == 2)
			warmedCapacity = capacity;
		else if (scan > 2)
			Require(capacity == warmedCapacity, "Warmed buffers reallocated during smaller or empty scans");
	}
	inventory.Clear();
	Require(consumer.use_count() == 1, "Clear retained consumers after changing scan sizes");
}

void CheckConsumerRefreshSafety()
{
	StreamingTextures::ConsumerInventory<int> inventory;
	const auto equal = [](int previous, int current) { return previous == current; };
	inventory.Observe(1, 0);
	inventory.Add(11, equal);
	inventory.Add(22, equal);
	Require(!inventory.Ready(0), "An incomplete initial inventory admitted reductions");
	inventory.Promote(1);
	Require(inventory.Ready(1), "A completed inventory stayed blocked");
	inventory.Observe(2, 1);
	inventory.Add(11, equal);
	inventory.Add(22, equal);
	Require(inventory.Ready(1), "An unchanged rescan blocked validated consumers");
	inventory.Observe(3, 1);
	inventory.Add(22, equal);
	inventory.Add(11, equal);
	Require(inventory.Ready(1), "Reordered known consumers blocked validated demand");
	inventory.Add(33, equal);
	Require(!inventory.Ready(1), "A new consumer retained permission from an incomplete inventory");
	inventory.Observe(4, 1);
	inventory.Add(11, equal);
	Require(!inventory.Ready(1), "Abandoning an incomplete scan forgot its unverified consumer");
	inventory.Add(33, equal);
	inventory.Promote(4);
	Require(inventory.Ready(4) && !inventory.Ready(5), "Consumer readiness ignored the completed inventory generation");
	inventory.Clear();
	Require(!inventory.Ready(4) && !inventory.unverifiedConsumer, "Clearing inventory retained stale readiness");
}

void CheckPressureSettling()
{
	Memory::Snapshot memory;
	memory.local.Budget = 8192 * P::MiB;
	memory.local.CurrentUsage = 7680 * P::MiB;
	memory.result = S_OK;
	memory.sampledAtMs = 10000;
	const auto reserve = 1024 * P::MiB;
	Require(P::ReductionSettled(10000, 10000, memory, reserve, true), "Severe current pressure retained the settling delay");
	Require(!P::ReductionSettled(10000, 10000, memory, reserve, false), "Inactive pressure accelerated a reduction");
	Require(!P::ReductionSettled(10000, 10000, memory, 0, true), "Invalid reserve accelerated a reduction");
	Require(!P::ReductionSettled(9999, 10000, memory, reserve, true), "Clock rollback bypassed settling");
	Require(!P::ReductionSettled(10501, 10000, memory, reserve, true), "Stale pressure accelerated a reduction");
	--memory.local.CurrentUsage;
	Require(!P::ReductionSettled(10000, 10000, memory, reserve, true), "Pressure above the severe boundary bypassed settling");
	memory.pendingBytes = 1;
	Require(P::ReductionSettled(10000, 10000, memory, reserve, true), "Pending allocations were omitted from severe pressure");
	memory.result = E_FAIL;
	Require(!P::ReductionSettled(10000, 10000, memory, reserve, true), "Failed memory sampling accelerated a reduction");
	Require(P::ReductionSettled(13000, 10000, memory, reserve, false), "Ordinary settled demand changed its three-second boundary");
}

int main()
{
	try {
		CheckRestorationPolicies();
		CheckPressureSettling();
		CheckTextureCoverageOptions();
		CheckConsumerOwnership();
		CheckConsumerBufferReuse();
		CheckConsumerRefreshSafety();
		for (const auto& value : { nlohmann::json(1), nlohmann::json(2u), nlohmann::json(3), nlohmann::json(4), nlohmann::json(5), nlohmann::json(6) })
			Require(StreamingTextures::ParseMaximumMipDrop(value) == value.get<std::uint32_t>(), "Valid mip limit rejected");
		for (const auto& value : { nlohmann::json(1.5), nlohmann::json(2.0), nlohmann::json(-1), nlohmann::json(0),
				 nlohmann::json(7), nlohmann::json(UINT64_MAX), nlohmann::json(true), nlohmann::json("2"), nlohmann::json(nullptr) }) {
			bool rejected = false;
			try {
				(void)StreamingTextures::ParseMaximumMipDrop(value);
			} catch (const std::invalid_argument&) {
				rejected = true;
			}
			Require(rejected, "Malformed mip limit escaped boundary validation");
		}
		for (unsigned selected = 0; selected < 32; ++selected) {
			StreamingTextures::Categories categories{ (selected & 1u) != 0, (selected & 2u) != 0, (selected & 4u) != 0, (selected & 8u) != 0, (selected & 16u) != 0 };
			for (unsigned required = 0; required < 32; ++required)
				Require(categories.Allows(required) == ((required & ~selected) == 0), "A shared consumer escaped category consent");
			Require(!categories.Allows(32u), "Unknown category was admitted");
			Require(StreamingTextures::ParseCategories(StreamingTextures::SerializeCategories(categories)) == categories, "Category settings lost a selection");
		}
		const auto emptyCategories = StreamingTextures::ParseCategories(nlohmann::json::object());
		const auto onlyEmissive = StreamingTextures::ParseCategories({ { "emissiveStatics", true } });
		for (unsigned bit = 0; bit < 32; ++bit) {
			const auto required = 1u << bit;
			Require(!emptyCategories.Allows(required), "An empty replacement retained default coverage");
			Require(onlyEmissive.Allows(required) == (required == StreamingTextures::EmissiveStatics), "Independent category selection enabled another category");
		}
		for (const auto& value : { nlohmann::json(nullptr), nlohmann::json(true), nlohmann::json::array(),
				 nlohmann::json{ { "water", true } }, nlohmann::json{ { "alphaTestedStatics", 1 } },
				 nlohmann::json{ { "landscapeStatics", "true" } }, nlohmann::json{ { "emissiveStatics", nullptr } } }) {
			bool rejected = false;
			try {
				(void)StreamingTextures::ParseCategories(value);
			} catch (const std::invalid_argument&) {
				rejected = true;
			}
			Require(rejected, "Malformed or unknown category settings were accepted");
		}
		Require(StreamingTextures::PathCategories("textures\\architecture\\wall.dds") == 0u, "Ordinary texture became optional");
		Require(StreamingTextures::PathCategories("textures\\actors\\character\\face.dds") == StreamingTextures::Characters &&
					!StreamingTextures::Categories{}.Allows(StreamingTextures::Characters),
			"Character paths lost default-off consent");

		Require(StreamingTextures::PathCategories("textures\\landscape\\rocks\\rock.dds") == StreamingTextures::LandscapeStatics, "Static landscape texture lost its category");
		for (const auto* path : { "textures\\terrain\\tamriel\\tamriel.4.0.0.dds", "textures\\landscape\\water\\water.dds",
				 "textures\\water\\water.dds", "textures\\lod\\water.dds", "textures\\dyndolod\\atlas.dds",
				 "textures\\architecture\\wall_lod.dds", "textures\\trees\\tamriel.treelod.dds", "textures\\trees\\tamriel.objects_n.dds",
				 "textures\\actors\\creature\\face.dds", "textures\\effects\\fire.dds", "textures\\cubemaps\\map.dds",
				 "textures\\interface\\icon.dds", "textures\\sky\\cloud.dds", "textures\\..\\wall.dds",
				 "textures\\wall.png", "textures\\d:wall.dds", "architecture\\wall.dds" })
			Require(!StreamingTextures::PathCategories(path), "Protected water, LOD or special texture path was admitted");
		std::array<P::Eye, 2> eyes{ P::Eye{ 2000, 2000, 2000, 2000, 1, 1, 1000 }, P::Eye{ 2000, 2000, 2000, 2000, 1, 1, 500 } };
		const auto native = P::RequiredEdge(eyes, 2, 256, 0);
		Require(native == 1024, "Demand must use the closer eye");
		Require(P::DesiredDrop(4096, 13, native, 3) == 2, "Mip selection lost required stereo detail");
		for (auto scale : { 1.0, 0.8, 0.5, 0.333 }) {
			auto dlss = eyes;
			for (auto& eye : dlss) {
				eye.renderWidth *= scale;
				eye.renderHeight *= scale;
			}
			const double demand = P::RequiredEdge(dlss, 2, 256, std::log2(scale) - 1.0);
			Require(std::abs(demand - native * 2) < 1e-8, "DLSS finer mip request was lost at lower rendering resolution");
		}
		eyes[1].renderHeight = 4000;
		Require(P::RequiredEdge(eyes, 2, 256, 0) == native * 2, "Demand ignored vertical rendering extent");
		eyes[1].distanceToBound = 0;
		Require(P::DesiredDrop(4096, 13, P::RequiredEdge(eyes, 2, 256, 0), 3) == 0, "Invalid camera or near bounds must preserve full detail");
		Require(P::DesiredDrop(1024, 11, 1, 999) == 2, "Minimum edge or drop limit escaped validation");
		Require(P::DesiredDrop(8192, 14, 1, 3) == 3, "Maximum mip drop not enforced");
		Require(P::DesiredDrop(4096, 13, 1, 6) == 4 && P::DesiredDrop(8192, 14, 1, 6) == 5 &&
					P::DesiredDrop(16384, 15, 1, 6) == 6,
			"Large distant textures could not reach the 256-pixel floor");
		Require(P::DesiredDrop(8192, 14, 1024, 6) == 3 && P::DesiredDrop(8192, 14, 1, 6, 1024) == 3,
			"Deeper reductions bypassed live detail demand or the longest-edge minimum");
		for (const auto minimum : { 256u, 512u, 1024u, 2048u, 4096u }) {
			StreamingTextures::Options options;
			options.minimumSize = minimum;
			Require(StreamingTextures::ParseOptions(StreamingTextures::SerializeOptions(options)) == options &&
						(8192u >> P::DesiredDrop(8192, 14, 1, 6, minimum)) == minimum,
				"Minimum distance-size choices failed persistence or mip selection");
		}
		StreamingTextures::ConsumerInventory<int> inventory;
		inventory.Observe(1, 0);
		inventory.scanning.push_back(10);
		Require(!inventory.Expired(0), "Unfinished first scan was pruned");
		inventory.Promote(0);
		Require(inventory.committed.empty(), "Partial inventory was published");
		inventory.Observe(2, 1);
		Require(inventory.verified == 1 && inventory.committed == std::vector<int>{ 10 }, "Unvisited committed consumers were lost at the next scan");
		inventory.scanning.push_back(20);
		inventory.Promote(1);
		Require(inventory.committed == std::vector<int>{ 10 } && !inventory.Expired(1), "In-progress rescan replaced or pruned committed consumers");
		inventory.Promote(2);
		Require(inventory.verified == 2 && inventory.committed == std::vector<int>{ 20 }, "Complete inventory was not published");
		Require(inventory.Expired(3), "A texture absent from the completed scan was retained");
		inventory.Observe(4, 3);
		inventory.scanning.push_back(40);
		inventory.Observe(5, 3);
		Require(inventory.scanning.empty() && inventory.verified == 2, "An abandoned scan became committed");
		inventory.Clear();
		Require(inventory.committed.empty() && inventory.scanning.empty() && !inventory.verified && !inventory.seen, "World invalidation retained consumers");
		Require(inventory.Expired(0), "Invalidated full-size inventory pinned textures through loading");
		Require(P::CappedDrop(8192, 256, 14, 1024) == 3, "Size cap was overridden by the distance detail floor");
		Require(P::CappedDrop(4096, 4096, 13, 0) == 0, "Unlimited retained a size cap");
		Require(P::CappedDrop(4096, 4096, 13, 8192) == 0, "Cap upscaled a smaller texture");
		Require(P::CappedDrop(8192, 8192, 14, 256) == 5 && P::CappedDrop(8192, 8192, 14, 512) == 4 &&
					P::CappedDrop(16384, 16384, 15, 256) == 6,
			"Small size caps stopped before their requested dimensions");
		Require(P::CappedDrop(8192, 256, 14, 256) == 5, "Small caps did not use the longest texture edge");
		Require(StreamingTextures::ParseOptions({ { "reserveMiB", 1024 }, { "rememberedSizes", true }, { "maximumSize", 0 } }) ==
					StreamingTextures::Options{},
			"Older options did not retain default capacity settings");
		for (const auto cache : { 0u, 512u, 3986u, 16384u })
			for (const auto count : { 0u, 1u, 128u, 512u, 4096u, 16384u })
				for (const auto cap : { 0u, 256u, 512u }) {
					const StreamingTextures::Options options{ 1024, true, cap, cache, count };
					Require(StreamingTextures::ParseOptions(StreamingTextures::SerializeOptions(options)) == options,
						"Expanded capacities or small caps did not round-trip");
				}
		for (const auto* key : { "ramCacheMiB", "maximumReducedTextures", "minimumSize", "characterMinimumSize", "clothingMinimumSize" })
			for (const auto& bad : { nlohmann::json(-1), nlohmann::json(UINT64_MAX), nlohmann::json(1.5),
					 nlohmann::json(true), nlohmann::json(nullptr), nlohmann::json("512"), nlohmann::json(16385) }) {
				auto options = StreamingTextures::SerializeOptions({});
				options[key] = bad;
				bool rejected = false;
				try {
					(void)StreamingTextures::ParseOptions(options);
				} catch (const std::invalid_argument&) {
					rejected = true;
				}
				Require(rejected, "Malformed capacity escaped boundary validation");
			}
		for (const auto reserve : { 256u, 1024u, 8192u }) {
			StreamingTextures::Options options{ reserve, false, 1024 };
			Require(StreamingTextures::ParseOptions(StreamingTextures::SerializeOptions(options)) == options, "Residency options did not round-trip");
		}
		for (const auto bad : { -1, 0, 255, 257, 8193 }) {
			auto options = StreamingTextures::SerializeOptions({});
			options["reserveMiB"] = bad;
			bool rejected = false;
			try {
				(void)StreamingTextures::ParseOptions(options);
			} catch (const std::invalid_argument&) {
				rejected = true;
			}
			Require(rejected, "Invalid reserve escaped validation");
		}
		P::Pressure adjusted;
		Require(adjusted.Update(1, 1, true, 10000 * P::MiB, 8100 * P::MiB) == P::PressureChange::None, "Old percentage threshold overrode the configured reserve");
		Require(adjusted.Update(2, 2, true, 10000 * P::MiB, 8100 * P::MiB, 2048 * P::MiB) == P::PressureChange::Entered, "Configured reserve failed to trigger");
		Require(Memory::StreamingFits(10000 * P::MiB, 8000 * P::MiB, 0, 100 * P::MiB, true, true, false, 0, 512 * P::MiB), "Low configured reserve did not permit visible restoration");
		Require(!Memory::StreamingFits(10000 * P::MiB, 8000 * P::MiB, 0, 100 * P::MiB, true, true, false, 0, 2048 * P::MiB), "Refill crossed configured reserve");
		P::Pressure pressure;
		Require(pressure.Update(1000, 1000, true, 10000 * P::MiB, 9100 * P::MiB) == P::PressureChange::Entered, "Pressure entry event missing");
		for (unsigned frame = 0; frame < 1000; ++frame)
			Require(pressure.Update(1000, 1000, true, 10000 * P::MiB, 9100 * P::MiB) == P::PressureChange::None, "Repeated pressure sample emitted another event");
		Require(pressure.conserving, "High pressure did not request reclamation");
		for (std::uint64_t time = 1250; time < 6250; time += 250) {
			pressure.Update(time, time, true, 10000 * P::MiB, 6000 * P::MiB);
			Require(pressure.conserving, "Refill started before the healthy observation window");
		}
		Require(pressure.Update(6250, 6250, true, 10000 * P::MiB, 6000 * P::MiB) == P::PressureChange::Recovered, "Recovery event missing");
		Require(pressure.Update(6250, 6250, true, 10000 * P::MiB, 6000 * P::MiB) == P::PressureChange::None, "Repeated recovery emitted another event");
		Require(!pressure.conserving, "Sustained recovery never allowed refill");
		pressure.Update(6500, 6500, true, 10000 * P::MiB, 9100 * P::MiB);
		pressure.Update(7000, 7000, true, 10000 * P::MiB, 6000 * P::MiB);
		pressure.Update(13000, 13000, true, 10000 * P::MiB, 6000 * P::MiB);
		Require(pressure.conserving, "A missing observation window authorized refill");
		pressure.Update(13501, 13000, true, 10000 * P::MiB, 6000 * P::MiB);
		Require(pressure.healthySince == 0, "Stale budget observation retained a recovery window");
		constexpr auto m = P::MiB;
		Require(Memory::StreamingFits(10000 * m, 6000 * m, 0, 500 * m, true, false, false), "Healthy optional refill rejected");
		Require(!Memory::StreamingFits(10000 * m, 6000 * m, 1600 * m, 500 * m, true, false, false), "Outstanding rebuild allocation not included in peak");
		Require(!Memory::StreamingFits(10000 * m, 6000 * m, 0, 2100 * m, true, false, false), "Full replacement overlap was treated as net growth");
		Require(!Memory::StreamingFits(10000 * m, 3000 * m, 0, m, true, true, true), "Refill consumed transition headroom");
		Require(Memory::StreamingFits(10000 * m, 8000 * m, 0, m, false, false, true), "Reclamation could not proceed while high priority work waited");
		Require(Memory::StreamingFits(10000 * m, 9800 * m, 0, m, false, false, true), "Safe reclamation was blocked by critical pressure");
		Require(!Memory::StreamingFits(10000 * m, 9900 * m, 0, m, false, false, false), "Reclamation consumed its overlap safety headroom");
		Require(Memory::StreamingFits(10000 * m, 7500 * m, 0, 100 * m, true, true, false), "Required detail could not recover under moderate pressure");
		Require(!Memory::StreamingFits(10000 * m, 6000 * m, 0, 500 * m, true, false, false, 1600 * m), "Optional refill consumed future NR recovery headroom");
		Require(Memory::StreamingFits(10000 * m, 7500 * m, 0, 100 * m, true, true, false, 4000 * m), "Waiting NR starved required visible detail");
		Require(Memory::StreamingFits(10000 * m, 9800 * m, 0, m, false, false, false, UINT64_MAX), "Future NR demand blocked safe reclamation");
		Require(!Memory::StreamingFits(10000 * m, 7500 * m, 1600 * m, 100 * m, true, true, false, 0), "Required detail ignored an actual outstanding allocation");
		Require(!Memory::StreamingFits(10000 * m, 0, 0, m, true, false, false, UINT64_MAX), "Recovery demand overflow admitted optional refill");
		StreamingTextures::PressureEpisode episode;
		Require(!episode.SummaryDue(20000), "Inactive pressure emitted diagnostics");
		episode.active = true;
		episode.startedAtMs = 1000;
		Require(!episode.SummaryDue(999) && !episode.SummaryDue(10999), "Pressure diagnostics reported before the observation window");
		Require(episode.SummaryDue(11000), "Sustained pressure produced no effectiveness summary");
		for (std::uint64_t now = 11000; now <= 120000; now += 10)
			Require(!episode.SummaryDue(now), "Sustained pressure produced frame-rate-dependent logging");
		episode = { true, false, false, 200000 };
		Require(episode.SummaryDue(210000), "A new pressure episode inherited the old reporting limit");
		Require(!Memory::StreamingFits(0, 0, 0, m, false, false, false), "Unknown budgets must fail closed");
		Require(!Memory::StreamingFits(UINT64_MAX, UINT64_MAX - 10, 0, 20, false, false, false), "Allocation projection overflow admitted a texture");
		std::cout << "PASS: stereo demand, DLSS bias, minimum detail, inventory publication, hysteresis, full overlap and priority admission\n";
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
