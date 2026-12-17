#include "Features/TerrainTessellation/TerrainTessellationSurface.h"
#include "Utils/Finite.h"

#include <atomic>
#include <bit>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

using HRESULT = int32_t;
constexpr HRESULT DXGI_ERROR_DEVICE_REMOVED = -2, DXGI_ERROR_DEVICE_RESET = -3, DXGI_ERROR_DEVICE_HUNG = -4;
constexpr bool SUCCEEDED(HRESULT result) { return result >= 0; }
constexpr uint32_t D3D11_BIND_VERTEX_BUFFER = 1, D3D11_BIND_INDEX_BUFFER = 2, D3D11_BIND_SHADER_RESOURCE = 4;
constexpr uint32_t D3D11_USAGE_IMMUTABLE = 1, DXGI_FORMAT_R32G32B32A32_FLOAT = 2, DXGI_FORMAT_R32G32_FLOAT = 3;
struct D3D11_BUFFER_DESC
{
	uint32_t ByteWidth{}, Usage{}, BindFlags{};
};
struct D3D11_TEXTURE2D_DESC
{
	uint32_t Width{}, Height{}, MipLevels{}, ArraySize{}, Format{};
	struct
	{
		uint32_t Count{}, Quality{};
	} SampleDesc;
	uint32_t Usage{}, BindFlags{};
};
struct D3D11_SUBRESOURCE_DATA
{
	const void* pSysMem{};
	uint32_t SysMemPitch{};
};
struct Reference
{
	std::atomic_int references{ 1 };
	virtual ~Reference() = default;
	void AddRef() { ++references; }
	void Release()
	{
		if (--references == 0)
			delete this;
	}
};
struct ID3D11Buffer : Reference
{
	D3D11_BUFFER_DESC descriptor;
	void GetDesc(D3D11_BUFFER_DESC* result) { *result = descriptor; }
};
struct ID3D11Texture2D : Reference
{};
struct ID3D11ShaderResourceView : Reference
{};
struct ID3D11Device : Reference
{
	std::atomic_uint textures{}, buffers{}, views{};
	std::atomic<HRESULT> result{};
	std::mutex mutex;
	std::condition_variable condition;
	D3D11_TEXTURE2D_DESC uploadedDescription{};
	uint32_t uploadedPitch{};
	std::vector<std::byte> uploadedHeights, uploadedBounds;
	bool pause{}, entered{};
	HRESULT CreateBuffer(const D3D11_BUFFER_DESC* descriptor, const D3D11_SUBRESOURCE_DATA*, ID3D11Buffer** output)
	{
		++buffers;
		if (result < 0)
			return result;
		*output = new ID3D11Buffer;
		(*output)->descriptor = *descriptor;
		return 0;
	}
	HRESULT CreateTexture2D(const D3D11_TEXTURE2D_DESC* descriptor, const D3D11_SUBRESOURCE_DATA* data, ID3D11Texture2D** output)
	{
		++textures;
		{
			std::unique_lock lock(mutex);
			if (descriptor->Format == DXGI_FORMAT_R32G32B32A32_FLOAT) {
				uploadedDescription = *descriptor;
				uploadedPitch = data->SysMemPitch;
			}
			auto& bytes = descriptor->Format == DXGI_FORMAT_R32G32_FLOAT ? uploadedBounds : uploadedHeights;
			bytes.resize(static_cast<size_t>(data->SysMemPitch) * descriptor->Height);
			std::memcpy(bytes.data(), data->pSysMem, bytes.size());
			const bool waitForResume = pause && !entered;
			entered = true;
			condition.notify_all();
			if (waitForResume)
				condition.wait(lock, [&] { return !pause; });
		}
		if (result < 0)
			return result;
		*output = new ID3D11Texture2D;
		return 0;
	}
	HRESULT CreateShaderResourceView(ID3D11Texture2D*, const void*, ID3D11ShaderResourceView** output)
	{
		++views;
		if (result < 0)
			return result;
		*output = new ID3D11ShaderResourceView;
		return 0;
	}
};
namespace winrt
{
	template <class T>
	class com_ptr
	{
	public:
		com_ptr() = default;
		com_ptr(const com_ptr& other) { copy_from(other.value); }
		com_ptr(com_ptr&& other) noexcept : value(std::exchange(other.value, nullptr)) {}
		~com_ptr() { release(); }
		com_ptr& operator=(com_ptr other) noexcept
		{
			std::swap(value, other.value);
			return *this;
		}
		com_ptr& operator=(std::nullptr_t)
		{
			release();
			return *this;
		}
		void copy_from(T* pointer)
		{
			if (pointer)
				pointer->AddRef();
			release();
			value = pointer;
		}
		T* get() const { return value; }
		T** put()
		{
			release();
			return &value;
		}
		T* operator->() const { return value; }
		explicit operator bool() const { return value != nullptr; }

	private:
		void release()
		{
			if (auto* previous = std::exchange(value, nullptr))
				previous->Release();
		}
		T* value{};
	};
}
namespace Util
{
	inline std::atomic_uint resourceNames{};
	template <class T>
	void SetResourceName(T*, const char*)
	{
		++resourceNames;
	}
}
namespace logger
{
	inline bool throwOnError{};
	inline void error(const char*, const char*)
	{
		if (throwOnError)
			throw std::runtime_error("Unavailable logger");
	}
}
namespace REX::W32
{
	template <class T>
	T* AsReal(T* value)
	{
		return value;
	}
}
namespace SKSE::stl
{
	template <class F>
	struct scope_exit
	{
		F callback;
		explicit scope_exit(F value) : callback(std::move(value)) {}
		~scope_exit() { callback(); }
	};
}
namespace RE
{
	struct NiPoint2
	{
		float x{}, y{};
	};
	struct NiPoint3
	{
		float x{}, y{}, z{};
	};
	struct NiTransform
	{
		struct
		{
			float entry[3][3]{ { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
		} rotate;
		NiPoint3 translate;
		float scale{ 1 };
	};
	struct NiBound
	{
		NiPoint3 center;
		float radius{ 1000 };
	};
	template <class T>
	class NiPointer
	{
	public:
		NiPointer() = default;
		NiPointer(const NiPointer& other) { reset(other.value); }
		NiPointer(NiPointer&& other) noexcept : value(std::exchange(other.value, nullptr)) {}
		~NiPointer() { reset(nullptr); }
		NiPointer& operator=(NiPointer other) noexcept
		{
			std::swap(value, other.value);
			return *this;
		}
		void reset(T* pointer)
		{
			if (pointer)
				++pointer->references;
			if (value)
				--value->references;
			value = pointer;
		}
		T* get() const { return value; }
		T* operator->() const { return value; }
		T& operator*() const { return *value; }
		explicit operator bool() const { return value != nullptr; }

	private:
		T* value{};
	};
	namespace BSGraphics
	{
		struct Vertex
		{
			enum Flag
			{
				VF_VERTEX,
				VF_UV,
				VF_NORMAL,
				VF_TANGENT,
				VF_COLORS,
				VF_LANDDATA,
				VF_SKINNED,
				VF_INSTANCEDATA
			};
			enum Attribute
			{
				VA_TEXCOORD0,
				VA_NORMAL,
				VA_BINORMAL,
				VA_COLOR,
				VA_LANDDATA
			};
		};
		struct VertexDesc
		{
			uint64_t bits{ 10 | (63ull << 32) };
			bool HasFlag(Vertex::Flag flag) const { return (bits & (1ull << (32 + flag))) != 0; }
			uint32_t GetAttributeOffset(Vertex::Attribute attribute) const { return 16 + 4 * attribute; }
		};
		struct TriShape
		{
			uint8_t* rawVertexData{};
			uint16_t* rawIndexData{};
			ID3D11Buffer* vertexBuffer{};
			ID3D11Buffer* indexBuffer{};
			VertexDesc vertexDesc;
		};
	}
	class BSGeometry;
	class BSTriShape;
	class NiNode;
	struct NiAVObject
	{
		std::atomic_uint references{};
		NiNode* parent{};
		uint32_t refreshes{};
		virtual BSGeometry* AsGeometry() { return nullptr; }
	};
	inline const auto frameThread = std::this_thread::get_id();
	inline std::atomic_uint workerBoundsReads{};
	class BSGeometry : public NiAVObject
	{
	public:
		struct VR_MODEL_BOUND_BOX
		{
			NiPoint3 center, halfExtents{ 10, 10, 10 };
		} box;
		struct ModelData
		{
			NiBound modelBound;
		} model;
		struct RuntimeData
		{
			BSGraphics::TriShape* rendererData{};
			BSGraphics::VertexDesc vertexDesc;
		} runtime;
		NiTransform world;
		BSGeometry* AsGeometry() override { return this; }
		virtual BSTriShape* AsTriShape() { return nullptr; }
		RuntimeData& GetGeometryRuntimeData() { return runtime; }
		const RuntimeData& GetGeometryRuntimeData() const { return runtime; }
		ModelData& GetModelData()
		{
			if (std::this_thread::get_id() != frameThread)
				++workerBoundsReads;
			return model;
		}
		VR_MODEL_BOUND_BOX* GetVRModelBoundBox()
		{
			if (std::this_thread::get_id() != frameThread)
				++workerBoundsReads;
			return &box;
		}
	};
	class BSTriShape : public BSGeometry
	{
	public:
		struct Counts
		{
			uint32_t vertexCount{ 289 }, triangleCount{ 512 };
		} counts;
		BSTriShape* AsTriShape() override { return this; }
		const Counts& GetTrishapeRuntimeData() const { return counts; }
	};
	class NiNode : public NiAVObject
	{
	public:
		std::vector<NiAVObject*> children;
		const auto& GetChildren() const { return children; }
	};
	class TESObjectLAND;
	struct TESObjectCELL
	{
		bool attached{ true };
		struct
		{
			TESObjectLAND* cellLand{};
		} runtime;
		bool IsExteriorCell() const { return true; }
		bool IsAttached() const { return attached; }
		auto& GetRuntimeData() { return runtime; }
	};
	class TESObjectLAND
	{
	public:
		struct LoadedLandData
		{
			std::array<std::array<float, 289>, 4> heights;
			std::array<NiNode*, 4> mesh{};
		};
		LoadedLandData* loadedData{};
		TESObjectCELL* parentCell{};
	};
	struct Grid
	{
		uint32_t length{ 1 };
		TESObjectCELL* cells{};
		bool land3DAttached{ true };
		TESObjectCELL* GetCell(uint32_t, uint32_t) { return cells; }
	};
	struct TES
	{
		Grid* gridCells{};
	};
}
namespace globals::game
{
	inline RE::TES* tes{};
}
class TerrainTessellationBounds
{
public:
	using Lease = std::shared_ptr<int>;
	inline static bool valid{ true };
	bool Acquire(RE::BSGeometry&, const RE::NiPoint3&, const RE::NiPoint3&, std::vector<Lease>& leases)
	{
		leases.push_back(std::make_shared<int>(1));
		return valid;
	}
	static bool Validate(RE::BSGeometry&, const std::vector<Lease>&) { return valid; }
	static void RefreshWorldBounds(RE::NiAVObject& geometry) { ++geometry.refreshes; }
	void Prune() {}
};

#include "terrain_tessellation_cache_under_test.h"

namespace
{
	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}
	struct Fixture
	{
		ID3D11Device device;
		RE::TESObjectLAND land;
		RE::TESObjectLAND::LoadedLandData loaded;
		RE::TESObjectCELL cell;
		RE::Grid grid;
		RE::TES tes;
		std::array<RE::NiNode, 4> nodes;
		std::array<RE::BSTriShape, 4> shapes;
		std::array<RE::BSGraphics::TriShape, 4> renderers;
		std::array<std::array<uint8_t, 289 * 40>, 4> vertices{};
		std::array<ID3D11Buffer, 4> vertexBuffers;
		ID3D11Buffer indexBuffer;
		TerrainTessellationCache cache;
		Fixture()
		{
			using namespace TerrainTessellationSurface;
			land.loadedData = &loaded;
			land.parentCell = &cell;
			cell.runtime.cellLand = &land;
			grid.cells = &cell;
			tes.gridCells = &grid;
			globals::game::tes = &tes;
			indexBuffer.descriptor = { NativeIndexCount * 2, 0, D3D11_BIND_INDEX_BUFFER };
			for (uint32_t quad = 0; quad < 4; ++quad) {
				loaded.mesh[quad] = &nodes[quad];
				nodes[quad].children = { &shapes[quad] };
				shapes[quad].parent = &nodes[quad];
				shapes[quad].runtime.rendererData = &renderers[quad];
				renderers[quad].rawVertexData = vertices[quad].data();
				vertexBuffers[quad].descriptor = { VertexCount * VertexStride, 0, D3D11_BIND_VERTEX_BUFFER };
				renderers[quad].vertexBuffer = &vertexBuffers[quad];
				renderers[quad].indexBuffer = &indexBuffer;
				for (uint32_t y = 0; y < QuadDimension; ++y)
					for (uint32_t x = 0; x < QuadDimension; ++x) {
						const uint32_t globalX = (quad & 1) * 16 + x, globalY = (quad >> 1) * 16 + y;
						const float height = static_cast<float>((globalX + globalY) % 5) * 40;
						loaded.heights[quad][y * QuadDimension + x] = height;
						const std::array position{ static_cast<float>(globalX) * Spacing - QuadSize, static_cast<float>(globalY) * Spacing - QuadSize, height };
						std::memcpy(vertices[quad].data() + (y * QuadDimension + x) * VertexStride, position.data(), sizeof(position));
					}
			}
			Require(cache.InitializeDevice(&device), "Initial graphics device must bind");
		}
		~Fixture()
		{
			cache.Clear();
			globals::game::tes = nullptr;
		}
	};
	void AttachedCellsWithoutGridFlag()
	{
		Fixture fixture;
		fixture.grid.land3DAttached = false;
		fixture.cache.Update(true);
		Require(fixture.cache.Find(&fixture.shapes[0]) != nullptr, "Attached terrain must seed even when the grid flag is clear");
		fixture.cache.Update(false);
		fixture.cache.Update(true);
		Require(fixture.cache.Find(&fixture.shapes[0]) != nullptr, "Re-enabling terrain must reseed attached cells without a grid flag");
		fixture.cell.attached = false;
		fixture.cache.Update(true);
		Require(!fixture.cache.Find(&fixture.shapes[0]), "Detached cells must still retire while the grid flag is clear");
	}
	void DelayedVertexData()
	{
		Fixture fixture;
		fixture.grid.land3DAttached = false;
		for (auto& renderer : fixture.renderers)
			renderer.rawVertexData = nullptr;
		fixture.cache.Update(true);
		Require(!fixture.cache.Find(&fixture.shapes[0]) && fixture.device.textures == 0,
			"Incomplete attached terrain must retain native rendering without uploads");
		for (uint32_t quad = 0; quad < 4; ++quad)
			fixture.renderers[quad].rawVertexData = fixture.vertices[quad].data();
		fixture.cache.Update(true);
		const auto ready = fixture.cache.Find(&fixture.shapes[0]);
		Require(ready != nullptr, "CPU vertex readiness must recapture without changing the renderer or GPU buffers");
		for (uint32_t frame = 0; frame < 100; ++frame)
			fixture.cache.Update(true);
		Require(fixture.cache.Find(&fixture.shapes[0]) == ready && fixture.device.textures == 2 &&
					fixture.device.buffers == 1 && fixture.device.views == 2,
			"Stable attached terrain must reuse its snapshots and GPU resources");
		std::array<uint16_t, TerrainTessellationSurface::NativeIndexCount> incompatibleIndices{};
		fixture.renderers[0].rawIndexData = incompatibleIndices.data();
		fixture.cache.Update(true);
		Require(!fixture.cache.Find(&fixture.shapes[0]) && fixture.cache.Find(&fixture.shapes[1]) != nullptr,
			"New CPU index data must revalidate topology without retiring compatible neighbors");
		fixture.renderers[0].rawIndexData = nullptr;
		fixture.cache.Update(true);
		Require(fixture.cache.Find(&fixture.shapes[0]) != nullptr, "Restored native index data must recover admission");
	}
	void MaterialBounds()
	{
		Fixture fixture;
		auto& cache = fixture.cache;
		cache.Update(true);
		const auto original = cache.Find(&fixture.shapes[0]);
		Require(original != nullptr, "Native material-bound baseline is unavailable");
		cache.Update(true, false, true);
		const auto displaced = cache.Find(&fixture.shapes[0]);
		Require(displaced && displaced != original &&
					displaced->heightBounds.minimum == original->heightBounds.minimum - TerrainTessellationLimits::MaximumMaterialOffset &&
					displaced->heightBounds.maximum == original->heightBounds.maximum + TerrainTessellationLimits::MaximumMaterialOffset,
			"Material mode must publish new expanded engine and shader bounds before admission");
		cache.Update(true, false, true);
		Require(cache.Find(&fixture.shapes[0]) == displaced, "Unchanged material mode rebuilt terrain resources");
		cache.Update(true);
		const auto restored = cache.Find(&fixture.shapes[0]);
		Require(restored && restored != displaced && restored->heightBounds.minimum == original->heightBounds.minimum &&
					restored->heightBounds.maximum == original->heightBounds.maximum,
			"Disabling material displacement must restore the ordinary bound generation");
	}

	void SnapshotLifetime()
	{
		Fixture fixture;
		auto& cache = fixture.cache;
		cache.Update(false);
		Require(fixture.device.textures == 0, "Disabled cache must not upload resources");
		cache.Update(true);
		auto first = cache.Find(&fixture.shapes[0]);
		auto neighbor = cache.Find(&fixture.shapes[1]);
		Require(first && neighbor && first->cell == neighbor->cell, "Four quads must share one height texture");
		const auto complete = cache.FindCell(*first);
		Require(std::ranges::all_of(complete, [](const auto& quad) { return bool(quad); }), "Published siblings must form one complete cell");
		Require(fixture.device.textures == 2 && fixture.device.buffers == 1 && fixture.device.views == 2, "Initial cell must upload once");
		const auto& description = fixture.device.uploadedDescription;
		Require(description.Format == DXGI_FORMAT_R32G32B32A32_FLOAT && description.Width == TextureDimension && description.Height == TextureDimension &&
					description.MipLevels == 1 && description.ArraySize == 1 && description.Usage == D3D11_USAGE_IMMUTABLE && description.BindFlags == D3D11_BIND_SHADER_RESOURCE,
			"All four smoothing channels must share one immutable RGBA height texture");
		const auto expectedTexture = BuildHeightTexture(first->cell->heights);
		Require(fixture.device.uploadedPitch == TextureDimension * sizeof(HeightChannels) && fixture.device.uploadedHeights.size() == sizeof(expectedTexture),
			"Height upload row pitch must include all smoothing channels");
		Require(std::memcmp(fixture.device.uploadedHeights.data(), expectedTexture.data(), sizeof(expectedTexture)) == 0,
			"The cache must upload the full raw and filtered texture including every mirrored apron");
		const auto expectedBounds = BuildPatchBounds(expectedTexture);
		Require(first->cell->patchBoundsView && fixture.device.uploadedBounds.size() == sizeof(expectedBounds) &&
					std::memcmp(fixture.device.uploadedBounds.data(), expectedBounds.data(), sizeof(expectedBounds)) == 0,
			"Patch culling must use the same immutable bounds as engine admission");
		const auto refreshes = fixture.shapes[0].refreshes;
		std::jthread loader([&] { cache.CaptureLand(&fixture.land); });
		loader.join();
		Require(cache.Find(&fixture.shapes[0]) == first, "Loader callbacks must preserve frame admission");
		cache.Update(true);
		Require(cache.Find(&fixture.shapes[0]) == first && fixture.device.textures == 2, "Identical capture must preserve temporal identity and GPU resources");
		Require(fixture.shapes[0].refreshes == refreshes, "Identical capture must not restore and re-expand bounds");
		Require(RE::workerBoundsReads == 0, "Loader capture must never read frame-owned culling bounds");
		ID3D11Buffer replacement;
		replacement.descriptor = fixture.vertexBuffers[0].descriptor;
		fixture.renderers[0].vertexBuffer = &replacement;
		cache.Update(true);
		auto replaced = cache.Find(&fixture.shapes[0]);
		Require(replaced && replaced != first && replaced->originalVertexBuffer == &replacement, "In-place native buffer changes must automatically recapture");
		Require(cache.Find(&fixture.shapes[1]) == neighbor, "One changed quad must preserve its unchanged neighbors");
		Require(!cache.FindCell(*replaced)[0], "Different capture generations must not join their borders");
		Require(fixture.vertexBuffers[0].references == 2, "Old snapshots must retain their captured native buffers");
		fixture.shapes[0].world.translate.z = 512;
		cache.Update(true);
		auto moved = cache.Find(&fixture.shapes[0]);
		Require(moved && moved != replaced && moved->worldOrigin.z == 512 && replaced->worldOrigin.z == 0, "Origin changes must publish a fresh immutable snapshot");
		Require(fixture.device.textures == 4, "Origin changes must reuse surface data");
		++fixture.renderers[2].vertexDesc.bits;
		cache.Update(true);
		Require(!cache.Find(&fixture.shapes[2]), "Renderer-only layout changes must invalidate cached geometry");
		--fixture.renderers[2].vertexDesc.bits;
		cache.Update(true);
		Require(cache.Find(&fixture.shapes[2]) != nullptr, "Restoring a renderer layout must automatically recapture");
		fixture.shapes[0].model.modelBound.radius = 123;
		cache.Update(true);
		Require(!cache.Find(&fixture.shapes[0]) && fixture.shapes[0].model.modelBound.radius == 123, "External culling edits must preserve their value and select native terrain");
		TerrainTessellationBounds::valid = false;
		cache.Update(true);
		Require(!cache.Find(&fixture.shapes[1]), "Changed ancestor bounds must revoke smooth admission");
		TerrainTessellationBounds::valid = true;
		fixture.cell.attached = false;
		cache.Update(true);
		Require(!cache.Find(&fixture.shapes[2]), "Cell detachment must retire even externally retained geometry");
		cache.Clear();
		Require(fixture.shapes[2].model.modelBound.radius == 1000, "Retirement must restore exact owned native bounds");
		moved.reset();
		replaced.reset();
	}
	void FailurePolicy()
	{
		Fixture fixture;
		ID3D11Device other;
		Require(fixture.cache.InitializeDevice(&fixture.device) && !fixture.cache.InitializeDevice(&other), "The bound device must be immutable");
		fixture.device.result = -1;
		logger::throwOnError = true;
		fixture.cache.Update(true);
		Require(fixture.cache.GetStatus().failed && !fixture.cache.IsEnabled(), "Resource failure must fail closed even if logging throws");
		fixture.device.result = 0;
		fixture.cache.Update(false);
		fixture.cache.Update(true);
		Require(fixture.cache.GetStatus().failed && fixture.device.textures == 1, "Temporary unavailability must not auto-retry failures");
		fixture.cache.Update(false, true);
		fixture.cache.Update(true);
		Require(fixture.cache.Find(&fixture.shapes[0]) != nullptr && fixture.device.textures == 3, "Explicit user retry must retain the initialized device");
		fixture.cache.Clear();
		fixture.device.result = DXGI_ERROR_DEVICE_REMOVED;
		fixture.cache.Update(true);
		fixture.device.result = 0;
		fixture.cache.Update(false, true);
		fixture.cache.Update(true);
		Require(fixture.cache.GetStatus().deviceRemoved && !fixture.cache.IsEnabled(), "User toggles must never clear device removal");
		logger::throwOnError = false;
	}
	void StaleCapture()
	{
		Fixture fixture;
		globals::game::tes = nullptr;
		fixture.cache.Update(true);
		fixture.device.pause = true;
		std::jthread loader([&] { fixture.cache.CaptureLand(&fixture.land); });
		{
			std::unique_lock lock(fixture.device.mutex);
			Require(fixture.device.condition.wait_for(lock, std::chrono::seconds(5), [&] { return fixture.device.entered; }), "Capture must reach the controlled upload");
		}
		fixture.cache.Clear();
		fixture.cache.Update(true);
		{
			const std::lock_guard lock(fixture.device.mutex);
			fixture.device.pause = false;
			fixture.device.condition.notify_all();
		}
		loader.join();
		Require(!fixture.cache.Find(&fixture.shapes[0]), "Completion from a retired epoch must not republish geometry");
		globals::game::tes = &fixture.tes;
		fixture.cache.Update(true);
		Require(fixture.cache.Find(&fixture.shapes[0]) != nullptr, "A new epoch must capture normally after stale work completes");
	}
	void NewestCaptureWins()
	{
		Fixture fixture;
		globals::game::tes = nullptr;
		fixture.cache.Update(true);
		fixture.device.pause = true;
		std::jthread loader([&] { fixture.cache.CaptureLand(&fixture.land); });
		{
			std::unique_lock lock(fixture.device.mutex);
			Require(fixture.device.condition.wait_for(lock, std::chrono::seconds(5), [&] { return fixture.device.entered; }), "First capture must reach its controlled upload");
		}
		for (uint32_t quad = 0; quad < 4; ++quad)
			for (uint32_t vertex = 0; vertex < 289; ++vertex) {
				fixture.loaded.heights[quad][vertex] += 100;
				std::memcpy(fixture.vertices[quad].data() + vertex * 40 + 8, &fixture.loaded.heights[quad][vertex], sizeof(float));
			}
		fixture.cache.CaptureLand(&fixture.land);
		globals::game::tes = &fixture.tes;
		fixture.cache.Update(true);
		auto newest = fixture.cache.Find(&fixture.shapes[0]);
		Require(newest && newest->cell->heights[0] == 100, "A newer completed capture must publish before old work finishes");
		{
			const std::lock_guard lock(fixture.device.mutex);
			fixture.device.pause = false;
			fixture.device.condition.notify_all();
		}
		loader.join();
		fixture.cache.Update(true);
		Require(fixture.cache.Find(&fixture.shapes[0]) == newest, "An older same-epoch completion must not replace the newest snapshot");
	}
}

int main()
{
	try {
		AttachedCellsWithoutGridFlag();
		DelayedVertexData();
		MaterialBounds();
		SnapshotLifetime();
		FailurePolicy();
		StaleCapture();
		NewestCaptureWins();
		std::puts("Terrain cache identity, resource ownership, invalidation, failures and stale captures passed");
		return 0;
	} catch (const std::exception& error) {
		std::fprintf(stderr, "%s\n", error.what());
		return 1;
	}
}
