#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <type_traits>

using uint = std::uint32_t;
using std::uint32_t;
struct float3
{
	float x, y, z;
};
struct float4
{
	float x, y, z, w;
};
struct uint128_t
{
	uint lanes[4];
	uint128_t(uint value = 0) : lanes{ value, 0, 0, 0 } {}
};
namespace stl
{
	template <class T>
	struct enumeration
	{
		uint value{};
	};
}
#define STATIC_ASSERT_ALIGNAS_16(T) static_assert(sizeof(T) % 16 == 0)

void Require(bool condition)
{
	if (!condition)
		throw std::runtime_error("strict light upload contract failed");
}
struct ID3D11Buffer
{};
struct ConstantBuffer
{
	ID3D11Buffer resource;
	std::array<std::byte, 1472> bytes{};
	unsigned uploads = 0;
	bool fail = false;
	template <class T>
	void Update(const T& data)
	{
		static_assert(sizeof(T) == 1472);
		if (fail)
			throw std::runtime_error("upload failed");
		std::memcpy(bytes.data(), &data, sizeof(data));
		++uploads;
	}
	ID3D11Buffer* CB() { return &resource; }
};
namespace RE
{
	struct BSRenderPass
	{};
}
namespace globals
{
	uint frame = 0;
	struct ShaderCache
	{
		bool enabled = true;
		bool IsEnabled() const { return enabled; }
	} testShaderCache;
	auto* shaderCache = &testShaderCache;
	namespace d3d
	{
		struct Context
		{
			unsigned binds = 0;
			ID3D11Buffer* bound = nullptr;
			void PSSetConstantBuffers(uint slot, uint count, ID3D11Buffer** buffer)
			{
				Require(slot == 3 && count == 1);
				bound = *buffer;
				++binds;
			}
		} testContext;
		auto* context = &testContext;
	}
	namespace game
	{
		int worldNode;
		struct State
		{
			void* shadowSceneNode[1]{ &worldNode };
		} testState;
		auto* smState = &testState;
		struct Accumulator
		{
			void* activeShadowSceneNode = &worldNode;
			Accumulator& GetRuntimeData() { return *this; }
		} testAccumulator;
		struct Accessor
		{
			Accumulator* value = &testAccumulator;
			Accumulator** get() { return &value; }
		} currentAccumulator;
	}
}
struct FrameChecker
{
	uint lastFrame = UINT32_MAX;
	bool IsNewFrame()
	{
		const bool changed = lastFrame != globals::frame;
		lastFrame = globals::frame;
		return changed;
	}
};
struct LightLimitFix
{
	enum class LightFlags : uint
	{
	};
#include "strict_light_types.h"
// The constant-buffer payload embeds LightData.
#include "strict_light_payload.h"
	ConstantBuffer* strictLightDataCB = nullptr;
	FrameChecker frameChecker;
	void SetupResources();
	void BSLightingShader_SetupGeometry_After(RE::BSRenderPass*);
};
#include "strict_light_reset.h"
#include "strict_light_upload.h"

int main()
{
	LightLimitFix lighting;
	ConstantBuffer buffer;
	lighting.strictLightDataCB = &buffer;
	auto& data = lighting.strictLightDataTemp;
	auto& context = globals::d3d::testContext;
	auto draw = [&] { lighting.BSLightingShader_SetupGeometry_After(nullptr); };
	auto changed = [&] {
		const auto uploads = buffer.uploads;
		draw();
		Require(buffer.uploads == uploads + 1);
		draw();
		Require(buffer.uploads == uploads + 1);
	};
	changed();
	for (unsigned i = 0; i < 100; ++i)
		draw();
	Require(buffer.uploads == 1 && context.binds == 1);
	data.StrictLights[14].color.x = 12;
	draw();
	Require(buffer.uploads == 1);
	data.WorldEyePosition.x = 100;
	draw();
	Require(buffer.uploads == 1);
	data.FirstPerson = 1;
	changed();
	for (float* component : { &data.WorldEyePosition.x, &data.WorldEyePosition.y, &data.WorldEyePosition.z }) {
		*component += 10;
		changed();
		Require(std::memcmp(buffer.bytes.data() + offsetof(LightLimitFix::StrictLightDataCB, WorldEyePosition),
					&data.WorldEyePosition, sizeof(float4)) == 0);
	}
	data.FirstPerson = 0;
	changed();
	data.RoomIndex = 4;
	changed();
	data.ShadowBitMask = 3;
	changed();
	globals::game::testAccumulator.activeShadowSceneNode = nullptr;
	changed();
	data.NumStrictLights = 2;
	changed();
	const auto repeatedUploads = buffer.uploads;
	for (unsigned i = 0; i < 100; ++i)
		draw();
	Require(buffer.uploads == repeatedUploads);
	data.StrictLights[2].color.x = 8;
	draw();
	Require(buffer.uploads == repeatedUploads);
	data.NumStrictLights = 3;
	changed();
	Require(std::memcmp(buffer.bytes.data(), &data,
				offsetof(LightLimitFix::StrictLightDataCB, StrictLights) + 3 * sizeof(LightLimitFix::LightData)) == 0);
	data.NumStrictLights = 2;
	changed();
	// Both eyes and all remaining active fields participate in exact comparison.
	for (auto& light : data.StrictLights) {
		if (&light == &data.StrictLights[2])
			break;
		auto* bytes = reinterpret_cast<unsigned char*>(&light);
		for (std::size_t i = 0; i < sizeof(light); ++i) {
			bytes[i] ^= 1;
			changed();
		}
	}
	for (uint bits : { 0u, 0x80000000u, 0x7fc00001u, 0x7fc00002u }) {
		data.StrictLights[0].color.x = std::bit_cast<float>(bits);
		changed();
	}
	data.NumStrictLights = 15;
	changed();
	data.StrictLights[14].effectSpotlightHalfFalloff = 4;
	changed();
	data.NumStrictLights = 0;
	changed();
	const auto emptyUploads = buffer.uploads;
	data.StrictLights[0].radius = 6;
	draw();
	Require(buffer.uploads == emptyUploads);
	data.NumStrictLights = 1;
	changed();
	Require(std::memcmp(buffer.bytes.data(), &data, 16 + sizeof(LightLimitFix::LightData)) == 0);

	buffer.fail = true;
	++data.RoomIndex;
	bool failed = false;
	try {
		draw();
	} catch (const std::runtime_error&) {
		failed = true;
	}
	Require(failed && !lighting.strictLightUploadValid);
	buffer.fail = false;
	--data.RoomIndex;
	changed();
	const auto binds = context.binds;
	const auto uploads = buffer.uploads;
	++globals::frame;
	draw();
	Require(buffer.uploads == uploads && context.binds == binds + 1);

	++data.RoomIndex;
	++globals::frame;
	globals::shaderCache->enabled = false;
	draw();
	globals::shaderCache->enabled = true;
	globals::d3d::context = nullptr;
	draw();
	globals::d3d::context = &context;
	globals::game::smState = nullptr;
	draw();
	globals::game::smState = &globals::game::testState;
	globals::game::currentAccumulator.value = nullptr;
	draw();
	globals::game::currentAccumulator.value = &globals::game::testAccumulator;
	lighting.strictLightDataCB = nullptr;
	draw();
	Require(buffer.uploads == uploads && context.binds == binds + 1);
	lighting.strictLightDataCB = &buffer;
	draw();
	Require(buffer.uploads == uploads + 1 && context.binds == binds + 2);

	ConstantBuffer replacement;
	lighting.SetupResources();
	lighting.strictLightDataCB = &replacement;
	Require(!lighting.strictLightUploadValid);
	draw();
	Require(replacement.uploads == 1 && context.binds == binds + 3);
	Require(context.bound == replacement.CB());
}
