#pragma once

#include <atomic>
#include <cstdint>

namespace Util
{
	/** @brief Applies lease ownership before the game-thread camera update. */
	void UpdateVanityCameraSuppression();

	/**
	 * @brief Keeps Skyrim's automatic idle camera suppressed while at least one lease is active.
	 *
	 * Requests are thread-safe. The final lease restores the latest external delay
	 * and starts a fresh idle interval. An active automatic orbit returns to its
	 * saved camera state; other camera modes are unchanged.
	 * Camera updates run in the main update hook without changing camera
	 * permission. Repeated requests are idempotent and never submit a task.
	 * Native camera callbacks run without the lease mutex held.
	 */
	class VanityCameraSuppressionLease
	{
	public:
		enum class Status
		{
			Idle,
			Pending,
			Active,
			Unavailable
		};

		VanityCameraSuppressionLease() = default;
		~VanityCameraSuppressionLease();

		VanityCameraSuppressionLease(const VanityCameraSuppressionLease&) = delete;
		VanityCameraSuppressionLease& operator=(const VanityCameraSuppressionLease&) = delete;
		VanityCameraSuppressionLease(VanityCameraSuppressionLease&&) = delete;
		VanityCameraSuppressionLease& operator=(VanityCameraSuppressionLease&&) = delete;

		/** @brief Requests suppression; only a subsequent game update can confirm it. */
		void Request();
		void Release();

		/** @brief Reports the latest game-thread result for this request. */
		[[nodiscard]] Status GetStatus() const;
		[[nodiscard]] bool IsRequested() const { return requested.load(std::memory_order_acquire); }
		[[nodiscard]] bool IsActive() const { return GetStatus() == Status::Active; }

	private:
		std::atomic<bool> requested = false;
		std::uint64_t requestRevision = 0;
	};
}
