#include "Utils/MappedBufferCopy.h"
#include <array>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <type_traits>

using UINT = unsigned;
struct ID3D11Resource
{};
struct ID3D11DeviceContext
{
	unsigned unmaps = 0;
	void Unmap(ID3D11Resource*, UINT) { ++unmaps; }
};
namespace globals
{
	namespace game
	{
		bool isVR = true;
		struct FrameBufferVR
		{
			std::array<std::uint8_t, 0x570> bytes{};
			bool operator==(const FrameBufferVR&) const = default;
		};
		struct FrameBuffer
		{
			std::array<std::uint8_t, 720> bytes{};
			bool operator==(const FrameBuffer&) const = default;
		};
		struct
		{
			FrameBufferVR vr;
			FrameBuffer nonVR;
		} frameBufferCached;
		void* mappedFrameBuffer = nullptr;
		ID3D11Resource* frameResource = nullptr;
		ID3D11Resource** perFrame = &frameResource;
	}
	using FrameBufferVR = game::FrameBufferVR;
	using FrameBuffer = game::FrameBuffer;
	namespace d3d
	{
		ID3D11DeviceContext* context = nullptr;
	}
	struct State
	{
		unsigned frameCount = 0;
	} stateStorage;
	State* state = &stateStorage;
	namespace features
	{
		struct ReverseZ
		{
			bool enabled = false;
			unsigned fixups = 0;
			bool FixupMappedFrameBuffer(FrameBuffer& buffer)
			{
				++fixups;
				if (enabled)
					buffer.bytes[0] ^= 0x80;
				return enabled;
			}
			bool FixupMappedFrameBufferVR(FrameBufferVR& buffer)
			{
				++fixups;
				if (enabled)
					buffer.bytes[0] ^= 0x80;
				return enabled;
			}
		} reverseZ;
		struct Upscaling
		{
			bool enabled = false;
			unsigned captures = 0;
			bool IsNeuralRenderingEnabled() const { return enabled; }
#ifdef DEVBENCH_BRIDGE_ENABLED
			void RecordNeuralCaptureCamera(unsigned) { ++captures; }
#endif
		} upscaling;
	}
}
namespace REL
{
	struct Module
	{
		static bool IsVR() { return globals::game::isVR; }
	};
}
namespace globals
{
#include "nr_camera_upload_under_test.h"
}
int main()
{
	using namespace globals;
	const auto require = [](bool condition) { if (!condition) throw std::runtime_error("NR-off camera isolation failed"); };
	ID3D11DeviceContext context;
	ID3D11Resource resource, otherResource;
	d3d::context = &context;
	game::frameResource = &resource;
	game::FrameBufferVR upload;
	game::FrameBufferVR destination;
	unsigned expectedCaptures = 0;
	unsigned updates = 0;
	for (const bool enabled : { false, true, false, true, false }) {
		features::upscaling.enabled = enabled;
		for (unsigned frame = 0; frame < 64; ++frame) {
			++updates;
			state->frameCount = updates;
			for (std::size_t i = 0; i < upload.bytes.size(); ++i)
				upload.bytes[i] = static_cast<std::uint8_t>((updates * 17) ^ i);
			features::reverseZ.enabled = frame % 2 == 0;
			const auto original = upload;
			destination.bytes.fill(0xA5);
			const auto destinationBefore = destination;
			game::mappedFrameBuffer = &destination;
			ObserveVRFrameBufferUpload(&context, &resource, 0, &upload, &destination);
			auto expected = original;
			if (features::reverseZ.enabled)
				expected.bytes[0] ^= 0x80;
			require(upload == original && game::frameBufferCached.vr == expected);
			require(destination == (features::reverseZ.enabled ? expected : destinationBefore));
			require(features::reverseZ.fixups == updates);
			require(game::mappedFrameBuffer == nullptr);
			require(context.unmaps == updates);
#ifdef DEVBENCH_BRIDGE_ENABLED
			expectedCaptures += enabled;
#endif
			require(features::upscaling.captures == expectedCaptures);
		}
	}
	const auto last = game::frameBufferCached.vr;
	const auto lastDestination = destination;
	game::mappedFrameBuffer = &upload;
	ObserveVRFrameBufferUpload(&context, &resource, 0, nullptr, &destination);
	require(game::frameBufferCached.vr == last && game::mappedFrameBuffer == nullptr);
	game::mappedFrameBuffer = &destination;
	ObserveVRFrameBufferUpload(&context, &resource, 0, &upload, nullptr);
	require(game::frameBufferCached.vr == last && game::mappedFrameBuffer == nullptr);
	upload.bytes.fill(0);
	ObserveVRFrameBufferUpload(&context, &otherResource, 0, &upload, &destination);
	ObserveVRFrameBufferUpload(&context, &resource, 1, &upload, &destination);
	ID3D11DeviceContext otherContext;
	ObserveVRFrameBufferUpload(&otherContext, &resource, 0, &upload, &destination);
	require(game::frameBufferCached.vr == last && destination == lastDestination);
	require(features::reverseZ.fixups == updates);
	require(context.unmaps == updates + 4 && otherContext.unmaps == 1);
	require(features::upscaling.captures == expectedCaptures);
	// The shared SE/AE cache remains independent of VR diagnostic admission.
	game::isVR = false;
	features::upscaling.enabled = true;
	game::FrameBuffer flat;
	flat.bytes.fill(42);
	CacheFramebuffer(&flat);
	require(game::frameBufferCached.nonVR == flat);
	require(features::upscaling.captures == expectedCaptures);

	// Exercise aligned streaming loads, unaligned fallbacks and exact copy boundaries.
	alignas(16) std::array<std::uint8_t, 0x570 + 32> mapped{};
	alignas(16) std::array<std::uint8_t, 0x570 + 32> copied{};
	for (std::size_t i = 0; i < mapped.size(); ++i)
		mapped[i] = static_cast<std::uint8_t>(i * 17 + 3);
	for (std::size_t offset = 0; offset < 16; ++offset) {
		for (std::size_t outputOffset = 0; outputOffset < 16; ++outputOffset) {
			for (const std::size_t size : { 0u, 1u, 15u, 16u, 17u, 720u, 0x570u }) {
				copied.fill(0xA5);
				Util::CopyFromMappedBuffer(copied.data() + outputOffset, mapped.data() + offset, size);
				for (std::size_t i = 0; i < copied.size(); ++i)
					require(copied[i] == (i >= outputOffset && i < outputOffset + size ? mapped[offset + i - outputOffset] : 0xA5));
			}
		}
	}
	Util::CopyFromMappedBuffer(nullptr, nullptr, 0);
	for (const bool vr : { false, true }) {
		game::isVR = vr;
		for (const bool reverse : { false, true }) {
			features::reverseZ.enabled = reverse;
			for (std::size_t offset = 0; offset < 16; ++offset) {
				mapped.fill(0x37);
				const auto fixups = features::reverseZ.fixups;
				game::mappedFrameBuffer = &mapped;
				CacheMappedFramebuffer(mapped.data() + offset);
				const auto size = vr ? sizeof(FrameBufferVR) : sizeof(FrameBuffer);
				const auto* cached = vr ? game::frameBufferCached.vr.bytes.data() : game::frameBufferCached.nonVR.bytes.data();
				for (std::size_t i = 0; i < mapped.size(); ++i)
					require(mapped[i] == (reverse && i == offset ? 0xB7 : 0x37));
				for (std::size_t i = 0; i < size; ++i)
					require(cached[i] == (reverse && i == 0 ? 0xB7 : 0x37));
				require(features::reverseZ.fixups == fixups + 1 && game::mappedFrameBuffer == nullptr);
#ifdef DEVBENCH_BRIDGE_ENABLED
				expectedCaptures += vr;
#endif
				require(features::upscaling.captures == expectedCaptures);
			}
		}
	}
}
