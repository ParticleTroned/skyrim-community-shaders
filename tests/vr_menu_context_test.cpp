#define NOMINMAX
#include "Utils/ComputeState.h"
#include "Utils/DeviceContextState.h"
#include "d3d11_shader_test.h"
#include "render_map_context_com_fixture.h"

#include <cstdint>
#include <iostream>
#include <memory>
#include <stdexcept>

namespace globals::d3d
{
	ID3D11Device* device = nullptr;
	ID3D11DeviceContext* context = nullptr;
}
namespace logger
{
	unsigned errorCount = 0;
	template <class... Args>
	void warn(const char*, Args&&...)
	{}
	template <class... Args>
	void error(const char*, Args&&...)
	{
		++errorCount;
	}
}

struct VR
{
	struct InSceneResources
	{
		bool initialized = false;
		winrt::com_ptr<ID3D11DeviceContext1> immediateContext;
		std::unique_ptr<Util::IsolatedDeviceContextState> overlayContextState;
	} inSceneResources;
	void InitInSceneResources();
};

#include "vr_menu_context_under_test.h"

namespace
{
	struct UnsupportedComputeContext : CSX::RenderMap::ContextHookFixture::Context
	{
		unsigned contextQueries = 0;
		HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** output) override
		{
			if (!output)
				return E_POINTER;
			*output = nullptr;
			if (iid == __uuidof(IUnknown) || iid == __uuidof(ID3D11DeviceChild) || iid == __uuidof(ID3D11DeviceContext)) {
				AddRef();
				*output = static_cast<ID3D11DeviceContext*>(this);
				return S_OK;
			}
			if (iid == __uuidof(ID3D11DeviceContext1))
				++contextQueries;
			return E_NOINTERFACE;
		}
	};

	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}

	void VerifyComputeRestoration(ID3D11Device* device, ID3D11DeviceContext1* context)
	{
		D3D11_BUFFER_DESC desc{};
		desc.ByteWidth = 512;
		desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		winrt::com_ptr<ID3D11Buffer> constants;
		D3D11ShaderTest::Check(device->CreateBuffer(&desc, nullptr, constants.put()));
		Util::SetResourceName(constants.get(), "VRMenuContextTest::Constants");
		auto* buffer = constants.get();
		const UINT first = 16, count = 16;
		context->CSSetConstantBuffers1(0, 1, &buffer, &first, &count);
		context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		{
			D3DState::ComputeState compute(context, 1, 1);
			ID3D11Buffer* empty = nullptr;
			context->CSSetConstantBuffers(0, 1, &empty);
		}
		winrt::com_ptr<ID3D11Buffer> restored;
		UINT restoredFirst = 0, restoredCount = 0;
		context->CSGetConstantBuffers1(0, 1, restored.put(), &restoredFirst, &restoredCount);
		Require(restored == constants && restoredFirst == first && restoredCount == count,
			"compute fallback lost the original constant-buffer binding or window");
		D3D11_PRIMITIVE_TOPOLOGY topology{};
		context->IAGetPrimitiveTopology(&topology);
		Require(topology == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST,
			"compute fallback changed raster state");
		context->ClearState();
	}
}

int main()
try {
	winrt::com_ptr<ID3D11Device> device;
	winrt::com_ptr<ID3D11DeviceContext> context;
	constexpr D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
	D3D11ShaderTest::Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
		&level, 1, D3D11_SDK_VERSION, device.put(), nullptr, context.put()));
	globals::d3d::device = device.get();
	globals::d3d::context = context.get();
	Util::RegisterDeviceContextStateForHooks(context.get());

	VR normal;
	normal.InitInSceneResources();
	Require(normal.inSceneResources.initialized && normal.inSceneResources.immediateContext && normal.inSceneResources.overlayContextState,
		"normal menu initialization lost its context or isolated state");

	Util::DisableDeviceContextStateIsolation(context.get());
	VR fallback;
	fallback.InitInSceneResources();
	Require(fallback.inSceneResources.initialized && fallback.inSceneResources.immediateContext && !fallback.inSceneResources.overlayContextState,
		"unavailable state isolation disabled the independent menu compute path");
	Require(Util::SameIdentity(context.get(), fallback.inSceneResources.immediateContext.get()),
		"menu compute state refers to a different context");
	{
		Util::ScopedDeviceContextState raster(normal.inSceneResources.immediateContext.get(), normal.inSceneResources.overlayContextState.get());
		Require(!raster, "compute recovery re-enabled unsafe raster state swaps");
	}
	VerifyComputeRestoration(device.get(), fallback.inSceneResources.immediateContext.get());

	Util::UseManualDeviceContextState(true);
	VR manual;
	manual.InitInSceneResources();
	Require(manual.inSceneResources.initialized && manual.inSceneResources.immediateContext && manual.inSceneResources.overlayContextState &&
				manual.inSceneResources.overlayContextState->bindings && !manual.inSceneResources.overlayContextState->native,
		"menu context recovery broke manual raster-state restoration");
	Util::UseManualDeviceContextState(false);

	globals::d3d::context = nullptr;
	VR missing;
	missing.InitInSceneResources();
	Require(!missing.inSceneResources.initialized && !missing.inSceneResources.immediateContext && !missing.inSceneResources.overlayContextState,
		"missing renderer context published usable menu resources");
	globals::d3d::context = context.get();
	globals::d3d::device = nullptr;
	VR missingDevice;
	missingDevice.InitInSceneResources();
	Require(!missingDevice.inSceneResources.initialized && !missingDevice.inSceneResources.immediateContext && !missingDevice.inSceneResources.overlayContextState,
		"missing renderer device published usable menu resources");
	globals::d3d::device = device.get();
	Require(logger::errorCount == 0, "usable or absent renderer resources logged an initialization error");

	UnsupportedComputeContext unsupportedContext;
	globals::d3d::context = &unsupportedContext;
	VR unavailable;
	unavailable.InitInSceneResources();
	Require(unsupportedContext.contextQueries == 2 && unsupportedContext.references == 1 && logger::errorCount == 1 &&
				!unavailable.inSceneResources.initialized && !unavailable.inSceneResources.immediateContext && !unavailable.inSceneResources.overlayContextState,
		"unsupported compute context did not fail closed with a diagnostic");
	globals::d3d::context = nullptr;
	globals::d3d::device = nullptr;
	std::cout << "Menu context survives unavailable isolation; raster swaps remain disabled\n";
	return 0;
} catch (const std::exception& error) {
	std::cerr << error.what() << '\n';
	return 1;
}
