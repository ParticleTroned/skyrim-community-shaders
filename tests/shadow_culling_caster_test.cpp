#include <array>
#include <iostream>
#include <stdexcept>

namespace RE
{
	enum class FormType
	{
		Static,
		Land,
		Tree,
		Door,
		Furniture,
		Container,
		Misc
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
	struct NiAVObject
	{
		virtual ~NiAVObject() = default;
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
}
template <class To, class From>
To netimmerse_cast(From* object)
{
	return dynamic_cast<To>(object);
}
namespace Util
{
	unsigned referenceQueries = 0;
	RE::TESObjectREFR* GetOwnUserData(const RE::NiAVObject* object)
	{
		++referenceQueries;
		return object->reference;
	}
}
namespace C
{
#include "shadow_culling_caster.h"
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
		RE::TESObjectREFR actor{ true }, nonActor{ false, &tree };
		RE::NiAVObject root;
		root.reference = &actor;
		RE::BSGeometry geometry;
		geometry.parent = &root;
		geometry.data = { { &property }, &geometry };
		auto result = C::Classify(geometry, true);
		Require(result.actor && result.actorReference == &actor && result.actorRoot == &root && !result.protectedGeometry);
		// A nearer non-actor owner wins, even when the mesh is skinned under an actor ancestor.
		geometry.reference = &nonActor;
		result = C::Classify(geometry, true);
		Require(!result.actor && !result.actorReference && result.dynamic);
		geometry.reference = nullptr;
		root.reference = &nonActor;
		Require(!C::Classify(geometry, true).actorReference);
		root.reference = &actor;
		property.flags.protectedFlag = true;
		Require(C::Classify(geometry, true).protectedActorPart && !C::Classify(geometry, true).protectedGeometry);
		property.flags.protectedFlag = false;
		property.controllers = &property;
		Require(C::Classify(geometry, true).protectedActorPart && !C::Classify(geometry, true).protectedGeometry);
		property.controllers = nullptr;
		material.type = RE::BSShaderMaterial::Type::kEffect;
		Require(C::Classify(geometry, true).protectedActorPart && !C::Classify(geometry, true).protectedGeometry);
		material.type = RE::BSShaderMaterial::Type::kLighting;
		property.material = nullptr;
		Require(C::Classify(geometry, true).protectedGeometry);
		property.material = &material;
		geometry.data.shaderProperty.value = nullptr;
		Require(C::Classify(geometry, true).protectedGeometry);
		geometry.data.shaderProperty.value = &property;
		// Ordinary non-skinned casters use current bounds even without a form owner.
		geometry.data.skinInstance = nullptr;
		geometry.parent = nullptr;
		for (const auto type : { RE::FormType::Door, RE::FormType::Furniture, RE::FormType::Container, RE::FormType::Misc }) {
			tree.type = type;
			geometry.reference = &nonActor;
			Util::referenceQueries = 0;
			result = C::Classify(geometry, true);
			Require(!result.dynamic && !result.protectedGeometry && Util::referenceQueries == 0);
			Require(C::Classify(geometry, false).dynamic && Util::referenceQueries == 1);
		}
		geometry.reference = nullptr;
		geometry.controllers = &geometry;
		property.controllers = &property;
		property.flags.protectedFlag = true;
		material.type = RE::BSShaderMaterial::Type::kEffect;
		Require(!C::Classify(geometry, true).protectedGeometry && !C::Classify(geometry, true).dynamic);
		Require(C::Classify(geometry, false).protectedGeometry);
		RE::BSDynamicTriShape dynamic;
		dynamic.data.shaderProperty.value = &property;
		Require(!C::Classify(dynamic, true).dynamic);
		geometry.controllers = property.controllers = nullptr;
		property.flags.protectedFlag = false;
		material.type = RE::BSShaderMaterial::Type::kLighting;
		geometry.data.skinInstance = &geometry;
		std::array<RE::NiAVObject, 32> chain;
		for (unsigned i = 1; i < chain.size(); ++i)
			chain[i - 1].parent = &chain[i];
		geometry.parent = &chain.front();
		chain.back().reference = &actor;
		Require(!C::Classify(geometry, true).actorReference);
		chain[30].reference = &actor;
		Require(C::Classify(geometry, true).actorReference == &actor);
		std::cout << "Shadow caster ownership and protection passed\n";
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
