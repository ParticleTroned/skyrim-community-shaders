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
		struct FrameBufferVR
		{
			std::array<std::uint8_t, 0x570> bytes{};
			bool operator==(const FrameBufferVR&) const = default;
		};
		struct
		{
			FrameBufferVR vr;
		} frameBufferCached;
		void* mappedFrameBuffer = nullptr;
		ID3D11Resource* frameResource = nullptr;
		ID3D11Resource** perFrame = &frameResource;
	}
	using FrameBufferVR = game::FrameBufferVR;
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

	features::upscaling.enabled = true;
	// Exercise aligned streaming loads, unaligned fallbacks and exact copy boundaries.
	alignas(16) std::array<std::uint8_t, 0x570 + 32> mapped{};
	alignas(16) std::array<std::uint8_t, 0x570 + 32> copied{};
	for (std::size_t i = 0; i < mapped.size(); ++i)
		mapped[i] = static_cast<std::uint8_t>(i * 17 + 3);
	for (std::size_t offset = 0; offset < 16; ++offset) {
		for (std::size_t outputOffset = 0; outputOffset < 16; ++outputOffset) {
			for (const std::size_t size : { 0u, 1u, 15u, 16u, 17u, 0x56Fu, 0x570u }) {
				copied.fill(0xA5);
				Util::CopyFromMappedBuffer(copied.data() + outputOffset, mapped.data() + offset, size);
				for (std::size_t i = 0; i < copied.size(); ++i)
					require(copied[i] == (i >= outputOffset && i < outputOffset + size ? mapped[offset + i - outputOffset] : 0xA5));
			}
		}
	}
	Util::CopyFromMappedBuffer(nullptr, nullptr, 0);
	for (std::size_t offset = 0; offset < 16; ++offset) {
		features::reverseZ.enabled = true;
		mapped.fill(0x37);
		copied.fill(0xA5);
		ObserveVRFrameBufferUpload(&context, &resource, 0, mapped.data() + offset, copied.data() + offset);
		const auto& cached = game::frameBufferCached.vr.bytes;
		for (std::size_t i = 0; i < mapped.size(); ++i) {
			const auto expected = i == offset ? 0xB7 : 0x37;
			require(mapped[i] == 0x37);
			if (i >= offset && i < offset + cached.size())
				require(copied[i] == expected && cached[i - offset] == expected);
			else
				require(copied[i] == 0xA5);
		}
#ifdef DEVBENCH_BRIDGE_ENABLED
		++expectedCaptures;
#endif
		require(features::upscaling.captures == expectedCaptures && context.unmaps == updates + 5 + offset);
	}
	for (const bool reverse : { false, true }) {
		features::reverseZ.enabled = reverse;
		for (std::size_t offset = 0; offset < 16; ++offset) {
			mapped.fill(0x37);
			const auto fixups = features::reverseZ.fixups;
			game::mappedFrameBuffer = &mapped;
			CacheMappedFramebuffer(mapped.data() + offset);
			const auto size = sizeof(FrameBufferVR);
			const auto* cached = game::frameBufferCached.vr.bytes.data();
			for (std::size_t i = 0; i < mapped.size(); ++i)
				require(mapped[i] == (reverse && i == offset ? 0xB7 : 0x37));
			for (std::size_t i = 0; i < size; ++i)
				require(cached[i] == (reverse && i == 0 ? 0xB7 : 0x37));
			require(features::reverseZ.fixups == fixups + 1 && game::mappedFrameBuffer == nullptr);
#ifdef DEVBENCH_BRIDGE_ENABLED
			++expectedCaptures;
#endif
			require(features::upscaling.captures == expectedCaptures);
		}
	}
}
