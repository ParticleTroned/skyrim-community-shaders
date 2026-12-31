#include "Features/TextureStreaming/ConsumerInventory.h"
#include "Features/TextureStreaming/DemandDiagnostics.h"
#include "Features/TextureStreaming/Diagnostics.h"
#include "Features/TextureStreaming/GeometryDemand.h"
#include "Features/TextureStreaming/MaterialDemandCache.h"
#include "Features/TextureStreaming/MipDimensions.h"
#include "Features/TextureStreaming/Presets.h"
#include "Features/TextureStreaming/Settings.h"
#include "Features/TextureStreaming/WorkSchedule.h"
#include "Menu/FeaturePresets.h"
#include "TruePBR/MaterialRegistry.h"
#include "Utils/Finite.h"
#include "asset_load_diagnostics_fixture.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <format>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace RE
{
	struct NiPoint3
	{
		float x = 0, y = 0, z = 0;
		float& operator[](unsigned i) { return (&x)[i]; }
		float operator[](unsigned i) const { return (&x)[i]; }
		NiPoint3 operator-(const NiPoint3& other) const { return { x - other.x, y - other.y, z - other.z }; }
	};
	class NiSourceTexture
	{
	public:
		struct Resource
		{
			void* texture = nullptr;
		};
		Resource* rendererTexture = nullptr;
	};
	struct BSShaderMaterial
	{
#include "streaming_features_under_test.h"
		Feature feature = Feature::kDefault;
		Type type = Type::kLighting;
		virtual Feature GetFeature() const { return feature; }
		Type GetType() const { return type; }
	};
	class BSLightingShaderMaterialBase : public BSShaderMaterial
	{
	public:
		int diffuseRenderTargetSourceIndex = -1;
		float materialAlpha = 1, refractionPower = 0;
		struct UVScale
		{
			float x = 1, y = 1;
		};
		std::array<UVScale, 2> texCoordScale;
		std::uint32_t hashKey = 1;
		std::shared_ptr<NiSourceTexture> rimSoftLightingTexture, specularBackLightingTexture;
		std::shared_ptr<NiSourceTexture> diffuseTexture, normalTexture;
	};
	struct BSLightingShaderMaterialFacegen : BSLightingShaderMaterialBase
	{
		std::shared_ptr<NiSourceTexture> tintTexture, detailTexture, subsurfaceTexture;
	};
	struct BSLightingShaderMaterialGlowmap : BSLightingShaderMaterialBase
	{
		std::shared_ptr<NiSourceTexture> glowTexture;
	};
	struct BSLightingShaderMaterialEnvmap : BSLightingShaderMaterialBase
	{
		std::shared_ptr<NiSourceTexture> envTexture, envMaskTexture;
	};
	struct BSLightingShaderMaterialParallax : BSLightingShaderMaterialBase
	{
		std::shared_ptr<NiSourceTexture> heightTexture;
	};
	struct BSLightingShaderMaterialParallaxOcc : BSLightingShaderMaterialParallax
	{};
	struct BSLightingShaderMaterialMultiLayerParallax : BSLightingShaderMaterialBase
	{
		std::shared_ptr<NiSourceTexture> layerTexture, envTexture, envMaskTexture;
		float parallaxInnerLayerUScale = 1, parallaxInnerLayerVScale = 1;
	};
	struct BSLightingShaderMaterialLandscape : BSLightingShaderMaterialBase
	{
		std::uint32_t numLandscapeTextures = 6;
		std::array<std::shared_ptr<NiSourceTexture>, 5> landscapeDiffuseTexture, landscapeNormalTexture;
		std::shared_ptr<NiSourceTexture> terrainOverlayTexture, terrainNoiseTexture;
	};
	struct BSShaderProperty
	{
		static constexpr std::uint64_t BIT64 = 1;
#include "streaming_flags_under_test.h"
		struct Flags
		{
			std::uint64_t value = 0;
			std::uint64_t underlying() const { return value; }
		} flags;
		BSShaderMaterial* material = nullptr;
		bool controlled = false;
		bool GetControllers() const { return controlled; }
	};
	struct NiAlphaProperty
	{
		bool controlled = false, blending = false, testing = true;
		bool GetControllers() const { return controlled; }
		bool GetAlphaBlending() const { return blending; }
		bool GetAlphaTesting() const { return testing; }
	};
	class BSGeometry
	{
	public:
#include "streaming_geometry_types_under_test.h"
		struct Kind
		{
			Type value = Type::kTriShape;
			std::uint8_t underlying() const { return static_cast<std::uint8_t>(value); }
			bool operator==(Type other) const { return value == other; }
		} kind;
		struct Data
		{
			std::shared_ptr<BSShaderProperty> shaderProperty = std::make_shared<BSShaderProperty>();
			std::shared_ptr<NiAlphaProperty> alphaProperty;
			void* skinInstance = nullptr;
		} data;
		struct ShapeData
		{
			std::uint16_t triangleCount = 1, vertexCount = 3;
		} shapeData;
		const BSGeometry* AsTriShape() const { return kind.value == Type::kTriShape || kind.value == Type::kSubIndexTriShape ? this : nullptr; }
		const ShapeData& GetTrishapeRuntimeData() const { return shapeData; }
		struct Bound
		{
			NiPoint3 center;
			float radius = 100;
		} worldBound;
		struct World
		{
			float scale = 1;
		} world;
		bool controlled = false;
		Kind GetType() const { return kind; }
		std::string name = "static geometry";
		const Data& GetGeometryRuntimeData() const { return data; }
		bool GetControllers() const { return controlled; }
	};
}
enum class PBRFlags
{
	InterlayerParallax = 8
};
struct BSLightingShaderMaterialPBR : RE::BSLightingShaderMaterialBase
{
	static constexpr auto FEATURE = static_cast<RE::BSShaderMaterial::Feature>(32);
	Feature GetFeature() const override;
	struct Registry : PBRMaterialRegistry<BSLightingShaderMaterialPBR, bool>
	{
		mutable unsigned lookups = 0;
		bool Contains(BSLightingShaderMaterialPBR* material) const
		{
			++lookups;
			return PBRMaterialRegistry::Contains(material);
		}
	};
	static Registry All;
	struct Flags
	{
		bool interlayer = false;
		bool any(PBRFlags) const { return interlayer; }
	} pbrFlags;
	std::shared_ptr<RE::NiSourceTexture> rmaosTexture, emissiveTexture, displacementTexture, featuresTexture0, featuresTexture1;
};
BSLightingShaderMaterialPBR::Registry BSLightingShaderMaterialPBR::All;
#include "streaming_pbr_feature_under_test.h"
struct BSLightingShaderMaterialPBRLandscape : RE::BSLightingShaderMaterialBase
{
	static constexpr std::uint32_t NumTiles = 6;
	static const BSLightingShaderMaterialPBRLandscape* GetRegistered(const RE::BSShaderMaterial* material);
	struct Registry : PBRMaterialRegistry<BSLightingShaderMaterialPBRLandscape, bool>
	{
		mutable unsigned lookups = 0;
		bool Contains(BSLightingShaderMaterialPBRLandscape* material) const
		{
			++lookups;
			return PBRMaterialRegistry::Contains(material);
		}
	};
	static Registry All;
	std::uint32_t numLandscapeTextures = 1;
	std::array<std::shared_ptr<RE::NiSourceTexture>, NumTiles> landscapeBaseColorTextures, landscapeNormalTextures;
	std::array<std::shared_ptr<RE::NiSourceTexture>, NumTiles> landscapeDisplacementTextures, landscapeRMAOSTextures;
	std::shared_ptr<RE::NiSourceTexture> terrainOverlayTexture, terrainNoiseTexture;
};
BSLightingShaderMaterialPBRLandscape::Registry BSLightingShaderMaterialPBRLandscape::All;
#include "streaming_landscape_lookup_under_test.h"
namespace globals
{
	namespace game
	{
		struct GraphicsState
		{
			std::shared_ptr<RE::NiSourceTexture> defaultTextureBlack = std::make_shared<RE::NiSourceTexture>();
			std::shared_ptr<RE::NiSourceTexture> defaultTextureNormalMap = std::make_shared<RE::NiSourceTexture>();
			GraphicsState& GetRuntimeData() { return *this; }
		} graphics;
		auto* graphicsState = &graphics;
	}
	namespace features
	{
		struct Extended
		{
			bool loaded = true;
			struct Settings
			{
				bool EnableComplexMaterial = true, EnableParallax = true, EnableTerrain = false;
				float ParallaxStrength = 1;
			} settings;
		} extendedMaterials;
		struct Helper
		{
			bool enabled = false;
			bool IsRuntimeEnabled() const { return enabled; }
			struct Slots
			{
				std::array<std::shared_ptr<RE::NiSourceTexture>, 6> parallax;
			};
			std::shared_mutex extendedSlotsMutex;
			std::map<std::uint32_t, Slots> extendedSlots;
		} terrainHelper;
	}
	struct RuntimeState
	{
		bool developerMode = true;
		std::uint32_t frameCount = 20;
		bool IsDeveloperMode() const { return developerMode; }
	} runtimeState;
	auto* state = &runtimeState;
}
#define GetTickCount64 FixtureGetTickCount64
std::uint64_t GetTickCount64();
namespace StreamingTextures
{
#include "streaming_demand_under_test.h"
#include "streaming_material_under_test.h"
	struct Origin
	{
		bool protectedConsumer = false;
		std::uint32_t requiredCategories = 0;
	} simulatedOrigin;
	bool ReadOrigin(void* texture, Origin& origin)
	{
		origin = simulatedOrigin;
		return texture != nullptr;
	}
}
namespace REX::W32
{
	void* AsReal(void* texture) { return texture; }
}
namespace Policy = TextureStreamingPolicy;
using Block = StreamingTextures::Diagnostics::Block;
#include "streaming_conflict_under_test.h"
#undef NO_ERROR
constexpr int NO_ERROR = 0;
constexpr int ImGuiSliderFlags_AlwaysClamp = 1, ImGuiSliderFlags_NoInput = 2;
constexpr int ImGuiHoveredFlags_DelayNormal = 1, ImGuiHoveredFlags_AllowWhenDisabled = 2;
struct ImVec2
{
	float x, y;
};
namespace ImGui
{
	void Spacing() {}
	float GetTextLineHeightWithSpacing() { return 16; }
	std::vector<std::string> buttons;
	bool Button(const char*);
}
bool simulatedSPSLoaded = false;
unsigned hookInstalls = 0;
std::wstring queriedModule;
bool FixtureModuleHandle(const wchar_t* name)
{
	queriedModule = name;
	return simulatedSPSLoaded && queriedModule == L"SPS.dll";
}
int FixtureLoadDDS() { return 0; }
using DDSLoader = void (*)();
DDSLoader originalDDSLoader = nullptr;
namespace REL
{
	struct Offset
	{
		std::uintptr_t value;
	};
	template <class T>
	struct Relocation
	{
		Offset offset;
		std::uintptr_t address() const
		{
			if (offset.value != 0xDD2B60)
				throw std::runtime_error("Unexpected DDS loader offset");
			return 1;
		}
	};
}
namespace logger
{
	template <class... T>
	void warn(const char*, T&&...)
	{}
	template <class... T>
	void error(const char*, T&&...)
	{}
}
std::atomic<bool> originHookReady{ true };
std::uint64_t GetTickCount64() { return 1000; }
namespace Util
{
	struct HookResult
	{
		int error = 0;
	};
	HookResult AttachDetour(void**, void*)
	{
		++hookInstalls;
		return {};
	}
	bool disabled = false;
	void AddTooltip(const char*, int = 0) {}
	struct DisableGuard
	{
		bool previous;
		explicit DisableGuard(bool value) : previous(disabled) { disabled |= value; }
		~DisableGuard() { disabled = previous; }
	};
	namespace Text
	{
		std::string warning;
		void WrappedWarning(const char* text) { warning = text; }
		void WrappedWarning(const char*, const char* text) { warning = text; }
	}
	namespace Widgets
	{
		std::map<std::string, bool> clicks;
		bool Checkbox(const char* name, bool* value)
		{
			const auto found = clicks.find(name);
			if (disabled || found == clicks.end())
				return false;
			*value = found->second;
			clicks.erase(found);
			return true;
		}
		std::map<std::string, int> sliderEdits;
		bool SliderInt(const char* name, int* value, int, std::uint32_t, const char* = "%d", int = 0)
		{
			const auto found = sliderEdits.find(name);
			if (disabled || found == sliderEdits.end())
				return false;
			*value = found->second;
			sliderEdits.erase(found);
			return true;
		}
		std::map<std::string, std::string> textEdits;
		bool InputTextMultiline(const char* name, char* buffer, std::size_t size, ImVec2)
		{
			const auto found = textEdits.find(name);
			if (disabled || found == textEdits.end())
				return false;
			const auto length = std::min(size - 1, found->second.size());
			std::copy_n(found->second.data(), length, buffer);
			buffer[length] = '\0';
			textEdits.erase(found);
			return true;
		}
		std::map<std::string, int> comboEdits;
		bool Combo(const char* name, int* value, const char*)
		{
			const auto found = comboEdits.find(name);
			if (disabled || found == comboEdits.end())
				return false;
			*value = found->second;
			comboEdits.erase(found);
			return true;
		}
	}
}

bool ImGui::Button(const char* label)
{
	const auto found = std::find(buttons.begin(), buttons.end(), label);
	if (Util::disabled || found == buttons.end())
		return false;
	buttons.erase(found);
	return true;
}
namespace StreamingTextures::LoadHooks
{
	void Install() {}
	void Configure(bool, const Modes&, const Options&, const Categories&, std::uint32_t) {}
}
namespace StreamingTextures::Preview
{
	void Install() {}
}
using json = nlohmann::json;
namespace Util::Hardware
{
	std::shared_ptr<const Assessment> Get() { return {}; }
	const char* Name(Tier value) noexcept { return TierNames[static_cast<unsigned>(value)].data(); }
}
StreamingTextures::QualityPreset AutomaticStreamingPreset()
{
	return StreamingTextures::MakePreset("Performance", *PerformancePresets::Hardware(), {});
}
namespace MenuUI
{
	struct SectionPanelScope
	{
		~SectionPanelScope() {}
	};
	struct ToggleChoice
	{
		const char* label;
		bool* value;
		const char* tooltip;
	};
	float ToggleColumnWidth(std::span<const ToggleChoice>) { return 0; }
	void ToggleGrid(const char*, std::span<const ToggleChoice> choices, float)
	{
		for (const auto& choice : choices)
			Util::Widgets::Checkbox(choice.label, choice.value);
	}
#include "streaming_sections_under_test.h"
	std::string selected = "overview";
	std::vector<Section> sections;
	std::vector<std::string> headings;
	struct SettingsPage
	{
		SettingsPage(const char*, std::initializer_list<Section> value)
		{
			sections = value;
			headings.clear();
		}
		bool Is(const char* id) const { return selected == id; }
	};
	struct DetailGrid
	{
		explicit DetailGrid(const char*) {}
		void Next() {}
	};
	void DetailNote(const char*) {}
	void DetailText(const char*) {}
	void SectionHeading(const char* label, const char* = nullptr) { headings.emplace_back(label); }
}
struct Feature
{
	struct SettingsHeaderStatus
	{
		std::string_view label = "Ready";
		bool needsAttention = false;
		std::string message;
		bool pendingChange = false;
	};
};
struct TextureStreaming : Feature
{
	bool loaded = true;
	std::string failedLoadedMessage;
	struct Consumer
	{
		std::shared_ptr<RE::BSGeometry> geometry;
		bool actor = false, worldObject = false;
	};
	struct Inventory : StreamingTextures::ConsumerInventory<Consumer>
	{
		unsigned clears = 0;
		void Clear()
		{
			++clears;
			StreamingTextures::ConsumerInventory<Consumer>::Clear();
		}
	};
	struct Record
	{
		std::uint64_t exclusionEpoch = 0;
		bool userExcluded = false;
		Inventory consumers;
		std::array<std::uint64_t, 4> bytes{};
		unsigned drop = 0;
		unsigned distanceDrop = 0, cappedDrop = 0, pathCategories = 0;
		double restorationUrgency = 1;
		bool previewProtected = false, protectedConsumer = false, terrainConsumer = false;
		std::shared_ptr<RE::NiSourceTexture> source;
		RE::NiSourceTexture::Resource* engine = nullptr;
		void* current = nullptr;
		D3D11_TEXTURE2D_DESC full{ 4096, 4096, 13, 1, DXGI_FORMAT_BC7_UNORM, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
		std::string path = "textures\\architecture\\wall.dds";
	};
	struct State
	{
		std::mutex mutex;
		StreamingTextures::Categories categories;
		bool actorProtectionReady = true;
		bool requestedEnabled = StreamingTextures::DefaultEnabled, enabled = StreamingTextures::DefaultEnabled, externalStreamingConflict = false;
		std::string inventoryFailure;
		StreamingTextures::Modes modes;
		StreamingTextures::Options options;
		struct
		{
			std::uint64_t cacheLimit = Policy::RestorationCacheBytes;
			void SetCacheLimit(std::uint64_t bytes) { cacheLimit = bytes; }
		} reader;
		Policy::Pressure pressure;
		StreamingTextures::Diagnostics diagnostics;
		StreamingTextures::DemandContext demand;
		StreamingTextures::MaterialDemandCache materialDemand;
		StreamingTextures::FrameWorkBudget workBudget;
		std::uint32_t Demand(Record& record);
		void Defer(Block reason, Record&) { diagnostics.Defer(reason); }
#ifdef DEVBENCH_BRIDGE_ENABLED
		bool debugForceStreaming = false;
		StreamingTextures::Diagnostics terrainInventoryDiagnostics;
		StreamingTextures::DemandDiagnostics demandDiagnostics, terrainDemandDiagnostics;
#endif
		bool ReductionRequested() const noexcept;
		void UpdateConfigurationDetail();
		unsigned maximumDrop = 2;
		std::uint64_t epoch = 7, completeScan = 12, selectionCursor = 4;
		std::size_t learningRemaining = 8;
		StreamingTextures::WorkSchedule workSchedule;
		void InvalidateInventory(std::uint64_t now);
		std::vector<int> frontier{ 1 }, visited{ 1 }, reducedRecords;
		std::map<int, Record> records{ { 1, {} } };
		std::string detail;
		void UpdatePressureDiagnostics(std::uint64_t) {}
	};
	std::unique_ptr<State> state = std::make_unique<State>();
	void Configure(bool enabled, std::uint32_t maximumDrop, std::optional<StreamingTextures::Categories> categories = std::nullopt, std::optional<StreamingTextures::Modes> modes = std::nullopt, std::optional<StreamingTextures::Options> options = std::nullopt);
	void ConfigureLocked(bool enabled, std::uint32_t maximumDrop, std::optional<StreamingTextures::Categories> categories, std::optional<StreamingTextures::Modes> modes, std::optional<StreamingTextures::Options> options);
#ifdef DEVBENCH_BRIDGE_ENABLED
	void SetDebugForceStreaming(bool enabled);
#endif
	void LoadSettings(nlohmann::json&);
	void SaveSettings(nlohmann::json&);
	void RestoreDefaultSettings();
	nlohmann::json CapturePerformanceCostMeasurementState() const;
	void RestorePerformanceToggleState(const nlohmann::json&);
	std::vector<std::string> GetPerformancePresetNames() const;
	std::string GetPerformancePresetName() const;
	bool ApplyPerformancePreset(std::string_view);
	void PostPostLoad();
	void DrawSettingsEnabledControl();
	SettingsHeaderStatus GetSettingsHeaderStatus() const;
	void DrawSettings();
	bool IsPerformanceCostMeasurementEnabled() const;
	void SetPerformanceCostMeasurementEnabled(bool value);
	const char* GetPresetConflictReason() const;
	const char* GetPerformanceToggleBlockReason() const;
};
namespace MenuUI::FeaturePresets
{
	bool Apply(Feature& feature, std::string_view name)
	{
		return static_cast<TextureStreaming&>(feature).ApplyPerformancePreset(PerformancePresets::Resolve("TextureStreaming", name, *PerformancePresets::Hardware()));
	}
	void Draw(Feature&, const char*, Description) {}
}
#define GetModuleHandleW FixtureModuleHandle
#define LoadDDS FixtureLoadDDS
#include "streaming_startup_under_test.h"
#undef LoadDDS
#undef GetModuleHandleW
#include "streaming_invalidation_under_test.h"
#include "streaming_mode_under_test.h"
namespace StreamingTextures
{
	std::optional<ReferenceBounds> actorBoundsFixture;
	std::optional<ReferenceBounds> ActorBoundsFor(RE::BSGeometry*) { return actorBoundsFixture; }
	std::optional<ReferenceBounds> objectBoundsFixture;
	std::optional<ReferenceBounds> WorldObjectBoundsFor(RE::BSGeometry*, Util::GeometryBoundsBudget&) { return objectBoundsFixture; }
}
#include "streaming_record_demand_under_test.h"
#include "streaming_settings_under_test.h"
#include "streaming_ui_under_test.h"

void Require(bool value, const char* message)
{
	if (!value)
		throw std::runtime_error(message);
}

void CheckCameraIndependentDemand()
{
	using namespace StreamingTextures;
	RE::BSGeometry geometry;
	RE::BSLightingShaderMaterialBase material;
	geometry.data.shaderProperty->material = &material;
	geometry.worldBound.center = { 10000, 0, 0 };
	DemandContext demand;
	demand.eyeCount = 1;
	demand.frame = globals::state->frameCount;
	demand.sampledAtMs = GetTickCount64();
	demand.eyes[0] = { 2000, 2000, 2000, 2000, 1, 1, 0 };
	demand.eyes[1] = demand.eyes[0];
	demand.forward[0] = { 1, 0, 0 };
	const auto checkEdge = [&] {
		const auto wrapped = RequiredEdge(&geometry, demand);
		const auto validated = RequiredEdgeForValidatedMaterial(&geometry, StreamingMaterial(&geometry), demand);
		Require(wrapped == validated, "Validated material changed numerical demand or invalid-input protection");
		return validated;
	};
	const auto front = checkEdge();
	Require(std::abs(front - 400000.0 / 9388.0) < 1e-10, "Projected demand changed its bound or movement-horizon calculation");
	RE::BSLightingShaderMaterialMultiLayerParallax layers;
	layers.feature = RE::BSShaderMaterial::Feature::kMultilayerParallax;
	geometry.data.shaderProperty->material = &layers;
	layers.parallaxInnerLayerUScale = -0.25f;
	Require(checkEdge() == 4 * front, "Inner-layer magnification discarded required detail");
	layers.texCoordScale[0].x = 0.5f;
	Require(checkEdge() == 8 * front, "Inner-layer and surface magnification were not combined");
	for (const float scale : { 0.0f, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN() }) {
		layers.parallaxInnerLayerVScale = scale;
		Require(!Util::IsFinite(checkEdge()), "Invalid inner-layer scale authorized a reduction");
	}
	geometry.data.shaderProperty->material = &material;
	material.texCoordScale[0].x = 0.25f;
	Require(checkEdge() == 4 * front, "Material UV magnification discarded required detail");
	material.texCoordScale[0].x = 1;
	material.texCoordScale[1].y = -0.5f;
	Require(checkEdge() == 2 * front, "Second UV buffer or mirrored magnification was ignored");
	for (float invalid : { 0.0f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity() }) {
		material.texCoordScale[1].y = invalid;
		Require(!Util::IsFinite(checkEdge()), "Invalid UV scale authorized a reduction");
	}
	material.texCoordScale[1].y = 1;
	Require(TextureStreamingPolicy::DesiredDrop(4096, 13, front, 2) == 2, "A distant static bound could not request reduced mips");
	geometry.world.scale = 8;
	Require(checkEdge() == front, "World bounds were incorrectly scaled a second time");
	geometry.worldBound.center.x = -10000;
	const auto behind = checkEdge();
	Require(Util::IsFinite(front) && front > 0 && front == behind,
		"Behind-camera geometry forced full detail instead of the same distance demand");
	demand.forward[0] = { -1, 0, 0 };
	Require(checkEdge() == behind, "Turning the camera changed the rotation-safe demand");
	demand.eyeCount = 2;
	demand.positions[1] = { -8000, 0, 0 };
	Require(checkEdge() > behind, "The nearer VR eye was ignored");
	demand.positions[1] = { -10000, 0, 0 };
	Require(!Util::IsFinite(checkEdge()), "An eye inside the movement horizon entered reduced detail");
	demand.eyeCount = 3;
	Require(!Util::IsFinite(checkEdge()), "An invalid eye count accessed the fixed stereo arrays");
	demand.eyeCount = 1;
	geometry.worldBound.radius = -1;
	Require(!Util::IsFinite(checkEdge()), "An invalid geometry bound entered reduced detail");
	geometry.worldBound.radius = 100;
	demand.frame -= 2;
	Require(!Util::IsFinite(checkEdge()), "A stale renderer frame authorized a detail reduction");
	demand.frame = globals::state->frameCount;
	demand.frame -= 1;
	demand.sampledAtMs -= DemandContext::MaximumAgeMs;
	Require(checkEdge() == behind, "The inclusive demand freshness boundary rejected a valid snapshot");
	demand.frame = globals::state->frameCount;
	demand.sampledAtMs = GetTickCount64();
	Require(!Util::IsFinite(RequiredEdge(nullptr, demand)) &&
				!Util::IsFinite(RequiredEdgeForValidatedMaterial(nullptr, &material, demand)) &&
				!Util::IsFinite(RequiredEdgeForValidatedMaterial(&geometry, nullptr, demand)),
		"Missing geometry or material entered reduced detail");

#ifdef DEVBENCH_BRIDGE_ENABLED
	DemandDiagnostics observations;
	DemandDiagnostics::Sample sample;
	sample.requiredEdge = front;
	sample.desiredDrop = 2;
	sample.context = demand;
	observations.Observe(sample, std::string(512, 't'), std::string(256, 'g'));
	observations.Observe(sample, "later", "later");
	Require(observations.reasons[2] == 2 && observations.texturePaths[2] == std::string(256, 't') &&
				observations.geometryNames[2] == std::string(128, 'g') && observations.samples[2].requiredEdge == front,
		"Demand diagnostics lost bounded representative values");
	sample.requiredEdge = std::numeric_limits<double>::infinity();
	observations.Observe(sample, "invalid", "invalid");
	Require(observations.reasons[0] == 1, "Invalid demand was confused with full detail");
	sample.requiredEdge = 8192;
	sample.desiredDrop = 0;
	observations.Observe(sample, "full", "full");
	Require(observations.reasons[1] == 1, "Valid full-detail demand was confused with an invalid renderer sample");
#endif
	demand.sampledAtMs -= 251;
	Require(!Util::IsFinite(checkEdge()), "Stale eye demand authorized a detail reduction");
}

void CheckRecordDemandValidation()
{
	using namespace StreamingTextures;
	TextureStreaming::State state;
	state.requestedEnabled = state.enabled = true;
	state.options.maximumSize = 0;
	state.demand.eyeCount = 2;
	state.demand.frame = globals::state->frameCount;
	state.demand.sampledAtMs = GetTickCount64();
	state.demand.eyes[0] = state.demand.eyes[1] = { 2000, 2000, 2000, 2000, 1, 1, 0 };
	auto geometry = std::make_shared<RE::BSGeometry>();
	geometry->worldBound.center = { 10000, 0, 0 };
	RE::BSLightingShaderMaterialBase ordinary;
	BSLightingShaderMaterialPBR pbr;
	BSLightingShaderMaterialPBR::All.Register(&pbr);
	for (auto* material : { &ordinary, static_cast<RE::BSLightingShaderMaterialBase*>(&pbr) }) {
		geometry->data.shaderProperty->material = material;
		material->diffuseTexture = std::make_shared<RE::NiSourceTexture>();
		material->normalTexture = std::make_shared<RE::NiSourceTexture>();
		RE::NiSourceTexture::Resource resource{ material };
		material->diffuseTexture->rendererTexture = material->normalTexture->rendererTexture = &resource;
		TextureStreaming::Record record;
		record.engine = &resource;
		record.current = resource.texture;
		record.consumers.Observe(state.completeScan, 0);
		record.consumers.scanning.push_back({ geometry });
		const auto referenceEdge = RequiredEdge(geometry.get(), state.demand);
		const auto referenceDrop = Policy::DesiredDrop(4096, 13, referenceEdge, state.maximumDrop);
		Require(referenceDrop == 2, "Fixture did not exercise reduced detail");
		BSLightingShaderMaterialPBR::All.lookups = 0;
#ifdef DEVBENCH_BRIDGE_ENABLED
		state.demandDiagnostics = {};
#endif
		for (const auto& texture : { material->diffuseTexture, material->normalTexture }) {
			record.source = texture;
			Require(state.Demand(record) == referenceDrop && record.distanceDrop == referenceDrop &&
						record.restorationUrgency == referenceEdge / 4096,
				"Validated material changed a record's mip decision or restoration priority");
		}
		Require(BSLightingShaderMaterialPBR::All.lookups == 2, "Diffuse/normal demand repeated material validation within an evaluation");
		record.consumers.unverifiedConsumer = true;
		state.options.maximumSize = 1024;
		Require(state.Demand(record) == 0 && !record.cappedDrop && state.diagnostics.lastBlock == Block::InventoryIncomplete,
			"An unverified consumer retained distance or capped reduction permission");
		record.consumers.unverifiedConsumer = false;
		state.options.maximumSize = 0;
		{
			const MaterialDemandCache::Update owned(state.materialDemand);
			BSLightingShaderMaterialPBR::All.lookups = 0;
			for (const auto& texture : { material->diffuseTexture, material->normalTexture }) {
				record.source = texture;
				Require(state.Demand(record) == referenceDrop, "Shared material demand changed per-texture eligibility");
			}
			Require(BSLightingShaderMaterialPBR::All.lookups == 1, "Texture slots repeated the shared geometry/material calculation");
			state.materialDemand.Invalidate();
			Require(state.Demand(record) == referenceDrop && BSLightingShaderMaterialPBR::All.lookups == 2,
				"Inventory/publication invalidation did not revalidate material demand");
			state.demand.sampledAtMs -= DemandContext::MaximumAgeMs + 1;
			Require(state.Demand(record) == 0 && !record.distanceDrop && BSLightingShaderMaterialPBR::All.lookups == 2,
				"A cached material extended expired stereo demand");
			state.options.maximumSize = 1024;
			Require(state.Demand(record) == 2 && !record.distanceDrop, "Expired cached demand lost the independent size cap");
			state.options.maximumSize = 0;
			state.demand.sampledAtMs = GetTickCount64();
		}
#ifdef DEVBENCH_BRIDGE_ENABLED
		Require(state.demandDiagnostics.samples[2].requiredEdge == referenceEdge &&
					state.demandDiagnostics.samples[2].desiredDrop == referenceDrop,
			"Validated demand lost its diagnostic edge or mip decision");
#endif
		const auto protectedDemand = [&](Block reason) {
			state.diagnostics.lastBlock = Block::Count;
			Require(state.Demand(record) == 0 && record.distanceDrop == 0 && state.diagnostics.lastBlock == reason,
				"A changed live consumer contract failed to restore full detail");
		};
		RE::BSLightingShaderMaterialBase nearerMaterial;
		nearerMaterial.normalTexture = record.source;
		auto nearer = std::make_shared<RE::BSGeometry>();
		nearer->data.shaderProperty->material = &nearerMaterial;
		nearer->worldBound.center = { 1000, 0, 0 };
		nearer->name = "nearer shared consumer";
		record.consumers.committed.push_back({ nearer });
		for (unsigned order = 0; order < 2; ++order) {
#ifdef DEVBENCH_BRIDGE_ENABLED
			state.demandDiagnostics = {};
#endif
			Require(state.Demand(record) == 1 && record.distanceDrop == 1 &&
						std::abs(record.restorationUrgency - (400000.0 / 388.0) / 4096) < 1e-10,
				"Shared texture demand ignored its strongest consumer or depended on visitation order");
#ifdef DEVBENCH_BRIDGE_ENABLED
			Require(state.demandDiagnostics.geometryNames[2] == nearer->name &&
						state.demandDiagnostics.samples[2].consumers == 2,
				"Shared texture diagnostics lost the limiting consumer");
#endif
			std::ranges::reverse(record.consumers.committed);
		}
		nearerMaterial.texCoordScale[1].y = 0;
		protectedDemand(Block::FullDetailDemand);
		nearerMaterial.texCoordScale[1].y = 1;
		nearer->data.alphaProperty = std::make_shared<RE::NiAlphaProperty>();
		nearer->data.alphaProperty->blending = true;
		protectedDemand(Block::ConsumerContract);
		record.consumers.committed.pop_back();
		material->rimSoftLightingTexture = std::make_shared<RE::NiSourceTexture>();
		material->rimSoftLightingTexture->rendererTexture = &resource;
		Require(state.Demand(record) == referenceDrop, "Consented lighting alias could not stream");
		state.categories.lightingMaps = false;
		protectedDemand(Block::ConsumerContract);
		state.categories.lightingMaps = true;
		Require(state.Demand(record) == referenceDrop, "Re-enabled lighting consent retained stale protection");
		material->rimSoftLightingTexture.reset();
		geometry->controlled = true;
		protectedDemand(Block::ConsumerContract);
		geometry->controlled = false;
		geometry->data.skinInstance = geometry.get();
		protectedDemand(Block::ConsumerContract);
		geometry->data.skinInstance = nullptr;
		geometry->data.shaderProperty->flags.value = static_cast<std::uint64_t>(RE::BSShaderProperty::EShaderPropertyFlag::kOwnEmit);
		state.categories = { false, false, false, false, false };
		protectedDemand(Block::ConsumerContract);
		geometry->data.shaderProperty->flags.value = 0;
		record.source = std::make_shared<RE::NiSourceTexture>();
		record.source->rendererTexture = &resource;
		protectedDemand(Block::ConsumerContract);
		record.source = material->normalTexture;
		simulatedOrigin.requiredCategories = EmissiveStatics;
		protectedDemand(Block::CategoryDisabled);
		simulatedOrigin = {};
		record.current = nullptr;
		protectedDemand(Block::SourceChanged);
		record.current = resource.texture;
		state.demand.frame -= 2;
		protectedDemand(Block::FullDetailDemand);
		state.demand.frame = globals::state->frameCount;
		state.demand.sampledAtMs -= 251;
		protectedDemand(Block::FullDetailDemand);
		state.options.maximumSize = 1024;
		Require(state.Demand(record) == 2 && record.distanceDrop == 0,
			"Stale projection discarded the independently configured size cap");
		record.protectedConsumer = true;
		protectedDemand(Block::ProtectedConsumer);
		record.protectedConsumer = false;
		state.options.maximumSize = 0;
		state.demand.sampledAtMs = GetTickCount64();
		Require(state.Demand(record) == referenceDrop, "Fresh revalidation did not recover streaming eligibility");
		state.options.excludedPaths = PathExclusions({ "ARCHITECTURE/wall.dds" });
		++state.epoch;
		state.options.maximumSize = 256;
		Require(state.Demand(record) == 0 && record.userExcluded && !record.protectedConsumer && !record.cappedDrop && state.diagnostics.lastBlock == Block::CustomExclusion,
			"Custom exclusion failed to override a cap or became permanent consumer protection");
		state.options.excludedPaths = {};
		++state.epoch;
		state.options.maximumSize = 0;
		Require(state.Demand(record) == referenceDrop && !record.userExcluded,
			"Clearing custom exclusions left stale protection in a demand record");
	}
	BSLightingShaderMaterialPBR::All.Unregister(&pbr);
}

void CheckActorRecordDemand()
{
	using namespace StreamingTextures;
	TextureStreaming::State state;
	state.requestedEnabled = state.enabled = true;
	state.categories.characters = true;
	state.options.maximumSize = 0;
	state.options.minimumSize = 1024;
	state.demand.eyeCount = 2;
	state.demand.frame = globals::state->frameCount;
	state.demand.sampledAtMs = GetTickCount64();
	state.demand.eyes[0] = state.demand.eyes[1] = { 2000, 2000, 2000, 2000, 1, 1, 0 };
	auto geometry = std::make_shared<RE::BSGeometry>();
	RE::BSLightingShaderMaterialBase material;
	material.diffuseTexture = std::make_shared<RE::NiSourceTexture>();
	RE::NiSourceTexture::Resource resource{ &material };
	material.diffuseTexture->rendererTexture = &resource;
	geometry->data.shaderProperty->material = &material;
	geometry->data.skinInstance = geometry.get();
	geometry->controlled = true;
	TextureStreaming::Record record;
	record.source = material.diffuseTexture;
	record.engine = &resource;
	record.current = resource.texture;
	record.pathCategories = Characters;
	record.consumers.Observe(state.completeScan, 0);
	record.consumers.scanning.push_back({ geometry, true });
	simulatedOrigin.requiredCategories = Characters;
	actorBoundsFixture = ReferenceBounds{ { 10000, 0, 0 }, 128 };
	Require(state.Demand(record) == 2, "Validated distant actor could not stream independently of clothing");
#ifdef DEVBENCH_BRIDGE_ENABLED
	Require(state.demandDiagnostics.samples[2].boundRadius == 128 && state.demandDiagnostics.samples[2].boundCenter[0] == 10000,
		"Actor diagnostics reported mesh bounds instead of the effective whole-actor demand");
#endif

	state.actorProtectionReady = false;
	Require(state.Demand(record) == 0, "Actor reduction preceded player texture protection");
	state.actorProtectionReady = true;
	state.categories.characters = false;
	Require(state.Demand(record) == 0, "Disabling character coverage failed to request restoration");
	state.categories.characters = true;
	actorBoundsFixture->center = { 500, 0, 0 };
	Require(state.Demand(record) == 0, "A nearby actor retained a distant reduction");
	actorBoundsFixture.reset();
	state.options.maximumSize = 256;
	Require(state.Demand(record) == 0, "A size cap bypassed expired actor ownership");
	actorBoundsFixture = ReferenceBounds{ { 10000, 0, 0 }, 128 };
	state.options.maximumSize = 0;
	simulatedOrigin.requiredCategories = Clothing;
	record.pathCategories = Clothing;
	Require(state.Demand(record) == 0, "Character consent enabled clothing");
	state.categories.characters = false;
	state.categories.clothing = true;
	Require(state.Demand(record) == 2, "Clothing depended on character consent");
	state.maximumDrop = 6;
	state.options.clothingMinimumSize = 512;
	Require(state.Demand(record) == 3, "Clothing override could not reduce below the global 1K floor");
	state.options.characterMinimumSize = 2048;
	state.categories.characters = true;
	record.pathCategories = Characters | Clothing;
	simulatedOrigin.requiredCategories = Characters | Clothing;
	Require(state.Demand(record) == 1, "Shared actor categories did not retain their strongest minimum");
	RE::BSLightingShaderMaterialFacegen face;
	face.feature = RE::BSShaderMaterial::Feature::kFaceGen;
	face.diffuseTexture = material.diffuseTexture;
	auto faceGeometry = std::make_shared<RE::BSGeometry>();
	faceGeometry->data.skinInstance = &face;
	faceGeometry->data.shaderProperty->material = &face;
	faceGeometry->data.shaderProperty->flags.value = static_cast<std::uint64_t>(RE::BSShaderProperty::EShaderPropertyFlag::kFace);
	record.pathCategories = 0;
	record.consumers.committed.push_back({ faceGeometry, true });
	for (unsigned order = 0; order < 2; ++order) {
		Require(state.Demand(record) == 1, "Shared character/clothing consumers depended on visitation order");
		std::ranges::reverse(record.consumers.committed);
	}
	record.consumers.committed.pop_back();
	record.pathCategories = Characters;
	simulatedOrigin.requiredCategories = Characters;
	state.options.characterMinimumSize = 0;
	state.options.minimumSize = 2048;
	Require(state.Demand(record) == 1, "Use-global character floor did not track the global setting");
	state.options.maximumSize = 256;
	Require(state.Demand(record) == 4, "Category minimum silently overrode the explicit maximum-size cap");
	record.previewProtected = true;
	Require(state.Demand(record) == 0 && record.restorationUrgency == 64, "Protected shared actor textures lost priority restoration");
	simulatedOrigin = {};
	actorBoundsFixture.reset();
}

std::optional<std::uint32_t> SlotCategoriesFor(RE::BSGeometry& geometry, const RE::NiSourceTexture* texture, bool actor = false)
{
	StreamingTextures::MaterialTextureSlots slots;
	if (!StreamingTextures::StreamingMaterial(&geometry, nullptr, actor, &slots))
		return std::nullopt;
	return slots.CategoriesFor(texture);
}

void CheckAuxiliaryCoverage()
{
	using namespace StreamingTextures;
	const std::array controls{
		std::tuple{ "heightMaps", HeightMaps, "Height maps" },
		std::tuple{ "materialProperties", MaterialProperties, "Material property maps" },
		std::tuple{ "glowMaps", GlowMaps, "Glow maps" },
		std::tuple{ "reflectionMasks", ReflectionMasks, "Reflection masks" },
		std::tuple{ "lightingMaps", LightingMaps, "Lighting maps" },
		std::tuple{ "layerMaps", LayerMaps, "Layer and PBR feature maps" },
		std::tuple{ "characterDetailMaps", CharacterDetailMaps, "Character detail maps" },
		std::tuple{ "terrainDetailMaps", TerrainDetailMaps, "Terrain detail maps" }
	};
	Require(Categories{}.Allows(AuxiliaryTextures), "Auxiliary coverage defaults are incomplete");
	Require(!Categories{}.Allows(1u << 5) && !Categories{}.Allows(1u << 16), "Unknown category bits bypassed consent");
	const auto migrated = ParseCategories({ { "parallax", false }, { "heightMaps", false } }, true);
	Require(!migrated.parallax && !migrated.heightMaps && migrated.glowMaps, "Saved migration lost explicit choices or new defaults");
	TextureStreaming feature;
	feature.Configure(true, 2);
	MenuUI::selected = "overview";
	for (const auto& [key, bit, label] : controls) {
		const auto selected = ParseCategories({ { key, true } });
		Require(selected.Allows(bit) && !selected.Allows(AuxiliaryTextures ^ bit) &&
					ParseCategories(SerializeCategories(selected)) == selected,
			"A live category selection enabled unrequested maps or failed to round-trip");
		const auto epoch = feature.state->epoch;
		Util::Widgets::clicks = { { label, false } };
		feature.DrawSettings();
		Require(!feature.state->categories.Allows(bit) && Util::Widgets::clicks.empty() && feature.state->epoch == epoch + 1,
			"An auxiliary UI toggle failed to invalidate pending reductions");
		Util::Widgets::clicks = { { label, true } };
		feature.DrawSettings();
		Require(feature.state->categories.Allows(bit), "An auxiliary UI toggle could not be re-enabled");
	}
	RE::NiSourceTexture first, alias, absent;
	RE::NiSourceTexture::Resource resource{ &first };
	first.rendererTexture = alias.rendererTexture = absent.rendererTexture = &resource;
	MaterialTextureSlots slots;
	slots.Add(&first, 0);
	slots.Add(&alias, HeightMaps);
	slots.Add(&first, MaterialProperties);
	Require(slots.CategoriesFor(&first) == (HeightMaps | MaterialProperties) &&
				slots.CategoriesFor(&alias) == (HeightMaps | MaterialProperties) && !slots.CategoriesFor(&absent),
		"Shared pixels lost a slot requirement or authorized an unbound wrapper");
	slots.Add(&alias, UINT32_MAX);
	Require(!slots.CategoriesFor(&first), "A protected cubemap alias authorized a reduction");
	slots = {};
	for (std::size_t i = 0; i <= MaterialTextureSlots::Capacity; ++i)
		slots.Add(&first, 0);
	Require(!slots.valid && !slots.CategoriesFor(&first), "Slot overflow did not fail closed");
}

void CheckSpecialSampling()
{
	using namespace StreamingTextures;
	RE::BSGeometry geometry;
	std::uint32_t categories = 0;
	RE::BSLightingShaderMaterialBase ordinary;
	geometry.data.shaderProperty->material = &ordinary;
	ordinary.diffuseTexture = ordinary.rimSoftLightingTexture = std::make_shared<RE::NiSourceTexture>();
	Require(SlotCategoriesFor(geometry, ordinary.diffuseTexture.get()) == LightingMaps, "A diffuse alias lost lighting-map consent");
	ordinary.rimSoftLightingTexture.reset();
	Require(StreamingMaterial(&geometry), "Unaliased ordinary diffuse was blocked");
	ordinary.feature = static_cast<RE::BSShaderMaterial::Feature>(99);
	Require(!StreamingMaterial(&geometry), "Unknown material sampling was assumed ordinary");
	RE::BSLightingShaderMaterialEnvmap env;
	env.feature = RE::BSShaderMaterial::Feature::kEnvironmentMap;
	geometry.data.shaderProperty->material = &env;
	env.envMaskTexture = std::make_shared<RE::NiSourceTexture>();
	Require(StreamingMaterial(&geometry, &categories) && (categories & Parallax) && !Categories{ false, false, false, false, false }.Allows(categories), "Complex-material parallax bypassed disabled coverage");
	globals::features::extendedMaterials.settings.EnableComplexMaterial = false;
	Require(StreamingMaterial(&geometry), "An ordinary environment material was blocked with complex sampling off");
	env.diffuseTexture = env.envMaskTexture;
	Require(SlotCategoriesFor(geometry, env.diffuseTexture.get()) == ReflectionMasks, "An environment mask alias lost its required toggle");
	globals::features::extendedMaterials.settings.EnableComplexMaterial = true;
	BSLightingShaderMaterialPBR pbr;
	BSLightingShaderMaterialPBR::All.Register(&pbr);
	Require(pbr.GetFeature() == RE::BSShaderMaterial::Feature::kDefault, "PBR fixture does not match the runtime feature ID");
	geometry.data.shaderProperty->material = &pbr;
	pbr.diffuseTexture = std::make_shared<RE::NiSourceTexture>();
	pbr.normalTexture = std::make_shared<RE::NiSourceTexture>();
	pbr.displacementTexture = globals::game::graphics.defaultTextureBlack;
	pbr.emissiveTexture = globals::game::graphics.defaultTextureBlack;
	BSLightingShaderMaterialPBR::All.lookups = 0;
	MaterialTextureSlots pbrSlots;
	Require(StreamingMaterial(&geometry, &categories, false, &pbrSlots) && !categories, "PBR default placeholders were mistaken for active maps");
	Require(pbrSlots.CategoriesFor(pbr.diffuseTexture.get()) == 0 && pbrSlots.CategoriesFor(pbr.normalTexture.get()) == 0 &&
				!pbrSlots.CategoriesFor(pbr.displacementTexture.get()) && BSLightingShaderMaterialPBR::All.lookups == 1,
		"Texture enumeration repeated the material registry lookup");
	pbr.emissiveTexture = std::make_shared<RE::NiSourceTexture>();
	Require(StreamingMaterial(&geometry, &categories) && categories == EmissiveStatics, "PBR emission bypassed its coverage toggle");
	pbr.displacementTexture = std::make_shared<RE::NiSourceTexture>();
	Require(StreamingMaterial(&geometry, &categories) && (categories & Parallax) && !Categories{ false, false, false, false, false }.Allows(categories), "PBR displacement bypassed disabled coverage");
	pbr.displacementTexture = globals::game::graphics.defaultTextureBlack;
	pbr.pbrFlags.interlayer = true;
	Require(StreamingMaterial(&geometry, &categories) && (categories & Parallax), "PBR interlayer parallax lost coverage");
	pbr.pbrFlags.interlayer = false;
	for (auto* auxiliary : { &pbr.rmaosTexture, &pbr.emissiveTexture, &pbr.displacementTexture, &pbr.featuresTexture0, &pbr.featuresTexture1 }) {
		*auxiliary = std::make_shared<RE::NiSourceTexture>();
		RE::NiSourceTexture::Resource shared{ &pbr };
		(*auxiliary)->rendererTexture = pbr.normalTexture->rendererTexture = &shared;
		Require((SlotCategoriesFor(geometry, pbr.normalTexture.get()).value_or(0) & AuxiliaryTextures) != 0, "A PBR alias lost auxiliary consent");
		pbr.normalTexture->rendererTexture = nullptr;
		auxiliary->reset();
	}
	BSLightingShaderMaterialPBR::All.Unregister(&pbr);
	ordinary.feature = BSLightingShaderMaterialPBR::FEATURE;
	geometry.data.shaderProperty->material = &ordinary;
	Require(!StreamingMaterial(&geometry), "An unregistered custom feature ID authorized a derived-layout cast");
	RE::BSLightingShaderMaterialLandscape terrain;
	terrain.feature = RE::BSShaderMaterial::Feature::kMultiTexLandLODBlend;
	geometry.data.shaderProperty->material = &terrain;
	globals::features::extendedMaterials.settings.EnableTerrain = true;
	Require(StreamingMaterial(&geometry, &categories) && categories == (Terrain | Parallax) && !Categories{ false, false, false, true, false }.Allows(categories), "Native terrain parallax bypassed its separate consent");
	globals::features::extendedMaterials.settings.EnableTerrain = false;
	auto& helper = globals::features::terrainHelper;
	helper.enabled = true;
	helper.extendedSlots[terrain.hashKey].parallax[0] = globals::game::graphics.defaultTextureNormalMap;
	Require(StreamingMaterial(&geometry), "A Terrain Helper placeholder blocked ordinary terrain");
	helper.extendedSlots[terrain.hashKey].parallax[0] = std::make_shared<RE::NiSourceTexture>();
	Require(StreamingMaterial(&geometry, &categories) && categories == (Terrain | Parallax), "Terrain Helper parallax did not require both coverage choices");
	terrain.landscapeNormalTexture[0] = helper.extendedSlots[terrain.hashKey].parallax[0];
	Require(SlotCategoriesFor(geometry, terrain.landscapeNormalTexture[0].get()) == HeightMaps, "A terrain alias lost height-map consent");
	terrain.landscapeNormalTexture[0].reset();
	helper.enabled = false;
	helper.extendedSlots.clear();
	Require(StreamingMaterial(&geometry), "Disabled Terrain Helper continued to block terrain");
}

void CheckParallaxCoverage()
{
	using namespace StreamingTextures;
	Categories allowed;
	Require(allowed.parallax && allowed.terrain && allowed.landscapeStatics && allowed.alphaTestedStatics && allowed.emissiveStatics,
		"All optional texture coverage should default on");
	for (bool retired : { false, true }) {
		const auto migrated = ParseCategories({ { "materialMaps", retired }, { "terrain", true }, { "parallax", false } }, true);
		Require(migrated.terrain && !migrated.parallax && !SerializeCategories(migrated).contains("materialMaps"), "Retired material-map setting lost current coverage");
	}
	bool retiredRejected = false;
	try {
		(void)ParseCategories({ { "materialMaps", true } });
	} catch (const std::invalid_argument&) {
		retiredRejected = true;
	}
	Require(retiredRejected, "Live requests accepted retired material-map coverage");
	allowed = ParseCategories(nlohmann::json::object());
	allowed.parallax = true;
	Require(allowed.Allows(Parallax) && !allowed.Allows(Parallax | Terrain), "Parallax implicitly enabled terrain");
	allowed.terrain = true;
	Require(allowed.Allows(Parallax | Terrain), "Combined terrain/parallax consent was rejected");
	Require(ParseCategories(SerializeCategories(allowed)) == allowed, "Parallax consent did not round-trip");
	Require(!ParseCategories({ { "terrain", true } }).parallax, "An older category selection enabled parallax");
	RE::BSGeometry geometry;
	for (const auto feature : { RE::BSShaderMaterial::Feature::kParallax, RE::BSShaderMaterial::Feature::kParallaxOcc }) {
		RE::BSLightingShaderMaterialParallaxOcc material;
		material.feature = feature;
		material.diffuseTexture = std::make_shared<RE::NiSourceTexture>();
		material.normalTexture = std::make_shared<RE::NiSourceTexture>();
		material.heightTexture = std::make_shared<RE::NiSourceTexture>();
		geometry.data.shaderProperty->material = &material;
		geometry.data.shaderProperty->flags.value = static_cast<std::uint64_t>(RE::BSShaderProperty::EShaderPropertyFlag::kParallax);
		std::uint32_t required = 0;
		Require(StreamingMaterial(&geometry, &required) && required == Parallax, "Known parallax layout did not classify color slots");
		Require(SlotCategoriesFor(geometry, material.diffuseTexture.get()) == 0 && SlotCategoriesFor(geometry, material.normalTexture.get()) == 0 &&
					SlotCategoriesFor(geometry, material.heightTexture.get()) == HeightMaps,
			"Parallax slots lost their individual coverage");
		RE::NiSourceTexture::Resource shared{ &material };
		material.diffuseTexture->rendererTexture = material.heightTexture->rendererTexture = &shared;
		Require(SlotCategoriesFor(geometry, material.diffuseTexture.get()) == HeightMaps, "Distinct wrappers sharing height pixels lost the height toggle");
	}
	RE::BSLightingShaderMaterialMultiLayerParallax material;
	material.feature = RE::BSShaderMaterial::Feature::kMultilayerParallax;
	material.layerTexture = std::make_shared<RE::NiSourceTexture>();
	material.diffuseTexture = std::make_shared<RE::NiSourceTexture>();
	geometry.data.shaderProperty->material = &material;
	std::uint32_t required = 0;
	Require(StreamingMaterial(&geometry, &required) && required == Parallax && SlotCategoriesFor(geometry, material.layerTexture.get()) == LayerMaps, "Inner-layer texture lost its category");
	material.diffuseTexture = material.layerTexture;
	Require(SlotCategoriesFor(geometry, material.diffuseTexture.get()) == LayerMaps, "An inner layer alias lost the layer toggle");
}

void CheckStreamingConflict()
{
	TextureStreaming blocked;
	originHookReady = false;
	simulatedSPSLoaded = true;
	blocked.PostPostLoad();
	Require(blocked.loaded && !blocked.state->enabled && blocked.state->externalStreamingConflict && !originHookReady && !hookInstalls,
		"SPS detection installed a competing hook or left native streaming active");
	Require(blocked.GetPresetConflictReason() == streamingConflictWarning && blocked.GetPerformanceToggleBlockReason() == streamingConflictWarning,
		"SPS must exclude native streaming from presets and explain the blocked toggle");
	Require(queriedModule == L"SPS.dll" && blocked.state->detail.find("SPS is active") != std::string::npos &&
				blocked.state->detail.find("CSX texture streaming is inactive") != std::string::npos &&
				blocked.state->detail.find("Disable SPS") != std::string::npos && blocked.state->detail.find("restart") != std::string::npos,
		"Conflict warning did not distinguish active SPS from inactive CSX streaming or give recovery guidance");
	blocked.Configure(true, 2, std::nullopt, StreamingTextures::Modes{ false, true });
	Require(!blocked.state->enabled && blocked.state->modes.continuous && blocked.state->detail == streamingConflictWarning,
		"Continuous mode bypassed the loaded-plugin conflict or erased its warning");
#ifdef DEVBENCH_BRIDGE_ENABLED
	blocked.SetDebugForceStreaming(false);
	Require(blocked.state->detail == streamingConflictWarning && !blocked.state->enabled && blocked.state->requestedEnabled,
		"Legacy trigger alias erased the SPS warning or bypassed inhibition");
	blocked.Configure(true, 2, std::nullopt, StreamingTextures::Modes{ false, true });
#endif

	Util::Widgets::clicks = { { "Enabled", false }, { "On pressure", true } };
	MenuUI::selected = "overview";
	blocked.DrawSettingsEnabledControl();
	blocked.DrawSettings();
	Require(!blocked.state->enabled && blocked.state->requestedEnabled && !blocked.state->modes.onPressure &&
				blocked.GetSettingsHeaderStatus().message == streamingConflictWarning && !Util::disabled,
		"Blocked UI bypassed SPS, hid its warning or leaked disabled state");
	Util::Widgets::clicks.clear();
	blocked.RestoreDefaultSettings();
	Require(!blocked.state->enabled && blocked.state->modes == AutomaticStreamingPreset().modes,
		"Restoring defaults bypassed the conflict or destroyed trigger preferences");
	simulatedSPSLoaded = false;
	TextureStreaming native;
	Require(!native.GetPresetConflictReason() && native.GetPerformanceToggleBlockReason(),
		"waiting for the native hook must not be mistaken for an external conflict");
	native.PostPostLoad();
	Require(native.loaded && !native.state->enabled && !native.state->requestedEnabled && !native.state->externalStreamingConflict && originHookReady && hookInstalls == 1,
		"Removing SPS and restarting must permit manual streaming without enabling it");
	native.Configure(true, 2);
	Require(native.state->enabled && native.state->requestedEnabled, "Enabling the master failed without SPS");
	native.PostPostLoad();
#ifdef DEVBENCH_BRIDGE_ENABLED
	Require(CSX::Diagnostics::Stutters::AssetLoadHooks::ddsAvailable, "DDS hook availability must reach diagnostics");
#endif
	Require(hookInstalls == 1, "Repeated startup installed the DDS hook twice");

	TextureStreaming rejected;
	rejected.state->inventoryFailure = "Invalid world child inventory; texture streaming suspended until restart";
	Require(!rejected.GetPresetConflictReason() && rejected.GetPerformanceToggleBlockReason(),
		"an inventory failure must retain the ordinary toggle guard");
	rejected.Configure(true, 2, std::nullopt, StreamingTextures::Modes{ false, true });
	Require(!rejected.state->enabled && rejected.state->requestedEnabled && rejected.state->detail == rejected.state->inventoryFailure,
		"Configuration re-enabled a rejected inventory or discarded its failure reason");
#ifdef DEVBENCH_BRIDGE_ENABLED
	rejected.SetDebugForceStreaming(false);
	Require(!rejected.state->enabled, "The legacy streaming alias bypassed inventory suspension");
#endif
	Util::Widgets::clicks = { { "Enabled", false }, { "On pressure", true } };
	rejected.DrawSettingsEnabledControl();
	rejected.DrawSettings();
	Require(!rejected.state->enabled && rejected.state->requestedEnabled && rejected.GetSettingsHeaderStatus().message == rejected.state->inventoryFailure && !Util::disabled,
		"Suspended inventory controls hid the failure or bypassed the session latch");
	Util::Widgets::clicks.clear();
	rejected.RestoreDefaultSettings();
	Require(!rejected.state->enabled && rejected.state->detail == rejected.state->inventoryFailure,
		"Restoring settings bypassed inventory suspension");
}

void CheckTextureCoverageControls()
{
	using namespace StreamingTextures;
	TextureStreaming feature;
	feature.Configure(true, 2);
	MenuUI::selected = "overview";
	auto epoch = feature.state->epoch;
	Util::Widgets::comboEdits = { { "Character minimum distance size", 3 }, { "Clothing and armor minimum distance size", 2 } };
	feature.DrawSettings();
	Require(feature.state->options.characterMinimumSize == 1024 && feature.state->options.clothingMinimumSize == 512 && feature.state->epoch > epoch,
		"Actor floor controls failed to update independent settings and cancel stale reductions");
	epoch = feature.state->epoch;
	Util::Widgets::textEdits = { { "Texture exclusions", " Data/Textures/Actors/Character/Face \narmor/special" } };
	feature.DrawSettings();
	Require(feature.state->options.excludedPaths.Paths().empty() && feature.state->epoch == epoch, "Typing changed exclusions before Apply");
	ImGui::buttons = { "Apply texture exclusions" };
	feature.DrawSettings();
	Require(feature.state->options.excludedPaths.Matches("textures\\actors\\character\\face.dds") && feature.state->epoch > epoch,
		"Applying exclusions failed to normalize and invalidate old reductions");
	nlohmann::json saved;
	feature.SaveSettings(saved);
	TextureStreaming restored;
	restored.LoadSettings(saved);
	Require(restored.state->options == feature.state->options, "Category floors or custom exclusions did not survive saved settings");
	epoch = feature.state->epoch;
	Util::Widgets::textEdits = { { "Texture exclusions", "*.dds" } };
	ImGui::buttons = { "Apply texture exclusions" };
	feature.DrawSettings();
	Require(feature.state->epoch == epoch && feature.state->options == restored.state->options && !Util::Text::warning.empty(),
		"Invalid exclusion partially applied or lacked a visible error");
	Util::Widgets::textEdits = { { "Texture exclusions", "\n \n" } };
	ImGui::buttons = { "Apply texture exclusions" };
	feature.DrawSettings();
	Require(feature.state->options.excludedPaths.Paths().empty() && feature.state->epoch > epoch, "Applying an empty editor did not clear exclusions");
	Util::Widgets::comboEdits = { { "Character minimum distance size", 0 }, { "Clothing and armor minimum distance size", 0 } };
	feature.DrawSettings();
	Require(!feature.state->options.characterMinimumSize && !feature.state->options.clothingMinimumSize, "Use-global controls did not clear overrides");
	feature.RestoreDefaultSettings();
	Require(feature.state->options == AutomaticStreamingPreset().options, "Default reset retained custom texture coverage settings");
}

void CheckWorldObjectCoverage()
{
	using namespace StreamingTextures;
	Require(!Categories{}.worldObjects, "Expanded coverage must default off");
	const auto allowed = ParseCategories({ { "worldObjects", true } });
	Require(allowed.Allows(WorldObjects) && !allowed.characters && !allowed.clothing, "Moving-object toggle changed actor consent");
	Require(ParseCategories(SerializeCategories(allowed)) == allowed, "Moving-object consent did not round-trip");
	TextureStreaming feature;
	feature.Configure(true, 2);
	MenuUI::selected = "overview";
	Util::Widgets::clicks = { { "Movable and animated objects", true } };
	const auto epoch = feature.state->epoch;
	feature.DrawSettings();
	Require(feature.state->categories.worldObjects && feature.state->epoch > epoch, "UI toggle failed to invalidate in-flight work");
	nlohmann::json saved;
	feature.SaveSettings(saved);
	TextureStreaming restored;
	restored.LoadSettings(saved);
	Require(restored.state->categories.worldObjects, "Saved moving-object consent was lost");
	Util::Widgets::clicks.clear();
	TextureStreaming::State state;
	state.requestedEnabled = state.enabled = true;
	state.categories.worldObjects = true;
	state.demand.eyeCount = 2;
	state.demand.frame = globals::state->frameCount;
	state.demand.sampledAtMs = GetTickCount64();
	state.demand.eyes[0] = state.demand.eyes[1] = { 2000, 2000, 2000, 2000, 1, 1, 0 };
	auto geometry = std::make_shared<RE::BSGeometry>();
	RE::BSLightingShaderMaterialBase material;
	material.diffuseTexture = std::make_shared<RE::NiSourceTexture>();
	RE::NiSourceTexture::Resource resource{ &material };
	material.diffuseTexture->rendererTexture = &resource;
	geometry->data.shaderProperty->material = &material;
	geometry->controlled = true;
	std::uint32_t required = 0;
	Require(!StreamingMaterial(geometry.get()) && StreamingMaterial(geometry.get(), &required, false, nullptr, true) && required == WorldObjects,
		"Transform animation did not require expanded coverage");
	geometry->data.shaderProperty->controlled = true;
	Require(!StreamingMaterial(geometry.get(), nullptr, false, nullptr, true), "Animated material sampling escaped protection");
	geometry->data.shaderProperty->controlled = false;
	geometry->kind.value = RE::BSGeometry::Type::kDynamicTriShape;
	Require(!StreamingMaterial(geometry.get(), nullptr, false, nullptr, true), "Unbounded morphing geometry was admitted");
	geometry->kind.value = RE::BSGeometry::Type::kTriShape;
	geometry->data.shaderProperty->flags.value = static_cast<std::uint64_t>(RE::BSShaderProperty::EShaderPropertyFlag::kSkinned);
	Require(!StreamingMaterial(geometry.get(), &required, false, nullptr, true), "Skin flag without current skin data was admitted");
	geometry->data.skinInstance = geometry.get();
	Require(StreamingMaterial(geometry.get(), &required, false, nullptr, true) && required == WorldObjects, "Non-actor skin incorrectly required NPC consent");
	TextureStreaming::Record record;
	record.source = material.diffuseTexture;
	record.engine = &resource;
	record.current = resource.texture;
	record.consumers.Observe(state.completeScan, 0);
	record.consumers.scanning.push_back({ geometry, false, true });
	objectBoundsFixture = ReferenceBounds{ { 10000, 0, 0 }, 100 };
	Require(state.Demand(record) == 2, "Validated distant moving object was not reducible");
	state.categories.worldObjects = false;
	state.options.maximumSize = 256;
	Require(state.Demand(record) == 0, "Disabling expanded coverage failed to override size cap");
	state.categories.worldObjects = true;
	objectBoundsFixture.reset();
	Require(state.Demand(record) == 0, "Invalid owner or current bounds escaped the size cap");
	state.options.maximumSize = 0;
	objectBoundsFixture = ReferenceBounds{ { 200, 0, 0 }, 100 };
	Require(state.Demand(record) == 0, "Object movement retained stale distant demand");
	objectBoundsFixture = ReferenceBounds{ { 10000, 0, 0 }, 100 };
	state.materialDemand.Begin();
	Require(state.Demand(record) == 2, "Cached moving demand was not reducible");
	objectBoundsFixture.reset();
	state.materialDemand.Invalidate();
	Require(state.Demand(record) == 0, "Publication validation retained stale moving bounds");
	state.materialDemand.End();
	MaterialDemandCache cache;
	cache.Begin();
	unsigned computed = 0;
	auto compute = [&] { ++computed; return MaterialDemand{}; };
	cache.Get(geometry.get(), false, compute);
	cache.Get(geometry.get(), false, compute, true);
	cache.Get(geometry.get(), false, compute, true);
	Require(computed == 2, "Static and moving bounds shared a cache entry or repeated slot work");
	cache.boundsBudget.reserved = 100;
	cache.Invalidate();
	Require(cache.boundsBudget.reserved == 100, "Publication invalidation bypassed the shared skin budget");
	cache.Begin();
	Require(cache.boundsBudget.reserved == 0, "A new update failed to replenish its skin budget");
	cache.End();
}

void CheckCharacterCoverage()
{
	using namespace StreamingTextures;
	const auto defaults = Categories{};
	Require(!defaults.characters && !defaults.clothing, "Actor coverage must default off");
	const auto characters = ParseCategories({ { "characters", true } });
	const auto clothing = ParseCategories({ { "clothing", true } });
	Require(characters.Allows(Characters) && !characters.Allows(Clothing) && clothing.Allows(Clothing) && !clothing.Allows(Characters), "Actor toggles are not independent");
	Require(ParseCategories(SerializeCategories(characters)) == characters, "Character coverage did not round-trip");
	TextureStreaming controls;
	controls.Configure(true, 2);
	MenuUI::selected = "overview";
	Util::Widgets::clicks = { { "Characters (body, face, hair)", true } };
	controls.DrawSettings();
	Require(controls.state->categories.characters && !controls.state->categories.clothing, "Character UI changed clothing consent");
	Util::Widgets::clicks = { { "Clothing and armor", true }, { "Characters (body, face, hair)", false } };
	controls.DrawSettings();
	Require(!controls.state->categories.characters && controls.state->categories.clothing, "Clothing UI changed character consent");
	Util::Widgets::clicks.clear();

	Require(PathCategories("textures\\actors\\character\\hair.dds") == Characters && PathCategories("textures\\armor\\mail.dds") == Clothing, "Actor paths lost category identity");
	Require(ConsumerCategories(Characters, Clothing | AlphaTestedStatics) == (Characters | AlphaTestedStatics), "Skinned body path required the clothing switch");
	RE::BSGeometry geometry;
	RE::BSLightingShaderMaterialFacegen face;
	face.feature = RE::BSShaderMaterial::Feature::kFaceGen;
	face.diffuseTexture = std::make_shared<RE::NiSourceTexture>();
	face.normalTexture = std::make_shared<RE::NiSourceTexture>();
	geometry.kind.value = RE::BSGeometry::Type::kDynamicTriShape;
	geometry.data.skinInstance = &face;
	geometry.data.shaderProperty->material = &face;
	geometry.data.shaderProperty->flags.value = static_cast<std::uint64_t>(RE::BSShaderProperty::EShaderPropertyFlag::kFace);
	std::uint32_t required = 0;
	Require(!StreamingMaterial(&geometry), "Actor face escaped owner validation");
	Require(StreamingMaterial(&geometry, &required, true) == &face && (required & Characters), "Validated file-backed face was rejected");
	face.tintTexture = face.diffuseTexture;
	Require(SlotCategoriesFor(geometry, face.diffuseTexture.get(), true) == CharacterDetailMaps, "Face tint alias lost its detail-map toggle");
	face.tintTexture.reset();
	face.diffuseRenderTargetSourceIndex = 0;
	Require(!StreamingMaterial(&geometry, &required, true), "Generated face render target entered streaming");
	face.diffuseRenderTargetSourceIndex = -1;
	face.feature = RE::BSShaderMaterial::Feature::kHairTint;
	geometry.data.shaderProperty->flags.value = static_cast<std::uint64_t>(RE::BSShaderProperty::EShaderPropertyFlag::kHairTint);
	geometry.data.alphaProperty = std::make_shared<RE::NiAlphaProperty>();
	geometry.data.alphaProperty->blending = true;
	Require(StreamingMaterial(&geometry, &required, true) && required == Characters, "File-backed blended hair depended on static coverage");
	geometry.data.alphaProperty->controlled = true;
	Require(!StreamingMaterial(&geometry, &required, true), "Animated hair alpha escaped protection");
	geometry.data.alphaProperty.reset();
	face.feature = RE::BSShaderMaterial::Feature::kDefault;
	geometry.data.shaderProperty->flags.value = static_cast<std::uint64_t>(RE::BSShaderProperty::EShaderPropertyFlag::kSkinned);
	Require(StreamingMaterial(&geometry, &required, true) && required == Clothing, "Skinned clothing lost its independent category");
	geometry.data.shaderProperty->flags.value |= static_cast<std::uint64_t>(RE::BSShaderProperty::EShaderPropertyFlag::kEyeReflect);
	Require(!StreamingMaterial(&geometry, &required, true), "Eye sampling escaped protection");
}

int main()
{
	try {
		CheckCharacterCoverage();
		CheckWorldObjectCoverage();
		CheckTextureCoverageControls();
		CheckActorRecordDemand();
		CheckStreamingConflict();
		CheckAuxiliaryCoverage();
		CheckSpecialSampling();
		CheckParallaxCoverage();
		CheckCameraIndependentDemand();
		CheckRecordDemandValidation();
		using namespace StreamingTextures;
		using Flag = RE::BSShaderProperty::EShaderPropertyFlag;
		RE::BSLightingShaderMaterialGlowmap material;
		RE::BSGeometry geometry;
		auto& property = *geometry.data.shaderProperty;
		property.material = &material;
		std::uint32_t categories = UINT32_MAX;
		Require(StreamingMaterial(&geometry, &categories) == &material && categories == 0, "Ordinary static material changed eligibility");
		property.flags.value = static_cast<std::uint64_t>(Flag::kOwnEmit);
		Require(StreamingMaterial(&geometry, &categories) == &material && categories == EmissiveStatics, "Emissive coverage was not independently classified");
		geometry.data.alphaProperty = std::make_shared<RE::NiAlphaProperty>();
		property.flags.value |= static_cast<std::uint64_t>(Flag::kTwoSided);
		Require(StreamingMaterial(&geometry, &categories) == &material && categories == (EmissiveStatics | AlphaTestedStatics), "Combined cutout/emissive material lost a required toggle");
		geometry.data.alphaProperty->blending = true;
		Require(!StreamingMaterial(&geometry, &categories), "Blended transparency entered cutout streaming");
		geometry.data.alphaProperty->blending = false;
		geometry.data.alphaProperty->testing = false;
		Require(StreamingMaterial(&geometry, &categories) && categories == EmissiveStatics, "An inactive alpha property blocked an opaque static");
		geometry.data.alphaProperty->testing = true;
		geometry.data.alphaProperty->controlled = true;
		Require(!StreamingMaterial(&geometry, &categories), "Animated alpha contract entered streaming");
		geometry.data.alphaProperty.reset();
		property.flags.value = 0;
		for (const auto feature : { RE::BSShaderMaterial::Feature::kMultiTexLand,
				 RE::BSShaderMaterial::Feature::kLODLand, RE::BSShaderMaterial::Feature::kLODObjectsHD, RE::BSShaderMaterial::Feature::kFaceGen }) {
			material.feature = feature;
			Require(!StreamingMaterial(&geometry, &categories), "Special, terrain, character or LOD material entered optional coverage");
		}
		material.feature = RE::BSShaderMaterial::Feature::kDefault;
		material.type = RE::BSShaderMaterial::Type::kWater;
		Require(!StreamingMaterial(&geometry, &categories), "Water material entered static streaming");
		material.type = RE::BSShaderMaterial::Type::kLighting;
		for (const auto flag : { Flag::kLODLandscape, Flag::kLODObjects, Flag::kHDLODObjects, Flag::kBillboard, Flag::kParallax,
				 Flag::kMultiTextureLandscape, Flag::kTreeAnim, Flag::kSkinned, Flag::kProjectedUV }) {
			property.flags.value = static_cast<std::uint64_t>(flag);
			Require(!StreamingMaterial(&geometry, &categories), "A protected shader flag escaped optional coverage");
		}
		property.flags.value = 0;
		material.feature = RE::BSShaderMaterial::Feature::kGlowMap;
		material.glowTexture = std::make_shared<RE::NiSourceTexture>();
		Require(StreamingMaterial(&geometry, &categories) && categories == EmissiveStatics, "Static glow material could not classify ordinary slots");
		material.diffuseTexture = material.glowTexture;
		Require(SlotCategoriesFor(geometry, material.diffuseTexture.get()) == GlowMaps, "Glow alias lost glow-map consent");
		material.diffuseTexture.reset();
		geometry.data.skinInstance = &material;
		Require(!StreamingMaterial(&geometry, &categories), "Skinned emissive material entered static streaming");
		geometry.data.skinInstance = nullptr;
		geometry.controlled = true;
		Require(!StreamingMaterial(&geometry, &categories), "Animated geometry entered static streaming");

		geometry.controlled = false;
		material.feature = RE::BSShaderMaterial::Feature::kDefault;
		geometry.kind.value = RE::BSGeometry::Type::kSubIndexTriShape;
		Require(StreamingMaterial(&geometry, &categories) == &material, "Segmented static geometry was incorrectly rejected");
		geometry.kind.value = RE::BSGeometry::Type::kMultiIndexTriShape;
		RE::BSLightingShaderMaterialEnvmap environment;
		environment.feature = RE::BSShaderMaterial::Feature::kEnvironmentMap;
		property.material = &environment;
		Require(StreamingMaterial(&geometry, &categories) == &environment, "A static multi-index environment material blocked ordinary diffuse and normal maps");
		property.material = &material;
		geometry.kind.value = RE::BSGeometry::Type::kTriShape;
		property.flags.value = static_cast<std::uint64_t>(Flag::kAssumeShadowmask);
		Require(StreamingMaterial(&geometry, &categories) == &material, "A shadow-only flag blocked ordinary texture sampling");
		for (const auto flag : { Flag::kRemappableTextures, Flag::kEnvmapLightFade, Flag::kEnvMap, Flag::kVertexAlpha, Flag::kVertexLighting,
				 Flag::kDecal, Flag::kDynamicDecal, Flag::kTwoSided, Flag::kSoftLighting, Flag::kBackLighting }) {
			property.flags.value = static_cast<std::uint64_t>(flag);
			Require(StreamingMaterial(&geometry, &categories) == &material, "Ordinary texture metadata was mistaken for unsupported sampling");
		}
		property.flags.value = static_cast<std::uint64_t>(Flag::kRemappableTextures) | static_cast<std::uint64_t>(Flag::kEnvmapLightFade);
		Require(StreamingMaterial(&geometry, &categories) == &material, "Common remapping and environment fade metadata blocked a static material");
		property.flags.value |= static_cast<std::uint64_t>(Flag::kParallax);
		Require(!StreamingMaterial(&geometry, &categories), "Permitting metadata flags bypassed parallax protection");
		property.flags.value = 0;
		for (const auto type : { RE::BSGeometry::Type::kDynamicTriShape, RE::BSGeometry::Type::kSubIndexLandTriShape,
				 RE::BSGeometry::Type::kMeshLODTriShape, RE::BSGeometry::Type::kLODMultiIndexTriShape }) {
			geometry.kind.value = type;
			Require(!StreamingMaterial(&geometry, &categories), "Dynamic, terrain or LOD geometry entered streaming");
		}
#ifdef DEVBENCH_BRIDGE_ENABLED
		MaterialInspection inspection;
		geometry.kind.value = RE::BSGeometry::Type::kDynamicTriShape;
		Require(!StreamingMaterial(&geometry, &categories, false, nullptr, false, &inspection) && inspection.reason == MaterialRejection::GeometryType && inspection.geometryType == 4,
			"Geometry rejection did not preserve the actual runtime type");
		geometry.kind.value = RE::BSGeometry::Type::kTriShape;
		property.flags.value = static_cast<std::uint64_t>(Flag::kProjectedUV) | static_cast<std::uint64_t>(Flag::kSpecular);
		Require(!StreamingMaterial(&geometry, &categories, false, nullptr, false, &inspection) && inspection.reason == MaterialRejection::ShaderFlags &&
					inspection.disallowedFlags == static_cast<std::uint64_t>(Flag::kProjectedUV) && inspection.materialType == static_cast<std::uint32_t>(material.type),
			"Shader rejection lost the offending bits or material type");
		MaterialDiagnostics observations;
		observations.Observe(inspection, std::string(256, 'x'));
		observations.Observe(inspection, "later sample");
		const auto reason = static_cast<std::size_t>(MaterialRejection::ShaderFlags);
		Require(observations.reasons[reason] == 2 && observations.geometryTypes[3] == 2 && observations.disallowedFlagBits[23] == 2 &&
					observations.geometryNames[reason] == std::string(128, 'x'),
			"Diagnostics were not cumulative, bounded and representative");
		property.flags.value = 0;
		Require(StreamingMaterial(&geometry, &categories, false, nullptr, false, &inspection) && inspection.reason == MaterialRejection::None && inspection.disallowedFlags == 0,
			"Successful inspection retained a previous rejection");
		geometry.data.skinInstance = &material;
		Require(!StreamingMaterial(&geometry, &categories, false, nullptr, false, &inspection) && inspection.reason == MaterialRejection::Skin && inspection.materialType == UINT32_MAX,
			"Early rejection invented unavailable material metadata");
		geometry.data.skinInstance = nullptr;
#else
		geometry.kind.value = RE::BSGeometry::Type::kTriShape;
#endif

		RE::BSLightingShaderMaterialLandscape terrain;
		terrain.feature = RE::BSShaderMaterial::Feature::kMultiTexLandLODBlend;
		geometry.kind.value = RE::BSGeometry::Type::kSubIndexLandTriShape;
		property.material = &terrain;
		terrain.landscapeDiffuseTexture[0] = std::make_shared<RE::NiSourceTexture>();
		terrain.landscapeNormalTexture[4] = std::make_shared<RE::NiSourceTexture>();
		terrain.terrainNoiseTexture = std::make_shared<RE::NiSourceTexture>();
		Require(StreamingMaterial(&geometry, &categories) == &terrain && categories == Terrain, "Near terrain was not independently classified");
		Require(SlotCategoriesFor(geometry, terrain.landscapeDiffuseTexture[0].get()) == 0 &&
					SlotCategoriesFor(geometry, terrain.landscapeNormalTexture[4].get()) == 0 && SlotCategoriesFor(geometry, terrain.terrainNoiseTexture.get()) == TerrainDetailMaps,
			"Terrain layer or detail coverage was incomplete");
		terrain.numLandscapeTextures = 7;
		Require(!StreamingMaterial(&geometry), "An invalid layer count escaped the terrain boundary");
		terrain.numLandscapeTextures = 6;
		terrain.terrainOverlayTexture = terrain.landscapeDiffuseTexture[0];
		Require(SlotCategoriesFor(geometry, terrain.landscapeDiffuseTexture[0].get()) == TerrainDetailMaps, "Terrain overlay alias lost its toggle");
		terrain.terrainOverlayTexture.reset();
		{
			BSLightingShaderMaterialPBRLandscape pbrTerrain;
			pbrTerrain.feature = RE::BSShaderMaterial::Feature::kMultiTexLandLODBlend;
			pbrTerrain.landscapeBaseColorTextures[0] = std::make_shared<RE::NiSourceTexture>();
			pbrTerrain.landscapeNormalTextures[0] = std::make_shared<RE::NiSourceTexture>();
			BSLightingShaderMaterialPBRLandscape::All.Register(&pbrTerrain);
			property.material = &pbrTerrain;
			property.flags.value = static_cast<std::uint64_t>(Flag::kVertexLighting) | static_cast<std::uint64_t>(Flag::kMultiTextureLandscape);
			Require(StreamingMaterial(&geometry, &categories) == &pbrTerrain && categories == Terrain &&
						SlotCategoriesFor(geometry, pbrTerrain.landscapeBaseColorTextures[0].get()) == 0 &&
						SlotCategoriesFor(geometry, pbrTerrain.landscapeNormalTextures[0].get()) == 0,
				"PBR terrain's first layer was read using the vanilla texture layout");
			BSLightingShaderMaterialPBRLandscape::All.lookups = 0;
			MaterialTextureSlots terrainSlots;
			Require(StreamingMaterial(&geometry, &categories, false, &terrainSlots) &&
						terrainSlots.CategoriesFor(pbrTerrain.landscapeBaseColorTextures[0].get()) == 0 &&
						BSLightingShaderMaterialPBRLandscape::All.lookups == 1,
				"Terrain classification repeated registry locking within one evaluation");
			pbrTerrain.numLandscapeTextures = 6;
			for (std::uint32_t layer = 1; layer < 5; ++layer) {
				pbrTerrain.landscapeBaseColorTextures[layer] = globals::game::graphics.defaultTextureBlack;
				pbrTerrain.landscapeNormalTextures[layer] = globals::game::graphics.defaultTextureNormalMap;
				pbrTerrain.landscapeDisplacementTextures[layer] = globals::game::graphics.defaultTextureBlack;
			}
			pbrTerrain.landscapeBaseColorTextures[5] = std::make_shared<RE::NiSourceTexture>();
			pbrTerrain.landscapeNormalTextures[5] = std::make_shared<RE::NiSourceTexture>();
			pbrTerrain.landscapeDisplacementTextures[0] = std::make_shared<RE::NiSourceTexture>();
			pbrTerrain.landscapeRMAOSTextures[5] = std::make_shared<RE::NiSourceTexture>();
			Require(StreamingMaterial(&geometry, &categories) == &pbrTerrain && categories == (Terrain | Parallax) &&
						SlotCategoriesFor(geometry, pbrTerrain.landscapeBaseColorTextures[5].get()) == 0 &&
						SlotCategoriesFor(geometry, pbrTerrain.landscapeNormalTextures[5].get()) == 0 &&
						SlotCategoriesFor(geometry, pbrTerrain.landscapeDisplacementTextures[0].get()) == HeightMaps &&
						SlotCategoriesFor(geometry, pbrTerrain.landscapeRMAOSTextures[5].get()) == MaterialProperties,
				"PBR terrain lost its final layer or auxiliary coverage");
			pbrTerrain.landscapeRMAOSTextures[5] = pbrTerrain.landscapeBaseColorTextures[0];
			Require(SlotCategoriesFor(geometry, pbrTerrain.landscapeBaseColorTextures[0].get()) == MaterialProperties, "PBR terrain property alias lost its toggle");
			pbrTerrain.landscapeRMAOSTextures[5].reset();
			RE::NiSourceTexture::Resource sharedTerrainResource;
			int terrainResourceIdentity;
			sharedTerrainResource.texture = &terrainResourceIdentity;
			pbrTerrain.landscapeDisplacementTextures[0]->rendererTexture = &sharedTerrainResource;
			pbrTerrain.landscapeNormalTextures[5]->rendererTexture = &sharedTerrainResource;
			Require(SlotCategoriesFor(geometry, pbrTerrain.landscapeNormalTextures[5].get()) == HeightMaps, "PBR terrain height alias lost its toggle");
			pbrTerrain.landscapeNormalTextures[5]->rendererTexture = nullptr;
			pbrTerrain.numLandscapeTextures = 7;
			Require(!StreamingMaterial(&geometry), "PBR terrain accepted an out-of-range layer count");
			pbrTerrain.numLandscapeTextures = 6;
			BSLightingShaderMaterialPBRLandscape::All.Unregister(&pbrTerrain);
			Require(!StreamingMaterial(&geometry), "An unregistered PBR landscape was cast as vanilla terrain");
			property.material = &terrain;
			property.flags.value = 0;
		}
		property.flags.value = static_cast<std::uint64_t>(Flag::kLODLandscape);
		Require(!StreamingMaterial(&geometry), "Terrain opt-in admitted LOD");
		property.flags.value = 0;
		Require(PathCategories("textures\\landscape\\dirt.dds", Terrain) == 0 &&
					PathCategories("textures\\landscape\\dirt.dds") == LandscapeStatics,
			"Terrain wrongly required the unrelated landscape-mesh toggle");
		for (const auto* protectedPath : { "textures\\actors\\creature\\a.dds", "textures\\books\\a.dds", "textures\\fonts\\a.dds",
				 "textures\\interface\\a.dds", "textures\\terrain\\a.dds", "textures\\world\\maps\\a.dds" })
			Require(!PathCategories(protectedPath, Terrain), "Expanded coverage bypassed a protected path");
		MenuUI::selected = "overview";
		TextureStreaming terrainControl;
		terrainControl.Configure(true, 2);
		Util::Widgets::clicks = { { "Terrain", false } };
		terrainControl.DrawSettings();
		Require(!terrainControl.state->categories.terrain && terrainControl.state->categories.parallax && terrainControl.state->categories.landscapeStatics, "Terrain UI was not independent");
		Util::Widgets::clicks = { { "Parallax", false } };
		terrainControl.DrawSettings();
		Require(!terrainControl.state->categories.parallax && !terrainControl.state->categories.terrain, "Parallax UI changed terrain consent");
		nlohmann::json parallaxSaved;
		terrainControl.SaveSettings(parallaxSaved);
		TextureStreaming parallaxLoaded;
		parallaxLoaded.LoadSettings(parallaxSaved);
		Require(!parallaxLoaded.state->categories.parallax && !parallaxLoaded.state->categories.terrain, "Saved disabled coverage was overwritten by defaults");
		TextureStreaming feature;
		feature.Configure(true, 2);
		const auto featureEpoch = feature.state->epoch;
		const auto consumerClears = feature.state->records[1].consumers.clears;
		feature.state->categories = { false, false, false, true, true };
		Util::Widgets::clicks = { { "Landscape", true }, { "Cutouts", true }, { "Emissive", true } };
		feature.DrawSettings();
		Require(feature.state->categories == Categories{ true, true, true, true, true } && Util::Widgets::clicks.empty(), "UI did not apply all independent category toggles");
		Require(feature.state->epoch == featureEpoch + 1 && feature.state->frontier.empty() && feature.state->visited.empty() && !feature.state->completeScan &&
					!feature.state->selectionCursor && !feature.state->learningRemaining && feature.state->records[1].consumers.clears == consumerClears + 1,
			"Category change retained stale scans or pending work identity");
		Require(MenuUI::sections.empty() && MenuUI::headings == std::vector<std::string>{ "Texture detail", "Coverage", "Status" },
			"Streaming controls must share one page without feature sub-tabs");
		feature.Configure(true, 3);
		Require(feature.state->categories == Categories{ true, true, true, true, true } && feature.state->epoch == featureEpoch + 2, "Mip control reset categories or retained stale pending work");
		feature.Configure(true, 3, Categories{ true, true, true, true, true });
		Require(feature.state->epoch == featureEpoch + 2, "Unchanged categories invalidated an inventory");
		Util::Widgets::clicks = { { "Emissive", false } };
		feature.DrawSettings();
		Require(feature.state->categories == Categories{ true, true, false, true, true } && feature.state->epoch == featureEpoch + 3, "Narrowing coverage did not invalidate an unfinished reduction");
		nlohmann::json saved;
		feature.SaveSettings(saved);
		TextureStreaming loaded;
		loaded.LoadSettings(saved);
		Require(loaded.state->enabled && loaded.state->maximumDrop == 3 && loaded.state->categories == feature.state->categories, "Saved optional selections were not restored");
		auto invalid = saved;
		invalid["Enabled"] = false;
		invalid["Categories"]["water"] = true;
		loaded.LoadSettings(invalid);
		Require(loaded.state->enabled && loaded.state->categories == feature.state->categories, "Invalid settings partially changed streaming configuration");
		originHookReady = false;
		Util::Widgets::clicks = { { "Emissive", true } };
		loaded.DrawSettings();
		Require(!loaded.state->categories.emissiveStatics && !Util::disabled, "Unavailable UI changed coverage or leaked ImGui disable state");
		loaded.RestoreDefaultSettings();
		Require(!loaded.state->enabled && !loaded.state->requestedEnabled && loaded.state->modes == AutomaticStreamingPreset().modes && loaded.state->maximumDrop == 6 && loaded.state->categories == AutomaticStreamingPreset().categories, "Reset must disable streaming while restoring hardware-specific tuning");
		originHookReady = true;
		saved.erase("Categories");
		feature.LoadSettings(saved);
		Require(feature.state->categories == Categories{}, "Absent saved categories did not use default coverage");
		TextureStreaming master;
		Require(!master.state->enabled && !master.state->requestedEnabled, "New streaming instances must default off");
		for (const bool enabled : { false, true }) {
			auto explicitChoice = nlohmann::json{ { "Enabled", enabled } };
			master.LoadSettings(explicitChoice);
			Require(master.state->enabled == enabled && master.state->requestedEnabled == enabled, "Saved streaming consent must override the default");
		}
		auto missingSwitch = nlohmann::json::object();
		master.LoadSettings(missingSwitch);
		Require(!master.state->enabled && !master.state->requestedEnabled, "An absent streaming switch must use the off default");
		master.Configure(true, 3, std::nullopt, Modes{ false, true }, Options{ 2048, false, 1024 });
		Util::Widgets::clicks = { { "Enabled", false } };
		master.DrawSettingsEnabledControl();
		master.SaveSettings(saved);
		Require(!master.state->enabled && !saved.at("Enabled").get<bool>() && master.state->modes.continuous,
			"Master toggle did not disable streaming while retaining continuous mode");
		TextureStreaming restoredMaster;
		restoredMaster.LoadSettings(saved);
		Require(!restoredMaster.state->enabled && restoredMaster.state->modes.continuous && restoredMaster.state->options.maximumSize == 1024,
			"Disabled master and tuning did not survive reload");
		Util::Widgets::clicks = { { "Enabled", true } };
		restoredMaster.DrawSettingsEnabledControl();
		Require(restoredMaster.state->enabled && restoredMaster.state->modes.continuous && restoredMaster.state->maximumDrop == 3,
			"Re-enabling lost detailed tuning");
		TextureStreaming presetFeature;
		auto presetOptions = Options{};
		presetOptions.maximumSize = 2048;
		presetOptions.excludedPaths = PathExclusions({ "actors/character/face" });
		presetFeature.Configure(false, 2, Categories{}, Modes{}, presetOptions);
		const auto originalPresetSettings = presetFeature.CapturePerformanceCostMeasurementState();
		Require(presetFeature.ApplyPerformancePreset("Performance") && !presetFeature.state->requestedEnabled &&
					presetFeature.state->options.maximumSize == 0 && presetFeature.state->options.excludedPaths == presetOptions.excludedPaths &&
					presetFeature.GetPerformancePresetName() == "Performance",
			"Preset must clear the size cap while preserving the master and exclusions");
		auto manualCap = presetFeature.state->options;
		manualCap.maximumSize = 1024;
		presetFeature.Configure(false, presetFeature.state->maximumDrop, std::nullopt, std::nullopt, manualCap);
		Require(presetFeature.GetPerformancePresetName().empty(), "A manual size cap must clear the preset highlight");
		json savedManualCap;
		presetFeature.SaveSettings(savedManualCap);
		TextureStreaming restoredManualCap;
		restoredManualCap.LoadSettings(savedManualCap);
		Require(restoredManualCap.CapturePerformanceCostMeasurementState() == savedManualCap && restoredManualCap.GetPerformancePresetName().empty(),
			"Loading saved manual settings must retain the size cap without selecting a built-in preset");
		const auto cappedEpoch = presetFeature.state->epoch;
		Require(presetFeature.ApplyPerformancePreset("Performance") && presetFeature.state->options.maximumSize == 0 &&
					presetFeature.state->epoch > cappedEpoch && presetFeature.GetPerformancePresetName() == "Performance",
			"Reapplying a preset must clear a manual cap and invalidate work admitted under it");
		presetFeature.RestorePerformanceToggleState(originalPresetSettings);
		Require(presetFeature.CapturePerformanceCostMeasurementState() == originalPresetSettings, "Preset rollback lost streaming settings");
		auto invalidSnapshot = originalPresetSettings;
		invalidSnapshot["MaximumMipDrop"] = 0;
		bool restorationRejected = false;
		try {
			presetFeature.RestorePerformanceToggleState(invalidSnapshot);
		} catch (const std::invalid_argument&) {
			restorationRejected = true;
		}
		Require(restorationRejected && presetFeature.CapturePerformanceCostMeasurementState() == originalPresetSettings,
			"invalid rollback state must report failure and retain the previous streaming configuration");
		presetFeature.RestoreDefaultSettings();
		Require(presetFeature.GetPerformancePresetName() == "Performance", "Automatic defaults did not resolve conservative hardware");
		for (const bool enabled : { false, true }) {
			presetFeature.Configure(enabled, 2);
			for (const auto name : Util::Hardware::TierNames)
				Require(presetFeature.ApplyPerformancePreset(name) && presetFeature.GetPerformancePresetName() == name &&
							presetFeature.state->requestedEnabled == enabled && presetFeature.state->enabled == enabled,
					"native streaming presets must apply and match independently of the user's master switch");
		}
		TextureStreaming mode;
		Require(!mode.state->enabled && !mode.state->requestedEnabled && mode.state->modes.onPressure && !mode.state->modes.continuous && !mode.state->ReductionRequested(), "Streaming must default off while retaining its pressure trigger");
		nlohmann::json absent = nlohmann::json::object();
		mode.LoadSettings(absent);
		Require(!mode.state->enabled && mode.state->modes.onPressure && !mode.state->modes.continuous && !mode.state->ReductionRequested(), "Missing saved settings must leave streaming off and preserve default triggers");
		absent["Modes"] = SerializeModes(Modes{ false, true });
		mode.LoadSettings(absent);
		Require(!mode.state->enabled && mode.state->modes.continuous && !mode.state->ReductionRequested(), "A saved continuous trigger must not enable an unspecified master switch");
		mode.RestoreDefaultSettings();
		Require(!mode.state->requestedEnabled && mode.state->modes == AutomaticStreamingPreset().modes && !mode.state->ReductionRequested(), "Reset must prepare automatic tuning without enabling streaming");
		mode.Configure(true, 2, std::nullopt, Modes{ true, false });
		mode.state->pressure.conserving = true;
		Require(mode.state->ReductionRequested(), "Default pressure trigger did not activate reductions");
		const auto initialEpoch = mode.state->epoch;
		Util::Widgets::clicks = { { "On pressure", false }, { "Always stream", true } };
		globals::state->developerMode = false;
		MenuUI::selected = "overview";
		mode.DrawSettings();
		Require(mode.state->enabled && mode.state->modes == Modes{ false, true } && mode.state->epoch == initialEpoch + 1,
			"Combined page failed to select independent continuous mode or invalidate pending work");
		mode.state->pressure.conserving = false;
		Require(mode.state->ReductionRequested(), "Continuous mode depended on real pressure");
		mode.DrawSettings();
		Require(mode.state->ReductionRequested(), "Redrawing the combined page cleared continuous mode");
		mode.SaveSettings(saved);
		TextureStreaming continuous;
		continuous.LoadSettings(saved);
		Require(continuous.state->modes == Modes{ false, true } && continuous.state->ReductionRequested(), "Continuous mode did not survive saving/reloading");
		Util::Widgets::clicks = { { "Always stream", false } };
		MenuUI::selected = "overview";
		mode.DrawSettings();
		mode.state->pressure.conserving = true;
		Require(mode.state->enabled && !mode.state->ReductionRequested(), "Turning both triggers off retained distance reductions or disabled the independent cap");
		mode.Configure(true, 2);
		Require(mode.state->modes == Modes{ false, false } && !mode.state->ReductionRequested(), "Master enable changed trigger preferences");
		mode.Configure(false, 2);
		Require(!mode.state->requestedEnabled && mode.state->modes == Modes{ false, false }, "Master disable changed trigger preferences");
		mode.LoadSettings(saved = { { "Enabled", false } });
		Require(!mode.state->enabled, "An explicit disabled older preset was silently enabled");
		mode.LoadSettings(saved = nlohmann::json::object());
		Require(mode.state->modes == Modes{}, "Missing saved settings did not use the default triggers");
		mode.state->pressure.conserving = false;
		mode.Configure(true, 2, std::nullopt, Modes{ false, true });
		originHookReady = false;
		Util::Widgets::clicks = { { "Always stream", false } };
		MenuUI::selected = "overview";
		mode.DrawSettings();
		Require(mode.state->modes.continuous && !Util::disabled, "Unavailable streaming controls changed modes or leaked disabled state");
		originHookReady = true;
		mode.Configure(true, 2, std::nullopt, std::nullopt, Options{ 2048, false, 1024 });
		mode.SaveSettings(saved);
		Require(saved.at("Options") == SerializeOptions(Options{ 2048, false, 1024 }), "New options were not saved");
		continuous.LoadSettings(saved);
		Require(continuous.state->options == mode.state->options, "New options were not loaded");
		const auto revision = mode.state->epoch;
		auto invalidOptions = saved;
		invalidOptions["Options"]["maximumSize"] = 1536;
		mode.LoadSettings(invalidOptions);
		Require(mode.state->epoch == revision && mode.state->options.maximumSize == 1024, "Invalid cap partially mutated configuration");
		auto capacityOptions = mode.state->options;
		capacityOptions.ramCacheMiB = 3986;
		capacityOptions.maximumReducedTextures = 4096;
		mode.Configure(true, 2, std::nullopt, std::nullopt, capacityOptions);
		Require(mode.state->epoch == revision && mode.state->reader.cacheLimit == 3986 * Policy::MiB,
			"Capacity-only changes cancelled pending work or failed to update the reader cache");
		mode.SaveSettings(saved);
		continuous.LoadSettings(saved);
		Require(continuous.state->options == capacityOptions && continuous.state->reader.cacheLimit == 3986 * Policy::MiB,
			"Capacity controls did not survive saving and reloading");
		invalidOptions = saved;
		invalidOptions["Options"]["maximumReducedTextures"] = 16385;
		mode.LoadSettings(invalidOptions);
		Require(mode.state->options == capacityOptions && mode.state->epoch == revision,
			"Invalid admission settings partially mutated configuration");
		mode.RestoreDefaultSettings();
		Require(mode.state->options == AutomaticStreamingPreset().options, "Defaults retained reserve, remembered toggle or size cap");
		mode.Configure(true, 2);
		const auto restorationRevision = mode.state->epoch;
		Util::Widgets::clicks = { { "Retry restores when memory frees", false }, { "Urgent detail reserve allowance", false }, { "Adaptive restored detail hold", false } };
		mode.DrawSettings();
		Require(!mode.state->options.retryOnHeadroom && !mode.state->options.urgentRestores && !mode.state->options.adaptiveRestoreHold &&
					mode.state->epoch > restorationRevision,
			"Restoration policy UI failed to apply settings and invalidate old preparations");
		mode.SaveSettings(saved);
		continuous.LoadSettings(saved);
		Require(continuous.state->options == mode.state->options, "Restoration policy switches did not survive saved configuration");
		mode.RestoreDefaultSettings();
		mode.SaveSettings(saved);
		auto badModes = saved;
		badModes["Modes"]["continuous"] = 1;
		mode.LoadSettings(badModes);
		Require(mode.state->modes == AutomaticStreamingPreset().modes, "Malformed saved modes partially mutated state");
		for (const auto& value : { nlohmann::json(nullptr), nlohmann::json::object(), nlohmann::json{ { "onPressure", true }, { "continuous", 1 } },
				 nlohmann::json{ { "onPressure", true }, { "continuous", false }, { "unknown", true } } }) {
			bool rejected = false;
			try {
				(void)ParseModes(value);
			} catch (const std::invalid_argument&) {
				rejected = true;
			}
			Require(rejected, "Malformed modes escaped boundary validation");
		}
		bool rejected = false;
		try {
			mode.Configure(false, 2, std::nullopt, Modes{});
		} catch (const std::invalid_argument&) {
			rejected = true;
		}
		Require(!rejected && !mode.state->enabled && mode.state->modes == Modes{}, "Disabled master failed to retain trigger preferences");
		mode.Configure(true, 2);
#ifdef DEVBENCH_BRIDGE_ENABLED
		Require(!ParseDebugForceStreaming({ { "action", "texture_streaming" } }), "Omitted legacy alias mutated modes");
		Require(ParseDebugForceStreaming({ { "action", "texture_streaming" }, { "debugForceStreaming", true } }) == true, "Legacy alias lost its boolean");
		mode.SetDebugForceStreaming(true);
		Require(mode.state->modes.continuous && mode.state->ReductionRequested(), "Legacy alias did not select continuous mode");
		mode.SaveSettings(saved);
		continuous.LoadSettings(saved);
		Require(continuous.state->modes.continuous, "Legacy alias diverged from normal saved continuous mode");
		mode.Configure(false, 2);
		rejected = false;
		try {
			mode.SetDebugForceStreaming(true);
		} catch (const std::invalid_argument&) {
			rejected = true;
		}
		Require(rejected && !mode.state->enabled, "Disabled streaming admitted a legacy continuous request");
#endif
		mode.Configure(true, 2);
		MenuUI::selected = "overview";
		Util::Widgets::sliderEdits = { { "Keep free", INT_MAX }, { "Maximum mip levels removed", INT_MAX },
			{ "Restoration RAM cache", INT_MAX }, { "Reduced texture admission limit", INT_MAX } };
		mode.DrawSettings();
		Require(mode.state->options.reserveMiB == Util::TextureMemoryPolicy::MaximumReserveMiB && mode.state->maximumDrop == Policy::MaximumDrop,
			"Out-of-range menu input bypassed maximum bounds");
		Require(mode.state->options.ramCacheMiB == Policy::MaximumRestorationCacheMiB &&
					mode.state->options.maximumReducedTextures == Policy::MaximumReducedTextures,
			"Capacity sliders escaped maximum bounds");
		Util::Widgets::sliderEdits = { { "Keep free", INT_MIN }, { "Maximum mip levels removed", INT_MIN },
			{ "Restoration RAM cache", INT_MIN }, { "Reduced texture admission limit", INT_MIN } };
		mode.DrawSettings();
		Require(mode.state->options.reserveMiB == Util::TextureMemoryPolicy::ReserveStepMiB && mode.state->maximumDrop == 1,
			"Out-of-range menu input bypassed minimum bounds");
		Require(mode.state->options.ramCacheMiB == 0 && mode.state->reader.cacheLimit == 0 &&
					mode.state->options.maximumReducedTextures == Policy::MinimumReducedTextures,
			"Capacity sliders escaped minimum bounds");
		for (int index = 0; index < 5; ++index) {
			Util::Widgets::comboEdits = { { "Minimum distance size", index }, { "Maximum size", index < 2 ? index + 1 : 0 } };
			mode.DrawSettings();
			Require(mode.state->options.minimumSize == (256u << index) &&
						mode.state->options.maximumSize == (index < 2 ? 256u << index : 0u),
				"Minimum-size or 256/512 maximum-size choices mapped to the wrong value");
		}
		std::cout << "PASS: static material protection, terrain slots, combined page controls, independent triggers, persistence and pending-work invalidation\n";
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
