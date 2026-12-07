#define CSX_SCREENSHOT_STORAGE_TESTING
#include "Features/ScreenshotApiPolicy.h"
#include "screenshot_storage_security_test.h"

#include <array>
#include <iostream>
#include <stdexcept>

#pragma comment(lib, "bcrypt.lib")

int main()
try {
	RunScreenshotStorageSecurityTests();
	using namespace CSX::ScreenshotPolicy;
	for (const auto& test : { std::array<std::size_t, 5>{ 2048, 2048, 1, 3840, 2160 },
			 std::array<std::size_t, 5>{ 5000, 5000, 1, 4992, 2808 },
			 std::array<std::size_t, 5>{ 6000, 2500, 1, 4432, 2493 },
			 std::array<std::size_t, 5>{ 5000, 5000, 0, 3840, 2160 },
			 std::array<std::size_t, 5>{ 16384, 16384, 1, 16384, 9216 } }) {
		const auto size = ResolveFramedSize(test[0], test[1], test[2] != 0);
		if (!size || size->width != test[3] || size->height != test[4])
			throw std::runtime_error("native framing crop or 4K minimum is invalid");
	}
	if (ResolveFramedSize(0, 5000, true) || ResolveFramedSize(5000, 8, true) ||
		ResolveFramedSize(16385, 5000, true) || ResolveFramedSize(5000, 16385, true))
		throw std::runtime_error("invalid framing source dimensions were accepted");
	if (SelectSettingsCaptureSource("hmd_submission", true) != "hmd_submission" ||
		SelectSettingsCaptureSource("hmd_submission", false) != "desktop_mirror" ||
		SelectSettingsCaptureSource("desktop_mirror", true) != "desktop_mirror")
		throw std::runtime_error("settings capture source ignored the active runtime");
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (!ResolveCaptureSource("clean_scene", "reject", false) ||
		ResolveCaptureSource("clean_scene", "reject", true) ||
		ResolveCaptureSource("clean_scene", "desktop_mirror", false))
		throw std::runtime_error("clean source lost flat-only, no-fallback contract");
#else
	if (ResolveCaptureSource("clean_scene", "reject", false))
		throw std::runtime_error("production advertised a developer capture source");
#endif
	const auto hmd = ResolveCaptureSource("hmd_submission", "reject", true);
	const auto desktopFallback = ResolveCaptureSource("hmd_submission", "desktop_mirror", false);
	if (!hmd || hmd.resolved != "hmd_submission" || hmd.fallbackUsed ||
		!desktopFallback || desktopFallback.resolved != "desktop_mirror" || !desktopFallback.fallbackUsed ||
		ResolveCaptureSource("hmd_submission", "reject", false) ||
		ResolveCaptureSource("unknown", "reject", true))
		throw std::runtime_error("capture source availability or fallback policy is invalid");
	const std::filesystem::path stillDirectory = "still-invalid";
	const std::filesystem::path sequenceDirectory = "frame-valid";
	if (SelectConfiguredCaptureDirectory(stillDirectory, sequenceDirectory, false) != stillDirectory ||
		SelectConfiguredCaptureDirectory(stillDirectory, sequenceDirectory, true) != sequenceDirectory)
		throw std::runtime_error("still and sequence destination domains are not independent");
	for (const auto* unsafe : { "", ".", "..", "CON", "con.txt", "NUL.png", "COM1", "LPT9.log",
			 "trailing.", "trailing ", "stream:name", "star*", "slash/", "back\\slash", "caf\xC3\xA9" }) {
		if (IsSafeWindowsFilenameSegment(unsafe))
			throw std::runtime_error("unsafe filename segment was accepted");
	}
	if (!IsSafeWindowsFilenameSegment("frame_000001") ||
		FilenameCollisionKey("LEFT") != FilenameCollisionKey("left"))
		throw std::runtime_error("safe filename policy is invalid");
	if (!CanAdmitPendingOperations(MaximumPendingOperations - 1) ||
		CanAdmitPendingOperations(MaximumPendingOperations))
		throw std::runtime_error("pending-operation admission boundary is invalid");
	if (!CanAugmentOutputs(2, 2) || !CanAugmentOutputs(3, 1) ||
		CanAugmentOutputs(3, 2) || CanAugmentOutputs(4, 1) ||
		CanAugmentOutputs(0, 1))
		throw std::runtime_error("post-augmentation output boundary is invalid");
	if (ExpectedSequenceArtifacts(true) != 1 ||
		ExpectedSequenceArtifacts(false) != 0)
		throw std::runtime_error("sequence packaging artifact accounting is invalid");
	if (!CanStartWorker(true, false) || CanStartWorker(false, false) ||
		CanStartWorker(true, true) || CanStartWorker(false, true))
		throw std::runtime_error("worker admission is not terminal after close");
	if (RequiredEyeMask("left_eye") != 0x1 ||
		RequiredEyeMask("framed_left") != 0x1 ||
		RequiredEyeMask("right_eye") != 0x2 ||
		RequiredEyeMask("framed_right") != 0x2 ||
		RequiredEyeMask("side_by_side") != 0x3 ||
		(RequiredEyeMask("left_eye") | RequiredEyeMask("framed_left")) != 0x1 ||
		(RequiredEyeMask("left_eye") | RequiredEyeMask("right_eye")) != 0x3)
		throw std::runtime_error("requested output views produce an invalid eye mask");
	if (SelectDispatchClass(true, true, true) != DispatchClass::Manual ||
		SelectDispatchClass(true, true, false) != DispatchClass::Sequence ||
		SelectDispatchClass(true, false, false) != DispatchClass::Manual ||
		SelectDispatchClass(false, true, true) != DispatchClass::Sequence ||
		SelectDispatchClass(false, false, true) != DispatchClass::None)
		throw std::runtime_error("fair dispatcher selection is invalid");
	DispatchArbitration arbitration;
	// A busy source can free up on the same Present parity on every frame.
	// Failed manual attempts must not hand each newly available slot away.
	for (int busyPresent = 0; busyPresent != 6; ++busyPresent) {
		const auto selected = arbitration.Select(true, true);
		if (selected != DispatchClass::Manual)
			throw std::runtime_error("a capacity retry lost the pending manual capture's turn");
		arbitration.FinishAttempt(selected, true);
	}
	arbitration.FinishAttempt(DispatchClass::Manual, false);
	if (arbitration.Select(true, true) != DispatchClass::Sequence)
		throw std::runtime_error("a completed manual turn starved the sequence queue");
	arbitration.FinishAttempt(DispatchClass::Sequence, false);
	if (arbitration.Select(true, true) != DispatchClass::Manual)
		throw std::runtime_error("a completed sequence turn starved the manual queue");
	if (ResolveBusyDispatch(true, false, false) != BusyDispatchDisposition::Drop ||
		ResolveBusyDispatch(true, false, true) != BusyDispatchDisposition::Drop)
		throw std::runtime_error("sequence backpressure delayed a missed slot instead of dropping it");
	if (ResolveBusyDispatch(false, false, false) != BusyDispatchDisposition::Retry ||
		ResolveBusyDispatch(false, false, true) != BusyDispatchDisposition::Fail)
		throw std::runtime_error("manual capture retries ignored their admission deadline");
	for (const bool sequenceFrame : { false, true }) {
		for (const bool deadlineReached : { false, true }) {
			if (ResolveBusyDispatch(sequenceFrame, true, deadlineReached) != BusyDispatchDisposition::Cancel)
				throw std::runtime_error("cancellation during dispatch abandoned a nonterminal request");
		}
	}
	if (!IsSamePublication(7, 0x1000, 7, 0x1000) ||
		IsSamePublication(7, 0x1000, 8, 0x1000) ||
		IsSamePublication(7, 0x1000, 7, 0x2000) ||
		IsSamePublication(0, 0x1000, 0, 0x1000))
		throw std::runtime_error("stereo publication coherence is invalid");
	if (ResolveActualOutputView("source_native", true, false, false) != "source_native" ||
		!ResolveActualOutputView("left_eye", true, false, false).empty() ||
		ResolveActualOutputView("framed_combined", false, true, false) != "framed_left" ||
		ResolveActualOutputView("framed_combined", false, true, true) != "framed_right" ||
		ResolveActualOutputView("side_by_side", false, false, false) != "side_by_side")
		throw std::runtime_error("actual output provenance policy is invalid");
	const std::filesystem::path captureRoot = "C:/Users/test/Pictures/Community Shaders";
	if (!IsContainedPath(captureRoot, captureRoot) ||
		!IsContainedPath(captureRoot, captureRoot / "Screenshots") ||
		IsContainedPath(captureRoot, captureRoot.parent_path() / "Other") ||
		IsContainedPath(captureRoot, captureRoot / ".." / "Other"))
		throw std::runtime_error("settings-default containment policy is invalid");
	const auto relativeArtifact = RelativeContainedArtifactPath(
		captureRoot, captureRoot / "CS_sequence_fixture" / "left" / "frame.bmp");
	if (!relativeArtifact ||
		*relativeArtifact != std::filesystem::path("CS_sequence_fixture/left/frame.bmp") ||
		RelativeContainedArtifactPath(captureRoot, captureRoot) ||
		RelativeContainedArtifactPath(captureRoot, captureRoot.parent_path() / "outside.bmp")) {
		throw std::runtime_error("sequence artifact publication containment is invalid");
	}
	if (!IsWallClockScheduleWithinLimit(0, 1000, 3601) ||
		IsWallClockScheduleWithinLimit(1, 1000, 3601))
		throw std::runtime_error("wall-clock sequence limit is invalid");
	if (!IsGameFrameScheduleWithinLimit(0, 60, 3601) ||
		IsGameFrameScheduleWithinLimit(1, 60, 3601))
		throw std::runtime_error("game-frame sequence limit is invalid");
	return 0;
} catch (const std::exception& error) {
	std::cerr << error.what() << '\n';
	return 1;
}
