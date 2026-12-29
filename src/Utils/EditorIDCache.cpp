#include "EditorIDCache.h"

#include <atomic>
#include <cstring>
#include <exception>
#include <mutex>
#include <shared_mutex>
#include <string_view>
#include <unordered_map>

// Adapted from powerofthree's Tweaks (GPL-3), src/Fixes/CacheEditorIDs.cpp at https://github.com/powerof3/po3-Tweaks.
namespace
{
	constexpr std::size_t kSetFormEditorIDIndex = 0x33;
	std::shared_mutex cacheMutex;
	std::unordered_map<std::uint32_t, std::string> editorIds;
	std::atomic_bool cacheFailed{ false };

	void DisableCache(const char* reason)
	{
		if (!cacheFailed.exchange(true, std::memory_order_relaxed))
			logger::error("[EditorIDCache] Capture disabled; using native and map lookups: {}", reason);
	}

	void Store(std::uint32_t formId, std::string_view editorId)
	{
		if (!formId || (formId >> 24) == 0xFF || cacheFailed.load(std::memory_order_relaxed))
			return;
		try {
			std::unique_lock lock(cacheMutex);
			editorIds.insert_or_assign(formId, editorId);
		} catch (const std::exception& error) {
			DisableCache(error.what());
		}
	}

	// Each form type retains its own original, including another plugin's installed hook.
	template <class Form>
	struct SetFormEditorID
	{
		static bool thunk(RE::TESForm* form, const char* editorId)
		{
			if (form && editorId && !form->IsDynamicForm())
				Store(form->GetFormID(), editorId);
			return func(form, editorId);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <class... Forms>
	void HookSetFormEditorID()
	{
		(stl::write_vfunc<kSetFormEditorIDIndex, SetFormEditorID<Forms>>(Forms::VTABLE[0]), ...);
	}
}

void Util::EditorIDCache::Install(bool nativeMaterialHooksInstalled)
{
	HookSetFormEditorID<RE::TESRegion, RE::BGSLocation, RE::TESImageSpace, RE::BGSVolumetricLighting,
		RE::BGSShaderParticleGeometryData, RE::BGSLensFlare, RE::BGSReferenceEffect, RE::BGSArtObject, RE::TESEffectShader>();
	if (!nativeMaterialHooksInstalled)
		HookSetFormEditorID<RE::TESWeather, RE::BGSLightingTemplate, RE::BGSTextureSet, RE::TESLandTexture, RE::BGSMaterialObject>();

	logger::info("[EditorIDCache] Installed");
}

std::optional<std::string> Util::EditorIDCache::Find(std::uint32_t formId)
{
	if (cacheFailed.load(std::memory_order_relaxed))
		return {};
	try {
		std::shared_lock lock(cacheMutex);
		const auto entry = editorIds.find(formId);
		if (entry != editorIds.end())
			return entry->second;
		return std::nullopt;
	} catch (const std::exception& error) {
		DisableCache(error.what());
		return {};
	}
}
