#include "Profiles.h"

#include "Globals.h"
#include "State.h"

#include <cstring>

namespace
{
	std::atomic_bool enabled{ false };
	std::atomic<SkinProfiles*> created{ nullptr };
	constexpr size_t MaxProfiles = 256;
	constexpr size_t MaxTextures = 32;
	constexpr size_t ResidentBudget = 256 * 1024 * 1024;
}

SkinProfiles& SkinProfiles::Get()
{
	static SkinProfiles instance;
	static const bool published = [&] { created.store(&instance, std::memory_order_release); return true; }();
	(void)published;
	return instance;
}

bool SkinProfiles::Enabled() { return enabled.load(std::memory_order_relaxed); }
void SkinProfiles::SetEnabled(bool a_enabled) { enabled.store(a_enabled, std::memory_order_relaxed); }
void SkinProfiles::ResetIfCreated()
{
	if (auto* instance = created.load(std::memory_order_acquire))
		instance->Reset();
}

void SkinProfiles::Initialize()
{
	if (initialized)
		return;
	SkinCharacters::Reload();
	characters = SkinCharacters::Get();
	initialized = true;
}

void SkinProfiles::Invalidate()
{
	++revision;
	profiles.clear();
	pending.clear();
}

void SkinProfiles::Reset()
{
	std::lock_guard lock(mutex);
	Invalidate();
	drawKeys.clear();
	textures.clear();
	pendingTextures.clear();
	residentBytes = 0;
	hadFrame = false;
	surfaces.clear();
	channelPreview = {};
	// Retain unsaved authoring work, but never preview it in a different save.
	draft.preview = false;
}

SkinLibrary::Entry& SkinProfiles::Material(const std::string& a_key)
{
	if (const auto found = library.find(a_key); found != library.end())
		return found->second;
	if (library.size() >= 512)
		library.clear();
	return library.emplace(a_key, SkinLibrary::Read(a_key)).first->second;
}

SkinMaterials::Material SkinProfiles::Compose(const std::string& a_key, const std::string& a_target)
{
	using namespace SkinMaterials;
	auto result = Material(a_key).definition.material;
	const bool preview = draft.preview;
	if (preview && draft.layer == "material" && draft.key == a_key)
		result = Apply({}, draft.value);
	const auto* character = SkinCharacters::Find(*characters, a_target);
	const auto* customization = preview && draft.target && draft.target.key == a_target && draft.importedCharacter ? &*draft.importedCharacter : character ? &character->customization :
	                                                                                                                                                         nullptr;
	if (preview && draft.target && draft.layer == "character" && draft.target.key == a_target)
		result = Apply(result, draft.value);
	else if (customization)
		result = Apply(result, customization->all);
	if (preview && draft.target && draft.layer == "characterMaterial" && draft.target.key == a_target && draft.key == a_key)
		result = Apply(result, draft.value);
	else if (customization) {
		const auto found = customization->materials.find(a_key);
		if (found != customization->materials.end())
			result = Apply(result, found->second);
	}
	return Resolve(result, defaults);
}

std::string SkinProfiles::ActiveKey(const Key& a_key)
{
	const auto& [target, diffuse, normal] = a_key;
	const auto* character = SkinCharacters::Find(*characters, target);
	const auto* customization = draft.preview && draft.target && draft.target.key == target && draft.importedCharacter ? &*draft.importedCharacter : character ? &character->customization :
	                                                                                                                                                             nullptr;
	const auto hasOverride = [&](const std::string& key) {
		if (key.empty())
			return false;
		if (draft.preview && draft.key == key && !draft.value.Empty() &&
			(draft.layer == "material" || (draft.layer == "characterMaterial" && draft.target.key == target)))
			return true;
		if (customization) {
			const auto found = customization->materials.find(key);
			if (found != customization->materials.end() && !found->second.Empty() && !(draft.preview && draft.target && draft.target.key == target && draft.layer == "characterMaterial" && draft.key == key))
				return true;
		}
		if (draft.preview && draft.layer == "material" && draft.key == key)
			return !draft.value.Empty();
		return !Material(key).definition.material.Empty();
	};
	if (hasOverride(normal))
		return normal;
	if (hasOverride(diffuse))
		return diffuse;
	return diffuse.empty() ? normal : diffuse;
}

std::optional<SkinProfiles::Overlay> SkinProfiles::Find(RE::BSRenderPass& a_pass)
{
	if (!Enabled() || globals::state->pendingPostLoadRuntimeReset || !SkinMaterials::IsCompatible(a_pass.shaderProperty))
		return std::nullopt;
	const auto names = SkinSurfaces::TextureNames(a_pass.shaderProperty);
	if ((names[0].empty() && names[1].empty()) || names[0].size() > 1024 || names[1].size() > 1024)
		return std::nullopt;
	auto* actor = SkinSurfaces::Owner(a_pass.geometry);
	const auto actorID = actor ? actor->GetFormID() : 0;
	const auto* base = actor ? actor->GetActorBase() : nullptr;
	const auto* stableBase = base && (base->IsDynamicForm() || !base->GetFile(0)) ? base->GetRootFaceNPC() : base;
	const auto baseID = stableBase ? stableBase->GetFormID() : 0;
	std::lock_guard lock(mutex);
	if (!initialized)
		return std::nullopt;
	const auto frame = globals::state->frameCount;
	const auto address = reinterpret_cast<uintptr_t>(a_pass.geometry);
	auto cached = drawKeys.find(address);
	if (cached == drawKeys.end()) {
		if (drawKeys.size() >= 512) {
			const auto oldest = std::ranges::max_element(drawKeys, [frame](const auto& a, const auto& b) { return frame - a.second.frame < frame - b.second.frame; });
			if (oldest->second.frame == frame)
				return std::nullopt;
			drawKeys.erase(oldest);
		}
		cached = drawKeys.try_emplace(address).first;
	}
	auto& identity = cached->second;
	// The address is only an index; current names and owner IDs validate every use.
	if (identity.names[0] != names[0] || identity.names[1] != names[1] || identity.actor != actorID || identity.base != baseID) {
		identity.names = { std::string(names[0]), std::string(names[1]) };
		identity.actor = actorID;
		identity.base = baseID;
		identity.key = { SkinCharacters::TargetOf(actor).key, SkinMaterials::TextureKey(names[0]), SkinMaterials::TextureKey(names[1]) };
	}
	identity.frame = frame;
	const auto& key = identity.key;
	if (std::get<1>(key).empty() && std::get<2>(key).empty())
		return std::nullopt;
	auto found = profiles.find(key);
	if (found == profiles.end()) {
		if (profiles.size() >= MaxProfiles) {
			auto oldest = std::ranges::max_element(profiles, [frame](const auto& a, const auto& b) { return frame - a.second.frame < frame - b.second.frame; });
			if (oldest->second.frame == frame || oldest->second.queued)
				return std::nullopt;
			profiles.erase(oldest);
		}
		found = profiles.try_emplace(key).first;
		found->second.queued = true;
		pending.push_back(key);
	}
	auto& profile = found->second;
	profile.frame = frame;
	if (profile.revision != revision)
		return std::nullopt;
	Overlay result;
	result.data = profile.data;
	for (size_t i = 0; i < result.views.size(); ++i) {
		const auto& path = profile.material.textures[i];
		if (path.empty())
			continue;
		const auto texture = textures.find(path);
		if (texture == textures.end()) {
			if (!profile.queued) {
				profile.queued = true;
				pending.push_back(key);
			}
			continue;
		}
		texture->second.frame = frame;
		const auto& resource = texture->second.resource;
		if (!resource.view)
			continue;
		if ((i != 2 && resource.reconstructNormal) || (i != 1 && resource.grayscale)) {
			if (profile.diagnostic.empty())
				profile.diagnostic = "BC5 requires detail; grayscale requires wetness. Using the existing map.";
			continue;
		}
		result.replace[i] = true;
		result.views[i] = resource.view;
		if (i == 1)
			result.grayscale = resource.grayscale;
		if (i == 2)
			result.reconstructNormal = resource.reconstructNormal;
	}
	return result;
}

void SkinProfiles::Prepass(Skin& a_skin)
{
	if (!Enabled())
		return;
	std::lock_guard lock(mutex);
	const auto frame = globals::state->frameCount;
	if (hadFrame && frame == lastFrame)
		return;
	hadFrame = true;
	lastFrame = frame;
	try {
		Initialize();
		const auto nextDefaults = a_skin.ProfileDefaults();
		const auto nextData = a_skin.GetCommonBufferData();
		if (nextDefaults != defaults || std::memcmp(&nextData, &baseData, sizeof(baseData))) {
			defaults = nextDefaults;
			baseData = nextData;
			Invalidate();
		}
		for (size_t count = 0; count < 4 && !pending.empty(); ++count) {
			const auto key = std::move(pending.front());
			pending.pop_front();
			const auto found = profiles.find(key);
			if (found == profiles.end())
				continue;
			auto& profile = found->second;
			profile.queued = false;
			profile.activeKey = ActiveKey(key);
			profile.material = Compose(profile.activeKey, std::get<0>(key));
			SkinMaterials::Validate(profile.material);
			profile.data = a_skin.ProfileData(profile.material.parameters);
			profile.revision = revision;
			for (const auto& path : profile.material.textures) {
				if (path.empty() || textures.contains(path))
					continue;
				if (textures.size() >= MaxTextures) {
					auto oldest = std::ranges::max_element(textures, [frame](const auto& a, const auto& b) { return frame - a.second.frame < frame - b.second.frame; });
					if (frame - oldest->second.frame < 120 || oldest->second.pending)
						continue;
					residentBytes -= oldest->second.resource.bytes;
					textures.erase(oldest);
				}
				textures.try_emplace(path, Texture{ {}, frame, true });
				pendingTextures.push_back(path);
			}
		}
		for (size_t count = 0; count < 4 && !pendingTextures.empty(); ++count) {
			const auto path = std::move(pendingTextures.front());
			pendingTextures.pop_front();
			while (residentBytes + 32 * 1024 * 1024 > ResidentBudget) {
				auto oldest = textures.end();
				for (auto it = textures.begin(); it != textures.end(); ++it) {
					if (it->second.pending || !it->second.resource.bytes || frame - it->second.frame < 120)
						continue;
					if (oldest == textures.end() || frame - it->second.frame > frame - oldest->second.frame)
						oldest = it;
				}
				if (oldest == textures.end())
					break;
				residentBytes -= oldest->second.resource.bytes;
				textures.erase(oldest);
			}
			auto& entry = textures.at(path);
			if (residentBytes + 32 * 1024 * 1024 > ResidentBudget) {
				entry.resource.error = "Waiting for skin texture budget; using the existing map";
				pendingTextures.push_back(path);
				break;
			}
			entry.pending = false;
			entry.resource = SkinTextures::Load(path);
			if (entry.resource.view)
				residentBytes += entry.resource.bytes;
			else
				entry.resource.bytes = 0;
		}
	} catch (const std::exception& error) {
		message = error.what();
		logger::warn("Skin profiles: {}; retaining the existing renderer", message);
		SetEnabled(false);
	}
}
