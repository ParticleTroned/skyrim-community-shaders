#include "TextureTools.h"

#include "Globals.h"
#include "Utils/DdsResource.h"
#include "Utils/Finite.h"

#include <DirectXTex.h>
#include <cmath>

namespace SkinEditor
{
	namespace
	{
		void Check(HRESULT a_result)
		{
			if (FAILED(a_result))
				throw std::runtime_error(std::format("Texture operation failed ({:08X}).", static_cast<uint32_t>(a_result)));
		}
		DirectX::ScratchImage ReadImage(const std::string& a_path, DXGI_FORMAT* a_sourceFormat = nullptr)
		{
			using namespace DirectX;
			const auto bytes = ReadResource(a_path);
			TexMetadata header{};
			HRESULT probe = GetMetadataFromDDSMemory(bytes.data(), bytes.size(), DDS_FLAGS_NONE, header);
			if (FAILED(probe))
				probe = GetMetadataFromTGAMemory(bytes.data(), bytes.size(), TGA_FLAGS_NONE, header);
			if (FAILED(probe))
				probe = GetMetadataFromWICMemory(bytes.data(), bytes.size(), WIC_FLAGS_IGNORE_SRGB, header);
			Check(probe);
			if (a_sourceFormat && header.format == DXGI_FORMAT_BC5_SNORM)
				throw std::runtime_error("Use BC5 UNORM or an RGB detail normal source");
			// Bound decoded storage before any decoder or format conversion allocates pixels.
			if (header.dimension != TEX_DIMENSION_TEXTURE2D || header.arraySize != 1 || header.IsCubemap() ||
				!header.width || !header.height || header.width > 2048 || header.height > 2048 || header.mipLevels > 12 || BitsPerPixel(header.format) > 32)
				throw std::runtime_error("Authoring tools accept one 2D image up to 2048 by 2048");
			ScratchImage image;
			HRESULT result = LoadFromDDSMemory(bytes.data(), bytes.size(), DDS_FLAGS_NONE, nullptr, image);
			if (FAILED(result))
				result = LoadFromTGAMemory(bytes.data(), bytes.size(), TGA_FLAGS_NONE, nullptr, image);
			if (FAILED(result))
				result = LoadFromWICMemory(bytes.data(), bytes.size(), WIC_FLAGS_IGNORE_SRGB, nullptr, image);
			Check(result);
			const auto& metadata = image.GetMetadata();
			if (metadata.dimension != TEX_DIMENSION_TEXTURE2D || metadata.arraySize != 1 || metadata.IsCubemap() ||
				metadata.width > 2048 || metadata.height > 2048)
				throw std::runtime_error("Use a single 2D image, no larger than 2048 by 2048.");
			if (a_sourceFormat)
				*a_sourceFormat = metadata.format;
			image.OverrideFormat(MakeLinear(metadata.format));
			ScratchImage pixels;
			if (IsCompressed(image.GetMetadata().format))
				Check(Decompress(*image.GetImage(0, 0, 0), DXGI_FORMAT_R8G8B8A8_UNORM, pixels));
			else if (image.GetMetadata().format == DXGI_FORMAT_R8G8B8A8_UNORM)
				Check(pixels.InitializeFromImage(*image.GetImage(0, 0, 0)));
			else
				Check(Convert(*image.GetImage(0, 0, 0), DXGI_FORMAT_R8G8B8A8_UNORM, TEX_FILTER_DEFAULT, 0.5f, pixels));
			return pixels;
		}
		Bytes Encode(DirectX::ScratchImage& a_pixels, bool a_compress)
		{
			using namespace DirectX;
			ScratchImage mips;
			Check(GenerateMipMaps(*a_pixels.GetImage(0, 0, 0), TEX_FILTER_FANT | TEX_FILTER_SEPARATE_ALPHA, 0, mips));
			if (a_compress) {
				ScratchImage encoded;
				Check(Compress(mips.GetImages(), mips.GetImageCount(), mips.GetMetadata(), DXGI_FORMAT_BC7_UNORM,
					TEX_COMPRESS_PARALLEL, 1.0f, encoded));
				mips = std::move(encoded);
			}
			Blob blob;
			Check(SaveToDDSMemory(mips.GetImages(), mips.GetImageCount(), mips.GetMetadata(), DDS_FLAGS_FORCE_DX10_EXT, blob));
			const auto* data = static_cast<const uint8_t*>(blob.GetBufferPointer());
			return { data, data + blob.GetBufferSize() };
		}
	}

	Bytes PackControls(const TextureTools& a_options)
	{
		for (const auto value : a_options.defaults)
			if (!Util::IsFinite(value) || value < 0 || value > 1)
				throw std::runtime_error("Channel defaults must be within [0, 1]");
		std::array<DirectX::ScratchImage, 4> inputs;
		size_t width = 0, height = 0;
		for (size_t i = 0; i < inputs.size(); ++i) {
			if (a_options.channels[i].empty())
				continue;
			inputs[i] = ReadImage(a_options.channels[i]);
			const auto& metadata = inputs[i].GetMetadata();
			if (width && (width != metadata.width || height != metadata.height))
				throw std::runtime_error("All control maps must have the same dimensions. No automatic UV rescaling is performed.");
			width = metadata.width;
			height = metadata.height;
		}
		DirectX::ScratchImage pixels;
		Check(pixels.Initialize2D(DXGI_FORMAT_R8G8B8A8_UNORM, width ? width : 4, height ? height : 4, 1, 1));
		auto* image = pixels.GetImage(0, 0, 0);
		for (size_t y = 0; y < image->height; ++y)
			for (size_t x = 0; x < image->width; ++x)
				for (size_t channel = 0; channel < inputs.size(); ++channel) {
					const auto* input = inputs[channel].GetImage(0, 0, 0);
					image->pixels[y * image->rowPitch + x * 4 + channel] = input ? input->pixels[y * input->rowPitch + x * 4] :
					                                                               static_cast<uint8_t>(std::clamp(a_options.defaults[channel], 0.0f, 1.0f) * 255 + 0.5f);
				}
		return Encode(pixels, a_options.compress);
	}

	Bytes PackDetail(const TextureTools& a_options)
	{
		DXGI_FORMAT sourceFormat{};
		auto pixels = ReadImage(a_options.normal, &sourceFormat);
		const bool reconstruct = sourceFormat == DXGI_FORMAT_BC5_UNORM;
		DirectX::ScratchImage mask;
		if (!a_options.mask.empty())
			mask = ReadImage(a_options.mask);
		auto* image = pixels.GetImage(0, 0, 0);
		const auto* region = mask.GetImage(0, 0, 0);
		if (region && (region->width != image->width || region->height != image->height))
			throw std::runtime_error("The detail normal and UV-region mask must have the same image dimensions.");
		for (size_t y = 0; y < image->height; ++y)
			for (size_t x = 0; x < image->width; ++x) {
				if (reconstruct) {
					auto* pixel = image->pixels + y * image->rowPitch + x * 4;
					const float nx = pixel[0] / 127.5f - 1.f, ny = pixel[1] / 127.5f - 1.f;
					pixel[2] = static_cast<uint8_t>((std::sqrt(std::max(0.f, 1.f - nx * nx - ny * ny)) * 0.5f + 0.5f) * 255.f + 0.5f);
				}
				image->pixels[y * image->rowPitch + x * 4 + 3] = region ? region->pixels[y * region->rowPitch + x * 4] : 255;
			}
		return Encode(pixels, a_options.compress);
	}

	SkinTextures::Resource ChannelPreview(const std::string& a_path, int a_channel)
	{
		auto pixels = ReadImage(a_path);
		DirectX::ScratchImage thumbnail;
		Check(DirectX::Resize(*pixels.GetImage(0, 0, 0), 256, 256, DirectX::TEX_FILTER_FANT, thumbnail));
		auto* image = thumbnail.GetImage(0, 0, 0);
		for (size_t y = 0; y < image->height; ++y)
			for (size_t x = 0; x < image->width; ++x) {
				auto* pixel = image->pixels + y * image->rowPitch + x * 4;
				if (a_channel > 0 && a_channel <= 4)
					pixel[0] = pixel[1] = pixel[2] = pixel[a_channel - 1];
				pixel[3] = 255;
			}
		SkinTextures::Resource result;
		result.view = Util::CreateDDSTextureFromImage(globals::d3d::device, thumbnail, "Skin::ChannelPreview");
		return result;
	}

	void CheckTextures(const SkinMaterials::Material& a_material)
	{
		SkinMaterials::Validate(a_material);
		for (size_t i = 0; i < a_material.textures.size(); ++i) {
			if (a_material.textures[i].empty())
				continue;
			const auto path = SkinMaterials::NormalizeTexturePath(a_material.textures[i]);
			const auto format = SkinTextures::Validate(path);
			if (i != 1 && (format == DXGI_FORMAT_R8_UNORM || format == DXGI_FORMAT_BC4_UNORM))
				throw std::runtime_error("Grayscale maps are supported only for wetness");
			if (format == DXGI_FORMAT_BC5_SNORM || (i != 2 && format == DXGI_FORMAT_BC5_UNORM))
				throw std::runtime_error("BC5 UNORM is only supported for detail normals without a mask.");
		}
	}
}
