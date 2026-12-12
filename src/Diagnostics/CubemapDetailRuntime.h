#pragma once

#include "Diagnostics/CubemapDetail.h"

#include <RE/B/BSCubeMapCamera.h>
#include <RE/B/BSShader.h>
#include <Windows.h>

namespace CSX::ProfilerRecording::CubemapDetail
{
	static_assert(RE::BSShader::Type::None == 0 && RE::BSShader::Type::Grass == 1 && RE::BSShader::Type::Sky == 2 &&
				  RE::BSShader::Type::Water == 3 && RE::BSShader::Type::BloodSplatter == 4 && RE::BSShader::Type::ImageSpace == 5 &&
				  RE::BSShader::Type::Lighting == 6 && RE::BSShader::Type::Effect == 7 && RE::BSShader::Type::Utility == 8 &&
				  RE::BSShader::Type::DistantTree == 9 && RE::BSShader::Type::Particle == 10 && RE::BSShader::Type::Total + 1 == kShaderNames.size());

	/** Preserve only a module basename and relative address, independent of ASLR and install paths. */
	inline void ReadCaller(Capture& capture, const void* returnAddress) noexcept
	{
		HMODULE module = nullptr;
		if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
				reinterpret_cast<LPCSTR>(returnAddress), &module))
			return;
		std::array<char, 1024> path{};
		const auto length = GetModuleFileNameA(module, path.data(), static_cast<DWORD>(path.size()));
		if (!length || length >= path.size())
			return;
		const char* name = path.data();
		for (size_t i = 0; i < length; ++i)
			if (path[i] == '\\' || path[i] == '/')
				name = path.data() + i + 1;
		capture.callerModuleTruncated = CopyText(capture.callerModule, name);
		capture.callerOffset = reinterpret_cast<uintptr_t>(returnAddress) - reinterpret_cast<uintptr_t>(module);
		capture.callerAvailable = true;
	}

	/** Copy a bounded list of input roots while the engine owns them; retain no engine pointers. */
	inline void ReadCamera(Capture& capture, RE::NiAVObject* camera) noexcept
	{
		if (!camera)
			return;
		capture.cameraIdentity = reinterpret_cast<uintptr_t>(camera);
		capture.cameraNameTruncated = CopyText(capture.cameraName, camera->name.c_str());
		const auto& data = static_cast<RE::BSCubeMapCamera*>(camera)->GetCubeMapRuntimeData();
		capture.sceneRootCount = data.scenes.size();
		for (size_t i = 0; i < std::min<size_t>(capture.sceneRootCount, kMaximumSceneRoots); ++i) {
			if (const auto* root = data.scenes[static_cast<uint32_t>(i)].get()) {
				auto& saved = capture.sceneRoots[i];
				saved.identity = reinterpret_cast<uintptr_t>(root);
				saved.nameTruncated = CopyText(saved.name, root->name.c_str());
			}
		}
	}
}
