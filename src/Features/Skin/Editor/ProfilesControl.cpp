#include "../Profiles.h"

#include "Globals.h"
#include "Utils/Finite.h"
#include "Utils/SettingsValidation.h"

namespace
{
	using Changes = SkinMaterials::Changes;
	constexpr std::array Operations{ "inspect", "enable", "selectActor", "select", "edit", "preview", "undo", "redo", "clear", "revert", "save", "reload", "outputFolder", "import", "export", "pack", "channelPreview", "retryJob", "discardJob" };
	void CheckPath(const std::string& path)
	{
		if (path.empty() || path.size() > 32767 || path.find('\0') != std::string::npos)
			throw std::invalid_argument("Invalid authoring file path");
	}
}

void SkinProfiles::RefreshActor(uint32_t a_actorID)
{
	auto* actor = RE::TESForm::LookupByID<RE::Actor>(a_actorID);
	if (!actor)
		throw std::invalid_argument("Select a loaded actor reference");
	std::vector<Surface> next;
	for (const bool first : { false, true }) {
		if (first && actor != RE::PlayerCharacter::GetSingleton())
			continue;
		auto* root = actor->Get3D(first);
		if (!root || (first && root == actor->Get3D(false)))
			continue;
		RE::BSVisit::TraverseScenegraphObjects(root, [&](RE::NiAVObject* object) {
			if (next.size() >= 256)
				return RE::BSVisit::BSVisitControl::kStop;
			auto* geometry = object->AsGeometry();
			if (!geometry)
				return RE::BSVisit::BSVisitControl::kContinue;
			auto* property = geometry->GetGeometryRuntimeData().shaderProperty.get();
			if (SkinMaterials::IsCompatible(property) && !SkinSurfaces::IsRaceMenuOverlay(geometry, property)) {
				auto keys = SkinSurfaces::TextureKeys(property);
				if (!keys.diffuse.empty() || !keys.normal.empty())
					next.push_back({ SkinSurfaces::Label(SkinSurfaces::Describe(geometry, actor)) + " / " + geometry->name.c_str(), std::move(keys) });
			}
			return RE::BSVisit::BSVisitControl::kContinue;
		});
	}
	actorID = a_actorID;
	surfaces = std::move(next);
	draft = {};
	draft.target = SkinCharacters::TargetOf(actor);
	draft.name = actor->GetName() ? actor->GetName() : "";
	Select(surfaces.empty() ? "" : surfaces.front().keys.diffuse, "material");
}

void SkinProfiles::Select(const std::string& a_key, const std::string& a_layer)
{
	if (a_layer != "material" && a_layer != "character" && a_layer != "characterMaterial")
		throw std::invalid_argument("Unknown skin layer");
	if (a_layer != "material" && !draft.target)
		throw std::invalid_argument("Select a character with a stable record identity");
	const auto key = SkinMaterials::NormalizeTexturePath(a_key);
	if (a_layer != "character" && key.empty()) {
		draft.key.clear();
		draft.value = draft.saved = {};
		undo.clear();
		redo.clear();
		Invalidate();
		return;
	}
	Changes value;
	if (a_layer == "material") {
		const auto& material = Material(key).definition.material;
		value = SkinMaterials::DecodeChanges(SkinMaterials::Encode(material, {}));
	} else if (const auto* character = SkinCharacters::Find(*characters, draft.target.key)) {
		if (a_layer == "character")
			value = character->customization.all;
		else if (const auto found = character->customization.materials.find(key); found != character->customization.materials.end())
			value = found->second;
	}
	draft.key = key;
	draft.layer = a_layer;
	draft.value = draft.saved = value;
	SyncTextureInputs();
	undo.clear();
	redo.clear();
	Invalidate();
}

void SkinProfiles::SyncTextureInputs()
{
	for (size_t i = 0; i < textureInputs.size(); ++i) {
		textureInputs[i] = draft.value.textures[i].path;
		textureModes[i] = static_cast<int>(draft.value.textures[i].mode);
	}
}

bool SkinProfiles::Dirty() const { return draft.value != draft.saved || draft.importedCharacter.has_value(); }

void SkinProfiles::RememberEdit()
{
	if (undo.size() >= 100)
		undo.erase(undo.begin());
	undo.push_back({ draft.value, draft.importedCharacter });
	redo.clear();
}

void SkinProfiles::Edit(Changes a_value)
{
	SkinMaterials::Validate(a_value);
	if (draft.layer == "character" && a_value != SkinMaterials::ScalarsOnly(a_value))
		throw std::invalid_argument("Whole-character edits accept scalars only");
	if (a_value == draft.value)
		return;
	RememberEdit();
	draft.value = std::move(a_value);
	SyncTextureInputs();
	Invalidate();
}

void SkinProfiles::Save()
{
	SkinMaterials::Validate(draft.value);
	if (draft.layer == "material") {
		if (draft.key.empty())
			throw std::runtime_error("Select a skin texture before saving");
		const auto material = SkinMaterials::Apply({}, draft.value);
		SkinEditor::CheckTextures(material);
		std::optional<SkinMaterials::Fingerprint> fingerprint;
		if (const auto bytes = SkinEditor::FindResource(draft.key))
			fingerprint = { bytes->size(), SkinEditor::Fingerprint(*bytes) };
		const auto text = SkinMaterials::Encode(material, fingerprint).dump(2) + "\n";
		SkinEditor::PublishResource(std::filesystem::u8path(outputRoot), SkinMaterials::SidecarPath(draft.key), { text.begin(), text.end() });
		library.erase(draft.key);
	} else {
		SkinEditor::CheckTextures(SkinMaterials::Apply({}, draft.value));
		SkinCharacters::Customization value;
		if (const auto* character = SkinCharacters::Find(*characters, draft.target.key))
			value = character->customization;
		if (draft.importedCharacter)
			value = *draft.importedCharacter;
		value.name = draft.name;
		if (draft.layer == "character")
			value.all = draft.value;
		else {
			if (draft.key.empty())
				throw std::runtime_error("Select a skin texture before saving");
			value.materials[draft.key] = draft.value;
		}
		SkinCharacters::Save(draft.target, std::move(value));
		characters = SkinCharacters::Get();
	}
	draft.saved = draft.value;
	draft.importedCharacter.reset();
	Invalidate();
	message = "Skin layer saved";
}

void SkinProfiles::StartPacking(const SkinEditor::TextureTools& a_options, const std::string& a_output)
{
	const auto path = SkinMaterials::NormalizeTexturePath(a_output);
	if (path.empty())
		throw std::invalid_argument("Choose a DDS output resource");
	CollectJob();
	{
		std::lock_guard lock(jobMutex);
		if (jobRunning || !jobBytes.empty())
			throw std::runtime_error("Finish or discard the current texture job first");
	}
	if (worker.joinable())
		worker.join();
	{
		std::lock_guard lock(jobMutex);
		jobRunning = true;
		jobPublishFailed = false;
		jobError.clear();
		jobBytes.clear();
		jobOutput = path;
		jobRoot = std::filesystem::u8path(outputRoot);
	}
	try {
		worker = std::jthread([this, options = a_options](std::stop_token stop) {
			try {
				const auto com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
				if (FAILED(com))
					throw std::runtime_error("Texture worker COM initialization failed");
				const SKSE::stl::scope_exit releaseCOM([] { CoUninitialize(); });
				SkinEditor::Bytes bytes;
				if (!stop.stop_requested())
					bytes = options.detail ? SkinEditor::PackDetail(options) : SkinEditor::PackControls(options);
				std::lock_guard lock(jobMutex);
				if (!stop.stop_requested())
					jobBytes = std::move(bytes);
				jobRunning = false;
			} catch (const std::exception& error) {
				std::lock_guard lock(jobMutex);
				jobError = error.what();
				jobRunning = false;
			}
		});
	} catch (...) {
		std::lock_guard lock(jobMutex);
		jobRunning = false;
		throw;
	}
}

void SkinProfiles::CollectJob()
{
	std::lock_guard lock(jobMutex);
	if (jobRunning || jobPublishFailed)
		return;
	if (!jobError.empty()) {
		message = jobError;
		jobError.clear();
	}
	if (jobBytes.empty())
		return;
	// Retain the completed bytes if publication fails so the operation can be retried.
	try {
		SkinEditor::PublishResource(jobRoot, jobOutput, jobBytes);
	} catch (const std::exception& error) {
		jobPublishFailed = true;
		jobError = message = error.what();
		return;
	}
	jobBytes.clear();
	textures.clear();
	pendingTextures.clear();
	residentBytes = 0;
	Invalidate();
	message = "Packed texture saved: " + jobOutput;
}

json SkinProfiles::Inspect() const
{
	json shapes = json::array(), issues = json::array(), resources = json::array(), sources = json::array();
	for (const auto& surface : surfaces) shapes.push_back({ { "label", surface.label }, { "diffuse", surface.keys.diffuse }, { "normal", surface.keys.normal } });
	if (characters)
		for (const auto& problem : characters->problems) issues.push_back({ { "file", SkinEditor::UTF8(problem.file) }, { "error", problem.diagnostic } });
	for (const auto& [key, profile] : profiles) {
		if (!profile.diagnostic.empty())
			issues.push_back({ { "file", profile.activeKey }, { "error", profile.diagnostic } });
	}
	for (const auto& [path, texture] : textures) resources.push_back({ { "path", path }, { "pending", texture.pending }, { "ready", bool(texture.resource.view) }, { "error", texture.resource.error } });
	if (const auto found = library.find(draft.key); found != library.end()) {
		const auto& source = found->second;
		sources.push_back({ { "path", source.path }, { "origin", static_cast<int>(source.origin) }, { "savedTo", source.savedTo }, { "status", static_cast<int>(source.definition.status) }, { "error", source.definition.diagnostic }, { "authoredFor", source.definition.authoredFor ? json{ { "size", source.definition.authoredFor->size }, { "hash", source.definition.authoredFor->hash } } : json() } });
	}
	return { { "enabled", Enabled() }, { "dirty", Dirty() }, { "preview", draft.preview }, { "actorId", actorID }, { "target", draft.target.text }, { "key", draft.key }, { "layer", draft.layer }, { "changes", SkinMaterials::Encode(draft.value) }, { "importedCharacterMaterials", draft.importedCharacter ? draft.importedCharacter->materials.size() : 0 }, { "surfaces", shapes }, { "sources", sources }, { "problems", issues }, { "resources", resources }, { "profileCount", profiles.size() }, { "pendingProfiles", pending.size() }, { "residentBytes", residentBytes }, { "outputFolder", outputRoot }, { "characterFolder", SkinEditor::UTF8(SkinCharacters::Directory()) }, { "message", message } };
}

json SkinProfiles::Execute(Skin& a_skin, const json& a_request)
{
	Initialize();
	CollectJob();
	defaults = a_skin.ProfileDefaults();
	const auto operation = a_request.value("operation", std::string("inspect"));
	if (std::ranges::find(Operations, operation) == Operations.end())
		throw std::invalid_argument("Unknown skin editor operation");
	const bool switching = operation == "selectActor" || operation == "select" || operation == "reload";
	if (switching && Dirty())
		throw std::runtime_error("Save or revert the current skin draft first");
	if (operation == "enable")
		SetEnabled(a_request.at("enabled").get<bool>());
	else if (operation == "retryJob") {
		{
			std::lock_guard lock(jobMutex);
			jobRoot = std::filesystem::u8path(outputRoot);
			jobPublishFailed = false;
		}
		CollectJob();
	} else if (operation == "discardJob") {
		std::lock_guard lock(jobMutex);
		if (jobRunning)
			throw std::runtime_error("Wait for the bounded texture job to finish");
		jobBytes.clear();
		jobError.clear();
		jobPublishFailed = false;
	} else if (operation == "selectActor")
		RefreshActor(a_request.at("actorId").get<uint32_t>());
	else if (operation == "select")
		Select(a_request.value("key", draft.key), a_request.value("layer", draft.layer));
	else if (operation == "edit")
		Edit(SkinMaterials::DecodeChanges(a_request.at("changes")));
	else if (operation == "preview") {
		draft.preview = a_request.at("enabled").get<bool>();
		Invalidate();
	} else if (operation == "clear")
		Edit({});
	else if (operation == "revert") {
		draft.value = draft.saved;
		draft.importedCharacter.reset();
		SyncTextureInputs();
		undo.clear();
		redo.clear();
		Invalidate();
	} else if (operation == "undo" || operation == "redo") {
		auto& from = operation == "undo" ? undo : redo;
		auto& to = operation == "undo" ? redo : undo;
		if (!from.empty()) {
			to.push_back({ draft.value, draft.importedCharacter });
			draft.value = from.back().value;
			draft.importedCharacter = from.back().importedCharacter;
			SyncTextureInputs();
			from.pop_back();
			Invalidate();
		}
	} else if (operation == "save")
		Save();
	else if (operation == "reload") {
		SkinCharacters::Reload();
		characters = SkinCharacters::Get();
		library.clear();
		textures.clear();
		pendingTextures.clear();
		residentBytes = 0;
		Select(draft.key, draft.layer);
	} else if (operation == "outputFolder") {
		const auto path = a_request.at("path").get<std::string>();
		CheckPath(path);
		outputRoot = path;
	} else if (operation == "import" || operation == "export") {
		const auto path = a_request.at("path").get<std::string>();
		CheckPath(path);
		if (draft.layer == "material") {
			if (operation == "import") {
				const auto bytes = SkinEditor::ReadResource(path, 1024 * 1024);
				const auto definition = SkinMaterials::Parse(bytes);
				if (definition.status != SkinMaterials::Status::Valid)
					throw std::runtime_error(definition.diagnostic);
				Edit(SkinMaterials::DecodeChanges(SkinMaterials::Encode(definition.material, {})));
			} else {
				const auto text = SkinMaterials::Encode(SkinMaterials::Apply({}, draft.value), {}).dump(2) + "\n";
				const SkinEditor::Output output{ std::filesystem::u8path(path), { text.begin(), text.end() } };
				SkinEditor::Publish(std::span(&output, 1));
			}
		} else if (operation == "import") {
			auto imported = SkinCharacters::Import(std::filesystem::u8path(path));
			RememberEdit();
			draft.value = draft.layer == "character" ? imported.all : imported.materials.contains(draft.key) ? imported.materials.at(draft.key) :
			                                                                                                   Changes{};
			draft.importedCharacter = std::move(imported);
			SyncTextureInputs();
			Invalidate();
		} else {
			SkinCharacters::Customization value;
			if (const auto* current = SkinCharacters::Find(*characters, draft.target.key))
				value = current->customization;
			if (draft.importedCharacter)
				value = *draft.importedCharacter;
			value.name = draft.name;
			if (draft.layer == "character")
				value.all = draft.value;
			else
				value.materials[draft.key] = draft.value;
			SkinCharacters::Export(std::filesystem::u8path(path), draft.target, value);
		}
	} else if (operation == "pack") {
		SkinEditor::TextureTools options;
		options.detail = a_request.value("detail", false);
		options.compress = a_request.value("compress", true);
		options.channels = a_request.value("channels", options.channels);
		options.defaults = a_request.value("defaults", options.defaults);
		options.normal = a_request.value("normal", std::string());
		options.mask = a_request.value("mask", std::string());
		StartPacking(options, a_request.at("path").get<std::string>());
	} else if (operation == "channelPreview") {
		const auto path = a_request.at("path").get<std::string>();
		CheckPath(path);
		const auto channel = a_request.value("channel", 0);
		if (channel < 0 || channel > 4)
			throw std::invalid_argument("Channel must be 0 (RGB) through 4 (alpha)");
		channelPreview = SkinEditor::ChannelPreview(path, channel);
	}
	auto result = Inspect();
	{
		std::lock_guard lock(jobMutex);
		result["jobRunning"] = jobRunning;
		result["jobError"] = jobError;
		result["jobPublishFailed"] = jobPublishFailed;
		result["jobOutputPending"] = !jobBytes.empty();
	}
	return result;
}

json SkinProfiles::Control(Skin& a_skin, const json& a_request)
{
	if (!a_request.is_object())
		throw std::invalid_argument("Skin editor request must be an object");
	const auto schema = Schema();
	Util::ValidateSettingsSchema(a_request, schema, "skinEditor", [](const std::string& value, const json& field) {
		if (field.contains("enum") && std::ranges::find(field.at("enum"), value) == field.at("enum").end())
			throw std::invalid_argument("Unknown skin editor choice");
	});
	for (const auto& [key, value] : a_request.items()) {
		if (!schema["properties"].contains(key))
			throw std::invalid_argument("Unknown skin editor field: " + key);
		if (value.is_string() && value.get_ref<const std::string&>().size() > 32767)
			throw std::invalid_argument("Skin editor text exceeds its limit");
	}
	if (a_request.contains("actorId") && (!a_request["actorId"].is_number_unsigned() && (!a_request["actorId"].is_number_integer() || a_request["actorId"].get<int64_t>() < 0)))
		throw std::invalid_argument("Actor ID must be an unsigned integer");
	if (a_request.contains("actorId") && a_request["actorId"].get<uint64_t>() > UINT32_MAX)
		throw std::invalid_argument("Actor ID exceeds 32 bits");
	std::lock_guard lock(mutex);
	return Execute(a_skin, a_request);
}

json SkinProfiles::Schema()
{
	json parameters = json::object(), maps = json::object();
	for (const auto& field : SkinMaterials::ParameterTable()) parameters[field.name] = field.integer ? json{ { "type", "boolean" } } : json{ { "type", "number" }, { "minimum", field.minimum }, { "maximum", field.maximum } };
	for (const auto* name : SkinMaterials::TextureNames) maps[name] = { { "type", "string" }, { "maxLength", 1024 } };
	const json text{ { "type", "string" }, { "maxLength", 32767 } };
	return
	{
		{ "type", "object" }, { "additionalProperties", false }, { "properties", { { "operation", { { "type", "string" }, { "maxLength", 32 }, { "enum", Operations } } }, { "enabled", { { "type", "boolean" } } }, { "actorId", { { "type", "integer" }, { "minimum", 0 }, { "maximum", UINT32_MAX } } }, { "key", { { "type", "string" }, { "maxLength", 1024 } } }, { "layer", { { "type", "string" }, { "maxLength", 32 }, { "enum", { "material", "character", "characterMaterial" } } } }, { "changes", { { "type", "object" }, { "additionalProperties", false }, { "properties", { { "parameters", { { "type", "object" }, { "additionalProperties", false }, { "properties", parameters } } }, { "textures", { { "type", "object" }, { "additionalProperties", false }, { "properties", maps } } } } } }, { "path", text }, { "detail", { { "type", "boolean" } } }, { "compress", { { "type", "boolean" } } }, { "channels", { { "type", "array" }, { "minItems", 4 }, { "maxItems", 4 }, { "items", text } } }, { "defaults", { { "type", "array" }, { "minItems", 4 }, { "maxItems", 4 }, { "items", { { "type", "number" }, { "minimum", 0 }, { "maximum", 1 } } } } }, { "normal", text }, { "mask", text }, { "channel", { { "type", "integer" }, { "minimum", 0 }, { "maximum", 4 } } } } } };
	}
