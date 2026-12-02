#include "Features/VR/MenuPresentationState.h"
#include "Features/VR/SubmitViewport.h"
#include "Features/VR/WandInteractionPolicy.h"
#include <array>
#include <d3d11.h>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace
{
#include "vr_menu_copy_cache_under_test.h"

	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}
	void CheckPresentation()
	{
		VRMenuPresentation::State state;
		Require(!state.IsRecent(0, 0, true), "empty state admitted a pointer");
		state.Record(0, 0, 10, true);
		Require(!state.IsRecent(0, 10, true), "one eye admitted a pointer");
		state.Record(0, 1, 11, true);
		Require(!state.IsRecent(0, 11, true), "mixed frames admitted a pointer");
		state.Record(0, 1, 10, true);
		Require(state.IsRecent(0, 10, true) && state.IsRecent(0, 11, true), "accepted stereo pair lost its pointer");
		Require(!state.IsRecent(0, 12, true) && !state.IsRecent(0, 9, true) && !state.IsRecent(0, 10, false) && !state.IsRecent(1, 10, true), "stale or unrelated presentation admitted a pointer");
		state.BeginEye(0);
		Require(!state.IsRecent(0, 11, true), "failed submit reused an old menu");
		for (unsigned eye = 0; eye < 2; ++eye) {
			state.Record(1, eye, 12, false);
			state.BeginEye(eye);
		}
		Require(state.IsRecent(1, 12, false), "scene submission invalidated native overlay presentation");
		state.Invalidate();
		Require(!state.IsRecent(1, 12, false), "session reset retained native presentation");
		for (bool provider : { false, true })
			for (bool reset : { false, true }) {
				Require(WandInteractionPolicy::CanReconstructSurface(false, false, provider, reset), "native OCU session change blocked fresh placement");
				Require(!WandInteractionPolicy::CanReconstructSurface(false, true, provider, reset), "SteamVR bypassed native coordinates");
				Require(WandInteractionPolicy::CanReconstructSurface(true, false, provider, reset) == !(provider && reset), "in-scene session barrier changed");
			}
	}
	void CheckCache()
	{
		struct Copy
		{
			D3D11_TEXTURE2D_DESC sourceDesc{}, pendingSourceDesc{};
			bool texture{}, uav{}, pendingCreate{};
		};
		std::array<Copy, 2> copies{};
		std::size_t recent = 0;
		D3D11_TEXTURE2D_DESC reduced{};
		reduced.Width = reduced.Height = 100;
		auto full = reduced;
		full.Width = full.Height = 200;
		unsigned allocations = 0;
		for (unsigned frame = 0; frame < 200; ++frame) {
			auto& copy = SelectSubmitCopy(copies, frame % 2 ? full : reduced, recent);
			if (copy.pendingCreate) {
				++allocations;
				copy.texture = copy.uav = true;
				copy.pendingCreate = false;
			}
		}
		Require(allocations == 2, "alternating submit sizes thrashed resources");
		auto sharedFull = full;
		sharedFull.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
		sharedFull.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
		Require(SelectSubmitCopy(copies, sharedFull, recent).texture, "source binding flags evicted a compatible private copy");
		Require(SelectSubmitCopy(copies, reduced, recent).texture, "equivalent source descriptions displaced reduced output");
		SelectSubmitCopy(copies, full, recent);
		auto third = full;
		third.Width = 300;
		auto& failed = SelectSubmitCopy(copies, third, recent);
		failed.pendingCreate = false;
		Require(SelectSubmitCopy(copies, full, recent).texture, "failed replacement discarded the retained working size");
		Require(SelectSubmitCopy(copies, third, recent).pendingCreate, "failed creation could never retry");
	}
	void CheckBounds()
	{
		VRSubmitViewport::Viewport viewport;
		for (bool x : { false, true })
			for (bool y : { false, true }) {
				Require(VRSubmitViewport::Resolve(2000, 1000, x ? .5f : 0, y ? 1.f : 0, x ? 0 : .5f, y ? 0 : 1.f, viewport), "oriented bounds rejected");
				Require(viewport.x == 0 && viewport.y == 0 && viewport.width == 1000 && viewport.height == 1000 && viewport.flipX == x && viewport.flipY == y, "bounds lost coverage or orientation");
			}
		for (float bad : { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity() })
			Require(!VRSubmitViewport::Resolve(2000, 1000, bad, 0, 1, 1, viewport) && viewport.width == 0, "invalid bounds retained a viewport");
		Require(!VRSubmitViewport::Resolve(2000, 1000, 0, 0, 0, 1, viewport), "empty bounds accepted");
		Require(!VRSubmitViewport::Resolve(16385, 1000, 0, 0, 1, 1, viewport), "oversized texture accepted");
	}
}
int main()
try {
	CheckPresentation();
	CheckCache();
	CheckBounds();
	std::cout << "Stereo presentation, OCU recovery, bounded copy reuse and oriented bounds passed\n";
} catch (const std::exception& error) {
	std::cerr << error.what() << '\n';
	return 1;
}
