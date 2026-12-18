#pragma once

#include "Utils/ShaderCompileContext.h"

#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <stdexcept>
#include <stop_token>

/** Render-thread-owned menu programs; compilation uses only owned request inputs. */
class VRMenuShaders
{
public:
	~VRMenuShaders()
	{
		if (request)
			request->cancelled.store(true, std::memory_order_release);
	}

	struct Programs
	{
		winrt::com_ptr<ID3D11VertexShader> vertex;
		winrt::com_ptr<ID3D11PixelShader> composite, pointerOverlay, pointerComposite;
		explicit operator bool() const { return vertex && composite && pointerOverlay && pointerComposite; }
	};

	const Programs& Get() const { return ready; }
	/** Arm preparation only when the optional menu presentation path is needed. */
	void RequestPreparation() { requested = true; }
	bool NeedsService() const { return requested && (!attempted || job.valid() || sourceChanged.load(std::memory_order_relaxed)); }
	/** Keep ready programs, but cancel unfinished work when its presentation path is unavailable. */
	void Suspend()
	{
		requested = false;
		if (job.valid()) {
			request->cancelled.store(true, std::memory_order_release);
			attempted = false;
		}
	}

	/** File-watcher notification; invalidation and publication occur at a frame boundary. */
	void SourceChanged() { sourceChanged.store(true, std::memory_order_release); }

	/** Explicit clears and device changes also cancel any unpublished generation. */
	void Clear()
	{
		ready = {};
		attempted = false;
		if (request)
			request->cancelled.store(true, std::memory_order_release);
	}

	/** Unrelated feature changes retain programs only with identical compiler/device inputs. */
	void PreserveOrClear(const Util::ShaderCompileContext& context)
	{
		if (!request || !SameInputs(request->context, context))
			Clear();
	}

	/** Never waits: at most one pool task remains owned, even across repeated clears. */
	template <class Capture, class Submit>
	void Service(Capture&& capture, Submit&& submit, std::stop_token stop)
	{
		if (!NeedsService())
			return;
		if (sourceChanged.exchange(false, std::memory_order_acq_rel))
			Clear();
		if (job.valid()) {
			if (job.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
				return;
			auto completed = std::move(job);
			try {
				if (!request->Cancelled() && !SameInputs(request->context, capture()))
					Clear();
				// A watcher notification may arrive while checking the completed request.
				if (sourceChanged.exchange(false, std::memory_order_acq_rel))
					Clear();
				auto finished = completed.get();
				if (!request->Cancelled()) {
					if (!finished)
						throw std::runtime_error("VR menu shader preparation did not produce all programs");
					ready = std::move(finished);
				}
			} catch (...) {
				if (!request->Cancelled())
					throw;
			}
		}
		if (attempted || stop.stop_requested())
			return;
		// A failed attempt stays latched until an explicit invalidation permits retry.
		attempted = true;
		auto next = std::make_shared<Request>();
		next->context = capture();
		next->stop = stop;
		if (!next->context.device ||
			(next->context.device->GetCreationFlags() & D3D11_CREATE_DEVICE_SINGLETHREADED))
			throw std::runtime_error("VR menu preparation requires a multithread-capable D3D11 device");
		request = std::move(next);
		job = submit([owned = request] { return owned->Build(); });
	}

private:
	struct Request
	{
		Util::ShaderCompileContext context;
		std::stop_token stop;
		std::atomic_bool cancelled{ false };
		bool Cancelled() const { return cancelled.load(std::memory_order_acquire) || stop.stop_requested(); }
		Programs Build() const;
	};
	static bool SameInputs(const Util::ShaderCompileContext& a, const Util::ShaderCompileContext& b)
	{
		return a.device == b.device && a.defines == b.defines && a.flags == b.flags &&
		       a.developerMode == b.developerMode && a.reverseZ == b.reverseZ;
	}
	Programs ready;
	std::shared_ptr<Request> request;
	std::future<Programs> job;
	std::atomic_bool sourceChanged{ false };
	bool attempted = false;
	bool requested = false;
};
