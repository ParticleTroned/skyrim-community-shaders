#include "ColorSource.h"

#include "TruePBR.h"
#include "Utils/Form.h"
#include "Utils/Game.h"

#include <vector>

namespace SnowCoverColorSource
{
	namespace
	{
		std::array<RE::TESLandTexture*, 2> records{};
		bool discovered = false;

		using SourceKeys = std::array<Detail::SourceKey<RE::BGSTextureSet>, 2>;
		std::optional<SourceKeys> resolvedKey;

		SourceKeys CurrentKey()
		{
			SourceKeys result{};
			const auto& pbr = globals::features::truePBR;
			const bool pbrEnabled = pbr.loaded && pbr.settings.Enabled != 0;
			for (size_t i = 0; i < records.size(); ++i) {
				result[i] = Detail::ReadSourceKey(records[i] ? records[i]->textureSet : nullptr, pbrEnabled,
					Util::GetSeasonalSwap, [](RE::BGSTextureSet* set) { return set->GetTexturePath(RE::BSTextureSet::Texture::kDiffuse); });
			}
			return result;
		}
	}

	void Discover()
	{
		if (discovered)
			return;
		auto* handler = RE::TESDataHandler::GetSingleton();
		if (!handler)
			return;
		discovered = true;
		Util::FormEditorIDIndex editorIDs;
		std::vector<RE::TESLandTexture*> available;
		std::vector<Detail::Candidate> candidates;
		for (auto* record : handler->GetFormArray<RE::TESLandTexture>()) {
			if (!record)
				continue;
			auto* file = record->GetFile(0);
			const auto* path = record->textureSet ? record->textureSet->GetTexturePath(RE::BSTextureSet::Texture::kDiffuse) : nullptr;
			available.push_back(record);
			candidates.push_back({ Util::GetFormEditorID(record, &editorIDs), path ? path : "",
				file && Util::ToLowerAscii(file->GetFilename()) == "skyrim.esm" });
		}
		const auto selected = Detail::SelectRecords(candidates);
		for (size_t i = 0; i < records.size(); ++i) {
			if (selected[i].index)
				records[i] = available[*selected[i].index];
			else if (selected[i].ambiguous)
				logger::warn("Snow Cover: ambiguous landscape snow source {}; using its standard texture path", Detail::DefaultPaths[i]);
		}
	}

	std::array<Source, 2> Resolve()
	{
		const auto key = CurrentKey();
		std::array<Source, 2> result;
		for (size_t i = 0; i < key.size(); ++i) {
			try {
				result[i] = Detail::ResolveTextureSet(key[i], { std::filesystem::path(Detail::DefaultPaths[i]), false },
					[](const RE::BGSTextureSet* set) { return globals::features::truePBR.IsPBRTextureSet(set); });
			} catch (const std::invalid_argument& error) {
				logger::warn("Snow Cover: invalid landscape color source {}: {}; retaining configured color", Detail::DefaultPaths[i], error.what());
			}
		}
		// Retain prior interned names so address reuse cannot hide a path change.
		static std::array<RE::BSFixedString, 2> resolvedPaths;
		for (size_t i = 0; i < resolvedPaths.size(); ++i)
			resolvedPaths[i] = key[i].diffusePath ? key[i].diffusePath : "";
		resolvedKey = key;
		return result;
	}

	bool Changed()
	{
		return resolvedKey && *resolvedKey != CurrentKey();
	}
}
