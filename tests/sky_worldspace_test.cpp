#include <algorithm>
#include <atomic>
#include <cstring>
#include <functional>
#include <iostream>
#include <limits>
#include <mutex>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using json = nlohmann::json;
constexpr float D3D11_FLOAT32_MAX = std::numeric_limits<float>::max();

namespace RE
{
	struct TESWorldSpace
	{
		const char* id;
		const char* GetFormEditorID() const { return id; }
	};
}

struct CountedMutex
{
	std::mutex mutex;
	std::atomic<unsigned> acquisitions = 0;
	std::function<void()> beforeLock;
	void lock()
	{
		if (beforeLock)
			beforeLock();
		mutex.lock();
		++acquisitions;
	}
	void unlock() { mutex.unlock(); }
};

struct SkySync
{
	static constexpr size_t MaxDisabledWorldspaces = 128, MaxWorldspaceEditorIDLength = 128;
	struct Settings
	{
		bool Enabled = true;
		std::vector<std::string> DisabledWorldspaces;
	} settings;
	bool loaded = true, worldspaceCacheValid = false, worldspaceDisabled = false;
	std::atomic<bool> worldspaceListChanged{ true };
	mutable CountedMutex worldspaceListMutex;
	RE::TESWorldSpace* currentWorldspace = nullptr;
	RE::TESWorldSpace* cachedWorldspace = nullptr;
	std::string cachedWorldspaceEditorID;
	void* currentCell = nullptr;
	float currentSkyRotation = 0;
	unsigned resets = 0;
	void ResetRuntimeState() { ++resets; }
	RE::TESWorldSpace* GetCurrentWorldspace() { return currentWorldspace; }
	std::vector<std::string> GetDisabledWorldspaces() const;
	bool SetDisabledWorldspaces(const json&);
	json GetWorldspaceStatus() const;
	void UpdateWorldspace();
};

#include "sky_worldspace_list.h"
#include "sky_worldspace_update.h"

void Require(bool condition, const char* message)
{
	if (!condition)
		throw std::runtime_error(message);
}

int main()
{
	try {
		SkySync sky;
		RE::TESWorldSpace world{ "Blackreach" };
		sky.currentWorldspace = &world;
		sky.UpdateWorldspace();
		const auto locks = sky.worldspaceListMutex.acquisitions.load();
		for (unsigned i = 0; i < 1000; ++i)
			sky.UpdateWorldspace();
		Require(sky.worldspaceListMutex.acquisitions == locks, "Unchanged sky updates acquired the list lock");
		Require(sky.SetDisabledWorldspaces({ "Blackreach", "blackreach" }), "Valid list rejected");
		Require(sky.GetDisabledWorldspaces().size() == 1, "Case-insensitive duplicates retained");
		sky.worldspaceListMutex.beforeLock = [&] {
			Require(sky.worldspaceListChanged.load(), "Invalidation cleared before the snapshot lock");
		};
		sky.UpdateWorldspace();
		sky.worldspaceListMutex.beforeLock = {};
		Require(sky.worldspaceDisabled && !sky.GetWorldspaceStatus()["updatePending"].get<bool>(), "Exclusion did not publish");
		const auto previous = sky.GetDisabledWorldspaces();
		for (const auto& invalid : { json("Blackreach"), json::array({ 7 }), json::array({ "" }), json::array({ "bad\nname" }),
				 json::array({ std::string(129, 'a') }) })
			Require(!sky.SetDisabledWorldspaces(invalid) && sky.GetDisabledWorldspaces() == previous, "Invalid list changed published settings");
		sky.settings.Enabled = false;
		sky.UpdateWorldspace();
		Require(sky.GetWorldspaceStatus()["updatePending"], "Disabled feature lost pending refresh");
		sky.settings.Enabled = true;
		sky.UpdateWorldspace();

		std::atomic<bool> finished = false, invalidSnapshot = false;
		std::jthread writer([&] {
			for (unsigned i = 0; i < 2000; ++i) {
				sky.SetDisabledWorldspaces(i % 2 ? json::array({ "Blackreach" }) : json::array());
				const auto status = sky.GetWorldspaceStatus();
				const bool listed = !status["disabledWorldspaces"].empty();
				if (!status["updatePending"].get<bool>() && status["lastWorldspaceDisabled"].get<bool>() != listed)
					invalidSnapshot = true;
			}
			finished = true;
		});
		while (!finished.load())
			sky.UpdateWorldspace();
		writer.join();
		sky.UpdateWorldspace();
		Require(!invalidSnapshot && sky.worldspaceDisabled, "Concurrent replacement published an inconsistent or stale cache");
		sky.currentWorldspace = nullptr;
		sky.UpdateWorldspace();
		Require(!sky.worldspaceDisabled, "Missing worldspace inherited the previous exclusion");
		std::cout << "Sky worldspace validation, lock-free idle updates and concurrent publication passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
