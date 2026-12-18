#include "VRMenuShaders.h"
#include "Utils/ResourceName.h"

#include <type_traits>

VRMenuShaders::Programs VRMenuShaders::Request::Build() const
{
	Programs result;
	const auto compile = [&](auto& shader, const wchar_t* path,
							 const std::vector<std::pair<const char*, const char*>>& defines,
							 const char* profile, const char* name) {
		if (Cancelled())
			return false;
		using Shader = std::remove_pointer_t<decltype(shader.get())>;
		shader.attach(static_cast<Shader*>(Util::CompileShader(context, path, defines, profile, "main")));
		if (!shader)
			throw std::runtime_error("VR menu shader preparation failed");
		Util::SetResourceName(shader.get(), name);
		return !Cancelled();
	};
	if (!compile(result.vertex, L"Data/Shaders/Upscaling/UpscaleVS.hlsl", {}, "vs_5_0", "Upscaling::VRMenuFullscreenVS") ||
		!compile(result.composite, L"Data/Shaders/Upscaling/VRMenuLayerCompositePS.hlsl", {}, "ps_5_0", "Upscaling::VRMenuLayerCompositePS") ||
		!compile(result.pointerOverlay, L"Data/Shaders/Upscaling/VRMenuPointerOverlayPS.hlsl", {}, "ps_5_0", "Upscaling::VRMenuPointerOverlayPS") ||
		!compile(result.pointerComposite, L"Data/Shaders/Upscaling/VRMenuLayerCompositePS.hlsl", { { "POINTER_OVERLAY", "1" } }, "ps_5_0", "Upscaling::VRMenuPointerCompositePS"))
		return {};
	return result;
}
