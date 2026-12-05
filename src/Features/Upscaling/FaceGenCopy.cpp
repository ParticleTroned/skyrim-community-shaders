#include "FaceGenCopy.h"

#include "Globals.h"
#include "Utils/D3D.h"
#include <RE/N/NiTexture.h>
#include <RE/R/RenderTargetProperties.h>
#include <RE/R/Renderer.h>
#include <REL/Module.h>
#include <REL/Relocation.h>
#include <REX/W32/Bridge.h>
#include <SKSE/Version.h>
#include <array>
#include <atomic>
#include <cstring>
#include <memory>

namespace
{
	enum class CopyFailure
	{
		None,
		InvalidInput,
		MissingSource,
		IncompatibleSource,
		AllocationFailed,
		IncompleteAllocation,
		IncompatibleDestination
	};

	std::atomic<CopyFailure> lastFailure{ CopyFailure::None };

	RE::NiTexture::RendererData* FailCopy(CopyFailure a_failure, const char* a_reason)
	{
		if (lastFailure.exchange(a_failure, std::memory_order_relaxed) != a_failure)
			logger::error("[Upscaling] FaceGen texture copy skipped: {}", a_reason);
		return nullptr;
	}

	struct RendererDataDeleter
	{
		void operator()(RE::NiTexture::RendererData* a_texture) const noexcept
		{
			if (a_texture->resourceView)
				REX::W32::AsReal(a_texture->resourceView)->Release();
			if (a_texture->texture)
				REX::W32::AsReal(a_texture->texture)->Release();
			delete a_texture;
		}
	};

	struct TextureDimensions
	{
		std::uint32_t width, height;
	};

	bool IsCopyCompatible(const D3D11_TEXTURE2D_DESC& a_desc, TextureDimensions a_dimensions)
	{
		const bool rgba8 = a_desc.Format >= DXGI_FORMAT_R8G8B8A8_TYPELESS && a_desc.Format <= DXGI_FORMAT_R8G8B8A8_SINT;
		return a_dimensions.width > 0 && a_dimensions.height > 0 &&
		       a_dimensions.width <= D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION &&
		       a_dimensions.height <= D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION &&
		       a_desc.Width == a_dimensions.width && a_desc.Height == a_dimensions.height &&
		       a_desc.MipLevels == 1 && a_desc.ArraySize == 1 &&
		       a_desc.SampleDesc.Count == 1 && a_desc.SampleDesc.Quality == 0 && rgba8;
	}

	struct FaceGenCopyHook
	{
		static RE::NiTexture::RendererData* thunk(RE::BSGraphics::Renderer* a_renderer, RE::RENDER_TARGET a_target, D3D11_USAGE a_usage)
		{
			if (!a_renderer || !globals::d3d::context || !Util::IsValidRenderTargetIndex(static_cast<std::int32_t>(a_target)) ||
				(a_usage != D3D11_USAGE_DEFAULT && a_usage != D3D11_USAGE_DYNAMIC && a_usage != D3D11_USAGE_STAGING))
				return FailCopy(CopyFailure::InvalidInput, "invalid renderer, target or usage");
			auto* source = REX::W32::AsReal(a_renderer->GetRuntimeData().renderTargets[a_target].texture);
			if (!source)
				return FailCopy(CopyFailure::MissingSource, "missing source render target");

			// The manager is stored inline; VR records have a larger stride than flat records.
			static REL::Relocation<std::uintptr_t> manager{ REL::RelocationID(524970, 411451) };
			const std::size_t stride = globals::game::isVR ? 0x28 : sizeof(RE::BSGraphics::RenderTargetProperties);
			TextureDimensions dimensions{};
			std::memcpy(&dimensions, reinterpret_cast<const void*>(manager.address() + static_cast<std::size_t>(a_target) * stride), sizeof(dimensions));
			D3D11_TEXTURE2D_DESC sourceDesc{};
			source->GetDesc(&sourceDesc);
			if (!IsCopyCompatible(sourceDesc, dimensions))
				return FailCopy(CopyFailure::IncompatibleSource, "source does not match the FaceGen copy dimensions or format");

			using CreateTexture = RE::NiTexture::RendererData*(RE::BSGraphics::Renderer*, std::uint32_t, std::uint32_t, const void*, D3D11_USAGE, DXGI_FORMAT, bool);
			static REL::Relocation<CreateTexture> createTexture{ REL::VariantID(75511, 77303, 0xDBFCF0) };
			std::unique_ptr<RE::NiTexture::RendererData, RendererDataDeleter> texture{
				createTexture(a_renderer, dimensions.width, dimensions.height, nullptr, a_usage, DXGI_FORMAT_R8G8B8A8_UNORM, false)
			};
			if (!texture)
				return FailCopy(CopyFailure::AllocationFailed, "texture allocation failed");
			if (!texture->texture || (a_usage != D3D11_USAGE_STAGING && !texture->resourceView))
				return FailCopy(CopyFailure::IncompleteAllocation, "texture allocation returned incomplete resources");
			auto* destination = REX::W32::AsReal(texture->texture);
			D3D11_TEXTURE2D_DESC destinationDesc{};
			destination->GetDesc(&destinationDesc);
			if (destination == source || destinationDesc.Usage != a_usage || !IsCopyCompatible(destinationDesc, dimensions))
				return FailCopy(CopyFailure::IncompatibleDestination, "allocated texture is incompatible with the source");

			Util::SetResourceName(destination, "Upscaling::FaceGenCopy");
			if (texture->resourceView)
				Util::SetResourceName(REX::W32::AsReal(texture->resourceView), "Upscaling::FaceGenCopy.SRV");
			globals::d3d::context->CopyResource(destination, source);
			lastFailure.store(CopyFailure::None, std::memory_order_relaxed);
			return texture.release();
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};
}

void UpscalingFaceGen::Install(std::uintptr_t a_updateFunction)
{
	if (REL::Module::IsVR() && REL::Module::get().version() != SKSE::RUNTIME_VR_1_4_15) {
		logger::warn("[Upscaling] FaceGen copy guard not installed: unsupported VR runtime");
		return;
	}
	const bool modernAE = REL::Module::IsAE() && REL::Module::get().version() >= REL::Version(1, 7, 99, 0);
	const std::size_t offset = REL::Module::IsAE() ? (modernAE ? 0x19E : 0x187) : 0x119;
	const auto expectedTarget = REL::VariantID(75524, 77318, 0xDC08A0).address();
	const auto text = REL::Module::get().segment(REL::Segment::textx);
	const auto contains = [&text](std::uintptr_t a_address, std::size_t a_size) {
		return a_address >= text.address() && a_address - text.address() <= text.size() &&
		       a_size <= text.size() - (a_address - text.address());
	};
	std::array<std::uint8_t, 5> call{};
	if (!contains(a_updateFunction, offset + call.size()) || !contains(expectedTarget, 1)) {
		logger::warn("[Upscaling] FaceGen copy guard not installed: addresses outside executable code");
		return;
	}
	const auto callsite = a_updateFunction + offset;
	SIZE_T read = 0;
	if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(callsite), call.data(), call.size(), &read) ||
		read != call.size() || call[0] != 0xE8) {
		logger::warn("[Upscaling] FaceGen copy guard not installed: expected native CALL");
		return;
	}
	std::int32_t displacement{};
	std::memcpy(&displacement, call.data() + 1, sizeof(displacement));
	if (callsite + call.size() + static_cast<std::intptr_t>(displacement) != expectedTarget) {
		logger::warn("[Upscaling] FaceGen copy guard not installed: native call is modified or unsupported");
		return;
	}
	stl::write_thunk_call<FaceGenCopyHook>(callsite);
}
