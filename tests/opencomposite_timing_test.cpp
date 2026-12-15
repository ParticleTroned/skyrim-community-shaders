#include "Utils/OpenCompositeGpuQueries.h"
#include "Utils/ResourceName.h"

#include <chrono>
#include <d3d11sdklayers.h>
#include <future>
#include <iostream>
#include <latch>
#include <stdexcept>
#include <thread>

namespace Util
{
	void SetResourceName(ID3D11DeviceChild* resource, const char* name, ...)
	{
		if (!resource || !std::string_view(name).starts_with("OpenCompositeTiming::"))
			throw std::runtime_error("unnamed GPU query");
	}
}

namespace
{
	using namespace Util::OpenCompositeTiming;
	void Check(bool value, const char* message)
	{
		if (!value)
			throw std::runtime_error(message);
	}
	void Near(float value, float expected, const char* message)
	{
		Check(std::abs(value - expected) < 0.001f, message);
	}

	struct FakeQueries
	{
		std::array<bool, kQueryCount> occupied{};
		bool available = true, ready = true;
		float ms = 4.0f;
		unsigned starts = 0, finishes = 0, reads = 0;
		bool Start(std::size_t i)
		{
			if (!available)
				return false;
			Check(!occupied[i], "pending GPU query was reused");
			occupied[i] = true;
			++starts;
			return true;
		}
		void Finish(std::size_t i)
		{
			Check(occupied[i], "ending an unowned GPU query");
			++finishes;
		}
		QueryResult Read(std::size_t i)
		{
			++reads;
			if (!ready)
				return {};
			occupied[i] = false;
			return { true, ms };
		}
	};

	void Submit(Collector<FakeQueries>& collector, std::uint64_t frame, double now)
	{
		collector.BeforeSubmit(frame, 0, now + 0.004);
		collector.AfterSubmit(frame, 0, true);
		collector.BeforeSubmit(frame, 1, now + 0.006);
		collector.AfterSubmit(frame, 1, true);
	}

	void HistoryAndDemand()
	{
		FakeQueries queries;
		Collector collector(queries);
		collector.Begin(1, 10.0, true);
		Check(queries.starts == 0, "hidden counters started GPU work");
		for (std::uint64_t frame = 1; frame <= 5000; ++frame) {
			const double now = 10.0 + frame * 0.01;
			collector.Request();
			collector.Begin(frame, now, true);
			Submit(collector, frame, now);
			const auto snapshot = collector.Read(now, true);
			if (frame < 3)
				continue;
			Near(snapshot.display.frame.Average(), 10.0f, "pose cadence incorrect");
			Near(snapshot.display.cpu.Average(), 6.0f, "CPU includes pose or compositor wait");
			Near(snapshot.display.gpu.Average(), 4.0f, "GPU source was not measured queries");
			Check(snapshot.latest.frameIndex == frame - 1, "GPU is attributed to the wrong cycle");
			Check(snapshot.samples.size() <= 101, "display history is unbounded");
			Check(collector.Read(now, false).samples.empty(), "display copied measurement history");
		}
		const auto oldEpoch = collector.Read(60.0, false).epoch;
		collector.Suspend();
		collector.Stop();
		collector.Begin(5001, 61.0, true);
		const auto starts = queries.starts;
		collector.Begin(5002, 61.01, true);
		Check(queries.starts == starts, "stopped demand still samples");
		collector.Request();
		Check(collector.Read(62.0, true).samples.empty(), "reopening leaked stale timings");
		collector.Begin(6000, 62.0, true);
		Submit(collector, 6000, 62.0);
		collector.Begin(6001, 62.01, true);
		const auto resumed = collector.Read(62.01, true);
		Check(resumed.epoch > oldEpoch && !resumed.latest.hasFrame, "closed-menu time became a frame interval");
	}

	void InvalidAndDelayedQueries()
	{
		FakeQueries queries;
		queries.ready = false;
		Collector collector(queries);
		for (std::uint64_t frame = 1; frame <= 100; ++frame) {
			const double now = 10.0 + frame * 0.01;
			collector.Request();
			collector.Begin(frame, now, true);
			Submit(collector, frame, now);
		}
		const auto timedOut = collector.Read(11.0, true);
		Check(queries.starts == kQueryCount, "exhausted query ring blocked or reused slots");
		Check(timedOut.display.frame.count && timedOut.display.cpu.count && !timedOut.display.gpu.count,
			"query timeout must retain CPU/cadence and never estimate GPU");
		collector.Reset();
		queries.ready = true;
		queries.ms = 999.0f;
		collector.Begin(101, 11.01, true);
		Check(!collector.Read(11.01, true).display.gpu.count, "late queries survived an epoch reset");
		Submit(collector, 101, 11.01);
		queries.ms = 0.0f;
		collector.Begin(102, 11.02, true);
		Check(!collector.Read(11.02, true).latest.hasGpu, "invalid queries became valid GPU samples");
		collector.BeforeSubmit(102, 0, 11.025);
		collector.AfterSubmit(102, 0, false);
		Check(collector.Read(11.026, true).samples.empty(), "failed submission retained history");
		collector.Begin(103, 11.03, true);
		collector.BeforeSubmit(103, 0, 11.034);
		collector.AfterSubmit(103, 0, true);
		collector.BeforeSubmit(103, 0, 11.035);
		collector.AfterSubmit(103, 0, true);
		Check(collector.Read(11.036, true).samples.empty(), "duplicate eye produced a sample");
		collector.Begin(104, 11.04, true);
		collector.BeforeSubmit(104, 0, 11.044);
		collector.AfterSubmit(104, 0, true);
		collector.Begin(105, 11.05, true);
		Submit(collector, 105, 11.05);
		collector.Begin(106, 11.06, true);
		Check(!collector.Read(11.06, true).latest.hasFrame, "missing eye did not break cadence");
		collector.Begin(107, 11.07, false);
		Check(collector.Read(11.07, true).samples.empty(), "failed pose wait retained timings");
		collector.Stop();
		Check(queries.starts == queries.finishes, "an active disjoint query was not closed");
	}

	void RealGpuQueries()
	{
		winrt::com_ptr<ID3D11Device> device;
		winrt::com_ptr<ID3D11DeviceContext> context;
		HRESULT creation = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_DEBUG, nullptr, 0,
			D3D11_SDK_VERSION, device.put(), nullptr, context.put());
		if (creation == DXGI_ERROR_SDK_COMPONENT_MISSING)
			creation = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
				D3D11_SDK_VERSION, device.put(), nullptr, context.put());
		Check(SUCCEEDED(creation), "WARP device creation failed");
		auto debug = device.try_as<ID3D11InfoQueue>();
		if (debug)
			debug->ClearStoredMessages();
		GpuQueries queries;
		queries.SetDevice(device.get(), context.get());
		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = desc.Height = 1024;
		desc.MipLevels = desc.ArraySize = 1;
		desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		desc.SampleDesc.Count = 1;
		desc.BindFlags = D3D11_BIND_RENDER_TARGET;
		winrt::com_ptr<ID3D11Texture2D> texture;
		winrt::com_ptr<ID3D11RenderTargetView> view;
		Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, texture.put())) &&
				  SUCCEEDED(device->CreateRenderTargetView(texture.get(), nullptr, view.put())),
			"test render target failed");
		Check(queries.Start(0), "GPU timestamp allocation failed");
		winrt::com_ptr<ID3D11Query> profilerClock;
		const D3D11_QUERY_DESC clockDesc{ D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
		Check(SUCCEEDED(device->CreateQuery(&clockDesc, profilerClock.put())), "overlapping profiler clock creation failed");
		context->Begin(profilerClock.get());
		const float colour[4]{ 0.2f, 0.3f, 0.4f, 1.0f };
		for (unsigned i = 0; i < 16; ++i)
			context->ClearRenderTargetView(view.get(), colour);
		queries.Finish(0);
		context->End(profilerClock.get());
		context->Flush();
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		QueryResult result;
		do {
			result = queries.Read(0);
			if (!result.complete)
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
		} while (!result.complete && std::chrono::steady_clock::now() < deadline);
		Check(result.complete && result.milliseconds > 0.0f, "real GPU timestamps did not produce a measured interval");
		if (debug) {
			for (UINT64 i = 0; i < debug->GetNumStoredMessages(); ++i) {
				SIZE_T size = 0;
				debug->GetMessage(i, nullptr, &size);
				std::vector<std::uint8_t> storage(size);
				auto* message = reinterpret_cast<D3D11_MESSAGE*>(storage.data());
				Check(SUCCEEDED(debug->GetMessage(i, message, &size)) && message->Severity > D3D11_MESSAGE_SEVERITY_ERROR,
					"D3D11 reported an error with overlapping timing queries");
			}
		}
		std::cout << "WARP measured GPU interval: " << result.milliseconds << " ms\n";
	}

	void RejectLateGpuPublication()
	{
		FakeQueries queries;
		queries.ready = false;
		Collector collector(queries);
		collector.Request();
		collector.Begin(1, 10.0, true);
		Submit(collector, 1, 10.0);
		queries.ready = true;
		collector.Request();
		collector.Begin(2, 10.3, true);
		const auto result = collector.Read(10.3, true);
		Check(result.latest.hasCpu && !result.latest.hasGpu,
			"GPU completion arriving after its deadline must not be published as a valid measurement");
	}

	void ReaderLifetimeAndIdleHooks()
	{
		FakeQueries queries;
		std::atomic_bool gate{ false };
		SamplingSession session(queries, gate);
		unsigned ownershipAttempts = 0, clockReads = 0, callbacks = 0;
		double now = 10.0;
		const auto clock = [&] { ++clockReads; return now; };
		const auto acquire = [&] { ++ownershipAttempts; return true; };
		const auto observeFrame = [&](std::uint64_t cycle) {
			session.Observe(acquire, [](auto&) {}, [&](auto& collector) {
				++callbacks;
				collector.Begin(cycle, clock(), true);
				Submit(collector, cycle, now); });
		};
		for (unsigned i = 0; i < 1000; ++i) {
			observeFrame(i + 1);
			session.FinishReadFrame();
		}
		Check(!ownershipAttempts && !clockReads && !callbacks && !queries.reads && !queries.starts,
			"cold hidden-menu hooks did sampling work");
		for (unsigned i = 1; i <= 10; ++i) {
			now += 0.01;
			session.Read(clock, false);
			observeFrame(i);
			session.FinishReadFrame();
		}
		Check(queries.starts == 10, "active readers did not start timing queries");
		const auto epoch = session.Read(clock, false).epoch;
		session.FinishReadFrame();
		// Closing can leave an interval open; its cleanup must never poll old queries.
		session.Observe(acquire, [](auto&) {}, [&](auto& collector) { collector.Begin(11, clock(), true); });
		session.FinishReadFrame();
		const auto readsBeforeClose = queries.reads;
		const auto startsBeforeClose = queries.starts;
		observeFrame(12);
		Check(!gate && queries.starts == startsBeforeClose && queries.reads == readsBeforeClose &&
				  queries.starts == queries.finishes,
			"close did not stop after ending the outstanding query");
		const auto idleOwnership = ownershipAttempts, idleClocks = clockReads, idleCallbacks = callbacks;
		for (unsigned i = 0; i < 5000; ++i) {
			observeFrame(13 + i);
			session.FinishReadFrame();
		}
		Check(ownershipAttempts == idleOwnership && clockReads == idleClocks && callbacks == idleCallbacks &&
				  queries.reads == readsBeforeClose && queries.starts == startsBeforeClose,
			"closed-menu hooks performed ownership, clock, sampling or query-read work");
		now += 2.0;
		const auto reopened = session.Read(clock, true);
		Check(reopened.epoch > epoch && reopened.samples.empty(), "reopen retained previous-session history");
		// Explicit measurements are readers even when no UI is drawn.
		for (unsigned i = 0; i < 100; ++i) {
			now += 0.01;
			observeFrame(6000 + i);
			const auto snapshot = session.Read(clock, true);
			if (i == 1)
				Check(!snapshot.latest.hasFrame, "closed-menu gap leaked into the resumed cadence");
			if (i > 2)
				Check(snapshot.latest.hasFrame && snapshot.latest.hasGpu && snapshot.latest.hasCpu,
					"closed-menu explicit measurement stopped sampling");
			session.FinishReadFrame();
		}
		session.Observe([] { return false; }, [](auto&) {}, [&](auto&) { Check(false, "failed ownership ran GPU work"); });
		Check(session.Read(clock, true).samples.empty(), "failed renderer ownership published stale history");
		observeFrame(7000);
		session.FinishReadFrame();
		Check(session.Read(clock, true).samples.empty(), "ownership recovery retained broken history");
		session.FinishReadFrame();
		session.FinishReadFrame();
		observeFrame(7001);
		Check(!gate && queries.starts == queries.finishes, "ownership recovery leaked an active interval");
	}

	void BusyReaderDoesNotBlockRendering()
	{
		FakeQueries queries;
		std::atomic_bool gate{ false };
		SamplingSession session(queries, gate);
		std::latch reading(1), releaseReader(1);
		std::jthread reader([&] {
			session.Read([&] { reading.count_down(); releaseReader.wait(); return 10.0; }, false);
		});
		reading.wait();
		auto observation = std::async(std::launch::async, [&] {
			session.Observe([] { return true; }, [](auto&) {}, [&](auto&) { Check(false, "busy sampler was accessed concurrently"); });
		});
		const bool nonblocking = observation.wait_for(std::chrono::seconds(1)) == std::future_status::ready;
		releaseReader.count_down();
		reader.join();
		observation.get();
		Check(nonblocking, "render observation waited for a UI reader");
		Check(session.Read([] { return 10.01; }, true).samples.empty(), "missed observation retained readable history");
	}

	void ReopenAndReplaceDeviceBeforeCleanup()
	{
		FakeQueries queries;
		std::atomic_bool gate{ false };
		SamplingSession session(queries, gate);
		double now = 10.0;
		const auto clock = [&] { return now; };
		session.Read(clock, false);
		session.Observe([] { return true; }, [](auto&) {}, [&](auto& collector) { collector.Begin(1, now, true); });
		session.FinishReadFrame();
		session.FinishReadFrame();
		Check(session.Read(clock, true).samples.empty(), "reopen before cleanup retained an active interval");
		session.Observe([] { return true; }, [](auto&) {}, [&](auto& collector) { collector.Begin(2, now + 0.01, true); });
		Check(queries.starts == 2 && queries.finishes == 1, "reopen did not retire the interrupted interval once");
		session.FinishReadFrame();
		session.FinishReadFrame();
		const auto previousFinishes = queries.finishes, previousReads = queries.reads;
		session.Observe([] { return true; }, [&](auto& collector) {
			collector.DiscardDeviceQueries();
			Check(queries.finishes == previousFinishes && queries.reads == previousReads,
				"replacement context ownership issued commands to the previous device");
			queries = {}; }, [&](auto&) { Check(false, "device replacement restarted a closed session"); });
		Check(!gate && !queries.finishes && !queries.reads && !queries.starts,
			"device replacement cleanup touched new-device queries");
		now = 12.0;
		session.Read(clock, false);
		session.Observe([] { return true; }, [](auto&) {}, [&](auto& collector) {
			collector.Begin(3, now, true);
			Submit(collector, 3, now); });
		Check(queries.starts == 1 && queries.finishes == 1, "replacement device did not resume fresh query ownership");
	}
}

int main()
{
	try {
		HistoryAndDemand();
		InvalidAndDelayedQueries();
		RejectLateGpuPublication();
		ReaderLifetimeAndIdleHooks();
		BusyReaderDoesNotBlockRendering();
		ReopenAndReplaceDeviceBeforeCleanup();
		RealGpuQueries();
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
	std::cout << "OpenComposite timing tests passed\n";
}
