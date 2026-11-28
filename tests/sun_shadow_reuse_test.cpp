#include "Features/LightLimitFix/ShadowCullingPolicy.h"
#include "Features/LightLimitFix/SunShadowReuse.h"
#include "Features/LightLimitFix/SunShadowReusePolicy.h"
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>

namespace S = LightLimitFixDetail::SunShadowReuse;
namespace C = LightLimitFixDetail::ShadowCulling;
void Require(bool value, const char* message)
{
	if (!value)
		throw std::runtime_error(message);
}
S::View View()
{
	S::View v;
	v.camera.rotation = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
	v.camera.frustum = { -1, 1, 1, -1, 5, 10000 };
	v.sun = { 0, 0, -1 };
	v.light = 1;
	v.cell = 2;
	v.scene = 3;
	v.viewCamera = 8;
	v.cameras = { 4, 5 };
	v.accumulators = { 6, 7 };
	v.frame = 100;
	v.count = 3;
	v.slice = 2;
	v.splitStart = 2000;
	v.splitEnd = 10000;
	return v;
}
int main()
{
	try {
		int firstTexture = 0, otherTexture = 0;
		bool clear = true;
		Require(!S::Draining() && !S::RetainCopyDestination(&firstTexture, 2), "Idle copy must pass through");
		try {
			const S::DrainScope drain(clear, &firstTexture, 2);
			Require(!clear && S::Draining(), "Drain must suppress clear and caster draws");
			Require(S::RetainCopyDestination(&firstTexture, 2), "VR eye copy would overwrite retained map");
			Require(!S::RetainCopyDestination(&firstTexture, 1) && !S::RetainCopyDestination(&otherTexture, 2), "Unrelated copies must pass through");
			bool workerDraining = true;
			std::jthread worker([&] { workerDraining = S::Draining(); });
			worker.join();
			Require(!workerDraining, "Drain leaked into another thread");
			{
				const S::DrainScope nested(clear, &otherTexture, 1);
				Require(S::RetainCopyDestination(&otherTexture, 1) && !S::RetainCopyDestination(&firstTexture, 2), "Nested target not scoped");
			}
			Require(S::RetainCopyDestination(&firstTexture, 2) && !clear, "Nested scope lost enclosing drain");
			throw std::runtime_error("Exercise unwinding");
		} catch (const std::runtime_error& error) {
			Require(std::string_view(error.what()) == "Exercise unwinding", error.what());
		}
		Require(clear && !S::Draining() && !S::RetainCopyDestination(&firstTexture, 2), "Drain failed to restore after exception");
		clear = false;
		{
			const S::DrainScope drain(clear, nullptr, 2);
			Require(!S::RetainCopyDestination(nullptr, 2), "Null destination must pass through");
		}
		Require(!clear, "An initially disabled clear flag must stay disabled");
		const auto drawn = View();
		S::CameraView shadow = drawn.camera;
		shadow.orthographic = true;
		shadow.frustum = { -12000, 12000, 12000, -12000, 0, 12000 };
		for (int interval = 1; interval <= 8; ++interval) {
			for (unsigned age = 0; age <= 10; ++age) {
				auto current = drawn;
				current.frame += age;
				Require(S::CanReuse(drawn, current, shadow, interval) == (age > 0 && age < static_cast<unsigned>(interval)), "Strict cadence failed");
			}
		}
		auto next = drawn;
		++next.frame;
		Require(!S::CanReuse(drawn, next, shadow, 0) && !S::CanReuse(drawn, next, shadow, 9), "Invalid intervals must draw");
		for (auto member : { &S::View::light, &S::View::cell, &S::View::scene, &S::View::viewCamera }) {
			auto changed = next;
			++(changed.*member);
			Require(!S::CanReuse(drawn, changed, shadow, 4), "Owner change retained a map");
		}
		for (auto member : { &S::View::cameras, &S::View::accumulators }) {
			for (unsigned eye = 0; eye < 2; ++eye) {
				auto changed = next;
				++(changed.*member)[eye];
				Require(!S::CanReuse(drawn, changed, shadow, 4), "Stereo owner change retained a map");
			}
		}
		auto changed = next;
		changed.camera.position[0] = 65;
		Require(!S::CanReuse(drawn, changed, shadow, 4), "Large movement retained a map");
		changed.camera.position[0] = 63;
		Require(S::CanReuse(drawn, changed, shadow, 4), "Covered small movement should reuse");
		changed = next;
		changed.camera.rotation = { 0, -1, 0, 1, 0, 0, 0, 0, 1 };
		Require(!S::CanReuse(drawn, changed, shadow, 4), "Turn retained a map");
		changed = next;
		changed.camera.rotation = {};
		Require(!S::CanReuse(drawn, changed, shadow, 4), "Degenerate camera must redraw");
		changed = next;
		changed.sun = { .1f, 0, -1 };
		Require(!S::CanReuse(drawn, changed, shadow, 4), "Sun turn retained a map");
		changed = next;
		changed.camera.frustum[0] = -2;
		Require(!S::CanReuse(drawn, changed, shadow, 4), "Zoom retained a map");
		changed = next;
		changed.splitEnd += 1;
		Require(!S::CanReuse(drawn, changed, shadow, 4), "Expanded split retained a map");
		changed = next;
		changed.splitStart -= 1;
		Require(!S::CanReuse(drawn, changed, shadow, 4), "Nearward split expansion retained a map gathered for fewer receivers");
		changed.splitStart += 2;
		Require(S::CanReuse(drawn, changed, shadow, 4), "Contracted covered split should remain reusable");
		changed = next;
		changed.slice = 0;
		Require(!S::CanReuse(drawn, changed, shadow, 4), "Nearest cascade retained a map");
		changed = next;
		changed.count = 4;
		changed.slice = 3;
		Require(!S::CanReuse(drawn, changed, shadow, 4), "Unsupported count retained a map");
		for (unsigned count : { 2u, 3u }) {
			auto oldLayout = drawn, newLayout = next;
			oldLayout.count = newLayout.count = count;
			oldLayout.slice = newLayout.slice = count - 1;
			Require(S::CanReuse(oldLayout, newLayout, shadow, 4), "Alternate cascade count cannot retain its farthest map");
		}
		changed = next;
		++changed.target;
		Require(!S::CanReuse(drawn, changed, shadow, 4), "Changed depth target retained a map");
		changed = next;
		changed.frame = 1;
		Require(!S::CanReuse(drawn, changed, shadow, 4), "Rewound frame retained a map");
		auto tight = shadow;
		tight.frustum = { -10000, 10000, 10000, -10000, 0, 10000 };
		Require(S::Covers(next, tight), "Fitted map should cover the unmoved slice");
		changed = next;
		changed.camera.position[1] = 1;
		Require(!S::CanReuse(drawn, changed, tight, 4), "Uncovered edge must redraw even below movement threshold");
		auto stereoDrawn = drawn, stereoNext = next;
		stereoDrawn.stereo = stereoNext.stereo = true;
		stereoDrawn.secondEye = stereoNext.secondEye = drawn.camera;
		Require(S::CanReuse(stereoDrawn, stereoNext, shadow, 4), "Covered stereo view should reuse");
		stereoNext.secondEye.position[1] = 1;
		Require(!S::CanReuse(stereoDrawn, stereoNext, tight, 4), "Uncovered right eye must redraw");
		stereoNext.secondEye = drawn.camera;
		stereoNext.secondEye.frustum[1] += 0.01f;
		Require(!S::CanReuse(stereoDrawn, stereoNext, shadow, 4), "Right-eye projection change must redraw");
		for (float invalid : { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity() }) {
			changed = next;
			changed.camera.position[0] = invalid;
			Require(!S::CanReuse(drawn, changed, shadow, 4), "Invalid view retained a map");
			changed = next;
			changed.sun[0] = invalid;
			Require(!S::CanReuse(drawn, changed, shadow, 4), "Invalid sun retained a map");
			changed = next;
			changed.camera.rotation[1] = invalid;
			Require(!S::CanReuse(drawn, changed, shadow, 4), "Invalid rotation retained a map");
		}
		Require(C::Settings{}.sunRedrawInterval == 4, "Default must be four frames");
		Require(C::Parse(nlohmann::json::object()).sunRedrawInterval == 4, "Old settings must receive default");
		for (int interval = 1; interval <= 8; ++interval) {
			const auto settings = C::Parse({ { "sunRedrawInterval", interval } });
			Require(nlohmann::json(settings).get<C::Settings>().sunRedrawInterval == interval, "Saved interval did not round-trip");
		}
		for (const nlohmann::json invalid : { nlohmann::json(0), nlohmann::json(9), nlohmann::json(1.5), nlohmann::json(true), nlohmann::json("4"), nlohmann::json(UINT64_MAX) }) {
			bool rejected = false;
			try {
				(void)C::Parse({ { "sunRedrawInterval", invalid } });
			} catch (const std::invalid_argument&) {
				rejected = true;
			}
			Require(rejected, "Invalid saved/API interval accepted");
		}
		std::cout << "Sun shadow reuse cadence, coverage, ownership, drain isolation/restoration, VR copy guard and settings passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
