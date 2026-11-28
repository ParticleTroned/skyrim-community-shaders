#include "Features/LightLimitFix/ShadowCullingPolicy.h"
#include "Features/LightLimitFix/SunShadowReuse.h"
#include "Features/LightLimitFix/SunShadowReusePolicy.h"
#include <atomic>
#include <iostream>
#include <stdexcept>

namespace S = LightLimitFixDetail::SunShadowReuse;
struct ID3D11Texture2D
{
	unsigned writes = 0;
};
namespace winrt
{
	template <class T>
	struct com_ptr
	{
		T* value = nullptr;
		T* get() const { return value; }
		void copy_from(T* pointer) { value = pointer; }
	};
}
namespace RE
{
	struct BSShadowDirectionalLight
	{};
}
namespace globals
{
	struct State
	{
		std::atomic_uint32_t frameCountAtomic{ 100 };
	} stateStorage;
	auto* state = &stateStorage;
	namespace game
	{
		bool isVR = true;
	}
	namespace features
	{
		struct Lighting
		{
			bool loaded = true;
			struct Settings
			{
				LightLimitFixDetail::ShadowCulling::Settings ShadowCulling;
			} settings;
		} lightLimitFix;
	}
}
std::uint64_t ticks = 1000;
std::uint64_t GetTickCount64() { return ticks; }

namespace LightLimitFixDetail::SunShadowReuse
{
	using Light = RE::BSShadowDirectionalLight;
	struct Camera
	{
		CameraView view;
		unsigned generation = 0;
		bool readable = true;
		bool writable = true;
	};
	struct CameraState
	{
		CameraView view;
		std::array<CameraView, 2> eyeFrusta;
		std::array<const void*, 3> arrays{};
		std::array<unsigned, 3> sizes{};
		void Restore(Camera& camera) const { camera.view = view; }
	};
	struct Descriptor
	{
		std::array<Camera*, 2> cameras;
		unsigned shadowmapIndex = 2;
		bool clearRenderTarget = true;
		unsigned matrix = 0;
	};
	struct MapState
	{
		unsigned matrix = 0;
		void Save(const Descriptor& descriptor) { matrix = descriptor.matrix; }
		void Restore(Descriptor& descriptor) const { descriptor.matrix = matrix; }
	};
#include "sun_reuse_history.h"
	Light light;
	std::array<ID3D11Texture2D, 3> textures;
	std::array<ID3D11Texture2D*, 2> targets{ &textures[0], &textures[1] };
	View next;
	unsigned draws = 0, copies = 0;
	std::atomic_uint64_t mapsReused{ 0 };
	bool nativeSucceeds = true;
	auto Cameras(Descriptor& descriptor) { return descriptor.cameras; }
	ID3D11Texture2D* Texture(unsigned map) { return targets[map]; }
	bool SnapshotCamera(Camera* camera, CameraState& state)
	{
		if (!camera || !camera->readable)
			return false;
		state.view = camera->view;
		state.eyeFrusta.fill(camera->view);
		state.arrays[0] = camera;
		state.sizes[0] = camera->generation;
		return true;
	}
	CameraView CaptureView(const CameraState& camera) { return camera.view; }
	bool RestoreCamera(Camera* camera, const CameraState& state)
	{
		if (!camera || !camera->writable)
			return false;
		state.Restore(*camera);
		return true;
	}
	void SetFrustum(CameraView& view, const CameraView& source) { view.frustum = source.frustum; }
	View BuildView(Light&, Descriptor& descriptor, unsigned count, std::uint32_t frame, const CameraState&)
	{
		auto view = next;
		view.frame = frame;
		view.count = count;
		for (unsigned eye = 0; eye < 2; ++eye)
			view.cameras[eye] = reinterpret_cast<std::uintptr_t>(descriptor.cameras[eye]);
		return view;
	}
	void renderOriginal(Light*, Descriptor* descriptor, std::uint32_t* rendered, std::uint32_t flags)
	{
		if (!nativeSucceeds)
			return;
		++*rendered;
		auto* texture = Texture((flags & 0x100) ? 1 : 0);
		if (descriptor->clearRenderTarget)
			++texture->writes;
		if (!Draining()) {
			++draws;
			++texture->writes;
		}
		if (globals::game::isVR && !RetainCopyDestination(texture, descriptor->shadowmapIndex)) {
			++copies;
			++texture->writes;
		}
		++descriptor->matrix;
	}
#include "sun_reuse_render.h"
}
void Require(bool condition, const char* message)
{
	if (!condition)
		throw std::runtime_error(message);
}
using json = nlohmann::json;
namespace LightLimitFixDetail::ShadowCulling
{
	bool casterAvailable = true, reuseAvailable = true;
	json Status(const Settings& settings)
	{
		return { { "available", casterAvailable }, { "settings", settings }, { "error", "" },
			{ "sunShadowReuse", { { "available", reuseAvailable } } } };
	}
}
json Control(const json& args)
{
	const std::string action = "shadow_culling";
#include "sun_reuse_action.h"
	throw std::runtime_error("Unreachable action");
}
json Schema()
{
	json spec{ { "description", "" } };
#include "sun_reuse_schema.h"
	return spec;
}
int main()
try {
	using namespace S;
	CameraView shadow;
	shadow.rotation = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
	shadow.frustum = { -12000, 12000, 12000, -12000, 0, 12000 };
	shadow.orthographic = true;
	std::array<Camera, 2> cameras{ Camera{ shadow }, Camera{ shadow } };
	Descriptor descriptor{ { &cameras[0], &cameras[1] } };
	const auto reset = [&] {
		for (auto& camera : cameras) camera.view = shadow;
		descriptor.cameras[1] = globals::game::isVR ? &cameras[1] : nullptr;
		history = {};
		textures = {};
		mapsReused = 0;
		targets = { &textures[0], &textures[1] };
		draws = copies = 0;
		nativeSucceeds = true;
		next = {};
		next.camera = shadow;
		next.camera.orthographic = false;
		next.camera.frustum = { -1, 1, 1, -1, 5, 10000 };
		next.secondEye = next.camera;
		next.stereo = globals::game::isVR;
		next.light = reinterpret_cast<std::uintptr_t>(&light);
		next.cell = 1;
		next.scene = 2;
		next.viewCamera = 3;
		next.accumulators = { 4, 5 };
		next.slice = 2;
		next.splitStart = 2000;
		next.splitEnd = 10000;
		next.sun = { 1, 0, 0 };
	};
	const auto frame = [&](int interval, bool gather = true, bool volume = true) {
		const auto number = ++globals::state->frameCountAtomic;
		ticks += 16;
		if (gather) {
			history.gatheredLight = next.light;
			history.gatheredFrame = number;
			++history.gatherSerial;
		}
		std::uint32_t count = 0;
		if (volume)
			RenderFar(&light, descriptor, 3, &count, 0x100, interval);
		RenderFar(&light, descriptor, 3, &count, 0, interval);
		Require(count == (nativeSucceeds ? (volume ? 2u : 1u) : 0u), "Native render accounting changed");
		Require(descriptor.clearRenderTarget && !Draining(), "Drain state escaped a native render");
	};
	for (bool vr : { false, true }) {
		globals::game::isVR = vr;
		for (int interval = 1; interval <= 8; ++interval) {
			reset();
			for (unsigned i = 0; i < 24; ++i) frame(interval);
			const auto expected = 2 * ((24u + interval - 1) / interval);
			Require(draws == expected, "Main and volumetric maps did not follow their shared strict cadence");
			Require(copies == (vr ? expected : 0), "A VR copy overwrote a retained map");
			Require(mapsReused == 48 - expected, "Developer counter must count retained map calls");
		}
	}
	globals::game::isVR = true;
	reset();
	frame(4);
	frame(4);
	Require(draws == 2, "Second frame should reuse both maps");
	const auto matrix = descriptor.matrix;
	const auto writes = textures[0].writes;
	frame(4);
	Require(descriptor.matrix == matrix && textures[0].writes == writes, "Reuse modified retained depth or its matrix");
	frame(4, false);
	Require(!history.valid && draws == 4, "Missing current-frame gather must draw without caching");
	frame(4);
	frame(4);
	const auto beforeConfiguration = draws;
	frame(8);
	Require(draws == beforeConfiguration + 2, "Interval change must refresh");
	targets[0] = &textures[2];
	const auto beforeTexture = draws;
	frame(8);
	Require(draws == beforeTexture + 2, "Resource replacement must refresh");
	++cameras[1].generation;
	const auto beforeArray = draws;
	frame(8);
	Require(draws == beforeArray + 2, "Right-eye array replacement must refresh");
	ticks += 300;
	const auto beforeGap = draws;
	frame(8);
	Require(draws == beforeGap + 2, "Long frame gap must refresh");
	std::uint32_t duplicateCount = 0;
	RenderFar(&light, descriptor, 3, &duplicateCount, 0, 8);
	Require(!history.valid && duplicateCount == 1, "Duplicate map render must invalidate and retain native accounting");
	frame(4);
	nativeSucceeds = false;
	frame(4);
	Require(!history.valid, "Rejected native render must invalidate reuse");
	reset();
	frame(4, true, false);
	frame(4, true, false);
	Require(draws == 1 && !history.volumetricValid, "Main-only reuse requires no volumetric map");
	frame(4);
	Require(draws == 3 && history.volumetricValid, "Enabling volumetric maps must refresh both maps");
	reset();
	frame(4);
	cameras[0].view.position[1] += 10;
	const auto liveCamera = cameras[0].view;
	cameras[1].writable = false;
	frame(4);
	Require(draws == 4 && mapsReused == 0 && cameras[0].view == liveCamera, "Late camera retirement must roll back earlier writes and retain native rendering");
	cameras[1].writable = true;
	for (unsigned change = 0; change < 5; ++change) {
		reset();
		frame(4);
		const auto number = ++globals::state->frameCountAtomic;
		ticks += 16;
		history.gatheredLight = next.light;
		history.gatheredFrame = number;
		++history.gatherSerial;
		std::uint32_t count = 0;
		RenderFar(&light, descriptor, 3, &count, 0x100, 4);
		Require(draws == 2, "Volumetric pass should retain the previous map");
		if (change == 0)
			++next.cell;
		if (change == 1)
			next.secondEye.position[1] += 1;
		if (change == 2)
			next.camera.frustum[1] += 0.01f;
		if (change == 3)
			next.splitStart -= 1;
		if (change == 4)
			++next.target;
		RenderFar(&light, descriptor, 3, &count, 0, 4);
		Require(draws == 3 && count == 2 && !history.valid, "Changed receivers between passes must draw and invalidate the shared plan");
	}
	namespace C = LightLimitFixDetail::ShadowCulling;
	const auto spec = Schema();
	const auto schema = spec.at("inputSchema").at("properties").at("shadowCulling").at("properties").at("sunRedrawInterval");
	Require(schema.at("minimum") == 1 && schema.at("maximum") == 8 && schema.at("default") == 4 && schema.at("type") == "integer", "Advertised DevBench interval differs from settings");
	C::casterAvailable = false;
	Require(Control({ { "shadowCulling", { { "sunRedrawInterval", 8 } } } }).at("settings").at("sunRedrawInterval") == 8, "Independent reuse action blocked by unavailable caster hooks");
	Require(Control({ { "shadowCulling", { { "sunRedrawInterval", 4 }, { "sun", false } } } }).at("errorCode") == "feature_unavailable", "Mixed unavailable settings must reject atomically");
	Require(globals::features::lightLimitFix.settings.ShadowCulling.sunRedrawInterval == 8, "Rejected mixed action mutated the interval");
	C::casterAvailable = true;
	C::reuseAvailable = false;
	Require(!Control({ { "shadowCulling", { { "sun", false } } } }).at("settings").at("sun").get<bool>(), "Unavailable reuse blocked independent caster controls");
	Require(Control({ { "shadowCulling", { { "sunRedrawInterval", 1 } } } }).at("errorCode") == "feature_unavailable", "Unavailable reuse mutation was accepted");
	C::reuseAvailable = true;
	Require(Control({ { "shadowCulling", { { "sunRedrawInterval", 1.5 } } } }).at("errorCode") == "invalid_settings", "Non-integral API interval must reject");
	Require(Control(json::object()).at("settings").at("sunRedrawInterval") == 8, "Status inspection mutated settings");
	std::cout << "Production sun-map controller: flat/VR cadence, native accounting, depth/matrix retention and invalidation passed\n";
	std::cout << "Production DevBench action and schema: independent availability and atomic validation passed\n";
} catch (const std::exception& error) {
	std::cerr << error.what() << '\n';
	return 1;
}
