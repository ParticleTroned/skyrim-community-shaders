#include "Features/Upscaling/NeuralRendering/MemoryRetirementPolicy.h"
#include "Features/Upscaling/VRSubmitTemporalSnapshot.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace eastl
{
	using std::make_unique;
	using std::unique_ptr;
}

using DXGI_FORMAT = uint32_t;
constexpr DXGI_FORMAT DXGI_FORMAT_UNKNOWN = 0;
constexpr DXGI_FORMAT DXGI_FORMAT_R11G11B10_FLOAT = 10;
constexpr DXGI_FORMAT DXGI_FORMAT_R32_FLOAT = 11;
constexpr uint32_t D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION = 16384;
constexpr DXGI_FORMAT DXGI_FORMAT_R16G16_FLOAT = 1;
constexpr DXGI_FORMAT DXGI_FORMAT_R16_FLOAT = 2;
constexpr uint32_t D3D11_RTV_DIMENSION_TEXTURE2D = 1;
constexpr uint32_t D3D11_SRV_DIMENSION_TEXTURE2D = 1;
constexpr uint32_t D3D11_UAV_DIMENSION_TEXTURE2D = 1;
constexpr uint32_t D3D11_SRV_DIMENSION_BUFFER = 2;
constexpr uint32_t D3D11_USAGE_DYNAMIC = 1;
constexpr uint32_t D3D11_CPU_ACCESS_WRITE = 1;
constexpr uint32_t D3D11_BIND_SHADER_RESOURCE = 1;
constexpr uint32_t D3D11_RESOURCE_MISC_BUFFER_STRUCTURED = 1;

struct D3D11_TEXTURE2D_DESC
{
	uint32_t Width = 0;
	uint32_t Height = 0;
	DXGI_FORMAT Format = 0;
};

struct D3D11_RENDER_TARGET_VIEW_DESC
{
	DXGI_FORMAT Format = 0;
	uint32_t ViewDimension = 0;
	struct
	{
		uint32_t MipSlice = 0;
	} Texture2D;
};

using D3D11_UNORDERED_ACCESS_VIEW_DESC = D3D11_RENDER_TARGET_VIEW_DESC;

struct D3D11_SHADER_RESOURCE_VIEW_DESC
{
	DXGI_FORMAT Format = 0;
	uint32_t ViewDimension = 0;
	struct
	{
		uint32_t MostDetailedMip = 0;
		uint32_t MipLevels = 0;
	} Texture2D;
	struct
	{
		uint32_t FirstElement = 0;
		uint32_t NumElements = 0;
	} Buffer;
};

struct D3D11_BUFFER_DESC
{
	uint32_t Usage = 0;
	uint32_t CPUAccessFlags = 0;
	uint32_t BindFlags = 0;
	uint32_t MiscFlags = 0;
	uint32_t StructureByteStride = 0;
	uint32_t ByteWidth = 0;
};

struct ID3D11Resource
{
	D3D11_TEXTURE2D_DESC desc;
	bool readable = true;
};

namespace
{
	uint32_t textureCreations = 0;
	uint32_t textureDestructions = 0;
	uint32_t viewCreations = 0;
	uint32_t bufferCreations = 0;
	uint32_t shaderRequests = 0;
	uint32_t packetInvalidations = 0;
	uint32_t historyDestructions = 0;
	uint32_t neuralResets = 0;
	uint32_t unsafeAbandons = 0;
	uint32_t textureDescriptionQueries = 0;

	void Require(bool condition)
	{
		if (!condition)
			std::abort();
	}

	auto Counters()
	{
		return std::array{ textureCreations, textureDestructions, viewCreations,
			bufferCreations, shaderRequests, packetInvalidations, historyDestructions,
			neuralResets, unsafeAbandons };
	}
}

namespace globals::d3d
{
	int deviceValue = 1;
	int* device = &deviceValue;
}

namespace Util
{
	struct GpuMemoryBudget
	{
		static GpuMemoryBudget& Get()
		{
			static GpuMemoryBudget budget;
			return budget;
		}
		void Sample(int*, int, bool) { ++samples; }
		uint32_t samples = 0;
	};
}

namespace FidelityFX
{
	enum class UpscaleResult
	{
		Failed,
		Ready
	};
}

namespace NeuralRendering
{
	bool RunsBeforeDlss(bool before) { return before; }
	std::optional<uint64_t> LogicalTextureBytes(DXGI_FORMAT format, uint32_t width, uint32_t height)
	{
		return format ? std::optional<uint64_t>{ uint64_t(width) * height * 4 } : std::nullopt;
	}
	struct Renderer
	{
		bool resetSafe = true;
		bool allowReservation = true;
		uint32_t reservations = 0;
		bool ReserveOutputAllocation(int*, uint64_t)
		{
			++reservations;
			return allowReservation;
		}
		static Renderer& Instance()
		{
			static Renderer renderer;
			return renderer;
		}
		bool Reset(bool clearTransportRejections, BackendRetirementPolicy policy)
		{
			Require(!clearTransportRejections && policy == BackendRetirementPolicy::RetainHealthyBackend);
			++neuralResets;
			return resetSafe;
		}
	};
}

struct Texture2D
{
	std::string name;
	D3D11_TEXTURE2D_DESC desc;
	std::unique_ptr<ID3D11Resource> resource;
	std::unique_ptr<int> srv;
	std::unique_ptr<int> uav;
	std::unique_ptr<int> rtv;

	~Texture2D() { ++textureDestructions; }
	void CreateSRV(const D3D11_SHADER_RESOURCE_VIEW_DESC&)
	{
		srv = std::make_unique<int>(1);
		++viewCreations;
	}
	void CreateUAV(const D3D11_UNORDERED_ACCESS_VIEW_DESC&)
	{
		uav = std::make_unique<int>(1);
		++viewCreations;
	}
	void CreateRTV(const D3D11_RENDER_TARGET_VIEW_DESC&)
	{
		rtv = std::make_unique<int>(1);
		++viewCreations;
	}
};

struct Buffer
{
	std::unique_ptr<int> srv;
	static inline bool failView = false;
	Buffer(const D3D11_BUFFER_DESC&, std::nullptr_t, const char* name)
	{
		Require(name && *name);
		++bufferCreations;
	}
	void CreateSRV(const D3D11_SHADER_RESOURCE_VIEW_DESC&)
	{
		if (failView)
			throw std::runtime_error("Tile view creation failed");
		srv = std::make_unique<int>(1);
		++viewCreations;
	}
};

struct Rect
{
	uint32_t minX = 0;
	uint32_t minY = 0;
	uint32_t maxX = 0;
	uint32_t maxY = 0;
	bool IsValid() const { return maxX > minX && maxY > minY; }
	uint32_t Width() const { return maxX - minX; }
	uint32_t Height() const { return maxY - minY; }
};

struct RegionPlan
{
	uint32_t outputWidthPerEye = 100;
	uint32_t outputHeight = 80;
	float centerScale = 0.5f;
	float centerFeather = 0.05f;
	float centerHorizontalScale = 1.0f;
	float peripheryTAAOuterScale = 0.8f;
	struct Eye
	{
		Rect peripheryTAAHistoryOutput;
		struct
		{
			float x = 0.0f;
			float y = 0.0f;
		} centerOffset;
	};
	std::array<Eye, 2> eyes{ Eye{ { 10, 10, 90, 70 }, {} }, Eye{ { 12, 8, 88, 72 }, {} } };
	bool IsValid() const { return outputWidthPerEye != 0 && outputHeight != 0; }
};

std::unique_ptr<Texture2D> MakeTexture(uint32_t width, uint32_t height, DXGI_FORMAT format)
{
	++textureCreations;
	auto texture = std::make_unique<Texture2D>();
	texture->desc = { width, height, format };
	texture->resource = std::make_unique<ID3D11Resource>(ID3D11Resource{ texture->desc });
	texture->srv = std::make_unique<int>(1);
	texture->uav = std::make_unique<int>(1);
	texture->rtv = std::make_unique<int>(1);
	return texture;
}

bool TryGetTexture2DDesc(ID3D11Resource* source, D3D11_TEXTURE2D_DESC& desc)
{
	++textureDescriptionQueries;
	if (!source || !source->readable)
		return false;
	desc = source->desc;
	return true;
}

namespace UpscalingTextures
{
	enum class CenterInput
	{
		Color,
		Depth,
		Motion,
		Reactive,
		Transparency
	};

	struct TextureSourceDescription
	{
		ID3D11Resource* source = nullptr;
		D3D11_TEXTURE2D_DESC desc{};
		bool Capture(ID3D11Resource* value)
		{
			if (Matches(value))
				return true;
			if (!TryGetTexture2DDesc(value, desc)) {
				*this = {};
				return false;
			}
			source = value;
			return true;
		}
		bool Matches(ID3D11Resource* value) const { return source && source == value; }
		const D3D11_TEXTURE2D_DESC& Desc() const { return desc; }
	};
}

auto CreateNamedTexture2D(uint32_t width, uint32_t height, DXGI_FORMAT format, bool, bool, bool, const char*)
{
	return MakeTexture(width, height, format);
}

template <class... Args>
void LogWarnOnce(bool&, Args&&...)
{}
template <class... Args>
void LogWarnOnceFmt(bool&, Args&&...)
{}

class Upscaling
{
public:
	bool reuseOnly = true;
	bool neuralBeforeDlss = false;
	bool GetNeuralRenderingArrangement() const { return neuralBeforeDlss; }
	using Eyes = std::array<std::unique_ptr<Texture2D>, 2>;
	Eyes submitNeuralFloatColorIn, submitNeuralFloatColorOut, submitNeuralFloatStagedOut;
	Eyes foveatedCenterNeuralSelected, foveatedCenterNeuralOut;
	Eyes foveatedCenterColorIn, foveatedCenterColorOut, foveatedCenterDepth;
	Eyes foveatedCenterMotionVectors, foveatedCenterReactiveMask, foveatedCenterTransparencyMask;
	Texture2D* GetFoveatedCenterInput(uint32_t eye, UpscalingTextures::CenterInput input)
	{
		switch (input) {
		case UpscalingTextures::CenterInput::Color:
			return foveatedCenterColorIn[eye].get();
		case UpscalingTextures::CenterInput::Depth:
			return foveatedCenterDepth[eye].get();
		case UpscalingTextures::CenterInput::Motion:
			return foveatedCenterMotionVectors[eye].get();
		case UpscalingTextures::CenterInput::Reactive:
			return foveatedCenterReactiveMask[eye].get();
		case UpscalingTextures::CenterInput::Transparency:
			return foveatedCenterTransparencyMask[eye].get();
		}
		return nullptr;
	}
	bool EnsureFoveatedDepthGuideSRV(Texture2D& texture, const char*) { return texture.srv != nullptr; }
	bool PrepareSubmitNeuralFloatResources(uint32_t, ID3D11Resource*, uint32_t, uint32_t, bool, bool,
		const UpscalingTextures::TextureSourceDescription* = nullptr);
	bool EnsureReducedResolutionNeuralSelected(uint32_t, ID3D11Resource*, uint32_t, uint32_t, bool = false,
		const UpscalingTextures::TextureSourceDescription* = nullptr);
	FidelityFX::UpscaleResult PrepareCenterTextures(uint32_t eyeIndex,
		const std::array<ID3D11Resource*, 5>& sources, bool validateStagedResources = false, bool borrowedInputs = false,
		bool neuralRenderingRequested = false, bool useSubmitNeuralFloatBridge = false);
	bool ShouldReuseOrdinarySaveResources() const { return reuseOnly; }
	struct
	{
		RegionPlan plan;
		const RegionPlan& Plan() const { return plan; }
	} foveatedRectCache;
	struct PeripheryTAA
	{
		bool EnsureHistory(uint32_t outputWidthPerEye, uint32_t outputHeight, ID3D11Resource* colorSource,
			const UpscalingTextures::TextureSourceDescription* sourceDescription, const auto& regionPlan,
			auto reuseOnly, auto ensureTexture, auto onDiscard, auto onRecreate, auto onFailure);
		bool EnsureTileBuffer(uint32_t eyeIndex, uint32_t tileCapacity, auto reuseOnly, auto onFailure);
		std::array<Rect, 2> peripheryTAAHistoryRects;
		std::array<float, 8> peripheryTAAHistoryMaskKey{};
		using History = std::array<std::array<std::unique_ptr<Texture2D>, 2>, 2>;
		History peripheryTAAHistoryColor;
		History peripheryTAAVelocityHistory;
		History peripheryTAALockHistory;
		std::array<std::unique_ptr<Buffer>, 2> peripheryTAATileBuffer;
		std::array<uint32_t, 2> peripheryTAATileCapacity{};
		struct TileCache
		{
			bool uploaded = false;
		};
		std::array<TileCache, 2> peripheryTAATileCache;
		struct PeripheryTAATile
		{
			uint32_t x, y;
		};
		void ResetHistory() { peripheryTAAHistory.Reset(); }
		VRSubmitTemporalSnapshot::CommittedHistory peripheryTAAHistory = [] {
			VRSubmitTemporalSnapshot::CommittedHistory history;
			history.Commit({ 50, 1, 3, 100, 80, 100, 80 });
			return history;
		}();
	} peripheryHistory;
	bool foveatedPeripheryCS = true;
	bool peripheryTAACS = true;
	bool foveatedCenterBlendCS = true;
	bool foveatedSpatialCompositeCS = true;
	bool foveatedPeripheryCB = true;
	bool peripheryTAACB = true;
	bool foveatedCenterBlendCB = true;
	bool foveatedSpatialCompositeCB = true;
	int shader = 1;

	int* GetFoveatedPeripheryCS()
	{
		++shaderRequests;
		return &shader;
	}
	int* GetPeripheryTAACS()
	{
		++shaderRequests;
		return &shader;
	}
	int* GetFoveatedCenterBlendCS(DXGI_FORMAT format)
	{
		if (!reuseOnly)
			++shaderRequests;
		return format != DXGI_FORMAT_UNKNOWN && foveatedCenterBlendCS ? &shader : nullptr;
	}
	int* GetFoveatedSpatialCompositeCS()
	{
		++shaderRequests;
		return &shader;
	}
	void InvalidateVRRenderScaleStereoPresentationPacket(bool) { ++packetInvalidations; }
	template <class... Args>
	void MarkSubmitStageDeviceLostIfNeeded(Args&&...)
	{}
	void MarkSubmitStageDeviceLostIfDeviceRemoved(const char*) {}
	void DestroyPeripheryTAAResources() { ++historyDestructions; }
	void AbandonFoveatedResourcesUnsafe() { ++unsafeAbandons; }
	auto CreateTextureFromSource(ID3D11Resource* source, uint32_t width, uint32_t height, bool, bool, bool, const char* name, bool, bool, DXGI_FORMAT format,
		const UpscalingTextures::TextureSourceDescription* description)
	{
		Require(description && description->Matches(source));
		auto texture = MakeTexture(width, height, format);
		texture->name = name ? name : "";
		return texture;
	}
	bool EnsureFoveatedTexture(eastl::unique_ptr<Texture2D>&, ID3D11Resource*, uint32_t, uint32_t, bool, bool, bool, bool, const char*, DXGI_FORMAT = DXGI_FORMAT_UNKNOWN,
		const UpscalingTextures::TextureSourceDescription* = nullptr);
	bool EnsureFoveatedDispatchShaders(bool, bool, const char*, const char*, DXGI_FORMAT = 3);
	bool EnsurePeripheryTAAResources(uint32_t, uint32_t, ID3D11Resource*,
		const UpscalingTextures::TextureSourceDescription* = nullptr);
	bool EnsurePeripheryTAATileBuffer(uint32_t, uint32_t);
};

#include "foveated_save_reuse_under_test.h"

FidelityFX::UpscaleResult Upscaling::PrepareCenterTextures(uint32_t eyeIndex,
	const std::array<ID3D11Resource*, 5>& sources, bool validateStagedResources, bool borrowedInputs,
	bool neuralRenderingRequested, bool useSubmitNeuralFloatBridge)
{
	Require(eyeIndex < 2);
	const auto [colorIn, depthIn, motionVectorsIn, reactiveMaskIn, transparencyMaskIn] = sources;
	const bool createFsrViews = !neuralRenderingRequested;
	constexpr bool directNeuralCommit = false, characterVisualIsolation = false;
	constexpr uint32_t centerInputAllocationWidth = 100, centerInputAllocationHeight = 80;
	constexpr uint32_t neuralOutputWidth = 100, neuralOutputHeight = 80;
	const struct
	{
		uint32_t outputWidth = 100, outputHeight = 80;
	} rect;
#include "foveated_prepare_region.h"
	Require(!neuralRenderingRequested || neuralResourcesReady);
	Require(std::string_view(neuralOutNames[eyeIndex]) == (eyeIndex == 0 ?
																  "NeuralRendering::FoveatedCenterOutputLeft" :
																  "NeuralRendering::FoveatedCenterOutputRight"));
	return FidelityFX::UpscaleResult::Ready;
}

namespace
{
	void TestTextures()
	{
		Upscaling upscaling;
		ID3D11Resource source{ { 100, 80, 3 } };
		for (uint32_t fault = 0; fault < 9; ++fault) {
			auto texture = MakeTexture(100, 80, 3);
			switch (fault) {
			case 1:
				texture->desc.Width = 99;
				break;
			case 2:
				texture->desc.Height = 79;
				break;
			case 3:
				texture->desc.Format = 4;
				break;
			case 4:
				texture->srv.reset();
				break;
			case 5:
				texture->uav.reset();
				break;
			case 6:
				texture->rtv.reset();
				break;
			case 7:
				texture->resource.reset();
				break;
			case 8:
				texture.reset();
				break;
			}
			const auto before = Counters();
			const auto* identity = texture.get();
			Require(upscaling.EnsureFoveatedTexture(texture, &source, 100, 80, false, true, true, true, "test") == (fault == 0));
			Require(Counters() == before && texture.get() == identity);
		}
		upscaling.reuseOnly = false;
		std::unique_ptr<Texture2D> texture;
		const auto beforeAllocation = Counters();
		Require(!upscaling.EnsureFoveatedTexture(texture, &source, 16385, 80, false, true, true, true, "oversized"));
		Require(!texture && Counters() == beforeAllocation);
		Require(upscaling.EnsureFoveatedTexture(texture, &source, 100, 80, false, true, true, true, "test"));
		Require(texture != nullptr);
		NeuralRendering::Renderer::Instance().resetSafe = false;
		const auto* identity = texture.get();
		const auto creations = textureCreations;
		Require(!upscaling.EnsureFoveatedTexture(texture, &source, 50, 40, false, true, true, true, "unsafe"));
		Require(texture.get() == identity && textureCreations == creations);
		Require(unsafeAbandons == 1);
		NeuralRendering::Renderer::Instance().resetSafe = true;
		Require(upscaling.EnsureFoveatedTexture(texture, &source, 100, 80, false, true, true, true, "format", 9));
		Require(texture->desc.Format == 9);
	}

	void TestCenterPreparationReuse()
	{
		for (uint32_t eye = 0; eye < 2; ++eye) {
			Upscaling upscaling;
			upscaling.reuseOnly = false;
			std::array<ID3D11Resource, 5> resources{
				ID3D11Resource{ { 100, 80, 3 } }, ID3D11Resource{ { 100, 80, DXGI_FORMAT_R32_FLOAT } },
				ID3D11Resource{ { 100, 80, 4 } }, ID3D11Resource{ { 100, 80, 5 } }, ID3D11Resource{ { 100, 80, 6 } }
			};
			const std::array sources{ &resources[0], &resources[1], &resources[2], &resources[3], &resources[4] };
			auto queries = textureDescriptionQueries;
			Require(upscaling.PrepareCenterTextures(eye, sources) == FidelityFX::UpscaleResult::Ready);
			Require(textureDescriptionQueries == queries + 5);
			const std::string suffix = eye == 0 ? "Left" : "Right";
			Require(upscaling.foveatedCenterColorOut[eye]->name == "Upscale_FoveatedCenter_ColorOut_" + suffix);
			Require(upscaling.foveatedCenterColorIn[eye]->name == "Upscale_FoveatedCenter_ColorIn_" + suffix);
			Require(upscaling.foveatedCenterDepth[eye]->name == "Upscale_FoveatedCenter_Depth_" + suffix);
			Require(upscaling.foveatedCenterMotionVectors[eye]->name == "Upscale_FoveatedCenter_MVec_" + suffix);
			Require(upscaling.foveatedCenterReactiveMask[eye]->name == "Upscale_FoveatedCenter_Reactive_" + suffix);
			Require(upscaling.foveatedCenterTransparencyMask[eye]->name == "Upscale_FoveatedCenter_Transparency_" + suffix);
			const auto before = Counters();
			queries = textureDescriptionQueries;
			Require(upscaling.PrepareCenterTextures(eye, sources) == FidelityFX::UpscaleResult::Ready);
			Require(textureDescriptionQueries == queries + 5 && Counters() == before);
			queries = textureDescriptionQueries;
			Require(upscaling.PrepareCenterTextures(eye, sources, true) == FidelityFX::UpscaleResult::Ready);
			Require(textureDescriptionQueries == queries + 4 && Counters() == before);
			queries = textureDescriptionQueries;
			Require(upscaling.PrepareCenterTextures(eye, sources, true, true) == FidelityFX::UpscaleResult::Ready);
			Require(textureDescriptionQueries == queries + 1 && Counters() == before);
			resources[2].readable = false;
			Require(upscaling.PrepareCenterTextures(eye, sources, true) == FidelityFX::UpscaleResult::Failed);
			Require(Counters() == before);
			resources[2].readable = true;
			++upscaling.foveatedCenterColorIn[eye]->desc.Width;
			Require(upscaling.PrepareCenterTextures(eye, sources, true) == FidelityFX::UpscaleResult::Failed);
			Require(Counters() == before);
			--upscaling.foveatedCenterColorIn[eye]->desc.Width;
			resources[0].readable = false;
			queries = textureDescriptionQueries;
			Require(upscaling.PrepareCenterTextures(eye, sources) == FidelityFX::UpscaleResult::Failed);
			Require(textureDescriptionQueries == queries + 1 && Counters() == before);
			resources[0].readable = true;
			for (const bool floatBridge : { false, true }) {
				upscaling.neuralBeforeDlss = !floatBridge;
				queries = textureDescriptionQueries;
				Require(upscaling.PrepareCenterTextures(eye, sources, false, false, true, floatBridge) == FidelityFX::UpscaleResult::Ready);
				Require(textureDescriptionQueries == queries + 5);
				const auto prepared = Counters();
				queries = textureDescriptionQueries;
				Require(upscaling.PrepareCenterTextures(eye, sources, false, false, true, floatBridge) == FidelityFX::UpscaleResult::Ready);
				Require(textureDescriptionQueries == queries + 5 && Counters() == prepared);
				queries = textureDescriptionQueries;
				Require(upscaling.PrepareCenterTextures(eye, sources, true, false, true, floatBridge) == FidelityFX::UpscaleResult::Ready);
				Require(textureDescriptionQueries == queries + 4 && Counters() == prepared);
			}
		}
	}

	void TestNeuralDescriptionReuse()
	{
		ID3D11Resource source{ { 100, 80, 3 } }, other{ { 100, 80, 4 } };
		UpscalingTextures::TextureSourceDescription description, mismatch;
		Require(description.Capture(&source) && mismatch.Capture(&other));
		Upscaling invalid;
		const auto invalidQueries = textureDescriptionQueries;
		Require(!invalid.PrepareSubmitNeuralFloatResources(2, &source, 100, 80, false, false));
		Require(!invalid.PrepareSubmitNeuralFloatResources(0, nullptr, 100, 80, false, false));
		Require(!invalid.PrepareSubmitNeuralFloatResources(0, &source, 16385, 80, false, false));
		Require(!invalid.EnsureReducedResolutionNeuralSelected(2, &source, 100, 80));
		Require(!invalid.EnsureReducedResolutionNeuralSelected(0, &source, 16385, 80));
		Require(textureDescriptionQueries == invalidQueries);
		for (uint32_t eye = 0; eye < 2; ++eye) {
			for (const bool direct : { false, true }) {
				Upscaling upscaling;
				upscaling.reuseOnly = false;
				auto queries = textureDescriptionQueries;
				const auto creations = textureCreations;
				Require(upscaling.PrepareSubmitNeuralFloatResources(eye, &source, 100, 80, direct, false));
				Require(textureDescriptionQueries == queries + 1 && textureCreations == creations + (direct ? 2 : 3));
				const std::string suffix = eye == 0 ? "Left" : "Right";
				Require(upscaling.submitNeuralFloatColorIn[eye]->name == "NeuralRendering::SubmitFloatColorIn" + suffix);
				Require(upscaling.submitNeuralFloatColorOut[eye]->name == "NeuralRendering::SubmitFloatColorOut" + suffix);
				if (!direct)
					Require(upscaling.submitNeuralFloatStagedOut[eye]->name == "NeuralRendering::SubmitFloatStagedOut" + suffix);
				const auto before = Counters();
				queries = textureDescriptionQueries;
				Require(upscaling.PrepareSubmitNeuralFloatResources(eye, &source, 100, 80, direct, false, &description));
				Require(textureDescriptionQueries == queries && Counters() == before);
				Require(upscaling.PrepareSubmitNeuralFloatResources(eye, &source, 100, 80, direct, false, &mismatch));
				Require(textureDescriptionQueries == queries + 1 && Counters() == before);
				source.readable = false;
				queries = textureDescriptionQueries;
				Require(upscaling.PrepareSubmitNeuralFloatResources(eye, &source, 100, 80, direct, true, &mismatch));
				Require(textureDescriptionQueries == queries && Counters() == before);
				Require(!upscaling.PrepareSubmitNeuralFloatResources(eye, &source, 100, 80, direct, false, &mismatch));
				Require(textureDescriptionQueries == queries + 1 && Counters() == before);
				source.readable = true;
				upscaling.submitNeuralFloatColorIn[eye]->srv.reset();
				const auto broken = Counters();
				queries = textureDescriptionQueries;
				Require(!upscaling.PrepareSubmitNeuralFloatResources(eye, &source, 100, 80, direct, true));
				Require(textureDescriptionQueries == queries && Counters() == broken);
			}
			Upscaling upscaling;
			upscaling.reuseOnly = false;
			auto queries = textureDescriptionQueries;
			Require(upscaling.EnsureReducedResolutionNeuralSelected(eye, &source, 100, 80));
			Require(textureDescriptionQueries == queries + 1);
			Require(upscaling.foveatedCenterNeuralSelected[eye]->name == (eye == 0 ?
																				 "NeuralRendering::ReducedSelectedLeft" :
																				 "NeuralRendering::ReducedSelectedRight"));
			const auto before = Counters();
			queries = textureDescriptionQueries;
			Require(upscaling.EnsureReducedResolutionNeuralSelected(eye, &source, 100, 80, true, &description));
			Require(textureDescriptionQueries == queries && Counters() == before);
			Require(upscaling.EnsureReducedResolutionNeuralSelected(eye, &source, 100, 80, true, &mismatch));
			Require(textureDescriptionQueries == queries + 1 && Counters() == before);
			auto& renderer = NeuralRendering::Renderer::Instance();
			const auto reservations = renderer.reservations;
			Require(!upscaling.EnsureReducedResolutionNeuralSelected(eye, &source, 50, 40, true, &description));
			Require(renderer.reservations == reservations && Counters() == before);
			upscaling.reuseOnly = true;
			Require(!upscaling.EnsureReducedResolutionNeuralSelected(eye, &source, 50, 40, false, &description));
			Require(renderer.reservations == reservations && Counters() == before);
			upscaling.reuseOnly = false;
			renderer.allowReservation = false;
			const auto samples = Util::GpuMemoryBudget::Get().samples;
			Require(!upscaling.EnsureReducedResolutionNeuralSelected(eye, &source, 50, 40, false, &description));
			Require(renderer.reservations == reservations + 1 && Counters() == before && Util::GpuMemoryBudget::Get().samples == samples);
			renderer.allowReservation = true;
			queries = textureDescriptionQueries;
			Require(upscaling.EnsureReducedResolutionNeuralSelected(eye, &source, 50, 40, false, &description));
			Require(textureDescriptionQueries == queries && Util::GpuMemoryBudget::Get().samples == samples + 1);
		}
	}

	void TestShaders()
	{
		for (bool taa : { false, true }) {
			for (bool visualize : { false, true }) {
				Upscaling upscaling;
				const auto before = Counters();
				Require(upscaling.EnsureFoveatedDispatchShaders(taa, visualize, "test", "fallback"));
				upscaling.foveatedPeripheryCS = false;
				upscaling.foveatedSpatialCompositeCS = false;
				Require(!upscaling.EnsureFoveatedDispatchShaders(taa, visualize, "test", "fallback"));
				Require(Counters() == before);
			}
		}
		Upscaling upscaling;
		upscaling.peripheryTAACB = false;
		Require(!upscaling.EnsureFoveatedDispatchShaders(true, false, "test", "fallback"));
		upscaling.peripheryTAACB = true;
		upscaling.foveatedCenterBlendCS = false;
		Require(!upscaling.EnsureFoveatedDispatchShaders(true, false, "test", "fallback"));
		upscaling.foveatedCenterBlendCS = true;
		Require(!upscaling.EnsureFoveatedDispatchShaders(true, false, "test", "fallback", DXGI_FORMAT_UNKNOWN));
		upscaling.reuseOnly = false;
		upscaling.peripheryTAACB = true;
		const auto before = shaderRequests;
		Require(upscaling.EnsureFoveatedDispatchShaders(true, false, "test", "fallback"));
		Require(shaderRequests > before);
	}

	void PopulateHistory(Upscaling& upscaling)
	{
		for (uint32_t eye = 0; eye < 2; ++eye) {
			const auto rect = upscaling.foveatedRectCache.plan.eyes[eye].peripheryTAAHistoryOutput;
			upscaling.peripheryHistory.peripheryTAAHistoryRects[eye] = rect;
			for (uint32_t slot = 0; slot < 2; ++slot) {
				upscaling.peripheryHistory.peripheryTAAHistoryColor[eye][slot] = MakeTexture(rect.Width(), rect.Height(), 3);
				upscaling.peripheryHistory.peripheryTAAVelocityHistory[eye][slot] = MakeTexture(rect.Width(), rect.Height(), DXGI_FORMAT_R16G16_FLOAT);
				upscaling.peripheryHistory.peripheryTAALockHistory[eye][slot] = MakeTexture(rect.Width(), rect.Height(), DXGI_FORMAT_R16_FLOAT);
			}
		}
		ID3D11Resource source{ { 100, 80, 3 } };
		Require(upscaling.EnsurePeripheryTAAResources(100, 80, &source));
		upscaling.peripheryHistory.peripheryTAAHistory.Commit({ 50, 1, 3, 100, 80, 100, 80 });
	}

	void TestHistory()
	{
		ID3D11Resource source{ { 100, 80, 3 } };
		for (uint32_t fault = 0; fault < 10; ++fault) {
			Upscaling upscaling;
			PopulateHistory(upscaling);
			switch (fault) {
			case 1:
				upscaling.peripheryHistory.peripheryTAAHistoryColor[1][1]->desc.Format = 4;
				break;
			case 2:
				upscaling.peripheryHistory.peripheryTAAVelocityHistory[1][1]->desc.Width = 1;
				break;
			case 3:
				upscaling.peripheryHistory.peripheryTAALockHistory[1][1]->uav.reset();
				break;
			case 4:
				upscaling.peripheryHistory.peripheryTAALockHistory[1][1]->resource.reset();
				break;
			case 5:
				upscaling.peripheryHistory.peripheryTAAHistoryRects[1].minX += 1;
				break;
			case 6:
				upscaling.foveatedRectCache.plan.eyes[1].peripheryTAAHistoryOutput.maxX = 101;
				break;
			case 7:
				upscaling.foveatedRectCache.plan.eyes[1].peripheryTAAHistoryOutput = {};
				break;
			case 8:
				upscaling.peripheryHistory.peripheryTAALockHistory[1][1].reset();
				break;
			case 9:
				upscaling.peripheryHistory.peripheryTAAHistoryColor[0][0]->srv.reset();
				break;
			}
			upscaling.peripheryHistory.peripheryTAAHistory.CompleteEye(0, { 51, 1, 3, 100, 80, 100, 80 });
			const auto before = Counters();
			const auto* firstEye = upscaling.peripheryHistory.peripheryTAALockHistory[0][0].get();
			Require(upscaling.EnsurePeripheryTAAResources(100, 80, &source) == (fault == 0));
			Require(Counters() == before);
			Require(upscaling.peripheryHistory.peripheryTAALockHistory[0][0].get() == firstEye);
			Require(upscaling.peripheryHistory.peripheryTAAHistory.ReadIndex() == 1 && upscaling.peripheryHistory.peripheryTAAHistory.HasHistory());
			Require(upscaling.peripheryHistory.peripheryTAAHistory.CanReuse({ 51, 1, 3, 100, 80, 100, 80 }));
			upscaling.peripheryHistory.peripheryTAAHistory.CompleteEye(1, { 51, 1, 3, 100, 80, 100, 80 });
			Require(upscaling.peripheryHistory.peripheryTAAHistory.ReadIndex() == 0);
		}
		Upscaling upscaling;
		upscaling.reuseOnly = false;
		auto queries = textureDescriptionQueries;
		Require(upscaling.EnsurePeripheryTAAResources(100, 80, &source));
		Require(textureDescriptionQueries == queries + 1);
		Require(upscaling.peripheryHistory.peripheryTAAHistory.ReadIndex() == 0 && !upscaling.peripheryHistory.peripheryTAAHistory.HasHistory());
		upscaling.peripheryHistory.peripheryTAAHistory.Commit({ 50, 1, 3, 100, 80, 100, 80 });
		queries = textureDescriptionQueries;
		const auto creations = textureCreations;
		Require(upscaling.EnsurePeripheryTAAResources(100, 80, &source));
		Require(textureDescriptionQueries == queries + 1 && textureCreations == creations);
		Require(upscaling.peripheryHistory.peripheryTAAHistory.HasHistory() && upscaling.peripheryHistory.peripheryTAAHistory.ReadIndex() == 1);
		for (auto* history : { &upscaling.peripheryHistory.peripheryTAAHistoryColor,
				 &upscaling.peripheryHistory.peripheryTAAVelocityHistory, &upscaling.peripheryHistory.peripheryTAALockHistory }) {
			(*history)[0][0]->resource.reset();
			upscaling.peripheryHistory.peripheryTAAHistory.Commit({ 50, 1, 3, 100, 80, 100, 80 });
			upscaling.peripheryHistory.peripheryTAAHistory.CompleteEye(0, { 51, 1, 3, 100, 80, 100, 80 });
			const auto previousInvalidations = packetInvalidations;
			queries = textureDescriptionQueries;
			const auto beforeRecreation = textureCreations;
			Require(upscaling.EnsurePeripheryTAAResources(100, 80, &source));
			Require(textureDescriptionQueries == queries + 1 && textureCreations == beforeRecreation + 1 &&
					(*history)[0][0]->resource);
			Require(!upscaling.peripheryHistory.peripheryTAAHistory.HasHistory() && upscaling.peripheryHistory.peripheryTAAHistory.ReadIndex() == 0 &&
					packetInvalidations > previousInvalidations);
			upscaling.peripheryHistory.peripheryTAAHistory.CompleteEye(1, { 51, 1, 3, 100, 80, 100, 80 });
			Require(!upscaling.peripheryHistory.peripheryTAAHistory.HasHistory());
		}
	}

	void TestTileBuffers()
	{
		Upscaling upscaling;
		auto before = Counters();
		Require(!upscaling.EnsurePeripheryTAATileBuffer(0, 16));
		Require(Counters() == before);
		upscaling.reuseOnly = false;
		Require(upscaling.EnsurePeripheryTAATileBuffer(0, 16));
		upscaling.reuseOnly = true;
		before = Counters();
		const auto* identity = upscaling.peripheryHistory.peripheryTAATileBuffer[0].get();
		Require(upscaling.EnsurePeripheryTAATileBuffer(0, 16));
		Require(upscaling.EnsurePeripheryTAATileBuffer(0, 8));
		Require(!upscaling.EnsurePeripheryTAATileBuffer(0, 17));
		Require(Counters() == before && upscaling.peripheryHistory.peripheryTAATileBuffer[0].get() == identity);

		upscaling.reuseOnly = false;
		auto& history = upscaling.peripheryHistory;
		history.peripheryTAATileCache[0].uploaded = true;
		Buffer::failView = true;
		Require(!upscaling.EnsurePeripheryTAATileBuffer(0, 32));
		Buffer::failView = false;
		Require(history.peripheryTAATileBuffer[0].get() == identity &&
				history.peripheryTAATileCapacity[0] == 16 && history.peripheryTAATileCache[0].uploaded);
		Require(upscaling.EnsurePeripheryTAATileBuffer(0, 32));
		Require(history.peripheryTAATileCapacity[0] == 32 && !history.peripheryTAATileCache[0].uploaded);
	}

	void TestHistoryMaskChanges()
	{
		ID3D11Resource source{ { 100, 80, 3 } };
		for (const bool reuseOnly : { false, true }) {
			Upscaling upscaling;
			upscaling.reuseOnly = reuseOnly;
			PopulateHistory(upscaling);
			auto& plan = upscaling.foveatedRectCache.plan;
			auto& history = upscaling.peripheryHistory.peripheryTAAHistory;
			for (auto* value : { &plan.centerScale, &plan.centerFeather, &plan.centerHorizontalScale, &plan.peripheryTAAOuterScale,
					 &plan.eyes[0].centerOffset.x, &plan.eyes[0].centerOffset.y, &plan.eyes[1].centerOffset.x, &plan.eyes[1].centerOffset.y }) {
				const auto before = Counters();
				const auto* surface = upscaling.peripheryHistory.peripheryTAAHistoryColor[0][0].get();
				history.CompleteEye(0, { 51, 1, 3, 100, 80, 100, 80 });
				*value += 0.000001f;
				Require(upscaling.EnsurePeripheryTAAResources(100, 80, &source));
				Require(!history.HasHistory() && history.ReadIndex() == 0);
				Require(Counters() == before && upscaling.peripheryHistory.peripheryTAAHistoryColor[0][0].get() == surface);
				history.CompleteEye(1, { 51, 1, 3, 100, 80, 100, 80 });
				Require(!history.HasHistory());
				history.Commit({ 50, 1, 3, 100, 80, 100, 80 });
				Require(upscaling.EnsurePeripheryTAAResources(100, 80, &source));
				Require(history.HasHistory() && history.ReadIndex() == 1 && Counters() == before);
			}
		}
	}
}

int main()
{
	TestTextures();
	TestCenterPreparationReuse();
	TestNeuralDescriptionReuse();
	TestShaders();
	TestHistory();
	TestHistoryMaskChanges();
	TestTileBuffers();
	std::cout << "Foveated save reuse, descriptor reuse, staged validation and resource names passed\n";
}
