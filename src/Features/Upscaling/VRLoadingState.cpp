#include "VRLoadingState.h"

#include <limits>

namespace UpscalingDetail
{
	namespace
	{
		VRLoadingState loadingState;
	}

	VRLoadingState& GetVRLoadingState() noexcept { return loadingState; }

	VRLoadingState::SerialAuthority::SerialAuthority(VRLoadingState& a_owner) :
		serialLock(a_owner.serialMutex, std::defer_lock), owner(&a_owner)
	{}

	VRLoadingState::SerialAuthority::~SerialAuthority() { ClearOwnership(); }

	bool VRLoadingState::SerialAuthority::HasOwnership() const noexcept
	{
		return serialLock.owns_lock() || (borrowed && borrowed->HasOwnership());
	}

	void VRLoadingState::SerialAuthority::PublishOwnership() noexcept
	{
		previous = std::exchange(current, this);
		published = true;
	}

	bool VRLoadingState::SerialAuthority::BorrowOwnership() noexcept
	{
		if (!current || current->owner != owner || !current->HasOwnership())
			return false;
		borrowed = current;
		PublishOwnership();
		return true;
	}

	void VRLoadingState::SerialAuthority::ClearOwnership() noexcept
	{
		if (published) {
			current = previous;
			published = false;
		}
	}

	void VRLoadingState::SerialAuthority::lock()
	{
		serialLock.lock();
		PublishOwnership();
	}

	void VRLoadingState::SerialAuthority::unlock()
	{
		ClearOwnership();
		serialLock.unlock();
	}

	VRLoadingState::RecreationBoundary::RecreationBoundary(VRLoadingState& a_owner) :
		SerialAuthority(a_owner), gateLock(a_owner.gateMutex)
	{
		serialLock.lock();
		PublishOwnership();
	}

	VRLoadingState::RecreationBoundary::~RecreationBoundary()
	{
		// Drop serial ownership before the native-creation gate, as at the host boundary.
		if (owns_lock())
			unlock();
	}

	bool VRLoadingState::Authorized(const SerialAuthority& a_authority) const noexcept
	{
		for (auto* current = SerialAuthority::current; current; current = current->previous) {
			if (current == &a_authority)
				return current->owner == this && current->HasOwnership();
		}
		return false;
	}

	VRLoadingState::Destination VRLoadingState::ReadDestination() const noexcept
	{
		return {
			sourceCell.load(std::memory_order_acquire),
			destinationCell.load(std::memory_order_acquire),
			destinationObservationWorldFrame.load(std::memory_order_acquire),
			lastResolvedCell.load(std::memory_order_acquire),
		};
	}

	std::uint64_t VRLoadingState::BeginLoad(const SerialAuthority& a_authority, std::uint32_t a_playerCell, OpenEvidence a_evidence)
	{
		if (!Authorized(a_authority))
			return 0;
		const bool alreadyOpen = open.load(std::memory_order_relaxed);
		if (!alreadyOpen && a_evidence == OpenEvidence::PhysicalObservation && PhysicalClosePending())
			return 0;
		auto next = serial.load(std::memory_order_relaxed);
		if (!alreadyOpen) {
			sourceCell.store(VRVendorRelatchPolicy::SelectStabilizerSourceCell(
				lastResolvedCell.load(std::memory_order_relaxed), a_playerCell), std::memory_order_release);
			destinationCell.store(0, std::memory_order_release);
			destinationObservationWorldFrame.store(0, std::memory_order_release);
			next = next == std::numeric_limits<std::uint64_t>::max() ? 1u : next + 1u;
		}
		if (a_evidence == OpenEvidence::MenuEvent) {
			physicalClosePending.store(false, std::memory_order_release);
			closeFrame.store(0, std::memory_order_release);
			closeTickMs.store(0, std::memory_order_release);
		}
		// A published open level always follows its source and serial identity.
		serial.store(next, std::memory_order_relaxed);
		open.store(true, std::memory_order_release);
		return next;
	}

	std::uint64_t VRLoadingState::CloseLoad(const SerialAuthority& a_authority, std::uint32_t a_frame, std::uint64_t a_tickMs, bool a_physicalCloseObserved)
	{
		if (!Authorized(a_authority))
			return 0;
		if (a_frame != 0) {
			closeFrame.store(a_frame, std::memory_order_release);
			closeTickMs.store(a_tickMs, std::memory_order_release);
		}
		// Trailing physical-open mirrors cannot manufacture another serial after an event close.
		physicalClosePending.store(!a_physicalCloseObserved, std::memory_order_relaxed);
		open.store(false, std::memory_order_release);
		return serial.load(std::memory_order_relaxed);
	}

	bool VRLoadingState::ObservePhysicalClose(const SerialAuthority& a_authority, std::uint64_t a_serial, bool a_open)
	{
		if (!Authorized(a_authority) || Serial() != a_serial || IsOpen() != a_open)
			return false;
		physicalClosePending.store(false, std::memory_order_release);
		return true;
	}

	void VRLoadingState::RememberResolvedWorldCell(std::uint32_t a_cell) noexcept
	{
		if (a_cell != 0)
			lastResolvedCell.store(a_cell, std::memory_order_release);
	}

	VRLoadingState::DestinationObservation VRLoadingState::ObserveDestination(const SerialAuthority& a_authority,
		std::uint32_t a_cell, std::uint32_t a_worldFrame, std::uint32_t a_frame)
	{
		if (!Authorized(a_authority) || IsOpen())
			return {};
		const auto source = sourceCell.load(std::memory_order_relaxed);
		const bool changed = source != 0 && a_cell != 0 && a_cell != source;
		const bool hasWorldFrame = a_worldFrame != std::numeric_limits<std::uint32_t>::max() && a_worldFrame <= a_frame;
		const auto destination = changed && hasWorldFrame ? a_cell : 0u;
		const auto observed = destinationCell.load(std::memory_order_relaxed);
		const bool observedNew = destination != 0 && destination != observed;
		if (destination != observed) {
			destinationObservationWorldFrame.store(destination ? a_worldFrame : 0u, std::memory_order_release);
			destinationCell.store(destination, std::memory_order_release);
		}
		return { source, changed, observedNew,
			destination && !observedNew && a_worldFrame > destinationObservationWorldFrame.load(std::memory_order_relaxed) };
	}

	bool VRLoadingState::MatchesClose(VRVendorRelatchPolicy::LoadingMenuClose a_close) const noexcept
	{
		return a_close.Matches(Serial(), CloseFrame(), IsOpen());
	}

	bool VRLoadingState::RetainsPresentation(VRVendorRelatchPolicy::LoadingMenuClose a_close) const noexcept
	{
		const auto retainedFrame = retainedCloseFrame.load(std::memory_order_acquire);
		return VRVendorRelatchPolicy::IsRetainedSaveLoadTail(retainedSerial.load(std::memory_order_acquire),
			retainedFrame, a_close.serial, a_close.frame, IsOpen());
	}

	bool VRLoadingState::RetainPresentation(const SerialAuthority& a_authority, VRVendorRelatchPolicy::LoadingMenuClose a_close)
	{
		if (!Authorized(a_authority) || !MatchesClose(a_close))
			return false;
		deferredVendorReset = {};
		deferredResetPending.store(false, std::memory_order_release);
		retainedSerial.store(a_close.serial, std::memory_order_relaxed);
		retainedCloseFrame.store(a_close.frame, std::memory_order_release);
		return true;
	}

	bool VRLoadingState::DeferVendorReset(const SerialAuthority& a_authority, VRVendorRelatchPolicy::LoadingMenuClose a_close)
	{
		if (!Authorized(a_authority) || !MatchesClose(a_close))
			return false;
		deferredVendorReset = a_close;
		deferredResetPending.store(true, std::memory_order_release);
		return true;
	}

	bool VRLoadingState::ConsumeDeferredVendorReset(const SerialAuthority& a_authority)
	{
		if (!Authorized(a_authority))
			return false;
		const auto close = std::exchange(deferredVendorReset, {});
		deferredResetPending.store(false, std::memory_order_release);
		return close.serial != 0 && MatchesClose(close);
	}
}
