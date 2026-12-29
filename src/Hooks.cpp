#include "Hooks.h"
#include "Diagnostics/EngineUpdateSampler.h"
#include "Diagnostics/ThreadCpuSnapshotRuntime.h"
#include "Features/ReverseZ.h"
#include "Features/Skin.h"
#if defined(DEVBENCH_BRIDGE_ENABLED) && defined(NVPERF_ENABLED)
#	include "Diagnostics/NvPerf.h"
#endif
#include "Api/AcceptedDrawService.h"
#include "Deferred.h"
#include "EngineFixes/VRAlphaPassListFix.h"
#include "EngineFixes/VRAlphaSort.h"
#include "EngineFixes/VRRigidMotionHistory.h"
#include "EngineFixes/VRShadowBatch.h"
#include "EngineFixes/VRShadowBatchPolicy.h"
#include "Features/TerrainSeams.h"
#include "Features/TerrainTessellation.h"

#include "Utils/CharacterCategoryAuthoring.h"

#include "ShaderTools/BSShader.h"
#include "ShaderTools/BSShaderHooks.h"
#include "Utils/D3DContextProtection.h"
#include "Utils/ExternalEmittance.h"
#include "Utils/GraphicsDriverInfo.h"
#include "Utils/HardwareProfile.h"
#include "Utils/NvidiaBindingWorkaround.h"
#include "Utils/TracyVRFrameTiming.h"
#include "Utils/VRLoadingMenuClear.h"
#include "Utils/VanityCamera.h"

#include "Feature.h"
#include "Features/DetailMaps.h"
#include "Features/FurShells.h"
#include "Features/GrassLighting.h"
#include "Features/SnowCover.h"
#include "Globals.h"
#include "GpuPass.h"
#include "Menu.h"
#include "RE/B/BSLightingShaderMaterialEnvmap.h"
#include "RE/B/BSLightingShaderMaterialEye.h"
#include "RE/B/BSLightingShaderMaterialMultiLayerParallax.h"
#ifdef DEVBENCH_BRIDGE_ENABLED
#	include "RenderMap/D3DContextHooks.h"
#	include "RenderMap/Runtime.h"
#	include "RenderMap/ShaderBytecodeCatalogue.h"
#	include "Utils/CryptoHash.h"
#	include "Utils/D3DShaderCreationObservation.h"
#	include "Utils/D3DPrivateDataLifetime.h"
#endif
#include "ShaderCache.h"
#include "State.h"
#include "TruePBR.h"
#include "Util.h"
#include "Utils/ShaderDescriptor.h"
#include <detours/detours.h>
#include <utility>

#ifdef DEVBENCH_BRIDGE_ENABLED
#	include "Diagnostics/D3DTextureLifetimeTracker.h"
#	include "Diagnostics/EngineStutterMonitor.h"
#	include "Diagnostics/GpuCrashDiagnostics.h"
#	include "Diagnostics/AssetLoadHooks.h"
#	include "Features/Upscaling/VRRenderScaleDevBenchBridge.h"
#endif

#include "Features/AdaptiveBrightness.h"
#include "Features/DynamicCubemaps.h"
#include "Features/GrassOptimizations.h"
#include "Features/GrassOptimizations/GrassBucketRenderer.h"
#include "Features/GrassOptimizations/GrassDrawState.h"
#include "Features/GrassPlacement.h"
#include "Features/InteriorSun.h"
#include "Features/LightLimitFix.h"
#include "Features/LightLimitFix/ShadowCulling.h"
#include "Features/PerformanceOverlay.h"
#include "Features/ScreenshotFeature.h"
#include "Features/TerrainBlending.h"
#include "Features/TerrainHelper.h"
#include "Features/TerrainVariation.h"
#include "Features/UnifiedWater.h"
#include "Features/Upscaling.h"
#include "Features/Upscaling/NeuralRendering/ExposureCapture.h"
#include "Features/VR.h"
#include "Features/VolumetricLighting.h"

#include "ShaderTools/BSShaderHooks.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <exception>
#ifdef DEVBENCH_BRIDGE_ENABLED
#	include <bit>
#endif
#include <cstring>
#include <d3d11_1.h>
#include <intrin.h>
#ifdef DEVBENCH_BRIDGE_ENABLED
#	include <span>
#	include <vector>
#endif
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <windows.h>
#include <winrt/base.h>

#ifdef DEVBENCH_BRIDGE_ENABLED
namespace
{
	void AppendMaterialTextureBinding(
		CSX::RenderMap::MaterialStateObservationInput& a_material,
		CSX::RenderMap::MaterialTextureRole a_role,
		std::uint32_t a_bindingIndex,
		RE::NiSourceTexture* a_texture) noexcept
	{
		if (!a_texture)
			return;
		if (a_material.textureBindingCount >= CSX::RenderMap::kMaximumMaterialTextureBindings) {
			a_material.textureBindingsTruncated = true;
			return;
		}
		auto& binding = a_material.textureBindings[a_material.textureBindingCount++];
		binding.role = a_role;
		binding.bindingIndex = a_bindingIndex;
		binding.niSourceTexture = reinterpret_cast<std::uintptr_t>(a_texture);
		if (a_texture->name.c_str())
			binding.path = a_texture->name.c_str();
		if (a_texture->rendererTexture && a_texture->rendererTexture->texture) {
			binding.resource = CSX::RenderMap::DescribeResource(REX::W32::AsReal(a_texture->rendererTexture->texture));
		}
	}

	void PopulateMaterialTextureBindings(
		RE::BSShaderMaterial* a_material,
		CSX::RenderMap::MaterialStateObservationInput& a_observation) noexcept
	{
		if (!a_material)
			return;
		switch (a_material->GetType()) {
		case RE::BSShaderMaterial::Type::kLighting:
			{
				auto* lighting = static_cast<RE::BSLightingShaderMaterialBase*>(a_material);
				std::array<RE::NiSourceTexture*, 64> textures{};
				const auto textureCount = lighting->GetTextures(textures.data());
				const auto retainedCount = std::min<std::size_t>(textureCount, textures.size());
				for (std::size_t index = 0; index < retainedCount; ++index) {
					AppendMaterialTextureBinding(
						a_observation,
						CSX::RenderMap::MaterialTextureRole::kRuntimeMaterialList,
						static_cast<std::uint32_t>(index),
						textures[index]);
				}
				if (textureCount > textures.size())
					a_observation.textureBindingsTruncated = true;
				break;
			}
		case RE::BSShaderMaterial::Type::kEffect:
			{
				auto* effect = static_cast<RE::BSEffectShaderMaterial*>(a_material);
				AppendMaterialTextureBinding(a_observation, CSX::RenderMap::MaterialTextureRole::kEffectSource, 0, effect->sourceTexture.get());
				AppendMaterialTextureBinding(a_observation, CSX::RenderMap::MaterialTextureRole::kEffectGreyscale, 1, effect->greyscaleTexture.get());
				break;
			}
		case RE::BSShaderMaterial::Type::kWater:
			{
				auto* water = static_cast<RE::BSWaterShaderMaterial*>(a_material);
				AppendMaterialTextureBinding(a_observation, CSX::RenderMap::MaterialTextureRole::kWaterStaticReflection, 0, water->staticReflectionTexture.get());
				AppendMaterialTextureBinding(a_observation, CSX::RenderMap::MaterialTextureRole::kWaterNormal1, 1, water->normalTexture1.get());
				AppendMaterialTextureBinding(a_observation, CSX::RenderMap::MaterialTextureRole::kWaterNormal2, 2, water->normalTexture2.get());
				AppendMaterialTextureBinding(a_observation, CSX::RenderMap::MaterialTextureRole::kWaterNormal3, 3, water->normalTexture3.get());
				AppendMaterialTextureBinding(a_observation, CSX::RenderMap::MaterialTextureRole::kWaterNormal4, 4, water->normalTexture4.get());
				break;
			}
		default:
			break;
		}
	}

	CSX::RenderMap::GeometryBoundary BuildRenderMapGeometryBoundary(
		RE::BSShader* a_shader,
		RE::BSRenderPass* a_pass,
		std::uint32_t a_renderFlags,
		RE::BSShader::Type a_shaderType) noexcept
	{
		CSX::RenderMap::GeometryBoundary boundary{
			.shader = reinterpret_cast<std::uintptr_t>(a_shader),
			.renderPass = reinterpret_cast<std::uintptr_t>(a_pass),
			.geometry = reinterpret_cast<std::uintptr_t>(a_pass ? a_pass->geometry : nullptr),
			.shaderType = static_cast<std::uint32_t>(a_shaderType),
			.passEnum = a_pass ? a_pass->passEnum : 0,
			.renderFlags = a_renderFlags,
		};
		if (!a_pass || !a_pass->geometry)
			return boundary;

		auto* geometry = a_pass->geometry;
		if (auto* reference = geometry->GetUserData()) {
			boundary.sceneObject.reference = reinterpret_cast<std::uintptr_t>(reference);
			boundary.sceneObject.referenceFormId = reference->GetFormID();
			boundary.sceneObject.referenceFormDynamic = reference->IsDynamicForm();
			if (const auto* name = reference->GetName())
				boundary.sceneObject.referenceName = name;
			if (auto* base = reference->GetBaseObject()) {
				boundary.sceneObject.baseFormId = base->GetFormID();
				boundary.sceneObject.baseFormDynamic = base->IsDynamicForm();
				if (const auto* name = base->GetName())
					boundary.sceneObject.baseFormName = name;
			}
		}

		auto& geometryObservation = boundary.geometryObservation;
		geometryObservation.geometry = reinterpret_cast<std::uintptr_t>(geometry);
		if (const auto* rtti = geometry->GetRTTI(); rtti && rtti->GetName())
			geometryObservation.runtimeTypeName = rtti->GetName();
		if (geometry->name.c_str())
			geometryObservation.name = geometry->name.c_str();
		geometryObservation.geometryType = geometry->GetType().underlying();
		const auto& runtimeData = geometry->GetGeometryRuntimeData();
		geometryObservation.vertexDescriptor = std::bit_cast<std::uint64_t>(runtimeData.vertexDesc);
		std::size_t transformIndex = 0;
		for (const auto& row : geometry->world.rotate.entry) {
			for (const auto value : row)
				geometryObservation.worldTransform[transformIndex++] = value;
		}
		geometryObservation.worldTransform[9] = geometry->world.translate.x;
		geometryObservation.worldTransform[10] = geometry->world.translate.y;
		geometryObservation.worldTransform[11] = geometry->world.translate.z;
		geometryObservation.worldTransform[12] = geometry->world.scale;
		geometryObservation.worldTransformAvailable = true;
		geometryObservation.worldBound = {
			geometry->worldBound.center.x,
			geometry->worldBound.center.y,
			geometry->worldBound.center.z,
			geometry->worldBound.radius,
		};
		geometryObservation.worldBoundAvailable = true;

		if (auto* property = runtimeData.shaderProperty.get()) {
			auto& materialState = boundary.materialState;
			materialState.shaderProperty = reinterpret_cast<std::uintptr_t>(property);
			materialState.shaderPropertyAvailable = true;
			if (const auto* rtti = property->GetRTTI(); rtti && rtti->GetName())
				materialState.shaderPropertyRuntimeTypeName = rtti->GetName();
			materialState.shaderPropertyFlags = property->flags.underlying();
			materialState.alpha = property->alpha;
			materialState.engineMaterialType = static_cast<std::uint32_t>(property->GetMaterialType());
			if (auto* material = property->GetBaseMaterial()) {
				materialState.material = reinterpret_cast<std::uintptr_t>(material);
				materialState.materialAvailable = true;
				materialState.materialType = static_cast<std::uint32_t>(material->GetType());
				materialState.feature = static_cast<std::uint32_t>(material->GetFeature());
				materialState.hashKey = material->hashKey;
				PopulateMaterialTextureBindings(material, materialState);
			}
		}
		return boundary;
	}

	using ShaderBytecodeRecord = CSX::RenderMap::ShaderBytecodeCatalogue::Record;

	std::shared_ptr<CSX::RenderMap::ShaderBytecodeCatalogue> GetShaderBytecodeStore()
	{
		static auto store = std::make_shared<CSX::RenderMap::ShaderBytecodeCatalogue>();
		return store;
	}

	constexpr GUID kShaderMetadataLifetimeGuid{
		0xd075a19e, 0x62e8, 0x4a50, { 0xab, 0x91, 0x34, 0xda, 0xf2, 0x65, 0x80, 0x11 }
	};

	std::string_view BoundedShaderString(const char* a_value) noexcept
	{
		if (!a_value)
			return {};
		std::size_t length = 0;
		while (length < 1024 && a_value[length] != '\0')
			++length;
		return { a_value, length };
	}

	std::string_view EffectiveShaderCompileSourceName(const RE::BSShader* a_shader) noexcept
	{
		if (!a_shader)
			return {};
		if (a_shader->shaderType.get() == RE::BSShader::Type::ImageSpace) {
			return BoundedShaderString(
				static_cast<const RE::BSImagespaceShader*>(a_shader)->originalShaderName);
		}
		return BoundedShaderString(a_shader->fxpFilename);
	}

	bool ComputeSha256Hex(
		const void* a_data,
		size_t a_size,
		std::array<char, CSX::RenderMap::kSha256HexLength + 1>& a_result)
	{
		if (!a_data)
			return false;
		const auto digest = Util::CryptoHash::ToHex(Util::CryptoHash::Sha256Bytes(
			std::span(static_cast<const std::byte*>(a_data), a_size)));
		std::copy(digest.begin(), digest.end(), a_result.begin());
		a_result.back() = '\0';
		return true;
	}

	struct BoundStageSelection
	{
		std::uintptr_t wrapper{ 0 };
		std::uintptr_t d3dObject{ 0 };
		std::uint32_t wrapperDescriptor{ 0 };
		CSX::RenderMap::ShaderSelectionRoute route{ CSX::RenderMap::ShaderSelectionRoute::kUnknown };
	};

	struct TechniqueSelectionContext
	{
		BoundStageSelection vertex;
		BoundStageSelection pixel;
	};

	thread_local TechniqueSelectionContext* g_techniqueSelectionContext = nullptr;

	class TechniqueSelectionGuard
	{
	public:
		explicit TechniqueSelectionGuard(TechniqueSelectionContext* a_context) noexcept :
			previous(g_techniqueSelectionContext)
		{
			if (a_context) {
				active = true;
				g_techniqueSelectionContext = a_context;
			}
		}
		~TechniqueSelectionGuard()
		{
			if (active)
				g_techniqueSelectionContext = previous;
		}
		TechniqueSelectionGuard(const TechniqueSelectionGuard&) = delete;
		TechniqueSelectionGuard& operator=(const TechniqueSelectionGuard&) = delete;

	private:
		TechniqueSelectionContext* previous{ nullptr };
		bool active{ false };
	};

	template <class T>
	void CaptureStageSelection(
		T* a_wrapper,
		CSX::RenderMap::ShaderStage a_stage,
		CSX::RenderMap::ShaderSelectionRoute a_route) noexcept
	{
		if (!g_techniqueSelectionContext)
			return;
		auto& selected = a_stage == CSX::RenderMap::ShaderStage::kPixel ?
		                     g_techniqueSelectionContext->pixel :
		                     g_techniqueSelectionContext->vertex;
		selected = {
			.wrapper = reinterpret_cast<std::uintptr_t>(a_wrapper),
			.d3dObject = reinterpret_cast<std::uintptr_t>(a_wrapper ? a_wrapper->shader : nullptr),
			.wrapperDescriptor = a_wrapper ? a_wrapper->id : 0,
			.route = a_route,
		};
	}

	bool GetShaderBytecodeIdentity(
		void* a_shader,
		std::uint64_t& a_size,
		std::array<char, CSX::RenderMap::kSha256HexLength + 1>& a_sha256) noexcept
	{
		try {
			return GetShaderBytecodeStore()->ReadIdentity(a_shader, a_size, a_sha256);
		} catch (...) {
			CSX::RenderMap::RecordShaderMetadataFailure();
			a_size = 0;
			a_sha256 = {};
			return false;
		}
	}
}
#else
std::unordered_map<void*, std::pair<std::unique_ptr<uint8_t[]>, size_t>> ShaderBytecodeMap;
#endif

namespace
{
	std::shared_mutex g_renderTargetRecreationMutex;

	void InitializeGraphicsAdapterInfoOnce(ID3D11Device* a_device)
	{
		static std::once_flag initialized;
		std::call_once(initialized, [a_device]() {
			winrt::com_ptr<IDXGIDevice> dxgiDevice;
			const auto deviceResult = a_device ? a_device->QueryInterface(IID_PPV_ARGS(dxgiDevice.put())) : E_POINTER;
			if (FAILED(deviceResult)) {
				logger::info("[GPU] Adapter information unavailable: DXGI device query failed (0x{:08X}).", static_cast<uint32_t>(deviceResult));
				return;
			}

			winrt::com_ptr<IDXGIAdapter> adapter;
			const auto adapterResult = dxgiDevice->GetAdapter(adapter.put());
			if (FAILED(adapterResult)) {
				logger::info("[GPU] Adapter information unavailable: adapter query failed (0x{:08X}).", static_cast<uint32_t>(adapterResult));
				return;
			}

			DXGI_ADAPTER_DESC description{};
			const auto descriptionResult = adapter->GetDesc(&description);
			if (FAILED(descriptionResult)) {
				logger::info("[GPU] Adapter information unavailable: description query failed (0x{:08X}).", static_cast<uint32_t>(descriptionResult));
				return;
			}

			if (std::find(std::begin(description.Description), std::end(description.Description), L'\0') == std::end(description.Description)) {
				logger::info("[GPU] Adapter information unavailable: unterminated adapter name.");
				return;
			}

			// UI identity comes from the renderer even when optional backends or logging are disabled.
			globals::state->SetAdapterDescription(description.Description);
			Util::Hardware::InitializeGraphics(description, a_device);
			if (!spdlog::should_log(spdlog::level::info))
				return;

			logger::info("[GPU] {} (vendor=0x{:04X}, device=0x{:04X}, dedicated VRAM={} MiB).",
				globals::state->adapterDescription,
				description.VendorId,
				description.DeviceId,
				description.DedicatedVideoMemory / (1024u * 1024u));

			LARGE_INTEGER driverVersion{};
			// DXGI accepts IDXGIDevice for the Windows driver version, not D3D11 interfaces.
			const auto driverResult = adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &driverVersion);
			if (SUCCEEDED(driverResult)) {
				const auto high = static_cast<uint32_t>(driverVersion.HighPart);
				const auto low = driverVersion.LowPart;
				logger::info("[GPU] Windows driver version: {}.{}.{}.{}.",
					HIWORD(high), LOWORD(high), HIWORD(low), LOWORD(low));
			} else {
				logger::info("[GPU] Windows driver version unavailable: DXGI query failed (0x{:08X}).", static_cast<uint32_t>(driverResult));
			}
			const auto publicDriver = Util::QueryGraphicsDriverVersion(description,
				SUCCEEDED(driverResult) ? std::optional<std::uint32_t>(driverVersion.LowPart) : std::nullopt);
			if (!publicDriver.vendor.empty()) {
				if (!publicDriver.version.empty())
					logger::info("[GPU] {} driver version: {}.", publicDriver.vendor, publicDriver.version);
				else
					logger::info("[GPU] {} driver version unavailable: {}.", publicDriver.vendor, publicDriver.error);
			}
		});
	}

	bool UseNativeWaterShaders(const RE::BSShader& shader)
	{
		return shader.shaderType.get() == RE::BSShader::Type::Water &&
		       globals::features::unifiedWater.RequiresVanillaWaterShaders() && !globals::features::reverseZ.IsActive();
	}
}

#ifdef DEVBENCH_BRIDGE_ENABLED
void RegisterShaderBytecode(
	CSX::RenderMap::ShaderStage a_stage,
	ID3D11DeviceChild* Shader,
	const void* Bytecode,
	size_t BytecodeLength)
{
	const auto store = GetShaderBytecodeStore();
	auto retireIdentity = CSX::RenderMap::GetRuntime().MakeStageShaderRetirementCallback(
		a_stage, reinterpret_cast<std::uintptr_t>(Shader));
	const std::weak_ptr<CSX::RenderMap::ShaderBytecodeCatalogue> weakStore = store;
	const auto attached = Util::AttachD3DPrivateDataLifetime(
		*Shader, kShaderMetadataLifetimeGuid,
		[weakStore, Shader, retireIdentity = std::move(retireIdentity)]() noexcept {
			try {
				if (const auto liveStore = weakStore.lock())
					liveStore->Retire(Shader);
			} catch (...) {
				CSX::RenderMap::RecordShaderMetadataFailure();
			}
			retireIdentity();
		});
	if (FAILED(attached)) {
		CSX::RenderMap::RecordShaderMetadataFailure();
		return;
	}
	ShaderBytecodeRecord record;
	record.bytecodeSize = BytecodeLength;
	record.hashAvailable = ComputeSha256Hex(Bytecode, BytecodeLength, record.sha256);
	CSX::RenderMap::GetRuntime().RegisterCreatedStageShader(
		a_stage, reinterpret_cast<std::uintptr_t>(Shader), BytecodeLength,
		record.hashAvailable ? std::string_view(record.sha256.data()) : std::string_view{});
	const auto admission = store->Store(Shader, std::move(record), Bytecode, BytecodeLength,
		globals::shaderCache && globals::shaderCache->IsDump());
	if (admission != CSX::RenderMap::ShaderBytecodeCatalogue::Admission::kStored)
		CSX::RenderMap::RecordShaderMetadataFailure();
}

std::vector<std::uint8_t> GetShaderBytecode(void* Shader) noexcept
{
	try {
		return GetShaderBytecodeStore()->ReadBytes(Shader);
	} catch (...) {
		CSX::RenderMap::RecordShaderMetadataFailure();
		return {};
	}
}
#else
void RegisterShaderBytecode(void* Shader, const void* Bytecode, size_t BytecodeLength)
{
	auto codeCopy = std::make_unique<uint8_t[]>(BytecodeLength);
	memcpy(codeCopy.get(), Bytecode, BytecodeLength);
	logger::debug(fmt::runtime("Saving shader at index {:x} with {} bytes:\t{:x}"), (std::uintptr_t)Shader, BytecodeLength, (std::uintptr_t)Bytecode);
	ShaderBytecodeMap.emplace(Shader, std::make_pair(std::move(codeCopy), BytecodeLength));
}

const std::pair<std::unique_ptr<uint8_t[]>, size_t>& GetShaderBytecode(void* Shader)
{
	logger::debug(fmt::runtime("Loading shader at index {:x}"), (std::uintptr_t)Shader);
	return ShaderBytecodeMap.at(Shader);
}
#endif

namespace
{
	enum class InputHookSafeguardReason : uint32_t
	{
		kSwallow = 1u << 0,
		kInvalidHead = 1u << 1,
		kProcessInputEventsException = 1u << 2,
		kGetDeviceException = 1u << 3,
		kMouseWheelReadException = 1u << 4
	};

	const char* ToString(InputHookSafeguardReason a_reason)
	{
		switch (a_reason) {
		case InputHookSafeguardReason::kSwallow:
			return "swallow";
		case InputHookSafeguardReason::kInvalidHead:
			return "invalid_head";
		case InputHookSafeguardReason::kProcessInputEventsException:
			return "process_input_events_exception";
		case InputHookSafeguardReason::kGetDeviceException:
			return "get_device_exception";
		case InputHookSafeguardReason::kMouseWheelReadException:
			return "mouse_wheel_read_exception";
		default:
			return "unknown";
		}
	}

	const char* BoolText(bool a_value)
	{
		return a_value ? "yes" : "no";
	}

	constexpr double kCSFrameIntervalSpikeThresholdMs = 12.0;
	constexpr double kCSFrameIntervalSevereThresholdMs = 18.0;
	constexpr double kCSFrameHookPhaseDiagThresholdUs = 500.0;
	constexpr double kCSFrameHookPhaseDiagSevereThresholdUs = 3000.0;
	constexpr bool kCSFrameDiagnosticsEnabled = false;

	uint64_t ReadFrameDiagCounterTicks()
	{
		LARGE_INTEGER counter{};
		QueryPerformanceCounter(&counter);
		return static_cast<uint64_t>(counter.QuadPart);
	}

	double ConvertFrameDiagTicksToMilliseconds(uint64_t a_ticks)
	{
		static const uint64_t frequency = []() {
			LARGE_INTEGER counterFrequency{};
			QueryPerformanceFrequency(&counterFrequency);
			return static_cast<uint64_t>(std::max<LONGLONG>(counterFrequency.QuadPart, 1));
		}();
		return static_cast<double>(a_ticks) * 1000.0 / static_cast<double>(frequency);
	}

	double ConvertFrameDiagTicksToMicroseconds(uint64_t a_ticks)
	{
		return ConvertFrameDiagTicksToMilliseconds(a_ticks) * 1000.0;
	}

	uint64_t ConvertFrameDiagMicrosecondsToTicks(double a_microseconds)
	{
		static const uint64_t frequency = []() {
			LARGE_INTEGER counterFrequency{};
			QueryPerformanceFrequency(&counterFrequency);
			return static_cast<uint64_t>(std::max<LONGLONG>(counterFrequency.QuadPart, 1));
		}();
		return static_cast<uint64_t>(
			std::max(
				1.0,
				a_microseconds * static_cast<double>(frequency) / 1000000.0));
	}

	std::string FormatFrameDiagMenus()
	{
		auto* ui = globals::game::ui;
		if (!ui)
			return "none";

		static constexpr std::array<std::string_view, 12> kMenuNames{ {
			"Main Menu",
			"Loading Menu",
			"MapMenu",
			"Journal Menu",
			"StatsMenu",
			"InventoryMenu",
			"MagicMenu",
			"TweenMenu",
			"Dialogue Menu",
			"BarterMenu",
			"ContainerMenu",
			"Crafting Menu",
		} };

		std::string result;
		for (const auto menuName : kMenuNames) {
			if (!ui->IsMenuOpen(menuName.data()))
				continue;

			if (!result.empty())
				result += "|";
			result += menuName;
		}

		return result.empty() ? "none" : result;
	}

	enum class CSFrameHookPhase : size_t
	{
		SetDirtyStatesTotal,
		SetDirtyStatesOriginal,
		TerrainOnSetDirtyStates,
		StateDraw,
		BeginTechniqueTotal,
		BeginTechniqueTerrainOnBegin,
		BeginTechniqueModifyShaderLookup,
		BeginTechniqueOriginal,
		BeginTechniqueShaderCacheLookup,
		BeginTechniqueBindCustomShader,
		Count
	};

	struct CSFrameHookPhaseStats
	{
		uint64_t totalTicks = 0;
		uint64_t maxTicks = 0;
		uint32_t calls = 0;
	};

	struct CSFrameHookPhaseFrameStats
	{
		uint32_t frame = 0;
		std::array<CSFrameHookPhaseStats, static_cast<size_t>(CSFrameHookPhase::Count)> phases{};
		uint32_t computeCalls = 0;
		uint32_t graphicsCalls = 0;

		void Reset(uint32_t a_frame)
		{
			frame = a_frame;
			phases = {};
			computeCalls = 0;
			graphicsCalls = 0;
		}
	};

	CSFrameHookPhaseFrameStats g_csFrameHookPhaseDiag;

	bool ShouldRecordCSFramePhaseDiag()
	{
		if constexpr (!kCSFrameDiagnosticsEnabled) {
			return false;
		} else {
			auto* state = globals::state;
			return globals::game::isVR && state && state->IsDeveloperMode();
		}
	}

	CSFrameHookPhaseStats& GetCSFrameHookPhaseStats(CSFrameHookPhase a_phase)
	{
		return g_csFrameHookPhaseDiag.phases[static_cast<size_t>(a_phase)];
	}

	void RecordCSFrameHookPhase(CSFrameHookPhase a_phase, uint32_t a_frame, uint64_t a_elapsedTicks)
	{
		if (!a_elapsedTicks)
			return;

		if (g_csFrameHookPhaseDiag.frame != a_frame)
			g_csFrameHookPhaseDiag.Reset(a_frame);

		auto& stats = GetCSFrameHookPhaseStats(a_phase);
		stats.totalTicks += a_elapsedTicks;
		stats.maxTicks = std::max(stats.maxTicks, a_elapsedTicks);
		stats.calls++;
	}

	void RecordCSFrameHookCall(uint32_t a_frame, bool a_isCompute)
	{
		if (g_csFrameHookPhaseDiag.frame != a_frame)
			g_csFrameHookPhaseDiag.Reset(a_frame);

		if (a_isCompute)
			g_csFrameHookPhaseDiag.computeCalls++;
		else
			g_csFrameHookPhaseDiag.graphicsCalls++;
	}

	void FlushCSFrameHookPhaseDiag(uint32_t a_frame, double a_intervalMs)
	{
		if (!ShouldRecordCSFramePhaseDiag() || g_csFrameHookPhaseDiag.frame != a_frame)
			return;

		const auto& total = GetCSFrameHookPhaseStats(CSFrameHookPhase::SetDirtyStatesTotal);
		const auto& beginTechnique = GetCSFrameHookPhaseStats(CSFrameHookPhase::BeginTechniqueTotal);
		if (!total.calls && !beginTechnique.calls) {
			g_csFrameHookPhaseDiag.Reset(0);
			return;
		}

		const uint64_t logThresholdTicks = ConvertFrameDiagMicrosecondsToTicks(kCSFrameHookPhaseDiagThresholdUs);
		const uint64_t severeThresholdTicks = ConvertFrameDiagMicrosecondsToTicks(kCSFrameHookPhaseDiagSevereThresholdUs);
		const bool frameIntervalSpike = a_intervalMs >= kCSFrameIntervalSpikeThresholdMs;
		const bool phaseSpike =
			total.totalTicks >= logThresholdTicks ||
			total.maxTicks >= logThresholdTicks ||
			beginTechnique.totalTicks >= logThresholdTicks ||
			beginTechnique.maxTicks >= logThresholdTicks;
		if (!frameIntervalSpike && !phaseSpike) {
			g_csFrameHookPhaseDiag.Reset(0);
			return;
		}

		static uint32_t loggedFrameCount = 0;
		const bool severe =
			a_intervalMs >= kCSFrameIntervalSevereThresholdMs ||
			total.totalTicks >= severeThresholdTicks ||
			total.maxTicks >= severeThresholdTicks ||
			beginTechnique.totalTicks >= severeThresholdTicks ||
			beginTechnique.maxTicks >= severeThresholdTicks;
		if (loggedFrameCount >= 256 && !severe) {
			g_csFrameHookPhaseDiag.Reset(0);
			return;
		}
		loggedFrameCount++;

		const auto& original = GetCSFrameHookPhaseStats(CSFrameHookPhase::SetDirtyStatesOriginal);
		const auto& onSetDirty = GetCSFrameHookPhaseStats(CSFrameHookPhase::TerrainOnSetDirtyStates);
		const auto& stateDraw = GetCSFrameHookPhaseStats(CSFrameHookPhase::StateDraw);
		const auto& beginTerrain = GetCSFrameHookPhaseStats(CSFrameHookPhase::BeginTechniqueTerrainOnBegin);
		const auto& beginModifyLookup = GetCSFrameHookPhaseStats(CSFrameHookPhase::BeginTechniqueModifyShaderLookup);
		const auto& beginOriginal = GetCSFrameHookPhaseStats(CSFrameHookPhase::BeginTechniqueOriginal);
		const auto& beginShaderLookup = GetCSFrameHookPhaseStats(CSFrameHookPhase::BeginTechniqueShaderCacheLookup);
		const auto& beginBind = GetCSFrameHookPhaseStats(CSFrameHookPhase::BeginTechniqueBindCustomShader);
		logger::debug(
			"[CSFramePhase][Hook] frame={} intervalMs={:.2f} menus={} setDirtyCalls={} graphicsCalls={} computeCalls={} setDirtyUs={:.2f} setDirtyMaxUs={:.2f} originalUs={:.2f} originalMaxUs={:.2f} onSetDirtyUs={:.2f} onSetDirtyMaxUs={:.2f} stateDrawUs={:.2f} stateDrawMaxUs={:.2f} beginTechniqueCalls={} beginTechniqueUs={:.2f} beginTechniqueMaxUs={:.2f} beginTerrainUs={:.2f} beginModifyLookupUs={:.2f} beginOriginalUs={:.2f} beginShaderLookupUs={:.2f} beginBindUs={:.2f}",
			a_frame,
			a_intervalMs,
			FormatFrameDiagMenus(),
			total.calls,
			g_csFrameHookPhaseDiag.graphicsCalls,
			g_csFrameHookPhaseDiag.computeCalls,
			ConvertFrameDiagTicksToMicroseconds(total.totalTicks),
			ConvertFrameDiagTicksToMicroseconds(total.maxTicks),
			ConvertFrameDiagTicksToMicroseconds(original.totalTicks),
			ConvertFrameDiagTicksToMicroseconds(original.maxTicks),
			ConvertFrameDiagTicksToMicroseconds(onSetDirty.totalTicks),
			ConvertFrameDiagTicksToMicroseconds(onSetDirty.maxTicks),
			ConvertFrameDiagTicksToMicroseconds(stateDraw.totalTicks),
			ConvertFrameDiagTicksToMicroseconds(stateDraw.maxTicks),
			beginTechnique.calls,
			ConvertFrameDiagTicksToMicroseconds(beginTechnique.totalTicks),
			ConvertFrameDiagTicksToMicroseconds(beginTechnique.maxTicks),
			ConvertFrameDiagTicksToMicroseconds(beginTerrain.totalTicks),
			ConvertFrameDiagTicksToMicroseconds(beginModifyLookup.totalTicks),
			ConvertFrameDiagTicksToMicroseconds(beginOriginal.totalTicks),
			ConvertFrameDiagTicksToMicroseconds(beginShaderLookup.totalTicks),
			ConvertFrameDiagTicksToMicroseconds(beginBind.totalTicks));

		g_csFrameHookPhaseDiag.Reset(0);
	}

	void LogFrameIntervalSpikeIfNeeded(
		[[maybe_unused]] uint64_t a_presentBeginTicks,
		[[maybe_unused]] uint64_t a_previousPresentBeginTicks,
		[[maybe_unused]] uint64_t a_beforePresentTicks,
		[[maybe_unused]] uint64_t a_afterPresentTicks,
		[[maybe_unused]] HRESULT a_presentResult)
	{
		if constexpr (!kCSFrameDiagnosticsEnabled) {
			return;
		} else {
			auto* state = globals::state;
			if (!globals::game::isVR || !state || !state->IsDeveloperMode() || a_previousPresentBeginTicks == 0)
				return;

			const double intervalMs = ConvertFrameDiagTicksToMilliseconds(a_presentBeginTicks - a_previousPresentBeginTicks);
			if (intervalMs < kCSFrameIntervalSpikeThresholdMs)
				return;

			static uint32_t loggedSpikeCount = 0;
			if (loggedSpikeCount >= 256 && intervalMs < kCSFrameIntervalSevereThresholdMs)
				return;
			++loggedSpikeCount;

			const double prePresentMs = ConvertFrameDiagTicksToMilliseconds(a_beforePresentTicks - a_presentBeginTicks);
			const double presentCallMs = ConvertFrameDiagTicksToMilliseconds(a_afterPresentTicks - a_beforePresentTicks);
			auto& upscaling = globals::features::upscaling;
			logger::debug(
				"[CSFrameSpike] frame={} intervalMs={:.2f} prePresentMs={:.2f} presentCallMs={:.2f} menus={} paused={} renderScaleLatched={} perfActive={} presentationActive={} pendingRelatch={} pendingTransition={} profilerCpuMs={:.2f} profilerGpuMs={:.2f} hr=0x{:08X}",
				state->frameCount,
				intervalMs,
				prePresentMs,
				presentCallMs,
				FormatFrameDiagMenus(),
				BoolText(globals::game::ui && globals::game::ui->GameIsPaused()),
				BoolText(upscaling.IsVRRenderScaleModeLatched()),
				BoolText(upscaling.IsPerfModeActive()),
				BoolText(upscaling.IsPresentationUpscalingActive()),
				BoolText(upscaling.pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire)),
				BoolText(upscaling.HasPendingVRUpscalingTransition()),
				globals::profiler ? globals::profiler->GetCpuTotalTimeMs() : 0.0f,
				globals::profiler ? globals::profiler->GetTotalTimeMs() : 0.0f,
				static_cast<uint32_t>(a_presentResult));
		}
	}

	HMODULE GetModuleHandleFromAddress(const void* a_address)
	{
		if (!a_address) {
			return nullptr;
		}

		HMODULE moduleHandle = nullptr;
		if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
				reinterpret_cast<LPCSTR>(a_address),
				&moduleHandle) ||
			!moduleHandle) {
			MEMORY_BASIC_INFORMATION memoryInfo{};
			if (VirtualQuery(a_address, &memoryInfo, sizeof(memoryInfo)) == 0 || !memoryInfo.AllocationBase) {
				return nullptr;
			}
			moduleHandle = static_cast<HMODULE>(memoryInfo.AllocationBase);
		}

		return moduleHandle;
	}

	std::string GetModuleName(HMODULE a_moduleHandle)
	{
		if (!a_moduleHandle) {
			return {};
		}

		char modulePath[MAX_PATH]{};
		const auto length = GetModuleFileNameA(a_moduleHandle, modulePath, static_cast<DWORD>(std::size(modulePath)));
		if (length == 0) {
			return {};
		}

		return std::filesystem::path(std::string_view(modulePath, length)).filename().string();
	}

	const void* TryGetObjectVtable(const void* a_object)
	{
		if (!a_object) {
			return nullptr;
		}

		__try {
			return *reinterpret_cast<const void* const*>(a_object);
		} __except (EXCEPTION_EXECUTE_HANDLER) {
			return nullptr;
		}
	}

	std::vector<std::string> CollectExternalInputSinkModules(RE::BSTEventSource<RE::InputEvent*>* a_dispatcher)
	{
		std::vector<std::string> modules;
		if (!a_dispatcher) {
			return modules;
		}

		const auto selfModule = GetModuleHandleFromAddress(&CollectExternalInputSinkModules);

		std::vector<const void*> sinkVtables;
		{
			RE::BSSpinLockGuard locker(a_dispatcher->lock);
			sinkVtables.reserve(a_dispatcher->sinks.size());
			for (auto* sink : a_dispatcher->sinks) {
				if (!sink) {
					continue;
				}

				const auto vtable = TryGetObjectVtable(sink);
				if (vtable) {
					sinkVtables.push_back(vtable);
				}
			}
		}

		std::unordered_set<HMODULE> seenModules;
		seenModules.reserve(sinkVtables.size());
		for (const auto* sinkVtable : sinkVtables) {
			const auto moduleHandle = GetModuleHandleFromAddress(sinkVtable);
			if (!moduleHandle || moduleHandle == selfModule || !seenModules.emplace(moduleHandle).second) {
				continue;
			}

			auto moduleName = GetModuleName(moduleHandle);
			if (moduleName.empty()) {
				continue;
			}

			std::string moduleNameLower = moduleName;
			std::ranges::transform(moduleNameLower, moduleNameLower.begin(), [](unsigned char c) {
				return static_cast<char>(std::tolower(c));
			});

			if (moduleNameLower.ends_with(".exe")) {
				continue;
			}

			modules.push_back(std::move(moduleName));
		}

		std::ranges::sort(modules);
		return modules;
	}

	std::string JoinModules(const std::vector<std::string>& a_modules)
	{
		if (a_modules.empty()) {
			return "<none>";
		}

		std::string result;
		for (size_t i = 0; i < a_modules.size(); ++i) {
			if (i != 0) {
				result += ", ";
			}
			result += a_modules[i];
		}
		return result;
	}

	bool IsVRControllerInputDevice(RE::INPUT_DEVICES::INPUT_DEVICE a_device)
	{
#ifdef ENABLE_SKYRIM_VR
		return a_device == RE::INPUT_DEVICES::INPUT_DEVICE::kVivePrimary ||
		       a_device == RE::INPUT_DEVICES::INPUT_DEVICE::kViveSecondary ||
		       a_device == RE::INPUT_DEVICES::INPUT_DEVICE::kOculusPrimary ||
		       a_device == RE::INPUT_DEVICES::INPUT_DEVICE::kOculusSecondary ||
		       a_device == RE::INPUT_DEVICES::INPUT_DEVICE::kWMRPrimary ||
		       a_device == RE::INPUT_DEVICES::INPUT_DEVICE::kWMRSecondary;
#else
		(void)a_device;
		return false;
#endif
	}

	enum class MenuInputBlockDecision
	{
		kAllow,
		kBlock,
		kInvalidHead,
		kGetDeviceException
	};

	const RE::InputEvent* TryGetInputEventHead(RE::InputEvent* const* a_events)
	{
		if (!a_events) {
			return nullptr;
		}

		__try {
			return *a_events;
		} __except (EXCEPTION_EXECUTE_HANDLER) {
			return nullptr;
		}
	}

	/** A raw wheel delta is current only when the batch includes a wheel event. */
	bool HasMouseWheelEvent(const RE::InputEvent* a_event)
	{
		for (; a_event; a_event = a_event->next) {
			const auto* button = a_event->AsButtonEvent();
			if (button && button->GetDevice() == RE::INPUT_DEVICES::INPUT_DEVICE::kMouse) {
				const auto code = button->GetIDCode();
				if (code == RE::BSWin32MouseDevice::Key::kWheelUp || code == RE::BSWin32MouseDevice::Key::kWheelDown)
					return true;
			}
		}
		return false;
	}

	MenuInputBlockDecision GetMenuInputBlockDecision(RE::InputEvent* const* a_events, bool a_blockAllDevices)
	{
		if (a_blockAllDevices) {
			return MenuInputBlockDecision::kBlock;
		}

		if (!a_events) {
			return MenuInputBlockDecision::kBlock;
		}

		RE::InputEvent* event = nullptr;
		__try {
			event = *a_events;
		} __except (EXCEPTION_EXECUTE_HANDLER) {
			return MenuInputBlockDecision::kInvalidHead;
		}

		if (!event) {
			return MenuInputBlockDecision::kBlock;
		}

		while (event) {
			RE::INPUT_DEVICES::INPUT_DEVICE device{};
			RE::InputEvent* next = nullptr;
			__try {
				device = event->GetDevice();
				next = event->next;
			} __except (EXCEPTION_EXECUTE_HANDLER) {
				return MenuInputBlockDecision::kGetDeviceException;
			}

			if (globals::game::isVR) {
				if (device == RE::INPUT_DEVICES::INPUT_DEVICE::kGamepad) {
					event = next;
				} else if (IsVRControllerInputDevice(device) && !globals::features::vr.IsOpenVRCompatible()) {
					event = next;
				} else {
					return MenuInputBlockDecision::kBlock;
				}
			} else if (device != RE::INPUT_DEVICES::INPUT_DEVICE::kGamepad) {
				return MenuInputBlockDecision::kBlock;
			} else {
				event = next;
			}
		}

		return MenuInputBlockDecision::kAllow;
	}

	void LogInputHookSafeguardOnce(
		InputHookSafeguardReason a_reason,
		RE::BSTEventSource<RE::InputEvent*>* a_dispatcher,
		const RE::InputEvent* a_originalHead,
		bool a_substitutedEmptyList)
	{
		static std::atomic<uint32_t> loggedReasons = 0;
		const auto reasonBit = static_cast<uint32_t>(a_reason);
		if ((loggedReasons.load(std::memory_order_relaxed) & reasonBit) != 0) {
			return;
		}
		if ((loggedReasons.fetch_or(reasonBit, std::memory_order_relaxed) & reasonBit) != 0) {
			return;
		}

		const auto externalModules = CollectExternalInputSinkModules(a_dispatcher);
		logger::warn("[InputHook] safeguard engaged: reason={} original_head=0x{:X} substituted_empty_list={} external_sinks=[{}]",
			ToString(a_reason),
			reinterpret_cast<std::uintptr_t>(a_originalHead),
			a_substitutedEmptyList ? "yes" : "no",
			JoinModules(externalModules));
	}
}

template <class ShaderType>
void DumpShader(
	const REX::BSShader* thisClass,
	const ShaderType* shader,
#ifdef DEVBENCH_BRIDGE_ENABLED
	const std::vector<std::uint8_t>& bytecode)
#else
	const std::pair<std::unique_ptr<uint8_t[]>, size_t>& bytecode)
#endif
{
	static_assert(std::is_same_v<ShaderType, RE::BSGraphics::VertexShader> || std::is_same_v<ShaderType, RE::BSGraphics::PixelShader>);

#ifdef DEVBENCH_BRIDGE_ENABLED
	if (bytecode.empty()) {
		logger::warn("Shader dump skipped because bytecode retention is unavailable");
		return;
	}
	uint8_t* dxbcData = new uint8_t[bytecode.size()];
	size_t dxbcLen = bytecode.size();
	memcpy(dxbcData, bytecode.data(), bytecode.size());
#else
	uint8_t* dxbcData = new uint8_t[bytecode.second];
	size_t dxbcLen = bytecode.second;
	memcpy(dxbcData, bytecode.first.get(), bytecode.second);
#endif

	constexpr auto shaderExtStr = std::is_same_v<ShaderType, RE::BSGraphics::VertexShader> ? "vs" : "ps";
	constexpr auto shaderTypeStr = std::is_same_v<ShaderType, RE::BSGraphics::VertexShader> ? "vertex" : "pixel";

	std::string dumpDir = std::format("Data\\ShaderDump\\{}\\{:X}.{}.bin", thisClass->m_LoaderType, shader->id, shaderExtStr);
	auto directoryPath = std::format("Data\\ShaderDump\\{}", thisClass->m_LoaderType);
	logger::debug(fmt::runtime("Dumping {} shader {} with id {:x} at {}"), shaderTypeStr, thisClass->m_LoaderType, shader->id, dumpDir);

	if (!std::filesystem::is_directory(directoryPath)) {
		try {
			std::filesystem::create_directories(directoryPath);
		} catch (std::filesystem::filesystem_error const& ex) {
			logger::error("Failed to create folder: {}", ex.what());
		}
	}

	if (FILE* file; fopen_s(&file, dumpDir.c_str(), "wb") == 0) {
		fwrite(dxbcData, 1, dxbcLen, file);
		fclose(file);
	}

	delete[] dxbcData;
}

struct BSShader_LoadShaders
{
	static void thunk(RE::BSShader* shader, std::uintptr_t stream)
	{
		func(shader, stream);

		auto state = globals::state;
		auto shaderCache = globals::shaderCache;
#ifdef DEVBENCH_BRIDGE_ENABLED
		auto& renderMap = CSX::RenderMap::GetRuntime();
		const auto* shaderToolsView = reinterpret_cast<const REX::BSShader*>(shader);
		const std::string_view loaderType = shaderToolsView->m_LoaderType ? shaderToolsView->m_LoaderType : "";
		const auto compileSourceName = EffectiveShaderCompileSourceName(shader);
#endif

		const bool precompileGrass = shader->shaderType == RE::BSShader::Type::Grass &&
		                             globals::features::truePBR.loaded && globals::features::grassLighting.loaded;
		if (((shaderCache->IsDiskCache() || precompileGrass) && !shaderCache->backgroundCompilation.load(std::memory_order_relaxed)) || shaderCache->IsDump()) {
			const auto prepareLookup = [state, shader](uint32_t& vertex, uint32_t& pixel, bool deferred = false) {
				state->ModifyShaderLookup(*shader, vertex, pixel, deferred);
				if (shader->shaderType == RE::BSShader::Type::Water) {
					// Warm the intended UW variant before DataLoaded publishes its resources.
					const auto nativeWater = static_cast<uint32_t>(SIE::ShaderCache::WaterShaderFlags::NativeWater);
					vertex &= ~nativeWater;
					pixel &= ~nativeWater;
				}
			};
			const bool categories = globals::features::upscaling.NeedsCharacterCategoryShaders();
			if (shaderCache->IsDiskCache() && !shaderCache->backgroundCompilation.load(std::memory_order_relaxed)) {
				shaderCache->PrewarmRuntimeShaderVariants(*shader);
				Feature::ForEachLoadedFeature("GenerateShaderPermutations", [shader](Feature* feature) {
					feature->GenerateShaderPermutations(shader);
				});
			}

			for (const auto& entry : shader->vertexShaders) {
				if (entry->shader && shaderCache->IsDump()) {
					const auto& bytecode = GetShaderBytecode(entry->shader);
					DumpShader((REX::BSShader*)shader, entry, bytecode);
				}
				auto vertexShaderDesriptor = entry->id;
				auto pixelShaderDescriptor = entry->id;
				prepareLookup(vertexShaderDesriptor, pixelShaderDescriptor);
				shaderCache->GetVertexShader(*shader, vertexShaderDesriptor, SIE::ShaderCache::VertexShaderLookup::Precompile);
			}
			for (const auto& entry : shader->pixelShaders) {
				if (entry->shader && shaderCache->IsDump()) {
					const auto& bytecode = GetShaderBytecode(entry->shader);
					DumpShader((REX::BSShader*)shader, entry, bytecode);
				}
				auto vertexShaderDesriptor = entry->id;
				auto pixelShaderDescriptor = entry->id;
				// Deferred normalization needs the material flags stripped by the forward lookup.
				auto forwardVertexDescriptor = vertexShaderDesriptor;
				auto forwardPixelDescriptor = pixelShaderDescriptor;
				prepareLookup(forwardVertexDescriptor, forwardPixelDescriptor);
				shaderCache->GetPixelShader(*shader, forwardPixelDescriptor, SIE::ShaderCache::PixelShaderLookup::Precompile);
				prepareLookup(vertexShaderDesriptor, pixelShaderDescriptor, true);
				shaderCache->PrewarmDeferredPixelShaders(*shader, pixelShaderDescriptor, categories, true);
			}
		}
		BSShaderHooks::hk_LoadShaders(shader, stream);

#ifdef DEVBENCH_BRIDGE_ENABLED
		// Record the entries only after every cache and loose-shader replacement
		// has completed. Registering immediately after the engine load associates
		// aliases with the displaced vanilla D3D objects instead of the objects
		// that subsequent draws actually bind.
		for (const auto& entry : shader->vertexShaders) {
			if (entry->shader) {
				renderMap.RegisterEngineStageShader(
					CSX::RenderMap::ShaderStage::kVertex,
					reinterpret_cast<std::uintptr_t>(entry->shader), loaderType, entry->id,
					compileSourceName);
			}
		}
		for (const auto& entry : shader->pixelShaders) {
			if (entry->shader) {
				renderMap.RegisterEngineStageShader(
					CSX::RenderMap::ShaderStage::kPixel,
					reinterpret_cast<std::uintptr_t>(entry->shader), loaderType, entry->id,
					compileSourceName);
			}
		}
#endif
	};
	static inline REL::Relocation<decltype(thunk)> func;
};

bool Hooks::BSShader_BeginTechnique::thunk(RE::BSShader* shader, uint32_t vertexDescriptor, uint32_t pixelDescriptor, bool skipPixelShader)
{
	auto state = globals::state;
	auto shaderCache = globals::shaderCache;
	const auto callerRva = static_cast<uint32_t>(reinterpret_cast<std::uintptr_t>(_ReturnAddress()) - REL::Module::get().base());
#ifdef DEVBENCH_BRIDGE_ENABLED
	auto& renderMap = CSX::RenderMap::GetRuntime();
	[[maybe_unused]] CSX::RenderMap::Collector::ScopeGuard renderMapScope;
	std::string_view renderMapLoaderType;
	std::string_view renderMapCompileSourceName;
	if (renderMap.IsCapturing()) {
		if (state)
			renderMap.SetCpuFrame(state->frameCount);
		std::string_view imageSpaceName;
		if (shader->shaderType.get() == RE::BSShader::Type::ImageSpace) {
			const auto* imageSpaceShader = static_cast<const RE::BSImagespaceShader*>(shader);
			imageSpaceName = BoundedShaderString(imageSpaceShader->name);
		}
		renderMapLoaderType = BoundedShaderString(shader->fxpFilename);
		renderMapCompileSourceName = EffectiveShaderCompileSourceName(shader);
		renderMapScope = renderMap.EnterTechnique({
			.shader = reinterpret_cast<std::uintptr_t>(shader),
			.shaderType = static_cast<std::uint32_t>(shader->shaderType.get()),
			.vertexDescriptor = vertexDescriptor,
			.pixelDescriptor = pixelDescriptor,
			.callerRva = callerRva,
			.skipPixelShader = skipPixelShader,
			.fxpFilename = renderMapLoaderType,
			.imageSpaceName = imageSpaceName,
			.compileSourceName = renderMapCompileSourceName,
		});
	}
#endif
	const bool phaseDiagActive = ShouldRecordCSFramePhaseDiag();
	const uint32_t phaseDiagFrame = phaseDiagActive && state ? state->frameCount : 0;
	const uint64_t totalStartTicks = phaseDiagActive ? ReadFrameDiagCounterTicks() : 0;
	uint64_t phaseStartTicks = totalStartTicks;

	constexpr auto seamsFlag = static_cast<uint32_t>(SIE::ShaderCache::LightingShaderFlags::LandscapeSeams);
	if (shader->shaderType.get() == RE::BSShader::Type::Lighting && (pixelDescriptor & seamsFlag)) {
		bool available = TerrainSeams::GetInstance().IsEnabled() && !skipPixelShader;
		if (available) {
			auto vertex = vertexDescriptor;
			auto pixel = pixelDescriptor;
			state->ModifyShaderLookup(*shader, vertex, pixel);
			available = shaderCache->GetVertexShader(*shader, vertex) && shaderCache->GetPixelShader(*shader, pixel, SIE::ShaderCache::PixelShaderLookup::Draw);
		}
		if (!available) {
			vertexDescriptor &= ~seamsFlag;
			pixelDescriptor &= ~seamsFlag;
		}
	}

	state->updateShader = true;
	state->currentShader = shader;
	state->selectedCustomPixelShaderType = RE::BSShader::Type::None;
	state->deferredPixelShaderMissing = false;
	if (shader->shaderType.get() == RE::BSShader::Type::ImageSpace &&
		std::strcmp(shader->fxpFilename, "ISApplyVolumetricLighting") == 0 &&
		globals::features::volumetricLighting.IsDepthDispatchRejected())
		return false;

	state->currentVertexDescriptor = vertexDescriptor;
	state->currentPixelDescriptor = pixelDescriptor;

	globals::features::terrainBlending.OnBeginTechnique(shader, pixelDescriptor, callerRva);
	if (phaseDiagActive) {
		const uint64_t phaseEndTicks = ReadFrameDiagCounterTicks();
		RecordCSFrameHookPhase(CSFrameHookPhase::BeginTechniqueTerrainOnBegin, phaseDiagFrame, phaseEndTicks - phaseStartTicks);
		phaseStartTicks = phaseEndTicks;
	}

	state->permutationData.VertexShaderDescriptor = vertexDescriptor;
	state->permutationData.PixelShaderDescriptor = pixelDescriptor;

	state->modifiedVertexDescriptor = vertexDescriptor;
	state->modifiedPixelDescriptor = pixelDescriptor;

	state->ModifyShaderLookup(*shader, state->modifiedVertexDescriptor, state->modifiedPixelDescriptor);
	if (phaseDiagActive) {
		const uint64_t phaseEndTicks = ReadFrameDiagCounterTicks();
		RecordCSFrameHookPhase(CSFrameHookPhase::BeginTechniqueModifyShaderLookup, phaseDiagFrame, phaseEndTicks - phaseStartTicks);
		phaseStartTicks = phaseEndTicks;
	}

	// Only check against non-shader bits
	const uint32_t runtimePixelBits = shader->shaderType.get() == RE::BSShader::Type::Water ?
	                                      static_cast<uint32_t>(SIE::ShaderCache::WaterShaderFlags::Wading) :
	                                      0u;
	state->permutationData.PixelShaderDescriptor = Util::ShaderDescriptor::UploadedPixelDescriptor(
		state->permutationData.PixelShaderDescriptor, state->modifiedPixelDescriptor, runtimePixelBits);

	state->techniqueShaderSelection = {};
#ifdef DEVBENCH_BRIDGE_ENABLED
	TechniqueSelectionContext selectedStages;
	// The selection context feeds persistent stage identity as well as the
	// optional technique-resolved event. Keep it active for every render-map
	// capture, even when technique events themselves were filtered out.
	TechniqueSelectionGuard selectedStagesGuard(renderMap.IsCapturing() ? std::addressof(selectedStages) : nullptr);
#endif
	bool shaderFound = func(shader, vertexDescriptor, pixelDescriptor, skipPixelShader);
	if (phaseDiagActive) {
		const uint64_t phaseEndTicks = ReadFrameDiagCounterTicks();
		RecordCSFrameHookPhase(CSFrameHookPhase::BeginTechniqueOriginal, phaseDiagFrame, phaseEndTicks - phaseStartTicks);
		phaseStartTicks = phaseEndTicks;
	}

	const bool reverseShaderRequired = globals::features::reverseZ.IsActive() &&
	                                   SIE::ShaderCache::IsSupportedShader(*shader) &&
	                                   !(globals::game::isVR && std::strcmp(shader->fxpFilename, "OBBOcclusionTesting") == 0);
	auto& selected = state->techniqueShaderSelection;
	if (shaderFound && skipPixelShader) {
		// Native depth-only setup clears the pixel stage through a separate, unhooked call site.
		selected.pixel = nullptr;
		selected.pixelDescriptor = state->modifiedPixelDescriptor;
		selected.pixelCleared = true;
	}
	const bool customStagesSelected = selected.vertex && selected.vertexDescriptor == state->modifiedVertexDescriptor &&
	                                  (skipPixelShader || (selected.pixel && selected.pixelDescriptor == state->modifiedPixelDescriptor));
	if (reverseShaderRequired && shaderFound && customStagesSelected) {
		// Keep native constant bookkeeping on the same custom pair without binding it twice.
		*globals::game::currentVertexShader = selected.vertex;
		*globals::game::currentPixelShader = skipPixelShader ? nullptr : selected.pixel;
	} else if (reverseShaderRequired || (!shaderFound && shader->shaderType.get() != RE::BSShader::Type::Effect &&
											!UseNativeWaterShaders(*shader) && shaderCache->IsEnabled() && state->ShaderEnabled(shader->shaderType.get()))) {
		RE::BSGraphics::VertexShader* vertexShader = shaderCache->GetVertexShader(*shader, state->modifiedVertexDescriptor);
		RE::BSGraphics::PixelShader* pixelShader = skipPixelShader ? nullptr :
		                                                             shaderCache->GetPixelShader(*shader, state->modifiedPixelDescriptor, SIE::ShaderCache::PixelShaderLookup::Draw);
		if (phaseDiagActive) {
			const uint64_t phaseEndTicks = ReadFrameDiagCounterTicks();
			RecordCSFrameHookPhase(CSFrameHookPhase::BeginTechniqueShaderCacheLookup, phaseDiagFrame, phaseEndTicks - phaseStartTicks);
			phaseStartTicks = phaseEndTicks;
		}
		if (vertexShader == nullptr || (!skipPixelShader && pixelShader == nullptr)) {
			shaderFound = false;
#ifdef DEVBENCH_BRIDGE_ENABLED
			CaptureStageSelection<RE::BSGraphics::VertexShader>(
				nullptr, CSX::RenderMap::ShaderStage::kVertex, CSX::RenderMap::ShaderSelectionRoute::kMissing);
			CaptureStageSelection<RE::BSGraphics::PixelShader>(
				nullptr, CSX::RenderMap::ShaderStage::kPixel,
				skipPixelShader ? CSX::RenderMap::ShaderSelectionRoute::kSkipped :
								  CSX::RenderMap::ShaderSelectionRoute::kMissing);
#endif
			if (reverseShaderRequired && shader->shaderType.get() == RE::BSShader::Type::Water) {
				static std::atomic_flag reported = ATOMIC_FLAG_INIT;
				if (!reported.test_and_set(std::memory_order_relaxed))
					logger::error("ReverseZ: Water technique rejected; VS={:X} available={} PS={:X} available={} skipped={} UW-ready={} VS-defines=[{}] PS-defines=[{}]. Check shader compile/create errors; restart after correcting shader inputs",
						state->modifiedVertexDescriptor, vertexShader != nullptr, state->modifiedPixelDescriptor,
						pixelShader != nullptr, skipPixelShader, globals::features::unifiedWater.loaded && !globals::features::unifiedWater.RequiresVanillaWaterShaders(),
						shaderCache->GetDefinesString(*shader, state->modifiedVertexDescriptor),
						shaderCache->GetDefinesString(*shader, state->modifiedPixelDescriptor));
			}
		} else {
			state->settingCustomShader = true;
			globals::d3d::context->VSSetShader(reinterpret_cast<ID3D11VertexShader*>(vertexShader->shader), NULL, NULL);
			*globals::game::currentVertexShader = vertexShader;
			globals::game::stateUpdateFlags->set(RE::BSGraphics::DIRTY_VERTEX_DESC);
			*globals::game::currentPixelShader = pixelShader;
			globals::d3d::context->PSSetShader(pixelShader ? reinterpret_cast<ID3D11PixelShader*>(pixelShader->shader) : nullptr, NULL, NULL);
			// Direct fallback bindings bypass the per-stage hooks that record the selected pair.
			selected = {
				.vertex = vertexShader,
				.pixel = pixelShader,
				.vertexDescriptor = state->modifiedVertexDescriptor,
				.pixelDescriptor = state->modifiedPixelDescriptor,
				.pixelCleared = skipPixelShader
			};
			state->selectedCustomPixelShaderType = pixelShader ? shader->shaderType.get() : RE::BSShader::Type::None;
#ifdef DEVBENCH_BRIDGE_ENABLED
			if (globals::features::upscaling.IsNeuralRenderingEnabled())
				NeuralRendering::Color::ExposureCapture::Instance().ObservePixelShaderSelection(
					globals::d3d::context, shader, pixelShader,
					pixelShader ? reinterpret_cast<ID3D11PixelShader*>(pixelShader->shader) : nullptr);
#endif
			state->settingCustomShader = false;
#ifdef DEVBENCH_BRIDGE_ENABLED
			CaptureStageSelection(vertexShader, CSX::RenderMap::ShaderStage::kVertex,
				CSX::RenderMap::ShaderSelectionRoute::kCSXFallback);
			CaptureStageSelection(pixelShader, CSX::RenderMap::ShaderStage::kPixel,
				skipPixelShader ? CSX::RenderMap::ShaderSelectionRoute::kSkipped :
								  CSX::RenderMap::ShaderSelectionRoute::kCSXFallback);
#endif
			shaderFound = true;
		}
		if (phaseDiagActive) {
			const uint64_t phaseEndTicks = ReadFrameDiagCounterTicks();
			RecordCSFrameHookPhase(CSFrameHookPhase::BeginTechniqueBindCustomShader, phaseDiagFrame, phaseEndTicks - phaseStartTicks);
			phaseStartTicks = phaseEndTicks;
		}
	}

	state->lastModifiedVertexDescriptor = state->modifiedVertexDescriptor;
	state->lastModifiedPixelDescriptor = state->modifiedPixelDescriptor;

#ifdef DEVBENCH_BRIDGE_ENABLED
	// Technique scope events are optional capture output. Selected-stage
	// identity is state required by draw observations, so it must still be
	// resolved when technique events themselves were filtered out.
	if (renderMap.IsCapturing()) {
		if (!shaderFound) {
			selectedStages.vertex = { .route = CSX::RenderMap::ShaderSelectionRoute::kMissing };
			selectedStages.pixel = {
				.route = skipPixelShader ? CSX::RenderMap::ShaderSelectionRoute::kSkipped :
				                           CSX::RenderMap::ShaderSelectionRoute::kMissing,
			};
		} else if (skipPixelShader) {
			selectedStages.pixel = { .route = CSX::RenderMap::ShaderSelectionRoute::kSkipped };
		}

		// CSX cache selections are distinct D3D objects from the entries owned by
		// Skyrim's engine shader table. The resolved descriptors at this point are
		// the authoritative semantic identity for both routes, so register the
		// selected objects before their stage observations are materialized.
		if (selectedStages.vertex.d3dObject != 0) {
			renderMap.RegisterEngineStageShader(
				CSX::RenderMap::ShaderStage::kVertex,
				selectedStages.vertex.d3dObject,
				renderMapLoaderType,
				state->modifiedVertexDescriptor,
				renderMapCompileSourceName);
		}
		if (selectedStages.pixel.d3dObject != 0) {
			renderMap.RegisterEngineStageShader(
				CSX::RenderMap::ShaderStage::kPixel,
				selectedStages.pixel.d3dObject,
				renderMapLoaderType,
				state->modifiedPixelDescriptor,
				renderMapCompileSourceName);
		}

		std::array<char, CSX::RenderMap::kSha256HexLength + 1> vertexSha256{};
		std::array<char, CSX::RenderMap::kSha256HexLength + 1> pixelSha256{};
		std::uint64_t vertexBytecodeSize = 0;
		std::uint64_t pixelBytecodeSize = 0;
		GetShaderBytecodeIdentity(
			reinterpret_cast<void*>(selectedStages.vertex.d3dObject), vertexBytecodeSize, vertexSha256);
		GetShaderBytecodeIdentity(
			reinterpret_cast<void*>(selectedStages.pixel.d3dObject), pixelBytecodeSize, pixelSha256);
		renderMap.RecordTechniqueResolution({
			.inputVertexDescriptor = vertexDescriptor,
			.inputPixelDescriptor = pixelDescriptor,
			.resolvedVertexDescriptor = state->modifiedVertexDescriptor,
			.resolvedPixelDescriptor = state->modifiedPixelDescriptor,
			.shaderFound = shaderFound,
			.skipPixelShader = skipPixelShader,
			.vertex = {
				.route = selectedStages.vertex.route,
				.shader = {
					.stage = CSX::RenderMap::ShaderStage::kVertex,
					.wrapper = selectedStages.vertex.wrapper,
					.d3dObject = selectedStages.vertex.d3dObject,
					.wrapperDescriptor = selectedStages.vertex.wrapperDescriptor,
					.bytecodeSize = vertexBytecodeSize,
					.bytecodeSha256 = vertexSha256.data(),
					.cachePath = {},
				},
			},
			.pixel = {
				.route = selectedStages.pixel.route,
				.shader = {
					.stage = CSX::RenderMap::ShaderStage::kPixel,
					.wrapper = selectedStages.pixel.wrapper,
					.d3dObject = selectedStages.pixel.d3dObject,
					.wrapperDescriptor = selectedStages.pixel.wrapperDescriptor,
					.bytecodeSize = pixelBytecodeSize,
					.bytecodeSha256 = pixelSha256.data(),
					.cachePath = {},
				},
			},
		});
	}
#endif

	if (phaseDiagActive) {
		const uint64_t totalEndTicks = ReadFrameDiagCounterTicks();
		RecordCSFrameHookPhase(CSFrameHookPhase::BeginTechniqueTotal, phaseDiagFrame, totalEndTicks - totalStartTicks);
	}

	if (skipPixelShader || !shaderFound || state->deferredPixelShaderMissing)
		state->selectedCustomPixelShaderType = RE::BSShader::Type::None;
	return shaderFound && !state->deferredPixelShaderMissing;
}

namespace
{
	void BindOptionalMaterialTexture(RE::BSGraphics::RendererShadowState* shadowState, uint32_t slot, RE::NiSourceTexture* source)
	{
		auto* texture = source ? source->rendererTexture : nullptr;
		if (texture && !texture->resourceView)
			texture = nullptr;
		// Runtime branches still require compatible bindings when optional textures are absent.
		shadowState->SetPSTexture(slot, texture);
		if (!texture)
			shadowState->SetPSTextureFilterMode(slot, RE::BSGraphics::TextureFilterMode::kAnisotropic);
	}
}

namespace EffectExtensions
{
	void ClearUnusedEffectPalette(RE::BSGraphics::RendererShadowState* shadowState, uint32_t descriptor)
	{
		using Flags = SIE::ShaderCache::EffectShaderFlags;
		constexpr auto palette = static_cast<uint32_t>(Flags::GrayscaleToColor) | static_cast<uint32_t>(Flags::GrayscaleToAlpha);
		// Native setup owns active palettes; other techniques leave this slot untouched.
		if ((descriptor & palette) == 0)
			BindOptionalMaterialTexture(shadowState, 4, nullptr);
	}

	struct BSEffectShader_SetupMaterial
	{
		static void thunk(RE::BSShader* shader, const RE::BSShaderMaterial* material)
		{
			if (!material)
				return;
			func(shader, material);
			ClearUnusedEffectPalette(globals::game::shadowState, globals::state->currentPixelDescriptor);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSEffectShader_SetupGeometry
	{
		static void thunk(RE::BSShader* shader, RE::BSRenderPass* pass, uint32_t renderFlags)
		{
			if (globals::game::isVR)
				CSX::Api::BeginAcceptedDrawGeometry(pass);
#ifdef DEVBENCH_BRIDGE_ENABLED
			auto& renderMap = CSX::RenderMap::GetRuntime();
			[[maybe_unused]] CSX::RenderMap::Collector::ScopeGuard renderMapScope;
			if (renderMap.IsCapturing()) {
				if (globals::state)
					renderMap.SetCpuFrame(globals::state->frameCount);
				renderMapScope = renderMap.EnterGeometry(
					BuildRenderMapGeometryBoundary(shader, pass, renderFlags, RE::BSShader::Type::Effect));
			}
#endif
			func(shader, pass, renderFlags);

			auto state = globals::state;
			ExternalEmittance::UpdatePermutation(pass);
			state->UpdateEffectShaderPermutation(pass);

			state->permutationData.ExtraShaderDescriptor &= ~static_cast<uint32_t>(State::ExtraShaderDescriptors::EffectShadows);

			if (auto* shaderProperty = static_cast<RE::BSShaderProperty*>(pass->geometry->GetGeometryRuntimeData().shaderProperty.get())) {
				if (shaderProperty->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kUniformScale)) {
					state->permutationData.ExtraShaderDescriptor |= static_cast<uint32_t>(State::ExtraShaderDescriptors::EffectShadows);
				}
			}
			if (globals::game::isVR)
				CSX::Api::ActivateAcceptedDrawGeometry(pass);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};
}

namespace SkyExtensions
{
	struct BSSkyShader_SetupGeometry
	{
		static void thunk(RE::BSShader* shader, RE::BSRenderPass* pass, uint32_t renderFlags)
		{
			globals::state->UpdateSkyShaderPermutation(pass);
			func(shader, pass, renderFlags);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSSkyShader_RestoreGeometry
	{
		static void thunk(RE::BSShader* shader, RE::BSRenderPass* pass, uint32_t renderFlags)
		{
			globals::state->RestoreSkyShaderBindings();
			func(shader, pass, renderFlags);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};
}

namespace LightingExtensions
{
	struct BSLightingShader_SetupGeometry
	{
		static void thunk(RE::BSShader* shader, RE::BSRenderPass* pass, uint32_t renderFlags)
		{
			TerrainSeams::GetInstance().Restore();
			globals::state->UpdateLightingShaderPermutation(pass);
			if (pass && (globals::state->modifiedPixelDescriptor & static_cast<uint32_t>(SIE::ShaderCache::LightingShaderFlags::LandscapeSeams)))
				TerrainSeams::GetInstance().Bind(pass->geometry);
			CharacterCategoryAuthoring::Update(pass);
			globals::features::terrainVariation.UpdateMeshPermutation(pass);

			if (globals::game::isVR)
				CSX::Api::BeginAcceptedDrawGeometry(pass);
#ifdef DEVBENCH_BRIDGE_ENABLED
			auto& renderMap = CSX::RenderMap::GetRuntime();
			[[maybe_unused]] CSX::RenderMap::Collector::ScopeGuard renderMapScope;
			if (renderMap.IsCapturing()) {
				if (globals::state)
					renderMap.SetCpuFrame(globals::state->frameCount);
				renderMapScope = renderMap.EnterGeometry(
					BuildRenderMapGeometryBoundary(shader, pass, renderFlags, RE::BSShader::Type::Lighting));
			}
#endif
			auto* geometryOwner = globals::game::isVR && pass && pass->geometry ? pass->geometry->GetUserData() : nullptr;
			if (geometryOwner && geometryOwner->Is(RE::FormType::ActorCharacter))
				VRRigidMotionHistory::SetupGeometry(shader, pass, renderFlags, geometryOwner, func.get());
			else
				func(shader, pass, renderFlags);

			auto state = globals::state;

			state->UpdateProjectedTexturePermutation(pass);
			state->permutationData.ExtraShaderDescriptor &= ~static_cast<uint32_t>(State::ExtraShaderDescriptors::IsTree);

			if (globals::features::skin.loaded)
				globals::features::skin.BeginPass(pass);

			if (globals::features::detailMaps.IsEnabled())
				globals::features::detailMaps.BeginPass(shader, pass);

			if (!globals::game::isVR && pass && pass->geometry)
				geometryOwner = pass->geometry->GetUserData();
			if (geometryOwner)
				if (auto baseObject = geometryOwner->GetBaseObject())
					if (baseObject->As<RE::TESObjectTREE>())
						state->permutationData.ExtraShaderDescriptor |= static_cast<uint32_t>(State::ExtraShaderDescriptors::IsTree);
			if (globals::game::isVR)
				CSX::Api::ActivateAcceptedDrawGeometry(pass);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};
}

template <unsigned ShaderKind>
struct AcceptedDrawRestoreGeometry
{
	static void thunk(RE::BSShader* a_shader, RE::BSRenderPass* a_pass, uint32_t a_flags)
	{
		if constexpr (ShaderKind == 1) {
			globals::features::skin.EndPass();
			if (globals::features::detailMaps.HasActivePass())
				globals::features::detailMaps.EndPass();
			TerrainSeams::GetInstance().Restore();
		}
		if (globals::game::isVR)
			CSX::Api::SuspendAcceptedDrawGeometry();
		func(a_shader, a_pass, a_flags);
		if (globals::game::isVR)
			CSX::Api::EndAcceptedDrawGeometry(a_pass);
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

namespace GrassExtensions
{
	struct BSGrassShaderProperty_ctor
	{
		static RE::BSLightingShaderProperty* thunk(RE::BSLightingShaderProperty* property)
		{
			const uint64_t stackPointer = reinterpret_cast<uint64_t>(_AddressOfReturnAddress());
			const uint64_t lightingPropertyAddress = stackPointer + (REL::Module::IsAE() ? 0x68 : 0x70);
			auto* lightingProperty = *reinterpret_cast<RE::BSLightingShaderProperty**>(lightingPropertyAddress);

			RE::BSLightingShaderProperty* grassProperty = func(property);
			globals::features::truePBR.SetupGrassMaterial(lightingProperty, grassProperty);

			if (lightingProperty->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kEffectLighting)) {
				grassProperty->SetFlags(RE::BSShaderProperty::EShaderPropertyFlag8::kEffectLighting, true);
			}

			return grassProperty;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSGrassShader_SetupGeometry
	{
		static void SetupNativeGeometry(RE::BSShader* shader, RE::BSRenderPass* pass, uint32_t renderFlags)
		{
			func(shader, pass, renderFlags);
			GrassPlacement::PrepareNativeGeometry();
			const auto& grass = globals::features::grassOptimizations;
			if (grass.loaded && grass.IsEnabled()) {
				// Depth and color need the same sampler, including native fallback and batch re-preparation.
				auto* shadowState = globals::game::shadowState;
				shadowState->SetPSTextureAddressMode(0, RE::BSGraphics::TextureAddressMode::kClampSClampT);
				shadowState->SetPSTextureFilterMode(0, RE::BSGraphics::TextureFilterMode::kAnisotropic);
			}
		}

		static void PrepareDrawState(RE::BSRenderPass* pass)
		{
			auto state = globals::state;

			state->permutationData.ExtraShaderDescriptor &= ~static_cast<uint32_t>(State::ExtraShaderDescriptors::GrassSphereNormal);
			state->permutationData.ExtraShaderDescriptor &= ~static_cast<uint32_t>(State::ExtraShaderDescriptors::PBRGrass);
			state->permutationData.ExtraShaderDescriptor &= ~static_cast<uint32_t>(State::ExtraShaderDescriptors::PBRGrassShading);
			const auto& lighting = globals::features::grassLighting;
			state->permutationData.EnableGrassLightingModel = lighting.loaded && lighting.settings.Enabled && lighting.settings.EnableNewLightingModel;
			state->permutationData.GrassCanopyHeight = 0;
			if (state->permutationData.EnableGrassLightingModel && pass && pass->geometry) {
				const auto& bound = pass->geometry->GetModelData().modelBound;
				state->permutationData.GrassCanopyHeight = GrassLighting::GetCanopyHeight(bound.center.z, bound.radius);
			}

			if (auto* shaderProperty = pass && pass->geometry ? static_cast<RE::BSShaderProperty*>(pass->geometry->GetGeometryRuntimeData().shaderProperty.get()) : nullptr) {
				if (globals::features::truePBR.IsPBRGrassMaterial(shaderProperty->material)) {
					state->permutationData.ExtraShaderDescriptor |= static_cast<uint32_t>(State::ExtraShaderDescriptors::PBRGrass);
					if (globals::features::truePBR.IsPBRGrassEnabled())
						state->permutationData.ExtraShaderDescriptor |= static_cast<uint32_t>(State::ExtraShaderDescriptors::PBRGrassShading);
				}
				if (shaderProperty->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kEffectLighting)) {
					state->permutationData.ExtraShaderDescriptor |= static_cast<uint32_t>(State::ExtraShaderDescriptors::GrassSphereNormal);
				}
			}
		}

		static void thunk(RE::BSShader* shader, RE::BSRenderPass* pass, uint32_t renderFlags)
		{
#ifdef DEVBENCH_BRIDGE_ENABLED
			auto& renderMap = CSX::RenderMap::GetRuntime();
			[[maybe_unused]] CSX::RenderMap::Collector::ScopeGuard renderMapScope;
			if (renderMap.IsCapturing()) {
				if (globals::state)
					renderMap.SetCpuFrame(globals::state->frameCount);
				renderMapScope = renderMap.EnterGeometry(
					BuildRenderMapGeometryBoundary(shader, pass, renderFlags, RE::BSShader::Type::Grass));
			}
#endif
			if (globals::features::grassOptimizations.GetRenderer().TryPrepareRetainedGeometry(pass, shader, renderFlags, SetupNativeGeometry, PrepareDrawState))
				return;
			// Native setup advances property history before CPU shader constants may be readable.
			auto* const windProperty = pass ? pass->shaderProperty : nullptr;
			std::optional<uint32_t> nativeWindTimer;
			if (windProperty) {
				auto* property = static_cast<RE::BSGrassShaderProperty*>(windProperty);
				nativeWindTimer = GrassRuntime::GetPropertyData(property, globals::game::isVR).windTimer;
			}
			SetupNativeGeometry(shader, pass, renderFlags);
			if (pass && pass->shaderProperty != windProperty)
				nativeWindTimer.reset();

			PrepareDrawState(pass);
			globals::features::grassOptimizations.PrepareGeometry(pass, shader, renderFlags, SetupNativeGeometry, nativeWindTimer);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSGrassShader_RestoreGeometry
	{
		static void thunk(RE::BSShader* shader, RE::BSRenderPass* pass, uint32_t renderFlags)
		{
			globals::features::grassOptimizations.GetRenderer().FinishGeometry(pass);
			func(shader, pass, renderFlags);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSGrassShader_SetupTechnique
	{
		static bool thunk(RE::BSShader* shader, uint32_t technique)
		{
			auto* state = globals::state;
			state->selectedCustomPixelShaderType = RE::BSShader::Type::None;
			const bool ready = func(shader, technique);
			auto* cache = globals::shaderCache;
			const bool needsCustomPair = globals::features::adaptiveBrightness.loaded || globals::features::grassOptimizations.loaded ||
			                             (globals::features::truePBR.loaded && globals::features::grassLighting.loaded);
			if (!ready || !needsCustomPair ||
				!cache->IsEnabled() || !state->ShaderEnabled(RE::BSShader::Type::Grass))
				return ready;
			auto* vertex = cache->GetVertexShader(*shader, state->modifiedVertexDescriptor);
			auto* pixel = cache->GetPixelShader(*shader, state->modifiedPixelDescriptor, SIE::ShaderCache::PixelShaderLookup::Draw);
			if (state->deferredPixelShaderMissing)
				return false;
			if (vertex && pixel) {
				// Native setup must address the reflected constants of the bound grass pair.
				globals::d3d::context->VSSetShader(reinterpret_cast<ID3D11VertexShader*>(vertex->shader), nullptr, 0);
				globals::d3d::context->PSSetShader(reinterpret_cast<ID3D11PixelShader*>(pixel->shader), nullptr, 0);
				state->selectedCustomPixelShaderType = RE::BSShader::Type::Grass;
				*globals::game::currentVertexShader = vertex;
				*globals::game::currentPixelShader = pixel;
				globals::game::stateUpdateFlags->set(RE::BSGraphics::DIRTY_VERTEX_DESC);
			} else {
				if (auto* deferred = globals::deferred; pixel && deferred && deferred->deferredPass) {
					// A missing custom vertex stage must not restore native outputs into the G-buffer.
					deferred->InvalidateCharacterCategoryCapture();
					return false;
				}
				auto* nativeVertex = *globals::game::currentVertexShader;
				auto* nativePixel = *globals::game::currentPixelShader;
				globals::d3d::context->VSSetShader(nativeVertex ? reinterpret_cast<ID3D11VertexShader*>(nativeVertex->shader) : nullptr, nullptr, 0);
				globals::d3d::context->PSSetShader(nativePixel ? reinterpret_cast<ID3D11PixelShader*>(nativePixel->shader) : nullptr, nullptr, 0);
				state->selectedCustomPixelShaderType = RE::BSShader::Type::None;
			}
			return ready;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	class GrassBaseMaterial final : public RE::BSLightingShaderMaterialBase
	{
	public:
		RE::BSShaderMaterial* Create() override
		{
			return CreateMaterial(RE::BSShaderMaterial::Feature::kDefault);
		}
	};
	static_assert(sizeof(GrassBaseMaterial) == sizeof(RE::BSLightingShaderMaterialBase));

	struct BSGrassShader_SetupMaterial
	{
		static void thunk(RE::BSShader* shader, const RE::BSLightingShaderMaterialBase* material)
		{
			auto& pbr = globals::features::truePBR;
			if (!pbr.IsPBRGrassMaterial(material)) {
				func(shader, material);
				return;
			}
			// Native grass reads the base material layout, even with PBR shading disabled.
			GrassBaseMaterial legacyMaterial;
			legacyMaterial.CopyMembers(const_cast<RE::BSLightingShaderMaterialBase*>(material));
			func(shader, &legacyMaterial);
			pbr.SetupGrassShaderMaterial(shader, material);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};
}

namespace WaterBlendHistory
{
	struct BSImagespaceShader_Render
	{
		static void thunk(void* imageSpaceShader, RE::BSTriShape* shape, RE::ImageSpaceEffectParam* param)
		{
			if (const auto shadowState = globals::game::shadowState; shadowState && globals::game::renderer && globals::d3d::context) {
				GET_INSTANCE_MEMBER(renderTargets, shadowState)

				const auto target = renderTargets[1];
				if (target != RE::RENDER_TARGET::kNONE) {
					const auto rtv = globals::game::renderer->GetRuntimeData().renderTargets[target].RTV;
					if (rtv) {
						// Clear stale coverage left by discarded non-water pixels.
						constexpr float clearColor[4] = { 0.f, 0.f, 0.f, 0.f };
						globals::d3d::context->ClearRenderTargetView(REX::W32::AsReal(rtv), clearColor);
					}
				}
			}

			func(imageSpaceShader, shape, param);
		}

		static inline REL::Relocation<decltype(thunk)> func;
	};
}

struct IDXGISwapChain_Present
{
	static void LogFirstPresentFailure(HRESULT result)
	{
		static std::atomic_flag reported = ATOMIC_FLAG_INIT;
		if (SUCCEEDED(result) || reported.test_and_set(std::memory_order_relaxed))
			return;

		const auto* state = globals::state;
		auto* primaryDevice = globals::d3d::device;
		const HRESULT deviceReason = primaryDevice ? primaryDevice->GetDeviceRemovedReason() : E_POINTER;
		const auto transition = globals::game::isVR ?
		                            globals::features::upscaling.GetVRRenderScaleTransitionSnapshot() :
		                            Upscaling::VRRenderScaleTransitionSnapshot{};
		logger::info("[Present] First failure HRESULT=0x{:08X} primaryDeviceAvailable={} primaryDeviceRemovedReason=0x{:08X} frame={} transitionState={} targetEpoch={} transitionRevision={}",
			static_cast<std::uint32_t>(result), primaryDevice != nullptr, static_cast<std::uint32_t>(deviceReason),
			state ? state->frameCount : 0,
			globals::game::isVR ? Upscaling::GetVRRenderScaleTransitionStateName(transition.state) : "not-applicable",
			transition.targetEpoch, transition.revision);
		// A native device-loss abort can follow before the next periodic log flush.
		if (auto log = spdlog::default_logger())
			log->flush();
	}

	static HRESULT WINAPI thunk(IDXGISwapChain* This, UINT SyncInterval, UINT Flags)
	{
		// Flat-screen status probes must not draw or advance frame accounting.
		if (!globals::game::isVR && (Flags & DXGI_PRESENT_TEST) != 0) {
			const HRESULT result = func(This, SyncInterval, Flags);
			if (FAILED(result))
				LogFirstPresentFailure(result);
			return result;
		}

#ifdef DEVBENCH_BRIDGE_ENABLED
#	if defined(NVPERF_ENABLED)
		NvPerf::OnPresentBegin();
#	endif
		CSX::Diagnostics::Stutters::Scope stutterPresent("DXGI::PresentHook", CSX::Diagnostics::Stutters::Boundary::Present);
#endif
		auto state = globals::state;
		const bool armStartupMenuBlurSource =
			!state->startupMenuBlurSourceReady &&
			state->startupMenuInitializationComplete.load(std::memory_order_acquire);

		const bool frameDiagActive = ShouldRecordCSFramePhaseDiag();
		const uint64_t presentBeginTicks = frameDiagActive ? ReadFrameDiagCounterTicks() : 0;
		static uint64_t previousPresentBeginTicks = 0;
		const uint64_t previousTicks = frameDiagActive ? previousPresentBeginTicks : 0;
		if (frameDiagActive)
			previousPresentBeginTicks = presentBeginTicks;

		auto menu = globals::menu;
		if (frameDiagActive) {
			const uint32_t completedFrame = state ? state->frameCount : 0;
			const double intervalMs = previousTicks != 0 ? ConvertFrameDiagTicksToMilliseconds(presentBeginTicks - previousTicks) : 0.0;
			FlushCSFrameHookPhaseDiag(completedFrame, intervalMs);
		}
		globals::features::upscaling.PresentVRMenuDesktopMirror(This);
#ifdef DEVBENCH_BRIDGE_ENABLED
		VRRenderScaleDevBenchBridge::ProcessRendererCommands();
#endif
		state->Reset();
		if (globals::game::isVR)
			CSX::Api::AdvanceAcceptedDrawFrame(globals::d3d::context);
		menu->DrawOverlay();
		globals::features::performanceOverlay.UpdateRenderTargetCapture();
		globals::features::screenshotFeature.OnBeforePresent(This);
		globals::features::screenshotFeature.DrawPostCaptureIndicator();

		const uint64_t beforePresentTicks = frameDiagActive ? ReadFrameDiagCounterTicks() : 0;
		const bool flatPresent = !globals::game::isVR &&
		                         globals::profiler->BeginFlatPresent(state->frameCount - 1, Flags,
									 !globals::features::upscaling.IsFrameGenerationDx12PathActive());
		HRESULT retval;
		{
#ifdef DEVBENCH_BRIDGE_ENABLED
			CSX::Diagnostics::Stutters::Scope stutterDriver("DXGI::PresentDriver");
#endif
			retval = func(This, SyncInterval, Flags);
		}
		if (FAILED(retval))
			LogFirstPresentFailure(retval);
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (FAILED(retval))
			CSX::Diagnostics::GpuCrash::ReportFailure(retval, "DXGI::Present");
		else
			CSX::Diagnostics::GpuCrash::Checkpoint("DXGI::Present returned");
#endif
		if (flatPresent)
			globals::profiler->CompleteFlatPresent(retval);
		const uint64_t afterPresentTicks = frameDiagActive ? ReadFrameDiagCounterTicks() : 0;
		if (SUCCEEDED(retval) && armStartupMenuBlurSource)
			state->startupMenuBlurSourceReady = true;

		TracyD3D11Collect(state->tracyCtx);
#if defined(DEVBENCH_BRIDGE_ENABLED) && defined(NVPERF_ENABLED)
		NvPerf::OnPresentEnd();
#endif
		if (frameDiagActive)
			LogFrameIntervalSpikeIfNeeded(presentBeginTicks, previousTicks, beforePresentTicks, afterPresentTicks, retval);

		return retval;
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

decltype(&CreateDXGIFactory) ptrCreateDXGIFactory;

HRESULT WINAPI hk_CreateDXGIFactory(REFIID, void** ppFactory)
{
	return ptrCreateDXGIFactory(__uuidof(IDXGIFactory4), ppFactory);
}

decltype(&D3D11CreateDeviceAndSwapChain) ptrD3D11CreateDeviceAndSwapChain;

HRESULT WINAPI hk_D3D11CreateDeviceAndSwapChain(
	IDXGIAdapter* pAdapter,
	D3D_DRIVER_TYPE DriverType,
	HMODULE Software,
	UINT Flags,
	[[maybe_unused]] const D3D_FEATURE_LEVEL* pFeatureLevels,
	[[maybe_unused]] UINT FeatureLevels,
	UINT SDKVersion,
	DXGI_SWAP_CHAIN_DESC* pSwapChainDesc,
	IDXGISwapChain** ppSwapChain,
	ID3D11Device** ppDevice,
	D3D_FEATURE_LEVEL* pFeatureLevel,
	ID3D11DeviceContext** ppImmediateContext)
{
	DXGI_ADAPTER_DESC adapterDesc;
	pAdapter->GetDesc(&adapterDesc);
	globals::state->SetAdapterDescription(adapterDesc.Description);

	const D3D_FEATURE_LEVEL featureLevel = D3D_FEATURE_LEVEL_11_1;

	auto ret = ptrD3D11CreateDeviceAndSwapChain(pAdapter,
		DriverType,
		Software,
		Util::ThreadSafeDeviceFlags(Flags),
		&featureLevel,
		1,
		SDKVersion,
		pSwapChainDesc,
		ppSwapChain,
		ppDevice,
		pFeatureLevel,
		ppImmediateContext);

	const auto validationResult = Util::ValidateDeviceCreation(ret, ppDevice, ppImmediateContext, ppSwapChain);
	if (SUCCEEDED(ret) && FAILED(validationResult))
		logger::error("D3D11 immediate-context validation failed: 0x{:08X}", static_cast<uint32_t>(validationResult));
	return validationResult;
}

namespace
{
	thread_local bool grassCommitRequested = false;
	thread_local GrassDrawState::Cache grassCommitCache;

	void CommitNativeGraphicsState(bool isCompute)
	{
		const bool grass = std::exchange(grassCommitRequested, false);
		// Preparation has not supplied the draw's mesh descriptor, even on the fallback route.
		const GrassDrawState::DeferredInputLayout deferLayout(
			grass && !isCompute ? globals::game::stateUpdateFlags : nullptr, RE::BSGraphics::DIRTY_VERTEX_DESC);
		if (!grass || isCompute || !globals::game::shadowState || !globals::d3d::context ||
			!globals::state->currentShader || globals::state->currentShader->shaderType != RE::BSShader::Type::Grass) {
			grassCommitCache.ready = false;
			Hooks::BSGraphics_SetDirtyStates::func(isCompute);
			return;
		}
		const auto commit = [&](auto& state) {
			uint32_t otherDirty = state.PSSamplerModifiedBits | state.CSResourceModifiedBits |
			                      state.CSSamplerModifiedBits | state.CSUAVModifiedBits;
			if constexpr (requires { state.OMUAVModifiedBits; state.SRVModifiedBits; })
				otherDirty |= state.OMUAVModifiedBits | state.SRVModifiedBits;
			const GrassDrawState::Identity identity{ globals::d3d::context, state.currentVertexShader,
				state.currentPixelShader, globals::state->frameCount };
			const auto bindTextures = [&](uint32_t first, uint32_t count) {
				globals::d3d::context->PSSetShaderResources(first, count,
					reinterpret_cast<ID3D11ShaderResourceView* const*>(&state.PSTexture[first]));
			};
			GrassDrawState::Commit(grassCommitCache, identity, state.stateUpdateFlags, RE::BSGraphics::ShaderFlags::DIRTY_ALPHA_TEST_REF, state.PSResourceModifiedBits, otherDirty, state.alphaTestRef, [] { Hooks::BSGraphics_SetDirtyStates::func(false); }, bindTextures);
		};
		if (globals::game::isVR)
			commit(globals::game::shadowState->GetVRRuntimeData());
		else
			commit(globals::game::shadowState->GetRuntimeData());
	}
}

void Hooks::ResetGrassDrawState() noexcept
{
	grassCommitCache.ready = false;
}

void Hooks::CommitGrassDrawState()
{
	const bool previous = std::exchange(grassCommitRequested, true);
	const SKSE::stl::scope_exit restore([&]() noexcept { grassCommitRequested = previous; });
	static REL::Relocation<void (*)(uint32_t)> setDirtyStates{ REL::RelocationID(75580, 77386) };
	try {
		setDirtyStates(0);
	} catch (...) {
		ResetGrassDrawState();
		throw;
	}
}

void Hooks::BSGraphics_SetDirtyStates::thunk(bool isCompute)
{
	// Release owned bindings before native state updates can replace their saved values.
	globals::state->RestoreSkyShaderBindings();
	const auto callerRva = static_cast<uint32_t>(reinterpret_cast<std::uintptr_t>(_ReturnAddress()) - REL::Module::get().base());
	if (!ShouldRecordCSFramePhaseDiag()) {
		CommitNativeGraphicsState(isCompute);
		globals::features::terrainBlending.OnSetDirtyStates(isCompute, callerRva);
		globals::state->Draw(isCompute);
		GrassPlacement::ApplyNativeBinding(isCompute);
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (globals::features::upscaling.IsNeuralRenderingEnabled())
			NeuralRendering::Color::ExposureCapture::Instance().ObserveGraphicsStateFlush(globals::d3d::context, isCompute);
#endif
		return;
	}

	const uint32_t frame = globals::state ? globals::state->frameCount : 0;
	RecordCSFrameHookCall(frame, isCompute);

	const uint64_t totalStartTicks = ReadFrameDiagCounterTicks();
	uint64_t phaseStartTicks = totalStartTicks;
	CommitNativeGraphicsState(isCompute);
	uint64_t phaseEndTicks = ReadFrameDiagCounterTicks();
	RecordCSFrameHookPhase(CSFrameHookPhase::SetDirtyStatesOriginal, frame, phaseEndTicks - phaseStartTicks);

	phaseStartTicks = phaseEndTicks;
	globals::features::terrainBlending.OnSetDirtyStates(isCompute, callerRva);
	phaseEndTicks = ReadFrameDiagCounterTicks();
	RecordCSFrameHookPhase(CSFrameHookPhase::TerrainOnSetDirtyStates, frame, phaseEndTicks - phaseStartTicks);

	phaseStartTicks = phaseEndTicks;
	globals::state->Draw(isCompute);
	GrassPlacement::ApplyNativeBinding(isCompute);
	phaseEndTicks = ReadFrameDiagCounterTicks();
	RecordCSFrameHookPhase(CSFrameHookPhase::StateDraw, frame, phaseEndTicks - phaseStartTicks);
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (globals::features::upscaling.IsNeuralRenderingEnabled())
		NeuralRendering::Color::ExposureCapture::Instance().ObserveGraphicsStateFlush(globals::d3d::context, isCompute);
#endif
	RecordCSFrameHookPhase(CSFrameHookPhase::SetDirtyStatesTotal, frame, ReadFrameDiagCounterTicks() - totalStartTicks);
}

struct ID3D11Device_CreateVertexShader
{
	static HRESULT thunk(ID3D11Device* This, const void* pShaderBytecode, SIZE_T BytecodeLength, ID3D11ClassLinkage* pClassLinkage, ID3D11VertexShader** ppVertexShader)
	{
		HRESULT hr = func(This, pShaderBytecode, BytecodeLength, pClassLinkage, ppVertexShader);
#ifdef DEVBENCH_BRIDGE_ENABLED
		return Util::ObserveSuccessfulShaderCreation(hr, ppVertexShader, [&](auto* a_shader) {
			RegisterShaderBytecode(CSX::RenderMap::ShaderStage::kVertex, a_shader, pShaderBytecode, BytecodeLength);
		});
#else
		if (SUCCEEDED(hr) && ppVertexShader && *ppVertexShader)
			RegisterShaderBytecode(*ppVertexShader, pShaderBytecode, BytecodeLength);
		return hr;
#endif
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

#ifdef DEVBENCH_BRIDGE_ENABLED
struct ID3D11Device_CreateTexture2D
{
	static HRESULT STDMETHODCALLTYPE thunk(
		ID3D11Device* a_device,
		const D3D11_TEXTURE2D_DESC* a_desc,
		const D3D11_SUBRESOURCE_DATA* a_initialData,
		ID3D11Texture2D** a_texture)
	{
		HRESULT result;
		{
			CSX::Diagnostics::Stutters::AssetScope asset(CSX::Diagnostics::Stutters::AssetKind::Texture, {}, "Texture::CreateD3DResource");
			result = func(a_device, a_desc, a_initialData, a_texture);
			asset.Result(SUCCEEDED(result), result);
			if (a_desc)
				asset.Dimensions(a_desc->Width, a_desc->Height, a_desc->MipLevels, static_cast<std::uint32_t>(a_desc->Format));
		}
		if (SUCCEEDED(result) && a_desc && a_texture && *a_texture) {
			Diagnostics::D3DTextureLifetimeTracker::OnTextureCreated(
				*a_texture,
				*a_desc,
				reinterpret_cast<std::uintptr_t>(_ReturnAddress()));
		}
		return result;
	}
	static inline REL::Relocation<decltype(thunk)> func;
};
#endif

struct ID3D11Device_CreatePixelShader
{
	static HRESULT STDMETHODCALLTYPE thunk(ID3D11Device* This, const void* pShaderBytecode, SIZE_T BytecodeLength, ID3D11ClassLinkage* pClassLinkage, ID3D11PixelShader** ppPixelShader)
	{
		HRESULT hr = func(This, pShaderBytecode, BytecodeLength, pClassLinkage, ppPixelShader);
#ifdef DEVBENCH_BRIDGE_ENABLED
		return Util::ObserveSuccessfulShaderCreation(hr, ppPixelShader, [&](auto* a_shader) {
			RegisterShaderBytecode(CSX::RenderMap::ShaderStage::kPixel, a_shader, pShaderBytecode, BytecodeLength);
		});
#else
		if (SUCCEEDED(hr) && ppPixelShader && *ppPixelShader)
			RegisterShaderBytecode(*ppPixelShader, pShaderBytecode, BytecodeLength);
		return hr;
#endif
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

#ifdef DEVBENCH_BRIDGE_ENABLED
struct ID3D11Device_CreateComputeShader
{
	static HRESULT STDMETHODCALLTYPE thunk(
		ID3D11Device* This,
		const void* pShaderBytecode,
		SIZE_T BytecodeLength,
		ID3D11ClassLinkage* pClassLinkage,
		ID3D11ComputeShader** ppComputeShader)
	{
		const HRESULT hr = func(This, pShaderBytecode, BytecodeLength, pClassLinkage, ppComputeShader);
		return Util::ObserveSuccessfulShaderCreation(hr, ppComputeShader, [&](auto* a_shader) {
			RegisterShaderBytecode(CSX::RenderMap::ShaderStage::kCompute, a_shader, pShaderBytecode, BytecodeLength);
		});
	}
	static inline REL::Relocation<decltype(thunk)> func;
};
#endif

#ifdef DEVBENCH_BRIDGE_ENABLED
struct ID3D11Device_CreateDeferredContext
{
	static HRESULT STDMETHODCALLTYPE thunk(
		ID3D11Device* a_device, UINT a_contextFlags,
		ID3D11DeviceContext** a_deferredContext)
	{
		const auto result = func(a_device, a_contextFlags, a_deferredContext);
		if (SUCCEEDED(result) && a_deferredContext && *a_deferredContext) {
			CSX::RenderMap::GetRuntime().RegisterDeferredContext(
				reinterpret_cast<std::uintptr_t>(*a_deferredContext), a_contextFlags);
		}
		return result;
	}
	static inline REL::Relocation<decltype(thunk)> func;
};
#endif

struct ID3D11Device_CreateSamplerState
{
	static HRESULT STDMETHODCALLTYPE thunk(ID3D11Device* This, D3D11_SAMPLER_DESC* pSamplerDesc, ID3D11SamplerState** ppSamplerState)
	{
		// Limit Anisotropy to 8x for performance
		D3D11_SAMPLER_DESC descCopy = *pSamplerDesc;  // make a copy, pSamplerDesc is supposed to be immutable
		descCopy.MaxAnisotropy = std::min(descCopy.MaxAnisotropy, 8u);
		return func(This, &descCopy, ppSamplerState);
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

/** @brief Clears failed buffer outputs left untouched by RenderDoc. */
struct ID3D11Device_CreateBuffer
{
	static HRESULT STDMETHODCALLTYPE thunk(ID3D11Device* a_device, const D3D11_BUFFER_DESC* a_desc, const D3D11_SUBRESOURCE_DATA* a_initialData, ID3D11Buffer** a_buffer)
	{
		const HRESULT result = func(a_device, a_desc, a_initialData, a_buffer);
		if (FAILED(result) && a_buffer)
			*a_buffer = nullptr;
		return result;
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

struct BSShaderRenderTargets_Create
{
	/**
	 * @brief Calls the original render target creation function and reinitializes global rendering state.
	 *
	 * Invokes the original function, then reinitializes global state and performs necessary setup for rendering targets.
	 */
	static void thunk()
	{
		RecreateAndSetupFull();
	}

	static bool CanSetupRenderingResources()
	{
		return globals::game::renderer &&
		       globals::state &&
		       globals::deferred &&
		       globals::d3d::device &&
		       globals::d3d::context;
	}

	static void PrepareCreatedRenderTargets()
	{
		globals::ReInit();
		globals::InstallD3DHooks(globals::d3d::context);
		globals::features::reverseZ.PrepareDepthTargets();
	}

	static bool RecreateAndSetupFull()
	{
		{
			const std::unique_lock recreateLock(
				g_renderTargetRecreationMutex);
			if (globals::state)
				globals::state->InvalidateRenderTargetResourcePublication();
			globals::features::upscaling.CreateEngineTargetsWithOwnership([] { func(); });
			PrepareCreatedRenderTargets();
		}
		if (!CanSetupRenderingResources())
			return false;
		// Cold target creation precedes the outer renderer-init hook's return.
		InitializeGraphicsAdapterInfoOnce(globals::d3d::device);
		globals::state->Setup();
		return true;
	}

	static bool RecreateAndSetupRenderTargetResources(
		Hooks::VRRenderTargetRecreatePreparation a_beforeEngineCreate,
		Hooks::VRRenderTargetRecreateMutationEntered a_onEngineCreateEntered,
		Hooks::VRRenderTargetRecreateCheckpoint a_afterEngineCreate,
		void* a_context,
		bool* a_engineCreateEntered)
	{
		{
			const std::unique_lock recreateLock(
				g_renderTargetRecreationMutex);
			try {
				if (a_beforeEngineCreate)
					a_beforeEngineCreate(a_context);
				if (globals::state)
					globals::state->InvalidateRenderTargetResourcePublication();
				if (a_onEngineCreateEntered)
					a_onEngineCreateEntered(a_context);
				if (a_engineCreateEntered)
					*a_engineCreateEntered = true;
				func();
				PrepareCreatedRenderTargets();
			} catch (...) {
				// Offered resources must be reclaimed while recreation still owns
				// the unique table lock. Reachability is untrusted on this path.
				if (a_afterEngineCreate)
					(void)a_afterEngineCreate(a_context, true);
				throw;
			}
			if (a_afterEngineCreate &&
				!a_afterEngineCreate(a_context, false)) {
				return false;
			}
		}
		if (!CanSetupRenderingResources())
			return false;
		globals::state->SetupRenderTargetResources();
		return true;
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

namespace
{
	struct AntiLag2BeforeInputPoll
	{
		static void thunk(RE::BSInputDeviceManager* a_manager, float a_delta)
		{
			globals::features::upscaling.dx12SwapChain.UpdateAntiLag2BeforeInput();
			func(a_manager, a_delta);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};
}

bool Hooks::InstallAntiLag2BeforeInputPoll()
{
	if (REL::Module::IsVR())
		return false;
	if (AntiLag2BeforeInputPoll::func.address())
		return true;
	const auto version = REL::Module::get().version();
	if (version != REL::Version{ 1, 5, 97, 0 } && version != REL::Version{ 1, 6, 1170, 0 } &&
		version != REL::Version{ 1, 7, 104, 0 })
		return false;
	const REL::RelocationID entry(67315, 68617);
	const auto text = REL::Module::get().segment(REL::Segment::textx);
	const auto address = entry.address();
	if (address < text.address() || address >= text.address() + text.size())
		return false;
	return stl::detour_thunk<AntiLag2BeforeInputPoll>(entry) == NO_ERROR;
}

struct BSInputDeviceManager_PollInputDevices
{
	static void thunk(RE::BSTEventSource<RE::InputEvent*>* a_dispatcher, RE::InputEvent* const* a_events)
	{
		// Run Reflex frame pacing as early as possible in the frame loop.
		globals::features::upscaling.streamline.UpdateReflex();

		auto menu = globals::menu;
		const bool shouldSwallowInput = menu->ShouldSwallowInput();
		const bool blockAllDevices = menu->ShouldBlockAllGameInput();

		if (a_events) {
			__try {
				if (auto* inputManager = RE::BSInputDeviceManager::GetSingleton()) {
					if (const auto* mouse = inputManager->GetMouse()) {
						const auto wheelDelta = mouse->GetRuntimeData().dInputNextState.z;
						if (wheelDelta != 0 && HasMouseWheelEvent(*a_events))
							menu->RecordDirectInputWheelDelta(wheelDelta);
					}
				}
			} __except (EXCEPTION_EXECUTE_HANDLER) {
				LogInputHookSafeguardOnce(InputHookSafeguardReason::kMouseWheelReadException, a_dispatcher, TryGetInputEventHead(a_events), false);
			}
			__try {
				menu->ProcessInputEvents(a_events);
			} __except (EXCEPTION_EXECUTE_HANDLER) {
				LogInputHookSafeguardOnce(InputHookSafeguardReason::kProcessInputEventsException, a_dispatcher, TryGetInputEventHead(a_events), false);
			}
		}

		// Startup dialogs block every device; normal menus inspect the whole list
		// so a leading controller event cannot let keyboard or mouse input through.
		const auto blockDecision = GetMenuInputBlockDecision(a_events, blockAllDevices);
		if (blockDecision == MenuInputBlockDecision::kInvalidHead) {
			LogInputHookSafeguardOnce(InputHookSafeguardReason::kInvalidHead, a_dispatcher, nullptr, false);
		} else if (blockDecision == MenuInputBlockDecision::kGetDeviceException) {
			LogInputHookSafeguardOnce(InputHookSafeguardReason::kGetDeviceException, a_dispatcher, TryGetInputEventHead(a_events), false);
		}
		const bool blockedDevice = blockDecision != MenuInputBlockDecision::kAllow;

		// Flying preview needs native input for movement and camera control.
		if (blockedDevice && shouldSwallowInput && !menu->IsPreviewFlying()) {
			LogInputHookSafeguardOnce(InputHookSafeguardReason::kSwallow, a_dispatcher, TryGetInputEventHead(a_events), true);
			constexpr RE::InputEvent* const dummy[] = { nullptr };
			func(a_dispatcher, dummy);
		} else {
			func(a_dispatcher, a_events);
		}

		globals::features::screenshotFeature.SuppressVanillaMultiScreenshot();
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

namespace Hooks
{
#ifdef DEVBENCH_BRIDGE_ENABLED
	class VRFaceGenTintAssignmentBridge : public Xbyak::CodeGenerator
	{
	public:
		VRFaceGenTintAssignmentBridge(std::uintptr_t a_callback, std::uintptr_t a_originalAssignment)
		{
			// At the native call site RCX is the material's tintTexture slot and
			// RDX is the generated NiSourceTexture. The containing FaceGen function
			// keeps the node, head part, and NPC in RSI, R13, and RDI respectively.
			// Preserve the original two arguments across the diagnostic callback,
			// then tail-call Skyrim's unmodified smart-pointer assignment helper.
			sub(rsp, 0x38);
			mov(qword[rsp + 0x28], rcx);
			mov(qword[rsp + 0x30], rdx);
			mov(r8, rsi);
			mov(r9, r13);
			mov(qword[rsp + 0x20], rdi);
			mov(rax, a_callback);
			call(rax);
			mov(rcx, qword[rsp + 0x28]);
			mov(rdx, qword[rsp + 0x30]);
			add(rsp, 0x38);
			mov(rax, a_originalAssignment);
			jmp(rax);
		}
	};

	void InstallVRFaceGenTintAssignmentDiagnostic()
	{
		if (!REL::Module::IsVR())
			return;
		if (REL::Module::get().version() != SKSE::RUNTIME_VR_1_4_15) {
			logger::error(
				"[Texture lifetime] FaceGen owner hook not installed: unsupported Skyrim VR runtime {}",
				REL::Module::get().version().string());
			return;
		}

		constexpr std::uintptr_t kTintAssignmentCallOffset = 0x3CE;
		const auto prepareHeadPart = REL::RelocationID(26259, 26838).address();
		const auto callsite = prepareHeadPart + kTintAssignmentCallOffset;
		if (*reinterpret_cast<const std::uint8_t*>(callsite) != 0xE8) {
			logger::error(
				"[Texture lifetime] FaceGen owner hook not installed: expected CALL at SkyrimVR+0x{:x}",
				callsite - REL::Module::get().base());
			return;
		}

		std::int32_t displacement{};
		std::memcpy(&displacement, reinterpret_cast<const void*>(callsite + 1), sizeof(displacement));
		const auto originalAssignment = callsite + 5 + displacement;
		const auto expectedAssignment = REL::Offset(0x3E3320).address();
		if (originalAssignment != expectedAssignment) {
			logger::error(
				"[Texture lifetime] FaceGen owner hook not installed: unexpected target SkyrimVR+0x{:x}",
				originalAssignment - REL::Module::get().base());
			return;
		}

		VRFaceGenTintAssignmentBridge code(
			reinterpret_cast<std::uintptr_t>(&Diagnostics::D3DTextureLifetimeTracker::OnFaceGenTintAssigned),
			originalAssignment);
		code.ready();

		auto& trampoline = SKSE::GetTrampoline();
		const auto bridge = reinterpret_cast<std::uintptr_t>(trampoline.allocate(code));
		trampoline.write_call<5>(callsite, bridge);
		logger::info(
			"[Texture lifetime] Installed FaceGen tint owner correlation at SkyrimVR+0x{:x}",
			callsite - REL::Module::get().base());
	}
#endif

	std::shared_mutex& GetRenderTargetRecreationMutex()
	{
		return g_renderTargetRecreationMutex;
	}

	bool RecreateRenderTargets()
	{
		if (!globals::game::renderer || !globals::state || !globals::d3d::device || !globals::d3d::context)
			return false;

		return BSShaderRenderTargets_Create::RecreateAndSetupFull();
	}

	bool RecreateRenderTargetsForVRRenderScale(
		VRRenderTargetRecreatePreparation a_beforeEngineCreate,
		VRRenderTargetRecreateMutationEntered a_onEngineCreateEntered,
		VRRenderTargetRecreateCheckpoint a_afterEngineCreate,
		void* a_context,
		bool* a_engineCreateEntered)
	{
		if (a_engineCreateEntered)
			*a_engineCreateEntered = false;
		if (!globals::game::renderer || !globals::state || !globals::deferred || !globals::d3d::device || !globals::d3d::context)
			return false;

		return BSShaderRenderTargets_Create::RecreateAndSetupRenderTargetResources(
			a_beforeEngineCreate,
			a_onEngineCreateEntered,
			a_afterEngineCreate,
			a_context,
			a_engineCreateEntered);
	}

	struct BSGraphics_Renderer_Init_InitD3D
	{
		static void thunk()
		{
			logger::info("Calling original Init3D");

			func();

			logger::info("Accessing render device information");
			globals::ReInit();
			InitializeGraphicsAdapterInfoOnce(globals::d3d::device);
			const auto validationResult = Util::ValidateImmediateContext(globals::d3d::context);
			if (FAILED(validationResult)) {
				logger::critical("Renderer immediate-context validation failed: 0x{:08X}", static_cast<uint32_t>(validationResult));
				stl::report_and_fail("The graphics context cannot support renderer-owned access. See CSX.log.");
			}
			logger::info("D3D11 immediate context validated; auxiliary access uses native renderer ownership");

			// The driver workaround also covers disabled or unavailable upscaling backends.
			if (globals::game::isVR)
				Util::NvidiaBindingWorkaround::Initialize();

			logger::info("Detouring virtual function tables");
			stl::detour_vfunc<8, IDXGISwapChain_Present>(globals::d3d::swapChain);
#ifdef DEVBENCH_BRIDGE_ENABLED
			stl::detour_vfunc<5, ID3D11Device_CreateTexture2D>(globals::d3d::device);
			CSX::Diagnostics::Stutters::AssetLoadHooks::SetTextureResourceAvailable(true);
#endif

#ifdef DEVBENCH_BRIDGE_ENABLED
			// Creation-time bytecode identity is lightweight render-map provenance.
			// Full bytecode is retained only when Dump Shaders is enabled.
			stl::detour_vfunc<12, ID3D11Device_CreateVertexShader>(globals::d3d::device);
			stl::detour_vfunc<15, ID3D11Device_CreatePixelShader>(globals::d3d::device);
			stl::detour_vfunc<18, ID3D11Device_CreateComputeShader>(globals::d3d::device);
#else
			auto shaderCache = globals::shaderCache;
			if (shaderCache->IsDump()) {
				stl::detour_vfunc<12, ID3D11Device_CreateVertexShader>(globals::d3d::device);
				stl::detour_vfunc<15, ID3D11Device_CreatePixelShader>(globals::d3d::device);
			}
#endif

			stl::detour_vfunc<23, ID3D11Device_CreateSamplerState>(globals::d3d::device);
#ifdef DEVBENCH_BRIDGE_ENABLED
			stl::detour_vfunc<27, ID3D11Device_CreateDeferredContext>(globals::d3d::device);
#endif

			if (GetModuleHandleW(L"renderdoc.dll"))
				stl::detour_vfunc<3, ID3D11Device_CreateBuffer>(globals::d3d::device);

#ifdef DEVBENCH_BRIDGE_ENABLED
			CSX::Diagnostics::GpuCrash::Initialize(globals::d3d::device, globals::d3d::context);
#endif
			globals::InstallD3DHooks(globals::d3d::context);
			globals::features::reverseZ.InstallRuntimeHooks();
			CSX::Api::InitializeAcceptedDrawService(globals::d3d::context);

			globals::menu->Init();
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct WndProcHandler_Hook
	{
		static LRESULT thunk(HWND a_hwnd, UINT a_msg, WPARAM a_wParam, LPARAM a_lParam)
		{
			auto menu = globals::menu;
			if ((a_msg == WM_KILLFOCUS || a_msg == WM_SETFOCUS) && menu->initialized) {
				menu->focusChanged = true;
			}
			if (a_msg == WM_CLOSE) {
				globals::OnGameWindowClose();
			}
			return func(a_hwnd, a_msg, a_wParam, a_lParam);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct RegisterClassA_Hook
	{
		static ATOM thunk(WNDCLASSA* a_wndClass)
		{
			WndProcHandler_Hook::func = reinterpret_cast<uintptr_t>(a_wndClass->lpfnWndProc);
			a_wndClass->lpfnWndProc = &WndProcHandler_Hook::thunk;

			return func(a_wndClass);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct MenuSharedDataFallback
	{
		static void thunk(int64_t a1)
		{
			auto* state = globals::state;
			if (!uploadFailed && state && state->CanUpdateMenuSharedData()) {
				try {
					state->UpdateSharedData(false, false);
				} catch (const std::exception& error) {
					uploadFailed = true;
					logger::error("Menu shared-data fallback disabled until restart: {}", error.what());
				} catch (...) {
					uploadFailed = true;
					logger::error("Menu shared-data fallback disabled until restart: unknown upload failure");
				}
			}
			func(a1);
		}
		// A failed device upload must not be retried merely because a setting changes.
		static inline bool uploadFailed = false;
		static inline REL::Relocation<decltype(thunk)> func;
	};

	void InstallMenuSharedDataFallback()
	{
		static bool attempted = false;
		if (attempted || globals::features::upscaling.HasMenuInterfaceHook())
			return;
		attempted = true;
		if (stl::detour_thunk<MenuSharedDataFallback>(REL::RelocationID(79947, 82084)) == NO_ERROR)
			logger::info("Installed core menu shared-data fallback");
		else
			logger::warn("Menu shared-data fallback unavailable; retaining native interface rendering");
	}

	struct CreateRenderTarget_Main
	{
		static void thunk(RE::BSGraphics::Renderer* This, RE::RENDER_TARGETS::RENDER_TARGET a_target, RE::BSGraphics::RenderTargetProperties* a_properties)
		{
			// Modify in place and restore so chained hooks keep a stable pointer.
			const auto saved = *a_properties;
			globals::state->ModifyRenderTarget(a_target, a_properties);
			func(This, a_target, a_properties);
			*a_properties = saved;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct CreateRenderTarget_Normals
	{
		static void thunk(RE::BSGraphics::Renderer* This, RE::RENDER_TARGETS::RENDER_TARGET a_target, RE::BSGraphics::RenderTargetProperties* a_properties)
		{
			const auto saved = *a_properties;
			globals::state->ModifyRenderTarget(a_target, a_properties);
			func(This, a_target, a_properties);
			*a_properties = saved;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct CreateRenderTarget_NormalsSwap
	{
		static void thunk(RE::BSGraphics::Renderer* This, RE::RENDER_TARGETS::RENDER_TARGET a_target, RE::BSGraphics::RenderTargetProperties* a_properties)
		{
			const auto saved = *a_properties;
			globals::state->ModifyRenderTarget(a_target, a_properties);
			func(This, a_target, a_properties);
			*a_properties = saved;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct CreateRenderTarget_MotionVectors
	{
		static void thunk(RE::BSGraphics::Renderer* This, RE::RENDER_TARGETS::RENDER_TARGET a_target, RE::BSGraphics::RenderTargetProperties* a_properties)
		{
			const auto saved = *a_properties;
			globals::state->ModifyRenderTarget(a_target, a_properties);
			func(This, a_target, a_properties);
			*a_properties = saved;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct CreateRenderTarget_RefractionNormals
	{
		static void thunk(RE::BSGraphics::Renderer* This, RE::RENDER_TARGETS::RENDER_TARGET a_target, RE::BSGraphics::RenderTargetProperties* a_properties)
		{
			const auto saved = *a_properties;
			globals::state->ModifyRenderTarget(a_target, a_properties);
			a_properties->copyable = true;
			func(This, a_target, a_properties);
			*a_properties = saved;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct CreateRenderTarget_UnderwaterMask
	{
		static void thunk(RE::BSGraphics::Renderer* This, RE::RENDER_TARGETS::RENDER_TARGET a_target, RE::BSGraphics::RenderTargetProperties* a_properties)
		{
			const auto saved = *a_properties;
			globals::state->ModifyRenderTarget(a_target, a_properties);
			a_properties->copyable = true;
			func(This, a_target, a_properties);
			*a_properties = saved;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSShader__BeginTechnique_SetVertexShader
	{
		static void thunk(RE::BSGraphics::Renderer*, RE::BSGraphics::VertexShader* a_vertexShader)
		{
			auto state = globals::state;
			auto shaderCache = globals::shaderCache;
			state->techniqueShaderSelection.vertex = nullptr;

			if (!state->settingCustomShader) {
				if (shaderCache->IsEnabled()) {
					auto currentShader = state->currentShader;
					auto type = currentShader->shaderType.get();
					if (state->ShaderEnabled(type) && !UseNativeWaterShaders(*currentShader)) {
						RE::BSGraphics::VertexShader* vertexShader = shaderCache->GetVertexShader(*currentShader, state->modifiedVertexDescriptor);
						if (vertexShader) {
#ifdef DEVBENCH_BRIDGE_ENABLED
							CaptureStageSelection(vertexShader, CSX::RenderMap::ShaderStage::kVertex,
								CSX::RenderMap::ShaderSelectionRoute::kCSXCache);
#endif
							globals::d3d::context->VSSetShader(reinterpret_cast<ID3D11VertexShader*>(vertexShader->shader), NULL, NULL);
							state->techniqueShaderSelection.vertex = vertexShader;
							state->techniqueShaderSelection.vertexDescriptor = state->modifiedVertexDescriptor;
							*globals::game::currentVertexShader = a_vertexShader;
							globals::game::stateUpdateFlags->set(RE::BSGraphics::DIRTY_VERTEX_DESC);
							return;
						}
					}
				}
			}

			globals::game::stateUpdateFlags->set(RE::BSGraphics::DIRTY_VERTEX_DESC);

#ifdef DEVBENCH_BRIDGE_ENABLED
			CaptureStageSelection(a_vertexShader, CSX::RenderMap::ShaderStage::kVertex,
				a_vertexShader ? CSX::RenderMap::ShaderSelectionRoute::kEngine :
								 CSX::RenderMap::ShaderSelectionRoute::kMissing);
#endif
			*globals::game::currentVertexShader = a_vertexShader;
			globals::d3d::context->VSSetShader(reinterpret_cast<ID3D11VertexShader*>(a_vertexShader->shader), NULL, NULL);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSShader__BeginTechnique_SetPixelShader
	{
		static void thunk(RE::BSGraphics::Renderer*, RE::BSGraphics::PixelShader* a_pixelShader)
		{
			auto state = globals::state;
			auto shaderCache = globals::shaderCache;
			state->selectedCustomPixelShaderType = RE::BSShader::Type::None;
			state->techniqueShaderSelection.pixel = nullptr;
			state->techniqueShaderSelection.pixelCleared = false;

			if (!state->settingCustomShader && a_pixelShader) {
				if (shaderCache->IsEnabled()) {
					auto currentShader = state->currentShader;
					auto type = currentShader->shaderType.get();
					if (state->ShaderEnabled(type) && !UseNativeWaterShaders(*currentShader)) {
						RE::BSGraphics::PixelShader* pixelShader = shaderCache->GetPixelShader(*currentShader, state->modifiedPixelDescriptor, SIE::ShaderCache::PixelShaderLookup::Draw);
						using UtilityFlags = SIE::ShaderCache::UtilityShaderFlags;
						constexpr auto paraboloidFlags = static_cast<uint32_t>(UtilityFlags::RenderShadowmap) | static_cast<uint32_t>(UtilityFlags::RenderShadowmapPb);
						const bool paraboloidCaster = type == RE::BSShader::Type::Utility &&
						                              (state->modifiedPixelDescriptor & (paraboloidFlags | static_cast<uint32_t>(UtilityFlags::OpaqueEffect))) == paraboloidFlags;
						// The cutoff interpolant must come from the selected custom vertex stage, even while disabled.
						const auto& selected = state->techniqueShaderSelection;
						const bool compatibleVertex = !paraboloidCaster || (selected.vertex && selected.vertexDescriptor == state->modifiedVertexDescriptor);
						if (pixelShader && compatibleVertex) {
#ifdef DEVBENCH_BRIDGE_ENABLED
							CaptureStageSelection(pixelShader, CSX::RenderMap::ShaderStage::kPixel,
								CSX::RenderMap::ShaderSelectionRoute::kCSXCache);
#endif
							globals::d3d::context->PSSetShader(reinterpret_cast<ID3D11PixelShader*>(pixelShader->shader), NULL, NULL);
							state->techniqueShaderSelection.pixel = pixelShader;
							state->techniqueShaderSelection.pixelDescriptor = state->modifiedPixelDescriptor;
							state->selectedCustomPixelShaderType = type;
							*globals::game::currentPixelShader = a_pixelShader;
#ifdef DEVBENCH_BRIDGE_ENABLED
							if (globals::features::upscaling.IsNeuralRenderingEnabled())
								NeuralRendering::Color::ExposureCapture::Instance().ObservePixelShaderSelection(
									globals::d3d::context, currentShader, a_pixelShader,
									reinterpret_cast<ID3D11PixelShader*>(pixelShader->shader));
#endif
							return;
						}
					}
				}
			}

			if (!state->settingCustomShader && a_pixelShader && state->deferredPixelShaderMissing) {
				*globals::game::currentPixelShader = a_pixelShader;
				return;
			}
			auto* deferred = globals::deferred;
			if (!state->settingCustomShader && a_pixelShader && deferred && deferred->deferredPass &&
				deferred->IsCharacterCategoryEnabled() && state->currentShader &&
				SIE::ShaderCache::GetCharacterCategoryFlag(state->currentShader->shaderType.get()) != 0)
				deferred->InvalidateCharacterCategoryCapture();
#ifdef DEVBENCH_BRIDGE_ENABLED
			CaptureStageSelection(a_pixelShader, CSX::RenderMap::ShaderStage::kPixel,
				a_pixelShader ? CSX::RenderMap::ShaderSelectionRoute::kEngine :
								CSX::RenderMap::ShaderSelectionRoute::kMissing);
#endif
			*globals::game::currentPixelShader = a_pixelShader;

			globals::d3d::context->PSSetShader(a_pixelShader ? reinterpret_cast<ID3D11PixelShader*>(a_pixelShader->shader) : nullptr, NULL, NULL);
			state->techniqueShaderSelection.pixelCleared = a_pixelShader == nullptr;
#ifdef DEVBENCH_BRIDGE_ENABLED
			if (globals::features::upscaling.IsNeuralRenderingEnabled())
				NeuralRendering::Color::ExposureCapture::Instance().ObservePixelShaderSelection(
					globals::d3d::context, state->currentShader, a_pixelShader,
					a_pixelShader ? reinterpret_cast<ID3D11PixelShader*>(a_pixelShader->shader) : nullptr);
#endif
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct CreateDepthStencil_PrecipitationMask
	{
		static void thunk(RE::BSGraphics::Renderer* This, uint32_t a_target, RE::BSGraphics::DepthStencilTargetProperties* a_properties)
		{
			a_properties->use16BitsDepth = true;
			a_properties->stencil = false;
			func(This, a_target, a_properties);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct CreateCubemapRenderTarget_Reflections
	{
		static void thunk(RE::BSGraphics::Renderer* This, uint32_t a_target, RE::BSGraphics::CubeMapRenderTargetProperties* a_properties)
		{
			const auto resolution = globals::features::dynamicCubemaps.GetCubemapResolutionForResourceCreation();
			a_properties->height = resolution;
			a_properties->width = resolution;
			func(This, a_target, a_properties);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct CreateDepthStencil_Reflections
	{
		static void thunk(RE::BSGraphics::Renderer* This, uint32_t a_target, RE::BSGraphics::DepthStencilTargetProperties* a_properties)
		{
			const auto resolution = globals::features::dynamicCubemaps.GetCubemapResolutionForResourceCreation();
			a_properties->height = resolution;
			a_properties->width = resolution;
			func(This, a_target, a_properties);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	// Sky Reflection Fix
	struct TESWaterReflections_Update_Actor_GetLOSPosition
	{
		static RE::NiPoint3* thunk(RE::PlayerCharacter* a_player, RE::NiPoint3* a_target, int unk1, float unk2)
		{
			auto ret = func(a_player, a_target, unk1, unk2);

			auto camera = RE::PlayerCamera::GetSingleton();
			ret->x = camera->cameraRoot->world.translate.x;
			ret->y = camera->cameraRoot->world.translate.y;
			ret->z = camera->cameraRoot->world.translate.z;

			return ret;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct TESObjectLAND_SetupMaterial
	{
		static bool thunk(RE::TESObjectLAND* land)
		{
			bool vanillaResult = func(land);

			// TerrainHelper must see the vanilla material hash before TruePBR replaces land materials.
			auto& terrainHelper = globals::features::terrainHelper;
			if (vanillaResult && terrainHelper.loaded) {
				terrainHelper.TESObjectLAND_SetupMaterial(land);
			}

			// setup material for PBR
			auto& truePBR = globals::features::truePBR;
			const bool pbrResult = truePBR.loaded && truePBR.TESObjectLAND_SetupMaterial(land);
			if (vanillaResult || pbrResult) {
				TerrainSeams::GetInstance().TESObjectLAND_SetupMaterial(land);
				globals::features::terrainTessellation.CaptureLand(land);
			}
			return vanillaResult || pbrResult;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	void BindLightingEnvironmentTexture(RE::BSGraphics::RendererShadowState* shadowState, const RE::BSLightingShaderMaterialBase* material)
	{
		RE::NiSourceTexture* environment = nullptr;
		switch (material->GetFeature()) {
		case RE::BSShaderMaterial::Feature::kEnvironmentMap:
			environment = static_cast<const RE::BSLightingShaderMaterialEnvmap*>(material)->envTexture.get();
			break;
		case RE::BSShaderMaterial::Feature::kMultilayerParallax:
			environment = static_cast<const RE::BSLightingShaderMaterialMultiLayerParallax*>(material)->envTexture.get();
			break;
		case RE::BSShaderMaterial::Feature::kEye:
			environment = static_cast<const RE::BSLightingShaderMaterialEye*>(material)->envTexture.get();
			break;
		default:
			return;
		}
		// Native fallback and custom draws share the engine's material-binding cache.
		BindOptionalMaterialTexture(shadowState, 4, environment);
	}

	struct BSLightingShader_SetupMaterial
	{
		static void thunk(RE::BSLightingShader* shader, RE::BSLightingShaderMaterialBase const* material)
		{
			// A geometry with no resolvable material (for example, a decal whose
			// textures failed to load) can reach this hook with a null material.
			// Guard before TruePBR and the original engine call, which both dereference it.
			if (!material)
				return;

			// setup material for PBR
			auto& truePBR = globals::features::truePBR;
			if (truePBR.BSLightingShader_SetupMaterial(shader, material)) {
				// if PBR, we are done
				return;
			}

			// Vanilla setup dereferences these textures unless a render target supplies diffuse.
			if ((material->diffuseRenderTargetSourceIndex == -1 && !material->diffuseTexture) || !material->normalTexture) {
				return;
			}

			// vanilla
			func(shader, material);

			BindLightingEnvironmentTexture(globals::game::shadowState, material);

			// terrain helper
			auto& terrainHelper = globals::features::terrainHelper;
			if (terrainHelper.loaded) {
				terrainHelper.BSLightingShader_SetupMaterial(material);
			}
		};
		static inline REL::Relocation<decltype(thunk)> func;
	};
	enum class VRLightingMaterialRejection : uint32_t
	{
		None = 0,
		InvalidPass = 1u << 0,
		InvalidShader = 1u << 1,
		InvalidProperty = 1u << 2,
		InvalidMaterial = 1u << 3,
		InvalidRenderTarget = 1u << 4,
		Unreadable = 1u << 5,
		InvalidEnvironmentMaterial = 1u << 6
	};

	struct VRLightingMaterialSnapshot
	{
		const RE::BSLightingShaderMaterialBase* material = nullptr;
		int32_t renderTargetIndex = -1;
		bool indexRead = false;
	};

	__forceinline VRLightingMaterialRejection ProbeVRLightingMaterial(RE::BSRenderPass* a_pass, uint32_t a_technique, VRLightingMaterialSnapshot& a_snapshot)
	{
		if (!Util::IsLikelyValidPointer(a_pass))
			return VRLightingMaterialRejection::InvalidPass;
		if (!Util::IsLikelyValidPointer(a_pass->shader))
			return VRLightingMaterialRejection::InvalidShader;
		if (a_pass->shader->shaderType.get() != RE::BSShader::Type::Lighting)
			return VRLightingMaterialRejection::None;
		if (!Util::IsLikelyValidPointer(a_pass->shaderProperty))
			return VRLightingMaterialRejection::InvalidProperty;

		a_snapshot.material = static_cast<const RE::BSLightingShaderMaterialBase*>(a_pass->shaderProperty->material);
		if (!Util::IsLikelyValidPointer(a_snapshot.material))
			return VRLightingMaterialRejection::InvalidMaterial;
		a_snapshot.renderTargetIndex = a_snapshot.material->diffuseRenderTargetSourceIndex;
		a_snapshot.indexRead = true;
		const bool validRenderTarget = a_snapshot.renderTargetIndex == -1 || Util::IsValidRenderTargetIndex(a_snapshot.renderTargetIndex);
		const auto rawTechnique = a_technique >= RE::BSLightingShader::kTechniqueIDBase ?
		                              a_technique - RE::BSLightingShader::kTechniqueIDBase :
		                              0u;
		// Admission uses the queued technique; the shader can still describe the previous draw.
		const bool environmentSetup = ((rawTechnique >> 24) & 0x3F) == static_cast<uint32_t>(SIE::ShaderCache::LightingShaderTechniques::Envmap);
		if (validRenderTarget && !environmentSetup)
			return VRLightingMaterialRejection::None;

		if (a_technique >= RE::BSLightingShader::kTechniqueIDBase &&
			globals::features::truePBR.UsesCustomMaterialSetup(rawTechnique))
			return VRLightingMaterialRejection::None;
		if (!validRenderTarget)
			return VRLightingMaterialRejection::InvalidRenderTarget;

		// Eye materials share the environment texture prefix consumed by native setup.
		const auto feature = a_snapshot.material->GetFeature();
		return feature == RE::BSShaderMaterial::Feature::kEnvironmentMap || feature == RE::BSShaderMaterial::Feature::kEye ?
		           VRLightingMaterialRejection::None :
		           VRLightingMaterialRejection::InvalidEnvironmentMaterial;
	}

	__declspec(noinline) void LogRejectedVRLightingMaterial(RE::BSRenderPass* a_pass, uint32_t a_technique,
		VRLightingMaterialRejection a_rejection, const VRLightingMaterialSnapshot& a_snapshot)
	{
		static std::atomic<uint32_t> loggedReasons = 0;
		const auto reasonBit = static_cast<uint32_t>(a_rejection);
		if ((loggedReasons.load(std::memory_order_relaxed) & reasonBit) == 0 &&
			(loggedReasons.fetch_or(reasonBit, std::memory_order_relaxed) & reasonBit) == 0) {
			logger::warn("[LightingMaterial] Skipping malformed VR draw: reason={} pass={:X} material={:X} technique={:X} diffuseTarget={} indexRead={} targetCount={}",
				reasonBit, reinterpret_cast<std::uintptr_t>(a_pass), reinterpret_cast<std::uintptr_t>(a_snapshot.material),
				a_technique, a_snapshot.renderTargetIndex, a_snapshot.indexRead, Util::GetRenderTargetCount());
		}
	}

	bool ShouldSkipInvalidVRLightingMaterial(RE::BSRenderPass* a_pass, uint32_t a_technique)
	{
		if (!REL::Module::IsVR())
			return false;

		VRLightingMaterialSnapshot snapshot;
		VRLightingMaterialRejection rejection;
#if defined(_MSC_VER)
		__try
#endif
		{
			rejection = ProbeVRLightingMaterial(a_pass, a_technique, snapshot);
		}
#if defined(_MSC_VER)
		__except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
			rejection = VRLightingMaterialRejection::Unreadable;
		}
#endif
		if (rejection == VRLightingMaterialRejection::None)
			return false;

		// Keep formatting and warning state out of successful draw admission.
		LogRejectedVRLightingMaterial(a_pass, a_technique, rejection, snapshot);
		return true;
	}

	bool ShouldSkipRenderPassForParticleLights(RE::BSRenderPass* a_pass, uint32_t a_technique, bool* a_admissionInvalidated = nullptr)
	{
		if (a_admissionInvalidated)
			*a_admissionInvalidated = false;
#if defined(_MSC_VER)
		__try
#endif
		{
			return globals::features::lightLimitFix.loaded &&
			       !globals::features::lightLimitFix.CheckParticleLights(a_pass, a_technique, a_admissionInvalidated);
		}
#if defined(_MSC_VER)
		__except (1) {
			// Fail open on transient invalid render-pass data to avoid crashing render-thread hooks.
			if (a_admissionInvalidated)
				*a_admissionInvalidated = true;
			return false;
		}
#endif
	}

#ifdef DEVBENCH_BRIDGE_ENABLED
	CSX::RenderMap::Collector::ScopeGuard EnterRenderPassBoundary(
		RE::BSRenderPass* a_pass,
		uint32_t a_technique,
		bool a_alphaTest,
		uint32_t a_renderFlags)
	{
		auto& renderMap = CSX::RenderMap::GetRuntime();
		if (!renderMap.IsCapturing())
			return {};
		if (globals::state)
			renderMap.SetCpuFrame(globals::state->frameCount);
		return renderMap.EnterRenderPass({
			.renderPass = reinterpret_cast<std::uintptr_t>(a_pass),
			.geometry = reinterpret_cast<std::uintptr_t>(a_pass ? a_pass->geometry : nullptr),
			.technique = a_technique,
			.passEnum = a_pass ? a_pass->passEnum : 0,
			.renderFlags = a_renderFlags,
			.alphaTest = a_alphaTest,
		});
	}

	template <class Draw>
	void ProfileGrassRenderPass(RE::BSRenderPass* pass, Draw&& draw)
	{
		auto& pbr = globals::features::truePBR;
		if (pbr.IsGrassDiagnosticsEnabled() && pass && pass->shader && pass->geometry &&
			pass->shader->shaderType == RE::BSShader::Type::Grass) {
			auto* property = static_cast<RE::BSShaderProperty*>(pass->geometry->GetGeometryRuntimeData().shaderProperty.get());
			CS_GPU_PASS_SELECT(property && pbr.IsPBRGrassMaterial(property->material) && pbr.IsPBRGrassEnabled(), "Grass::PBRRequested", "Grass::Legacy");
			draw();
			return;
		}
		draw();
	}
#endif

	static void DrawFeatureRenderPass(RE::BSRenderPass* a_pass, uint32_t a_technique, bool a_alphaTest, uint32_t a_renderFlags, void (*a_draw)(RE::BSRenderPass*, uint32_t, bool, uint32_t))
	{
		auto draw = [&] {
#ifdef DEVBENCH_BRIDGE_ENABLED
			ProfileGrassRenderPass(a_pass, [&] { globals::features::grassOptimizations.GetRenderer().DrawRenderPass(a_pass, a_technique, a_alphaTest, a_renderFlags, a_draw); });
#else
			globals::features::grassOptimizations.GetRenderer().DrawRenderPass(a_pass, a_technique, a_alphaTest, a_renderFlags, a_draw);
#endif
		};
		auto drawWithFur = [&] {
			auto& fur = globals::features::furShells;
			if (fur.loaded && fur.settings.Enabled && a_pass && a_pass->shader && a_pass->shader->shaderType == RE::BSShader::Type::Lighting)
				fur.RenderPass(a_pass, a_technique, a_alphaTest, a_renderFlags, draw);
			else
				draw();
		};
		auto drawWithSnow = [&] {
#ifdef DEVBENCH_BRIDGE_ENABLED
			if (a_pass && a_pass->shader)
				CSX::Diagnostics::GpuCrash::RecordDraw(a_pass->shader->fxpFilename, a_technique, reinterpret_cast<uintptr_t>(a_pass->geometry));
#endif
			auto& snow = globals::features::snowCover;
			if (snow.IsActive() && a_pass && a_pass->shader && a_pass->geometry && a_pass->shader->shaderType == RE::BSShader::Type::Lighting)
				snow.RenderPass(a_pass, drawWithFur);
			else
				drawWithFur();
		};
		if (globals::game::isVR && a_pass) {
			if (globals::features::vr.ShouldSuppressNativeMenuPointer(a_pass->geometry))
				return;
			if (VRShadowBatch::IsAnimatedTreeShadow(a_technique)) {
				VRShadowBatch::FadeNodeOwner node;
				if (VRShadowBatch::TryRetainTreeShadow(*a_pass, node))
					drawWithSnow();
				return;
			}
		}
		drawWithSnow();
	}

	// This is from 1.4.0 but absent in 1.4.6
	void BSBatchRenderer_RenderPassImmediately1::thunk(
		RE::BSRenderPass* a_pass,
		uint32_t a_technique,
		bool a_alphaTest,
		uint32_t a_renderFlags)
	{
		if (ShouldSkipInvalidVRLightingMaterial(a_pass, a_technique) ||
			ShouldSkipRenderPassForParticleLights(a_pass, a_technique) ||
			LightLimitFixDetail::ShadowCulling::SkipShadowDraw(a_pass, a_technique)) {
			return;
		}

		// Original call from 1.4.0
#ifdef DEVBENCH_BRIDGE_ENABLED
		[[maybe_unused]] const auto renderMapScope = EnterRenderPassBoundary(a_pass, a_technique, a_alphaTest, a_renderFlags);
#endif
		DrawFeatureRenderPass(a_pass, a_technique, a_alphaTest, a_renderFlags, func.get());
	}

	static void DrawAdmittedRenderPassImmediately(RE::BSRenderPass* a_pass, uint32_t a_technique, bool a_alphaTest, uint32_t a_renderFlags);

	struct BSBatchRenderer_RenderPassImmediately2  // This is from 1.4.0 but absent in 1.4.6
	{
		static void thunk(RE::BSRenderPass* a_pass,
			uint32_t a_technique,
			bool a_alphaTest,
			uint32_t a_renderFlags)
		{
			bool particleInvalidated = true;
			if (ShouldSkipInvalidVRLightingMaterial(a_pass, a_technique) ||
				ShouldSkipRenderPassForParticleLights(a_pass, a_technique, &particleInvalidated)) {
				return;
			}

			bool terrainInvalidated = false;
			auto action = TerrainBlending::RenderPassImmediatelyAction::Draw;
			if (globals::features::terrainBlending.loaded) {
				terrainInvalidated = true;
				action = globals::features::terrainBlending.OnRenderPassImmediately(a_pass, a_technique, a_alphaTest, a_renderFlags, &terrainInvalidated);
				if (action == TerrainBlending::RenderPassImmediatelyAction::Skip) {
					return;
				}
			}

			if (particleInvalidated || terrainInvalidated) {
				if (ShouldSkipInvalidVRLightingMaterial(a_pass, a_technique))
					return;
			}
			if (action == TerrainBlending::RenderPassImmediatelyAction::DrawTwice) {
				{
					CS_GPU_PASS("TerrainBlending::TerrainDepth");
					DrawAdmittedRenderPassImmediately(a_pass, a_technique, a_alphaTest, a_renderFlags);
				}
				// Native setup can replace material state, even within the same terrain pair.
				if (!ShouldSkipInvalidVRLightingMaterial(a_pass, a_technique))
					DrawAdmittedRenderPassImmediately(a_pass, a_technique, a_alphaTest, a_renderFlags);
			} else {
				DrawAdmittedRenderPassImmediately(a_pass, a_technique, a_alphaTest, a_renderFlags);
			}
		}

		// This is from 1.4.0 but absent in 1.4.6
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Index>
	struct BSBatchRenderer_AlphaRenderPass
	{
		static void thunk(RE::BSRenderPass* a_pass,
			uint32_t a_technique,
			bool a_alphaTest,
			uint32_t a_renderFlags)
		{
			if (ShouldSkipInvalidVRLightingMaterial(a_pass, a_technique) ||
				ShouldSkipRenderPassForParticleLights(a_pass, a_technique) ||
				LightLimitFixDetail::ShadowCulling::SkipShadowDraw(a_pass, a_technique)) {
				return;
			}

			// Original call
#ifdef DEVBENCH_BRIDGE_ENABLED
			[[maybe_unused]] const auto renderMapScope = EnterRenderPassBoundary(a_pass, a_technique, a_alphaTest, a_renderFlags);
#endif
			DrawFeatureRenderPass(a_pass, a_technique, a_alphaTest, a_renderFlags, func.get());
		}

		static inline REL::Relocation<decltype(thunk)> func;  // This is from 1.4.0 but absent in 1.4.6
	};
	using BSBatchRenderer_RenderPassImmediately3 = BSBatchRenderer_AlphaRenderPass<3>;
	using BSBatchRenderer_RenderPassImmediately4 = BSBatchRenderer_AlphaRenderPass<4>;

	static void DrawAdmittedRenderPassImmediately(RE::BSRenderPass* a_pass, uint32_t a_technique, bool a_alphaTest, uint32_t a_renderFlags)
	{
		if (LightLimitFixDetail::ShadowCulling::SkipShadowDraw(a_pass, a_technique))
			return;
#ifdef DEVBENCH_BRIDGE_ENABLED
		[[maybe_unused]] const auto renderMapScope = EnterRenderPassBoundary(a_pass, a_technique, a_alphaTest, a_renderFlags);
#endif
		if (globals::features::interiorSun.loaded) {
			globals::features::interiorSun.UpdateRasterStateCullMode(a_pass, a_technique);
		}

		DrawFeatureRenderPass(a_pass, a_technique, a_alphaTest, a_renderFlags, BSBatchRenderer_RenderPassImmediately2::func.get());
	}

	void DrawRenderPassImmediately(RE::BSRenderPass* a_pass, uint32_t a_technique, bool a_alphaTest, uint32_t a_renderFlags)
	{
		// Stored passes must be admitted afresh after any intervening engine work.
		if (!ShouldSkipInvalidVRLightingMaterial(a_pass, a_technique))
			DrawAdmittedRenderPassImmediately(a_pass, a_technique, a_alphaTest, a_renderFlags);
	}

	// The caller supplies verified executable bounds, including decoder lookahead.
	static std::uintptr_t ScanPersistentPassListDrawCall(std::uintptr_t function, std::uintptr_t target, std::size_t functionBytes)
	{
		constexpr std::size_t maxInstructionBytes = 15;
		const auto scanEnd = function + std::min<std::size_t>(functionBytes, 0x200);
		std::uintptr_t found = 0;
		__try {
			for (auto instruction = function; instruction < scanEnd;) {
				void* destination = nullptr;
				const auto next = reinterpret_cast<std::uintptr_t>(DetourCopyInstruction(nullptr, nullptr, reinterpret_cast<void*>(instruction), &destination, nullptr));
				if (next <= instruction || next - instruction > maxInstructionBytes || next - function > functionBytes)
					return 0;
				if (next > scanEnd)
					break;
				if (next - instruction == 5 && *reinterpret_cast<const std::uint8_t*>(instruction) == 0xE8 && reinterpret_cast<std::uintptr_t>(destination) == target) {
					if (found)
						return 0;
					found = instruction;
				}
				instruction = next;
			}
		} __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION || GetExceptionCode() == EXCEPTION_IN_PAGE_ERROR ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
			return 0;
		}
		return found;
	}

	static std::uintptr_t FindPersistentPassListDrawCall()
	{
		const auto function = REL::RelocationID(100840, 107630).address();
		const auto target = REL::RelocationID(100854, 107644).address();
		if (target != BSBatchRenderer_RenderPassImmediately1::func.address() ||
			target != BSBatchRenderer_RenderPassImmediately2::func.address() ||
			target != BSBatchRenderer_RenderPassImmediately3::func.address())
			return 0;
		const auto text = REL::Module::get().segment(REL::Segment::textx);
		const auto containsCode = [&text](std::uintptr_t address, std::size_t bytes) {
			return address >= text.address() && address - text.address() <= text.size() &&
			       bytes <= text.size() - (address - text.address());
		};
		if (!containsCode(function, 1) || !containsCode(target, 1))
			return 0;
		DWORD64 imageBase = 0;
		const auto bounds = RtlLookupFunctionEntry(function, &imageBase, nullptr);
		if (!bounds || imageBase != REL::Module::get().base() || imageBase + bounds->BeginAddress != function || bounds->EndAddress <= bounds->BeginAddress)
			return 0;
		const auto functionBytes = std::size_t(bounds->EndAddress - bounds->BeginAddress);
		if (!containsCode(function, functionBytes) || !containsCode(function, std::min<std::size_t>(functionBytes, 0x200) + 15))
			return 0;
		return ScanPersistentPassListDrawCall(function, target, functionBytes);
	}

	struct Main_Update
	{
		// Keep timing storage and clock calls out of the inactive update path.
		__declspec(noinline) static void RecordUpdate(RE::Main* a_this, float a2, uint64_t generation)
		{
			CSX::ProfilerRecording::EngineUpdateSampler::Token token{ generation };
			LARGE_INTEGER start{};
			if (QueryPerformanceCounter(&start)) {
				token.start = start.QuadPart;
				token.frame = globals::state ? globals::state->frameCountAtomic.load(std::memory_order_relaxed) : 0;
				token.thread = GetCurrentThreadId();
				if (CSX::ProfilerRecording::GetEngineUpdateSampler().WantsCpuAccounting(generation))
					token.cpu = CSX::ProfilerRecording::ReadThreadCpuSnapshot();
			}
			func(a_this, a2);
			if (token.start) {
				const auto cpuEnd = token.cpu.requested ? CSX::ProfilerRecording::ReadThreadCpuSnapshot() : CSX::ProfilerRecording::ThreadCpuSnapshot{};
				LARGE_INTEGER end{};
				if (QueryPerformanceCounter(&end))
					CSX::ProfilerRecording::GetEngineUpdateSampler().Complete(token, end.QuadPart, globals::state ? globals::state->frameCountAtomic.load(std::memory_order_relaxed) : 0, cpuEnd);
			}
		}

		static void InvokeUpdate(RE::Main* a_this, float a2)
		{
#ifdef ENABLE_SKYRIM_VR
			if (const auto generation = CSX::ProfilerRecording::GetEngineUpdateSampler().Generation()) {
				RecordUpdate(a_this, a2, generation);
				return;
			}
#endif
			func(a_this, a2);
		}

		static void thunk(RE::Main* a_this, float a2)
		{
			Util::UpdateVanityCameraSuppression();
#ifdef DEVBENCH_BRIDGE_ENABLED
			CSX::Diagnostics::Stutters::PublishGameContext();
			CSX::Diagnostics::Stutters::Scope stutterUpdate("Engine::MainUpdate", CSX::Diagnostics::Stutters::Boundary::Engine);
#endif
#ifdef TRACY_ENABLE
			const bool isVR = REL::Module::IsVR();
			{
				ZoneNamedN(mainUpdateCpuZone, "Game::MainUpdateCpu", isVR);
				static constexpr tracy::SourceLocationData gpuSource{
					"Game::MainUpdateD3D11", __FUNCTION__, __FILE__, static_cast<std::uint32_t>(__LINE__), 0
				};
				std::optional<tracy::D3D11ZoneScope> gpuZone;
				if (auto* state = globals::state; isVR && state && state->tracyCtx)
					gpuZone.emplace(state->tracyCtx, &gpuSource, true);
				InvokeUpdate(a_this, a2);
			}
			FrameMark;
			if (isVR)
				Util::TracyVRFrameTiming::Record(globals::state ? globals::state->frameCount : 0);
#else
			InvokeUpdate(a_this, a2);
#endif
			globals::features::upscaling.UpdateNeuralCombatState();
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	namespace CSShadersSupport
	{
		RE::BSImagespaceShader* CurrentlyDispatchedShader = nullptr;
		RE::BSComputeShader* CurrentlyDispatchedComputeShader = nullptr;
		uint32_t CurrentComputeShaderTechniqueId = 0;

		struct BSImagespaceShader_DispatchComputeShader
		{
			static void thunk(RE::BSImagespaceShader* shader, uint32_t threadGroupCountX, uint32_t threadGroupCountY, uint32_t threadGroupCountZ)
			{
				CurrentlyDispatchedShader = shader;
				func(shader, threadGroupCountX, threadGroupCountY, threadGroupCountZ);
				CurrentlyDispatchedShader = nullptr;
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct BSComputeShader_Dispatch
		{
			static void thunk(RE::BSComputeShader* shader, uint32_t techniqueId, uint32_t threadGroupCountX, uint32_t threadGroupCountY, uint32_t threadGroupCountZ)
			{
				CurrentlyDispatchedComputeShader = shader;
				CurrentComputeShaderTechniqueId = techniqueId;
				func(shader, techniqueId, threadGroupCountX, threadGroupCountY, threadGroupCountZ);
				CurrentlyDispatchedComputeShader = nullptr;
				CurrentComputeShaderTechniqueId = 0;
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		const char* GetVolumetricLightingProfileName(const char* name)
		{
			if (!name)
				return nullptr;

			if (name == "ISVolumetricLightingGenerateCS"sv)
				return "VolumetricLighting::Generate";
			if (name == "ISVolumetricLightingRaymarchCS"sv)
				return "VolumetricLighting::Raymarch";
			if (name == "ISVolumetricLightingBlurHCS"sv)
				return "VolumetricLighting::BlurH";
			if (name == "ISVolumetricLightingBlurVCS"sv)
				return "VolumetricLighting::BlurV";

			return nullptr;
		}

		struct Renderer_DispatchCSShader
		{
			static void thunk(RE::BSGraphics::Renderer* renderer, RE::BSGraphics::ComputeShader* shader, uint32_t threadGroupCountX, uint32_t threadGroupCountY, uint32_t threadGroupCountZ)
			{
				auto state = globals::state;
				auto shaderCache = globals::shaderCache;
				auto& vl = globals::features::volumetricLighting;
				const char* computeName = CurrentlyDispatchedComputeShader ? CurrentlyDispatchedComputeShader->name :
				                          CurrentlyDispatchedShader        ? CurrentlyDispatchedShader->fxpFilename :
				                                                             nullptr;
				const char* volumetricProfile = GetVolumetricLightingProfileName(computeName);
				const bool reverseVolumetricRequired = globals::features::reverseZ.IsActive() && volumetricProfile;
				const bool beginsGeneration = computeName && computeName == "ISVolumetricLightingGenerateCS"sv;
				if (reverseVolumetricRequired && (!vl.loaded || (vl.IsDepthDispatchRejected() && !beginsGeneration))) {
					vl.AdmitDepthDispatch(false, beginsGeneration);
					return;
				}
				const char* profileName = nullptr;
				bool replacementSelected = false;
				bool blurBufferBound = false;
				winrt::com_ptr<ID3D11Buffer> previousBlurBuffer;
				winrt::com_ptr<ID3D11DeviceContext1> blurContext1;
				UINT firstConstant = 0;
				UINT numConstants = 0;
				const SKSE::stl::scope_exit restoreBlurBuffer([&]() noexcept {
					if (blurBufferBound) {
						auto buffer = previousBlurBuffer.get();
						if (blurContext1)
							blurContext1->CSSetConstantBuffers1(1, 1, &buffer, &firstConstant, &numConstants);
						else
							globals::d3d::context->CSSetConstantBuffers(1, 1, &buffer);
					}
				});

				if (state && shaderCache && (reverseVolumetricRequired || shaderCache->IsEnabled()) && state->ShaderEnabled(RE::BSShader::Type::ImageSpace)) {
					RE::BSImagespaceShader* isShader = CurrentlyDispatchedShader;
					uint32_t techniqueId = CurrentComputeShaderTechniqueId;
					bool horizontalBlur = false;
					bool verticalBlur = false;
					if (vl.loaded && volumetricProfile) {
						profileName = volumetricProfile;
						techniqueId = 0;
						horizontalBlur = computeName == "ISVolumetricLightingBlurHCS"sv;
						verticalBlur = computeName == "ISVolumetricLightingBlurVCS"sv;
						if ((horizontalBlur || verticalBlur) && (!vl.HasValidBlurDimensions() || !globals::d3d::context)) {
							isShader = nullptr;
						} else if (CurrentlyDispatchedComputeShader) {
							if (beginsGeneration) {
								isShader = vl.GetOrCreateGenerateCS(CurrentlyDispatchedComputeShader);
							} else if (computeName == "ISVolumetricLightingRaymarchCS"sv) {
								isShader = vl.GetOrCreateRaymarchCS(CurrentlyDispatchedComputeShader);
							} else if (horizontalBlur) {
								isShader = vl.GetOrCreateBlurHCS(CurrentlyDispatchedComputeShader);
							} else if (verticalBlur) {
								isShader = vl.GetOrCreateBlurVCS(CurrentlyDispatchedComputeShader);
							}
						}
					}
					if (isShader != nullptr) {
						if (auto* computeShader = shaderCache->GetComputeShader(*isShader, techniqueId)) {
							shader = computeShader;
							replacementSelected = true;
							// Native fallback must keep its original dispatch and constant-buffer layout.
							if (horizontalBlur || verticalBlur) {
								auto* context = globals::d3d::context;
								if (SUCCEEDED(context->QueryInterface(__uuidof(ID3D11DeviceContext1), blurContext1.put_void())))
									blurContext1->CSGetConstantBuffers1(1, 1, previousBlurBuffer.put(), &firstConstant, &numConstants);
								else
									context->CSGetConstantBuffers(1, 1, previousBlurBuffer.put());
								blurBufferBound = true;
								vl.SetDimensionsCB();
								if (horizontalBlur)
									vl.SetGroupCountsHCS(threadGroupCountX, threadGroupCountY);
								else
									vl.SetGroupCountsVCS(threadGroupCountX, threadGroupCountY);
							}
						}
					}
				}
				if (reverseVolumetricRequired && !vl.AdmitDepthDispatch(replacementSelected, beginsGeneration))
					return;

#ifdef DEVBENCH_BRIDGE_ENABLED
				const auto diagnosticPass = CSX::Diagnostics::GpuCrash::BeginPass(computeName ? computeName : "NativeCompute::Unknown");
				const SKSE::stl::scope_exit finishDiagnostic([&]() noexcept { CSX::Diagnostics::GpuCrash::EndPass(diagnosticPass); });
#endif
				if (profileName) {
					CS_GPU_PASS_DYNAMIC(profileName);
					func(renderer, shader, threadGroupCountX, threadGroupCountY, threadGroupCountZ);
				} else {
					func(renderer, shader, threadGroupCountX, threadGroupCountY, threadGroupCountZ);
				}
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};
	}

	void PatchMemory(uintptr_t Address, const uint8_t* Data, size_t Size)
	{
		DWORD d = 0;
		VirtualProtect(reinterpret_cast<LPVOID>(Address), Size, PAGE_EXECUTE_READWRITE, &d);

		for (uintptr_t i = Address; i < (Address + Size); i++) {
			*reinterpret_cast<volatile uint8_t*>(i) = *Data++;
		}

		VirtualProtect(reinterpret_cast<LPVOID>(Address), Size, d, &d);
		FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<LPVOID>(Address), Size);
	}

	void PatchMemory(uintptr_t Address, std::initializer_list<uint8_t> Data)
	{
		PatchMemory(Address, Data.begin(), Data.size());
	}

	struct BSLightingShader_SetupGeometry_GeometrySetupConstantPointLights
	{
		static void thunk(RE::BSGraphics::PixelShader* PixelShader, RE::BSRenderPass* Pass, DirectX::XMMATRIX& Transform, uint32_t LightCount, uint32_t ShadowLightCount, float WorldScale, uint32_t)
		{
			if (globals::features::lightLimitFix.loaded) {
				globals::features::lightLimitFix.BSLightingShader_SetupGeometry_GeometrySetupConstantPointLights(Pass);
			} else {
				func(PixelShader, Pass, Transform, LightCount, ShadowLightCount, WorldScale, 0);
				if (globals::features::adaptiveBrightness.NeedsVanillaPointLightData())
					globals::features::adaptiveBrightness.UpdateVanillaPointLightData(Pass, LightCount, AdaptiveBrightness::kLightingPointLightCBRegister);
			}
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSImageSpace_Init_IBLF
	{
		static void thunk(char* a1,
			void* a2,
			void* a3,
			void* a4,
			void* a5,
			void* a6,
			void* a7)
		{
			auto enableIBLF = (float*)(REL::RelocationID(513510, 391362).address());
			*enableIBLF = false;

			func(a1, a2, a3, a4, a5, a6, a7);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct Precipitation_Restore
	{
		static void thunk(RE::NiPointer<RE::BSGeometry>* geometry, RE::BGSShaderParticleGeometryData* data, float* cubeSize, float* density)
		{
			const auto previous = geometry ? *geometry : RE::NiPointer<RE::BSGeometry>{};
			func(geometry, data, cubeSize, density);
			if (!previous || !geometry || previous == *geometry)
				return;
			auto* sky = globals::game::sky;
			const auto* precipitation = sky ? sky->precip : nullptr;
			if (!precipitation || previous == precipitation->currentPrecip || previous == precipitation->lastPrecip)
				return;
			// Active transition geometry must survive; only the replaced, unreferenced child is retired.
			if (auto* parent = previous->parent)
				parent->DetachChild(previous.get());
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	/** @brief Installs graphics, input and rendering hooks for the selected runtime. */
	void Install()
	{
		stl::detour_thunk<Precipitation_Restore>(REL::VariantID(25640, 26181, 0x3BEE00).address());
		VRShadowBatch::Install();
		VRAlphaPassListFix::Install();
		VRAlphaSort::Install();
		Util::VRLoadingMenuClear::Install();
#ifdef DEVBENCH_BRIDGE_ENABLED
		// Construct the inert collector away from render-thread first use. Capture
		// remains disabled until an explicit controller starts a bounded session.
		(void)CSX::RenderMap::GetRuntime();
#endif
#ifdef DEVBENCH_BRIDGE_ENABLED
		InstallVRFaceGenTintAssignmentDiagnostic();
#endif

		if (!REL::Module::IsVR()) {
			logger::info("Hooking BSImageSpace::Init::IBLF");
			stl::detour_thunk<BSImageSpace_Init_IBLF>(REL::RelocationID(100480, 107198));
		}

		logger::info("Hooking BSInputDeviceManager::PollInputDevices");
		stl::write_thunk_call<BSInputDeviceManager_PollInputDevices>(REL::RelocationID(67315, 68617).address() + REL::Relocate(0x7B, 0x7B, 0x81));

		logger::info("Hooking BSShader::LoadShaders");
		stl::detour_thunk<BSShader_LoadShaders>(REL::RelocationID(101339, 108326));

		logger::info("Hooking BSShader::BeginTechnique");
		stl::detour_thunk<BSShader_BeginTechnique>(REL::RelocationID(101341, 108328));

		stl::write_thunk_call<BSShader__BeginTechnique_SetVertexShader>(REL::RelocationID(101341, 108328).address() + REL::Relocate(0xC3, 0xD5));
		stl::write_thunk_call<BSShader__BeginTechnique_SetPixelShader>(REL::RelocationID(101341, 108328).address() + REL::Relocate(0xD7, 0xEB));

		logger::info("Hooking BSGraphics::SetDirtyStates");
		stl::detour_thunk<BSGraphics_SetDirtyStates>(REL::RelocationID(75580, 77386));

		logger::info("Hooking BSGraphics::Renderer::InitD3D");
		stl::write_thunk_call<BSGraphics_Renderer_Init_InitD3D>(REL::RelocationID(75595, 77226).address() + REL::Relocate(0x50, 0x2BC));

		logger::info("Hooking WndProcHandler");
		stl::write_thunk_call<RegisterClassA_Hook, 6>(REL::VariantID(75591, 77226, 0xDC4B90).address() + REL::VariantOffset(0x8E, 0x15C, 0x99).offset());

		logger::info("Hooking BSShaderRenderTargets::Create");
		stl::detour_thunk<BSShaderRenderTargets_Create>(REL::RelocationID(100458, 107175));

		logger::info("Hooking BSShaderRenderTargets::Create::CreateRenderTarget(s)");
		stl::write_thunk_call<CreateRenderTarget_Main>(REL::RelocationID(100458, 107175).address() + REL::Relocate(0x3F0, 0x3F3, 0x548));
		stl::write_thunk_call<CreateRenderTarget_Normals>(REL::RelocationID(100458, 107175).address() + REL::Relocate(0x458, 0x45B, 0x5B0));
		stl::write_thunk_call<CreateRenderTarget_NormalsSwap>(REL::RelocationID(100458, 107175).address() + REL::Relocate(0x46B, 0x46E, 0x5C3));
		stl::write_thunk_call<CreateRenderTarget_MotionVectors>(REL::RelocationID(100458, 107175).address() + REL::Relocate(0x4F0, 0x4EF, 0x64E));

		stl::write_thunk_call<CreateRenderTarget_RefractionNormals>(REL::RelocationID(100458, 107175).address() + REL::Relocate(0x503, 0x502, 0x661));
		stl::write_thunk_call<CreateRenderTarget_UnderwaterMask>(REL::RelocationID(100458, 107175).address() + REL::Relocate(0xB19, 0xB19, 0xE06));

		stl::write_thunk_call<CreateDepthStencil_PrecipitationMask>(REL::RelocationID(100458, 107175).address() + REL::Relocate(0x1245, 0x123B, 0x1917));
		stl::write_thunk_call<CreateCubemapRenderTarget_Reflections>(REL::RelocationID(100458, 107175).address() + REL::Relocate(0xA25, 0xA25, 0xCD2));
		stl::write_thunk_call<CreateDepthStencil_Reflections>(REL::RelocationID(100458, 107175).address() + REL::Relocate(0xA59, 0xA59, 0xD13));

		stl::write_thunk_call<Main_Update>(REL::RelocationID(35551, 36544).address() + REL::Relocate(0x11F, 0x160));

		logger::info("Hooking BSImagespaceShader");
		stl::detour_thunk<CSShadersSupport::BSImagespaceShader_DispatchComputeShader>(REL::RelocationID(100952, 107734));
		stl::write_vfunc<0x1, WaterBlendHistory::BSImagespaceShader_Render>(RE::VTABLE_BSImagespaceShaderISWaterBlend[3]);

		logger::info("Hooking BSComputeShader");
		stl::write_vfunc<0x02, CSShadersSupport::BSComputeShader_Dispatch>(RE::VTABLE_BSComputeShader[0]);

		logger::info("Hooking Renderer::DispatchCSShader");
		stl::detour_thunk<CSShadersSupport::Renderer_DispatchCSShader>(REL::RelocationID(75532, 77329));

		logger::info("Hooking TESWaterReflections::Update_Actor::GetLOSPosition for Sky Reflection Fix");
		stl::write_thunk_call<TESWaterReflections_Update_Actor_GetLOSPosition>(REL::RelocationID(31373, 32160).address() + REL::Relocate(0x1AD, 0x1CA, 0x1ed));

		logger::info("Installing SetupGeometry hooks");
		stl::write_vfunc<0x6, SkyExtensions::BSSkyShader_SetupGeometry>(RE::VTABLE_BSSkyShader[0]);
		stl::write_vfunc<0x7, SkyExtensions::BSSkyShader_RestoreGeometry>(RE::VTABLE_BSSkyShader[0]);
		stl::write_vfunc<0x4, EffectExtensions::BSEffectShader_SetupMaterial>(RE::VTABLE_BSEffectShader[0]);
		stl::write_vfunc<0x6, EffectExtensions::BSEffectShader_SetupGeometry>(RE::VTABLE_BSEffectShader[0]);
		stl::write_vfunc<0x6, LightingExtensions::BSLightingShader_SetupGeometry>(RE::VTABLE_BSLightingShader[0]);
		stl::write_vfunc<0x7, AcceptedDrawRestoreGeometry<1>>(RE::VTABLE_BSLightingShader[0]);
		if (globals::game::isVR) {
			stl::write_vfunc<0x7, AcceptedDrawRestoreGeometry<0>>(RE::VTABLE_BSEffectShader[0]);
			CSX::Api::AcceptedDrawGeometryHooksInstalled();
		}
		stl::write_thunk_call<GrassExtensions::BSGrassShaderProperty_ctor>(REL::RelocationID(15214, 15383).address() + REL::Relocate(0x45B, 0x4F5));
		stl::write_vfunc<0x6, GrassExtensions::BSGrassShader_SetupGeometry>(RE::VTABLE_BSGrassShader[0]);
		stl::write_vfunc<0x7, GrassExtensions::BSGrassShader_RestoreGeometry>(RE::VTABLE_BSGrassShader[0]);
		stl::write_vfunc<0x2, GrassExtensions::BSGrassShader_SetupTechnique>(RE::VTABLE_BSGrassShader[0]);
		stl::write_vfunc<0x4, GrassExtensions::BSGrassShader_SetupMaterial>(RE::VTABLE_BSGrassShader[0]);

		logger::info("Hooking TESObjectLAND");
		stl::detour_thunk<TESObjectLAND_SetupMaterial>(REL::RelocationID(18368, 18791));

		logger::info("Hooking BSLightingShader");
		stl::write_vfunc<0x4, BSLightingShader_SetupMaterial>(RE::VTABLE_BSLightingShader[0]);

		logger::info("Hooking BSBatchRenderer::RenderPassImmediately");
		stl::write_thunk_call<BSBatchRenderer_RenderPassImmediately1>(
			REL::RelocationID(100877, 107673).address() + REL::Relocate(0x1E5, 0x1EE));
		stl::write_thunk_call<BSBatchRenderer_RenderPassImmediately2>(
			REL::RelocationID(100852, 107642).address() + REL::Relocate(0x29E, 0x28F));
		stl::write_thunk_call<BSBatchRenderer_RenderPassImmediately3>(
			REL::RelocationID(100871, 107667).address() + REL::Relocate(0xEE, 0xED));
		// AE inlines the persistent alpha loop; SE and VR use the third hook.
		if (REL::Module::IsAE()) {
			const auto call = FindPersistentPassListDrawCall();
			if (call && SKSE::GetTrampoline().free_size() >= 14) {
				stl::write_thunk_call<BSBatchRenderer_RenderPassImmediately4>(call);
				logger::info("Hooked persistent alpha particle-light admission");
			} else {
				logger::warn("Persistent alpha particle-light call is unsupported, modified, or lacks trampoline space; retaining existing hooks");
			}
		}

		// Patch render space in BSLightingShader::SetupGeometry to always use world space
		// The variable updateEyePosition is set to 1 when not skinned. By patching to be 0 it will always use world space
		// We offset from the base address of the containing function to the start of the patch
		{
			logger::info("Patching BSLightingShader::SetupGeometry::updateEyePosition");
			auto setupGeometryUpdateRenderSpace = REL::RelocationID(100565, 107300).address();

			if (REL::Module::IsAE()) {
				std::uint8_t patch[] = { 0x41, 0x83, 0xE7, 0x00 };  // and r15d, 0
				REL::safe_write(setupGeometryUpdateRenderSpace + 0x71, patch, sizeof(patch));
			} else if (REL::Module::IsVR()) {
				std::uint8_t patch[] = { 0x41, 0x83, 0xE4, 0x00 };  // and r12d, 0
				REL::safe_write(setupGeometryUpdateRenderSpace + 0x65, patch, sizeof(patch));
			} else {
				std::uint8_t patch1[] = { 0xB8, 0x00, 0x00 };  // mov eax, 0
				REL::safe_write(setupGeometryUpdateRenderSpace + 0x73, patch1, sizeof(patch1));

				std::uint8_t patch2[] = { 0x45, 0x31, 0xC9 };  // xor r9d, r9d (zeros r9d)
				REL::safe_write(setupGeometryUpdateRenderSpace + 0x36D, patch2, sizeof(patch2));

				std::uint8_t patch3[] = { 0x45, 0x31, 0xC0 };  // xor r8d, r8d (zeros r8d)
				REL::safe_write(setupGeometryUpdateRenderSpace + 0x378, patch3, sizeof(patch3));
			}
		}

		stl::write_thunk_call<BSLightingShader_SetupGeometry_GeometrySetupConstantPointLights>(REL::RelocationID(100565, 107300).address() + REL::Relocate(0x523, 0xB0E, 0x5FE));
	}

	void InstallEarlyHooks()
	{
		if (!globals::features::upscaling.loaded) {
			logger::info("Hooking D3D11CreateDeviceAndSwapChain");
			*(uintptr_t*)&ptrD3D11CreateDeviceAndSwapChain = SKSE::PatchIAT(hk_D3D11CreateDeviceAndSwapChain, "d3d11.dll", "D3D11CreateDeviceAndSwapChain");
		}

		logger::info("Hooking CreateDXGIFactory");
		*(uintptr_t*)&ptrCreateDXGIFactory = SKSE::PatchIAT(hk_CreateDXGIFactory, "dxgi.dll", !REL::Module::IsVR() ? "CreateDXGIFactory" : "CreateDXGIFactory1");
	}
}
