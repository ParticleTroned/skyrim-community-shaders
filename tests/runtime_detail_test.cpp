#include "Diagnostics/RuntimeDetailJson.h"
#include <iostream>
#include <stdexcept>
#include <thread>

namespace D = CSX::ProfilerRecording::RuntimeDetail;
void Check(bool value, const char* message)
{
	if (!value)
		throw std::runtime_error(message);
}
int main()
try {
	D::SetEnabled(false);
	Check(!D::Buffer::Current(1) && !D::Latest(), "disabled collection exposed storage");
	D::Start();
	D::SetEnabled(true);
	int calls = 0;
	{
		D::ShadowUploadProbe<false> probe(1, 128);
		Check(probe.Measure(D::ShadowPhase::Map, [&] { return ++calls; }) == 1, "inactive probe changed return value");
		probe.Mapped(0);
		probe.Finish();
	}
	Check(D::Buffer::Current(1)->shadowUploadCount == 0, "inactive specialization touched records");
	{
		D::ShadowUploadProbe<true> probe(1, 128);
		const auto result = probe.Measure(D::ShadowPhase::Map, [] { return -1; });
		probe.Mapped(result);
	}
	{
		D::ShadowUploadProbe<true> probe(1, 256);
		probe.Measure(D::ShadowPhase::Map, [] {});
		probe.Mapped(0);
		probe.Measure(D::ShadowPhase::Copy, [&] { ++calls; });
		probe.Measure(D::ShadowPhase::Unmap, [] {});
		probe.Measure(D::ShadowPhase::Bind, [] {});
		probe.Finish();
	}
	try {
		D::ShadowUploadProbe<true> probe(1, 128);
		probe.Measure(D::ShadowPhase::Map, [] { throw std::runtime_error("driver failure"); });
	} catch (const std::runtime_error&) {}
	for (unsigned i = 0; i < 3; ++i) {
		D::ShadowUploadProbe<true> probe(1, 128);
	}
	NeuralRendering::ExecutionDescriptor descriptor{};
	descriptor.frame = 1;
	descriptor.sourceWorldFrame = 0;
	descriptor.regionCount = 1;
	descriptor.regions[0].physicalSlot = 2;
	descriptor.plannedPhysicalSlotMask = 4;
	auto execution = std::make_shared<NeuralRendering::ExecutionEvidence>(descriptor, true);
	Check(execution->CpuOnly() && !NeuralRendering::ExecutionEvidence(descriptor).CpuOnly(), "CPU-only evidence changed default query policy");
	execution->Update([](auto& snapshot) {
		snapshot.finished = true;
		snapshot.succeeded = false;
		snapshot.failureStage = 7;
		snapshot.preparationCpuMicroseconds = 200;
		snapshot.commandBeginCpuMicroseconds = 14000;
		snapshot.regions[0].runtime.evaluateAttempted = true;
		snapshot.regions[0].runtime.evaluateCpuMicroseconds = 0;
	});
	execution->RecordCpuWait({ "BeginD3D12 backpressure", 12000, 258, 0, 100 });
	auto* frame = D::Buffer::Current(1);
	frame->executions[frame->executionCount++] = execution;
	std::thread other([] { Check(!D::Buffer::Current(1), "foreign thread admitted"); });
	other.join();
	D::Publish(1);
	const auto saved = D::Latest();
	const auto json = D::ToJson(saved);
	Check(json["shadowUploads"].size() == 4 && json["omittedShadowUploads"] == 2, "upload bounds failed");
	Check(json["otherThreadObservations"] == 1, "missing foreign-thread observation");
	const auto& failed = json["shadowUploads"][0];
	Check(failed["mapResult"] == -1 && failed["completedNormally"] == false && failed["cpuPhasesMs"]["copy"].is_null(), "failed map became completed work");
	Check(json["shadowUploads"][2]["cpuPhasesMs"]["map"].is_number(), "throwing phase lost timing");
	const auto& nr = json["nrExecutions"][0];
	Check(nr["cpuPhasesMs"]["commandBegin"] == 14.0 && nr["cpuWaitMs"] == 12.0 && nr["retainedBackpressureCalls"] == 1, "wait attribution failed");
	Check(nr["regions"][0]["evaluateCpuMs"] == 0.0 && nr["regions"][0]["createCpuMs"].is_null(), "zero and unavailable phases conflated");
	D::SetEnabled(false);
	Check(!D::Latest(), "stop exposed stale data");
	D::Start();
	D::SetEnabled(true);
	D::Publish(1);
	Check(D::Latest()->generation != saved->generation && D::Latest()->executionCount == 0, "restart reused old execution");
	Check(D::ToJson(saved)["nrExecutions"].size() == 1, "pending writer lost owned data after restart");
	execution->Update([](auto& snapshot) { snapshot.evidenceFailed = true; });
	Check(D::ToJson(saved)["nrExecutions"][0]["cpuWaitMs"].is_null() && D::ToJson(saved)["nrExecutions"][0]["cpuWaitComplete"] == false, "failed evidence fabricated a complete wait total");
	D::Stop();
	D::SetEnabled(true);
	Check(!D::Enabled(), "stale frame latch restarted a stopped recording");
	// A frame latch can publish its buffer gate after a concurrent stop revoked the session.
	D::Buffer::SetEnabled(true);
	Check(!D::Enabled() && !D::Current(2) && !D::Latest(), "late buffer admission bypassed the stop gate");
	D::Publish(2);
	Check(!D::Buffer::published.load(), "stopped collection published a frame");
	D::Stop();
	std::cout << "Runtime detail tests passed\n";
	return 0;
} catch (const std::exception& e) {
	std::cerr << e.what() << '\n';
	return 1;
}
