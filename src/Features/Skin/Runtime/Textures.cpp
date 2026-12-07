#include "Textures.h"

#include "../Editor/Files.h"
#include "Globals.h"
#include "Utils/DdsResource.h"

#include <DirectXTex.h>

namespace SkinTextures
{
	namespace
	{
		DirectX::TexMetadata Metadata(std::span<const uint8_t> a_bytes)
		{
			DirectX::TexMetadata metadata{};
			if (FAILED(DirectX::GetMetadataFromDDSMemory(a_bytes.data(), a_bytes.size(), DirectX::DDS_FLAGS_NONE, metadata)) ||
				metadata.dimension != DirectX::TEX_DIMENSION_TEXTURE2D || metadata.arraySize != 1 || metadata.IsCubemap() ||
				!metadata.width || !metadata.height || metadata.width > 4096 || metadata.height > 4096 || metadata.mipLevels > 13)
				throw std::runtime_error("Expected a single 2D DDS texture.");
			switch (DirectX::MakeLinear(metadata.format)) {
			case DXGI_FORMAT_R8G8B8A8_UNORM:
			case DXGI_FORMAT_B8G8R8A8_UNORM:
			case DXGI_FORMAT_BC1_UNORM:
			case DXGI_FORMAT_BC2_UNORM:
			case DXGI_FORMAT_BC3_UNORM:
			case DXGI_FORMAT_R8_UNORM:
			case DXGI_FORMAT_BC4_UNORM:
			case DXGI_FORMAT_BC5_UNORM:
			case DXGI_FORMAT_BC7_UNORM:
				break;
			default:
				throw std::runtime_error("Use RGBA8, BC1/2/3/7, or BC5 UNORM for detail normals without a mask.");
			}
			size_t total = 0;
			for (size_t mip = 0; mip < metadata.mipLevels; ++mip) {
				size_t row = 0, slice = 0;
				if (FAILED(DirectX::ComputePitch(metadata.format, std::max(size_t{ 1 }, metadata.width >> mip), std::max(size_t{ 1 }, metadata.height >> mip), row, slice)))
					throw std::runtime_error("Invalid DDS pitch");
				total += slice;
			}
			if (total > 32 * 1024 * 1024)
				throw std::runtime_error("Skin texture exceeds 32 MiB");
			return metadata;
		}
	}

	DXGI_FORMAT Validate(const std::string& a_path)
	{
		if (!a_path.empty()) {
			const auto bytes = SkinEditor::ReadResource(a_path);
			const auto metadata = Metadata(bytes);
			DirectX::ScratchImage image;
			if (FAILED(DirectX::LoadFromDDSMemory(bytes.data(), bytes.size(), DirectX::DDS_FLAGS_NONE, nullptr, image)))
				throw std::runtime_error("DDS decoding failed.");
			return metadata.format;
		}
		return DXGI_FORMAT_UNKNOWN;
	}

	Resource Load(const std::string& a_path)
	{
		Resource result;
		if (a_path.empty())
			return result;
		try {
			const auto bytes = SkinEditor::ReadResource(a_path);
			const auto metadata = Metadata(bytes);
			DirectX::ScratchImage image;
			if (FAILED(DirectX::LoadFromDDSMemory(bytes.data(), bytes.size(), DirectX::DDS_FLAGS_NONE, nullptr, image)))
				throw std::runtime_error("DDS decoding failed.");
			image.OverrideFormat(DirectX::MakeLinear(metadata.format));
			result.bytes = image.GetPixelsSize();
			if (result.bytes > 32 * 1024 * 1024)
				throw std::runtime_error("Skin texture exceeds the 32 MiB resident budget");
			const auto name = std::format("Skin::ProfileTexture:{}", a_path);
			result.view = Util::CreateDDSTextureFromImage(globals::d3d::device, image, name.c_str());
			result.reconstructNormal = metadata.format == DXGI_FORMAT_BC5_UNORM;
			result.grayscale = metadata.format == DXGI_FORMAT_R8_UNORM || metadata.format == DXGI_FORMAT_BC4_UNORM;
			if (metadata.format == DXGI_FORMAT_BC5_SNORM)
				throw std::runtime_error("Use unsigned BC5 or an RGB normal texture.");
		} catch (const std::exception& e) {
			result.view = nullptr;
			result.error = e.what();
			logger::warn("[Advanced Skin] {}: {}", a_path, result.error);
		}
		return result;
	}
}
