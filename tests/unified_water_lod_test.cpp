#ifdef NDEBUG
#	undef NDEBUG
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace RE
{
	struct NiNode;
	struct BSMultiBoundNode;
	struct BSTriShape;
	struct NiRTTI
	{};
	inline NiRTTI rootRTTI, customRootRTTI, boundRTTI, boundShapeRTTI;
	inline const NiRTTI* NiRTTI_BSMultiBoundNode = &rootRTTI;
	struct NiCloningProcess
	{};
	struct NiUpdateData
	{};
	struct NiObject
	{
		static inline int live = 0;
		unsigned refs = 0;
		NiObject() { ++live; }
		virtual ~NiObject() { --live; }
		virtual const NiRTTI* GetRTTI() const { return nullptr; }
		virtual BSTriShape* AsTriShape() { return nullptr; }
		virtual BSMultiBoundNode* AsMultiBoundNode() { return nullptr; }
		virtual NiObject* CreateClone(NiCloningProcess&) = 0;
		NiObject* Clone()
		{
			NiCloningProcess cloning;
			return CreateClone(cloning);
		}
		void IncRef() { ++refs; }
		void DecRef()
		{
			if (--refs == 0)
				delete this;
		}
	};
	template <class T>
	struct NiPointer
	{
		T* ptr = nullptr;
		NiPointer() = default;
		NiPointer(std::nullptr_t) {}
		explicit NiPointer(T* p) : ptr(p)
		{
			if (ptr)
				ptr->IncRef();
		}
		NiPointer(const NiPointer& other) : NiPointer(other.ptr) {}
		NiPointer(NiPointer&& other) noexcept : ptr(std::exchange(other.ptr, nullptr)) {}
		~NiPointer()
		{
			if (ptr)
				ptr->DecRef();
		}
		NiPointer& operator=(NiPointer other)
		{
			std::swap(ptr, other.ptr);
			return *this;
		}
		T* get() const { return ptr; }
		T* operator->() const { return ptr; }
		explicit operator bool() const { return ptr != nullptr; }
	};
	struct Point
	{
		float x = 0, y = 0, z = 0;
	};
	struct NiAVObject : NiObject
	{
		NiNode* parent = nullptr;
		std::string name;
		bool controllers = false, collisionObject = false;
		unsigned extraDataSize = 0, flags = 0;
		bool GetControllers() const { return controllers; }
		unsigned GetExtraDataSize() const { return extraDataSize; }
		unsigned& GetFlags() { return flags; }
		struct
		{
			Point translate;
			float scale = 1;
		} local, world;
		bool culled = false;
		bool worldUpdated = false;
		int cullWrites = 0;
		virtual NiNode* AsNode() { return nullptr; }
		bool GetAppCulled() const { return culled; }
		void SetAppCulled(bool v)
		{
			culled = v;
			++cullWrites;
		}
		void Update(NiUpdateData&);
	};
	struct BSWaterShaderProperty
	{
		enum class WaterFlag
		{
			kUseCubemapReflections = 1,
			kUseReflections = 2,
			kEnableFlowmap = 4,
			kBlendNormals = 8
		};
		const void* GetRTTI() const { return nullptr; }
		WaterFlag waterFlags{};
	};
	inline BSWaterShaderProperty::WaterFlag& operator|=(BSWaterShaderProperty::WaterFlag& a, BSWaterShaderProperty::WaterFlag b)
	{
		a = static_cast<BSWaterShaderProperty::WaterFlag>(static_cast<int>(a) | static_cast<int>(b));
		return a;
	}
	struct BSTriShape : NiAVObject
	{
		static inline int clonesBeforeFailure = -1;
		int cloneCalls = 0;
		BSTriShape* AsTriShape() override { return this; }
		NiObject* CreateClone(NiCloningProcess&) override
		{
			++cloneCalls;
			if (clonesBeforeFailure == 0)
				return nullptr;
			if (clonesBeforeFailure > 0)
				--clonesBeforeFailure;
			return new BSTriShape;
		}
		struct
		{
			std::shared_ptr<BSWaterShaderProperty> shaderProperty;
		} data;
		auto& GetGeometryRuntimeData() { return data; }
	};
	struct NiNode : NiAVObject
	{
		struct ChildArray : std::vector<NiPointer<NiAVObject>>
		{
			std::size_t size() const
			{
				return std::ranges::count_if(*this, [](const auto& child) { return bool(child); });
			}
			std::size_t free_idx() const { return std::vector<NiPointer<NiAVObject>>::size(); }
			bool empty() const { return size() == 0; }
		} children;
		NiNode* AsNode() override { return this; }
		auto& GetChildren() { return children; }
		void AttachChild(NiAVObject* child, bool)
		{
			assert(child && !child->parent);
			const auto slot = std::ranges::find_if(children, [](const auto& entry) { return !entry; });
			if (slot == children.end())
				children.emplace_back(child);
			else
				*slot = NiPointer<NiAVObject>{ child };
			child->parent = this;
		}
		void DetachChildAt(std::size_t i)
		{
			if (children[i])
				children[i]->parent = nullptr;
			children[i] = {};
		}
		void DetachChild2(NiAVObject* child)
		{
			for (auto i = children.free_idx(); i-- > 0;)
				if (children[i].get() == child)
					DetachChildAt(i);
		}
		NiObject* CreateClone(NiCloningProcess&) override { return new NiNode; }
	};
	struct BSMultiBoundShape : NiObject
	{
		bool returnSelf = false;
		float extent = 1;
		const NiRTTI* GetRTTI() const override { return &boundShapeRTTI; }
		NiObject* CreateClone(NiCloningProcess&) override
		{
			if (returnSelf)
				return this;
			auto copy = new BSMultiBoundShape;
			copy->extent = extent;
			return copy;
		}
	};
	struct BSMultiBound : NiObject
	{
		bool cloneFails = false, returnSelf = false;
		NiPointer<BSMultiBoundShape> data{ new BSMultiBoundShape };
		const NiRTTI* GetRTTI() const override { return &boundRTTI; }
		NiObject* CreateClone(NiCloningProcess& cloning) override
		{
			if (cloneFails)
				return nullptr;
			if (returnSelf)
				return this;
			auto copy = new BSMultiBound;
			copy->data = NiPointer<BSMultiBoundShape>{ static_cast<BSMultiBoundShape*>(data->CreateClone(cloning)) };
			return copy;
		}
	};
	struct BSMultiBoundNode : NiNode
	{
		static inline bool cloneFails = false;
		bool failClone = false, returnSelf = false;
		int cloneCalls = 0;
		const NiRTTI* rtti = &rootRTTI;
		struct
		{
			NiPointer<BSMultiBound> multiBound{ new BSMultiBound };
			int cullingMode = 0;
		} runtimeData;
		auto& GetRuntimeData() { return runtimeData; }
		const auto& GetRuntimeData() const { return runtimeData; }
		const NiRTTI* GetRTTI() const override { return rtti; }
		BSMultiBoundNode* AsMultiBoundNode() override { return this; }
		NiObject* CreateClone(NiCloningProcess& cloning) override
		{
			++cloneCalls;
			if (cloneFails || failClone)
				return nullptr;
			if (returnSelf)
				return this;
			auto copy = new BSMultiBoundNode;
			copy->rtti = rtti;
			copy->name = name;
			copy->flags = flags;
			copy->local = local;
			copy->controllers = controllers;
			copy->collisionObject = collisionObject;
			copy->extraDataSize = extraDataSize;
			copy->runtimeData.cullingMode = runtimeData.cullingMode;
			copy->runtimeData.multiBound = NiPointer<BSMultiBound>{ static_cast<BSMultiBound*>(runtimeData.multiBound->CreateClone(cloning)) };
			for (const auto& child : children) {
				if (!child)
					continue;
				if (auto clonedChild = static_cast<NiAVObject*>(child->CreateClone(cloning)))
					copy->AttachChild(clonedChild, true);
			}
			return copy;
		}
	};
	void NiAVObject::Update(NiUpdateData& data)
	{
		world = local;
		if (parent) {
			assert(parent->worldUpdated);
			world.translate.x += parent->world.translate.x;
			world.translate.y += parent->world.translate.y;
			world.translate.z += parent->world.translate.z;
		}
		worldUpdated = true;
		if (auto node = AsNode())
			for (const auto& child : node->GetChildren())
				if (child)
					child->Update(data);
	}
	struct TESWorldSpace
	{
		bool child = false;
	};
	struct TESWaterForm
	{
		enum class Flag
		{
			kEnableFlowmap,
			kBlendNormals
		};
		struct
		{
			bool any(Flag) const { return false; }
		} flags;
	};
	struct Manager
	{
		TESWorldSpace* worldSpace;
	};
	struct BGSTerrainNode
	{
		Manager* manager;
		int baseCellX = 0, baseCellY = 0;
		uint32_t level = 4;
		uint32_t GetLODLevel() const { return level; }
	};
	struct BGSTerrainChunk
	{
		BGSTerrainNode* terrainNode;
		NiPointer<BSMultiBoundNode> chunk;
		NiPointer<BSMultiBoundNode> waterNode;
		bool doneLoading = true, attached = false, waterAttached = false;
		NiPointer<BSTriShape> landMesh{ new BSTriShape };
	};
	struct BSSpinLockGuard
	{
		static inline int acquisitions = 0;
		int& depth;
		explicit BSSpinLockGuard(int& v) : depth(v)
		{
			++depth;
			++acquisitions;
		}
		~BSSpinLockGuard() { --depth; }
	};
	struct TESWaterSystem
	{
		int lock = 0, removals = 0, enableCalls = 0;
		std::vector<int> waterObjects;
		void RemoveWater(NiAVObject*) { ++removals; }
		void Enable() { ++enableCalls; }
	};
	namespace BSVisit
	{
		enum class BSVisitControl
		{
			kContinue
		};
		template <class F>
		void TraverseScenegraphObjects(NiAVObject* object, F callback)
		{
			if (!object)
				return;
			callback(object);
			if (auto node = object->AsNode())
				for (const auto& child : node->GetChildren()) TraverseScenegraphObjects(child.get(), callback);
		}
	}
}
namespace REX
{
	template <class T>
	struct TEnumSet
	{
		T value;
		TEnumSet(T v) : value(v) {}
		operator T() const { return value; }
		T get() const { return value; }
		template <class... Args>
		bool any(Args... flags) const
		{
			return (static_cast<unsigned>(value) & (static_cast<unsigned>(flags) | ...)) != 0;
		}
		TEnumSet& operator|=(T v)
		{
			value |= v;
			return *this;
		}
	};
}
namespace RE
{
	struct TESObjectCELL
	{
		enum class CellState
		{
			kUnloaded,
			kUnloading,
			kDataLoaded,
			kBuilding3D,
			kUnattached,
			kDetaching,
			kAttaching,
			kAttached
		};
		enum class Flag
		{
			kNone,
			kHasWater = 2
		};
		REX::TEnumSet<CellState> cellState{ CellState::kAttached };
		REX::TEnumSet<Flag> cellFlags{ Flag::kHasWater };
		struct Coordinates
		{
			int cellX = 2, cellY = -1;
		} coordinates;
		const Coordinates* GetCoordinates() const { return &coordinates; }
	};
	struct GridCellArray
	{
		unsigned length = 1;
		TESObjectCELL* cell = nullptr;
		TESObjectCELL** cells = &cell;
		TESObjectCELL* GetCell(int x, int y) const
		{
			assert(cells && x >= 0 && y >= 0 && x < static_cast<int>(length) && y < static_cast<int>(length));
			return cells[x * length + y];
		}
	};
	struct TES
	{
		GridCellArray* gridCells = nullptr;
		int currentGridX = 2, currentGridY = -1;
		TESObjectCELL* interiorCell = nullptr;
	};
}
namespace Util
{
	static unsigned tileVisits = 0;
	void WorldToCell(const RE::Point& pos, int& x, int& y)
	{
		++tileVisits;
		x = static_cast<int>(std::floor(pos.x / 4096.0f));
		y = static_cast<int>(std::floor(pos.y / 4096.0f));
	}
}
namespace SKSE::stl
{
	template <class F>
	struct scope_exit
	{
		F callback;
		explicit scope_exit(F f) : callback(f) {}
		~scope_exit() { callback(); }
	};
}
namespace logger
{
	template <class... Args>
	void warn(const char*, Args&&...)
	{}
	template <class... Args>
	void error(const char*, Args&&...)
	{}
}
namespace globals::game
{
	RE::TESWaterSystem* waterSystem;
	RE::TES* tes = nullptr;
}
namespace globals::rtti
{
	struct
	{
		const void* get() const { return this; }
	} BSWaterShaderPropertyRTTI;
}
namespace REL
{
	template <class T>
	struct Relocation
	{
		T value;
		T get() const { return value; }
	};
	static std::array<std::uint8_t, 0x300> code;
	static unsigned writes = 0;
	constexpr std::uint8_t NOP = 0x90;
	struct ID
	{
		explicit ID(int id) { assert(id == 35561); }
		std::uintptr_t address() const { return reinterpret_cast<std::uintptr_t>(code.data()); }
	};
	static void safe_fill(std::uintptr_t address, std::uint8_t value, int count)
	{
		assert(count == 5);
		++writes;
		std::fill_n(reinterpret_cast<std::uint8_t*>(address), count, value);
	}
}
#include "water_flowmap_patch_under_test.h"
#include "water_lod_ownership_under_test.h"
#include "water_node_cleanup_under_test.h"

struct WaterCache
{
	struct Instruction
	{
		struct
		{
			RE::TESWaterForm* ptr;
		} form;
		int x = 0, y = 0, size = 1;
		float waterHeight = 0;
	};
	std::vector<Instruction> instructions;
	bool available = false;
	struct InstructionResult
	{
		const std::vector<Instruction>* instructions;
	};
	InstructionResult GetInstructions(RE::TESWorldSpace*, int, int, int) const { return { available ? &instructions : nullptr }; }
	void SetCurrentWorldSpace(RE::TESWorldSpace*) {}
};
static const RE::TESWorldSpace* ResolveLODDataWorldSpace(const RE::TESWorldSpace* p) { return p; }
static bool IsChildWorldSpace(const RE::TESWorldSpace* world) { return world && world->child; }
static void QueueDeferredRelease() {}

struct UnifiedWater
{
	struct TES_SetWorldSpace
	{
		static void thunk(RE::TES*, RE::TESWorldSpace*, bool);
		static void func(RE::TES*, RE::TESWorldSpace*, bool) {}
	};
	struct TESWaterSystem_AddLODWater
	{
		static void thunk(RE::TESWaterSystem*, RE::NiAVObject*, RE::TESWorldSpace*, RE::NiNode*, RE::BSMultiBoundNode*, bool);
		static inline decltype(&thunk) func;
	};
	struct BGSTerrainChunk_Attach
	{
		static void thunk(RE::BGSTerrainChunk*);
		static inline decltype(&thunk) func;
	};
	struct BGSTerrainChunk_Detach
	{
		static void thunk(RE::BGSTerrainChunk*);
		static inline decltype(&thunk) func;
	};
	struct BGSTerrainNode_UpdateWaterMeshSubVisibility
	{
		static void thunk(const RE::BGSTerrainNode*, RE::BSMultiBoundNode*);
		static inline decltype(&thunk) func;
	};
	bool ready = true;
	std::atomic_bool exteriorWorldspaceActive{ true };
	std::atomic_bool mapMenuOpen{ false };
	WaterCache* waterCache = nullptr;
	RE::NiPointer<RE::BSTriShape> waterMesh{ new RE::BSTriShape }, optimisedWaterMesh{ new RE::BSTriShape };
	RE::NiPointer<RE::BSMultiBoundNode> waterLODTemplate{ new RE::BSMultiBoundNode };
	RE::NiNode** gWaterLOD = nullptr;
	UnifiedWaterLOD waterLOD;
	std::atomic<RE::TES*> cachedTes{ nullptr };
	std::atomic_bool pendingGridRefresh{ false };
	UnifiedWaterLOD::PendingCells unresolvedWaterCells;
	std::atomic<RE::TESWorldSpace*> currentPlayerWorldSpace{ nullptr };
	int reflectionRetryFrames = 0, materialInitializations = 0;
	int materialsBeforeFailure = -1;
	struct
	{
		bool UseOptimisedMeshes = false;
	} settings;
	struct Capture
	{
		int sources = 0;
		void RegisterSource(RE::BSMultiBoundNode*, const RE::TESWorldSpace*, RE::TESWaterForm*, float) { ++sources; }
		void RemoveSource(RE::BSMultiBoundNode*) { --sources; }
		bool HasSources() const { return sources != 0; }
		void RetireUnused(RE::TESWaterSystem&, void*, void (*)()) {}
	} reflectionCapture;
	bool IsWaterDataReady() const { return ready; }
	bool IsExteriorWorldspaceActive() const { return exteriorWorldspaceActive || IsChildWorldSpace(currentPlayerWorldSpace); }
	void RetireReflectionCapture(bool) {}
	bool IsGeneratedWater(const RE::NiAVObject*) const;
	bool UpdateWaterLODCull();
	void RefreshWaterGrid();
	bool InitializeWaterMaterial(RE::TESWaterSystem& system, RE::BSTriShape* shape, RE::TESWaterForm*, float)
	{
		assert(system.lock == 1 && shape->worldUpdated && !waterLOD.Contains(shape));
		assert(shape->world.translate.x == shape->local.translate.x + 8192.0f);
		assert(shape->world.translate.y == shape->local.translate.y - 4096.0f);
		if (materialsBeforeFailure == 0)
			return false;
		if (materialsBeforeFailure > 0)
			--materialsBeforeFailure;
		++materialInitializations;
		return true;
	}
};
namespace globals::features
{
	static UnifiedWater unifiedWater;
}
#include "water_lod_hooks_under_test.h"
#include "water_lod_visibility_under_test.h"

static int nativeAttach = 0, nativeDetach = 0, nativeVisibility = 0, registrations = 0;
static bool rejectNativeAttach = false;
static void NativeAttach(RE::BGSTerrainChunk* block)
{
	++nativeAttach;
	if (!block || block->attached || !block->doneLoading || !block->chunk || rejectNativeAttach)
		return;
	block->attached = true;
	if (block->waterNode) {
		++registrations;
		block->waterAttached = true;
	}
}
static void NativeDetach(RE::BGSTerrainChunk* block)
{
	++nativeDetach;
	if (block->waterNode) {
		assert(block->waterAttached);
		block->waterAttached = false;
	}
	block->attached = false;
}
static void NativeVisibility(const RE::BGSTerrainNode*, RE::BSMultiBoundNode*) { ++nativeVisibility; }
static int nativeLODRegistrations = 0;
static void NativeAddLODWater(RE::TESWaterSystem* system, RE::NiAVObject* water, RE::TESWorldSpace* world, RE::NiNode* root, RE::BSMultiBoundNode* bound, bool enableHeight)
{
	assert(system == globals::game::waterSystem && water && world && root && bound);
	assert(system->lock == 0);
	assert(water->parent == bound && enableHeight);
	++nativeLODRegistrations;
}

struct Scene
{
	RE::TESWaterSystem system;
	RE::TESWorldSpace world;
	RE::TESWaterForm form;
	RE::Manager manager{ &world };
	RE::BGSTerrainNode node{ &manager };
	RE::NiPointer<RE::BSMultiBoundNode> chunk{ new RE::BSMultiBoundNode }, original{ new RE::BSMultiBoundNode }, lod{ new RE::BSMultiBoundNode };
	RE::NiPointer<RE::BSTriShape> nativeTile{ new RE::BSTriShape };
	RE::NiNode* lodPtr = lod.get();
	RE::BGSTerrainChunk block{ &node, chunk, original };
	WaterCache cache;
	UnifiedWater& uw = globals::features::unifiedWater;
	Scene()
	{
		globals::game::waterSystem = &system;
		uw.ready = true;
		uw.exteriorWorldspaceActive = true;
		uw.mapMenuOpen = false;
		uw.waterCache = &cache;
		uw.gWaterLOD = &lodPtr;
		uw.materialInitializations = 0;
		uw.materialsBeforeFailure = -1;
		chunk->local.translate = { 8192.0f, -4096.0f, 0 };
		original->AttachChild(nativeTile.get(), true);
		chunk->AttachChild(original.get(), true);
	}
	void Attach() { UnifiedWater::BGSTerrainChunk_Attach::thunk(&block); }
	void Detach() { UnifiedWater::BGSTerrainChunk_Detach::thunk(&block); }
	void Update()
	{
		if (uw.UpdateWaterLODCull())
			uw.RefreshWaterGrid();
	}
	void FinishLoading()
	{
		uw.pendingGridRefresh = true;
		Update();
	}
	void Ready()
	{
		cache.available = true;
		cache.instructions.push_back({ { &form } });
	}
	void CheckNative() const
	{
		assert(block.waterNode.get() == original.get() && original->parent == chunk.get());
		assert(original->children.size() == 1 && original->children.front().get() == nativeTile.get());
		assert(!uw.IsGeneratedWater(original.get()) && !uw.IsGeneratedWater(nativeTile.get()));
	}
	~Scene()
	{
		if (block.attached)
			Detach();
		assert(uw.reflectionCapture.sources == 0 && system.lock == 0);
		uw.gWaterLOD = nullptr;
		uw.waterCache = nullptr;
		uw.cachedTes = nullptr;
		uw.currentPlayerWorldSpace = nullptr;
		uw.pendingGridRefresh = false;
		uw.unresolvedWaterCells.clear();
		globals::game::tes = nullptr;
		globals::game::waterSystem = nullptr;
	}
};

static void TestFallbacks()
{
	for (int mode = 0; mode < 9; ++mode) {
		Scene s;
		if (mode == 1)
			s.uw.ready = false;
		if (mode >= 2)
			s.cache.available = true;
		if (mode == 3)
			s.cache.instructions.push_back({ { nullptr } });
		if (mode >= 4)
			s.Ready();
		if (mode == 4)
			RE::BSMultiBoundNode::cloneFails = true;
		if (mode == 5) {
			s.cache.instructions.push_back({ { &s.form } });
			RE::BSTriShape::clonesBeforeFailure = 1;
		}
		if (mode == 6)
			s.uw.gWaterLOD = nullptr;
		if (mode == 7)
			globals::game::waterSystem = nullptr;
		if (mode == 8)
			s.original->runtimeData.multiBound->cloneFails = true;
		const int before = registrations;
		s.Attach();
		s.CheckNative();
		assert(registrations == before + 1 && s.uw.materialInitializations == 0);
		UnifiedWater::BGSTerrainNode_UpdateWaterMeshSubVisibility::thunk(&s.node, s.original.get());
		assert(nativeVisibility == mode + 1);
		s.Detach();
		s.CheckNative();
		assert(s.system.removals == 0);
		RE::BSMultiBoundNode::cloneFails = false;
		RE::BSTriShape::clonesBeforeFailure = -1;
	}
}

static void TestRootOnlyCloning()
{
	Scene s;
	s.original->name = "Terrain water";
	s.original->flags = 0x120;
	s.original->local.scale = 2;
	s.original->local.translate = { 10, 20, 30 };
	s.original->runtimeData.cullingMode = 3;
	s.original->runtimeData.multiBound->data->extent = 8192;
	const auto templateBound = s.uw.waterLODTemplate->runtimeData.multiBound.get();
	{
		auto root = UnifiedWaterLOD::CloneRoot(s.original.get(), s.uw.waterLODTemplate.get());
		assert(root && root->children.empty() && s.nativeTile->cloneCalls == 0);
		assert(root->name == s.original->name && root->flags == s.original->flags);
		assert(root->local.scale == 2 && root->local.translate.z == 30);
		assert(root->runtimeData.cullingMode == 3 && root->runtimeData.multiBound->data->extent == 8192);
		assert(root->runtimeData.multiBound.get() != s.original->runtimeData.multiBound.get());
		assert(root->runtimeData.multiBound.get() != templateBound);
		assert(root->runtimeData.multiBound->data.get() != s.original->runtimeData.multiBound->data.get());
		root->runtimeData.multiBound->data->extent = 1;
		assert(s.original->runtimeData.multiBound->data->extent == 8192 && templateBound->data->extent == 1);
		s.CheckNative();
	}
	s.original->runtimeData.multiBound->cloneFails = true;
	assert(!UnifiedWaterLOD::CloneRoot(s.original.get(), s.uw.waterLODTemplate.get()));
	s.CheckNative();
	s.original->runtimeData.multiBound->cloneFails = false;
	const auto nativeClones = s.nativeTile->cloneCalls;
	for (int mode = 0; mode < 6; ++mode) {
		s.original->controllers = mode == 0;
		s.original->collisionObject = mode == 1;
		s.original->extraDataSize = mode == 2 ? 1 : 0;
		s.original->rtti = mode == 3 ? &RE::customRootRTTI : &RE::rootRTTI;
		s.uw.waterLODTemplate->controllers = mode == 4;
		auto root = UnifiedWaterLOD::CloneRoot(s.original.get(), mode == 5 ? nullptr : s.uw.waterLODTemplate.get());
		assert(root && root->children.size() == 1 && s.nativeTile->cloneCalls == nativeClones + mode + 1);
		s.CheckNative();
	}
	s.uw.waterLODTemplate->controllers = false;
	RE::NiPointer<RE::BSMultiBoundNode> nonemptyTemplate{ new RE::BSMultiBoundNode };
	RE::NiPointer<RE::BSTriShape> templateTile{ new RE::BSTriShape };
	nonemptyTemplate->AttachChild(templateTile.get(), true);
	auto root = UnifiedWaterLOD::CloneRoot(s.original.get(), nonemptyTemplate.get());
	assert(root && root->children.size() == 1 && s.nativeTile->cloneCalls == nativeClones + 7 && templateTile->cloneCalls == 0);
}

static void TestInvalidClones()
{
	Scene s;
	assert(!UnifiedWaterLOD::CloneRoot(nullptr, s.uw.waterLODTemplate.get()));
	for (int mode = 0; mode < 3; ++mode) {
		s.uw.waterLODTemplate->failClone = mode == 0;
		s.uw.waterLODTemplate->returnSelf = mode == 1;
		const auto bound = s.uw.waterLODTemplate->runtimeData.multiBound;
		if (mode == 2)
			s.uw.waterLODTemplate->runtimeData.multiBound = {};
		auto root = UnifiedWaterLOD::CloneRoot(s.original.get(), s.uw.waterLODTemplate.get());
		assert(root && root->children.size() == 1 && s.nativeTile->cloneCalls == mode + 1);
		s.uw.waterLODTemplate->runtimeData.multiBound = bound;
		s.CheckNative();
	}
	s.uw.waterLODTemplate->failClone = s.uw.waterLODTemplate->returnSelf = false;
	for (bool useTemplate : { false, true }) {
		for (int mode = 0; mode < 4; ++mode) {
			const auto bound = s.original->runtimeData.multiBound;
			const auto shape = bound->data;
			if (mode == 0)
				s.original->runtimeData.multiBound = {};
			if (mode == 1)
				bound->data = {};
			bound->returnSelf = mode == 2;
			shape->returnSelf = mode == 3;
			const auto cloneCalls = s.original->cloneCalls;
			assert(!UnifiedWaterLOD::CloneRoot(s.original.get(), useTemplate ? s.uw.waterLODTemplate.get() : nullptr));
			if (mode < 2)
				assert(s.original->cloneCalls == cloneCalls);
			s.original->runtimeData.multiBound = bound;
			bound->data = shape;
			bound->returnSelf = shape->returnSelf = false;
			s.CheckNative();
		}
	}
}

static void TestSparseCleanup()
{
	RE::NiPointer<RE::NiNode> root{ new RE::NiNode }, nested{ new RE::NiNode };
	RE::NiPointer<RE::BSTriShape> first{ new RE::BSTriShape }, last{ new RE::BSTriShape };
	root->AttachChild(first.get(), true);
	root->AttachChild(nested.get(), true);
	root->DetachChildAt(0);
	nested->AttachChild(last.get(), true);
	assert(root->GetChildren().size() == 1 && root->GetChildren().free_idx() == 2);
	ClearWaterNodeChildren(root.get(), nullptr);
	assert(!nested->parent && root->children.empty());
	assert(nested->children.size() == 1 && last->parent == nested.get());
	root->AttachChild(first.get(), true);
	root->AttachChild(nested.get(), true);
	root->DetachChildAt(0);
	RE::TESWaterSystem system;
	ClearWaterNodeChildren(root.get(), &system);
	assert(root->children.empty() && nested->children.empty() && system.removals == 2);
	assert(!nested->parent && !last->parent);
	root->AttachChild(first.get(), true);
	root->AttachChild(nested.get(), true);
	root->DetachChildAt(0);
	root->children.emplace_back(nested.get());
	DetachAllChildOccurrences(root.get(), nested.get());
	assert(root->children.empty() && !nested->parent);
}

static void TestPreviouslyRegisteredWater()
{
	Scene s;
	s.Ready();
	s.chunk->DetachChild2(s.original.get());
	s.lod->AttachChild(s.original.get(), true);
	s.block.waterAttached = true;
	s.Attach();
	assert(s.original->parent == nullptr && s.system.removals == 2);
	assert(s.lod->children.size() == 1 && s.lod->children.front().get() == s.block.waterNode.get());
	s.Detach();
	s.CheckNative();
	assert(s.lod->children.empty());
}

static void TestInitializationFailure()
{
	for (int successfulTiles : { 0, 1 }) {
		Scene s;
		s.Ready();
		s.cache.instructions.push_back({ { &s.form } });
		s.uw.materialsBeforeFailure = successfulTiles;
		const int before = registrations;
		s.Attach();
		s.CheckNative();
		assert(s.uw.materialInitializations == successfulTiles && registrations == before + 1);
		assert(s.system.removals == 0 && s.uw.reflectionCapture.sources == 0 && s.lod->children.empty());
	}
	Scene s;
	s.Ready();
	rejectNativeAttach = true;
	s.Attach();
	s.CheckNative();
	assert(!s.block.attached && !s.block.waterAttached && s.system.removals == 0 && s.lod->children.empty());
	rejectNativeAttach = false;
	s.Attach();
	assert(s.block.waterNode.get() != s.original.get());
}

static void TestVisibilityAndReparentedDetach()
{
	Scene s;
	s.Ready();
	s.uw.exteriorWorldspaceActive = false;
	s.uw.UpdateWaterLODCull();
	s.Attach();
	assert(s.block.waterNode->culled);
	const auto writes = s.block.waterNode->cullWrites;
	const auto acquisitions = RE::BSSpinLockGuard::acquisitions;
	for (int frame = 0; frame < 120; ++frame) s.uw.UpdateWaterLODCull();
	assert(s.block.waterNode->cullWrites == writes && RE::BSSpinLockGuard::acquisitions == acquisitions);
	s.uw.mapMenuOpen = true;
	s.uw.UpdateWaterLODCull();
	assert(!s.block.waterNode->culled && s.block.waterNode->cullWrites == writes + 1);
	RE::NiPointer<RE::BSMultiBoundNode> replacement{ s.block.waterNode }, otherParent{ new RE::BSMultiBoundNode };
	s.lod->DetachChild2(replacement.get());
	otherParent->AttachChild(replacement.get(), true);
	UnifiedWater::TESWaterSystem_AddLODWater::thunk(&s.system, replacement->children.front().get(), &s.world, s.lod.get(), replacement.get(), true);
	assert(replacement->parent == otherParent.get() && s.lod->children.empty());
	s.Detach();
	assert(!replacement->parent && otherParent->children.empty() && !s.uw.IsGeneratedWater(replacement.get()));
	s.CheckNative();
}

static void TestLODRegistrationGate()
{
	Scene s;
	UnifiedWater::TESWaterSystem_AddLODWater::thunk(&s.system, s.nativeTile.get(), &s.world, s.lod.get(), s.original.get(), true);
	assert(nativeLODRegistrations == 1);
	s.Ready();
	s.Attach();
	auto* water = s.block.waterNode.get();
	UnifiedWater::TESWaterSystem_AddLODWater::thunk(&s.system, water->children.front().get(), &s.world, s.lod.get(), water, true);
	UnifiedWater::TESWaterSystem_AddLODWater::thunk(&s.system, water, &s.world, s.lod.get(), water, false);
	assert(nativeLODRegistrations == 1 && water->parent == s.lod.get());
	s.Detach();
	UnifiedWater::TESWaterSystem_AddLODWater::thunk(&s.system, s.nativeTile.get(), &s.world, s.lod.get(), s.original.get(), true);
	assert(nativeLODRegistrations == 2);
}

static void TestWaterCellCoverage()
{
	using State = RE::TESObjectCELL::CellState;
	RE::TESObjectCELL cell;
	RE::GridCellArray grid{ 1, &cell };
	RE::TES tes{ &grid };
	for (const auto state : { State::kUnloaded, State::kUnloading, State::kDataLoaded, State::kBuilding3D,
			 State::kUnattached, State::kDetaching, State::kAttaching, State::kAttached }) {
		cell.cellState = state;
		const bool ready = state == State::kAttaching || state == State::kAttached;
		assert(GetWaterCellCoverage(&tes, 2, -1) == (ready ? WaterCellCoverage::Covered : WaterCellCoverage::Pending));
	}
	cell.cellFlags = RE::TESObjectCELL::Flag::kNone;
	assert(GetWaterCellCoverage(&tes, 2, -1) == WaterCellCoverage::Uncovered);
	cell.cellFlags = RE::TESObjectCELL::Flag::kHasWater;
	cell.coordinates.cellX = 3;
	assert(GetWaterCellCoverage(&tes, 2, -1) == WaterCellCoverage::Pending);
	assert(GetWaterCellCoverage(&tes, 3, -1) == WaterCellCoverage::Uncovered);
	grid.cell = nullptr;
	assert(GetWaterCellCoverage(&tes, 2, -1) == WaterCellCoverage::Pending);
}

static void TestRetainedGridVisibility()
{
	Scene s;
	RE::TESObjectCELL cell;
	RE::GridCellArray grid{ 1, &cell };
	RE::TES tes{ &grid };
	globals::game::tes = &tes;
	UnifiedWater::TES_SetWorldSpace::thunk(&tes, &s.world, true);
	s.Ready();
	s.cache.instructions.push_back({ { &s.form }, 1, 0 });
	s.Attach();
	auto* water = s.block.waterNode.get();
	const auto& tiles = water->children;
	assert(tiles.front()->culled && !tiles.back()->culled);

	UnifiedWater::TES_SetWorldSpace::thunk(&tes, nullptr, false);
	s.Update();
	s.lod->DetachChild2(water);
	s.block.waterAttached = false;
	cell.coordinates.cellX = tes.currentGridX = 3;
	UnifiedWater::TESWaterSystem_AddLODWater::thunk(&s.system, tiles.front().get(), &s.world, s.lod.get(), water, true);
	s.block.waterAttached = true;
	UnifiedWater::TES_SetWorldSpace::thunk(&tes, &s.world, true);
	s.Update();
	assert(water->parent == s.lod.get() && !water->culled);
	assert(!tiles.front()->culled && tiles.back()->culled);

	// The loading screen may close before the engine reattaches water.
	s.lod->DetachChild2(water);
	s.block.waterAttached = false;
	s.block.landMesh->SetAppCulled(true);
	s.FinishLoading();
	s.block.landMesh->SetAppCulled(false);
	cell.coordinates.cellX = tes.currentGridX = 2;
	UnifiedWater::TESWaterSystem_AddLODWater::thunk(&s.system, tiles.front().get(), &s.world, s.lod.get(), water, true);
	s.block.waterAttached = true;
	s.Update();
	assert(!water->culled && tiles.front()->culled && !tiles.back()->culled);

	tes.gridCells = nullptr;
	s.FinishLoading();
	assert(s.uw.pendingGridRefresh);
	tes.gridCells = &grid;
	grid.cells = nullptr;
	s.Update();
	assert(s.uw.pendingGridRefresh);
	grid.cells = &grid.cell;
	grid.length = 0;
	s.Update();
	assert(s.uw.pendingGridRefresh);
	grid.length = 1;
	cell.cellFlags = RE::TESObjectCELL::Flag::kNone;
	s.Update();
	assert(!tiles.front()->culled && !tiles.back()->culled && !s.uw.pendingGridRefresh);
	const auto locks = RE::BSSpinLockGuard::acquisitions;
	for (int frame = 0; frame < 120; ++frame) s.Update();
	assert(RE::BSSpinLockGuard::acquisitions == locks);
}

static void TestUnresolvedGridCells()
{
	for (const bool child : { false, true }) {
		Scene s;
		RE::TESObjectCELL first, second;
		second.coordinates.cellX = 3;
		RE::TESObjectCELL* slots[9]{};
		RE::GridCellArray grid{ 3, nullptr, slots };
		RE::TES tes{ &grid };
		s.world.child = child;
		UnifiedWater::TES_SetWorldSpace::thunk(&tes, &s.world, true);
		assert(s.system.enableCalls == (child ? 1 : 0));
		s.Ready();
		s.cache.instructions.push_back({ { &s.form }, 1, 0 });
		s.Attach();
		const auto& tiles = s.block.waterNode->children;
		s.FinishLoading();
		const auto visits = Util::tileVisits;
		const auto locks = RE::BSSpinLockGuard::acquisitions;
		for (int frame = 0; frame < 120; ++frame) s.Update();
		assert(Util::tileVisits == visits && RE::BSSpinLockGuard::acquisitions == locks);
		slots[7] = &second;
		s.Update();
		assert(!tiles.front()->culled && tiles.back()->culled);
		slots[4] = &first;
		s.Update();
		assert(tiles.front()->culled && tiles.back()->culled);
	}
}

static void TestChildWorldGridVisibility()
{
	for (const int level : { 4, 8 }) {
		Scene s;
		RE::TESObjectCELL cell;
		RE::GridCellArray grid{ 1, &cell };
		RE::TES tes{ &grid };
		s.world.child = true;
		UnifiedWater::TES_SetWorldSpace::thunk(&tes, &s.world, true);
		s.node.level = level;
		s.Ready();
		if (level == 8)
			s.cache.instructions.front().size = 2;
		s.Attach();
		auto* tile = s.block.waterNode->children.front().get();
		assert(tile->culled == (level == 4));
		if (level == 8) {
			// A covered centre cell cannot replace the rest of a merged tile.
			cell.coordinates = { 3, 0 };
			tes.currentGridX = 3;
			tes.currentGridY = 0;
			s.FinishLoading();
			assert(!tile->culled && !s.uw.pendingGridRefresh);
			continue;
		}
		cell.cellState = RE::TESObjectCELL::CellState::kUnattached;
		s.FinishLoading();
		assert(!tile->culled && s.uw.unresolvedWaterCells.size() == 1);
		cell.cellState = RE::TESObjectCELL::CellState::kAttached;
		s.Update();
		assert(tile->culled && s.uw.unresolvedWaterCells.empty());
	}
}

static void TestWaterOnlyReattachment()
{
	Scene s;
	s.Ready();
	s.cache.instructions.push_back({ { &s.form }, 1, 0 });
	s.Attach();
	auto* water = s.block.waterNode.get();
	const auto registrationsBefore = nativeLODRegistrations;
	const auto enableBefore = s.system.enableCalls;
	water->children.back()->SetAppCulled(true);
	for (int visit = 1; visit <= 3; ++visit) {
		// Native terrain selection can change while the water layer is detached.
		const bool terrainHidden = visit == 2;
		s.uw.exteriorWorldspaceActive = false;
		s.uw.UpdateWaterLODCull();
		// Native RemoveLODWater detaches the common parent while terrain stays attached.
		s.lod->DetachChild2(water);
		s.block.waterAttached = false;
		s.block.landMesh->SetAppCulled(terrainHidden);
		assert(s.block.attached && !water->parent && water->culled);
		water->worldUpdated = false;
		auto* first = water->children.front().get();
		UnifiedWater::TESWaterSystem_AddLODWater::thunk(&s.system, first, &s.world, s.lod.get(), s.original.get(), true);
		UnifiedWater::TESWaterSystem_AddLODWater::thunk(&s.system, first, &s.world, s.chunk.get(), water, true);
		assert(!water->parent && !s.original->parent && !water->worldUpdated);

		// AttachWater calls AddLODWater once per tile and marks the chunk attached itself.
		for (const auto& tile : water->children) {
			UnifiedWater::TESWaterSystem_AddLODWater::thunk(&s.system, tile.get(), &s.world, s.lod.get(), water, true);
			s.block.waterAttached = true;
		}
		assert(water->parent == s.lod.get() && s.lod->children.size() == 1 && water->worldUpdated);
		assert(s.system.enableCalls == enableBefore + visit && nativeLODRegistrations == registrationsBefore);
		assert(water->culled && s.uw.materialInitializations == 2 && s.uw.reflectionCapture.sources == 1);
		s.uw.exteriorWorldspaceActive = true;
		s.uw.UpdateWaterLODCull();
		assert(water->culled == terrainHidden && !water->children.front()->culled && water->children.back()->culled);
	}
	s.Detach();
	s.CheckNative();
	assert(s.lod->children.empty());
}

static void TestInitialTerrainVisibility()
{
	for (const bool hasLand : { false, true }) {
		Scene s;
		s.Ready();
		if (hasLand)
			s.block.landMesh->SetAppCulled(true);
		else
			s.block.landMesh = nullptr;
		s.Attach();
		assert(s.block.waterNode->culled == hasLand);
		s.uw.exteriorWorldspaceActive = false;
		s.uw.UpdateWaterLODCull();
		assert(s.block.waterNode->culled);
		s.uw.mapMenuOpen = true;
		s.uw.UpdateWaterLODCull();
		assert(s.block.waterNode->culled == hasLand);
	}
}

static void TestCachePublicationAndReload()
{
	Scene s;
	s.Attach();
	s.Ready();
	const int registered = registrations;
	s.Attach();
	s.CheckNative();  // Publication does not replace an already attached native block.
	assert(registrations == registered);
	s.Detach();
	s.Attach();
	assert(s.block.waterNode.get() != s.original.get() && s.uw.materialInitializations == 1);
	assert(registrations == registered && s.uw.IsGeneratedWater(s.block.waterNode.get()));
	assert(s.original->children.front().get() == s.nativeTile.get());
	assert(s.block.waterNode->parent == s.lod.get() && s.original->parent == nullptr);
	assert(s.nativeTile->cloneCalls == 0);
	RE::TESObjectCELL cell;
	RE::GridCellArray grid{ 1, &cell };
	RE::TES tes{ &grid };
	globals::game::tes = &tes;
	UnifiedWater::BGSTerrainNode_UpdateWaterMeshSubVisibility::thunk(&s.node, s.block.waterNode.get());
	assert(s.block.waterNode->children.front()->culled);
	// A native sibling keeps its own visibility while generated water is hidden.
	RE::NiPointer<RE::BSMultiBoundNode> sibling{ new RE::BSMultiBoundNode };
	s.lod->AttachChild(sibling.get(), true);
	s.uw.exteriorWorldspaceActive = false;
	s.uw.UpdateWaterLODCull();
	assert(s.block.waterNode->culled && !sibling->culled && !s.lod->culled);
	s.uw.mapMenuOpen = true;
	s.uw.UpdateWaterLODCull();
	assert(!s.block.waterNode->culled);
	s.Detach();
	s.CheckNative();
	assert(s.lod->children.size() == 1 && s.system.removals == 3);
	s.Attach();
	assert(s.nativeTile->cloneCalls == 0 && s.block.waterNode.get() != s.original.get());
	s.Detach();
	s.cache.available = false;
	s.Attach();
	s.CheckNative();
	assert(registrations == registered + 1);
}

static void TestFlowmapPatchPreflight()
{
	REL::code.fill(0xCC);
	const std::array offsets{ 0x1B7, 0x1EA, 0x202 };
	for (const auto i : offsets) REL::code[i] = 0xE8;
	REL::code[offsets.back()] = 0xCC;
	assert(!DisableVanillaFlowmapUpdates() && REL::writes == 0);
	REL::code[offsets.back()] = 0xE8;
	assert(DisableVanillaFlowmapUpdates() && REL::writes == 3);
	for (std::size_t i = 0; i < REL::code.size(); ++i) {
		const bool patched = std::ranges::any_of(offsets, [&](int offset) { return i >= static_cast<std::size_t>(offset) && i < static_cast<std::size_t>(offset + 5); });
		assert(REL::code[i] == (patched ? REL::NOP : 0xCC));
	}
	assert(DisableVanillaFlowmapUpdates() && REL::writes == 3);
}

int main()
{
	TestFlowmapPatchPreflight();
	UnifiedWater::BGSTerrainChunk_Attach::func = NativeAttach;
	UnifiedWater::BGSTerrainChunk_Detach::func = NativeDetach;
	UnifiedWater::BGSTerrainNode_UpdateWaterMeshSubVisibility::func = NativeVisibility;
	UnifiedWater::TESWaterSystem_AddLODWater::func = NativeAddLODWater;
	const auto live = RE::NiObject::live;
	TestFallbacks();
	TestRootOnlyCloning();
	TestInvalidClones();
	TestSparseCleanup();
	TestCachePublicationAndReload();
	TestPreviouslyRegisteredWater();
	TestInitializationFailure();
	TestVisibilityAndReparentedDetach();
	TestLODRegistrationGate();
	TestWaterCellCoverage();
	TestRetainedGridVisibility();
	TestUnresolvedGridCells();
	TestChildWorldGridVisibility();
	TestWaterOnlyReattachment();
	TestInitialTerrainVisibility();
	assert(RE::NiObject::live == live);
	std::cout << "Water LOD: native fallback, replacement, publication, reload, visibility and patch preflight passed\n";
}
