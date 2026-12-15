#include "OpenCompositeTiming.h"
#include "OpenCompositeGpuQueries.h"
#include "RendererContextAccess.h"

#include "Features/VR.h"
#include "Globals.h"

#include <chrono>

namespace Util::OpenCompositeTiming
{
	namespace
	{
		struct State
		{
			GpuQueries queries;
			SamplingSession<GpuQueries> session{ queries, detail::observationRequired };
		};

		State& GetState()
		{
			static State state;
			return state;
		}

		double Now()
		{
			return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
		}

		void UpdateDevice(State& state, Collector<GpuQueries>& collector)
		{
			if (!state.queries.Matches(globals::d3d::device, globals::d3d::context)) {
				collector.DiscardDeviceQueries();
				state.queries.SetDevice(globals::d3d::device, globals::d3d::context);
			}
		}

		template <class Action>
		void Observe(Action&& action)
		{
			if (!NeedsObservation())
				return;
			auto& state = GetState();
			state.session.Observe([] { return Util::RendererOwnership(Util::GetRendererContextLock(globals::game::renderer, globals::d3d::context)); }, [&](Collector<GpuQueries>& collector) { UpdateDevice(state, collector); }, [&](Collector<GpuQueries>& collector) { action(collector); });
		}
	}

	bool IsRuntime()
	{
		return globals::game::isVR && globals::features::vr.openVRInfo.runtimeType == VRDetection::RuntimeType::OpenComposite;
	}

	Snapshot RequestSnapshot(bool includeSamples)
	{
		if (!IsRuntime())
			return {};
		return GetState().session.Read(Now, includeSamples);
	}

	void FinishReadFrame()
	{
		if (NeedsObservation())
			GetState().session.FinishReadFrame();
	}

	void BeginFrame(std::uint64_t cycle, bool posesValid)
	{
		Observe([&](Collector<GpuQueries>& collector) { collector.Begin(cycle, Now(), posesValid); });
	}

	void BeforeSubmit(std::uint64_t cycle, unsigned eye)
	{
		Observe([&](Collector<GpuQueries>& collector) { collector.BeforeSubmit(cycle, eye, Now()); });
	}

	void AfterSubmit(std::uint64_t cycle, unsigned eye, bool accepted)
	{
		Observe([&](Collector<GpuQueries>& collector) { collector.AfterSubmit(cycle, eye, accepted); });
	}
}
