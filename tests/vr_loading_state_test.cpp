#include "Features/Upscaling/VRLoadingState.h"

#include <chrono>
#include <future>
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>

using UpscalingDetail::VRLoadingState;
using Evidence = VRLoadingState::OpenEvidence;
using namespace std::chrono_literals;

bool BorrowLoadingOwnerFromPeer(VRLoadingState&);
VRLoadingState* LoadingOwnerFromPeer();

namespace
{
	void Require(bool a_value, const char* a_message)
	{
		if (!a_value)
			throw std::runtime_error(a_message);
	}

	void CheckLoadingIdentity()
	{
		VRLoadingState loading;
		Require(!loading.IsOpen() && loading.Serial() == 0 && loading.CloseFrame() == 0, "Uninitialized load identity");
		loading.RememberResolvedWorldCell(7);
		loading.RememberResolvedWorldCell(0);
		const auto owner = loading.LockBoundary();
		Require(loading.BeginLoad(owner, 9, Evidence::MenuEvent) == 1, "First loading serial");
		Require(loading.ReadDestination().sourceCell == 7, "Completed source cell lost to an early destination pointer");
		Require(loading.BeginLoad(owner, 10, Evidence::MenuEvent) == 1, "Repeated open created a new serial");
		Require(loading.CloseLoad(owner, 100, 2000, false) == 1 && !loading.IsOpen(), "Close identity changed");
		Require(loading.CloseFrame() == 100 && loading.CloseTickMs() == 2000 && loading.PhysicalClosePending(), "Close evidence missing");
		Require(loading.BeginLoad(owner, 9, Evidence::PhysicalObservation) == 0, "Trailing physical-open mirror manufactured a serial");
		Require(loading.CloseLoad(owner, 0, 0, false) == 1 && loading.CloseFrame() == 100, "Duplicate close replaced authoritative stamp");
		Require(!loading.ObservePhysicalClose(owner, 2, false) && loading.PhysicalClosePending(), "Stale physical observation cleared the close guard");
		Require(loading.ObservePhysicalClose(owner, 1, false), "Current physical close observation was rejected");
		Require(loading.BeginLoad(owner, 9, Evidence::PhysicalObservation) == 2, "A physically new load could not start");
		Require(loading.BeginLoad(owner, 9, Evidence::MenuEvent) == 2 && loading.CloseFrame() == 0 && loading.CloseTickMs() == 0,
			"Authoritative open did not reconcile the same serial");
		Require(loading.CloseLoad(owner, 150, 3000, true) == 2 && !loading.PhysicalClosePending(), "Physical reconciliation retained the close guard");
	}

	void CheckDestinationAndRecovery()
	{
		VRLoadingState loading;
		const auto owner = loading.LockSerial();
		const auto serial = loading.BeginLoad(owner, 1, Evidence::MenuEvent);
		(void)loading.CloseLoad(owner, 100, 2000, true);
		for (auto frame : { std::numeric_limits<std::uint32_t>::max(), 201u }) {
			const auto observed = loading.ObserveDestination(owner, 2, frame, 200);
			Require(!observed.completedAfterObservation && loading.ReadDestination().destinationCell == 0,
				"An invalid world frame seeded destination evidence");
		}
		Require(loading.ObserveDestination(owner, 2, 198, 200).observedNewDestination, "First destination was not recorded");
		Require(!loading.ObserveDestination(owner, 2, 198, 200).completedAfterObservation, "Repeated frame qualified destination");
		Require(loading.ObserveDestination(owner, 2, 199, 200).completedAfterObservation, "Following world frame was rejected");
		(void)loading.ObserveDestination(owner, 1, 200, 200);
		Require(loading.ReadDestination().destinationCell == 0 && !loading.ObserveDestination(owner, 2, 200, 200).completedAfterObservation,
			"Returning destination reused an earlier visit");

		const VRVendorRelatchPolicy::LoadingMenuClose close{ serial, 100 };
		Require(loading.DeferVendorReset(owner, close) && loading.HasDeferredVendorReset(), "Exact close did not defer reset");
		Require(!loading.DeferVendorReset(owner, { serial + 1, 100 }), "Foreign reset owner was accepted");
		Require(loading.RetainPresentation(owner, close) && !loading.HasDeferredVendorReset() && loading.RetainsPresentation(close),
			"Retained presentation did not atomically retire its deferred reset");
		loading.InvalidateRetainedPresentation();
		Require(!loading.RetainsPresentation(close), "A new preload retained previous presentation authority");
		Require(loading.DeferVendorReset(owner, close) && loading.ConsumeDeferredVendorReset(owner) && !loading.ConsumeDeferredVendorReset(owner),
			"Deferred reset was not consumed once");
		Require(loading.DeferVendorReset(owner, close), "Deferred reset setup failed");
		(void)loading.BeginLoad(owner, 2, Evidence::MenuEvent);
		(void)loading.CloseLoad(owner, 201, 4000, true);
		Require(!loading.ConsumeDeferredVendorReset(owner) && !loading.HasDeferredVendorReset(), "Old close dirtied a new loading identity");
	}

	void CheckAuthority()
	{
		VRLoadingState loading;
		VRLoadingState unrelated;
		Require(LoadingOwnerFromPeer() == &UpscalingDetail::GetVRLoadingState(), "Process owner split across translation units");
		{
			const auto otherOwner = unrelated.LockSerial();
			Require(!BorrowLoadingOwnerFromPeer(loading), "An unrelated owner bypassed serial locking");
			Require(loading.BeginLoad(otherOwner, 1, Evidence::MenuEvent) == 0, "A foreign lease mutated loading identity");
		}
		{
			auto owner = loading.DeferSerialLock();
			Require(!BorrowLoadingOwnerFromPeer(loading), "A deferred lock published authority");
			owner.lock();
			Require(BorrowLoadingOwnerFromPeer(loading), "Cross-TU query reacquired its owned mutex");
			{
				const auto inner = loading.LockForQuery();
				Require(!inner.owns_lock() && BorrowLoadingOwnerFromPeer(loading), "Nested query lost borrowed authority");
				Require(loading.BeginLoad(inner, 1, Evidence::MenuEvent) == 1, "Borrowed serial owner could not observe a loading edge");
			}
			Require(BorrowLoadingOwnerFromPeer(loading) && owner.owns_lock(), "Nested cleanup released its enclosing owner");
			auto foreignMutation = std::async(std::launch::async, [&] {
				return loading.CloseLoad(owner, 100, 2000, false);
			});
			Require(foreignMutation.wait_for(1s) == std::future_status::ready, "Foreign authority check blocked");
			Require(foreignMutation.get() == 0 && loading.IsOpen(), "Another thread reused the lease");
			owner.unlock();
			Require(loading.CloseLoad(owner, 100, 2000, false) == 0, "Released authority remained usable");
		}
		Require(!BorrowLoadingOwnerFromPeer(loading), "Destroyed owner remained in TLS");
	}

	void CheckRecreationBoundary()
	{
		VRLoadingState loading;
		std::optional<VRLoadingState::RecreationBoundary> boundary(std::in_place, loading);
		Require(BorrowLoadingOwnerFromPeer(loading), "Native setup could not borrow serial ownership");
		std::promise<void> started;
		auto startedFuture = started.get_future();
		auto next = std::async(std::launch::async, [&] {
			started.set_value();
			const auto owner = loading.LockBoundary();
			return loading.BeginLoad(owner, 2, Evidence::MenuEvent);
		});
		startedFuture.wait();
		Require(next.wait_for(20ms) == std::future_status::timeout, "Recreation did not exclude another thread's menu edge");
		boundary.reset();
		Require(next.wait_for(1s) == std::future_status::ready && next.get() == 1, "Recreation did not release boundary ownership");
		Require(!BorrowLoadingOwnerFromPeer(loading), "Released recreation leaked its TLS owner");
		try {
			VRLoadingState::RecreationBoundary exceptionBoundary(loading);
			throw std::runtime_error("native setup failure");
		} catch (const std::runtime_error&) {
		}
		const auto owner = loading.LockBoundary();
		Require(owner.owns_lock(), "Exception retained loading boundary ownership");
	}
}

int main()
{
	try {
		CheckLoadingIdentity();
		CheckDestinationAndRecovery();
		CheckAuthority();
		CheckRecreationBoundary();
		std::cout << "Loading identity, recovery authority and cross-TU ownership passed\n";
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
