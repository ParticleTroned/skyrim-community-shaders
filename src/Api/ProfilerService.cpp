#include "Api/ProfilerService.h"

#include "Api/RuntimeThreadAffinity.h"
#include "Api/ServiceRegistry.h"
#include "BuildProvenance.h"
#include "Globals.h"
#include "Profiler.h"

#include <algorithm>
#include <mutex>
#include <thread>

namespace
{
	using CSX::ProfilerAPI::CaptureMode;
	using CSX::ProfilerAPI::CaptureProgress001;
	using CSX::ProfilerAPI::CaptureRequest001;
	using CSX::ProfilerAPI::CaptureState;
	using CSX::ProfilerAPI::CpuSnapshot001;
	using CSX::ProfilerAPI::Snapshot001;
	using CSX::ProfilerAPI::Status;
	using CSX::ProfilerAPI::TimerDescriptor001;
	using CSX::ProfilerAPI::TimingDomain;

	CaptureState ToApiState(Profiler::CaptureSessionState a_state)
	{
		switch (a_state) {
		case Profiler::CaptureSessionState::Running:
			return CaptureState::kRunning;
		case Profiler::CaptureSessionState::Completed:
			return CaptureState::kCompleted;
		case Profiler::CaptureSessionState::Cancelled:
			return CaptureState::kCancelled;
		default:
			return CaptureState::kNone;
		}
	}

	void FillProgress(const Profiler::CaptureSessionProgress& a_source, CaptureProgress001& a_output)
	{
		a_output = {
			.structSize = sizeof(CaptureProgress001),
			.captureId = a_source.sessionId,
			.state = ToApiState(a_source.state),
			.requestedFrames = a_source.requestedFrames,
			.submittedFrames = a_source.submittedFrames,
			.resolvedFrames = a_source.resolvedFrames,
		};
	}

	class ProfilerService
	{
	public:
		Status RequestCapture(CaptureMode a_mode) const
		{
			if (!IsOwnerThread())
				return Status::kWrongThread;
			if (a_mode != CaptureMode::kGpu && a_mode != CaptureMode::kCpu && a_mode != CaptureMode::kBoth)
				return Status::kInvalidArgument;
			if (!globals::profiler || !globals::profiler->IsInitialized())
				return Status::kUnavailable;
			if (!globals::profiler->IsUserEnabled())
				return Status::kDisabled;
			globals::profiler->RequestCapture(static_cast<Profiler::CaptureMode>(a_mode));
			return Status::kSuccess;
		}

		Status GetCpuSnapshot(CpuSnapshot001& a_output) const
		{
			if (!IsOwnerThread())
				return Status::kWrongThread;
			const auto* profiler = globals::profiler;
			if (!profiler)
				return Status::kUnavailable;
			a_output = {
				.structSize = sizeof(CpuSnapshot001),
				.available = profiler->IsInitialized() ? 1u : 0u,
				.enabled = profiler->IsUserEnabled() ? 1u : 0u,
				.capturing = profiler->IsCpuCaptureActive() ? 1u : 0u,
				.timerCount = static_cast<std::uint32_t>(profiler->GetImmediateCpuResults(false).size()),
				.capturedFrameCount = profiler->GetCapturedCpuFrameCount(),
				.publicationCount = profiler->GetCpuPublicationCount(),
				.historyCapacity = Profiler::kHistorySize,
				.maximumTimersPerFrame = Profiler::kMaxTimers * 2,
				.slotRefusals = profiler->GetCpuSlotRefusals(),
				.resolvedTotalMs = profiler->GetImmediateCpuTotalTimeMs(),
				.buildId = BuildProvenance::GetBuildId().data(),
			};
			return a_output.available ? Status::kSuccess : Status::kUnavailable;
		}

		std::uint32_t GetCpuTimerCount() const
		{
			return IsOwnerThread() && globals::profiler ?
			           static_cast<std::uint32_t>(globals::profiler->GetImmediateCpuResults(false).size()) :
			           0u;
		}

		Status GetCpuTimer(std::uint32_t a_index, TimerDescriptor001& a_output) const
		{
			if (!IsOwnerThread())
				return Status::kWrongThread;
			if (!globals::profiler)
				return Status::kUnavailable;
			return FillTimer(globals::profiler->GetImmediateCpuResults(), a_index, a_output);
		}

		Status GetCpuHistory(std::uint32_t a_index, std::uint32_t a_sampleIndex, float& a_output) const
		{
			if (!IsOwnerThread())
				return Status::kWrongThread;
			if (!globals::profiler)
				return Status::kUnavailable;
			return ReadHistory(globals::profiler->GetImmediateCpuResults(false), a_index, TimingDomain::kCpu, a_sampleIndex, a_output);
		}

		Status GetSnapshot(Snapshot001& a_output) const
		{
			if (!IsOwnerThread())
				return Status::kWrongThread;
			auto* profiler = globals::profiler;
			if (!profiler)
				return Status::kUnavailable;
			a_output = {
				.structSize = sizeof(Snapshot001),
				.available = profiler->IsInitialized() ? 1u : 0u,
				.enabled = profiler->IsUserEnabled() ? 1u : 0u,
				.capturing = profiler->IsEnabled() ? 1u : 0u,
				.timerCount = static_cast<std::uint32_t>(profiler->GetResults(false).size()),
				.historyCapacity = Profiler::kHistorySize,
				.maximumTimers = Profiler::kMaxTimers,
				.frameLatency = Profiler::kFrameLatency,
				.capturedFrameCount = profiler->GetCapturedFrameCount(),
				.acquiredSlots = profiler->GetAcquiredSlots(),
				.peakAcquiredSlots = profiler->GetPeakAcquiredSlots(),
				.slotRefusals = profiler->GetSlotRefusals(),
				.gpuTotalMs = profiler->GetTotalTimeMs(),
				.cpuTotalMs = profiler->GetCpuTotalTimeMs(),
				.resolvedGpuTotalMs = profiler->GetResolvedTotalTimeMs(),
				.resolvedCpuTotalMs = profiler->GetResolvedCpuTotalTimeMs(),
				.capabilities = CSX::ProfilerAPI::ServiceCapabilities,
				.buildId = BuildProvenance::GetBuildId().data(),
			};
			return a_output.available ? Status::kSuccess : Status::kUnavailable;
		}

		std::uint32_t GetTimerCount() const
		{
			return IsOwnerThread() && globals::profiler ?
			           static_cast<std::uint32_t>(globals::profiler->GetResults(false).size()) :
			           0u;
		}

		Status GetTimer(std::uint32_t a_index, TimerDescriptor001& a_output) const
		{
			if (!IsOwnerThread())
				return Status::kWrongThread;
			if (!globals::profiler)
				return Status::kUnavailable;
			return FillTimer(globals::profiler->GetResults(), a_index, a_output);
		}

		std::uint32_t GetCaptureTimerCount(std::uint64_t a_captureId) const
		{
			if (!IsOwnerThread() || !globals::profiler)
				return 0;
			const auto* timers = globals::profiler->GetBoundedCaptureResults(a_captureId, false);
			return timers ? static_cast<std::uint32_t>(timers->size()) : 0u;
		}

		Status GetCaptureTimer(std::uint64_t a_captureId, std::uint32_t a_index, TimerDescriptor001& a_output) const
		{
			if (!IsOwnerThread())
				return Status::kWrongThread;
			if (!globals::profiler)
				return Status::kUnavailable;
			const auto* timers = globals::profiler->GetBoundedCaptureResults(a_captureId);
			return timers ? FillTimer(*timers, a_index, a_output) : Status::kCaptureNotFound;
		}

		Status GetCaptureHistory(std::uint64_t a_captureId, std::uint32_t a_timerIndex, TimingDomain a_domain, std::uint32_t a_sampleIndex, float& a_output) const
		{
			if (!IsOwnerThread())
				return Status::kWrongThread;
			if (!globals::profiler)
				return Status::kUnavailable;
			const auto* timers = globals::profiler->GetBoundedCaptureResults(a_captureId, false);
			return timers ? ReadHistory(*timers, a_timerIndex, a_domain, a_sampleIndex, a_output) : Status::kCaptureNotFound;
		}

	private:
		static Status FillTimer(const std::vector<Profiler::TimerResult>& a_timers, std::uint32_t a_index, TimerDescriptor001& a_output)
		{
			if (a_index >= a_timers.size())
				return Status::kTimerNotFound;
			const auto& timer = a_timers[a_index];
			a_output = {
				.structSize = sizeof(TimerDescriptor001),
				.name = timer.name.c_str(),
				.hasGpu = timer.hasGpu ? 1u : 0u,
				.hasCpu = timer.hasCpu ? 1u : 0u,
				.activeGpu = timer.activeGpu ? 1u : 0u,
				.activeCpu = timer.activeCpu ? 1u : 0u,
				.gpuHistoryCount = timer.historyCount,
				.cpuHistoryCount = timer.cpuHistoryCount,
				.gpuMs = timer.gpuTimeMs,
				.gpuTopLevelMs = timer.topLevelMs,
				.gpuAverageMs = timer.avgMs,
				.gpuP95Ms = timer.p95Ms,
				.gpuP99Ms = timer.p99Ms,
				.cpuMs = timer.cpuTimeMs,
				.cpuAverageMs = timer.cpuAvgMs,
				.cpuP95Ms = timer.cpuP95Ms,
				.cpuP99Ms = timer.cpuP99Ms,
			};
			return Status::kSuccess;
		}

		static Status ReadHistory(const std::vector<Profiler::TimerResult>& a_timers, std::uint32_t a_timerIndex, TimingDomain a_domain, std::uint32_t a_sampleIndex, float& a_output)
		{
			if (a_timerIndex >= a_timers.size())
				return Status::kTimerNotFound;
			const auto& timer = a_timers[a_timerIndex];
			if (a_domain == TimingDomain::kGpu) {
				if (a_sampleIndex >= timer.historyCount)
					return Status::kInvalidArgument;
				a_output = timer.GetHistorySample(a_sampleIndex);
				return Status::kSuccess;
			}
			if (a_domain == TimingDomain::kCpu) {
				if (a_sampleIndex >= timer.cpuHistoryCount)
					return Status::kInvalidArgument;
				a_output = timer.GetCpuHistorySample(a_sampleIndex);
				return Status::kSuccess;
			}
			return Status::kInvalidArgument;
		}

	public:
		Status GetHistory(std::uint32_t a_timerIndex, TimingDomain a_domain, std::uint32_t a_sampleIndex, float& a_output) const
		{
			if (!IsOwnerThread())
				return Status::kWrongThread;
			if (!globals::profiler)
				return Status::kUnavailable;
			return ReadHistory(globals::profiler->GetResults(false), a_timerIndex, a_domain, a_sampleIndex, a_output);
		}

		Status SetEnabled(bool a_enabled) const
		{
			if (!IsOwnerThread())
				return Status::kWrongThread;
			if (!globals::profiler)
				return Status::kUnavailable;
			if (globals::profiler->HasFrameObserver() || globals::profiler->GetBoundedCaptureProgress().state == Profiler::CaptureSessionState::Running)
				return Status::kBusy;
			globals::profiler->SetUserEnabled(a_enabled);
			return Status::kSuccess;
		}

		Status ClearHistory() const
		{
			if (!IsOwnerThread())
				return Status::kWrongThread;
			if (!globals::profiler)
				return Status::kUnavailable;
			if (globals::profiler->HasFrameObserver() || globals::profiler->GetBoundedCaptureProgress().state == Profiler::CaptureSessionState::Running)
				return Status::kBusy;
			globals::profiler->ClearTimers();
			return Status::kSuccess;
		}

		Status StartCapture(const CaptureRequest001& a_request, CaptureProgress001& a_output) const
		{
			if (!IsOwnerThread())
				return Status::kWrongThread;
			if (!globals::profiler || !globals::profiler->IsInitialized())
				return Status::kUnavailable;
			if (!globals::profiler->IsUserEnabled())
				return Status::kDisabled;
			if (a_request.frameCount == 0 || a_request.frameCount > Profiler::kHistorySize)
				return Status::kInvalidArgument;
			std::uint64_t captureId = 0;
			if (!globals::profiler->StartBoundedCapture(a_request.frameCount, a_request.clearHistory != 0, captureId))
				return Status::kBusy;
			FillProgress(globals::profiler->GetBoundedCaptureProgress(), a_output);
			return Status::kSuccess;
		}

		Status GetCapture(std::uint64_t a_captureId, CaptureProgress001& a_output) const
		{
			if (!IsOwnerThread())
				return Status::kWrongThread;
			if (!globals::profiler)
				return Status::kUnavailable;
			const auto progress = globals::profiler->GetBoundedCaptureProgress();
			if (progress.sessionId == 0 || progress.sessionId != a_captureId)
				return Status::kCaptureNotFound;
			FillProgress(progress, a_output);
			return Status::kSuccess;
		}

		Status CancelCapture(std::uint64_t a_captureId, CaptureProgress001& a_output) const
		{
			if (!IsOwnerThread())
				return Status::kWrongThread;
			if (!globals::profiler)
				return Status::kUnavailable;
			const auto before = globals::profiler->GetBoundedCaptureProgress();
			if (before.sessionId != a_captureId)
				return Status::kCaptureNotFound;
			if (before.state == Profiler::CaptureSessionState::Running)
				globals::profiler->CancelBoundedCapture(a_captureId);
			FillProgress(globals::profiler->GetBoundedCaptureProgress(), a_output);
			return Status::kSuccess;
		}

	private:
		bool IsOwnerThread() const { return CSX::Api::IsRuntimeMainThread(); }
	};

	ProfilerService* ServiceFrom(const void* a_context)
	{
		return const_cast<ProfilerService*>(static_cast<const ProfilerService*>(a_context));
	}

	Status RequestCapture(const void* a_context, CaptureMode a_mode)
	{
		return a_context ? ServiceFrom(a_context)->RequestCapture(a_mode) : Status::kInvalidArgument;
	}

	Status GetCpuSnapshot(const void* a_context, CpuSnapshot001* a_output)
	{
		if (!a_context || !a_output)
			return Status::kInvalidArgument;
		if (a_output->structSize < sizeof(CpuSnapshot001))
			return Status::kStructureTooSmall;
		return ServiceFrom(a_context)->GetCpuSnapshot(*a_output);
	}

	std::uint32_t GetCpuTimerCount(const void* a_context)
	{
		return a_context ? ServiceFrom(a_context)->GetCpuTimerCount() : 0u;
	}

	Status GetCpuTimerDescriptor(const void* a_context, std::uint32_t a_index, TimerDescriptor001* a_output)
	{
		if (!a_context || !a_output)
			return Status::kInvalidArgument;
		if (a_output->structSize < sizeof(TimerDescriptor001))
			return Status::kStructureTooSmall;
		return ServiceFrom(a_context)->GetCpuTimer(a_index, *a_output);
	}

	Status GetCpuHistorySample(const void* a_context, std::uint32_t a_index, std::uint32_t a_sampleIndex, float* a_output)
	{
		if (!a_context || !a_output)
			return Status::kInvalidArgument;
		return ServiceFrom(a_context)->GetCpuHistory(a_index, a_sampleIndex, *a_output);
	}

	Status GetSnapshot(const void* a_context, Snapshot001* a_output)
	{
		if (!a_context || !a_output)
			return Status::kInvalidArgument;
		if (a_output->structSize < sizeof(Snapshot001))
			return Status::kStructureTooSmall;
		return ServiceFrom(a_context)->GetSnapshot(*a_output);
	}

	std::uint32_t GetTimerCount(const void* a_context)
	{
		return a_context ? ServiceFrom(a_context)->GetTimerCount() : 0u;
	}

	Status GetTimerDescriptor(const void* a_context, std::uint32_t a_index, TimerDescriptor001* a_output)
	{
		if (!a_context || !a_output)
			return Status::kInvalidArgument;
		if (a_output->structSize < sizeof(TimerDescriptor001))
			return Status::kStructureTooSmall;
		return ServiceFrom(a_context)->GetTimer(a_index, *a_output);
	}

	Status GetHistorySample(const void* a_context, std::uint32_t a_timerIndex, TimingDomain a_domain, std::uint32_t a_sampleIndex, float* a_output)
	{
		if (!a_context || !a_output)
			return Status::kInvalidArgument;
		return ServiceFrom(a_context)->GetHistory(a_timerIndex, a_domain, a_sampleIndex, *a_output);
	}

	Status SetEnabled(const void* a_context, std::uint32_t a_enabled)
	{
		return a_context ? ServiceFrom(a_context)->SetEnabled(a_enabled != 0) : Status::kInvalidArgument;
	}

	Status ClearHistory(const void* a_context)
	{
		return a_context ? ServiceFrom(a_context)->ClearHistory() : Status::kInvalidArgument;
	}

	Status StartCapture(const void* a_context, const CaptureRequest001* a_request, CaptureProgress001* a_output)
	{
		if (!a_context || !a_request || !a_output)
			return Status::kInvalidArgument;
		if (a_request->structSize < sizeof(CaptureRequest001) || a_output->structSize < sizeof(CaptureProgress001))
			return Status::kStructureTooSmall;
		return ServiceFrom(a_context)->StartCapture(*a_request, *a_output);
	}

	Status GetCaptureProgress(const void* a_context, std::uint64_t a_captureId, CaptureProgress001* a_output)
	{
		if (!a_context || !a_output)
			return Status::kInvalidArgument;
		if (a_output->structSize < sizeof(CaptureProgress001))
			return Status::kStructureTooSmall;
		return ServiceFrom(a_context)->GetCapture(a_captureId, *a_output);
	}

	Status GetCurrentCapture(const void* context, CaptureProgress001* output)
	{
		if (!context || !output)
			return Status::kInvalidArgument;
		if (output->structSize < sizeof(*output))
			return Status::kStructureTooSmall;
		if (!CSX::Api::IsRuntimeMainThread())
			return Status::kWrongThread;
		if (!globals::profiler)
			return Status::kUnavailable;
		FillProgress(globals::profiler->GetBoundedCaptureProgress(), *output);
		return Status::kSuccess;
	}

	Status GetCaptureQuality(const void* context, std::uint64_t captureId, CSX::ProfilerAPI::CaptureQuality001* output)
	{
		if (!context || !output)
			return Status::kInvalidArgument;
		if (output->structSize < sizeof(*output))
			return Status::kStructureTooSmall;
		CaptureProgress001 progress;
		const auto status = ServiceFrom(context)->GetCapture(captureId, progress);
		if (status != Status::kSuccess)
			return status;
		const auto quality = globals::profiler->GetBoundedCaptureProgress();
		*output = { sizeof(*output), Profiler::kMaxTimers, quality.invalidGpuFrames, quality.invalidCpuFrames };
		return Status::kSuccess;
	}

	Status CancelCapture(const void* a_context, std::uint64_t a_captureId, CaptureProgress001* a_output)
	{
		if (!a_context || !a_output)
			return Status::kInvalidArgument;
		if (a_output->structSize < sizeof(CaptureProgress001))
			return Status::kStructureTooSmall;
		return ServiceFrom(a_context)->CancelCapture(a_captureId, *a_output);
	}

	std::uint32_t GetCaptureTimerCount(const void* a_context, std::uint64_t a_captureId)
	{
		return a_context ? ServiceFrom(a_context)->GetCaptureTimerCount(a_captureId) : 0u;
	}

	Status GetCaptureTimerDescriptor(const void* a_context, std::uint64_t a_captureId, std::uint32_t a_index, TimerDescriptor001* a_output)
	{
		if (!a_context || !a_output)
			return Status::kInvalidArgument;
		if (a_output->structSize < sizeof(TimerDescriptor001))
			return Status::kStructureTooSmall;
		return ServiceFrom(a_context)->GetCaptureTimer(a_captureId, a_index, *a_output);
	}

	Status GetCaptureHistorySample(const void* a_context, std::uint64_t a_captureId, std::uint32_t a_timerIndex, TimingDomain a_domain, std::uint32_t a_sampleIndex, float* a_output)
	{
		if (!a_context || !a_output)
			return Status::kInvalidArgument;
		return ServiceFrom(a_context)->GetCaptureHistory(a_captureId, a_timerIndex, a_domain, a_sampleIndex, *a_output);
	}
}

namespace CSX::Api
{
	void InitializeProfilerService()
	{
		static std::once_flag initialized;
		std::call_once(initialized, [] {
			static ProfilerService service;
			static const ProfilerAPI::Interface001 serviceInterface{
				.structSize = sizeof(ProfilerAPI::Interface001),
				.major = ProfilerAPI::ServiceMajor,
				.minor = ProfilerAPI::ServiceMinor,
				.schemaRevision = ProfilerAPI::SchemaRevision,
				.capabilities = ProfilerAPI::ServiceCapabilities,
				.context = &service,
				.GetSnapshot = ::GetSnapshot,
				.GetTimerCount = ::GetTimerCount,
				.GetTimerDescriptor = ::GetTimerDescriptor,
				.GetHistorySample = ::GetHistorySample,
				.SetEnabled = ::SetEnabled,
				.ClearHistory = ::ClearHistory,
				.StartCapture = ::StartCapture,
				.GetCaptureProgress = ::GetCaptureProgress,
				.CancelCapture = ::CancelCapture,
				.GetCaptureTimerCount = ::GetCaptureTimerCount,
				.GetCaptureTimerDescriptor = ::GetCaptureTimerDescriptor,
				.GetCaptureHistorySample = ::GetCaptureHistorySample,
			};
			const auto status = GetProcessServiceRegistry().Register({
				ProfilerAPI::ServiceName,
				ProfilerAPI::ServiceMajor,
				ProfilerAPI::ServiceMinor,
				ProfilerAPI::SchemaRevision,
				ServiceAPI::kCapabilityInspection | ServiceAPI::kCapabilityRuntimeMutation | ServiceAPI::kCapabilityAsynchronousOperations,
				&serviceInterface,
			});
			if (status != ServiceAPI::Status::kSuccess && status != ServiceAPI::Status::kAlreadyRegistered)
				logger::error("Failed to register profiler API service ({})", static_cast<std::uint32_t>(status));

			static const ProfilerAPI::Interface002 sourceInterface = [] {
				ProfilerAPI::Interface002 result;
				result.paired = serviceInterface;
				result.paired.structSize = sizeof(ProfilerAPI::Interface002);
				result.paired.minor = ProfilerAPI::SourceServiceMinor;
				result.paired.schemaRevision = ProfilerAPI::SourceSchemaRevision;
				result.paired.capabilities |= ProfilerAPI::kCapabilityIndependentCpu;
				result.RequestCapture = ::RequestCapture;
				result.GetCpuSnapshot = ::GetCpuSnapshot;
				result.GetCpuTimerCount = ::GetCpuTimerCount;
				result.GetCpuTimerDescriptor = ::GetCpuTimerDescriptor;
				result.GetCpuHistorySample = ::GetCpuHistorySample;
				return result;
			}();
			const auto sourceStatus = GetProcessServiceRegistry().Register({
				ProfilerAPI::ServiceName,
				ProfilerAPI::ServiceMajor,
				ProfilerAPI::SourceServiceMinor,
				ProfilerAPI::SourceSchemaRevision,
				ServiceAPI::kCapabilityInspection | ServiceAPI::kCapabilityRuntimeMutation | ServiceAPI::kCapabilityAsynchronousOperations,
				&sourceInterface,
			});
			if (sourceStatus != ServiceAPI::Status::kSuccess && sourceStatus != ServiceAPI::Status::kAlreadyRegistered)
				logger::error("Failed to register independent CPU profiler API ({})", static_cast<std::uint32_t>(sourceStatus));
			static const ProfilerAPI::Interface003 qualityInterface = [] {
				ProfilerAPI::Interface003 result;
				result.sources = sourceInterface;
				result.sources.paired.structSize = sizeof(result);
				result.sources.paired.minor = ProfilerAPI::QualityServiceMinor;
				result.sources.paired.schemaRevision = ProfilerAPI::QualitySchemaRevision;
				result.GetCaptureQuality = ::GetCaptureQuality;
				result.GetCurrentCapture = ::GetCurrentCapture;
				return result;
			}();
			const auto qualityStatus = GetProcessServiceRegistry().Register({ ProfilerAPI::ServiceName, ProfilerAPI::ServiceMajor, ProfilerAPI::QualityServiceMinor, ProfilerAPI::QualitySchemaRevision,
				ServiceAPI::kCapabilityInspection | ServiceAPI::kCapabilityRuntimeMutation | ServiceAPI::kCapabilityAsynchronousOperations,
				&qualityInterface });
			if (qualityStatus != ServiceAPI::Status::kSuccess)
				logger::error("Failed to register profiler quality API ({})", static_cast<std::uint32_t>(qualityStatus));
		});
	}

	const ProfilerAPI::Interface001* GetProfilerService001()
	{
		InitializeProfilerService();
		ServiceAPI::ServiceQuery001 query;
		query.name = ProfilerAPI::ServiceName;
		query.major = ProfilerAPI::ServiceMajor;
		query.minimumMinor = 0;
		query.maximumMinor = ProfilerAPI::ServiceMinor;
		const void* result = nullptr;
		if (GetProcessServiceRegistry().Query(query, result, nullptr) != ServiceAPI::Status::kSuccess)
			return nullptr;
		return static_cast<const ProfilerAPI::Interface001*>(result);
	}

	const ProfilerAPI::Interface002* GetProfilerService002()
	{
		InitializeProfilerService();
		ServiceAPI::ServiceQuery001 query;
		query.name = ProfilerAPI::ServiceName;
		query.major = ProfilerAPI::ServiceMajor;
		query.minimumMinor = ProfilerAPI::SourceServiceMinor;
		query.maximumMinor = ProfilerAPI::SourceServiceMinor;
		const void* result = nullptr;
		if (GetProcessServiceRegistry().Query(query, result, nullptr) != ServiceAPI::Status::kSuccess)
			return nullptr;
		return static_cast<const ProfilerAPI::Interface002*>(result);
	}
}
