#include "Features/LightLimitFix/ShadowCullingSubtreePolicy.h"
#include <array>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace RE
{
	enum class FormType
	{
		Static,
		Land,
		Tree
	};
	struct Form
	{
		FormType type = FormType::Static;
		FormType GetFormType() const { return type; }
	};
	struct TESObjectREFR
	{
		bool actor = false;
		Form* base = nullptr;
		bool IsActor() const { return actor; }
		const Form* GetBaseObject() const { return base; }
	};
	struct BSGeometry;
	struct NiAVObject
	{
		virtual ~NiAVObject() = default;
		virtual BSGeometry* AsGeometry() { return nullptr; }
		struct Point
		{
			float x = 10000, y = 0, z = 0;
		};
		struct
		{
			Point center;
			float radius = 1;
		} worldBound;
		enum class Flag
		{
			kAlwaysDraw,
			kPreProcessedNode
		};
		struct Flags
		{
			bool protectedFlag = false;
			template <class... T>
			bool any(T...) const
			{
				return protectedFlag;
			}
		} objectFlags;
		const Flags& GetFlags() const { return objectFlags; }
		NiAVObject* parent = nullptr;
		TESObjectREFR* reference = nullptr;
		void* controllers = nullptr;
		void* GetControllers() const { return controllers; }
	};
	struct BSShaderMaterial
	{
		enum class Type
		{
			kLighting,
			kEffect
		};
		Type type = Type::kLighting;
		Type GetType() const { return type; }
	};
	struct BSShaderProperty : NiAVObject
	{
		enum class EShaderPropertyFlag
		{
			kTreeAnim,
			kBillboard,
			kProjectedUV,
			kRefraction,
			kTempRefraction
		};
		BSShaderMaterial* material = nullptr;
		struct Flags
		{
			bool protectedFlag = false;
			template <class... T>
			bool any(T...) const
			{
				return protectedFlag;
			}
		} flags;
	};
	struct BSGeometry : NiAVObject
	{
		BSGeometry* AsGeometry() override { return this; }
		struct Data
		{
			struct Pointer
			{
				BSShaderProperty* value = nullptr;
				BSShaderProperty* get() const { return value; }
			} shaderProperty;
			void* skinInstance = nullptr;
		} data;
		const Data& GetGeometryRuntimeData() const { return data; }
	};
	struct BSDynamicTriShape : BSGeometry
	{};
	struct NiNode : NiAVObject
	{
		struct Children
		{
			struct Child
			{
				NiAVObject* value;
				NiAVObject* get() const { return value; }
			};
			std::vector<Child> entries;
			unsigned count = 0, slots = 0;
			unsigned capacity() const { return static_cast<unsigned>(entries.size()); }
			unsigned size() const { return count; }
			unsigned free_idx() const { return slots; }
			const Child* begin() const { return entries.data(); }
		} children;
		const Children& GetChildren() const { return children; }
	};
}
template <class To, class From>
To netimmerse_cast(From* object)
{
	return dynamic_cast<To>(object);
}
namespace Util
{
	RE::TESObjectREFR* GetOwnUserData(const RE::NiAVObject* object) { return object->reference; }
	bool IsLikelyValidPointer(const void* object) { return object != nullptr; }
}
namespace C
{
	namespace SubtreePolicy = LightLimitFixDetail::ShadowCulling::SubtreePolicy;
	std::uintptr_t plainNodeVtable = 0;
	std::array<std::uintptr_t, 2> staticGeometryVtables{};
#include "shadow_culling_caster.h"
#include "shadow_culling_subtree_native.h"
}
void Require(bool condition)
{
	if (!condition)
		throw std::runtime_error("Shadow caster classification regression");
}
int main()
{
	try {
		RE::BSShaderMaterial material;
		RE::BSShaderProperty property;
		property.material = &material;
		RE::Form tree{ RE::FormType::Tree };
		RE::Form stationary{ RE::FormType::Static };
		RE::TESObjectREFR staticReference{ false, &stationary };
		RE::TESObjectREFR actor{ true }, nonActor{ false, &tree };
		RE::NiAVObject root;
		root.reference = &actor;
		RE::BSGeometry geometry;
		geometry.parent = &root;
		geometry.data = { { &property }, &geometry };
		geometry.reference = &staticReference;
		geometry.data.skinInstance = nullptr;
		Require(!C::Classify(geometry).dynamic && !C::Classify(geometry).protectedGeometry);
		root.controllers = &root;
		geometry.reference = nullptr;
		root.reference = &staticReference;
		Require(C::Classify(geometry).dynamic);
		root.controllers = nullptr;
		root.reference = &actor;
		geometry.data.skinInstance = &geometry;
		auto result = C::Classify(geometry);
		Require(result.actor && result.actorReference == &actor && result.actorRoot == &root && !result.protectedGeometry);
		// A nearer non-actor owner wins, even when the mesh is skinned under an actor ancestor.
		geometry.reference = &nonActor;
		result = C::Classify(geometry);
		Require(!result.actor && !result.actorReference && result.dynamic);
		geometry.reference = nullptr;
		root.reference = &nonActor;
		Require(!C::Classify(geometry).actorReference);
		root.reference = &actor;
		property.flags.protectedFlag = true;
		Require(C::Classify(geometry).protectedGeometry);
		property.flags.protectedFlag = false;
		property.controllers = &property;
		Require(C::Classify(geometry).protectedGeometry);
		property.controllers = nullptr;
		material.type = RE::BSShaderMaterial::Type::kEffect;
		Require(C::Classify(geometry).protectedGeometry);
		material.type = RE::BSShaderMaterial::Type::kLighting;
		property.material = nullptr;
		Require(C::Classify(geometry).protectedGeometry);
		property.material = &material;
		geometry.data.shaderProperty.value = nullptr;
		Require(C::Classify(geometry).protectedGeometry);
		geometry.data.shaderProperty.value = &property;
		std::array<RE::NiAVObject, 32> chain;
		for (unsigned i = 1; i < chain.size(); ++i)
			chain[i - 1].parent = &chain[i];
		geometry.parent = &chain.front();
		chain.back().reference = &actor;
		Require(!C::Classify(geometry).actorReference);
		chain[30].reference = &actor;
		Require(C::Classify(geometry).actorReference == &actor);
		RE::NiNode group;
		C::plainNodeVtable = *reinterpret_cast<const std::uintptr_t*>(&group);
		C::staticGeometryVtables[0] = *reinterpret_cast<const std::uintptr_t*>(&geometry);
		group.reference = &staticReference;
		group.worldBound.radius = 5;
		RE::BSGeometry second;
		second.data.shaderProperty.value = &property;
		geometry.data.skinInstance = nullptr;
		geometry.parent = second.parent = &group;
		group.children = { { { &geometry }, { &second } }, 2, 2 };
		const auto bound = *C::SubtreePolicy::Inflate({ { 10000, 0, 0 }, 5 });
		const auto prove = [&] { return C::ProveSunSubtree(&group, bound); };
		Require(prove() == 2);
		for (bool* protection : { &group.objectFlags.protectedFlag, &geometry.objectFlags.protectedFlag, &property.flags.protectedFlag }) {
			*protection = true;
			Require(prove() == 0);
			*protection = false;
		}
		for (void** controllers : { &group.controllers, &geometry.controllers, &property.controllers }) {
			*controllers = &group;
			Require(prove() == 0);
			*controllers = nullptr;
		}
		geometry.reference = &actor;
		Require(prove() == 0);
		geometry.reference = nullptr;
		geometry.data.skinInstance = &geometry;
		Require(prove() == 0);
		geometry.data.skinInstance = nullptr;
		group.children.count = 1;
		Require(prove() == 0);
		group.children.count = 2;
		group.children.slots = 3;
		Require(prove() == 0);
		group.children.slots = 2;
		second.parent = nullptr;
		Require(prove() == 0);
		second.parent = &group;
		second.worldBound.center.y = 20;
		Require(prove() == 0);
		second.worldBound.center.y = 0;
		struct UnknownNode : RE::NiNode
		{
		} unknown;
		unknown.parent = &group;
		group.children.entries[1].value = &unknown;
		Require(prove() == 0);
		group.children.entries[1].value = &second;
		Require(prove() == 2);
		std::cout << "Shadow caster ownership and protection passed\n";
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
