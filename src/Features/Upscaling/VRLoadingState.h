#pragma once

#include "VRVendorRelatchPolicy.h"
#include <atomic>
#include <cstdint>
#include <mutex>
#include <tuple>
#include <utility>

namespace UpscalingDetail
{
	/** Owns loading identity and recovery evidence; callers can only publish complete domain operations. */
	class VRLoadingState
	{
		enum class LockMode { Acquire, Borrow, Defer };

	public:
		template <bool IncludeGate, class... Mutexes>
		class Lease;
		class RecreationBoundary;

		class SerialAuthority
		{
		public:
			SerialAuthority(const SerialAuthority&) = delete;
			SerialAuthority& operator=(const SerialAuthority&) = delete;
			[[nodiscard]] bool owns_lock() const noexcept { return serialLock.owns_lock(); }
			void lock();
			void unlock();

		private:
			friend class VRLoadingState;
			template <bool, class...> friend class Lease;
			friend class RecreationBoundary;
			explicit SerialAuthority(VRLoadingState& a_owner);
			~SerialAuthority();
			void PublishOwnership() noexcept;
			bool BorrowOwnership() noexcept;
			std::unique_lock<std::mutex> serialLock;

			[[nodiscard]] bool HasOwnership() const noexcept;
			void ClearOwnership() noexcept;
			VRLoadingState* owner;
			const SerialAuthority* borrowed = nullptr;
			const SerialAuthority* previous = nullptr;
			bool published = false;
			static inline thread_local const SerialAuthority* current = nullptr;
		};

		template <bool IncludeGate, class... Mutexes>
		class Lease final : public SerialAuthority
		{
		private:
			friend class VRLoadingState;
			explicit Lease(VRLoadingState& a_owner, LockMode a_mode, Mutexes&... a_related) :
				SerialAuthority(a_owner),
				gateLock(a_owner.gateMutex, std::defer_lock),
				relatedLocks{ std::unique_lock<Mutexes>(a_related, std::defer_lock)... }
			{
				if (a_mode == LockMode::Defer || (a_mode == LockMode::Borrow && this->BorrowOwnership()))
					return;
				std::apply([&](auto&... locks) {
					if constexpr (IncludeGate)
						std::lock(gateLock, this->serialLock, locks...);
					else if constexpr (sizeof...(Mutexes) != 0)
						std::lock(this->serialLock, locks...);
					else
						this->serialLock.lock();
				}, relatedLocks);
				this->PublishOwnership();
			}
			std::unique_lock<std::mutex> gateLock;
			std::tuple<std::unique_lock<Mutexes>...> relatedLocks;
		};

		/** Keeps gate -> serial ownership through the native recreation callback and CSX setup. */
		class RecreationBoundary final : public SerialAuthority
		{
		public:
			explicit RecreationBoundary(VRLoadingState& a_owner);
			~RecreationBoundary();

		private:
			std::unique_lock<std::mutex> gateLock;
		};

		template <class... Mutexes>
		[[nodiscard]] auto LockSerial(Mutexes&... a_related)
		{
			return Lease<false, Mutexes...>(*this, LockMode::Acquire, a_related...);
		}

		template <class... Mutexes>
		[[nodiscard]] auto LockBoundary(Mutexes&... a_related)
		{
			return Lease<true, Mutexes...>(*this, LockMode::Acquire, a_related...);
		}

		/** Synchronous queries borrow only a live serial owner on this thread. */
		[[nodiscard]] auto LockForQuery() { return Lease<false>(*this, LockMode::Borrow); }
		[[nodiscard]] auto DeferSerialLock() { return Lease<false>(*this, LockMode::Defer); }

		enum class OpenEvidence
		{
			MenuEvent,
			PhysicalObservation
		};

		struct Destination
		{
			std::uint32_t sourceCell = 0;
			std::uint32_t destinationCell = 0;
			std::uint32_t observationWorldFrame = 0;
			std::uint32_t lastResolvedCell = 0;
		};

		struct DestinationObservation
		{
			std::uint32_t sourceCell = 0;
			bool changed = false;
			bool observedNewDestination = false;
			bool completedAfterObservation = false;
		};

		[[nodiscard]] std::uint64_t Serial() const noexcept { return serial.load(std::memory_order_acquire); }
		[[nodiscard]] bool IsOpen() const noexcept { return open.load(std::memory_order_acquire); }
		[[nodiscard]] std::uint32_t CloseFrame() const noexcept { return closeFrame.load(std::memory_order_acquire); }
		[[nodiscard]] std::uint64_t CloseTickMs() const noexcept { return closeTickMs.load(std::memory_order_acquire); }
		[[nodiscard]] bool PhysicalClosePending() const noexcept { return physicalClosePending.load(std::memory_order_acquire); }
		[[nodiscard]] Destination ReadDestination() const noexcept;
		[[nodiscard]] std::uint64_t MenuQueryEpoch() const noexcept { return menuQueryEpoch.load(std::memory_order_acquire); }
		void InvalidateMenuQueries() noexcept { menuQueryEpoch.fetch_add(1, std::memory_order_acq_rel); }

		/** Begin one loading identity; physical observations cannot reopen a trailing closed menu. */
		[[nodiscard]] std::uint64_t BeginLoad(const SerialAuthority& a_authority, std::uint32_t a_playerCell, OpenEvidence a_evidence);
		/** A zero frame preserves a previous authoritative close stamp. */
		[[nodiscard]] std::uint64_t CloseLoad(const SerialAuthority& a_authority, std::uint32_t a_frame, std::uint64_t a_tickMs, bool a_physicalCloseObserved);
		[[nodiscard]] bool ObservePhysicalClose(const SerialAuthority& a_authority, std::uint64_t a_serial, bool a_open);
		void RememberResolvedWorldCell(std::uint32_t a_cell) noexcept;
		[[nodiscard]] DestinationObservation ObserveDestination(const SerialAuthority& a_authority, std::uint32_t a_cell,
			std::uint32_t a_worldFrame, std::uint32_t a_frame);

		[[nodiscard]] bool MatchesClose(VRVendorRelatchPolicy::LoadingMenuClose a_close) const noexcept;
		[[nodiscard]] bool RetainsPresentation(VRVendorRelatchPolicy::LoadingMenuClose a_close) const noexcept;
		[[nodiscard]] bool RetainPresentation(const SerialAuthority& a_authority, VRVendorRelatchPolicy::LoadingMenuClose a_close);
		void InvalidateRetainedPresentation() noexcept { retainedCloseFrame.store(0, std::memory_order_release); }
		[[nodiscard]] bool DeferVendorReset(const SerialAuthority& a_authority, VRVendorRelatchPolicy::LoadingMenuClose a_close);
		[[nodiscard]] bool HasDeferredVendorReset() const noexcept { return deferredResetPending.load(std::memory_order_acquire); }
		[[nodiscard]] bool ConsumeDeferredVendorReset(const SerialAuthority& a_authority);

	private:
		[[nodiscard]] bool Authorized(const SerialAuthority& a_authority) const noexcept;
		std::mutex gateMutex;
		std::mutex serialMutex;
		std::atomic_uint64_t serial{ 0 };
		std::atomic_bool open{ false };
		std::atomic_bool physicalClosePending{ false };
		std::atomic_uint32_t closeFrame{ 0 };
		std::atomic_uint64_t closeTickMs{ 0 };
		std::atomic_uint32_t sourceCell{ 0 };
		std::atomic_uint32_t destinationCell{ 0 };
		std::atomic_uint32_t destinationObservationWorldFrame{ 0 };
		std::atomic_uint32_t lastResolvedCell{ 0 };
		std::atomic_uint64_t retainedSerial{ 0 };
		std::atomic_uint32_t retainedCloseFrame{ 0 };
		VRVendorRelatchPolicy::LoadingMenuClose deferredVendorReset{};
		std::atomic_bool deferredResetPending{ false };
		std::atomic_uint64_t menuQueryEpoch{ 1 };
	};

	/** Process loading owner; storage and synchronization remain private to its operations. */
	VRLoadingState& GetVRLoadingState() noexcept;
}
