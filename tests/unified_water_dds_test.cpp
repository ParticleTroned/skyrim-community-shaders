#ifdef NDEBUG
#	undef NDEBUG
#endif

#include "Features/UnifiedWater/FlowmapLayout.h"
#include "Utils/DdsResource.h"
#include <DirectXTex.h>
#include <algorithm>
#include <cassert>
#include <cstring>
#include <iostream>
#include <vector>

namespace RE
{
	std::vector<uint8_t> sourceBytes;
	uint32_t reportedSize = 0;
	bool readable = true;
	unsigned reads = 0, decodes = 0;
	struct BSResourceNiBinaryStream
	{
		struct Data
		{
			uint32_t totalSize = reportedSize;
		} data;
		Data* stream = &data;
		explicit BSResourceNiBinaryStream(const char*) {}
		bool good() const { return true; }
		bool read(char* destination, uint32_t size)
		{
			++reads;
			if (!readable || size > sourceBytes.size())
				return false;
			std::memcpy(destination, sourceBytes.data(), size);
			return true;
		}
	};
}

HRESULT DecodeValidatedDDS(const uint8_t* bytes, size_t size, DirectX::DDS_FLAGS flags,
	DirectX::TexMetadata* metadata, DirectX::ScratchImage& image)
{
	++RE::decodes;
	return DirectX::LoadFromDDSMemory(bytes, size, flags, metadata, image);
}
#include "flowmap_dds_loader_under_test.h"

Util::DDSResourceLimits FlowLimits(bool useMips = true)
{
	return { WaterFlowmapLayout::MaxSourceFileBytes, UnifiedWaterBounds::FlowTilePixels,
		UnifiedWaterBounds::FlowTilePixels, useMips ? WaterFlowmapLayout::MipCount : 1,
		WaterFlowmapLayout::SourceMipCount };
}

void SetSource(size_t mips = 6, DXGI_FORMAT format = DXGI_FORMAT_B8G8R8A8_UNORM, size_t arraySize = 1, size_t width = 64)
{
	DirectX::ScratchImage image;
	assert(SUCCEEDED(image.Initialize2D(format, width, 64, arraySize, mips)));
	std::memset(image.GetPixels(), 0, image.GetPixelsSize());
	DirectX::Blob bytes;
	assert(SUCCEEDED(DirectX::SaveToDDSMemory(image.GetImages(), image.GetImageCount(), image.GetMetadata(),
		DirectX::DDS_FLAGS_FORCE_DX10_EXT, bytes)));
	const auto* data = static_cast<const uint8_t*>(bytes.GetBufferPointer());
	RE::sourceBytes.assign(data, data + bytes.GetBufferSize());
	RE::reportedSize = static_cast<uint32_t>(RE::sourceBytes.size());
	RE::readable = true;
	RE::reads = RE::decodes = 0;
}

void TestSupportedFormatsAndMips()
{
	for (auto format : { DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_BC5_UNORM, DXGI_FORMAT_R32G32B32A32_FLOAT }) {
		for (size_t mips : { 1, 5, 6, 7 }) {
			for (bool useMips : { false, true }) {
				SetSource(mips, format);
				DirectX::ScratchImage image;
				const auto result = Util::LoadDDSImageFromResource("flow.dds", image, FlowLimits(useMips));
				const bool accepted = !useMips || mips >= 6;
				assert(SUCCEEDED(result) == accepted && RE::decodes == static_cast<unsigned>(accepted));
				if (accepted)
					assert(image.GetMetadata().mipLevels == mips && image.GetMetadata().format == format);
			}
		}
	}
}

void TestInputBoundsAndReadFailure()
{
	for (auto size : { 0u, static_cast<uint32_t>(WaterFlowmapLayout::MaxSourceFileBytes + 1), UINT32_MAX }) {
		SetSource();
		RE::reportedSize = size;
		DirectX::ScratchImage image;
		assert(FAILED(Util::LoadDDSImageFromResource("flow.dds", image, FlowLimits())));
		assert(RE::reads == 0 && RE::decodes == 0 && image.GetPixels() == nullptr);
	}
	SetSource();
	RE::readable = false;
	DirectX::ScratchImage image;
	assert(Util::LoadDDSImageFromResource("flow.dds", image, FlowLimits()) == HRESULT_FROM_WIN32(ERROR_READ_FAULT));
	assert(RE::reads == 1 && RE::decodes == 0);
}

void TestHeaderRejectionBeforeDecode()
{
	for (auto offset : { 12u, 16u }) {
		SetSource();
		const uint32_t hugeDimension = 16384;
		std::memcpy(RE::sourceBytes.data() + offset, &hugeDimension, sizeof(hugeDimension));
		DirectX::ScratchImage image;
		assert(FAILED(Util::LoadDDSImageFromResource("flow.dds", image, FlowLimits())));
		assert(RE::reads == 1 && RE::decodes == 0 && image.GetPixels() == nullptr);
	}
	SetSource(6, DXGI_FORMAT_B8G8R8A8_UNORM, 2);
	DirectX::ScratchImage image;
	assert(FAILED(Util::LoadDDSImageFromResource("flow.dds", image, FlowLimits())) && RE::decodes == 0);
}

void TestTruncatedPayload()
{
	SetSource();
	RE::sourceBytes.resize(160);
	RE::reportedSize = static_cast<uint32_t>(RE::sourceBytes.size());
	DirectX::ScratchImage image;
	assert(FAILED(Util::LoadDDSImageFromResource("flow.dds", image, FlowLimits())));
	assert(RE::reads == 1 && RE::decodes == 1 && image.GetPixels() == nullptr);
}

void TestDefaultCallerCompatibility()
{
	SetSource(1, DXGI_FORMAT_B8G8R8A8_UNORM, 1, 128);
	DirectX::ScratchImage image;
	assert(SUCCEEDED(Util::LoadDDSImageFromResource("ordinary-texture.dds", image)));
	assert(image.GetMetadata().width == 128 && image.GetMetadata().mipLevels == 1 && RE::decodes == 1);
	assert(FAILED(Util::LoadDDSImageFromResource("flow.dds", image, FlowLimits(false))) && RE::decodes == 1);
	for (int defect = 0; defect < 3; ++defect) {
		auto limits = FlowLimits();
		if (defect == 0)
			limits.maxBytes = Util::DDSResourceLimits::MaxBytes + 1;
		else if (defect == 1)
			limits.minMipLevels = limits.maxMipLevels + 1;
		else
			limits.minMipLevels = 0;
		assert(Util::LoadDDSImageFromResource("flow.dds", image, limits) == E_INVALIDARG);
	}
}

int main()
{
	TestSupportedFormatsAndMips();
	TestInputBoundsAndReadFailure();
	TestHeaderRejectionBeforeDecode();
	TestTruncatedPayload();
	TestDefaultCallerCompatibility();
	std::cout << "Unified Water DDS: 5 regression groups passed using real DDS decoding\n";
}
