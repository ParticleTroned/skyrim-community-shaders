#include "Features/TerrainTessellation/TerrainTessellationBounds.h"
#include "Utils/Finite.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <utility>

namespace RE
{
	class NiPoint3
	{
	public:
		float x{}, y{}, z{};
		float& operator[](size_t axis) { return axis == 0 ? x : axis == 1 ? y :
			                                                                z; }
	};
	struct NiRTTI
	{};
	inline const NiRTTI NiRTTI_BSMultiBoundAABB{};
	class Reference
	{
	public:
		int references{};
	};
	template <class T>
	class NiPointer
	{
	public:
		NiPointer() = default;
		NiPointer(T* value) : pointer(value) { Retain(); }
		NiPointer(const NiPointer& value) : pointer(value.pointer) { Retain(); }
		NiPointer(NiPointer&& value) noexcept : pointer(std::exchange(value.pointer, nullptr)) {}
		~NiPointer() { Release(); }
		void reset(T* value)
		{
			Release();
			pointer = value;
			Retain();
		}
		T* get() const { return pointer; }
		T* operator->() const { return pointer; }
		T& operator*() const { return *pointer; }
		explicit operator bool() const { return pointer != nullptr; }

	private:
		void Retain()
		{
			if (pointer)
				++pointer->references;
		}
		void Release()
		{
			if (pointer)
				--pointer->references;
		}
		T* pointer{};
	};
	class BSMultiBoundShape : public Reference
	{
	public:
		virtual const NiRTTI* GetRTTI() const { return nullptr; }
		virtual int GetType() const { return 2; }
	};
	class BSMultiBoundAABB : public BSMultiBoundShape
	{
	public:
		const NiRTTI* GetRTTI() const override { return &NiRTTI_BSMultiBoundAABB; }
		int GetType() const override { return 1; }
		bool GetWithinPoint(const NiPoint3& point) const
		{
			return std::abs(point.x - center.x) <= size.x * extentScale &&
			       std::abs(point.y - center.y) <= size.y * extentScale &&
			       std::abs(point.z - center.z) <= size.z * extentScale;
		}
		NiPoint3 center{}, size{ 10, 10, 10 };
		float extentScale{ 1 };
	};
	class BSMultiBound : public Reference
	{
	public:
		NiPointer<BSMultiBoundShape> data;
	};
	class BSMultiBoundNode;
	class NiNode;
	class NiAVObject : public Reference
	{
	public:
		void UpdateWorldBound() { ++updates; }
		NiNode* parent{};
		int updates{};
	};
	class NiNode : public NiAVObject
	{
	public:
		virtual BSMultiBoundNode* AsMultiBoundNode() { return nullptr; }
	};
	class BSMultiBoundNode : public NiNode
	{
	public:
		BSMultiBoundNode* AsMultiBoundNode() override { return this; }
		struct RuntimeData
		{
			NiPointer<BSMultiBound> multiBound;
		} runtime;
		RuntimeData& GetRuntimeData() { return runtime; }
	};
	class BSGeometry : public NiAVObject
	{};
}
namespace REL
{
	template <class T>
	class Relocation
	{
	public:
		Relocation(const RE::NiRTTI& value) : pointer(&value) {}
		T get() const { return pointer; }

	private:
		T pointer;
	};
}

#include "terrain_tessellation_bounds_under_test.h"

namespace
{
	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}
	struct Fixture
	{
		RE::BSMultiBoundAABB shape;
		RE::BSMultiBound bound;
		RE::BSMultiBoundNode node;
		RE::BSGeometry geometry;
		Fixture()
		{
			bound.data.reset(&shape);
			node.runtime.multiBound.reset(&bound);
			geometry.parent = &node;
		}
	};
}

int main()
{
	try {
		Fixture first, ancestor;
		first.node.parent = &ancestor.node;
		TerrainTessellationBounds registry;
		std::vector<TerrainTessellationBounds::Lease> firstLeases, secondLeases;
		Require(registry.Acquire(first.geometry, { -20, -30, -40 }, { 25, 35, 45 }, firstLeases), "Known world-space half-extents must be supported");
		Require(firstLeases.size() == 2 && first.shape.size.z >= 45 && ancestor.shape.size.z >= 45, "Every culling ancestor must enclose the curved surface");
		Require(registry.Validate(first.geometry, firstLeases), "Published ancestors must remain valid without changes");
		Require(first.shape.references == 2 && first.node.references == 1, "Leases must own shapes and ancestor nodes");
		Require(registry.Acquire(first.geometry, { -70, -80, -90 }, { 20, 30, 40 }, secondLeases), "Several quads must share an ancestor expansion");
		const auto sharedSize = first.shape.size;
		firstLeases.clear();
		Require(Same(first.shape.size, sharedSize), "Releasing one quad must not shrink a shared bound");
		secondLeases.clear();
		Require(Same(first.shape.size, { 10, 10, 10 }) && Same(ancestor.shape.size, { 10, 10, 10 }), "Final release must restore all original ancestor bounds");
		Require(first.shape.references == 1 && first.node.references == 0 && first.node.updates > 0, "Final release must release ownership and refresh native bounds");
		registry.Prune();

		Require(registry.Acquire(first.geometry, { -20, -20, -20 }, { 20, 20, 20 }, firstLeases), "Restored shapes must support reacquisition");
		first.shape.size.z = 100;
		Require(!registry.Validate(first.geometry, firstLeases), "External shape edits must invalidate active admission");
		firstLeases.clear();
		Require(first.shape.size.z == 100, "External bound edits must never be overwritten during retirement");
		first.shape.size = { 10, 10, 10 };
		registry.Prune();
		Require(registry.Acquire(first.geometry, { -20, -20, -20 }, { 20, 20, 20 }, firstLeases), "Native shapes must be recaptured after retirement");
		RE::BSMultiBoundAABB replacement;
		first.bound.data.reset(&replacement);
		Require(!registry.Validate(first.geometry, firstLeases), "Replacement ancestor shapes must invalidate active admission");
		first.bound.data.reset(&first.shape);
		first.geometry.parent = &ancestor.node;
		Require(!registry.Validate(first.geometry, firstLeases), "Changed ancestor chains must invalidate active admission");
		first.geometry.parent = &first.node;
		firstLeases.clear();

		RE::BSMultiBoundShape unsupported;
		ancestor.bound.data.reset(&unsupported);
		Require(!registry.Acquire(first.geometry, { -20, -20, -20 }, { 20, 20, 20 }, firstLeases), "Unknown ancestor shapes must retain native terrain");
		Require(firstLeases.empty() && Same(first.shape.size, { 10, 10, 10 }), "Later ancestor rejection must not publish partial expansion");
		ancestor.bound.data.reset(&ancestor.shape);
		first.shape.extentScale = 0.5f;
		Require(!registry.Acquire(first.geometry, { -20, -20, -20 }, { 20, 20, 20 }, firstLeases), "A runtime with full-size coordinates must fail the native half-extent probe");
		first.shape.extentScale = 1;
		ancestor.node.parent = &first.node;
		Require(!registry.Acquire(first.geometry, { -20, -20, -20 }, { 20, 20, 20 }, firstLeases), "Cyclic ancestor chains must be bounded and rejected");
		ancestor.node.parent = nullptr;
		Require(!registry.Acquire(first.geometry, { std::numeric_limits<float>::quiet_NaN(), 0, 0 }, { 20, 20, 20 }, firstLeases), "Nonfinite world coordinates must fail even with fast floating point");
		Require(!registry.Acquire(first.geometry, { 30, 0, 0 }, { 20, 20, 20 }, firstLeases), "Inverted world extents must fail closed");
		std::puts("Terrain tessellation ancestor bounds and shared ownership passed");
		return 0;
	} catch (const std::exception& error) {
		std::fprintf(stderr, "%s\n", error.what());
		return 1;
	}
}
