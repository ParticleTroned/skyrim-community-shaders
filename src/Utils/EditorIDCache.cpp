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
	constexpr std::uintptr_t kWeatherEditorIDReadOffset = 0x403;
	std::shared_mutex cacheMutex;
	std::unordered_map<std::uint32_t, std::string> editorIds;
	std::atomic_bool cacheFailed{ false };
	std::atomic_bool invalidWeatherIDReported{ false };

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

	struct TESWeather_Load_ReadEditorID
	{
		static bool thunk(RE::TESFile* file, void* buffer, std::uint32_t size)
		{
			const bool read = func(file, buffer, size);
			if (read && file && file->currentform.formID != 0) {
				const auto* begin = static_cast<const char*>(buffer);
				const auto* end = begin && size ? static_cast<const char*>(std::memchr(begin, '\0', size)) : nullptr;
				if (end) {
					Store(file->currentform.formID, std::string_view(begin, static_cast<std::size_t>(end - begin)));
				} else {
					Store(file->currentform.formID, {});
					if (!invalidWeatherIDReported.exchange(true, std::memory_order_relaxed))
						logger::warn("[EditorIDCache] Ignoring an unterminated weather editor ID");
				}
			}
			return read;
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

	// AE's newer weather loader reads EDID directly instead of calling SetFormEditorID.
	if (REL::Module::IsAE() && REL::Module::get().version() >= SKSE::RUNTIME_SSE_1_6_1170)
		stl::write_thunk_call<TESWeather_Load_ReadEditorID>(REL::RelocationID(0, 20396).address() + kWeatherEditorIDReadOffset);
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
