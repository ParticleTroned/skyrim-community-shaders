#pragma once

#include "Editor/TextureTools.h"
#include "Features/Skin.h"
#include "Material/Library.h"
#include "Persistence/Characters.h"
#include "Runtime/Surfaces.h"

#include <atomic>
#include <deque>
#include <map>
#include <mutex>
#include <thread>
#include <tuple>

#pragma warning(push)
#pragma warning(disable: 4324)

/** Optional skin authoring and render profiles; no engine objects survive a draw. */
class SkinProfiles
{
public:
	static SkinProfiles& Get();
	static bool Enabled();
	static void SetEnabled(bool a_enabled);
	static void ResetIfCreated();

	struct Overlay
	{
		Skin::SkinData data{};
		std::array<winrt::com_ptr<ID3D11ShaderResourceView>, 3> views;
		std::array<bool, 3> replace{};
		bool grayscale = false;
		bool reconstructNormal = false;
	};
	/** Queues cold profiles; returns only composed data with no file or texture work. */
	std::optional<Overlay> Find(RE::BSRenderPass& a_pass);
	/** Processes a bounded number of cold profiles and texture requests once per frame. */
	void Prepass(Skin& a_skin);
	void Draw(Skin& a_skin);
	bool RequestClose();
	void DrawClosePrompt();
	/** Serialized editor operations; explicit save/export operations may write files. */
	json Control(Skin& a_skin, const json& a_request);
	static json Schema();

private:
	using Changes = SkinMaterials::Changes;
	using Key = std::tuple<std::string, std::string, std::string>;
	struct DrawKey
	{
		std::array<std::string, 2> names;
		uint32_t actor = 0, base = 0, frame = 0;
		Key key;
	};
	struct Profile
	{
		SkinMaterials::Material material;
		Skin::SkinData data{};
		std::string activeKey;
		std::string diagnostic;
		uint64_t revision = 0;
		uint32_t frame = 0;
		bool queued = false;
	};
	struct Texture
	{
		SkinTextures::Resource resource;
		uint32_t frame = 0;
		bool pending = true;
	};
	struct Surface
	{
		std::string label;
		SkinSurfaces::Keys keys;
	};
	struct Draft
	{
		SkinCharacters::Target target;
		std::string name, key, layer = "material";
		Changes value, saved;
		std::optional<SkinCharacters::Customization> importedCharacter;
		bool preview = true;
	};
	struct EditState
	{
		Changes value;
		std::optional<SkinCharacters::Customization> importedCharacter;
	};

	std::mutex mutex;
	bool initialized = false, closeRequested = false;
	uint64_t revision = 1;
	uint32_t lastFrame = 0;
	bool hadFrame = false;
	Skin::SkinData baseData{};
	SkinMaterials::Parameters defaults;
	SkinCharacters::Snapshot characters;
	std::map<std::string, SkinLibrary::Entry> library;
	std::map<Key, Profile> profiles;
	std::unordered_map<uintptr_t, DrawKey> drawKeys;
	std::deque<Key> pending;
	std::map<std::string, Texture> textures;
	std::deque<std::string> pendingTextures;
	size_t residentBytes = 0;
	Draft draft;
	std::vector<EditState> undo, redo;
	std::vector<Surface> surfaces;
	std::string outputRoot = "Data", message;
	std::string sourceImage, outputTexture = "textures/actors/character/csx_skin.dds";
	SkinEditor::TextureTools textureTools;
	SkinTextures::Resource channelPreview;
	int previewChannel = 0;
	std::array<std::string, 3> textureInputs;
	std::array<int, 3> textureModes{};
	uint32_t actorID = 0x14;
	std::optional<json> pendingOperation;
	std::mutex jobMutex;
	bool jobRunning = false;
	bool jobPublishFailed = false;
	std::string jobError, jobOutput;
	std::filesystem::path jobRoot;
	SkinEditor::Bytes jobBytes;
	// The worker is destroyed before any state it can access.
	std::jthread worker;

	void Initialize();
	void Invalidate();
	void Reset();
	SkinLibrary::Entry& Material(const std::string& a_key);
	SkinMaterials::Material Compose(const std::string& a_key, const std::string& a_target);
	std::string ActiveKey(const Key& a_key);
	void RefreshActor(uint32_t a_actorID);
	void Select(const std::string& a_key, const std::string& a_layer);
	void Edit(Changes a_value);
	void RememberEdit();
	bool Dirty() const;
	void SyncTextureInputs();
	void Save();
	void CollectJob();
	void StartPacking(const SkinEditor::TextureTools& a_options, const std::string& a_output);
	json Inspect() const;
	json Execute(Skin& a_skin, const json& a_request);
	void DrawParameters();
	void DrawTextureTools();
	void RunUI(Skin& a_skin, const json& a_request);
};

#pragma warning(pop)
