#pragma once

#include <cstdint>

namespace RE
{
	class BSShader;
}

namespace BSShaderHooks
{
	/// Applies loose pixel-shader overrides after the engine has populated its owning shader table.
	void hk_LoadShaders(RE::BSShader* bsShader, std::uintptr_t stream);
}
