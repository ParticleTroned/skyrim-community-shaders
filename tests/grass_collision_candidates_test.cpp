#include "Features/GrassCollisionMode.h"
#include <EASTL/vector.h>
#include <algorithm>
#include <ankerl/unordered_dense.h>
#include <array>
#include <atomic>
#include <cassert>
#include <cfloat>
#include <cmath>
#include <concepts>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <source_location>
#include <stdexcept>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

using uint = std::uint32_t;
using std::uint32_t;
struct float2
{
	float x, y;
};
struct float4
{
	float x, y, z, w;
};
#define STATIC_ASSERT_ALIGNAS_16(T) static_assert(sizeof(T) % 16 == 0)
namespace
{
	std::size_t candidateAllocations = 0;
	std::size_t allocationsBeforeFailure = SIZE_MAX;
	void* AllocateCandidates(std::size_t bytes)
	{
		if (allocationsBeforeFailure == 0)
			throw std::bad_alloc{};
		if (allocationsBeforeFailure != SIZE_MAX)
			--allocationsBeforeFailure;
		++candidateAllocations;
		return new std::uint8_t[bytes];
	}
}
void* operator new[](std::size_t bytes, const char*, int, unsigned, const char*, int) { return AllocateCandidates(bytes); }
void* operator new[](std::size_t bytes, std::size_t, std::size_t, const char*, int, unsigned, const char*, int) { return AllocateCandidates(bytes); }
namespace SKSE::stl
{
#include "grass_candidates_scope.h"
}
namespace RE
{
#include "grass_candidates_pointer.h"
	struct RefCounted
	{
		unsigned references = 0;
		virtual ~RefCounted() = default;
		void IncRefCount() { ++references; }
		void DecRefCount()
		{
			if (--references == 0)
				delete this;
		}
	};
	struct NiPoint3
	{
		float x = 0, y = 0, z = 0;
		NiPoint3 operator-(const NiPoint3& other) const { return { x - other.x, y - other.y, z - other.z }; }
		float GetSquaredDistance(const NiPoint3& other) const
		{
			const auto d = *this - other;
			return d.x * d.x + d.y * d.y + d.z * d.z;
		}
	};
	template <class T>
	struct Borrowed
	{
		T* value;
		T* get() const { return value; }
	};
	struct hkpRigidBody
	{
		struct Collidable
		{
			void* GetShape() { return this; }
		} collidable;
	};
	struct Body
	{
		hkpRigidBody rigid;
		Borrowed<hkpRigidBody> referencedObject{ &rigid };
		Body* AsBhkRigidBody() { return this; }
	};
	struct bhkNiCollisionObject : RefCounted
	{
		Body ownedBody;
		Borrowed<Body> body{ &ownedBody };
		NiPoint3 point;
	};
	struct NiAVObject
	{
		uint id;
		NiPointer<bhkNiCollisionObject> collision;
	};
	namespace BSVisit
	{
		enum class BSVisitControl
		{
			kContinue,
			kStop
		};
	}
	struct Actor;
	using ActorPtr = NiPointer<Actor>;
	struct ActorHandle
	{
		uint id;
		uint native_handle() const { return id; }
	};
	inline std::vector<ActorPtr> inventory;
	inline unsigned lookups = 0;
	inline uint throwOnLookup = UINT32_MAX;
	struct Actor : RefCounted
	{
		uint id;
		NiPoint3 position;
		NiAVObject root;
		bool loaded = true, dead = false, hasRoot = true;
		bool* destroyed = nullptr;
		Actor(uint value, float distance) : id(value), position{ distance, 0, 0 }, root{ value, NiPointer<bhkNiCollisionObject>(new bhkNiCollisionObject) }
		{
			root.collision->point = position;
		}
		~Actor() override
		{
			if (destroyed)
				*destroyed = true;
		}
		bool Is3DLoaded() const { return loaded; }
		bool IsDead() const { return dead; }
		uint GetFormID() const { return id; }
		NiPoint3 GetPosition() const { return position; }
		NiAVObject* Get3D(bool) { return hasRoot ? &root : nullptr; }
		ActorHandle GetHandle() const { return { id }; }
		static bool LookupByHandle(uint id, ActorPtr& actor)
		{
			++lookups;
			if (id == throwOnLookup)
				throw std::runtime_error("lookup failure");
			if (id >= inventory.size())
				return false;
			actor = inventory[id];
			return bool(actor);
		}
	};
	struct PlayerCharacter
	{
		inline static Actor* player = nullptr;
		static Actor* GetSingleton() { return player; }
	};
	struct ProcessLists
	{
		std::vector<ActorHandle> highActorHandles;
		static ProcessLists* GetSingleton()
		{
			static ProcessLists lists;
			return &lists;
		}
	};
}
template <class T, class U>
T skyrim_cast(U value)
{
	return static_cast<T>(value);
}
namespace globals
{
	struct State
	{
		std::atomic_uint32_t frameCountAtomic{ 1 };
	} testState;
	auto* state = &testState;
}
namespace Util
{
	RE::NiPoint3 GetEyePosition(int) { return {}; }
	struct ShapeCollisionCapsule
	{
		RE::NiPoint3 pointA, pointB;
		float radius;
	};
	bool GetShapeCollisionCapsule(RE::bhkNiCollisionObject* object, ShapeCollisionCapsule& capsule)
	{
		capsule = { object->point, object->point, 20 };
		return true;
	}
	inline std::vector<uint> visited;
	inline bool failTraversal = false;
	inline uint retireOnVisit = UINT32_MAX;
	template <class Callback>
	void TraverseCollision(RE::NiAVObject* root, Callback&& callback)
	{
		if (failTraversal)
			throw std::runtime_error("traversal failure");
		visited.push_back(root->id);
		if (root->id == retireOnVisit) {
			RE::inventory[root->id].reset();
			RE::inventory[1]->hasRoot = false;
		}
		if (root->collision)
			callback(root->collision.get());
	}
}
#include "grass_candidates_constants.h"
struct GrassCollision
{
#include "grass_candidates_payload.h"
#include "grass_candidates_storage.h"
	struct Settings
	{
		bool EnableGrassCollision = true, TrackRagdolls = true;
		float CollisionRadiusScale = 1, GrassInteractionRadius = 1;
	} settings;
	bool loaded = true, resourceFailed = false;
	std::atomic_bool historyResetRequested{ false };
	using Mode = GrassCollisionMode::Mode;
	Mode requested = Mode::Basic, queuedMode = Mode::Disabled;
	std::atomic<Mode> failedMode{ Mode::Disabled };
	RE::NiPoint3 queuedCamera;
	std::vector<BoundingBoxPacked> queuedBoundingBoxes;
	std::vector<CollisionShapePacked> queuedCollisions;
	std::vector<float4> queuedBasicCollisions;
	Mode GetRequestedMode() const { return requested; }
	void NormalizeSettings() {}
	void QueueCollisions();
	void QueueBasicActor(RE::NiAVObject* root, float, BoundingBoxPacked& box)
	{
		Util::TraverseCollision(root, [&](auto*) {
			box.IndexStart = static_cast<uint>(queuedBasicCollisions.size());
			queuedBasicCollisions.push_back({});
			box.IndexEnd = static_cast<uint>(queuedBasicCollisions.size());
		});
	}
};
#include "grass_candidates_queue.h"

void Check(bool condition, std::source_location where = std::source_location::current())
{
	if (!condition) {
		std::fprintf(stderr, "Grass candidate check failed at line %u\n", where.line());
		std::exit(1);
	}
}
void Seed(unsigned count)
{
	++globals::state->frameCountAtomic;
	RE::inventory.clear();
	RE::PlayerCharacter::player = nullptr;
	auto& handles = RE::ProcessLists::GetSingleton()->highActorHandles;
	handles.clear();
	for (uint i = 0; i < count; ++i) {
		RE::inventory.emplace_back(new RE::Actor(i, static_cast<float>(i * 10)));
		handles.push_back({ count - i - 1 });
	}
	RE::lookups = 0;
	Util::visited.clear();
}
void CheckReleased(const GrassCollision& collision)
{
	Check(collision.actorCandidates.empty());
	for (const auto& actor : RE::inventory)
		if (actor)
			Check(actor->references == 1);
}
int main()
{
	for (auto mode : { GrassCollisionMode::Mode::Basic, GrassCollisionMode::Mode::Advanced }) {
		GrassCollision collision;
		collision.requested = mode;
		Seed(80);
		RE::PlayerCharacter::player = RE::inventory[0].get();
		auto& handles = RE::ProcessLists::GetSingleton()->highActorHandles;
		handles.push_back({ 3 });
		handles.push_back({ 999 });
		RE::inventory[0]->root.collision.reset();
		RE::inventory[1]->hasRoot = false;
		RE::inventory[2]->loaded = false;
		RE::inventory[3]->dead = true;
		collision.settings.TrackRagdolls = false;
		RE::inventory[4]->position.x = std::numeric_limits<float>::quiet_NaN();
		RE::inventory[5]->position.x = 5000;
		collision.QueueCollisions();
		Check(RE::lookups == handles.size() + 1);
		Check(collision.queuedBoundingBoxes.size() == 64);
		Check(collision.candidateActorIDs.size() == 76);
		Check(Util::visited.size() == 65 && Util::visited.front() == 0);
		for (uint i = 1; i < Util::visited.size(); ++i) Check(Util::visited[i] == i + 5);
		CheckReleased(collision);
		const auto capacity = collision.actorCandidates.capacity();
		const auto buckets = collision.candidateActorIDs.bucket_count();
		const auto allocations = candidateAllocations;
		for (unsigned repeat = 0; repeat < 20; ++repeat) {
			++globals::state->frameCountAtomic;
			Util::visited.clear();
			collision.QueueCollisions();
			CheckReleased(collision);
			Check(collision.actorCandidates.capacity() == capacity && collision.candidateActorIDs.bucket_count() == buckets);
			Check(candidateAllocations == allocations);
		}
		for (bool traversal : { false, true }) {
			Util::failTraversal = traversal;
			RE::throwOnLookup = traversal ? UINT32_MAX : 60;
			bool failed = false;
			try {
				collision.QueueCollisions();
			} catch (const std::runtime_error&) {
				failed = true;
			}
			Check(failed);
			CheckReleased(collision);
		}
		Util::failTraversal = false;
		RE::throwOnLookup = UINT32_MAX;
		collision.settings.EnableGrassCollision = false;
		const auto lookups = RE::lookups;
		collision.QueueCollisions();
		Check(RE::lookups == lookups && collision.queuedBoundingBoxes.empty());
		collision.settings.EnableGrassCollision = true;
		Seed(2);
		RE::inventory[1]->position.x = 3000;
		RE::inventory[1]->root.collision->point = RE::inventory[1]->position;
		collision.QueueCollisions();
		Check(collision.queuedBoundingBoxes.size() == (mode == GrassCollisionMode::Mode::Basic ? 1 : 2));
		CheckReleased(collision);
		RE::inventory[0]->dead = true;
		collision.settings.TrackRagdolls = true;
		collision.QueueCollisions();
		Check(collision.queuedBoundingBoxes.size() == (mode == GrassCollisionMode::Mode::Basic ? 1 : 2));
		CheckReleased(collision);
		Seed(3);
		bool destroyed = false;
		RE::inventory[0]->destroyed = &destroyed;
		Util::retireOnVisit = 0;
		collision.QueueCollisions();
		Util::retireOnVisit = UINT32_MAX;
		Check(destroyed && collision.queuedBoundingBoxes.size() == 2);
		CheckReleased(collision);

		GrassCollision failing;
		failing.requested = mode;
		Seed(4);
		allocationsBeforeFailure = 1;
		bool failed = false;
		try {
			failing.QueueCollisions();
		} catch (const std::bad_alloc&) {
			failed = true;
		}
		allocationsBeforeFailure = SIZE_MAX;
		Check(failed);
		CheckReleased(failing);
		failing.QueueCollisions();
		Check(failing.queuedBoundingBoxes.size() == 4);
		CheckReleased(failing);
	}
}
