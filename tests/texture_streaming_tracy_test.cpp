#include "Features/TextureStreaming/RestorationCache.h"
#include "Features/TextureStreaming/TracyDiagnostics.h"
#include "d3d11_shader_test.h"
#include <iostream>
#include <stdexcept>
#include <vector>

namespace
{
	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}

	void CheckSharedPayloadLifetime()
	{
		namespace Trace = StreamingTextures::TracyDiagnostics;
		const auto initial = Trace::GetSnapshot();
		const D3D11_TEXTURE2D_DESC full{ 1024, 1024, 11, 1, DXGI_FORMAT_BC1_UNORM, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
		auto pixels = std::make_shared<Trace::Pixels>();
		pixels->Track();
		Require(Trace::GetSnapshot().pixelBytes == initial.pixelBytes, "An empty image acquired payload accounting");
		Require(SUCCEEDED(pixels->Initialize2D(full.Format, full.Width, full.Height, 1, full.MipLevels)), "Could not allocate test pixels");
		pixels->Track();
		pixels->Track();
		const auto bytes = pixels->GetPixelsSize();
		StreamingTextures::TexturePixels uploadOwner = pixels;
		StreamingTextures::RestorationCache cache(bytes);
		Require(cache.Store(1, "textures/test.dds", full, pixels, cache.GetStatus().generation), "Could not store test pixels");
		Require(cache.Find(1, "textures/test.dds", full, cache.GetStatus().generation) == pixels, "Cache lookup changed shared ownership");
		Require(Trace::GetSnapshot().pixelBytes == initial.pixelBytes + bytes, "Shared owners or repeated tracking counted pixels twice");
		auto replacement = std::make_shared<Trace::Pixels>();
		Require(SUCCEEDED(replacement->Initialize2D(full.Format, full.Width, full.Height, 1, full.MipLevels)), "Could not allocate replacement pixels");
		replacement->Track();
		Require(cache.Store(2, "textures/replacement.dds", full, replacement, cache.GetStatus().generation), "Could not replace the bounded cache entry");
		Require(cache.GetStatus().evictions == 1 && cache.GetStatus().bytes == bytes && Trace::GetSnapshot().pixelBytes == initial.pixelBytes + 2 * bytes,
			"Capacity eviction lost pixels retained by an upload");
		replacement.reset();
		cache.Clear();
		pixels.reset();
		Require(cache.GetStatus().bytes == 0 && Trace::GetSnapshot().pixelBytes == initial.pixelBytes + bytes,
			"Cache eviction incorrectly freed accounting for an upload's retained pixels");
		uploadOwner.reset();
		Require(Trace::GetSnapshot().pixelBytes == initial.pixelBytes, "The final shared owner failed to release pixel accounting");
	}

	void CheckBufferAndTransferAccounting()
	{
		namespace Trace = StreamingTextures::TracyDiagnostics;
		const auto initial = Trace::GetSnapshot();
		try {
			std::vector<std::uint8_t> bytes(4096);
			Trace::PayloadAllocation allocation(bytes.capacity(), Trace::PayloadKind::ReadBuffer);
			const auto live = Trace::GetSnapshot();
			Require(live.readBufferBytes == initial.readBufferBytes + bytes.capacity() && live.peakPayloadBytes >= live.readBufferBytes + live.pixelBytes,
				"Read-buffer ownership or payload high-water mark was lost");
			throw 1;
		} catch (int) {
		}
		Require(Trace::GetSnapshot().readBufferBytes == initial.readBufferBytes, "A failed read retained source-buffer accounting");
		Trace::SourceRead(148);
		Trace::Transfer(false, 1024);
		Trace::Transfer(true, 2048);
		const auto after = Trace::GetSnapshot();
		Require(after.sourceBytes == initial.sourceBytes + 148 && after.uploadedBytes == initial.uploadedBytes + 1024 && after.copiedBytes == initial.copiedBytes + 2048,
			"Source reads, uploads and GPU copies were conflated");
		const auto first = Trace::NextRequest();
		Require(first && Trace::NextRequest() > first, "Request correlation IDs were reused");
	}

	void CheckRequiredDetailObservation()
	{
		StreamingTextures::TracyDiagnostics::DetailWait wait;
		Require(!wait.Observe(false, 2, false, 10), "Optional refill became required detail");
		Require(wait.Observe(true, 1, false, 20) && wait.requiredSince == 20 && !wait.eligibleSince,
			"Blocked required detail lost its first observation");
		Require(wait.Observe(true, 1, true, 30) && wait.requiredSince == 20 && wait.eligibleSince == 30,
			"Eligibility replaced the required-detail timestamp");
		Require(!wait.Observe(true, 1, std::nullopt, 40) && wait.eligibleSince == 30,
			"Upload revalidation changed unobserved selection eligibility");
		Require(wait.Observe(true, 0, false, 50) && wait.requiredSince == 20 && !wait.eligibleSince,
			"More urgent demand reset the continuous required wait");
		Require(wait.Observe(false, 0, false, 60) && !wait.requiredSince && !wait.eligibleSince,
			"Satisfied detail retained an obsolete waiting timestamp");
		Require(wait.Observe(true, 0, true, 70) && wait.requiredSince == 70 && wait.eligibleSince == 70,
			"A new required episode inherited the previous wait");
	}
}

int main()
{
	try {
		CheckSharedPayloadLifetime();
		CheckBufferAndTransferAccounting();
		CheckRequiredDetailObservation();
		std::cout << "PASS: retained payload ownership, exceptional release and independent byte counters\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
