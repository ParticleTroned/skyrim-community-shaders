#include <iostream>
#include <stdexcept>

namespace globals
{
	struct ShaderCache
	{
		bool enabled = true;
		bool IsEnabled() const { return enabled; }
	} cache;
	ShaderCache* shaderCache = &cache;
}
namespace globals::features
{
	struct ReverseZ
	{
		bool active = false;
		bool IsActive() const { return active; }
	} reverseZ;
}
namespace RE
{
	struct Setting
	{
		struct
		{
			bool b = true;
		} data;
	};
	Setting setting;
	bool hasSetting = true;
	Setting* GetINISetting(const char*) { return hasSetting ? &setting : nullptr; }
	struct SSAO
	{
		bool enableSAO = true;
	} sao;
	struct ImageSpaceManager
	{
		SSAO* blur = &sao;
		static ImageSpaceManager* GetSingleton();
	} manager;
	bool hasManager = true;
	ImageSpaceManager* ImageSpaceManager::GetSingleton() { return hasManager ? &manager : nullptr; }
}
#define GET_INSTANCE_MEMBER(member, manager) auto* member = manager->blur
struct ScreenSpaceGI
{
	bool loaded = true;
	void SyncVanillaSSAO();
};
#include "vanilla_ssao.h"

void Require(bool condition, const char* message)
{
	if (!condition)
		throw std::runtime_error(message);
}

int main()
{
	try {
		for (bool enabled : { false, true }) {
			globals::cache.enabled = enabled;
			for (bool reversed : { false, true })
				for (bool loaded : { false, true })
					for (bool initial : { false, true }) {
						globals::features::reverseZ.active = reversed;
						ScreenSpaceGI feature;
						feature.loaded = loaded;
						RE::setting.data.b = RE::sao.enableSAO = initial;
						feature.SyncVanillaSSAO();
						const bool unmanaged = (!loaded || !enabled) && !reversed;
						const bool expected = unmanaged && initial;
						Require(RE::setting.data.b == expected && RE::sao.enableSAO == expected,
							"Native SSAO did not follow the effective depth convention");
						feature.SyncVanillaSSAO();
						Require(RE::setting.data.b == expected && RE::sao.enableSAO == expected,
							"Repeated SSAO synchronization changed the result");
					}
		}
		globals::shaderCache = nullptr;
		globals::features::reverseZ.active = true;
		ScreenSpaceGI feature;
		feature.loaded = false;
		RE::hasManager = false;
		RE::setting.data.b = true;
		feature.SyncVanillaSSAO();
		Require(!RE::setting.data.b, "Missing image-space manager bypassed the INI guard");
		RE::hasSetting = false;
		RE::hasManager = true;
		RE::sao.enableSAO = true;
		feature.SyncVanillaSSAO();
		Require(!RE::sao.enableSAO, "Missing INI setting bypassed the live SSAO guard");
		RE::manager.blur = nullptr;
		feature.SyncVanillaSSAO();
		RE::manager.blur = &RE::sao;
		RE::sao.enableSAO = true;
		feature.SyncVanillaSSAO();
		Require(!RE::sao.enableSAO, "Recreated native SSAO state escaped the guard");
		std::cout << "Vanilla SSAO depth compatibility and unavailable-engine-state cases passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
