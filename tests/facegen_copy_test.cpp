#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <d3d11.h>
#include <iostream>
#include <memory>
#include <source_location>
#include <utility>

namespace
{
	void Check(bool a_condition, const std::source_location a_where = std::source_location::current())
	{
		if (!a_condition) {
			std::cerr << "FaceGen copy check failed at " << a_where.line() << '\n';
			std::exit(1);
		}
	}

	struct Texture
	{
		D3D11_TEXTURE2D_DESC desc{};
		unsigned releases = 0;
		void GetDesc(D3D11_TEXTURE2D_DESC* a_desc) { *a_desc = desc; }
		void Release() { ++releases; }
	};
	struct View
	{
		unsigned releases = 0;
		void Release() { ++releases; }
	};
	struct Context
	{
		unsigned copies = 0;
		Texture* destination = nullptr;
		Texture* source = nullptr;
		void CopyResource(Texture* a_destination, Texture* a_source)
		{
			++copies;
			destination = a_destination;
			source = a_source;
		}
	};

	namespace RE
	{
		enum RENDER_TARGET : std::int32_t
		{
			kFaceGen = 15
		};
		namespace BSGraphics
		{
			struct RenderTargetProperties
			{
				std::byte bytes[0x1C];
			};
			struct Renderer
			{
				struct Target
				{
					Texture* texture = nullptr;
				};
				struct Runtime
				{
					std::array<Target, 128> renderTargets{};
				} runtime;
				Runtime& GetRuntimeData() { return runtime; }
			};
		}
		struct NiTexture
		{
			struct RendererData
			{
				Texture* texture = nullptr;
				View* resourceView = nullptr;
				static inline unsigned deleted = 0;
				~RendererData() { ++deleted; }
			};
		};
	}
	namespace globals
	{
		namespace game
		{
			bool isVR = false;
		}
		namespace d3d
		{
			Context* context = nullptr;
		}
	}
	namespace logger
	{
		unsigned errors = 0;
		template <class... Args>
		void error(Args&&...)
		{
			++errors;
		}
	}
	namespace REX::W32
	{
		template <class T>
		T* AsReal(T* a_value)
		{
			return a_value;
		}
	}
	namespace Util
	{
		unsigned names = 0;
		template <class T>
		void SetResourceName(T* a_value, const char*)
		{
			Check(a_value != nullptr);
			++names;
		}
		bool IsValidRenderTargetIndex(std::int32_t a_index) { return a_index >= 0 && a_index < (globals::game::isVR ? 128 : 114); }
	}

	std::array<std::byte, 128 * 0x28> properties{};
	Texture sourceTexture, destinationTexture;
	View view;
	Context context;
	RE::BSGraphics::Renderer renderer;
	bool allocationFails = false, missingTexture = false, missingView = false;
	unsigned allocations = 0;
	RE::NiTexture::RendererData* CreateTexture(RE::BSGraphics::Renderer* a_renderer, std::uint32_t a_width,
		std::uint32_t a_height, const void* a_data, D3D11_USAGE a_usage, DXGI_FORMAT a_format, bool a_uav)
	{
		++allocations;
		Check(a_renderer == &renderer && a_width == 256 && a_height == 128);
		Check(!a_data && !a_uav && a_format == DXGI_FORMAT_R8G8B8A8_UNORM);
		Check(a_usage == D3D11_USAGE_DEFAULT || a_usage == D3D11_USAGE_DYNAMIC || a_usage == D3D11_USAGE_STAGING);
		if (allocationFails)
			return nullptr;
		return new RE::NiTexture::RendererData{ missingTexture ? nullptr : &destinationTexture, missingView ? nullptr : &view };
	}
	namespace REL
	{
		struct RelocationID
		{
			RelocationID(int, int) {}
		};
		struct VariantID
		{
			VariantID(int, int, int) {}
		};
		template <class T>
		struct Relocation
		{
			Relocation() = default;
			Relocation(RelocationID) {}
			Relocation(VariantID) {}
			std::uintptr_t address() const { return reinterpret_cast<std::uintptr_t>(properties.data()); }
			template <class... Args>
			auto operator()(Args&&... a_args) const
			{
				return CreateTexture(std::forward<Args>(a_args)...);
			}
		};
	}

#include "facegen_copy_under_test.h"

	void Reset(bool a_vr = false)
	{
		globals::game::isVR = a_vr;
		globals::d3d::context = &context;
		context = {};
		sourceTexture = {};
		destinationTexture = {};
		view = {};
		renderer = {};
		allocationFails = missingTexture = missingView = false;
		allocations = Util::names = logger::errors = RE::NiTexture::RendererData::deleted = 0;
		lastFailure.store(CopyFailure::None);
		properties.fill(std::byte{ 0xCC });
		const TextureDimensions dimensions{ 256, 128 };
		std::memcpy(properties.data() + RE::kFaceGen * (a_vr ? 0x28 : 0x1C), &dimensions, sizeof(dimensions));
		sourceTexture.desc = { .Width = 256, .Height = 128, .MipLevels = 1, .ArraySize = 1, .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc = { 1, 0 }, .Usage = D3D11_USAGE_DEFAULT };
		destinationTexture.desc = sourceTexture.desc;
		renderer.runtime.renderTargets[RE::kFaceGen].texture = &sourceTexture;
	}

	void CheckFailedBeforeAllocation()
	{
		Check(!FaceGenCopyHook::thunk(&renderer, RE::kFaceGen, D3D11_USAGE_DEFAULT));
		Check(allocations == 0 && context.copies == 0 && sourceTexture.releases == 0);
	}
}

int main()
{
	for (bool vr : { false, true }) {
		for (auto usage : { D3D11_USAGE_DEFAULT, D3D11_USAGE_DYNAMIC, D3D11_USAGE_STAGING }) {
			Reset(vr);
			destinationTexture.desc.Usage = usage;
			missingView = usage == D3D11_USAGE_STAGING;
			auto* result = FaceGenCopyHook::thunk(&renderer, RE::kFaceGen, usage);
			Check(result && context.copies == 1 && allocations == 1);
			Check(context.source == &sourceTexture && context.destination == &destinationTexture);
			Check(destinationTexture.releases == 0 && view.releases == 0 && sourceTexture.releases == 0);
			Check(Util::names == (missingView ? 1u : 2u));
			RendererDataDeleter{}(result);
			Check(destinationTexture.releases == 1 && view.releases == (missingView ? 0u : 1u));
			Check(RE::NiTexture::RendererData::deleted == 1);
		}
	}
	Reset();
	Check(!FaceGenCopyHook::thunk(nullptr, RE::kFaceGen, D3D11_USAGE_DEFAULT));
	Check(!FaceGenCopyHook::thunk(&renderer, static_cast<RE::RENDER_TARGET>(-1), D3D11_USAGE_DEFAULT));
	Check(!FaceGenCopyHook::thunk(&renderer, static_cast<RE::RENDER_TARGET>(114), D3D11_USAGE_DEFAULT));
	Check(!FaceGenCopyHook::thunk(&renderer, RE::kFaceGen, D3D11_USAGE_IMMUTABLE));
	Check(allocations == 0 && context.copies == 0);
	globals::d3d::context = nullptr;
	CheckFailedBeforeAllocation();
	Reset();
	renderer.runtime.renderTargets[RE::kFaceGen].texture = nullptr;
	CheckFailedBeforeAllocation();
	CheckFailedBeforeAllocation();
	Check(logger::errors == 1);
	renderer.runtime.renderTargets[RE::kFaceGen].texture = &sourceTexture;
	RendererDataDeleter{}(FaceGenCopyHook::thunk(&renderer, RE::kFaceGen, D3D11_USAGE_DEFAULT));
	renderer.runtime.renderTargets[RE::kFaceGen].texture = nullptr;
	Check(!FaceGenCopyHook::thunk(&renderer, RE::kFaceGen, D3D11_USAGE_DEFAULT));
	Check(logger::errors == 2);

	for (int field = 0; field < 7; ++field) {
		Reset();
		switch (field) {
		case 0:
			sourceTexture.desc.Width = 512;
			break;
		case 1:
			sourceTexture.desc.Height = 64;
			break;
		case 2:
			sourceTexture.desc.MipLevels = 2;
			break;
		case 3:
			sourceTexture.desc.ArraySize = 2;
			break;
		case 4:
			sourceTexture.desc.SampleDesc.Count = 2;
			break;
		case 5:
			sourceTexture.desc.SampleDesc.Quality = 1;
			break;
		case 6:
			sourceTexture.desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
			break;
		}
		CheckFailedBeforeAllocation();
	}
	for (std::uint32_t width : { 0u, 16385u, UINT32_MAX }) {
		Reset();
		const TextureDimensions dimensions{ width, 128 };
		std::memcpy(properties.data() + RE::kFaceGen * 0x1C, &dimensions, sizeof(dimensions));
		sourceTexture.desc.Width = width;
		CheckFailedBeforeAllocation();
	}
	for (auto format : { DXGI_FORMAT_R8G8B8A8_TYPELESS, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, DXGI_FORMAT_R8G8B8A8_SINT }) {
		Reset();
		sourceTexture.desc.Format = format;
		auto* result = FaceGenCopyHook::thunk(&renderer, RE::kFaceGen, D3D11_USAGE_DEFAULT);
		Check(result != nullptr);
		RendererDataDeleter{}(result);
	}
	Reset();
	allocationFails = true;
	Check(!FaceGenCopyHook::thunk(&renderer, RE::kFaceGen, D3D11_USAGE_DEFAULT));
	Check(allocations == 1 && context.copies == 0 && RE::NiTexture::RendererData::deleted == 0);
	for (bool noTexture : { false, true }) {
		for (bool noView : { false, true }) {
			if (!noTexture && !noView)
				continue;
			Reset();
			missingTexture = noTexture;
			missingView = noView;
			Check(!FaceGenCopyHook::thunk(&renderer, RE::kFaceGen, D3D11_USAGE_DEFAULT));
			Check(context.copies == 0 && RE::NiTexture::RendererData::deleted == 1);
			Check(destinationTexture.releases == (noTexture ? 0u : 1u) && view.releases == (noView ? 0u : 1u));
		}
	}
	Reset();
	destinationTexture.desc.Usage = D3D11_USAGE_IMMUTABLE;
	Check(!FaceGenCopyHook::thunk(&renderer, RE::kFaceGen, D3D11_USAGE_DEFAULT));
	Check(context.copies == 0 && destinationTexture.releases == 1 && view.releases == 1);
	Reset();
	destinationTexture.desc.Width = 128;
	Check(!FaceGenCopyHook::thunk(&renderer, RE::kFaceGen, D3D11_USAGE_DEFAULT));
	Check(context.copies == 0 && destinationTexture.releases == 1 && view.releases == 1);
	std::cout << "FaceGen copy ownership and failure checks passed\n";
}
