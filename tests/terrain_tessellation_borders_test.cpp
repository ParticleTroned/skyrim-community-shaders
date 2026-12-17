#include "Features/TerrainTessellation/TerrainTessellationSurface.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <set>
#include <stdexcept>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace REL
{
	inline uint32_t nativeTechniqueCalls = 0;
	struct VariantID
	{
		uint64_t se, ae, vr;
	};
	template <class T>
	struct Relocation
	{
		VariantID id;
		uint32_t operator()(uint32_t raw) const
		{
			++nativeTechniqueCalls;
			const bool lightingVertex = id.se == 101632 && id.ae == 108699 && id.vr == 0x1371E60;
			const bool lightingPixel = id.se == 101633 && id.ae == 108700 && id.vr == 0x1371E90;
			if (lightingVertex || lightingPixel)
				return raw == 0x13006009 ? (lightingVertex ? 0x13000001 : 0x13006009) : raw;
			const bool vertex = id.se == 101730 && id.ae == 109050 && id.vr == 0x1372A90;
			if (!vertex && !(id.se == 101731 && id.ae == 109051 && id.vr == 0x1372B00))
				throw std::runtime_error("Unexpected native Utility technique relocation");
			// Native depth and clamped-shadow stage pairs differ from their raw techniques.
			if (raw == 0x203B || raw == 0x2001)
				return 0x2000;
			if (raw == 0xC03B)
				return vertex ? 0xC000 : 0x2000;
			if (raw == 0xC0BB)
				return vertex ? 0xC09B : 0xC083;
			return raw;
		}
	};
}

namespace RE
{
	class BSShader
	{
	public:
		enum class Type
		{
			Lighting,
			Utility
		};
		struct
		{
			Type value = Type::Lighting;
			Type get() const { return value; }
		} shaderType;
		struct Pixel
		{
			uint32_t id = 1;
		};
		std::vector<Pixel*> pixelShaders;
	};
	struct BSLightingShader
	{
		static inline volatile bool addressLibraryAvailable = false;
		static uint32_t GetVertexTechnique(uint32_t value)
		{
			if (!addressLibraryAvailable)
				throw std::runtime_error("Missing Lighting Address Library ID 101632");
			return value;
		}
		static uint32_t GetPixelTechnique(uint32_t value)
		{
			if (!addressLibraryAvailable)
				throw std::runtime_error("Missing Lighting Address Library ID 101633");
			return value;
		}
	};
	class BSRenderPass;
	struct BSShaderProperty
	{
		enum class EShaderPropertyFlag
		{
			kMultiTextureLandscape
		};
		struct Flags
		{
			uint64_t value = 1;
			bool all(EShaderPropertyFlag) const { return value & 1; }
			uint64_t underlying() const { return value; }
		} flags;
		const void* GetRTTI() const { return nullptr; }
		struct RenderPassArray
		{
			BSRenderPass* head = nullptr;
		};
	};
	struct BSLightingShaderProperty : BSShaderProperty
	{
		RenderPassArray renderPassList, arrayQueue[3], shadowMapOrMaskPasses, occlusionPasses, volumetricShadowUtilityPasses;
		BSRenderPass* depthPass = nullptr;
	};
	struct BSGeometry
	{
		struct
		{
			std::shared_ptr<BSShaderProperty> shaderProperty;
		} data;
		const auto& GetGeometryRuntimeData() const { return data; }
	};
	class BSRenderPass
	{
	public:
		BSShader* shader = nullptr;
		BSShaderProperty* shaderProperty = nullptr;
		BSGeometry* geometry = nullptr;
		uint32_t passEnum = 0;
		BSRenderPass* next = nullptr;
	};
}
namespace SIE
{
	struct ShaderCache
	{
		static constexpr uint32_t LightingTechniqueStart = 0x4800002D;
		enum class LightingShaderFlags : uint32_t
		{
			Deferred = 1u << 31
		};
		enum class UtilityShaderFlags : uint32_t
		{
			RenderDepth = 1 << 13,
			RenderShadowmap = 1 << 14,
			AlphaTest = 1 << 7
		};
		enum class PixelShaderLookup
		{
			Compile,
			Cached
		};
		enum class VertexShaderLookup
		{
			Compile
		};
		static uint32_t GetCharacterCategoryFlag(RE::BSShader::Type) { return 1 << 5; }
	};
}
namespace globals
{
	struct ShaderCache
	{
		bool vertexReady = true, pixelReady = true;
		std::set<uint32_t> missingVertices, missingPixels;
		std::set<uint32_t> queuedVertices, queuedPixels;
		bool async = true;
		uint32_t reads = 0;
		uint64_t revision = 0;
		bool IsAsync() const { return async; }
		uint64_t GetGraphicsShaderRevision() const { return revision; }
		bool GetVertexShaderIfCached(const RE::BSShader&, uint32_t descriptor)
		{
			++reads;
			return vertexReady && !missingVertices.contains(descriptor);
		}
		bool GetVertexShader(const RE::BSShader& shader, uint32_t descriptor, SIE::ShaderCache::VertexShaderLookup)
		{
			queuedVertices.insert(descriptor);
			return GetVertexShaderIfCached(shader, descriptor);
		}
		bool GetPixelShader(const RE::BSShader&, uint32_t descriptor, SIE::ShaderCache::PixelShaderLookup lookup)
		{
			++reads;
			if (lookup == SIE::ShaderCache::PixelShaderLookup::Compile)
				queuedPixels.insert(descriptor);
			return pixelReady && !missingPixels.contains(descriptor);
		}
	};
	struct State
	{
		RE::BSShader* currentShader = nullptr;
		uint32_t currentVertexDescriptor = 1, currentPixelDescriptor = 1;
		void ModifyShaderLookup(const RE::BSShader&, uint32_t&, uint32_t& pixel, bool deferred)
		{
			if (deferred)
				pixel |= uint32_t(SIE::ShaderCache::LightingShaderFlags::Deferred);
		}
	};
	inline ShaderCache cache;
	inline ShaderCache* shaderCache = &cache;
	inline State stateValue;
	inline State* state = &stateValue;
	namespace rtti
	{
		inline struct
		{
			const void* get() const { return nullptr; }
		} BSLightingShaderPropertyRTTI;
	}
}
namespace TerrainTessellationDecals
{
	inline std::set<RE::BSGeometry*> protectedGeometry;
	bool IsProtected(RE::BSGeometry* geometry) { return protectedGeometry.contains(geometry); }
}
namespace logger
{
	template <class... T>
	void warn(T&&...)
	{}
}
struct TerrainTessellationCache
{
	struct Cell
	{};
	struct Quad
	{
		std::shared_ptr<Cell> cell;
		std::shared_ptr<RE::BSGeometry> geometry;
		struct Point
		{
			float x = 0, y = 0;
		} modelMinimum, modelMaximum, worldOrigin;
	};
	std::array<std::shared_ptr<const Quad>, 4> quads{};
	bool complete = true;
	auto FindCell(const Quad&) const { return complete ? quads : decltype(quads){}; }
};
class TerrainTessellationPipelines
{
public:
	bool ready = true, fail = false;
	uint32_t requests = 0;
	std::set<std::tuple<uint32_t, bool, uint32_t>> missing;
	std::set<std::tuple<uint32_t, bool, bool>> missingVariants;
	bool Get(const RE::BSShader&, uint32_t descriptor, bool offsetDepth, bool footprints, bool, uint32_t mode, bool material)
	{
		++requests;
		if (fail)
			throw std::runtime_error("Preparation failure");
		return ready && !missing.contains({ descriptor, offsetDepth, mode }) && !missingVariants.contains({ descriptor, footprints, material });
	}
};

#include "terrain_tessellation_borders_under_test.h"

namespace
{
	void Require(bool value, const char* message)
	{
		if (!value)
			throw std::runtime_error(message);
	}
	struct Fixture
	{
		TerrainTessellationCache cache;
		TerrainTessellationPipelines pipelines;
		TerrainTessellationBorders borders;
		RE::BSShader shader;
		RE::BSShader::Pixel pixel;
		std::array<RE::BSRenderPass, 4> passes;
		std::array<std::shared_ptr<RE::BSLightingShaderProperty>, 4> properties;
		uint64_t frame = 0;
		Fixture()
		{
			REL::nativeTechniqueCalls = 0;
			globals::cache = {};
			globals::stateValue = {};
			globals::state->currentShader = &shader;
			TerrainTessellationDecals::protectedGeometry.clear();
			shader.pixelShaders.push_back(&pixel);
			auto cell = std::make_shared<TerrainTessellationCache::Cell>();
			for (size_t index = 0; index < 4; ++index) {
				auto quad = std::make_shared<TerrainTessellationCache::Quad>();
				quad->cell = cell;
				quad->geometry = std::make_shared<RE::BSGeometry>();
				quad->modelMinimum = { float(index & 1) * 2048 - 2048, float(index >> 1) * 2048 - 2048 };
				quad->modelMaximum = { quad->modelMinimum.x + 2048, quad->modelMinimum.y + 2048 };
				properties[index] = std::make_shared<RE::BSLightingShaderProperty>();
				quad->geometry->data.shaderProperty = properties[index];
				passes[index] = { &shader, properties[index].get(), quad->geometry.get(), SIE::ShaderCache::LightingTechniqueStart + 1 };
				properties[index]->renderPassList.head = &passes[index];
				cache.quads[index] = quad;
			}
		}
		void Next(bool enabled = true, float range = 0, uint32_t culling = 1, bool prepare = false) { borders.BeginFrame(enabled, ++frame, culling, -1000, -1000, range, prepare); }
		bool Shared(size_t index = 0) { return borders.Shared(*cache.quads[index], passes[index], cache, pipelines); }
		void Join()
		{
			Next();
			Require(!Shared(), "First-frame preparation must retain protected borders");
			Next();
			Require(Shared(), "A complete compatible cell must join");
		}
	};
}

int main()
try {
	using enum RE::BSShader::Type;
	for (const auto& [type, raw, vertex, pixel] : { std::tuple{ Lighting, 0x13006009u, 0x13000001u, 0x13006009u },
			 std::tuple{ Utility, 0x203Bu, 0x2000u, 0x2000u }, std::tuple{ Utility, 0xC03Bu, 0xC000u, 0x2000u },
			 std::tuple{ Utility, 0xC0BBu, 0xC09Bu, 0xC083u } }) {
		Fixture test;
		test.shader.shaderType.value = type;
		for (auto& pass : test.passes)
			pass.passEnum = (type == Lighting ? SIE::ShaderCache::LightingTechniqueStart : 0x2B) + raw;
		globals::state->currentVertexDescriptor = vertex;
		globals::state->currentPixelDescriptor = test.pixel.id = pixel;
		test.Next(false);
		Require(!test.Shared() && REL::nativeTechniqueCalls == 0, "Disabled borders must not resolve native techniques");
		test.Join();
		const auto requests = test.pipelines.requests, reads = globals::cache.reads;
		test.Next();
		for (size_t index = 0; index < 4; ++index)
			Require(test.Shared(index), "Normalized native passes must share one cell decision");
		Require(requests == test.pipelines.requests && reads == globals::cache.reads, "Stable normalized stages must reuse shader readiness");
		globals::cache.missingVertices.insert(vertex);
		++globals::cache.revision;
		test.Next();
		Require(!test.Shared(), "Normalized native vertices must be checked before joining");
		globals::cache.missingVertices.clear();
		globals::cache.missingPixels.insert(pixel);
		test.Next();
		Require(!test.Shared(), "Normalized native pixels must be checked independently");
		globals::cache.missingPixels.clear();
		test.Next();
		Require(test.Shared(), "Normalized native stages must recover when both are ready");
	}
	{
		Fixture test;
		test.Next(false);
		Require(!test.Shared() && test.pipelines.requests == 0 && globals::cache.reads == 0, "Disabled borders must not prepare shaders");
		test.Next();
		Require(!test.Shared(), "New cells must retire previous footprint history before joining");
		test.Next();
		Require(test.Shared(), "Complete compatible cell must join");
		const auto requests = test.pipelines.requests, reads = globals::cache.reads;
		for (size_t index = 0; index < 4; ++index) Require(test.Shared(index), "Every sibling must use the same prepared plan");
		Require(requests == test.pipelines.requests && reads == globals::cache.reads, "Sibling and repeated passes must reuse preparation");
		test.Next();
		Require(test.Shared() && requests == test.pipelines.requests && reads == globals::cache.reads, "Stable shader readiness must survive frame boundaries without shader cache locks or requests");
		test.pipelines.missing.insert({ 2, false, 1 });
		test.Next();
		Require(test.Shared(), "Unrelated missing shaders must retain an already-ready shared surface");
		test.pipelines.missing.clear();
		Require(test.Shared(3), "Unrelated publication must not change the frozen cell plan");
		test.Next();
		Require(test.Shared() && requests == test.pipelines.requests, "Complete cached bundles must recover without repeated requests");
		test.Next(false);
		Require(!test.Shared() && requests == test.pipelines.requests, "Disabling must retire shared coverage without work");
	}
	{
		Fixture test;
		test.pipelines.ready = false;
		test.Next();
		Require(!test.Shared(), "Missing domain/hull bundle must retain protected borders");
		test.pipelines.ready = true;
		Require(!test.Shared(3), "Mid-frame shader readiness must not split siblings");
		test.Next();
		Require(test.Shared(2), "Published complete shaders must allow joining at the next frame");
		globals::cache.pixelReady = false;
		++globals::cache.revision;
		test.Next();
		Require(!test.Shared(), "An unavailable ordinary pixel shader must prevent joining");
	}
	for (int rejection = 0; rejection < 7; ++rejection) {
		Fixture test;
		test.Join();
		const auto requests = test.pipelines.requests;
		if (rejection == 0)
			test.cache.complete = false;
		if (rejection == 1)
			TerrainTessellationDecals::protectedGeometry.insert(test.cache.quads[3]->geometry.get());
		if (rejection == 2)
			test.properties[3]->flags.value = 3;
		if (rejection == 3)
			test.properties[3]->renderPassList.head = nullptr;
		if (rejection == 4)
			test.passes[3].next = &test.passes[3];
		if (rejection == 5)
			globals::state->currentVertexDescriptor = 2;
		if (rejection == 6)
			globals::state->currentPixelDescriptor = 2;
		test.Next();
		Require(!test.Shared(), "Incomplete, protected, incompatible or cyclic cell must retain native borders");
		if (rejection < 3)
			Require(test.pipelines.requests == requests, "Cheap whole-cell rejection must precede shader preparation");
	}
	for (int changedIdentity = 0; changedIdentity < 4; ++changedIdentity) {
		Fixture test;
		test.shader.shaderType.value = Utility;
		for (auto& pass : test.passes)
			pass.passEnum = 0xC066;
		globals::state->currentVertexDescriptor = 0xC000;
		globals::state->currentPixelDescriptor = test.pixel.id = 0x2000;
		auto ownedPass = test.passes[0];
		ownedPass.next = nullptr;
		test.Next();
		Require(!test.borders.Shared(*test.cache.quads[0], ownedPass, test.cache, test.pipelines), "Owned shadow passes must retain the compatibility warmup");
		test.Next();
		Require(test.borders.Shared(*test.cache.quads[0], ownedPass, test.cache, test.pipelines), "An equivalent owned shadow pass must join without original pointer identity");
		const auto requests = test.pipelines.requests, reads = globals::cache.reads;
		for (size_t index = 1; index < 4; ++index)
			Require(test.Shared(index), "Original sibling passes must share the copied-pass decision");
		Require(requests == test.pipelines.requests && reads == globals::cache.reads, "Copied passes must reuse existing shader preparation");
		RE::BSShader otherShader;
		otherShader.shaderType.value = Utility;
		RE::BSLightingShaderProperty otherProperty;
		RE::BSGeometry otherGeometry;
		if (changedIdentity == 0) {
			ownedPass.shader = &otherShader;
			globals::state->currentShader = &otherShader;
		}
		if (changedIdentity == 1)
			ownedPass.shaderProperty = &otherProperty;
		if (changedIdentity == 2)
			ownedPass.geometry = &otherGeometry;
		if (changedIdentity == 3) {
			ownedPass.passEnum = 0xC0E6;
			globals::state->currentVertexDescriptor = 0xC09B;
			globals::state->currentPixelDescriptor = 0xC083;
		}
		test.Next();
		Require(!test.borders.Shared(*test.cache.quads[0], ownedPass, test.cache, test.pipelines), "A different shader, property, geometry or technique must retain protected borders");
		Require(!test.Shared(3), "An incompatible copied pass must freeze protection for all siblings");
	}
	for (const auto descriptor : { 1u, 1u | uint32_t(SIE::ShaderCache::LightingShaderFlags::Deferred) }) {
		Fixture test;
		test.Join();
		globals::cache.missingPixels.insert(descriptor);
		++globals::cache.revision;
		test.Next();
		Require(!test.Shared(), "Both forward and deferred pixel variants must be ready");
	}
	{
		Fixture test;
		test.Join();
		test.Next();
		auto decalPass = test.passes[0];
		RE::BSGeometry decal;
		decalPass.geometry = &decal;
		Require(!test.borders.Shared(*test.cache.quads[0], decalPass, test.cache, test.pipelines),
			"A decal admitted before terrain must freeze native borders");
		Require(!test.Shared(3), "Later sibling terrain must retain the decal-first cell decision");
		test.Next();
		Require(!test.Shared(), "A decal-first cell must retire footprint history before rejoining");
		test.Next();
		Require(test.Shared(), "Decal-first cells must recover after their compatibility warmup");
	}
	for (int missingStage = 0; missingStage < 4; ++missingStage) {
		Fixture test;
		test.Join();
		RE::BSShader utility;
		utility.shaderType.value = RE::BSShader::Type::Utility;
		const uint32_t descriptor = uint32_t(SIE::ShaderCache::UtilityShaderFlags::RenderDepth);
		RE::BSRenderPass depth{ &utility, test.properties[3].get(), test.cache.quads[3]->geometry.get(), 0x2066 };
		test.properties[3]->depthPass = &depth;
		if (missingStage == 0)
			globals::cache.missingVertices.insert(descriptor);
		else
			test.pipelines.missing.insert({ descriptor, missingStage == 2, missingStage == 3 ? 1u : 0u });
		test.Next();
		Require(!test.Shared(), "Sibling depth passes require native vertices and ordinary, offset and culled terrain bundles");
		globals::cache.missingVertices.clear();
		test.pipelines.missing.clear();
		test.Next();
		Require(test.Shared(), "Completed depth-only passes must join without a pixel shader");
		RE::BSShader::Pixel nativeDepthPixel{ descriptor };
		utility.pixelShaders.push_back(&nativeDepthPixel);
		globals::cache.missingPixels.insert(descriptor);
		++globals::cache.revision;
		test.Next();
		Require(!test.Shared(), "A native depth pixel shader requires its matching replacement");
		utility.pixelShaders.clear();
		depth.passEnum |= uint32_t(SIE::ShaderCache::UtilityShaderFlags::AlphaTest);
		globals::cache.pixelReady = false;
		test.Next();
		Require(!test.Shared(), "Alpha-tested depth passes always require a matching pixel shader");
	}
	{
		Fixture test;
		test.Join();
		test.pipelines.missing.insert({ 1, false, 2 });
		test.Next(true, 0, 2);
		Require(!test.Shared(), "Changing culling mode must revalidate cached terrain bundles");
		test.pipelines.missing.clear();
		test.Next(true, 0, 2);
		Require(test.Shared(), "New culling mode must recover when its bundle is ready");
	}
	{
		Fixture test, other;
		globals::state->currentShader = &test.shader;
		test.Next();
		Require(!test.Shared(), "New cell must warm before joining");
		test.Next();
		Require(test.Shared(), "Prepared cell must join before testing unrelated failure");
		for (auto& pass : other.passes) ++pass.passEnum;
		globals::state->currentShader = &other.shader;
		globals::state->currentVertexDescriptor = globals::state->currentPixelDescriptor = 2;
		test.pipelines.fail = true;
		Require(!test.borders.Shared(*other.cache.quads[0], other.passes[0], other.cache, test.pipelines), "Failed preparation must retain protected borders");
		Require(test.Shared(3), "An unrelated preparation failure must not split an already joined cell mid-frame");
		test.Next();
		Require(!test.Shared(), "Preparation failure must close borders at the next frame boundary");
		test.Next(false, 0, 1, true);
		test.pipelines.fail = false;
		globals::state->currentShader = &test.shader;
		globals::state->currentVertexDescriptor = globals::state->currentPixelDescriptor = 1;
		test.Join();
	}
	{
		Fixture test;
		test.Next();
		Require(!test.Shared(), "First-frame cell preparation must retain protected borders");
		TerrainTessellationDecals::protectedGeometry.insert(test.cache.quads[2]->geometry.get());
		test.Next();
		Require(!test.Shared(), "A newly protected sibling must close every internal border");
		TerrainTessellationDecals::protectedGeometry.clear();
		test.Next();
		Require(!test.Shared(), "Removing decals must retire previous-frame footprint parameters first");
		test.Next();
		Require(test.Shared(), "Decal-free cells must recover without toggling the feature");
	}
	{
		Fixture test;
		test.Join();
		test.Next(true, 100);
		Require(!test.Shared(), "Missing range coverage must retain border protection");
	}
	for (bool footprints : { false, true })
		for (bool material : { false, true }) {
			Fixture test;
			const auto ready = [&](size_t index) {
				return test.borders.Ready(*test.cache.quads[index], &test.passes[index], test.pipelines, footprints, material);
			};
			test.Next(false);
			Require(ready(0) && test.pipelines.requests == 0, "Inactive preparation must not inspect native passes or shaders");
			test.Next(false, 0, 1, true);
			if (footprints || material) {
				Require(test.borders.Ready(*test.cache.quads[0], &test.passes[0], test.pipelines, false, false),
					"Base stages must prepare independently of surface variants");
				test.pipelines.missingVariants.insert({ 1, footprints, material });
				Require(!ready(0), "A footprint or material variant must not reuse base-stage readiness");
				test.pipelines.missingVariants.clear();
				test.Next(false, 0, 1, true);
			}
			Require(ready(0), "Async chunks must prepare even with shared borders disabled");
			const auto requests = test.pipelines.requests;
			RE::BSShader utility;
			utility.shaderType.value = Utility;
			RE::BSRenderPass shadow{ &utility, test.properties[1].get(), test.cache.quads[1]->geometry.get(), 0xC066 };
			test.properties[1]->shadowMapOrMaskPasses.head = &shadow;
			test.pipelines.missingVariants.insert({ 0xC000, footprints, material });
			Require(!ready(1), "A missing shadow bundle must prevent this chunk's first colour draw");
			Require(ready(0) && test.pipelines.requests > requests, "One chunk's missing shadow must not disable ready chunks");
			test.pipelines.missingVariants.clear();
			Require(!ready(1), "Same-frame completion must not mix native and displaced chunk passes");
			test.Next(false, 0, 1, true);
			Require(ready(1), "Complete shadow stages must admit their chunk at the next frame");
			const auto stableRequests = test.pipelines.requests;
			test.Next(false, 0, 1, true);
			Require(ready(0) && ready(1) && test.pipelines.requests == stableRequests, "Warm preparation must reuse shader readiness");
			globals::state->currentVertexDescriptor = 99;
			Require(!ready(0), "Unmatched current descriptors must reject admission before drawing");
			globals::state->currentVertexDescriptor = 1;
			Require(test.borders.Ready(*test.cache.quads[0], nullptr, test.pipelines, footprints, material),
				"A decal-first admission must prepare the owning terrain's passes");
			shadow.next = &shadow;
			test.Next(false, 0, 1, true);
			Require(!ready(1) && ready(0), "A cyclic pass list must fail closed locally");
		}
	{
		Fixture test;
		test.Next(false, 0, 0, true);
		globals::cache.missingPixels = { 1, 1u | uint32_t(SIE::ShaderCache::LightingShaderFlags::Deferred) };
		globals::cache.missingVertices = { 1 };
		Require(!test.borders.Ready(*test.cache.quads[0], &test.passes[0], test.pipelines, false, false),
			"Missing ordinary shaders must retain native terrain");
		Require(globals::cache.queuedVertices == globals::cache.missingVertices && globals::cache.queuedPixels == globals::cache.missingPixels,
			"Preflight must queue unseen ordinary dependencies instead of waiting indefinitely");
		globals::cache.missingVertices.clear();
		globals::cache.missingPixels.clear();
		test.Next(false, 0, 0, true);
		Require(test.borders.Ready(*test.cache.quads[0], &test.passes[0], test.pipelines, false, false),
			"A chunk must recover after its ordinary dependencies compile");
	}
	std::puts("Terrain preparation: local fallback, complete passes, shared borders and cached readiness passed.");
	return 0;
} catch (const std::exception& error) {
	std::fprintf(stderr, "%s\n", error.what());
	return 1;
}
