#include "Features/Upscaling/VRMenuShaders.h"
#include "d3d_resource_naming.h"

#include <d3dcompiler.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <new>
#include <thread>
#include <utility>

namespace
{
	void Require(bool value, const char* message)
	{
		if (!value)
			throw std::runtime_error(message);
	}
	unsigned compiles = 0;
	unsigned failCompile = 0;
	bool throwCompile = false;
	std::function<void()> duringCompile;
}

ID3D11DeviceChild* Util::CompileShader(const ShaderCompileContext& context, const wchar_t* path,
	const std::vector<std::pair<const char*, const char*>>& defines, const char* profile, const char* entry)
{
	++compiles;
	if (duringCompile)
		duringCompile();
	if (failCompile == compiles) {
		if (throwCompile)
			throw std::runtime_error("injected compiler exception");
		return nullptr;
	}
	const auto root = std::filesystem::path(__FILE__).parent_path().parent_path() / "features/Upscaling/Shaders";
	std::ifstream input(root / "Upscaling" / std::filesystem::path(path).filename());
	Require(input.good(), "missing production menu shader");
	const std::string source{ std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>() };
	std::vector<D3D_SHADER_MACRO> macros;
	for (const auto& [name, value] : context.defines)
		macros.push_back({ name.c_str(), value.c_str() });
	for (const auto& [name, value] : defines)
		macros.push_back({ name, value });
	macros.push_back({ profile[0] == 'v' ? "VSHADER" : "PSHADER", "" });
	macros.push_back({ nullptr, nullptr });
	winrt::com_ptr<ID3DBlob> code, errors;
	const auto hr = D3DCompile(source.data(), source.size(), (root / "menu-test.hlsl").string().c_str(),
		macros.data(), D3D_COMPILE_STANDARD_FILE_INCLUDE, entry, profile, context.flags, 0, code.put(), errors.put());
	if (FAILED(hr) && errors)
		throw std::runtime_error(static_cast<const char*>(errors->GetBufferPointer()));
	winrt::check_hresult(hr);
	if (profile[0] == 'v') {
		winrt::com_ptr<ID3D11VertexShader> shader;
		winrt::check_hresult(context.device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, shader.put()));
		return shader.detach();
	}
	winrt::com_ptr<ID3D11PixelShader> shader;
	winrt::check_hresult(context.device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, shader.put()));
	return shader.detach();
}

struct PreparationFixture
{
	Util::ShaderCompileContext context;
	VRMenuShaders shaders;
	std::stop_source stop;
	std::packaged_task<VRMenuShaders::Programs()> queued;
	unsigned submissions = 0, captures = 0;

	PreparationFixture()
	{
		winrt::check_hresult(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
			D3D11_SDK_VERSION, context.device.put(), nullptr, nullptr));
		context.defines = { { "VR", "" } };
		context.flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3;
	}
	Util::ShaderCompileContext Capture()
	{
		++captures;
		return context;
	}
	template <class Work>
	auto Submit(Work work)
	{
		Require(!queued.valid(), "more than one outstanding preparation");
		++submissions;
		queued = std::packaged_task<VRMenuShaders::Programs()>(std::move(work));
		return queued.get_future();
	}
	void Finish()
	{
		std::jthread worker(std::move(queued));
		worker.join();
	}
	void Service()
	{
		shaders.Service([&] { return Capture(); }, [&](auto work) { return Submit(std::move(work)); }, stop.get_token());
	}
	void Start()
	{
		shaders.RequestPreparation();
		Service();
	}
};

void TestLifecycle()
{
	PreparationFixture fixture;
	auto& context = fixture.context;
	auto& shaders = fixture.shaders;
	auto& stop = fixture.stop;
	auto& queued = fixture.queued;
	auto& submissions = fixture.submissions;
	auto& captures = fixture.captures;
	auto capture = [&] { return fixture.Capture(); };
	auto submit = [&](auto work) { return fixture.Submit(std::move(work)); };
	auto finish = [&] { fixture.Finish(); };
	auto service = [&] { fixture.Service(); };
	service();
	Require(!shaders.NeedsService() && captures == 0 && submissions == 0, "unused menu paths must not prepare or capture inputs");
	shaders.RequestPreparation();
	service();
	Require(compiles == 0 && !shaders.Get(), "presentation must not compile or publish pending programs");
	for (unsigned i = 0; i != 10000; ++i)
		service();
	Require(captures == 1 && submissions == 1, "pending service must not queue or capture repeatedly");
	finish();
	Require(!shaders.Get(), "worker must not publish directly");
	service();
	Require(static_cast<bool>(shaders.Get()) && compiles == 4 && !shaders.NeedsService(), "all four production programs must publish together");
	auto* first = shaders.Get().composite.get();
	shaders.PreserveOrClear(context);
	for (unsigned i = 0; i != 10000; ++i)
		service();
	Require(shaders.Get().composite.get() == first && compiles == 4 && captures == 2,
		"unchanged feature inputs must preserve objects without more work");

	shaders.Clear();
	service();
	for (unsigned i = 0; i != 100; ++i) {
		shaders.Clear();
		service();
	}
	Require(submissions == 2 && !shaders.Get(), "clear storms must stay bounded and invalidate ready objects");
	finish();
	service();
	Require(compiles == 4 && submissions == 3 && !shaders.Get(), "cancelled queued requests must do no work or publish");
	finish();
	shaders.SourceChanged();
	service();
	Require(!shaders.Get() && submissions == 4, "source change must reject a completed stale result");
	finish();
	service();
	Require(static_cast<bool>(shaders.Get()), "source invalidation must recover");

	context.defines.emplace_back("TEST_CUSTOM", "1");
	shaders.PreserveOrClear(context);
	Require(!shaders.Get(), "changed compiler defines must invalidate");
	service();
	failCompile = compiles + 2;
	finish();
	bool failed = false;
	try {
		service();
	} catch (const std::exception&) {
		failed = true;
	}
	Require(failed && !shaders.Get() && !shaders.NeedsService(), "partial failure must remain native and latch");
	const auto failedSubmissions = submissions;
	service();
	Require(submissions == failedSubmissions, "failure must not retry every frame");
	shaders.Clear();
	service();
	failCompile = compiles + 1;
	throwCompile = true;
	finish();
	failed = false;
	try {
		service();
	} catch (const std::exception&) {
		failed = true;
	}
	Require(failed && !shaders.Get(), "worker exceptions must reach the frame service");
	failCompile = 0;
	throwCompile = false;

	shaders.Clear();
	service();
	duringCompile = [&] { stop.request_stop(); };
	const auto beforeStop = compiles;
	finish();
	duringCompile = {};
	service();
	Require(compiles == beforeStop + 1 && !shaders.Get(), "shutdown must stop between shaders and reject partial output");

	stop = std::stop_source{};
	shaders.Clear();
	service();
	finish();
	service();
	context.flags ^= D3DCOMPILE_SKIP_VALIDATION;
	shaders.PreserveOrClear(context);
	Require(!shaders.Get(), "compiler flag changes must invalidate");
	service();
	finish();
	service();
	context.reverseZ = !context.reverseZ;
	shaders.PreserveOrClear(context);
	Require(!shaders.Get(), "depth convention changes must invalidate");
	service();
	finish();
	service();
	context.developerMode = !context.developerMode;
	shaders.PreserveOrClear(context);
	Require(!shaders.Get(), "developer-mode changes must invalidate");
	service();
	finish();
	service();
	context.device = nullptr;
	winrt::check_hresult(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
		D3D11_SDK_VERSION, context.device.put(), nullptr, nullptr));
	shaders.PreserveOrClear(context);
	Require(!shaders.Get(), "device replacement must invalidate");
	service();
	finish();
	service();
	Require(static_cast<bool>(shaders.Get()), "replacement device must recover");
	shaders.Clear();
	failed = false;
	try {
		shaders.Service(capture, [](auto) -> std::future<VRMenuShaders::Programs> { throw std::runtime_error("injected pool submission failure"); }, stop.get_token());
	} catch (const std::exception&) {
		failed = true;
	}
	Require(failed && !shaders.Get() && !shaders.NeedsService(), "submission failure must latch without a render-thread retry loop");
	shaders.Clear();
	service();
	{
		auto discarded = std::move(queued);
	}
	failed = false;
	try {
		service();
	} catch (const std::exception&) {
		failed = true;
	}
	Require(failed, "purged pool job must report failure");
	Require(!shaders.Get(), "purged pool job must retain native UI");
	Require(!shaders.NeedsService(), "purged pool job failure must stay latched");
	const auto beforeRelease = compiles;
	{
		VRMenuShaders releasedOwner;
		releasedOwner.RequestPreparation();
		releasedOwner.Service(capture, submit, stop.get_token());
	}
	finish();
	Require(compiles == beforeRelease, "released owners must cancel without blocking or using destroyed state");
	context.device = nullptr;
	winrt::check_hresult(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr,
		D3D11_CREATE_DEVICE_SINGLETHREADED, nullptr, 0, D3D11_SDK_VERSION, context.device.put(), nullptr, nullptr));
	shaders.Clear();
	failed = false;
	try {
		service();
	} catch (const std::exception&) {
		failed = true;
	}
	Require(failed && !queued.valid() && !shaders.NeedsService(), "single-threaded devices must keep native UI without scheduling device calls");
}

void TestCompletionRaces()
{
	PreparationFixture f;
	f.Start();
	f.Finish();
	f.context.defines.emplace_back("CHANGED_WHILE_PENDING", "1");
	f.Service();
	Require(!f.shaders.Get() && f.submissions == 2, "completed work with stale compiler inputs must be replaced before publication");
	f.Finish();
	f.Service();
	Require(static_cast<bool>(f.shaders.Get()), "changed inputs must recover");

	f.shaders.Clear();
	f.Service();
	f.Finish();
	bool notify = true;
	f.shaders.Service([&] {
		if (std::exchange(notify, false)) f.shaders.SourceChanged();
		return f.Capture(); }, [&](auto work) { return f.Submit(std::move(work)); }, f.stop.get_token());
	Require(!f.shaders.Get() && f.submissions == 4, "source edit during completion validation must reject stale programs");
	f.Finish();
	f.Service();

	f.shaders.Clear();
	f.Service();
	f.Finish();
	bool failed = false;
	try {
		f.shaders.Service([]() -> Util::ShaderCompileContext { throw std::bad_alloc{}; },
			[&](auto work) { return f.Submit(std::move(work)); }, f.stop.get_token());
	} catch (const std::bad_alloc&) {
		failed = true;
	}
	Require(failed && !f.shaders.Get() && !f.shaders.NeedsService(), "input validation failure must drain the completed future and latch");

	f.shaders.Clear();
	f.Start();
	std::promise<void> entered, released;
	auto enteredFuture = entered.get_future();
	auto releasedFuture = released.get_future();
	duringCompile = [&] { entered.set_value(); releasedFuture.wait(); };
	const auto beforeSuspend = compiles;
	std::jthread worker(std::move(f.queued));
	enteredFuture.wait();
	f.Service();
	f.shaders.Suspend();
	released.set_value();
	worker.join();
	duringCompile = {};
	f.Service();
	Require(compiles == beforeSuspend + 1 && !f.shaders.Get() && !f.shaders.NeedsService(), "suspension must stop between shaders without publishing or polling unused work");
	f.Start();
	f.Finish();
	f.Service();
	Require(static_cast<bool>(f.shaders.Get()), "resuming must replace cancelled work");
	auto* ready = f.shaders.Get().composite.get();
	const auto beforeResume = f.submissions;
	f.shaders.Suspend();
	f.Start();
	Require(f.shaders.Get().composite.get() == ready && f.submissions == beforeResume, "suspension must preserve ready shaders without new work");
}

namespace globals
{
	PreparationFixture* fixture = nullptr;
	struct TestState
	{
		bool safeMode = false;
		bool IsSaveLoadSafeModeActive() const { return safeMode; }
	}* state = nullptr;
	struct TestCache
	{
		bool enabled = true;
		mutable unsigned enabledReads = 0;
		bool IsEnabled() const
		{
			++enabledReads;
			return enabled;
		}
		std::jthread managementJthread;
		struct Pool
		{
			template <class Work>
			auto submit_task(Work work)
			{
				return fixture->Submit(std::move(work));
			}
		} compilationPool;
	}* shaderCache = nullptr;
	namespace d3d
	{
		ID3D11Device* device = nullptr;
	}
}

Util::ShaderCompileContext Util::CaptureShaderCompileContext() { return globals::fixture->Capture(); }
namespace logger
{
	unsigned warnings = 0;
	template <class... Args>
	void warn(const char*, Args&&...)
	{
		++warnings;
	}
}
struct Upscaling
{
	VRMenuShaders vrMenuShaders;
	bool lost = false, transport = true;
	bool IsSubmitStageDeviceLost() const { return lost; }
	bool IsVRMenuTransportContractPresent() const { return transport; }
	bool MarkSubmitStageDeviceLostIfNeeded(const std::exception&, const char*) { return lost; }
	bool MarkSubmitStageDeviceLostIfDeviceRemoved(const char*) { return lost; }
	void ServiceVRMenuShaders();
};
#include "vr_menu_shader_service_under_test.h"

void TestServiceAdmission()
{
	PreparationFixture f;
	Upscaling upscaling;
	globals::TestState state;
	globals::TestCache cache;
	globals::fixture = &f;
	const auto restore = [&] {
		globals::shaderCache = &cache;
		globals::state = &state;
		globals::d3d::device = f.context.device.get();
		cache.enabled = true;
		state.safeMode = false;
		upscaling.lost = false;
		upscaling.transport = true;
	};
	restore();
	for (unsigned i = 0; i != 10000; ++i) upscaling.ServiceVRMenuShaders();
	Require(cache.enabledReads == 0 && f.captures == 0 && f.submissions == 0,
		"unused production service must not inspect settings, capture inputs or submit work");
	for (unsigned gate = 0; gate != 7; ++gate) {
		restore();
		switch (gate) {
		case 0:
			cache.enabled = false;
			break;
		case 1:
			state.safeMode = true;
			break;
		case 2:
			upscaling.lost = true;
			break;
		case 3:
			upscaling.transport = false;
			break;
		case 4:
			globals::shaderCache = nullptr;
			break;
		case 5:
			globals::state = nullptr;
			break;
		case 6:
			globals::d3d::device = nullptr;
			break;
		}
		upscaling.vrMenuShaders.RequestPreparation();
		upscaling.ServiceVRMenuShaders();
		Require(!upscaling.vrMenuShaders.NeedsService() && f.captures == 0 && f.submissions == 0,
			"unavailable production service must disarm without allocating or compiling");
	}
	restore();
	upscaling.vrMenuShaders.RequestPreparation();
	upscaling.ServiceVRMenuShaders();
	Require(f.submissions == 1 && !upscaling.vrMenuShaders.Get(), "eligible production service must queue asynchronously");
	cache.enabled = false;
	upscaling.ServiceVRMenuShaders();
	const auto before = compiles;
	f.Finish();
	Require(compiles == before && !upscaling.vrMenuShaders.NeedsService(), "disabling custom shaders must cancel queued menu preparation");
	restore();
	upscaling.vrMenuShaders.RequestPreparation();
	upscaling.ServiceVRMenuShaders();
	f.Finish();
	upscaling.ServiceVRMenuShaders();
	Require(static_cast<bool>(upscaling.vrMenuShaders.Get()), "production service must resume and publish complete shaders");
	const auto reads = cache.enabledReads;
	const auto captures = f.captures;
	for (unsigned i = 0; i != 10000; ++i) upscaling.ServiceVRMenuShaders();
	Require(cache.enabledReads == reads && f.captures == captures && logger::warnings == 0,
		"ready production service must not poll settings, capture inputs or log");
	globals::fixture = nullptr;
	globals::shaderCache = nullptr;
	globals::state = nullptr;
	globals::d3d::device = nullptr;
}

int main()
{
	try {
		TestLifecycle();
		TestCompletionRaces();
		TestServiceAdmission();
		std::cout << "VR menu asynchronous lifecycle, publication races and production shader variants passed (WARP).\n";
		return 0;
	} catch (const std::exception& e) {
		std::cerr << e.what() << '\n';
		return 1;
	}
}
