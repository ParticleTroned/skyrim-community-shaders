#include "Features/TextureStreaming/Categories.h"
#include "Features/TextureStreaming/TextureData.h"
#include "Utils/GpuMemoryBudget.h"
#include "asset_load_diagnostics_fixture.h"
#include "commonlib_d3d_bridge_fake.h"
#include "d3d11_shader_test.h"
#include <bit>
#include <chrono>
#include <cstring>
#include <d3d11sdklayers.h>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>

using D3D11ShaderTest::Check;
using Microsoft::WRL::ComPtr;
void Require(bool condition, const char* message)
{
	if (!condition)
		throw std::runtime_error(message);
}

void CheckMipChain(ID3D11Device* device, ID3D11DeviceContext* context, DXGI_FORMAT format, UINT drop, UINT width = 1024, UINT height = 1024, UINT mipLevels = 11, bool gpuCopy = false, UINT sourceDrop = 0, UINT payloadFirstMip = 0, DXGI_FORMAT viewFormat = DXGI_FORMAT_UNKNOWN)
{
	if (viewFormat == DXGI_FORMAT_UNKNOWN)
		viewFormat = format;
	DirectX::ScratchImage source;
	Check(source.Initialize2D(format, width, height, 1, mipLevels));
	for (size_t mip = 0; mip < source.GetImageCount(); ++mip) {
		const auto& image = source.GetImages()[mip];
		for (size_t byte = 0; byte < image.slicePitch; ++byte)
			image.pixels[byte] = static_cast<std::uint8_t>(mip * 17 + byte * 3);
	}
	D3D11_TEXTURE2D_DESC full{ width, height, mipLevels, 1, format, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
	D3D11_SHADER_RESOURCE_VIEW_DESC view{};
	view.Format = viewFormat;
	view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
	view.Texture2D.MipLevels = full.MipLevels;
	Require(StreamingTextures::MatchesDDS(source, full), "DDS metadata rejected an exact original chain");
	DirectX::ScratchImage tail;
	const DirectX::ScratchImage* payload = &source;
	if (payloadFirstMip) {
		Check(tail.Initialize2D(format, std::max(1u, width >> payloadFirstMip), std::max(1u, height >> payloadFirstMip), 1, mipLevels - payloadFirstMip));
		for (UINT mip = payloadFirstMip; mip < mipLevels; ++mip) {
			const auto* from = source.GetImage(mip, 0, 0);
			const auto* to = tail.GetImage(mip - payloadFirstMip, 0, 0);
			std::memcpy(to->pixels, from->pixels, from->slicePitch);
		}
		payload = &tail;
	}

	StreamingTextures::Upload upload;
	Require(upload.Poll(context) == E_UNEXPECTED, "An unsubmitted upload reported completion");
	ComPtr<ID3D11Texture2D> resident;
	ComPtr<ID3D11ShaderResourceView> residentView;
	if (gpuCopy) {
		auto residentDesc = full;
		residentDesc.Width = std::max(1u, width >> sourceDrop);
		residentDesc.Height = std::max(1u, height >> sourceDrop);
		residentDesc.MipLevels -= sourceDrop;
		residentDesc.Usage = D3D11_USAGE_IMMUTABLE;
		std::vector<D3D11_SUBRESOURCE_DATA> initial;
		for (UINT i = sourceDrop; i < mipLevels; ++i) {
			const auto& image = *source.GetImage(i, 0, 0);
			initial.push_back({ image.pixels, static_cast<UINT>(image.rowPitch), static_cast<UINT>(image.slicePitch) });
		}
		Check(device->CreateTexture2D(&residentDesc, initial.data(), &resident));
		Util::SetResourceName(resident.Get(), "TextureStreamingTest::Resident");
		auto residentSrv = view;
		residentSrv.Texture2D.MipLevels = residentDesc.MipLevels;
		Check(device->CreateShaderResourceView(resident.Get(), &residentSrv, &residentView));
		Util::SetResourceName(residentView.Get(), "TextureStreamingTest::Resident.SRV");
		auto* bound = residentView.Get();
		context->PSSetShaderResources(7, 1, &bound);
		Check(upload.BeginCopy(device, full, view, drop, resident.Get(), sourceDrop));
		Require(upload.AdvanceCopy(context, 1) == S_FALSE && upload.mip == 0 && upload.row == 0 && !upload.submitted,
			"GPU copy exceeded a budget smaller than one source row");
	} else {
		Check(upload.Begin(device, full, view, drop));
	}
	const StreamingTextures::Origin origin{ 42, true, StreamingTextures::LandscapeStatics };
	Check(StreamingTextures::WriteOrigin(upload.texture.Get(), origin));
	StreamingTextures::Origin observed;
	Require(StreamingTextures::ReadOrigin(upload.texture.Get(), observed) && observed.serial == 42 && observed.protectedConsumer, "Resource-owned provenance was lost");
	Check(StreamingTextures::WriteOrigin(upload.texture.Get(), { 99, false, StreamingTextures::AlphaTestedStatics }));
	Require(StreamingTextures::ReadOrigin(upload.texture.Get(), observed) && observed.serial == 42 && observed.protectedConsumer, "A cached DDS load reset resource identity or special-consumer protection");
	Require(observed.requiredCategories == (StreamingTextures::LandscapeStatics | StreamingTextures::AlphaTestedStatics), "A shared DDS load erased another consumer category");
	Check(StreamingTextures::WriteOrigin(upload.texture.Get(), { 42, false, 0 }));
	Require(StreamingTextures::ReadOrigin(upload.texture.Get(), observed) && observed.requiredCategories == (StreamingTextures::LandscapeStatics | StreamingTextures::AlphaTestedStatics), "A reload cleared category requirements");
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
	unsigned steps = 0;
	HRESULT status = S_FALSE;
	while (status == S_FALSE && std::chrono::steady_clock::now() < deadline) {
		const auto transferred = upload.transferredBytes;
		status = gpuCopy ? upload.AdvanceCopy(context, 16 * 1024) : upload.Advance(context, *payload, 16 * 1024, payloadFirstMip);
		Require(upload.transferredBytes - transferred <= 16 * 1024, "Transfer exceeded its shared byte allowance");
		++steps;
		context->Flush();
		if (upload.submitted)
			std::this_thread::yield();
	}
	Check(status);
	Require(status == S_OK && steps > 1, "Bounded transfer did not complete asynchronously");
	const auto completedBytes = upload.transferredBytes;
	Require(upload.Poll(context) == S_OK && upload.Poll(nullptr) == E_UNEXPECTED && upload.transferredBytes == completedBytes,
		"Completion-only polling transferred data or accepted a missing context");
	if (gpuCopy) {
		ComPtr<ID3D11ShaderResourceView> bound;
		context->PSGetShaderResources(7, 1, &bound);
		Require(bound.Get() == residentView.Get(), "GPU copy changed a live shader binding");
		StreamingTextures::Upload invalid;
		Require(invalid.BeginCopy(device, full, view, drop, resident.Get(), drop) == E_INVALIDARG && !invalid.texture,
			"GPU copy attempted to refill discarded source mips");
		auto wrong = full;
		wrong.Format = format == DXGI_FORMAT_BC1_UNORM ? DXGI_FORMAT_BC3_UNORM : DXGI_FORMAT_BC1_UNORM;
		Require(invalid.BeginCopy(device, wrong, view, drop, resident.Get(), sourceDrop) == E_INVALIDARG && !invalid.texture,
			"GPU copy accepted incompatible resident pixels");
	}
	D3D11_SHADER_RESOURCE_VIEW_DESC actual{};
	upload.view->GetDesc(&actual);
	D3D11_TEXTURE2D_DESC actualResource{};
	upload.texture->GetDesc(&actualResource);
	Require(actualResource.Format == format && actualResource.Width == std::max(1u, width >> drop) && actualResource.Height == std::max(1u, height >> drop), "Replacement changed resource format or dimensions");
	Require(actual.Format == viewFormat && actual.Texture2D.MipLevels == mipLevels - drop && actual.Texture2D.MostDetailedMip == 0, "Typed SRV contract changed");
	auto stagingDesc = upload.desc;
	stagingDesc.Usage = D3D11_USAGE_STAGING;
	stagingDesc.BindFlags = 0;
	stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	ComPtr<ID3D11Texture2D> staging;
	Check(device->CreateTexture2D(&stagingDesc, nullptr, &staging));
	Util::SetResourceName(staging.Get(), "TextureStreamingTest::Readback");
	context->CopyResource(staging.Get(), upload.texture.Get());
	for (UINT mip = 0; mip < stagingDesc.MipLevels; ++mip) {
		D3D11_MAPPED_SUBRESOURCE mapped{};
		Check(context->Map(staging.Get(), mip, D3D11_MAP_READ, 0, &mapped));
		const auto& expected = *source.GetImage(mip + drop, 0, 0);
		bool equal = true;
		for (size_t row = 0; row < (DirectX::IsCompressed(format) ? std::max<size_t>(1, (expected.height + 3) / 4) : expected.height); ++row)
			for (size_t byte = 0; byte < expected.rowPitch; ++byte) {
				const auto actualByte = static_cast<const std::uint8_t*>(mapped.pData)[row * mapped.RowPitch + byte];
				if (actualByte != expected.pixels[row * expected.rowPitch + byte]) {
					if (equal)
						std::cerr << "Mismatch at row " << row << " byte " << byte << " width " << expected.width << " height " << expected.height << " actual " << unsigned(actualByte) << " expected " << unsigned(expected.pixels[row * expected.rowPitch + byte]) << '\n';
					equal = false;
				}
			}
		context->Unmap(staging.Get(), mip);
		if (!equal)
			throw std::runtime_error("DDS bytes changed: format=" + std::to_string(format) + " drop=" + std::to_string(drop) + " mip=" + std::to_string(mip));
	}
	StreamingTextures::Upload tooSmall;
	Require(tooSmall.Begin(device, full, view, TextureStreamingPolicy::MaximumDrop + 1) == E_INVALIDARG && !tooSmall.texture, "Allocation bypassed the maximum mip-drop limit");
	full.BindFlags |= D3D11_BIND_RENDER_TARGET;
	Require(!StreamingTextures::Suitable(full, view), "Render-target material entered static streaming");
}

#include "texture_streaming_inventory_checks.h"
#include "texture_streaming_publication_checks.h"
#include "texture_streaming_reader_checks.h"

void CheckTextureContracts()
{
	using namespace StreamingTextures;
	D3D11_TEXTURE2D_DESC texture{ 4096, 4096, 13, 1, DXGI_FORMAT_BC7_UNORM_SRGB, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
	D3D11_SHADER_RESOURCE_VIEW_DESC view{};
	view.Format = texture.Format;
	view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
	view.Texture2D.MipLevels = UINT_MAX;
	Require(Suitable(texture, view) && ClassifyTexture(texture, view) == TextureRejection::None, "An all-mips typed DDS view was rejected");
	for (unsigned fields = 0; fields < 8; ++fields)
		Require(ClassifyTexture(texture, view, fields & 1 ? 4096 : 0, fields & 2 ? 4096 : 0, fields & 4 ? 13 : 0) == TextureRejection::None,
			"Valid DDS metadata was rejected when engine fields were unset");
	Require(ClassifyTexture(texture, view, 2048, 0, 0) == TextureRejection::EngineDimensions &&
				ClassifyTexture(texture, view, 0, 2048, 0) == TextureRejection::EngineDimensions,
		"Populated inconsistent dimensions escaped validation");
	Require(ClassifyTexture(texture, view, 0, 0, 12) == TextureRejection::EngineMipCount,
		"Populated inconsistent mip metadata escaped validation");
	texture.MipLevels = 12;
	Require(Suitable(texture, view), "A valid shorter DDS mip chain was rejected");
	texture.MipLevels = 14;
	Require(ClassifyTexture(texture, view) == TextureRejection::MipChain, "An impossible mip count escaped validation");
	texture.MipLevels = 1;
	Require(ClassifyTexture(texture, view) == TextureRejection::MipChain, "A texture without reducible mips entered streaming");
	texture.MipLevels = 13;
	texture.Height = 2048;
	Require(Suitable(texture, view), "A rectangular DDS texture was rejected");
	Require(TextureStreamingPolicy::DesiredDrop(4096, 13, 128, 6) == 4, "The distance minimum did not use the longest edge");
	texture.Height = 4096;
	view.Texture2D.MostDetailedMip = 1;
	Require(ClassifyTexture(texture, view) == TextureRejection::ViewFirstMip, "A partial SRV entered whole-chain replacement");
	view.Texture2D.MostDetailedMip = 0;
	view.Format = DXGI_FORMAT_BC7_UNORM;
	Require(ClassifyTexture(texture, view) == TextureRejection::ViewFormat, "A fully typed resource accepted a different typed view");
	view.Format = texture.Format;
	texture.Format = DXGI_FORMAT_BC7_TYPELESS;
	Require(ClassifyTexture(texture, view) == TextureRejection::None, "A typeless resource with a compatible typed view was rejected");
	texture.Format = view.Format;
	for (const auto format : { DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_D16_UNORM, DXGI_FORMAT_NV12, DXGI_FORMAT_UNKNOWN }) {
		texture.Format = view.Format = format;
		Require(ClassifyTexture(texture, view) == TextureRejection::UnsupportedFormat, "Unsupported pixel semantics entered streaming");
	}
	texture.Format = view.Format = DXGI_FORMAT_BC7_UNORM_SRGB;
	texture.MiscFlags = D3D11_RESOURCE_MISC_RESOURCE_CLAMP;
	Require(ClassifyTexture(texture, view) == TextureRejection::MiscFlags, "Resource clamp semantics were silently discarded");
#ifdef DEVBENCH_BRIDGE_ENABLED
	TextureInspection inspection;
	inspection.reason = TextureRejection::MiscFlags;
	inspection.descriptorAvailable = true;
	inspection.texture = texture;
	TextureDiagnostics diagnostics;
	diagnostics.Observe(inspection, std::string(512, 't'));
	diagnostics.Observe(inspection, "later texture");
	const auto reason = static_cast<std::size_t>(inspection.reason);
	Require(diagnostics.reasons[reason] == 2 && diagnostics.texturePaths[reason] == std::string(256, 't') &&
				diagnostics.samples[reason].texture.MiscFlags == D3D11_RESOURCE_MISC_RESOURCE_CLAMP,
		"Texture diagnostics lost their cumulative count, bounded first sample or raw contract");
#endif
}

void CheckUncompressedHeaders()
{
	using namespace StreamingTextures;
	for (const auto format : { DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM,
			 DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_B5G6R5_UNORM }) {
		DirectX::ScratchImage pixels;
		Check(pixels.Initialize2D(format, 1024, 512, 1, 11));
		D3D11_TEXTURE2D_DESC full{ 1024, 512, 11, 1, format, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
		for (const auto flags : { DirectX::DDS_FLAGS_NONE, DirectX::DDS_FLAGS_FORCE_DX10_EXT }) {
			DirectX::Blob blob;
			Check(DirectX::SaveToDDSMemory(pixels.GetImages(), pixels.GetImageCount(), pixels.GetMetadata(), flags, blob));
			std::array<std::uint8_t, 148> header{};
			std::memcpy(header.data(), blob.GetBufferPointer(), header.size());
			Require(MatchesDDSHeader(header, blob.GetBufferSize(), full), "Canonical uncompressed DDS was rejected");
			header[8] &= ~0x8u;
			Require(MatchesDDSHeader(header, blob.GetBufferSize(), full), "An exact legacy row pitch regressed when its pitch flag was absent");
			Require(!MatchesDDSHeader(header, blob.GetBufferSize() - 1, full) && !MatchesDDSHeader(header, blob.GetBufferSize() + 4, full),
				"Truncated or padded uncompressed mip layout was accepted");
			header[20] ^= 4;
			Require(!MatchesDDSHeader(header, blob.GetBufferSize(), full), "An inconsistent uncompressed row pitch was accepted");
			std::uint32_t layoutFlags = 0;
			std::memcpy(&layoutFlags, header.data() + 8, sizeof(layoutFlags));
			layoutFlags = (layoutFlags & ~0x8u) | 0x80000u;
			const auto slicePitch = static_cast<std::uint32_t>(pixels.GetImage(0, 0, 0)->slicePitch);
			std::memcpy(header.data() + 8, &layoutFlags, sizeof(layoutFlags));
			std::memcpy(header.data() + 20, &slicePitch, sizeof(slicePitch));
			Require(MatchesDDSHeader(header, blob.GetBufferSize(), full), "Packed uncompressed DDS with top-mip linear size was rejected");
			Require(!MatchesDDSHeader(header, blob.GetBufferSize() - 1, full) && !MatchesDDSHeader(header, blob.GetBufferSize() + 4, full),
				"Linear-size DDS bypassed exact payload validation");
			header[20] ^= 4;
			Require(!MatchesDDSHeader(header, blob.GetBufferSize(), full), "An inconsistent uncompressed linear size was accepted");
			header[20] ^= 4;
			layoutFlags |= 0x8u;
			std::memcpy(header.data() + 8, &layoutFlags, sizeof(layoutFlags));
			Require(!MatchesDDSHeader(header, blob.GetBufferSize(), full), "Conflicting DDS pitch and linear-size flags were accepted");
			layoutFlags &= ~(0x8u | 0x80000u);
			std::memcpy(header.data() + 8, &layoutFlags, sizeof(layoutFlags));
			Require(!MatchesDDSHeader(header, blob.GetBufferSize(), full), "An uncompressed DDS without a declared layout was accepted");
		}
	}
	DirectX::ScratchImage expanded;
	Check(expanded.Initialize2D(DXGI_FORMAT_B8G8R8X8_UNORM, 1024, 512, 1, 11));
	DirectX::Blob blob;
	Check(DirectX::SaveToDDSMemory(expanded.GetImages(), expanded.GetImageCount(), expanded.GetMetadata(), DirectX::DDS_FLAGS_FORCE_24BPP_RGB, blob));
	D3D11_TEXTURE2D_DESC full{ 1024, 512, 11, 1, DXGI_FORMAT_B8G8R8X8_UNORM, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
	Require(!MatchesDDSHeader({ static_cast<const std::uint8_t*>(blob.GetBufferPointer()), 148 }, blob.GetBufferSize(), full),
		"Legacy expansion entered raw mip restoration");
}

void CheckFormatAndDimensionCoverage()
{
	using namespace StreamingTextures;
	const auto formats = { DXGI_FORMAT_BC1_UNORM, DXGI_FORMAT_BC2_UNORM, DXGI_FORMAT_BC3_UNORM_SRGB,
		DXGI_FORMAT_BC4_SNORM, DXGI_FORMAT_BC5_SNORM, DXGI_FORMAT_BC6H_SF16, DXGI_FORMAT_BC7_UNORM_SRGB,
		DXGI_FORMAT_R8_UINT, DXGI_FORMAT_R8_SINT, DXGI_FORMAT_R8_SNORM, DXGI_FORMAT_R8G8_UINT, DXGI_FORMAT_R8G8_SINT,
		DXGI_FORMAT_R8G8_SNORM, DXGI_FORMAT_R16_UINT, DXGI_FORMAT_R16_SINT, DXGI_FORMAT_R16_SNORM,
		DXGI_FORMAT_R8G8B8A8_UINT, DXGI_FORMAT_R8G8B8A8_SINT, DXGI_FORMAT_R8G8B8A8_SNORM,
		DXGI_FORMAT_R16G16B16A16_UINT, DXGI_FORMAT_R16G16B16A16_SINT, DXGI_FORMAT_R16G16B16A16_SNORM,
		DXGI_FORMAT_R10G10B10A2_UINT, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, DXGI_FORMAT_B8G8R8X8_UNORM_SRGB };
	for (const auto format : formats) {
		D3D11_TEXTURE2D_DESC full{ 16384, 16384, 15, 1, format, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
		D3D11_SHADER_RESOURCE_VIEW_DESC view{};
		view.Format = format;
		view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		view.Texture2D.MipLevels = UINT_MAX;
		DirectX::TexMetadata metadata{ 16384, 16384, 1, 1, 15, 0, 0, DirectX::MakeLinear(format), DirectX::TEX_DIMENSION_TEXTURE2D };
		std::array<std::uint8_t, 148> header{};
		size_t written = 0;
		Check(DirectX::EncodeDDSHeader(metadata, DirectX::DDS_FLAGS_FORCE_DX10_EXT, header.data(), header.size(), written));
		const auto fileBytes = written + LogicalBytes(full, 0);
		Require(fileBytes > written && MatchesDDSHeader(header, fileBytes, full) && Suitable(full, view), "A supported 16K format was rejected");
		full.Format = DirectX::MakeTypeless(format);
		Require(MatchesDDSHeader(header, fileBytes, full) && Suitable(full, view), "A typed DDS could not back its typeless resource");
		view.Format = full.Format;
		Require(!Suitable(full, view), "A typeless shader view was accepted");
		view.Format = format;
		full.Width = 16385;
		Require(!Suitable(full, view) && !LogicalBytes(full, 0), "Oversized dimensions crossed the resource bound");
	}
	Require(!CompatibleFormats(DXGI_FORMAT_BC2_UNORM, DXGI_FORMAT_BC3_UNORM) &&
				!CompatibleFormats(DXGI_FORMAT_BC5_UNORM, DXGI_FORMAT_BC7_UNORM) &&
				!CompatibleFormats(DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM),
		"Equal byte sizes were mistaken for compatible pixel encodings");
	D3D11_TEXTURE2D_DESC full{ 1008, 528, 10, 1, DXGI_FORMAT_BC7_UNORM, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
	Require(SuitableResource(full) && SafeMipDrop(full, 3) == 2 && CappedMipDrop(full, 128) == 2,
		"Non-power-of-two BC mip selection did not retain a valid top mip");
	full.Width = 1000;
	full.Height = 500;
	Require(SafeMipDrop(full, 6) == 0 && CappedMipDrop(full, 256) == 0, "Invalid BC top-mip dimensions were admitted");
	full.Width = 1001;
	Require(!SuitableResource(full), "An invalid BC source was admitted");
	full.Format = DXGI_FORMAT_R8_UNORM;
	full.Height = 1;
	Require(SuitableResource(full) && SafeMipDrop(full, 6) == 6, "A valid narrow uncompressed source was rejected");
}

int main()
{
	try {
		CheckTextureContracts();
		CheckUncompressedHeaders();
		CheckFormatAndDimensionCoverage();
		ComPtr<ID3D11Device> device;
		ComPtr<ID3D11DeviceContext> context;
		auto creation = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_DEBUG, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context);
		if (creation == DXGI_ERROR_SDK_COMPONENT_MISSING)
			creation = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context);
		Check(creation);
		for (auto format : { DXGI_FORMAT_BC1_UNORM, DXGI_FORMAT_BC3_UNORM_SRGB, DXGI_FORMAT_BC5_UNORM, DXGI_FORMAT_BC7_UNORM_SRGB })
			for (UINT drop : { 0u, 1u, 2u })
				CheckMipChain(device.Get(), context.Get(), format, drop);
		for (UINT drop : { 0u, 1u, 2u })
			CheckMipChain(device.Get(), context.Get(), DXGI_FORMAT_BC3_UNORM_SRGB, drop, 4096, 2048, 12);
		for (auto format : { DXGI_FORMAT_BC1_UNORM, DXGI_FORMAT_BC3_UNORM_SRGB, DXGI_FORMAT_BC5_UNORM, DXGI_FORMAT_BC7_UNORM_SRGB }) {
			for (UINT drop : { 1u, 2u })
				CheckMipChain(device.Get(), context.Get(), format, drop, 1024, 1024, 11, true);
			CheckMipChain(device.Get(), context.Get(), format, 2, 1024, 1024, 11, true, 1);
		}
		for (UINT drop : { 1u, 2u, 3u })
			CheckMipChain(device.Get(), context.Get(), DXGI_FORMAT_BC3_UNORM_SRGB, drop, 4096, 2048, 12, true, drop - 1);
		CheckMipChain(device.Get(), context.Get(), DXGI_FORMAT_BC1_UNORM, 3, 8192, 256, 14, true);
		for (UINT drop : { 4u, 5u, 6u }) {
			CheckMipChain(device.Get(), context.Get(), DXGI_FORMAT_BC7_UNORM_SRGB, drop, 4096, 2048, 13, false, 0, drop);
			CheckMipChain(device.Get(), context.Get(), DXGI_FORMAT_BC1_UNORM, drop, 4096, 2048, 13, true, drop - 1);
		}
		for (const auto format : { DXGI_FORMAT_BC5_UNORM, DXGI_FORMAT_BC7_UNORM }) {
			D3D11_TEXTURE2D_DESC full{ 8192, 8192, 14, 1, format, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
			Require(StreamingTextures::LogicalBytes(full, 0) == 89478512, "A full 8K BC5/BC7 source was rejected or miscounted");
			DirectX::TexMetadata metadata{ 8192, 8192, 1, 1, 14, 0, 0, format, DirectX::TEX_DIMENSION_TEXTURE2D };
			std::array<std::uint8_t, 148> header{};
			size_t written = 0;
			Require(SUCCEEDED(DirectX::EncodeDDSHeader(metadata, DirectX::DDS_FLAGS_FORCE_DX10_EXT, header.data(), header.size(), written)), "Could not encode 8K source header");
			Require(StreamingTextures::MatchesDDSHeader(header, written + 89478512, full), "An ordinary 8K normal/color DDS exceeded admission");
			Require(!StreamingTextures::MatchesDDSHeader(header, TextureStreamingPolicy::MaximumPayloadBytes + 1, full), "Unbounded DDS file was admitted");
		}

		CheckMipChain(device.Get(), context.Get(), DXGI_FORMAT_BC1_UNORM, 1, 1024, 1024, 11, false, 0, 1);
		CheckMipChain(device.Get(), context.Get(), DXGI_FORMAT_BC7_UNORM_SRGB, 2, 1024, 1024, 11, false, 0, 2);
		for (const auto format : { DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_R16_FLOAT, DXGI_FORMAT_R8G8_UNORM,
				 DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_R10G10B10A2_UNORM,
				 DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_B5G6R5_UNORM, DXGI_FORMAT_B5G5R5A1_UNORM, DXGI_FORMAT_B4G4R4A4_UNORM }) {
			CheckMipChain(device.Get(), context.Get(), format, 2);
			CheckMipChain(device.Get(), context.Get(), format, 2, 1024, 512, 11, true, 1);
			CheckMipChain(device.Get(), context.Get(), format, 1, 1024, 512, 11, false, 0, 1);
		}
		for (const auto format : { DXGI_FORMAT_BC2_UNORM, DXGI_FORMAT_BC4_SNORM, DXGI_FORMAT_BC5_SNORM,
				 DXGI_FORMAT_BC6H_UF16, DXGI_FORMAT_BC6H_SF16, DXGI_FORMAT_R8_UINT, DXGI_FORMAT_R8_SINT,
				 DXGI_FORMAT_R8_SNORM, DXGI_FORMAT_R16_UINT, DXGI_FORMAT_R8G8_SINT, DXGI_FORMAT_R8G8B8A8_UINT,
				 DXGI_FORMAT_R16G16B16A16_SNORM, DXGI_FORMAT_R10G10B10A2_UINT }) {
			CheckMipChain(device.Get(), context.Get(), format, 2);
			CheckMipChain(device.Get(), context.Get(), DirectX::MakeTypeless(format), 2, 1024, 1024, 11, true, 0, 0, format);
		}
		CheckMipChain(device.Get(), context.Get(), DXGI_FORMAT_BC7_TYPELESS, 2, 1008, 528, 10, true, 0, 0, DXGI_FORMAT_BC7_UNORM_SRGB);
		CheckMipChain(device.Get(), context.Get(), DXGI_FORMAT_BC7_TYPELESS, 0, 1008, 528, 10, false, 0, 0, DXGI_FORMAT_BC7_UNORM_SRGB);
		CheckMipChain(device.Get(), context.Get(), DXGI_FORMAT_BC1_UNORM, 1, 512, 256, 10, true);
		CheckMipChain(device.Get(), context.Get(), DXGI_FORMAT_BC3_UNORM, 3, 1536, 768, 11, true);
		CheckMipChain(device.Get(), context.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, 2, 1001, 509, 10, true);
		CheckMipChain(device.Get(), context.Get(), DXGI_FORMAT_R8_UNORM, 6, 1024, 1, 11);
		CheckMipChain(device.Get(), context.Get(), DXGI_FORMAT_R8_UNORM, 6, 1024, 1, 11, true);
		CheckMipChain(device.Get(), context.Get(), DXGI_FORMAT_BC1_UNORM, 5, 16384, 256, 15, true);
		CheckStreamingReader(device.Get());
		CheckDDSInterpretations();
		CheckReaderCancellation();
		CheckStreamingInventory(device.Get());
		CheckStreamingPublication(device.Get(), context.Get());
		using Memory = Util::GpuMemoryBudget;
		auto& memory = Memory::Get();
		memory.Sample(device.Get(), 0, true);
		memory.SetPriorityWork(Memory::Owner::RenderScale, true);
		memory.SetPriorityWork(Memory::Owner::NeuralRendering, true);
		memory.SetPriorityWork(Memory::Owner::NeuralRendering, false);
		Require(memory.Sample(device.Get()).priorityWork, "NR completion cleared render-scale priority");
		memory.SetPriorityWork(Memory::Owner::RenderScale, false);
		Require(!memory.Sample(device.Get()).priorityWork, "Completed priorities blocked streaming indefinitely");
		memory.SetRecoveryDemand(Memory::Owner::NeuralRendering, 256 * Memory::MiB);
		const auto waiting = memory.Sample(device.Get());
		Require(waiting.recoveryDemandBytes == 256 * Memory::MiB && !waiting.priorityWork && !waiting.pendingBytes, "Future NR demand became an active allocation or priority lock");
		memory.SetRecoveryDemand(Memory::Owner::RenderScale, 64 * Memory::MiB);
		Require(memory.Sample(device.Get()).recoveryDemandBytes == 320 * Memory::MiB, "Future recovery demand was not shared across owners");
		memory.SetRecoveryDemand(Memory::Owner::NeuralRendering, 0);
		Require(memory.Sample(device.Get()).recoveryDemandBytes == 64 * Memory::MiB, "NR admission cleared another owner's recovery demand");
		memory.SetOwnerWork(Memory::Owner::NeuralRendering, true, 0);
		const auto rebuilding = memory.Sample(device.Get());
		Require(rebuilding.priorityWork && rebuilding.recoveryDemandBytes == 64 * Memory::MiB, "Combined admission update lost priority or another owner's demand");
		memory.SetOwnerWork(Memory::Owner::NeuralRendering, false, 256 * Memory::MiB);
		const auto deferred = memory.Sample(device.Get());
		Require(!deferred.priorityWork && deferred.recoveryDemandBytes == 320 * Memory::MiB, "Combined waiting update retained active priority or lost future demand");
		memory.SetPriorityWork(Memory::Owner::NeuralRendering, true);
		Require(memory.Sample(device.Get()).recoveryDemandBytes == 320 * Memory::MiB, "Separate priority update erased recovery demand");
		memory.SetRecoveryDemand(Memory::Owner::NeuralRendering, 0);
		Require(memory.Sample(device.Get()).priorityWork, "Separate demand update erased active priority");
		memory.SetOwnerWork(Memory::Owner::NeuralRendering, false, 0);
		{
			auto first = memory.Reserve(Memory::Owner::Streaming, device.Get(), 64 * Memory::MiB);
			auto second = memory.Reserve(Memory::Owner::NeuralRendering, device.Get(), 128 * Memory::MiB);
			Require(memory.PendingBytes(Memory::Owner::RenderScale) == 192 * Memory::MiB, "Reservations were not shared across consumers");
			memory.SetOwnerWork(Memory::Owner::NeuralRendering, false, 128 * Memory::MiB);
			Require(memory.PendingBytes(Memory::Owner::RenderScale) == 192 * Memory::MiB, "Work scheduling released an in-flight allocation ticket");
			auto moved = std::move(first);
			Require(!first && moved && memory.PendingBytes(Memory::Owner::NeuralRendering) == 64 * Memory::MiB, "Moving an allocation ticket released it early");
			ComPtr<ID3D11Device> replacementDevice;
			Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &replacementDevice, nullptr, nullptr));
			const auto before = memory.Sample(device.Get());
			const auto after = memory.Sample(replacementDevice.Get());
			Require(after.generation > before.generation && after.pendingBytes == 0 && after.recoveryDemandBytes == 0, "Device replacement reused stale admission reservations");
			auto current = memory.Reserve(Memory::Owner::Streaming, replacementDevice.Get(), 7);
			moved.Reset();
			Require(memory.PendingBytes(Memory::Owner::NeuralRendering) == 7, "Old-generation ticket corrupted a new device reservation");
		}
		Require(memory.PendingBytes(Memory::Owner::RenderScale) == 0, "A ticket leaked after cancellation");
		if (device->GetCreationFlags() & D3D11_CREATE_DEVICE_DEBUG) {
			ComPtr<ID3D11InfoQueue> messages;
			Check(device.As(&messages));
			for (UINT64 i = 0; i < messages->GetNumStoredMessages(); ++i) {
				SIZE_T length = 0;
				Check(messages->GetMessage(i, nullptr, &length));
				std::vector<std::byte> bytes(length);
				auto* message = reinterpret_cast<D3D11_MESSAGE*>(bytes.data());
				Check(messages->GetMessage(i, message, &length));
				Require(message->Severity > D3D11_MESSAGE_SEVERITY_ERROR, message->pDescription);
			}
			std::cout << "D3D11 debug layer: no errors or corruption.\n";
		} else {
			std::cout << "D3D11 debug layer unavailable: API-message validation skipped.\n";
		}
		std::cout << "PASS: WARP exact BC GPU-copy shrink/refill, bounded transfers, immutable restoration cache, source validation, atomic publication and shared ticket lifetime\n";
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
