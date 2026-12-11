#include "Features/ScreenshotReadback.h"

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

using HRESULT = std::int32_t;
constexpr HRESULT S_OK = 0, S_FALSE = 1;
constexpr HRESULT E_PENDING = static_cast<HRESULT>(0x8000000a), E_ABORT = static_cast<HRESULT>(0x80004004);
constexpr HRESULT E_FAIL = static_cast<HRESULT>(0x80004005), E_POINTER = static_cast<HRESULT>(0x80004003);
constexpr HRESULT DXGI_ERROR_WAS_STILL_DRAWING = static_cast<HRESULT>(0x887a000a);
constexpr unsigned ERROR_TIMEOUT = 1460, D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION = 16384;
constexpr HRESULT HRESULT_FROM_WIN32(unsigned value) { return static_cast<HRESULT>(0x80070000 | value); }
constexpr bool FAILED(HRESULT value) { return value < 0; }
struct D3D11_MAPPED_SUBRESOURCE
{
	void* pData;
	unsigned RowPitch;
	unsigned DepthPitch;
};
struct ID3D11Texture2D
{
	std::vector<std::byte> pixels;
	unsigned pitch = 0;
};
struct ID3D11DeviceContext
{
	std::thread::id owner = std::this_thread::get_id();
	unsigned attempts = 0, maps = 0, unmaps = 0;
	bool busy = false;
};
namespace winrt
{
	template <class T>
	struct com_ptr
	{
		std::shared_ptr<T> value;
		T* get() const { return value.get(); }
		explicit operator bool() const { return value != nullptr; }
		com_ptr& operator=(std::nullptr_t)
		{
			value.reset();
			return *this;
		}
	};
}
namespace DirectX
{
	inline bool failAllocation = false;
	struct Image
	{
		std::size_t rowPitch = 0, height = 0;
	};
	struct ScratchImage
	{
		Image image;
		std::vector<std::byte> pixels;
		HRESULT Initialize2D(int, unsigned width, unsigned height, int, int)
		{
			if (failAllocation)
				return E_FAIL;
			image = { width * 4u, height };
			pixels.resize(image.rowPitch * height);
			return S_OK;
		}
		Image* GetImage(int, int, int) { return &image; }
		std::byte* GetPixels() { return pixels.data(); }
		std::size_t GetPixelsSize() { return pixels.size(); }
	};
}
namespace SKSE::stl
{
	template <class F>
	struct scope_exit
	{
		F run;
		explicit scope_exit(F callback) : run(std::move(callback)) {}
		~scope_exit() { run(); }
	};
}
namespace globals::game
{
	ID3D11DeviceContext* renderer = nullptr;
}
namespace Util
{
	ID3D11DeviceContext* GetRendererContextLock(ID3D11DeviceContext* owner, ID3D11DeviceContext* context)
	{
		return owner == context ? owner : nullptr;
	}
	template <class Copy>
	HRESULT TryReadbackWithRendererOwnership(ID3D11DeviceContext* context, ID3D11Texture2D* staging,
		ID3D11DeviceContext* owner, Copy copy)
	{
		if (!context || !staging || !owner)
			return E_POINTER;
		if (context->owner != std::this_thread::get_id())
			throw std::runtime_error("readback ran outside the renderer thread");
		++context->attempts;
		if (context->busy)
			return DXGI_ERROR_WAS_STILL_DRAWING;
		++context->maps;
		const SKSE::stl::scope_exit unmap([&] { ++context->unmaps; });
		return copy(D3D11_MAPPED_SUBRESOURCE{ staging->pixels.data(), staging->pitch, static_cast<unsigned>(staging->pixels.size()) });
	}
}
namespace logger
{
	template <class... Args>
	void error(const char*, Args&&...)
	{}
}
struct ScreenshotFeature
{
	struct StagedPlane
	{
		winrt::com_ptr<ID3D11Texture2D> stagingTexture;
		winrt::com_ptr<ID3D11DeviceContext> immediateContext;
		unsigned width = 0, height = 0;
		int format = 0;
	};
	struct PendingScreenshot
	{
		std::array<StagedPlane, 2> planes;
		unsigned planeCount = 0;
	};
	struct ReadbackRequest;
	struct ScreenshotWorkerState
	{
		std::mutex mutex;
		std::condition_variable condition;
		std::shared_ptr<ReadbackRequest> readback;
		std::atomic_bool readbackPending = false;
		bool stopRequested = false;
#ifdef DEVBENCH_BRIDGE_ENABLED
		bool deferEncoding = false;
#endif
	};
	std::shared_ptr<ScreenshotWorkerState> screenshotWorkerState = std::make_shared<ScreenshotWorkerState>();
	static std::shared_ptr<ReadbackRequest> ReadScreenshotPlanes(const std::shared_ptr<ScreenshotWorkerState>&, PendingScreenshot&);
	void ProcessPendingReadback();
#ifdef DEVBENCH_BRIDGE_ENABLED
	void SetBurstDeferral(bool);
#endif
};

#include "screenshot_readback_under_test.h"

void Require(bool condition, const char* message)
{
	if (!condition)
		throw std::runtime_error(message);
}
template <class Predicate>
void Wait(Predicate predicate)
{
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
	while (!predicate()) {
		Require(std::chrono::steady_clock::now() < deadline, "worker handoff did not complete");
		std::this_thread::yield();
	}
}
struct Capture
{
	ScreenshotFeature feature;
	std::shared_ptr<ID3D11DeviceContext> context = std::make_shared<ID3D11DeviceContext>();
	ScreenshotFeature::PendingScreenshot screenshot;
	std::shared_ptr<ScreenshotFeature::ReadbackRequest> result;
	std::exception_ptr error;
	std::atomic_bool done = false;
	std::jthread worker;

	Capture(unsigned eyes = 1, unsigned height = 2)
	{
		globals::game::renderer = context.get();
		screenshot.planeCount = eyes;
		for (unsigned index = 0; index < eyes; ++index) {
			auto& plane = screenshot.planes[index];
			plane.width = 1024;
			plane.height = height;
			plane.immediateContext.value = context;
			plane.stagingTexture.value = std::make_shared<ID3D11Texture2D>();
			plane.stagingTexture.value->pitch = plane.width * 4;
			plane.stagingTexture.value->pixels.resize(plane.width * 4 * height, std::byte{ 91 });
		}
		worker = std::jthread([this] {
			try {
				result = ScreenshotFeature::ReadScreenshotPlanes(feature.screenshotWorkerState, screenshot);
			} catch (...) {
				error = std::current_exception();
			}
			done.store(true, std::memory_order_release);
		});
	}
	~Capture()
	{
		{
			std::lock_guard lock(feature.screenshotWorkerState->mutex);
			feature.screenshotWorkerState->stopRequested = true;
		}
		feature.screenshotWorkerState->condition.notify_all();
		worker.join();
	}
	void Published()
	{
		Wait([&] { return feature.screenshotWorkerState->readbackPending.load(std::memory_order_acquire) || done.load(std::memory_order_acquire); });
		Require(!done, "preparation failed before publication");
	}
	void Finished()
	{
		Wait([&] { return done.load(std::memory_order_acquire); });
		if (error)
			std::rethrow_exception(error);
	}
	void Present()
	{
		const auto attempts = context->attempts;
		Wait([&] {
			feature.ProcessPendingReadback();
			return context->attempts != attempts || done.load(std::memory_order_acquire);
		});
	}
};

int main()
try {
	{
		DirectX::failAllocation = true;
		Capture capture;
		capture.Finished();
		Require(!capture.result && !capture.feature.screenshotWorkerState->readbackPending && !capture.context->attempts,
			"allocation failure must not publish work or touch D3D");
		DirectX::failAllocation = false;
	}
	{
		Capture capture(2, 2049);
		capture.Published();
		capture.Present();
		Require(!capture.done, "stereo readback exceeded one frame's byte budget");
		capture.Present();
		Require(!capture.done, "both eyes did not share the second frame's budget");
		capture.Present();
		capture.Finished();
		Require(capture.result && capture.context->maps == 4 && capture.context->maps == capture.context->unmaps,
			"three-frame stereo copy must balance every mapping");
		for (auto& plane : capture.result->planes) {
			Require(!plane.context && !plane.staging, "encoder handoff retained GPU references");
			Require(std::ranges::all_of(plane.image.pixels, [](auto byte) { return byte == std::byte{ 91 }; }), "stereo image lost rows");
		}
	}
	{
		Capture capture;
		capture.Published();
		capture.context->busy = true;
		for (int index = 0; index < 3; ++index) capture.Present();
		Require(!capture.done && capture.context->maps == 0, "busy copies must remain pending without mapping");
#ifdef DEVBENCH_BRIDGE_ENABLED
		capture.feature.SetBurstDeferral(true);
		capture.context->busy = false;
		capture.feature.ProcessPendingReadback();
		Require(capture.context->attempts == 3 && !capture.done, "deferral performed a readback");
		capture.feature.SetBurstDeferral(false);
#endif
		capture.context->busy = false;
		capture.Present();
		capture.Finished();
		Require(capture.result != nullptr, "ready copy did not recover");
	}
	{
		Capture capture;
		capture.Published();
		globals::game::renderer = nullptr;
		capture.Present();
		capture.Finished();
		Require(!capture.result && !capture.feature.screenshotWorkerState->readbackPending, "context replacement must fail and clear pending work");
	}
	{
		Capture capture;
		capture.Published();
		{
			std::lock_guard lock(capture.feature.screenshotWorkerState->mutex);
			capture.feature.screenshotWorkerState->readback->deadline = CSX::ScreenshotReadback::Deadline(std::chrono::steady_clock::now() - std::chrono::seconds(2));
		}
		capture.Present();
		capture.Finished();
		Require(!capture.result && !capture.context->attempts, "expired readback must fail before touching D3D");
	}
	{
		Capture capture;
		capture.Published();
		{
			std::lock_guard lock(capture.feature.screenshotWorkerState->mutex);
			capture.feature.screenshotWorkerState->stopRequested = true;
		}
		capture.feature.screenshotWorkerState->condition.notify_all();
		capture.Finished();
		Require(!capture.result && !capture.context->attempts && !capture.feature.screenshotWorkerState->readbackPending,
			"shutdown must release a waiting worker without requiring Present");
	}
} catch (const std::exception& error) {
	std::fprintf(stderr, "%s\n", error.what());
	return 1;
}
