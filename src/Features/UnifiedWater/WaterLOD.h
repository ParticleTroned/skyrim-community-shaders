#pragma once

#include "RE/B/BSMultiBound.h"
#include "RE/B/BSMultiBoundNode.h"
#include "RE/B/BSMultiBoundShape.h"
#include "RE/N/NiRTTI.h"
#include "RE/N/NiSmartPointer.h"

#include <atomic>
#include <unordered_map>

/** @brief Retains native terrain water while replacements are attached; ownership operations require the water-system lock. */
class UnifiedWaterLOD
{
public:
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

	/// Pins both nodes until the replacement is detached and its original restored.
	void Register(RE::BSMultiBoundNode* replacement, RE::BSMultiBoundNode* original)
	{
		originals.insert_or_assign(replacement, Entry{ RE::NiPointer<RE::BSMultiBoundNode>{ replacement }, RE::NiPointer<RE::BSMultiBoundNode>{ original } });
		replacement->SetAppCulled(IsCulled());
	}

	/// Allows unchanged visibility to skip the water-system lock and node traversal.
	bool IsCulled() const { return culled.load(std::memory_order_acquire); }

	/// Updates owned roots only; callers hold the water-system lock.
	void SetCulled(bool value)
	{
		if (IsCulled() == value)
			return;
		for (const auto& [replacement, entry] : originals)
			entry.replacement->SetAppCulled(value);
		culled.store(value, std::memory_order_release);
	}

	/// Recognizes the replacement root and its directly attached generated tiles.
	bool Contains(const RE::NiAVObject* water) const
	{
		return water && (originals.contains(water) || originals.contains(water->parent));
	}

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
	};
	std::unordered_map<const RE::NiAVObject*, Entry> originals;
	std::atomic_bool culled{ false };
};
