#pragma once
#include <cstddef>

namespace RE
{
	class NiSourceTexture;
}
namespace Util::NativeTextureLoading
{
	/** VR shader-resource-manager creation ABI. */
	using Create = void (*)(void*, RE::NiSourceTexture*);
	inline constexpr std::size_t kCreateSlot = 0x1A;
}
