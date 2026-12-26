#pragma once

#include <memory>

namespace RE
{
	class BSFadeNode;
	class BSRenderPass;
}

namespace VRShadowBatch
{
	/** Release the conditional reference without an extra NiPointer increment and decrement. */
	struct ReleaseFadeNode
	{
		void operator()(RE::BSFadeNode* a_node) const noexcept;
	};
	using FadeNodeOwner = std::unique_ptr<RE::BSFadeNode, ReleaseFadeNode>;

	/** Keep the current node alive through a VR animated shadow draw. Native fallbacks require no owner. */
	[[nodiscard]] bool TryRetainTreeShadow(const RE::BSRenderPass& a_pass, FadeNodeOwner& a_owner);

	/** Install VR-only shadow submission isolation and its paired native retirement hooks. */
	void Install();
}
