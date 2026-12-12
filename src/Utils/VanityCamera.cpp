#include "VanityCamera.h"

#include <cmath>
#include <cstddef>
#include <mutex>

namespace
{
	using Status = Util::VanityCameraSuppressionLease::Status;
	constexpr auto kVanityCameraDelaySetting = "fAutoVanityModeDelay:Camera";
	constexpr float kSuppressedVanityCameraDelaySeconds = 10000.0f;

	RE::Setting* g_vanityCameraDelaySetting = nullptr;
	float g_savedVanityCameraDelay = 0.0f;
	std::size_t g_vanityCameraSuppressionCount = 0;
	bool g_missingSettingWarningLogged = false;
	RE::PlayerCamera* g_suppressedCamera = nullptr;
	std::atomic<bool> g_suppressionWorkPending = false;
	std::mutex g_suppressionMutex;
	std::uint64_t g_requestRevision = 0;
	std::uint64_t g_confirmedRevision = 0;
	Status g_suppressionStatus = Status::Idle;

	RE::Setting* FindVanityCameraDelaySetting()
	{
		auto* setting = RE::GetINISetting(kVanityCameraDelaySetting);
		if (!setting && !g_missingSettingWarningLogged) {
			logger::warn("Unable to suppress the automatic vanity camera: {} was not found", kVanityCameraDelaySetting);
			g_missingSettingWarningLogged = true;
		}
		return setting;
	}

	bool RestoreAutomaticVanityCameraState(RE::PlayerCamera& camera, auto& runtime)
	{
		const auto vanityState = camera.currentState;
		auto& returnStates = runtime.tempReturnStates;
		RE::BSTSmartPointer<RE::TESCameraState> previousState{
			returnStates.empty() ? runtime.cameraStates[RE::CameraState::kFirstPerson].get() : returnStates.back()
		};
		if (!previousState || previousState->id == RE::CameraState::kAutoVanity)
			return false;

		const bool hasReturnState = !returnStates.empty();
		if (hasReturnState) {
			returnStates.pop_back();
			// The raw-pointer stack owns a reference; keep the state alive through SetState.
			previousState->DecRef();
		}
		const auto remainingCount = returnStates.size();
		const auto* remainingTop = returnStates.empty() ? nullptr : returnStates.back();
		camera.SetState(previousState.get());
		if (camera.currentState && camera.currentState->id != RE::CameraState::kAutoVanity)
			return true;
		// Camera callbacks may redirect the transition or replace the return stack.
		if (hasReturnState && camera.currentState.get() == vanityState.get() &&
			returnStates.size() == remainingCount && (returnStates.empty() || returnStates.back() == remainingTop)) {
			returnStates.push_back(previousState.get());
			previousState->IncRef();
		}
		return false;
	}

	bool StopAutomaticVanityCamera(RE::PlayerCamera& camera)
	{
		if (!camera.currentState)
			return false;
		if (camera.currentState->id != RE::CameraState::kAutoVanity)
			return true;
		if (REL::Module::IsVR()) {
			auto* runtime = camera.GetVRRuntimeData();
			return runtime && RestoreAutomaticVanityCameraState(camera, *runtime);
		}
		return RestoreAutomaticVanityCameraState(camera, camera.GetRuntimeData());
	}

	void RestoreIdleCamera(RE::Setting* setting, RE::PlayerCamera* camera, bool suppressionRequested)
	{
		if (!g_vanityCameraDelaySetting)
			return;
		// Only the freshly resolved object can be read or restored.
		if (setting == g_vanityCameraDelaySetting && setting->GetFloat() == kSuppressedVanityCameraDelaySeconds)
			setting->data.f = g_savedVanityCameraDelay;
		const float currentDelay = setting ? setting->GetFloat() : g_savedVanityCameraDelay;
		const float delay = std::isfinite(currentDelay) && currentDelay >= 0.0f ? currentDelay : g_savedVanityCameraDelay;
		if (camera && camera == g_suppressedCamera)
			camera->GetRuntimeData2().idleTimer = 0.0f;
		if (setting || g_suppressedCamera || !suppressionRequested)
			logger::info("Automatic vanity camera suppression released (delay: {})", delay);
		// A live request retains the original delay across temporary lookup failure.
		if (setting || !suppressionRequested)
			g_vanityCameraDelaySetting = nullptr;
		g_suppressedCamera = nullptr;
	}

	Status RefreshIdleCameraOnGameThread(bool suppressionRequested)
	{
		if (!suppressionRequested && !g_vanityCameraDelaySetting)
			return Status::Idle;
		auto* setting = FindVanityCameraDelaySetting();
		auto* camera = RE::PlayerCamera::GetSingleton();
		if (!suppressionRequested) {
			RestoreIdleCamera(setting, camera, suppressionRequested);
			return Status::Idle;
		}
		if (!setting || !camera || !std::isfinite(setting->GetFloat()) || setting->GetFloat() < 0.0f) {
			RestoreIdleCamera(setting, camera, suppressionRequested);
			return Status::Unavailable;
		}
		if (setting != g_vanityCameraDelaySetting)
			RestoreIdleCamera(setting, camera, suppressionRequested);
		const bool acquiring = !g_vanityCameraDelaySetting;
		if (acquiring || setting->GetFloat() != kSuppressedVanityCameraDelaySeconds) {
			g_vanityCameraDelaySetting = setting;
			// Preserve newer user/mod settings while preventing a short delay from restarting the orbit.
			g_savedVanityCameraDelay = setting->GetFloat();
			setting->data.f = kSuppressedVanityCameraDelaySeconds;
			if (acquiring)
				logger::info("Automatic vanity camera suppressed (saved delay: {})", g_savedVanityCameraDelay);
		}
		g_suppressedCamera = camera;
		const bool stopped = StopAutomaticVanityCamera(*camera);
		// Skyrim accumulates idle time upward, even while our menu consumes input.
		camera->GetRuntimeData2().idleTimer = 0.0f;
		return stopped ? Status::Active : Status::Unavailable;
	}
}

namespace Util
{
	void UpdateVanityCameraSuppression()
	{
		if (!g_suppressionWorkPending.load(std::memory_order_acquire))
			return;
		bool suppressionRequested;
		std::uint64_t revision;
		{
			std::lock_guard lock(g_suppressionMutex);
			suppressionRequested = g_vanityCameraSuppressionCount != 0;
			revision = g_requestRevision;
		}
		// Native camera callbacks may request, release or inspect leases synchronously.
		const auto status = RefreshIdleCameraOnGameThread(suppressionRequested);
		{
			std::lock_guard lock(g_suppressionMutex);
			g_suppressionStatus = status;
			g_confirmedRevision = revision;
			g_suppressionWorkPending.store(g_vanityCameraSuppressionCount != 0 || g_vanityCameraDelaySetting, std::memory_order_release);
		}
	}

	VanityCameraSuppressionLease::~VanityCameraSuppressionLease()
	{
		Release();
	}

	void VanityCameraSuppressionLease::Request()
	{
		if (IsRequested())
			return;
		std::lock_guard lock(g_suppressionMutex);
		if (requested.load(std::memory_order_relaxed))
			return;
		++g_vanityCameraSuppressionCount;
		requestRevision = ++g_requestRevision;
		requested.store(true, std::memory_order_release);
		g_suppressionWorkPending.store(true, std::memory_order_release);
	}

	VanityCameraSuppressionLease::Status VanityCameraSuppressionLease::GetStatus() const
	{
		if (!IsRequested())
			return Status::Idle;
		std::lock_guard lock(g_suppressionMutex);
		if (!requested.load(std::memory_order_relaxed))
			return Status::Idle;
		return requestRevision > g_confirmedRevision ? Status::Pending : g_suppressionStatus;
	}

	void VanityCameraSuppressionLease::Release()
	{
		if (!IsRequested())
			return;
		{
			std::lock_guard lock(g_suppressionMutex);
			if (!requested.load(std::memory_order_relaxed))
				return;
			requested.store(false, std::memory_order_release);
			if (g_vanityCameraSuppressionCount != 0) {
				--g_vanityCameraSuppressionCount;
				return;
			}
		}
		logger::error("Automatic vanity camera suppression lease count was already zero");
	}
}
