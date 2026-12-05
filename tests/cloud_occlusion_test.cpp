#include <array>
#include <cstdint>
#include <limits>
#include <stdexcept>

struct Texture
{
	std::array<int, 6> faces{};
};
struct ID3D11ShaderResourceView
{
	Texture* texture;
};
struct View
{
	Texture* texture;
	int face;
	View* get() const { return const_cast<View*>(this); }
};
template <class T>
struct Pointer
{
	T* value;
	T* get() const { return value; }
};
struct Texture2D
{
	Pointer<Texture> resource;
	Pointer<ID3D11ShaderResourceView> srv;
};
struct Context
{
	int copies = 0;
	int clears = 0;
	int bindings = 0;
	ID3D11ShaderResourceView* bound = nullptr;
	void ClearRenderTargetView(View* view, const float*)
	{
		view->texture->faces[view->face] = 0;
		++clears;
	}
	void CopyResource(Texture* destination, Texture* source)
	{
		*destination = *source;
		++copies;
	}
	void PSSetShaderResources(int, int, ID3D11ShaderResourceView** view)
	{
		bound = *view;
		++bindings;
	}
	void CSSetShaderResources(int, int, ID3D11ShaderResourceView** view)
	{
		if (bound != *view)
			throw std::runtime_error("cloud PS/CS bindings differ");
		++bindings;
	}
};
struct State
{
	uint32_t frameCount = 0;
};
struct Clouds
{
	int numLayers = 1;
};
struct Sky
{
	Clouds* clouds;
};
namespace globals
{
	inline State* state;
	namespace d3d
	{
		inline Context* context;
	}
	namespace game
	{
		inline Sky* sky;
	}
}
inline bool sceneReady = true;
bool IsCloudShadowSceneReady() { return sceneReady && globals::game::sky; }
#define CS_GPU_PASS(name) ((void)0)
#include "cloud_frame_checker.h"
bool Util::FrameChecker::IsNewFrame() { return IsNewFrame(globals::state->frameCount); }

struct CloudShadows
{
	struct Settings
	{
		bool Enabled = true;
	} settings;
	bool overrideSky = false;
	Texture2D* texCubemapCloudOcc;
	Texture2D* texCubemapCloudOccCopy;
	std::array<View, 6> cubemapCloudOccRTVs;
#include "cloud_occlusion_members.h"
	void ResetRuntimeStateAfterGameLoad();
	void Reset();
	void CheckResourcesSide(int side);
	void ReflectionsPrepass();
	void EarlyPrepass();
};
#include "cloud_occlusion_methods.h"

namespace
{
	void Require(bool condition)
	{
		if (!condition)
			throw std::runtime_error("cloud capture contract failed");
	}

	struct Fixture
	{
		Texture source, copy;
		ID3D11ShaderResourceView sourceView{ &source }, copyView{ &copy };
		Texture2D sourceTexture{ { &source }, { &sourceView } }, copyTexture{ { &copy }, { &copyView } };
		Context context;
		State state;
		Clouds clouds;
		Sky sky{ &clouds };
		CloudShadows feature;
		Fixture()
		{
			globals::state = &state;
			globals::game::sky = &sky;
			globals::d3d::context = &context;
			sceneReady = true;
			feature.texCubemapCloudOcc = &sourceTexture;
			feature.texCubemapCloudOccCopy = &copyTexture;
			feature.resourcesReady = true;
			for (int i = 0; i < 6; ++i)
				feature.cubemapCloudOccRTVs[i] = { &source, i };
			feature.Reset();
		}
		void Capture(int side, int value)
		{
			Require(feature.PrepareOcclusion());
			feature.CheckResourcesSide(side);
			source.faces[side] = value;
			feature.occlusionChanged = true;
		}
	};

	void CheckCopiesAndBindings()
	{
		Fixture f;
		f.source.faces.fill(99);
		f.feature.ReflectionsPrepass();
		Require(f.context.clears == 6 && f.context.copies == 1 && f.copy.faces[5] == 0);
		f.Capture(2, 7);
		f.context.bound = nullptr;
		f.feature.ReflectionsPrepass();
		Require(f.context.copies == 1 && f.context.bound == &f.copyView && f.feature.occlusionChanged);
		++f.state.frameCount;
		f.feature.ReflectionsPrepass();
		Require(f.context.copies == 2 && f.copy.faces[2] == 7 && !f.feature.occlusionChanged);
		f.state.frameCount += 600;
		f.feature.ReflectionsPrepass();
		Require(f.context.copies == 2 && f.context.bound == &f.copyView);
		f.feature.EarlyPrepass();
		Require(f.context.bound == &f.sourceView && f.context.copies == 2);
	}

	void CheckInvalidationAndReadiness()
	{
		Fixture f;
		f.feature.resourcesReady = false;
		f.feature.ReflectionsPrepass();
		Require(f.context.copies == 0 && !f.context.bound);
		f.feature.resourcesReady = true;
		f.state.frameCount = std::numeric_limits<uint32_t>::max();
		f.feature.ReflectionsPrepass();
		Require(f.context.copies == 1);
		f.Capture(1, 8);
		++f.state.frameCount;
		f.feature.ReflectionsPrepass();
		Require(f.context.copies == 2 && f.copy.faces[1] == 8);
		f.clouds.numLayers = 0;
		f.feature.ReflectionsPrepass();
		Require(f.context.copies == 3 && f.copy.faces[1] == 0);
		f.feature.ReflectionsPrepass();
		Require(f.context.copies == 3);
		f.clouds.numLayers = 1;
		f.Capture(4, 9);
		f.feature.settings.Enabled = false;
		f.feature.Reset();
		f.feature.EarlyPrepass();
		Require(!f.context.bound);
		f.feature.settings.Enabled = true;
		f.feature.Reset();
		f.feature.ReflectionsPrepass();
		Require(f.copy.faces[4] == 0);
		f.Capture(4, 12);
		f.feature.ResetRuntimeStateAfterGameLoad();
		Require(!f.context.bound);
		f.feature.ReflectionsPrepass();
		Require(f.copy.faces[4] == 0);
		globals::d3d::context = nullptr;
		f.feature.ReflectionsPrepass();
		globals::d3d::context = &f.context;
		sceneReady = false;
		f.feature.ReflectionsPrepass();
		Require(!f.context.bound && !f.feature.copyInitialized);
	}

	void CheckFaceClears()
	{
		Fixture f;
		f.feature.EarlyPrepass();
		int cleared = f.context.clears;
		f.Capture(0, 3);
		f.feature.CheckResourcesSide(0);
		Require(f.source.faces[0] == 3 && f.context.clears == cleared + 1);
		f.feature.CheckResourcesSide(-1);
		f.feature.CheckResourcesSide(6);
		Require(f.context.clears == cleared + 1);
		++f.state.frameCount;
		f.feature.CheckResourcesSide(0);
		Require(f.source.faces[0] == 0 && f.context.clears == cleared + 2);
	}
}

int main()
{
	CheckCopiesAndBindings();
	CheckInvalidationAndReadiness();
	CheckFaceClears();
}
