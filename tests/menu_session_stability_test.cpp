#define NOMINMAX
#include "Diagnostics/EngineUpdateSampler.h"
#include "Diagnostics/ThreadCpuSnapshotRuntime.h"

#include <array>
#include <atomic>
#include <barrier>
#include <cmath>
#include <cstdio>
#include <functional>
#include <thread>
#include <vector>

static thread_local bool onGameThread = false;
static std::atomic<unsigned> offThreadNativeAccesses = 0;
static unsigned originalGameUpdates = 0;
static unsigned settingLookups = 0;
static unsigned retiredSettingReads = 0;
static unsigned wrongRuntimeAccesses = 0;
static unsigned cameraLayoutAccesses = 0;
namespace REL
{
	struct Module
	{
		static inline bool vr = false;
		static bool IsVR() { return vr; }
	};
}
namespace RE
{
	enum CameraState : unsigned
	{
		kFirstPerson,
		kAutoVanity,
		kVATS,
		kFree,
		kIronSights,
		kFurniture,
		kPCTransition,
		kTween,
		kAnimated,
		kThirdPerson,
		kMount,
		kBleedout,
		kDragon,
		kVR = 9,
		kVRThirdPerson,
		kVRMount,
		kVRBleedout,
		kVRDragon,
		kVRTotal
	};
	struct TESCameraState
	{
		CameraState id = kFirstPerson;
		unsigned references = 0;
		void IncRef() { ++references; }
		void DecRef() { --references; }
	};
	template <class T>
	class BSTSmartPointer
	{
	public:
		BSTSmartPointer() = default;
		explicit BSTSmartPointer(T* value) { reset(value); }
		BSTSmartPointer(const BSTSmartPointer& other) { reset(other.get()); }
		~BSTSmartPointer() { reset(); }
		BSTSmartPointer& operator=(const BSTSmartPointer& other)
		{
			reset(other.get());
			return *this;
		}
		void reset(T* value = nullptr)
		{
			if (value)
				value->IncRef();
			if (pointer)
				pointer->DecRef();
			pointer = value;
		}
		T* get() const { return pointer; }
		T* operator->() const { return pointer; }
		explicit operator bool() const { return pointer != nullptr; }

	private:
		T* pointer = nullptr;
	};
	struct Main
	{};

	struct Setting
	{
		struct
		{
			float f = 120.0f;
		} data;
		bool retired = false;
		float GetFloat() const
		{
			if (retired)
				++retiredSettingReads;
			return data.f;
		}
	};
	Setting setting;
	Setting* resolvedSetting = &setting;
	bool settingAvailable = true;
	Setting* GetINISetting(const char*)
	{
		if (!onGameThread)
			++offThreadNativeAccesses;
		++settingLookups;
		return settingAvailable ? resolvedSetting : nullptr;
	}
	struct PlayerCamera
	{
		struct CameraRuntime
		{
			std::array<TESCameraState, kVRTotal> states;
			std::array<BSTSmartPointer<TESCameraState>, kVRTotal> cameraStates;
			std::vector<TESCameraState*> tempReturnStates;
			CameraRuntime()
			{
				for (unsigned i = 0; i < states.size(); ++i) {
					states[i].id = static_cast<CameraState>(i);
					cameraStates[i].reset(&states[i]);
				}
			}
			~CameraRuntime()
			{
				for (auto* state : tempReturnStates)
					if (state)
						state->DecRef();
			}
		} flat, vr;
		BSTSmartPointer<TESCameraState> currentState{ flat.cameraStates[kFirstPerson] };
		unsigned vanityEntries = 0;
		bool rejectStateChanges = false;
		std::function<void()> onSetState;
		struct Runtime
		{
			float idleTimer = 0.01f;
			bool allowAutoVanityMode = true;
		} runtime;
		static inline PlayerCamera* singleton = nullptr;
		static PlayerCamera* GetSingleton()
		{
			if (!onGameThread)
				++offThreadNativeAccesses;
			return singleton;
		}
		Runtime& GetRuntimeData2() { return runtime; }
		CameraRuntime& GetRuntimeData()
		{
			++cameraLayoutAccesses;
			wrongRuntimeAccesses += REL::Module::IsVR();
			return flat;
		}
		CameraRuntime* GetVRRuntimeData()
		{
			++cameraLayoutAccesses;
			wrongRuntimeAccesses += !REL::Module::IsVR();
			return &vr;
		}
		CameraRuntime& ActiveRuntime() { return REL::Module::IsVR() ? vr : flat; }
		void SetState(TESCameraState* state)
		{
			if (!onGameThread)
				++offThreadNativeAccesses;
			if (!rejectStateChanges)
				currentState.reset(state);
			if (onSetState)
				onSetState();
		}
		void EnterVanity()
		{
			auto& data = ActiveRuntime();
			data.tempReturnStates.push_back(currentState.get());
			currentState->IncRef();
			currentState = data.cameraStates[kAutoVanity];
			++vanityEntries;
		}
		void Advance(float seconds)
		{
			if (!currentState || currentState->id == kAutoVanity)
				return;
			runtime.idleTimer += seconds;
			if (runtime.allowAutoVanityMode && runtime.idleTimer > resolvedSetting->GetFloat())
				EnterVanity();
		}
	};
}
namespace logger
{
	template <class... Args>
	void info(const char*, Args...)
	{}
	template <class... Args>
	void warn(const char*, Args...)
	{}
	void error(const char*) {}
}
#include "../src/Utils/VanityCamera.cpp"

namespace REL
{
	template <class Signature>
	using Relocation = std::function<Signature>;
}
namespace globals
{
	struct FrameState
	{
		std::atomic_uint32_t frameCountAtomic{ 1 };
	} frameState;
	auto* state = &frameState;
}

namespace globals::features
{
	struct Upscaling
	{
		unsigned combatUpdates = 0;
		bool afterGameUpdate = true;
		void UpdateNeuralCombatState()
		{
			if (!onGameThread)
				++offThreadNativeAccesses;
			afterGameUpdate &= originalGameUpdates == combatUpdates + 1;
			++combatUpdates;
		}
	} upscaling;
}
#include "menu_game_update_under_test.h"

static unsigned gameUpdates = 0;
static void GameUpdate(float seconds = 0.0f)
{
	onGameThread = true;
	Main_Update::thunk(nullptr, seconds);
	onGameThread = false;
	++gameUpdates;
}

struct Menu
{
	bool mainOpen = false, editorOpen = false, modal = false;
	Util::VanityCameraSuppressionLease vanityCameraSuppression;
	bool IsMenuSessionOpen() const { return mainOpen || editorOpen; }
	bool ShouldSwallowInput() const { return IsMenuSessionOpen() || modal; }
	void UpdateIdleCameraSuppression();
};
#include "menu_idle_camera_under_test.h"

static bool Check(bool result, const char* description)
{
	if (!result)
		std::printf("FAIL: %s\n", description);
	return result;
}

static bool CheckOrbitTransitions()
{
	bool passed = true;
	auto* originalCamera = RE::PlayerCamera::singleton;
	using Status = Util::VanityCameraSuppressionLease::Status;
	for (bool isVR : { false, true }) {
		REL::Module::vr = isVR;
		RE::PlayerCamera camera;
		RE::PlayerCamera::singleton = &camera;
		auto& data = camera.ActiveRuntime();
		camera.currentState = data.cameraStates[RE::kFirstPerson];
		const float delay = RE::setting.GetFloat();
		Util::VanityCameraSuppressionLease lease;
		camera.runtime.idleTimer = delay - 0.001f;
		lease.Request();
		GameUpdate(0.01f);
		passed &= Check(lease.IsActive() && camera.vanityEntries == 0,
			"opening just before the idle deadline prevents orbit entry in flat and VR layouts");
		lease.Release();
		GameUpdate(0.01f);
		passed &= Check(camera.vanityEntries == 0 && camera.runtime.idleTimer == 0.01f,
			"closing starts a fresh interval before the next native camera tick");
		GameUpdate(delay);
		passed &= Check(camera.vanityEntries == 1,
			"ordinary idle orbit resumes only after the restored delay elapses");
		lease.Request();
		GameUpdate();
		passed &= Check(lease.IsActive() && camera.currentState.get() == data.cameraStates[RE::kFirstPerson].get() && data.tempReturnStates.empty(),
			"opening during an orbit restores the saved first-person state and consumes its return entry");

		for (auto state : { isVR ? RE::kVRThirdPerson : RE::kThirdPerson, RE::kFree, RE::kFurniture, RE::kAnimated }) {
			camera.currentState = data.cameraStates[state];
			GameUpdate();
			passed &= Check(camera.currentState.get() == data.cameraStates[state].get(),
				"suppression leaves non-vanity camera modes unchanged");
			auto* previous = camera.currentState.get();
			const unsigned references = previous->references;
			auto* nestedReturn = data.cameraStates[RE::kFirstPerson].get();
			data.tempReturnStates.push_back(nestedReturn);
			nestedReturn->IncRef();
			camera.EnterVanity();
			GameUpdate();
			passed &= Check(camera.currentState.get() == previous && previous->references == references &&
								data.tempReturnStates.size() == 1 && data.tempReturnStates.back() == nestedReturn,
				"orbit recovery preserves the prior camera, its ownership, and deeper return states");
			data.tempReturnStates.pop_back();
			nestedReturn->DecRef();
		}

		camera.EnterVanity();
		camera.rejectStateChanges = true;
		const auto* returnState = data.tempReturnStates.back();
		const unsigned returnReferences = returnState->references;
		GameUpdate();
		passed &= Check(lease.GetStatus() == Status::Unavailable && data.tempReturnStates.size() == 1 &&
							data.tempReturnStates.back() == returnState && returnState->references == returnReferences,
			"a rejected camera transition retains its return state and reports suppression unavailable");
		camera.rejectStateChanges = false;
		GameUpdate();
		passed &= Check(lease.IsActive() && camera.currentState.get() == returnState && data.tempReturnStates.empty(),
			"a rejected orbit transition can recover on the next game update");

		camera.currentState = data.cameraStates[RE::kAutoVanity];
		data.tempReturnStates.push_back(nullptr);
		GameUpdate();
		passed &= Check(lease.GetStatus() == Status::Unavailable && data.tempReturnStates.size() == 1,
			"an invalid return state is preserved without claiming the orbit stopped");
		data.tempReturnStates.pop_back();
		GameUpdate();
		passed &= Check(lease.IsActive() && camera.currentState.get() == data.cameraStates[RE::kFirstPerson].get(),
			"an empty return stack uses the native first-person fallback");
		lease.Release();
		GameUpdate();
	}
	REL::Module::vr = false;
	RE::PlayerCamera::singleton = originalCamera;
	return passed;
}

static bool CheckCameraCallbacks()
{
	bool passed = true;
	auto* originalCamera = RE::PlayerCamera::singleton;
	using Status = Util::VanityCameraSuppressionLease::Status;
	for (bool isVR : { false, true }) {
		REL::Module::vr = isVR;
		RE::PlayerCamera camera;
		RE::PlayerCamera::singleton = &camera;
		auto& data = camera.ActiveRuntime();
		camera.currentState = data.cameraStates[RE::kFirstPerson];
		const float originalDelay = RE::setting.GetFloat();
		Util::VanityCameraSuppressionLease lease;
		lease.Request();
		GameUpdate();
		camera.EnterVanity();
		Status callbackStatus = Status::Unavailable;
		camera.onSetState = [&] {
			callbackStatus = lease.GetStatus();
			lease.Release();
			lease.Request();
			camera.runtime.idleTimer = 700;
		};
		GameUpdate();
		camera.onSetState = {};
		passed &= Check(callbackStatus == Status::Active && lease.GetStatus() == Status::Pending && camera.runtime.idleTimer == 0,
			"camera callbacks can inspect and reacquire leases without deadlock or premature confirmation");
		GameUpdate();
		passed &= Check(lease.IsActive(), "the next update confirms ownership acquired during a camera callback");

		camera.EnterVanity();
		auto* newReturn = data.cameraStates[RE::kFurniture].get();
		camera.onSetState = [&] {
			camera.currentState = data.cameraStates[RE::kFree];
			data.tempReturnStates.push_back(newReturn);
			newReturn->IncRef();
		};
		GameUpdate();
		camera.onSetState = {};
		passed &= Check(lease.IsActive() && camera.currentState.get() == data.cameraStates[RE::kFree].get() &&
							data.tempReturnStates.size() == 1 && data.tempReturnStates.back() == newReturn,
			"redirected camera transitions keep the callback's camera and return stack");
		data.tempReturnStates.pop_back();
		newReturn->DecRef();

		camera.EnterVanity();
		camera.rejectStateChanges = true;
		camera.onSetState = [&] {
			data.tempReturnStates.push_back(newReturn);
			newReturn->IncRef();
		};
		GameUpdate();
		camera.onSetState = {};
		camera.rejectStateChanges = false;
		passed &= Check(lease.GetStatus() == Status::Unavailable && data.tempReturnStates.size() == 1 && data.tempReturnStates.back() == newReturn,
			"a failed transition cannot roll an obsolete return entry onto a changed stack");
		GameUpdate();
		passed &= Check(lease.IsActive() && camera.currentState.get() == newReturn,
			"recovery respects the callback's replacement return state");

		RE::setting.data.f = 0;
		const unsigned entries = camera.vanityEntries;
		GameUpdate(1.0f);
		passed &= Check(lease.IsActive() && camera.vanityEntries == entries,
			"a new zero-second external idle delay cannot restart orbit during suppression");
		camera.EnterVanity();
		camera.onSetState = [&] { lease.Release(); };
		GameUpdate();
		camera.onSetState = {};
		passed &= Check(!lease.IsRequested() && g_suppressionWorkPending.load(),
			"release during a camera callback retains the pending native restoration");
		GameUpdate();
		passed &= Check(RE::setting.GetFloat() == 0 && !g_suppressionWorkPending.load(),
			"the final callback release restores the newest external idle delay");
		RE::setting.data.f = originalDelay;

		camera.currentState.reset();
		lease.Request();
		GameUpdate();
		passed &= Check(lease.GetStatus() == Status::Unavailable,
			"a missing current camera state cannot confirm suppression");
		RE::TESCameraState unregisteredVanity;
		unregisteredVanity.id = RE::kAutoVanity;
		camera.currentState.reset(&unregisteredVanity);
		GameUpdate();
		passed &= Check(lease.IsActive() && camera.currentState.get() == data.cameraStates[RE::kFirstPerson].get(),
			"vanity detection follows the active state ID even if the registered instance differs");
		camera.currentState = data.cameraStates[RE::kFirstPerson];
		lease.Release();
		GameUpdate();
	}
	REL::Module::vr = false;
	RE::PlayerCamera::singleton = originalCamera;
	return passed;
}

int main()
{
	bool passed = true;
	RE::PlayerCamera camera, replacement;
	RE::PlayerCamera::singleton = &camera;
	Main_Update::func = [](RE::Main*, float seconds) {
		++originalGameUpdates;
		if (seconds > 0.0f && RE::PlayerCamera::singleton)
			RE::PlayerCamera::singleton->Advance(seconds);
	};
	Menu menu;
	using Status = Util::VanityCameraSuppressionLease::Status;
	for (int frame = 0; frame < 54000; ++frame)
		GameUpdate();
	passed &= Check(settingLookups == 0 && !g_suppressionWorkPending.load(),
		"ordinary gameplay never searches settings or enters suppression work");
	menu.mainOpen = true;
	menu.UpdateIdleCameraSuppression();
	passed &= Check(menu.vanityCameraSuppression.GetStatus() == Status::Pending,
		"a new request awaits game-thread confirmation");
	for (int request = 0; request < 1000; ++request)
		menu.UpdateIdleCameraSuppression();
	passed &= Check(camera.runtime.idleTimer == 0.01f && RE::setting.GetFloat() == 120,
		"ownership requests never access native state on the UI thread");
	GameUpdate();
	passed &= Check(camera.runtime.idleTimer == 0 && camera.runtime.allowAutoVanityMode,
		"opening CSX resets elapsed idle time without changing camera permission");
	passed &= Check(menu.vanityCameraSuppression.IsActive(), "native suppression confirms activation");
	for (int frame = 0; frame < 20000; ++frame)
		GameUpdate(1.0f);
	passed &= Check(camera.vanityEntries == 0 && camera.runtime.idleTimer == 1,
		"elapsed idle time never reaches the orbit threshold during long browsing sessions");
	passed &= Check(cameraLayoutAccesses == 0, "ordinary menu browsing never inspects camera-state arrays or return stacks");
	Util::VanityCameraSuppressionLease editor;
	editor.Request();
	passed &= Check(editor.GetStatus() == Status::Pending && menu.vanityCameraSuppression.IsActive(),
		"an overlapping request needs its own confirmation without invalidating existing owners");
	GameUpdate();
	passed &= Check(editor.IsActive(), "the next game update confirms the overlapping owner");
	menu.mainOpen = false;
	menu.editorOpen = true;
	menu.UpdateIdleCameraSuppression();
	editor.Release();
	GameUpdate();
	passed &= Check(RE::setting.GetFloat() == 10000 && camera.runtime.idleTimer == 0,
		"overlapping menu and editor ownership cannot restore early");
	menu.editorOpen = false;
	menu.UpdateIdleCameraSuppression();
	GameUpdate();
	passed &= Check(camera.runtime.allowAutoVanityMode && camera.runtime.idleTimer == 0 && RE::setting.GetFloat() == 120,
		"final close restores the delay and grants a fresh idle interval");

	camera.runtime.allowAutoVanityMode = false;
	menu.modal = true;
	menu.UpdateIdleCameraSuppression();
	GameUpdate();
	passed &= Check(!camera.runtime.allowAutoVanityMode, "preserve an already disabled vanity camera");
	RE::setting.data.f = 45;
	camera.runtime.allowAutoVanityMode = true;
	menu.UpdateIdleCameraSuppression();
	menu.modal = false;
	menu.UpdateIdleCameraSuppression();
	GameUpdate();
	passed &= Check(camera.runtime.allowAutoVanityMode && camera.runtime.idleTimer == 0 && RE::setting.GetFloat() == 45,
		"close before the next game update preserves newer external camera permission and delay changes");

	RE::PlayerCamera::singleton = nullptr;
	menu.mainOpen = true;
	menu.UpdateIdleCameraSuppression();
	GameUpdate();
	passed &= Check(menu.vanityCameraSuppression.GetStatus() == Status::Unavailable,
		"a missing camera cannot confirm suppression");
	RE::PlayerCamera::singleton = &replacement;
	menu.UpdateIdleCameraSuppression();
	GameUpdate();
	passed &= Check(replacement.runtime.idleTimer == 0, "camera created during a menu session is protected");
	menu.mainOpen = false;
	menu.UpdateIdleCameraSuppression();
	GameUpdate();
	passed &= Check(replacement.runtime.idleTimer == 0, "late camera gets the restored idle interval");

	RE::settingAvailable = false;
	GameUpdate();
	menu.mainOpen = true;
	menu.UpdateIdleCameraSuppression();
	passed &= Check(menu.vanityCameraSuppression.GetStatus() == Status::Pending,
		"idle availability is never reused as confirmation");
	GameUpdate();
	passed &= Check(menu.vanityCameraSuppression.GetStatus() == Status::Unavailable && menu.vanityCameraSuppression.IsRequested(),
		"missing dependencies retain a cancellable request without confirming suppression");
	RE::settingAvailable = true;
	GameUpdate();
	menu.UpdateIdleCameraSuppression();
	GameUpdate();
	passed &= Check(menu.vanityCameraSuppression.IsActive(), "later initialization can acquire the lease");
	menu.mainOpen = false;
	menu.UpdateIdleCameraSuppression();
	GameUpdate();

	const float originalTimer = replacement.runtime.idleTimer;
	const unsigned lookupsBeforeCancellation = settingLookups;
	menu.mainOpen = true;
	menu.UpdateIdleCameraSuppression();
	menu.mainOpen = false;
	menu.UpdateIdleCameraSuppression();
	GameUpdate();
	passed &= Check(RE::setting.GetFloat() == 45 && replacement.runtime.idleTimer == originalTimer,
		"closing before the game update cancels stale suppression without touching the camera");
	passed &= Check(settingLookups == lookupsBeforeCancellation, "cancelled unconfirmed requests need no setting search");
	menu.mainOpen = true;
	menu.UpdateIdleCameraSuppression();
	GameUpdate();
	menu.mainOpen = false;
	menu.UpdateIdleCameraSuppression();
	menu.mainOpen = true;
	menu.UpdateIdleCameraSuppression();
	GameUpdate();
	passed &= Check(RE::setting.GetFloat() == 10000 && replacement.runtime.idleTimer == 0,
		"reopening before restoration retains suppression and the original saved delay");
	menu.mainOpen = false;
	menu.UpdateIdleCameraSuppression();
	RE::PlayerCamera::singleton = &camera;
	camera.runtime.idleTimer = 17;
	GameUpdate();
	passed &= Check(RE::setting.GetFloat() == 45 && camera.runtime.idleTimer == 17,
		"final release does not overwrite an unrelated replacement camera");

	{
		Util::VanityCameraSuppressionLease temporary;
		temporary.Request();
		GameUpdate();
	}
	GameUpdate();
	passed &= Check(RE::setting.GetFloat() == 45 && camera.runtime.idleTimer == 0,
		"destruction releases ownership and restores the effective delay");

	menu.mainOpen = true;
	menu.UpdateIdleCameraSuppression();
	GameUpdate();
	RE::Setting replacementSetting;
	replacementSetting.data.f = 75;
	RE::setting.retired = true;
	RE::resolvedSetting = &replacementSetting;
	GameUpdate();
	passed &= Check(retiredSettingReads == 0 && RE::setting.data.f == 10000 && replacementSetting.GetFloat() == 10000,
		"a replaced setting is never read or restored through the stale pointer");
	menu.mainOpen = false;
	menu.UpdateIdleCameraSuppression();
	GameUpdate();
	passed &= Check(replacementSetting.GetFloat() == 75 && camera.runtime.idleTimer == 0,
		"the replacement setting gets its own saved delay and restoration");
	RE::setting.retired = false;
	RE::setting.data.f = 45;
	RE::resolvedSetting = &RE::setting;

	menu.mainOpen = true;
	menu.UpdateIdleCameraSuppression();
	GameUpdate();
	RE::setting.retired = true;
	RE::settingAvailable = false;
	menu.mainOpen = false;
	menu.UpdateIdleCameraSuppression();
	GameUpdate();
	passed &= Check(retiredSettingReads == 0 && camera.runtime.idleTimer == 0 && !g_suppressionWorkPending.load(),
		"removal before final release resets the owned camera without dereferencing the removed setting");
	RE::setting.retired = false;
	RE::setting.data.f = 45;
	RE::settingAvailable = true;

	menu.mainOpen = true;
	menu.UpdateIdleCameraSuppression();
	GameUpdate();
	RE::settingAvailable = false;
	RE::setting.retired = true;
	GameUpdate();
	passed &= Check(menu.vanityCameraSuppression.GetStatus() == Status::Unavailable && camera.runtime.idleTimer == 0,
		"dependency loss revokes confirmation and resets the owned camera idle time");
	RE::setting.retired = false;
	RE::settingAvailable = true;
	GameUpdate();
	passed &= Check(menu.vanityCameraSuppression.IsActive(), "a pending owner can recover after temporary lookup failure");
	menu.mainOpen = false;
	menu.UpdateIdleCameraSuppression();
	GameUpdate();

	passed &= Check(RE::setting.GetFloat() == 45 && camera.runtime.idleTimer == 0,
		"temporary lookup failure never replaces the saved delay with the suppression value");

	passed &= CheckOrbitTransitions();
	passed &= CheckCameraCallbacks();

	std::barrier phase(9);
	std::vector<std::thread> callers;
	for (int owner = 0; owner < 8; ++owner) {
		callers.emplace_back([&] {
			Util::VanityCameraSuppressionLease lease;
			for (int repeat = 0; repeat < 100; ++repeat) {
				phase.arrive_and_wait();
				lease.Request();
				lease.Release();
				phase.arrive_and_wait();
			}
		});
	}
	for (int repeat = 0; repeat < 100; ++repeat) {
		phase.arrive_and_wait();
		GameUpdate();
		phase.arrive_and_wait();
	}
	for (auto& caller : callers)
		caller.join();
	passed &= Check(g_vanityCameraSuppressionCount == 0,
		"concurrent ownership and game updates balance their leases");
	GameUpdate();
	passed &= Check(offThreadNativeAccesses == 0 && RE::setting.GetFloat() == 45,
		"all native camera and INI access runs on the game thread and final release restores settings");
	const unsigned idleLookups = settingLookups;
	for (int frame = 0; frame < 54000; ++frame)
		GameUpdate();
	passed &= Check(settingLookups == idleLookups && retiredSettingReads == 0 && !g_suppressionWorkPending.load(),
		"final release returns to idle without searches or stale setting reads");
	passed &= Check(originalGameUpdates == gameUpdates, "the production main hook forwards each update exactly once");
	passed &= Check(globals::features::upscaling.combatUpdates == gameUpdates,
		"the production main hook publishes combat state on every game update");
	passed &= Check(globals::features::upscaling.afterGameUpdate,
		"combat publication follows the completed engine update");
	passed &= Check(wrongRuntimeAccesses == 0, "camera restoration selects the correct flat or VR runtime layout");
	if (passed)
		std::puts("Menu session stability checks passed");
	return passed ? 0 : 1;
}
