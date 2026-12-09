#include "Features/TextureStreaming/GeometryDemand.h"
#include "Utils/Finite.h"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <vector>

namespace RE
{
	class TESObjectREFR;
	enum class FormType
	{
		Static,
		Land,
		Door,
		Furniture,
		Container,
		Misc,
		MovableStatic,
		Activator
	};
	struct Base
	{
		FormType type = FormType::Static;
		FormType GetFormType() const { return type; }
	};
	struct NiPoint3
	{
		float x = 0, y = 0, z = 0;
	};
	struct NiTimeController
	{
		bool vertices = false;
		NiTimeController* next = nullptr;
		NiTimeController* GetNext() const { return next; }
		bool IsVertexController() const { return vertices; }
	};
	struct NiTransform
	{
		NiPoint3 translate;
		float scale = 1;
		struct
		{
			float entry[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
		} rotate;
	};
	class NiAVObject
	{
	public:
		bool controlled = false;
		mutable NiTimeController controller;
		NiTimeController* GetControllers() const { return controlled ? &controller : nullptr; }
		NiAVObject* parent = nullptr;
		TESObjectREFR* user = nullptr;
		NiTransform world;
		struct
		{
			NiPoint3 center;
			float radius = 0;
		} worldBound;
	};
	struct NiSkinData
	{
		struct Bound
		{
			NiPoint3 center;
			float radius = 50;
		};
		std::vector<Bound> bounds = std::vector<Bound>(2);
		unsigned GetBoneCount() const { return static_cast<unsigned>(bounds.size()); }
		const void* GetBoneDataAddress(unsigned) const { return bounds.empty() ? nullptr : bounds.data(); }
		const Bound& GetBoneDataBound(unsigned index) const { return bounds.at(index); }
	};
	struct NiSkinInstance
	{
		std::shared_ptr<NiSkinData> skinData = std::make_shared<NiSkinData>();
		NiAVObject** bones = nullptr;
		const NiTransform** boneWorldTransforms = nullptr;
		unsigned numMatrices = 2;
	};
	class BSGeometry : public NiAVObject
	{
	public:
		enum class Type
		{
			kTriShape,
			kSubIndexTriShape,
			kDynamicTriShape
		};
		Type type = Type::kTriShape;
		Type GetType() const { return type; }
		struct Data
		{
			std::shared_ptr<NiSkinInstance> skinInstance;
		} data;
		struct Model
		{
			struct
			{
				NiPoint3 center;
				float radius = 10;
			} modelBound;
		} model;
		const Data& GetGeometryRuntimeData() const { return data; }
		const Model& GetModelData() const { return model; }
	};
	template <class T>
	struct NiPointer
	{
		T* value = nullptr;
		NiPointer() = default;
		explicit NiPointer(T* p) : value(p) {}
		T* get() const { return value; }
		T* operator->() const { return value; }
		explicit operator bool() const { return value != nullptr; }
	};
	class TESObjectREFR
	{
	public:
		Base base;
		bool hasBase = true;
		Base* GetBaseObject() { return hasBase ? &base : nullptr; }
		bool actor = true, valid = true;
		NiAVObject* root = nullptr;
		bool IsActor() const { return actor; }
		NiAVObject* Get3D(bool) const { return root; }
		struct Handle
		{
			TESObjectREFR* value;
			NiPointer<TESObjectREFR> get() const { return NiPointer<TESObjectREFR>(value); }
		};
		Handle GetHandle() { return { valid ? this : nullptr }; }
	};
}
namespace RE
{
	struct Main
	{
		static inline NiAVObject* root = nullptr;
		static NiAVObject* WorldRootNode() { return root; }
	};
	struct PlayerCharacter
	{
		static inline TESObjectREFR* singleton = nullptr;
		static TESObjectREFR* GetSingleton() { return singleton; }
	};
}
namespace Util
{
#include "streaming_native_bounds_under_test.h"
	RE::TESObjectREFR* GetOwnUserData(const RE::NiAVObject* object) { return object->user; }
}
namespace StreamingTextures
{
#include "streaming_actor_under_test.h"
}
void Require(bool valid, const char* message)
{
	if (!valid)
		throw std::runtime_error(message);
}
void CheckWorldObjects()
{
	using namespace StreamingTextures;
	RE::TESObjectREFR player, object;
	object.actor = false;
	RE::PlayerCharacter::singleton = &player;
	RE::NiAVObject world, root;
	RE::Main::root = &world;
	root.user = &object;
	root.parent = &world;
	object.root = &root;
	RE::BSGeometry geometry;
	geometry.parent = &root;
	geometry.worldBound = { { 10000, 0, 0 }, 10 };
	geometry.world.translate = { 10000, 0, 0 };
	Util::GeometryBoundsBudget budget;
	for (auto type : { RE::FormType::Door, RE::FormType::Furniture, RE::FormType::Container, RE::FormType::Misc, RE::FormType::MovableStatic, RE::FormType::Activator }) {
		object.base.type = type;
		SceneCoverage coverage;
		coverage.Observe(&root, &player);
		coverage.Observe(&geometry, &player);
		Require(!coverage.protectedHierarchy && coverage.RequiresWorldObjects(&geometry), "Supported reference type retained the static-only restriction");
		Require(WorldObjectBoundsFor(&geometry, budget).has_value(), "Valid moving reference bounds were rejected");
	}
	object.base.type = RE::FormType::Static;
	SceneCoverage fixed;
	fixed.Observe(&root, &player);
	Require(!fixed.RequiresWorldObjects(&geometry), "Static coverage began depending on the new toggle");
	root.controlled = true;
	fixed.Observe(&root, &player);
	Require(fixed.RequiresWorldObjects(&geometry), "Parent animation bypassed moving-object consent");
	root.controller.vertices = true;
	SceneCoverage morphed;
	morphed.Observe(&root, &player);
	Require(morphed.protectedHierarchy && !WorldObjectBoundsFor(&geometry, budget), "Vertex animation used rigid or bind-pose bounds");
	root.controller.vertices = false;
	root.controller.next = &root.controller;
	Require(!WorldObjectBoundsFor(&geometry, budget), "Cyclic controller list was not bounded");
	root.controller.next = nullptr;
	root.controlled = false;
	geometry.world.translate.x = 200;
	auto bounds = WorldObjectBoundsFor(&geometry, budget);
	Require(bounds && bounds->center[0] - bounds->radius < 190, "Moving geometry trusted a stale distant world bound");
	geometry.world.rotate.entry[0][0] = std::numeric_limits<float>::quiet_NaN();
	Require(!WorldObjectBoundsFor(&geometry, budget), "Invalid current transform authorized reduction");
	geometry.world.rotate.entry[0][0] = 1;
	geometry.model.modelBound.radius = 0;
	Require(!WorldObjectBoundsFor(&geometry, budget), "Missing local bounds authorized reduction");
	geometry.model.modelBound.radius = 10;
	geometry.data.skinInstance = std::make_shared<RE::NiSkinInstance>();
	auto& skin = *geometry.data.skinInstance;
	RE::NiAVObject bone0, bone1;
	bone0.world.translate = { 200, 0, 0 };
	bone1.world.translate = { 250, 0, 0 };
	RE::NiAVObject* bones[]{ &bone0, &bone1 };
	skin.bones = bones;
	Require(WorldObjectBoundsFor(&geometry, budget).has_value(), "Complete animated skin bounds were rejected");
	bones[1] = nullptr;
	Require(!WorldObjectBoundsFor(&geometry, budget), "Incomplete skin used stale fallback bounds");
	bones[1] = &bone1;
	bounds = WorldObjectBoundsFor(&geometry, budget);
	Require(bounds && bounds->center[0] < 500, "Native skin bounds retained the stale mesh position");
	skin.skinData->bounds.resize(3);
	Require(WorldObjectBoundsFor(&geometry, budget).has_value(), "Unused bind-pose bones indexed beyond the current pose");
	skin.skinData->bounds.resize(1);
	Require(!WorldObjectBoundsFor(&geometry, budget), "Pose count exceeded available bind bounds");
	skin.skinData->bounds.resize(2);
	skin.numMatrices = 0;
	Require(!WorldObjectBoundsFor(&geometry, budget), "An empty current pose was accepted");
	skin.numMatrices = 2;
	skin.skinData->bounds[1].radius = std::numeric_limits<float>::quiet_NaN();
	Require(!WorldObjectBoundsFor(&geometry, budget), "A non-finite later bone was silently dropped from the enclosure");
	skin.skinData->bounds[1].radius = 50;
	const RE::NiTransform* transforms[]{ &bone0.world, &bone1.world };
	skin.boneWorldTransforms = transforms;
	skin.bones = nullptr;
	Require(WorldObjectBoundsFor(&geometry, budget).has_value(), "A complete current transform array required an unused node array");
	geometry.type = RE::BSGeometry::Type::kDynamicTriShape;
	Require(!WorldObjectBoundsFor(&geometry, budget), "Native skin fallback authorized morphing geometry");
	geometry.type = RE::BSGeometry::Type::kTriShape;
	budget.reserved = Util::GeometryBoundsBudget::kMaximumBonesPerFrame;
	Require(!WorldObjectBoundsFor(&geometry, budget), "Exhausted skin budget authorized reduction");
	geometry.data.skinInstance = nullptr;
	object.valid = false;
	Require(!WorldObjectBoundsFor(&geometry, budget), "Expired object owner was accepted");
	object.valid = true;
	RE::NiAVObject replacement;
	object.root = &replacement;
	Require(!WorldObjectBoundsFor(&geometry, budget), "Replaced reference model was accepted");
	object.root = &root;
	root.parent = nullptr;
	Require(!WorldObjectBoundsFor(&geometry, budget), "Detached reference became eligible");
	root.parent = &world;
	RE::NiAVObject intermediate;
	intermediate.parent = &root;
	intermediate.user = &player;
	geometry.user = &object;
	geometry.parent = &intermediate;
	Require(!WorldObjectBoundsFor(&geometry, budget), "A conflicting reference below the claimed root was ignored");
	geometry.user = nullptr;
	geometry.parent = &root;
	root.user = &player;
	player.root = &root;
	Require(!WorldObjectBoundsFor(&geometry, budget), "Player geometry bypassed actor controls");
	SceneCoverage protectedBranch;
	protectedBranch.Observe(&root, &player);
	root.user = &object;
	protectedBranch.Observe(&root, &player);
	Require(protectedBranch.protectedHierarchy, "A nested reference cleared player protection");
	root.parent = &replacement;
	replacement.parent = &world;
	replacement.user = &player;
	Require(!WorldObjectBoundsFor(&geometry, budget), "Object reparented under an actor escaped protection");
	replacement.user = nullptr;
	replacement.parent = &root;
	Require(!WorldObjectBoundsFor(&geometry, budget), "Cyclic moving hierarchy did not fail closed");
	RE::Main::root = nullptr;
}

int main()
{
	try {
		CheckWorldObjects();
		RE::TESObjectREFR player, npc;
		RE::PlayerCharacter::singleton = &player;
		RE::NiAVObject root;
		npc.root = &root;
		root.user = &npc;
		root.world.translate = { 10000, 20, 30 };
		RE::BSGeometry geometry;
		geometry.parent = &root;
		geometry.worldBound = { { 10000, 20, 100 }, 5 };
		using StreamingTextures::ActorBoundsFor;
		auto bound = ActorBoundsFor(&geometry);
		Require(bound && bound->radius == 128 && bound->center[0] == 10000, "Small actor mesh lost whole-body protection");
		geometry.worldBound.center.z = 330;
		bound = ActorBoundsFor(&geometry);
		Require(bound && bound->radius == 305, "Animated extent was clipped to the actor minimum");
		root.worldBound = { { 10000, 20, 30 }, 500 };
		Require(ActorBoundsFor(&geometry)->radius == 500, "Large actor bound was ignored");
		root.world.scale = 8;
		Require(ActorBoundsFor(&geometry)->radius == 1024, "Scaled actors lost their movement envelope");
		root.world.scale = 1;
		root.user = &player;
		player.root = &root;
		Require(!ActorBoundsFor(&geometry), "Player geometry became eligible");
		root.user = &npc;
		npc.actor = false;
		Require(!ActorBoundsFor(&geometry), "Non-actor ownership was accepted");
		npc.actor = true;
		npc.valid = false;
		Require(!ActorBoundsFor(&geometry), "Expired actor handle was accepted");
		npc.valid = true;
		RE::NiAVObject replacement;
		npc.root = &replacement;
		Require(!ActorBoundsFor(&geometry), "Detached old actor model was accepted");
		npc.root = &root;
		geometry.parent = nullptr;
		Require(!ActorBoundsFor(&geometry), "Detached geometry was accepted");
		geometry.parent = &root;
		for (float invalid : { -1.f, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN() }) {
			geometry.worldBound.radius = invalid;
			Require(!ActorBoundsFor(&geometry), "Invalid actor mesh bounds were accepted");
		}
		geometry.worldBound.radius = 5;
		root.world.scale = 0;
		Require(!ActorBoundsFor(&geometry), "Zero actor scale was accepted");
		root.world.scale = 1;
		root.user = nullptr;
		root.parent = &root;
		Require(!ActorBoundsFor(&geometry), "Cyclic owner walk did not fail closed");
		RE::PlayerCharacter::singleton = nullptr;
		Require(!ActorBoundsFor(&geometry) && !ActorBoundsFor(nullptr), "Unavailable actor context was accepted");
		std::cout << "PASS: actor ownership, player protection, animation bounds and invalid inputs\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
