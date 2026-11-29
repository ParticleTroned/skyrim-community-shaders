#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <utility>

void Require(bool condition)
{
	if (!condition)
		throw std::runtime_error("VR menu background clear regression");
}

namespace RE
{
	struct BSShaderAccumulator
	{
		enum class RENDER_MODE
		{
			kNormal,
			kVRWorldSpaceUIPass
		};
		struct
		{
			RENDER_MODE renderMode = RENDER_MODE::kVRWorldSpaceUIPass;
		} data;
		auto& GetRuntimeData() { return data; }
	};
	namespace BSGraphics
	{
		using BSShaderAccumulator = RE::BSShaderAccumulator;
		enum SetRenderTargetMode
		{
			SRTM_CLEAR,
			SRTM_NO_CLEAR
		};
	}
	namespace RENDER_TARGETS
	{
		enum
		{
			kOTHER,
			kMENUBG
		};
	}
	inline constexpr int VTABLE_BSShaderAccumulator[]{ 1 };
}

struct View
{};
struct Renderer
{
	struct Target
	{
		View* RTV = nullptr;
	};
	struct
	{
		std::array<Target, 2> renderTargets{};
	} data;
	struct
	{
		float clearColor[4]{ .25f, .5f, .75f, 1.0f };
	} rendererData;
	auto& GetRuntimeData() { return data; }
	auto& GetRendererData() { return rendererData; }
};
struct ShadowState
{
	struct
	{
		int renderTargets[2]{ RE::RENDER_TARGETS::kMENUBG, RE::RENDER_TARGETS::kOTHER };
		RE::BSGraphics::SetRenderTargetMode setRenderTargetMode[2]{ RE::BSGraphics::SRTM_CLEAR, RE::BSGraphics::SRTM_CLEAR };
	} data;
	auto& GetVRRuntimeData() { return data; }
};
struct Context
{
	unsigned clears = 0;
	View* clearedView = nullptr;
	std::array<float, 4> color{};
	void ClearRenderTargetView(View* view, const float* value)
	{
		++clears;
		clearedView = view;
		std::copy_n(value, color.size(), color.begin());
	}
};
namespace globals
{
	namespace game
	{
		inline bool isVR = false;
		inline Renderer* renderer = nullptr;
		inline ShadowState* shadowState = nullptr;
	}
	namespace d3d
	{
		inline Context* context = nullptr;
	}
}
namespace REX::W32
{
	View* AsReal(View* view) { return view; }
}
namespace REL
{
	template <class T>
	struct Relocation
	{
		T* target = nullptr;
		Relocation& operator=(T* value)
		{
			target = value;
			return *this;
		}
		template <class... Args>
		void operator()(Args&&... args)
		{
			target(std::forward<Args>(args)...);
		}
	};
}
using Dispatch = void (*)(RE::BSShaderAccumulator*, uint32_t);
Dispatch currentDispatch = nullptr;
unsigned installations = 0;
namespace stl
{
	template <std::size_t Slot, class Hook>
	void write_vfunc(int table)
	{
		Require(Slot == 0x2A && table == RE::VTABLE_BSShaderAccumulator[0]);
		++installations;
		Hook::func = currentDispatch;
		currentDispatch = Hook::thunk;
	}
}
#define CS_GPU_PASS(name) ((void)0)
namespace Hooks
{
#include "vr_menu_background_clear_under_test.h"
	void Install()
	{
#include "vr_menu_background_clear_install.h"
	}
}

unsigned forwarded = 0;
RE::BSShaderAccumulator* expectedAccumulator = nullptr;
constexpr uint32_t kRenderFlags = 0x1234;
void Original(RE::BSShaderAccumulator* accumulator, uint32_t flags)
{
	Require(accumulator == expectedAccumulator && flags == kRenderFlags);
	++forwarded;
	// The engine may restore its clear colour without drawing an empty UI batch.
	if (globals::game::renderer)
		std::fill_n(globals::game::renderer->rendererData.clearColor, 4, 0.0f);
}

int main()
{
	try {
		currentDispatch = Original;
		Hooks::Install();
		Require(installations == 0 && currentDispatch == Original);
		globals::game::isVR = true;
		Hooks::Install();
		Require(installations == 1 && currentDispatch != Original);
		for (int scenario = 0; scenario < 9; ++scenario) {
			Renderer renderer;
			ShadowState shadow;
			Context context;
			View view;
			RE::BSShaderAccumulator accumulator;
			renderer.data.renderTargets[RE::RENDER_TARGETS::kMENUBG].RTV = &view;
			globals::game::renderer = &renderer;
			globals::game::shadowState = &shadow;
			globals::d3d::context = &context;
			expectedAccumulator = &accumulator;
			forwarded = 0;
			switch (scenario) {
			case 1:
				accumulator.data.renderMode = RE::BSShaderAccumulator::RENDER_MODE::kNormal;
				break;
			case 2:
				shadow.data.renderTargets[0] = RE::RENDER_TARGETS::kOTHER;
				break;
			case 3:
				shadow.data.setRenderTargetMode[0] = RE::BSGraphics::SRTM_NO_CLEAR;
				break;
			case 4:
				renderer.data.renderTargets[RE::RENDER_TARGETS::kMENUBG].RTV = nullptr;
				break;
			case 5:
				globals::game::renderer = nullptr;
				break;
			case 6:
				globals::game::shadowState = nullptr;
				break;
			case 7:
				globals::d3d::context = nullptr;
				break;
			case 8:
				expectedAccumulator = nullptr;
				break;
			}
			const auto pending = shadow.data.setRenderTargetMode[0];
			currentDispatch(expectedAccumulator, kRenderFlags);
			Require(forwarded == 1);
			Require(shadow.data.setRenderTargetMode[1] == RE::BSGraphics::SRTM_CLEAR);
			if (scenario == 0) {
				Require(context.clears == 1 && context.clearedView == &view);
				Require(context.color == std::array<float, 4>{ .25f, .5f, .75f, 1.0f });
				Require(shadow.data.setRenderTargetMode[0] == RE::BSGraphics::SRTM_NO_CLEAR);
				currentDispatch(expectedAccumulator, kRenderFlags);
				Require(context.clears == 1 && forwarded == 2);
			} else {
				Require(context.clears == 0 && shadow.data.setRenderTargetMode[0] == pending);
				if (scenario == 4) {
					renderer.data.renderTargets[RE::RENDER_TARGETS::kMENUBG].RTV = &view;
					currentDispatch(expectedAccumulator, kRenderFlags);
					Require(context.clears == 1 && forwarded == 2);
					Require(shadow.data.setRenderTargetMode[0] == RE::BSGraphics::SRTM_NO_CLEAR);
				}
			}
		}
		std::cout << "VR menu background clear checks passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
