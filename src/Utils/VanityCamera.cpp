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

	void RestoreIdleCamera(RE::Setting* setting, RE::PlayerCamera* camera)
	{
		if (!g_vanityCameraDelaySetting)
			return;
		// Only the freshly resolved object can be read or restored.
		if (setting == g_vanityCameraDelaySetting && setting->GetFloat() == kSuppressedVanityCameraDelaySeconds)
			setting->data.f = g_savedVanityCameraDelay;
		const float currentDelay = setting ? setting->GetFloat() : g_savedVanityCameraDelay;
		const float delay = std::isfinite(currentDelay) && currentDelay >= 0.0f ? currentDelay : g_savedVanityCameraDelay;
		if (camera && camera == g_suppressedCamera)
			camera->GetRuntimeData2().idleTimer = delay;
		if (setting || g_suppressedCamera || !g_vanityCameraSuppressionCount)
			logger::info("Automatic vanity camera suppression released (delay: {})", delay);
		// A live request retains the original delay across temporary lookup failure.
		if (setting || !g_vanityCameraSuppressionCount)
			g_vanityCameraDelaySetting = nullptr;
		g_suppressedCamera = nullptr;
	}

	Status RefreshIdleCameraOnGameThread()
	{
		if (!g_vanityCameraSuppressionCount && !g_vanityCameraDelaySetting)
			return Status::Idle;
		auto* setting = FindVanityCameraDelaySetting();
		auto* camera = RE::PlayerCamera::GetSingleton();
		if (!g_vanityCameraSuppressionCount) {
			RestoreIdleCamera(setting, camera);
			return Status::Idle;
		}
		if (!setting || !camera || !std::isfinite(setting->GetFloat()) || setting->GetFloat() < 0.0f) {
			RestoreIdleCamera(setting, camera);
			return Status::Unavailable;
		}
		if (setting != g_vanityCameraDelaySetting)
			RestoreIdleCamera(setting, camera);
		if (!g_vanityCameraDelaySetting) {
			g_vanityCameraDelaySetting = setting;
			g_savedVanityCameraDelay = setting->GetFloat();
			setting->data.f = kSuppressedVanityCameraDelaySeconds;
			logger::info("Automatic vanity camera suppressed (saved delay: {})", g_savedVanityCameraDelay);
		}
		g_suppressedCamera = camera;
		// The camera can already have a nearly expired countdown when the menu opens.
		camera->GetRuntimeData2().idleTimer = kSuppressedVanityCameraDelaySeconds;
		return Status::Active;
	}
}

namespace Util
{
	void UpdateVanityCameraSuppression()
	{
		if (!g_suppressionWorkPending.load(std::memory_order_acquire))
			return;
		// Serialize confirmation and cancellation so a new request cannot lose its wakeup.
		std::lock_guard lock(g_suppressionMutex);
		g_suppressionStatus = RefreshIdleCameraOnGameThread();
		g_confirmedRevision = g_requestRevision;
		g_suppressionWorkPending.store(g_vanityCameraSuppressionCount != 0, std::memory_order_release);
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
