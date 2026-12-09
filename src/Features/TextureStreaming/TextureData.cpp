#include "TextureData.h"
#include "Utils/ResourceName.h"
#ifdef TRACY_SUPPORT
#	include "TracyDiagnostics.h"
#endif
#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <mutex>

namespace StreamingTextures
{
	namespace
	{
		bool SupportedFormat(DXGI_FORMAT format)
		{
			if (DirectX::IsDepthStencil(format))
				return false;
			switch (DirectX::MakeTypeless(format)) {
			case DXGI_FORMAT_BC1_TYPELESS:
			case DXGI_FORMAT_BC2_TYPELESS:
			case DXGI_FORMAT_BC3_TYPELESS:
			case DXGI_FORMAT_BC4_TYPELESS:
			case DXGI_FORMAT_BC5_TYPELESS:
			case DXGI_FORMAT_BC6H_TYPELESS:
			case DXGI_FORMAT_BC7_TYPELESS:
			case DXGI_FORMAT_R8_TYPELESS:
			case DXGI_FORMAT_A8_UNORM:
			case DXGI_FORMAT_R8G8_TYPELESS:
			case DXGI_FORMAT_R16_TYPELESS:
			case DXGI_FORMAT_R8G8B8A8_TYPELESS:
			case DXGI_FORMAT_B8G8R8A8_TYPELESS:
			case DXGI_FORMAT_B8G8R8X8_TYPELESS:
			case DXGI_FORMAT_R10G10B10A2_TYPELESS:
			case DXGI_FORMAT_R16G16B16A16_TYPELESS:
			case DXGI_FORMAT_B5G6R5_UNORM:
			case DXGI_FORMAT_B5G5R5A1_UNORM:
			case DXGI_FORMAT_B4G4R4A4_UNORM:
				return true;
			default:
				return false;
			}
		}
		bool PackedUncompressedDDS(std::span<const std::uint8_t> header, const DirectX::TexMetadata& metadata, bool dx10)
		{
			std::array<std::uint8_t, 148> canonical{};
			size_t written = 0;
			if (FAILED(DirectX::EncodeDDSHeader(metadata, dx10 ? DirectX::DDS_FLAGS_FORCE_DX10_EXT : DirectX::DDS_FLAGS_NONE,
					canonical.data(), canonical.size(), written)) ||
				written > header.size())
				return false;
			// Raw reads still require identical pixel layout; some DDS writers declare a top-mip size instead of row pitch.
			constexpr size_t pixelFormatOffset = 76, pixelFormatBytes = 32, flagsOffset = 8, pitchOffset = 20;
			if (std::memcmp(header.data() + pixelFormatOffset, canonical.data() + pixelFormatOffset, pixelFormatBytes) != 0)
				return false;
			std::uint32_t flags = 0, pitch = 0;
			std::memcpy(&flags, header.data() + flagsOffset, sizeof(flags));
			std::memcpy(&pitch, header.data() + pitchOffset, sizeof(pitch));
			size_t rowPitch = 0, slicePitch = 0;
			if (FAILED(DirectX::ComputePitch(metadata.format, metadata.width, metadata.height, rowPitch, slicePitch)))
				return false;
			constexpr std::uint32_t pitchFlag = 0x8, linearSizeFlag = 0x80000;
			const auto layoutFlags = flags & (pitchFlag | linearSizeFlag);
			// Keep accepting exact row pitches from writers that omit the pitch flag.
			return pitch == rowPitch || (layoutFlags == linearSizeFlag && pitch == slicePitch);
		}
		bool MatchesMetadata(const DirectX::TexMetadata& m, const D3D11_TEXTURE2D_DESC& full, bool sourceFile = false)
		{
			return m.dimension == DirectX::TEX_DIMENSION_TEXTURE2D && m.width == full.Width && m.height == full.Height &&
			       m.arraySize == 1 && m.depth == 1 && !m.IsCubemap() && m.mipLevels == full.MipLevels &&
			       (sourceFile ? CompatibleFormats(m.format, full.Format) : m.format == full.Format);
		}
		std::optional<DDSRange> ValidatedDDSLayout(std::span<const std::uint8_t> header, std::uint64_t fileBytes, const D3D11_TEXTURE2D_DESC& full)
		{
			DirectX::TexMetadata metadata{};
			DirectX::DDSMetaData format{};
			if (!SuitableResource(full) || header.size() < 128 || fileBytes > TextureStreamingPolicy::MaximumPayloadBytes ||
				FAILED(DirectX::GetMetadataFromDDSMemoryEx(header.data(), header.size(), DirectX::DDS_FLAGS_NO_LEGACY_EXPANSION, metadata, &format)) ||
				!MatchesMetadata(metadata, full, true))
				return std::nullopt;
			DDSRange layout{ format.IsDX10() ? 148ull : 128ull, LogicalBytes(full, 0) };
			if (!layout.bytes || fileBytes < layout.offset + layout.bytes ||
				(!DirectX::IsCompressed(full.Format) && (fileBytes != layout.offset + layout.bytes || !PackedUncompressedDDS(header, metadata, format.IsDX10()))))
				return std::nullopt;
			return layout;
		}
		std::mutex originMutex;
		constexpr GUID originKey{ 0x4279e6ab, 0xd2ee, 0x4642, { 0x85, 0x2a, 0x2d, 0xa5, 0xea, 0x4f, 0x65, 0x26 } };
	}
	bool ReadOrigin(ID3D11Resource* resource, Origin& origin)
	{
		UINT size = sizeof(origin);
		return resource && SUCCEEDED(resource->GetPrivateData(originKey, &size, &origin)) && size == sizeof(origin) && origin.serial;
	}
	HRESULT WriteOrigin(ID3D11Resource* resource, const Origin& origin)
	{
		if (!resource)
			return E_POINTER;
		if (!origin.serial)
			return E_INVALIDARG;
		std::scoped_lock lock(originMutex);
		auto merged = origin;
		Origin previous;
		if (ReadOrigin(resource, previous)) {
			merged.serial = previous.serial;
			merged.protectedConsumer |= previous.protectedConsumer;
			merged.requiredCategories |= previous.requiredCategories;
		}
		return resource->SetPrivateData(originKey, sizeof(merged), &merged);
	}
	bool CompatibleFormats(DXGI_FORMAT source, DXGI_FORMAT target)
	{
		return SupportedFormat(source) && SupportedFormat(target) && DirectX::MakeTypeless(source) == DirectX::MakeTypeless(target);
	}
	static TextureRejection ClassifyResource(const D3D11_TEXTURE2D_DESC& d)
	{
		if (!d.Width || !d.Height || std::max(d.Width, d.Height) > TextureStreamingPolicy::MaximumTextureEdge ||
			(DirectX::IsCompressed(d.Format) && (d.Width % 4 || d.Height % 4)))
			return TextureRejection::Dimensions;
		if (d.MipLevels < 2 || d.MipLevels > static_cast<UINT>(std::bit_width(std::max(d.Width, d.Height))))
			return TextureRejection::MipChain;
		if (d.ArraySize != 1)
			return TextureRejection::ArraySize;
		if (d.SampleDesc.Count != 1 || d.SampleDesc.Quality != 0)
			return TextureRejection::SampleCount;
		if (d.Usage != D3D11_USAGE_DEFAULT && d.Usage != D3D11_USAGE_IMMUTABLE)
			return TextureRejection::Usage;
		if (d.BindFlags != D3D11_BIND_SHADER_RESOURCE)
			return TextureRejection::BindFlags;
		if (d.CPUAccessFlags)
			return TextureRejection::CpuAccess;
		if (d.MiscFlags)
			return TextureRejection::MiscFlags;
		if (!SupportedFormat(d.Format))
			return TextureRejection::UnsupportedFormat;
		return TextureRejection::None;
	}
	bool SuitableResource(const D3D11_TEXTURE2D_DESC& d)
	{
		return ClassifyResource(d) == TextureRejection::None;
	}
	TextureRejection ClassifyTexture(const D3D11_TEXTURE2D_DESC& d, const D3D11_SHADER_RESOURCE_VIEW_DESC& v,
		std::uint32_t engineWidth, std::uint32_t engineHeight, std::uint32_t engineMips)
	{
		if (const auto reason = ClassifyResource(d); reason != TextureRejection::None)
			return reason;
		if (v.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D)
			return TextureRejection::ViewDimension;
		if (v.Texture2D.MostDetailedMip != 0)
			return TextureRejection::ViewFirstMip;
		if (v.Texture2D.MipLevels != d.MipLevels && v.Texture2D.MipLevels != UINT_MAX)
			return TextureRejection::ViewMipCount;
		if (DirectX::IsTypeless(v.Format) || !CompatibleFormats(v.Format, d.Format) ||
			(!DirectX::IsTypeless(d.Format) && v.Format != d.Format))
			return TextureRejection::ViewFormat;
		if ((engineWidth && engineWidth != d.Width) || (engineHeight && engineHeight != d.Height))
			return TextureRejection::EngineDimensions;
		if (engineMips && engineMips != d.MipLevels)
			return TextureRejection::EngineMipCount;
		return TextureRejection::None;
	}
	bool Suitable(const D3D11_TEXTURE2D_DESC& d, const D3D11_SHADER_RESOURCE_VIEW_DESC& v)
	{
		return ClassifyTexture(d, v) == TextureRejection::None;
	}
	std::uint64_t LogicalBytes(const D3D11_TEXTURE2D_DESC& full, std::uint32_t drop)
	{
		if (!full.Width || !full.Height || std::max(full.Width, full.Height) > TextureStreamingPolicy::MaximumTextureEdge || !SupportedFormat(full.Format) || full.MipLevels > static_cast<UINT>(std::bit_width(std::max(full.Width, full.Height))) || drop >= full.MipLevels)
			return 0;
		std::uint64_t bytes = 0;
		for (auto mip = drop; mip < full.MipLevels; ++mip) {
			size_t rowPitch = 0, slicePitch = 0;
			if (FAILED(DirectX::ComputePitch(full.Format, std::max(1u, full.Width >> mip), std::max(1u, full.Height >> mip), rowPitch, slicePitch)) ||
				slicePitch > TextureStreamingPolicy::MaximumPayloadBytes - bytes)
				return 0;
			bytes += slicePitch;
		}
		return bytes;
	}
	bool MatchesDDS(const DirectX::ScratchImage& source, const D3D11_TEXTURE2D_DESC& full, std::uint32_t firstMip)
	{
		if (firstMip >= full.MipLevels || firstMip > TextureStreamingPolicy::MaximumDrop)
			return false;
		auto tail = full;
		tail.Width = std::max(1u, full.Width >> firstMip);
		tail.Height = std::max(1u, full.Height >> firstMip);
		tail.MipLevels -= firstMip;
		return MatchesMetadata(source.GetMetadata(), tail) && source.GetPixelsSize() == LogicalBytes(full, firstMip);
	}
	bool MatchesDDSHeader(std::span<const std::uint8_t> header, std::uint64_t fileBytes, const D3D11_TEXTURE2D_DESC& full)
	{
		return ValidatedDDSLayout(header, fileBytes, full).has_value();
	}
	std::optional<DDSRange> DDSRangeForMips(std::span<const std::uint8_t> header, std::uint64_t fileBytes,
		const D3D11_TEXTURE2D_DESC& full, std::uint32_t firstMip, std::uint32_t endMip)
	{
		if (firstMip >= endMip || endMip > full.MipLevels)
			return std::nullopt;
		const auto layout = ValidatedDDSLayout(header, fileBytes, full);
		if (!layout)
			return std::nullopt;
		const auto firstBytes = firstMip ? LogicalBytes(full, firstMip) : layout->bytes;
		DDSRange range{ layout->offset + layout->bytes - firstBytes,
			firstBytes - LogicalBytes(full, endMip) };
		if (!range.bytes || range.offset > fileBytes || range.bytes > fileBytes - range.offset)
			return std::nullopt;
		return range;
	}
	HRESULT Upload::Begin(ID3D11Device* device, const D3D11_TEXTURE2D_DESC& full, D3D11_SHADER_RESOURCE_VIEW_DESC viewDesc, std::uint32_t skip)
	{
		if (!device || !Suitable(full, viewDesc) || skip >= full.MipLevels || skip > TextureStreamingPolicy::MaximumDrop ||
			SafeMipDrop(full, skip) != skip || !LogicalBytes(full, 0))
			return E_INVALIDARG;
		desc = full;
		drop = skip;
		desc.Width = std::max(1u, full.Width >> drop);
		desc.Height = std::max(1u, full.Height >> drop);
		desc.MipLevels -= drop;
		desc.Usage = D3D11_USAGE_DEFAULT;
		HRESULT hr;
		{
#ifdef TRACY_SUPPORT
			ZoneScopedN("TextureStreaming::CreateTexture2D");
#endif
			hr = device->CreateTexture2D(&desc, nullptr, &texture);
		}
		if (FAILED(hr))
			return hr;
		Util::SetResourceName(texture.Get(), "TextureStreaming::Replacement");
		viewDesc.Texture2D.MipLevels = desc.MipLevels;
		{
#ifdef TRACY_SUPPORT
			ZoneScopedN("TextureStreaming::CreateShaderResourceView");
#endif
			hr = device->CreateShaderResourceView(texture.Get(), &viewDesc, &view);
		}
		if (FAILED(hr))
			return hr;
		Util::SetResourceName(view.Get(), "TextureStreaming::Replacement.SRV");
		const D3D11_QUERY_DESC query{ D3D11_QUERY_EVENT, 0 };
		{
#ifdef TRACY_SUPPORT
			ZoneScopedN("TextureStreaming::CreateUploadQuery");
#endif
			hr = device->CreateQuery(&query, &fence);
		}
		if (SUCCEEDED(hr))
			Util::SetResourceName(fence.Get(), "TextureStreaming::UploadFence");
		return hr;
	}
	HRESULT Upload::BeginCopy(ID3D11Device* device, const D3D11_TEXTURE2D_DESC& full, D3D11_SHADER_RESOURCE_VIEW_DESC viewDesc,
		std::uint32_t skip, ID3D11Resource* source, std::uint32_t sourceDrop)
	{
		if (!device || !source || sourceDrop >= skip || sourceDrop >= full.MipLevels || skip > TextureStreamingPolicy::MaximumDrop)
			return E_INVALIDARG;
		Microsoft::WRL::ComPtr<ID3D11Texture2D> resident;
		auto hr = source->QueryInterface(IID_PPV_ARGS(&resident));
		if (FAILED(hr))
			return hr;
		Microsoft::WRL::ComPtr<ID3D11Device> sourceDevice;
		resident->GetDevice(&sourceDevice);
		D3D11_TEXTURE2D_DESC sourceDesc{};
		resident->GetDesc(&sourceDesc);
		if (sourceDevice.Get() != device || sourceDesc.ArraySize != full.ArraySize ||
			sourceDesc.SampleDesc.Count != full.SampleDesc.Count || sourceDesc.SampleDesc.Quality != full.SampleDesc.Quality ||
			sourceDesc.BindFlags != full.BindFlags || sourceDesc.CPUAccessFlags != full.CPUAccessFlags || sourceDesc.MiscFlags != full.MiscFlags ||
			(sourceDesc.Usage != D3D11_USAGE_DEFAULT && sourceDesc.Usage != D3D11_USAGE_IMMUTABLE) || sourceDesc.Width != std::max(1u, full.Width >> sourceDrop) ||
			sourceDesc.Height != std::max(1u, full.Height >> sourceDrop) || sourceDesc.MipLevels != full.MipLevels - sourceDrop || sourceDesc.Format != full.Format)
			return E_INVALIDARG;
		hr = Begin(device, full, viewDesc, skip);
		if (SUCCEEDED(hr)) {
			copySource = std::move(resident);
			copySourceDrop = sourceDrop;
		}
		return hr;
	}
	bool SupportsConcurrentCreation(ID3D11Device* device)
	{
		if (!device || (device->GetCreationFlags() & D3D11_CREATE_DEVICE_SINGLETHREADED))
			return false;
		D3D11_FEATURE_DATA_THREADING threading{};
		return SUCCEEDED(device->CheckFeatureSupport(D3D11_FEATURE_THREADING, &threading, sizeof(threading))) && threading.DriverConcurrentCreates;
	}
	HRESULT CreateReplacement(ID3D11Device* device, const D3D11_TEXTURE2D_DESC& full, D3D11_SHADER_RESOURCE_VIEW_DESC view,
		std::uint32_t drop, ID3D11Resource* source, std::uint32_t sourceDrop, Upload& upload,
		Microsoft::WRL::ComPtr<ID3D11Query>& retirement)
	{
		auto hr = source ? upload.BeginCopy(device, full, view, drop, source, sourceDrop) : upload.Begin(device, full, view, drop);
		if (FAILED(hr))
			return hr;
		const D3D11_QUERY_DESC query{ D3D11_QUERY_EVENT, 0 };
		{
#ifdef TRACY_SUPPORT
			ZoneScopedN("TextureStreaming::CreateRetirementQuery");
#endif
			hr = device->CreateQuery(&query, &retirement);
		}
		if (SUCCEEDED(hr))
			Util::SetResourceName(retirement.Get(), "TextureStreaming::RetirementFence");
		return hr;
	}
	HRESULT Upload::Advance(ID3D11DeviceContext* context, const DirectX::ScratchImage& source, std::uint64_t bytes, std::uint32_t sourceFirstMip)
	{
		if (copySource || sourceFirstMip > drop)
			return E_INVALIDARG;
		return Transfer(context, &source, bytes, sourceFirstMip);
	}
	HRESULT Upload::Poll(ID3D11DeviceContext* context) const
	{
		return context && submitted && fence ? context->GetData(fence.Get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH) : E_UNEXPECTED;
	}
	HRESULT Upload::AdvanceCopy(ID3D11DeviceContext* context, std::uint64_t bytes)
	{
		if (!copySource)
			return E_INVALIDARG;
		return Transfer(context, nullptr, bytes);
	}
	HRESULT Upload::Transfer(ID3D11DeviceContext* context, const DirectX::ScratchImage* source, std::uint64_t bytes, std::uint32_t sourceFirstMip)
	{
#ifdef TRACY_SUPPORT
		ZoneScopedN("TextureStreaming::Transfer");
#endif
		if (!context || !texture || !fence || (!source && !copySource))
			return E_UNEXPECTED;
		if (submitted)
			return Poll(context);
		while (mip < desc.MipLevels) {
			const auto width = std::max(1u, desc.Width >> mip), height = std::max(1u, desc.Height >> mip);
			size_t rowPitch = 0, slicePitch = 0;
			const auto hr = DirectX::ComputePitch(desc.Format, width, height, rowPitch, slicePitch);
			if (FAILED(hr) || !rowPitch || rowPitch > UINT_MAX)
				return E_INVALIDARG;
			const std::uint32_t rowHeight = DirectX::IsCompressed(desc.Format) ? 4 : 1;
			const auto totalRows = std::max<std::uint32_t>(1, (height + rowHeight - 1) / rowHeight);
			const auto count = std::min<std::uint64_t>(totalRows - row, bytes / rowPitch);
			if (!count)
				return S_FALSE;
			const auto physicalWidth = rowHeight == 4 ? (width + 3) & ~3u : width;
			D3D11_BOX box{ 0, row * rowHeight, 0, physicalWidth, static_cast<UINT>((row + count) * rowHeight), 1 };
			// Copies can use whole subresources; CPU updates need explicit physical block extents.
			const auto* region = row == 0 && count == totalRows ? nullptr : &box;
			if (copySource) {
				context->CopySubresourceRegion(texture.Get(), mip, 0, row * rowHeight, 0, copySource.Get(), mip + drop - copySourceDrop, region);
			} else {
				const auto* image = source->GetImage(mip + drop - sourceFirstMip, 0, 0);
				if (!image || image->width != width || image->height != height || image->rowPitch != rowPitch || image->slicePitch != slicePitch)
					return E_INVALIDARG;
				context->UpdateSubresource(texture.Get(), mip, &box, image->pixels + row * rowPitch, static_cast<UINT>(rowPitch), 0);
			}
#ifdef TRACY_SUPPORT
			TracyDiagnostics::Transfer(static_cast<bool>(copySource), count * rowPitch);
#endif
			row += static_cast<std::uint32_t>(count);
			transferredBytes += count * rowPitch;
			bytes -= count * rowPitch;
			if (row == totalRows) {
				row = 0;
				++mip;
			}
		}
		context->End(fence.Get());
		submitted = true;
		return S_FALSE;
	}
}
