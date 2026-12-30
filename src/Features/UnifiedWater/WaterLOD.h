#pragma once

#include "RE/B/BSMultiBound.h"
#include "RE/B/BSMultiBoundNode.h"
#include "RE/B/BSMultiBoundShape.h"
#include "RE/N/NiAVObject.h"
#include "RE/N/NiRTTI.h"
#include "RE/N/NiSmartPointer.h"

#include <atomic>
#include <cstdint>
#include <unordered_map>
#include <utility>
#include <vector>

/** @brief Retains native terrain water while replacements are attached; ownership operations require the water-system lock. */
class UnifiedWaterLOD
{
public:
	/// WaterCache can merge tiles above level 4, where no single cell covers a whole tile.
	static constexpr std::uint32_t PerCellLevel = 4;

	/// Hold coordinates only. The engine can replace cells and tiles between updates.
	using PendingCells = std::vector<std::pair<std::int32_t, std::int32_t>>;

	/// Limits root-only copying to plain nodes without additional clone-time behavior.
	static bool CanCloneRootOnly(const RE::BSMultiBoundNode* node)
	{
		static const auto* rootRTTI = REL::Relocation<const RE::NiRTTI*>{ RE::NiRTTI_BSMultiBoundNode }.get();
		return node && node->GetRTTI() == rootRTTI && !node->GetControllers() &&
		       !node->collisionObject && node->GetExtraDataSize() == 0 &&
		       node->GetRuntimeData().multiBound && node->GetRuntimeData().multiBound->data;
	}

	/// Clones plain roots from an empty template; preserves native cloning for custom hierarchies.
	static RE::NiPointer<RE::BSMultiBoundNode> CloneRoot(RE::BSMultiBoundNode* original, RE::BSMultiBoundNode* emptyTemplate)
	{
		if (!original || !original->GetRuntimeData().multiBound || !original->GetRuntimeData().multiBound->data)
			return {};
		const auto& originalData = original->GetRuntimeData();
		if (CanCloneRootOnly(original) && CanCloneRootOnly(emptyTemplate) && emptyTemplate->GetChildren().size() == 0) {
			auto root = CloneNode(emptyTemplate);
			if (root && root.get() != original && CanCloneRootOnly(root.get()) && root->GetChildren().size() == 0) {
				RE::NiPointer<RE::NiObject> bound{ originalData.multiBound->Clone() };
				if (bound && bound->GetRTTI() == originalData.multiBound->GetRTTI() &&
					HasIndependentBound(static_cast<RE::BSMultiBound*>(bound.get()), originalData.multiBound.get())) {
					root->GetRuntimeData().multiBound = RE::NiPointer<RE::BSMultiBound>{ static_cast<RE::BSMultiBound*>(bound.get()) };
					root->GetRuntimeData().cullingMode = originalData.cullingMode;
					root->name = original->name;
					root->GetFlags() = original->GetFlags();
					root->local = original->local;
					return root;
				}
			}
		}
		// An unusable optional template must not prevent the native cloning path.
		auto root = CloneNode(original);
		return root && HasIndependentBound(root->GetRuntimeData().multiBound.get(), originalData.multiBound.get()) ? root : RE::NiPointer<RE::BSMultiBoundNode>{};
	}

	/// Keeps the native visibility source and both water nodes alive until terrain detach.
	void Register(RE::BSMultiBoundNode* replacement, RE::BSMultiBoundNode* original, RE::NiAVObject* landMesh, bool perCell)
	{
		Entry entry{
			RE::NiPointer<RE::BSMultiBoundNode>{ replacement },
			RE::NiPointer<RE::BSMultiBoundNode>{ original },
			RE::NiPointer<RE::NiAVObject>{ landMesh },
			perCell
		};
		entry.ApplyCull(IsCulled());
		originals.insert_or_assign(replacement, std::move(entry));
	}

	/// Allows unchanged visibility to skip the water-system lock and node traversal.
	bool IsCulled() const { return culled.load(std::memory_order_acquire); }

	/// Applies the global interior or map state to owned roots under the water-system lock.
	void SetCulled(bool value)
	{
		if (IsCulled() == value)
			return;
		for (const auto& [replacement, entry] : originals)
			entry.ApplyCull(value);
		culled.store(value, std::memory_order_release);
	}

	/// Refreshes active roots after a water-only detach can change the selected terrain level.
	template <class UpdateTiles>
	void RefreshGrid(const RE::NiNode* activeRoot, UpdateTiles&& updateTiles) const
	{
		const bool hideWater = IsCulled();
		for (const auto& [replacement, entry] : originals) {
			if (replacement->parent != activeRoot)
				continue;
			entry.ApplyCull(hideWater);
			if (entry.perCell)
				updateTiles(entry.replacement.get());
		}
	}

	/// Resolves a generated tile or its root to the pinned replacement under the water-system lock.
	RE::BSMultiBoundNode* FindRoot(const RE::NiAVObject* water) const
	{
		if (!water)
			return nullptr;
		auto entry = originals.find(water);
		if (entry == originals.end() && water->parent)
			entry = originals.find(water->parent);
		return entry == originals.end() ? nullptr : entry->second.replacement.get();
	}

	/// Recognizes the replacement root and its directly attached generated tiles.
	bool Contains(const RE::NiAVObject* water) const { return FindRoot(water) != nullptr; }

	/// Keeps the native node alive while detach restores it to the terrain chunk.
	RE::NiPointer<RE::BSMultiBoundNode> GetOriginal(const RE::NiAVObject* replacement) const
	{
		const auto entry = originals.find(replacement);
		if (entry == originals.end())
			return {};
		return entry->second.original;
	}
	/// Releases ownership after the replacement is detached and native geometry is restored.
	void Remove(const RE::NiAVObject* replacement) { originals.erase(replacement); }

private:
	static RE::NiPointer<RE::BSMultiBoundNode> CloneNode(RE::BSMultiBoundNode* source)
	{
		// Clone initializes the engine's cloning context and completes reference fixups.
		RE::NiPointer<RE::NiObject> clone{ source->Clone() };
		const auto root = clone ? clone->AsMultiBoundNode() : nullptr;
		return root && root != source && root->GetRTTI() == source->GetRTTI() ? RE::NiPointer<RE::BSMultiBoundNode>{ root } : RE::NiPointer<RE::BSMultiBoundNode>{};
	}

	static bool HasIndependentBound(const RE::BSMultiBound* clone, const RE::BSMultiBound* source)
	{
		// Both the container and its mutable shape must be independent of native water.
		return clone && clone != source && clone->GetRTTI() == source->GetRTTI() && clone->data &&
		       clone->data.get() != source->data.get() && clone->data->GetRTTI() == source->data->GetRTTI();
	}

	struct Entry
	{
		RE::NiPointer<RE::BSMultiBoundNode> replacement;
		RE::NiPointer<RE::BSMultiBoundNode> original;
		RE::NiPointer<RE::NiAVObject> landMesh;
		bool perCell;

		void ApplyCull(bool hideWater) const
		{
			// Native terrain selection hides land and water together, even across a water-only detach.
			const bool hidden = hideWater || (landMesh && landMesh->GetAppCulled());
			if (replacement->GetAppCulled() != hidden)
				replacement->SetAppCulled(hidden);
		}
	};
	std::unordered_map<const RE::NiAVObject*, Entry> originals;
	std::atomic_bool culled{ false };
};
