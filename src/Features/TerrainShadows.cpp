#include "TerrainShadows.h"
#include "Menu/SettingsPage.h"

#include <DirectXTex.h>
#include <pystring/pystring.h>

#include "GpuPass.h"
#include "SkySync.h"
#include "State.h"
#include "Util.h"
#include "Utils/Game.h"

namespace
{
	// Heightmaps are keyed by the worldspace that provides the land data.
	RE::TESWorldSpace* GetLandWorldspace()
	{
		auto* tes = globals::game::tes;
		auto* worldspace = tes ? tes->GetRuntimeData2().worldSpace : nullptr;
		while (worldspace && worldspace->parentWorld && worldspace->parentUseFlags.any(RE::TESWorldSpace::ParentUseFlag::kUseLandData))
			worldspace = worldspace->parentWorld;
		return worldspace;
	}
}

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	TerrainShadows::Settings,
	EnableTerrainShadow)

void TerrainShadows::LoadSettings(json& o_json)
{
	settings = o_json;
}

void TerrainShadows::SaveSettings(json& o_json)
{
	o_json = settings;
}

void TerrainShadows::DrawSettings()
{
	MenuUI::SettingsPage page("TerrainShadows", {
													{ "appearance", "How it works", "Learn how terrain shadows follow the landscape.", "Landscape shadow coverage", true, true, "Shape terrain shadows", nullptr, nullptr, true, true, nullptr, nullptr, MenuUI::SectionContent::Explanation },
													{ "diagnostics", "Diagnostics", "Inspect terrain shadow diagnostics.", "Diagnostic terrain views", true, false, nullptr, nullptr, nullptr, true, true, nullptr, nullptr, MenuUI::SectionContent::Diagnostics },
												});

	if (page.Is("appearance")) {
		MenuUI::SectionHeading("Landscape shadows");
		MenuUI::DetailText("Hills and mountains block directional light, casting broad shadows over the landscape. The shadows move as the scene's light direction changes.");
		MenuUI::SectionHeading("Where it works");
		MenuUI::DetailText("Requires a terrain height map for the current worldspace. It uses that map to determine which areas are hidden behind higher ground.");
		MenuUI::SectionHeading("Controls");
		MenuUI::DetailText("Use Enabled in the header to compare the effect. If shadows are missing, Diagnostics shows the current worldspace and whether its height map is available.");
	}
	if (page.Is("diagnostics")) {
		std::string curr_worldspace = "N/A";
		std::string curr_worldspace_name = "N/A";
		auto tes = RE::TES::GetSingleton();
		if (tes) {
			auto worldspace = tes->GetRuntimeData2().worldSpace;
			if (worldspace) {
				curr_worldspace = worldspace->GetFormEditorID();
				curr_worldspace_name = worldspace->GetName();
			}
		}
		ImGui::TextUnformatted(fmt::format("Current worldspace: {} ({})", curr_worldspace, curr_worldspace_name).c_str());
		ImGui::TextUnformatted(fmt::format("Has height map: {}", heightmaps.contains(curr_worldspace)).c_str());

		ImGui::Separator();

		ImGui::BulletText("shadowUpdateCBData");
		ImGui::Indent();
		{
			ImGui::TextUnformatted(fmt::format("LightPxDir: ({}, {})", shadowUpdateCBData.LightPxDir.x, shadowUpdateCBData.LightPxDir.y).c_str());
			ImGui::TextUnformatted(fmt::format("LightDeltaZ: ({}, {})", shadowUpdateCBData.LightDeltaZ.x, shadowUpdateCBData.LightDeltaZ.y).c_str());
			ImGui::TextUnformatted(fmt::format("StartPxCoord: {}", shadowUpdateCBData.StartPxCoord).c_str());
			ImGui::TextUnformatted(fmt::format("PxSize: ({}, {})", shadowUpdateCBData.PxSize.x, shadowUpdateCBData.PxSize.y).c_str());
		}
		ImGui::Unindent();

		if (ImGui::TreeNode("Buffer Viewer")) {
			static float debugRescale = .1f;
			Util::Widgets::SliderFloat("View Resize", &debugRescale, 0.f, 1.f);

			if (texShadowHeight) {
				BUFFER_VIEWER_NODE_BULLET(texShadowHeight, debugRescale)
			}
			ImGui::TreePop();
		}
	}
}

void TerrainShadows::DrawPerformanceSettings(bool)
{
	Util::Widgets::Checkbox("Enabled", &settings.EnableTerrainShadow);
}

json TerrainShadows::CapturePerformanceSettingsState() const
{
	return {
		{ "EnableTerrainShadow", settings.EnableTerrainShadow }
	};
}

void TerrainShadows::ClearShaderCache()
{
	shadowUpdateProgram.Reset();
	shadowHeightValid = false;
	CompileComputeShaders();
}

void TerrainShadows::ParseHeightmapPath(std::filesystem::path p, bool xlodgen_style)
{
	auto filename = p.filename();
	if (filename.extension() != ".dds")
		return;
	logger::debug("Found dds: {}", filename.string());

	auto splitstr = pystring::split(filename.stem().string(), ".");
	if (splitstr.size() != (xlodgen_style ? 9 : 10)) {
		logger::debug("{} has incorrect number ({}) of fields", filename.string(), splitstr.size());
		return;
	}

	bool middle_check = xlodgen_style ? ((splitstr[1] == "Terrain") && (splitstr[2] == "HeightMap")) : (splitstr[1] == "HeightMap");
	if (middle_check) {
		HeightMapMetadata metadata;
		try {
			if (xlodgen_style) {
				metadata.worldspace = splitstr[0];
				metadata.pos0.x = std::stoi(splitstr[3]) * 4096.f;
				metadata.pos1.y = std::stoi(splitstr[4]) * 4096.f;
				metadata.pos1.x = (std::stoi(splitstr[5]) + 1) * 4096.f;
				metadata.pos0.y = (std::stoi(splitstr[6]) + 1) * 4096.f;
				metadata.pos0.z = -32767 * 8.f;
				metadata.pos1.z = 32767 * 8.f;
				metadata.zRange.x = std::stoi(splitstr[7]) * 8.f;
				metadata.zRange.y = std::stoi(splitstr[8]) * 8.f;
			} else {
				metadata.worldspace = splitstr[0];
				metadata.pos0.x = std::stoi(splitstr[2]) * 4096.f;
				metadata.pos1.y = std::stoi(splitstr[3]) * 4096.f;
				metadata.pos1.x = (std::stoi(splitstr[4]) + 1) * 4096.f;
				metadata.pos0.y = (std::stoi(splitstr[5]) + 1) * 4096.f;
				metadata.pos0.z = std::stoi(splitstr[6]) * 8.f;
				metadata.pos1.z = std::stoi(splitstr[7]) * 8.f;
				metadata.zRange.x = std::stoi(splitstr[8]) * 8.f;
				metadata.zRange.y = std::stoi(splitstr[9]) * 8.f;
			}
		} catch (std::exception& e) {
			logger::debug("Failed to parse {}. Error: {}", filename.string(), e.what());
			return;
		}

		metadata.dir = p.parent_path().wstring();
		metadata.filename = filename.string();

		if (heightmaps.contains(metadata.worldspace))
			logger::warn("{} has more than one height maps!", metadata.worldspace);
		heightmaps[metadata.worldspace] = metadata;

		logger::info("{} loaded.", filename.string());
	} else
		logger::debug("{} has unknown type ({})", filename.string(), splitstr[1]);
}

void TerrainShadows::SetupResources()
{
	logger::debug("Listing xLODGen height maps...");
	{
		std::filesystem::path texture_dir{ L"Data\\textures\\Terrain\\" };
		std::error_code ec;
		for (auto const& dir_entry : std::filesystem::directory_iterator{ texture_dir, ec }) {
			auto dir_path = dir_entry.path();
			if (!std::filesystem::is_directory(dir_path))
				continue;

			for (auto const& sub_dir_entry : std::filesystem::directory_iterator{ dir_path })
				ParseHeightmapPath(sub_dir_entry.path(), true);
		}
	}

	logger::debug("Listing height maps...");
	{
		std::filesystem::path texture_dir{ L"Data\\textures\\heightmaps\\" };
		std::error_code ec;
		for (auto const& dir_entry : std::filesystem::directory_iterator{ texture_dir, ec })
			ParseHeightmapPath(dir_entry.path(), false);
	}

	logger::debug("Creating constant buffers...");
	{
		shadowUpdateCB = std::make_unique<ConstantBuffer>(ConstantBufferDesc<ShadowUpdateCB>(), "TerrainShadows::UpdateCB");
	}

	CompileComputeShaders();
}

void TerrainShadows::CompileComputeShaders()
{
	GetShadowUpdateProgram();
}

ID3D11ComputeShader* TerrainShadows::GetShadowUpdateProgram()
{
	return shadowUpdateProgram.Get(
		L"Data\\Shaders\\TerrainShadows\\ShadowUpdate.cs.hlsl",
		{},
		"cs_5_0",
		"main",
		"TerrainShadows::ShadowUpdateProgram");
}

bool TerrainShadows::IsHeightMapReady()
{
	auto* worldspace = GetLandWorldspace();
	return worldspace && cachedHeightmap && texHeightMap && texHeightMap->resource && texHeightMap->srv &&
	       texHeightMap->desc.Width && texHeightMap->desc.Height &&
	       cachedHeightmap->worldspace == worldspace->GetFormEditorID();
}

bool TerrainShadows::IsShadowMapReady()
{
	return loaded && settings.EnableTerrainShadow && IsHeightMapReady() && !needPrecompute &&
	       texShadowHeight && texShadowHeight->resource && texShadowHeight->srv && texShadowHeight->uav && shadowHeightValid;
}

TerrainShadows::PerFrame TerrainShadows::GetCommonBufferData()
{
	bool isHeightmapReady = IsHeightMapReady();

	PerFrame data = {
		.EnableTerrainShadow = IsShadowMapReady(),
	};

	if (isHeightmapReady) {
		// One heightmap step of light descent spans about two texels across the transition.
		constexpr float zBlurSteps = 1.0f;
		auto invScale = cachedHeightmap->pos1 - cachedHeightmap->pos0;
		data.Scale = float3(1.f, 1.f, 1.f) / invScale;
		// Texel centres lie on terrain vertices anchored at the south-west corner.
		const float2 halfTexel = { 0.5f / texHeightMap->desc.Width, -0.5f / texHeightMap->desc.Height };
		data.Offset = float2(-cachedHeightmap->pos0 * float2{ data.Scale.x, data.Scale.y }) + halfTexel;
		data.ZRange = cachedHeightmap->zRange;
		const float stepDescent = -0.5f * (shadowUpdateCBData.LightDeltaZ.x + shadowUpdateCBData.LightDeltaZ.y) * (data.ZRange.y - data.ZRange.x);
		data.ZBlur = stepDescent * zBlurSteps;
	}

	return data;
}

void TerrainShadows::LoadHeightmap()
{
	auto* worldspace = GetLandWorldspace();
	if (!worldspace)
		return;

	std::string worldspace_name = worldspace->GetFormEditorID();
	if (!heightmaps.contains(worldspace_name))  // no height map for that, but we don't remove cache
		return;

	if (IsHeightMapReady())
		return;

	auto device = globals::d3d::device;

	logger::debug("Loading height map...");
	{
		auto& target_heightmap = heightmaps[worldspace_name];

		DirectX::ScratchImage image;
		std::filesystem::path path{ target_heightmap.dir };
		path /= target_heightmap.filename;
		DX::ThrowIfFailed(LoadFromDDSFile(path.c_str(), DirectX::DDS_FLAGS_NONE, nullptr, image));
		winrt::com_ptr<ID3D11Resource> resource;
		DX::ThrowIfFailed(CreateTexture(device, image.GetImages(), image.GetImageCount(), image.GetMetadata(), resource.put()));
		Util::SetResourceName(resource.get(), "TerrainShadows::HeightMap");
		auto candidate = std::make_unique<Texture2D>(resource.as<ID3D11Texture2D>(), "TerrainShadows::HeightMap");

		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {
			.Format = candidate->desc.Format,
			.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D,
			.Texture2D = {
				.MostDetailedMip = 0,
				.MipLevels = 1 }
		};
		candidate->CreateSRV(srvDesc);
		texHeightMap = std::move(candidate);

		cachedHeightmap = &heightmaps[worldspace_name];
	}

	shadowUpdateIdx = 0;
	needPrecompute = true;
	shadowHeightValid = false;
}

void TerrainShadows::Precompute()
{
	if (!IsHeightMapReady())
		return;

	logger::info("Creating shadow texture...");
	{
		if (texShadowHeight) {
			auto context = globals::d3d::context;

			std::array<ID3D11ShaderResourceView*, 1> srvs = { nullptr };
			context->PSSetShaderResources(60, (uint)srvs.size(), srvs.data());
			context->CSSetShaderResources(60, (uint)srvs.size(), srvs.data());
		}

		shadowHeightValid = false;
		texShadowHeight.reset();

		D3D11_TEXTURE2D_DESC texDesc = {
			.Width = texHeightMap->desc.Width,
			.Height = texHeightMap->desc.Height,
			.MipLevels = 1,
			.ArraySize = 1,
			.Format = DXGI_FORMAT_R16G16_FLOAT,
			.SampleDesc = { .Count = 1 },
			.Usage = D3D11_USAGE_DEFAULT,
			.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS
		};
		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {
			.Format = texDesc.Format,
			.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D,
			.Texture2D = {
				.MostDetailedMip = 0,
				.MipLevels = 1 }
		};
		D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc = {
			.Format = texDesc.Format,
			.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D,
			.Texture2D = { .MipSlice = 0 }
		};

		auto candidate = std::make_unique<Texture2D>(texDesc, "TerrainShadows::ShadowHeight");
		candidate->CreateSRV(srvDesc);
		candidate->CreateUAV(uavDesc);
		texShadowHeight = std::move(candidate);
	}

	needPrecompute = false;
}

bool TerrainShadows::UpdateShadow(bool a_refreshImmediately)
{
	ZoneScoped;
	shadowHeightValid = false;

	if (!IsHeightMapReady() || needPrecompute || !texShadowHeight || !texShadowHeight->srv ||
		!texShadowHeight->uav || !shadowUpdateCB || !globals::d3d::context)
		return false;

	auto* updateProgram = GetShadowUpdateProgram();
	if (!updateProgram)
		return false;

	// don't forget to change NTHREADS in shader!
	constexpr uint updateLength = 128u;
	constexpr uint logUpdateLength = std::bit_width(128u) - 1;  // integer log2, https://stackoverflow.com/questions/994593/how-to-do-an-integer-log2-in-c

	auto context = globals::d3d::context;

	if (texShadowHeight) {
		std::array<ID3D11ShaderResourceView*, 1> srvs = { nullptr };
		context->PSSetShaderResources(60, (uint)srvs.size(), srvs.data());
		context->CSSetShaderResources(60, (uint)srvs.size(), srvs.data());
	}

	// Early prepasses require the world scene before the world accumulator is current.
	auto* shadowSceneNode = globals::game::smState ? globals::game::smState->shadowSceneNode[0] : nullptr;
	if (!shadowSceneNode)
		return false;
	auto* sceneSunLight = shadowSceneNode->GetRuntimeData().sunLight;
	if (!sceneSunLight)
		return false;
	auto sunLight = skyrim_cast<RE::NiDirectionalLight*>(sceneSunLight->light.get());
	if (!sunLight)
		return false;

	auto currentLightDirection = sunLight->GetWorldDirection();
	const auto skyLighting = globals::features::skySync.GetLightingState();
	if (const auto celestialDirection = skyLighting.celestialDirection)
		currentLightDirection = -*celestialDirection;
	else if (currentLightDirection.z > 0)
		currentLightDirection = -currentLightDirection;

	const float currentLightDirectionLength = currentLightDirection.Unitize();
	if (!std::isfinite(currentLightDirectionLength) || currentLightDirectionLength <= FLT_EPSILON) {
		hasPreviousLightDirection = false;
		return false;
	}

	const auto transition = skyLighting.transitionGeneration;
	if (transition != celestialTransitionGeneration)
		a_refreshImmediately = true;
	celestialTransitionGeneration = transition;
	if (!hasPreviousLightDirection || Util::HasDirectionalLightDiscontinuity(currentLightDirection, previousLightDirection))
		a_refreshImmediately = true;
	previousLightDirection = currentLightDirection;
	hasPreviousLightDirection = true;

	const float3 currentSunDirection = { currentLightDirection.x, currentLightDirection.y, currentLightDirection.z };

	/* ---- UPDATE CB ---- */
	uint width = texHeightMap->desc.Width;
	uint height = texHeightMap->desc.Height;

	// only update direction at the start of each cycle
	static uint edgePxCoord;
	static int signDir;
	static uint maxUpdates;
	if (a_refreshImmediately)
		shadowUpdateIdx = 0;
	if (shadowUpdateIdx == 0) {
		float3 dirLightDir = currentSunDirection;

		// in UV
		float3 invScale = cachedHeightmap->pos1 - cachedHeightmap->pos0;
		invScale.z = cachedHeightmap->zRange.y - cachedHeightmap->zRange.x;
		float2 dirLightPxDir = { dirLightDir.x / invScale.x * width, dirLightDir.y / invScale.y * height };
		if (dirLightPxDir.x == 0.f && dirLightPxDir.y == 0.f)
			dirLightPxDir = float2(1.f, 0.f);

		if (abs(dirLightPxDir.x) >= abs(dirLightPxDir.y)) {
			edgePxCoord = dirLightPxDir.x > 0 ? 0 : (width - 1);
			signDir = dirLightPxDir.x > 0 ? 1 : -1;
			dirLightPxDir.y /= abs(dirLightPxDir.x);
			dirLightPxDir.x = static_cast<float>(signDir);
			maxUpdates = (width + updateLength - 1) >> logUpdateLength;
		} else {
			edgePxCoord = dirLightPxDir.y > 0 ? 0 : height - 1;
			signDir = dirLightPxDir.y > 0 ? 1 : -1;
			dirLightPxDir.x /= abs(dirLightPxDir.y);
			dirLightPxDir.y = static_cast<float>(signDir);
			maxUpdates = (height + updateLength - 1) >> logUpdateLength;
		}

		shadowUpdateCBData.LightPxDir = dirLightPxDir;

		// soft shadow angles
		float lenUV = float2{ dirLightDir.x, dirLightDir.y }.Length();
		float dirLightAngle = atan2(-dirLightDir.z, lenUV);
		float shadowSofteningRadiusAngle = 4.f * RE::NI_PI / 180.f;
		float maxAngle = RE::NI_HALF_PI - 1e-2f;
		float upperAngle = std::clamp(dirLightAngle - shadowSofteningRadiusAngle, 0.f, maxAngle);
		float lowerAngle = std::clamp(dirLightAngle + shadowSofteningRadiusAngle, 0.f, maxAngle);
		float stepLength = float2{ dirLightPxDir.x * invScale.x / width, dirLightPxDir.y * invScale.y / height }.Length();

		shadowUpdateCBData.LightDeltaZ = -(stepLength / invScale.z) * float2{ std::tan(upperAngle), std::tan(lowerAngle) };
	}

	shadowUpdateCBData.PxSize = { 1.f / texHeightMap->desc.Width, 1.f / texHeightMap->desc.Height };
	shadowUpdateCBData.PosRange = { cachedHeightmap->pos0.z, cachedHeightmap->pos1.z };
	shadowUpdateCBData.ZRange = cachedHeightmap->zRange;
	shadowUpdateCBData.BlendWeight = a_refreshImmediately ? 1.0f : 0.5f;

	/* ---- BACKUP ---- */
	struct ShaderState
	{
		ID3D11ShaderResourceView* srvs[1] = { nullptr };
		ID3D11ComputeShader* shader = nullptr;
		ID3D11UnorderedAccessView* uavs[1] = { nullptr };
		ID3D11Buffer* buffer = nullptr;
	} old, newer;

	const SKSE::stl::scope_exit releaseBindings([&]() noexcept {
		context->CSSetUnorderedAccessViews(0, ARRAYSIZE(old.uavs), old.uavs, nullptr);
		context->CSSetShaderResources(0, ARRAYSIZE(old.srvs), old.srvs);
		context->CSSetShader(old.shader, nullptr, 0);
		context->CSSetConstantBuffers(0, 1, &old.buffer);
	});

	/* ---- DISPATCH ---- */

	newer.srvs[0] = texHeightMap->srv.get();
	newer.uavs[0] = texShadowHeight->uav.get();
	newer.buffer = shadowUpdateCB->CB();

	context->CSSetShaderResources(0, ARRAYSIZE(newer.srvs), newer.srvs);
	context->CSSetUnorderedAccessViews(0, ARRAYSIZE(newer.uavs), newer.uavs, nullptr);
	context->CSSetConstantBuffers(0, 1, &newer.buffer);
	context->CSSetShader(updateProgram, nullptr, 0);
	{
		CS_GPU_PASS("TerrainShadows::ShadowUpdate");
		const uint updateCount = a_refreshImmediately ? maxUpdates : 1u;
		for (uint update = 0; update < updateCount; ++update) {
			shadowUpdateCBData.StartPxCoord = edgePxCoord + signDir * shadowUpdateIdx * updateLength;
			shadowUpdateCB->Update(shadowUpdateCBData);
			context->Dispatch(abs(shadowUpdateCBData.LightPxDir.x) >= abs(shadowUpdateCBData.LightPxDir.y) ? height : width, 1, 1);
			shadowUpdateIdx = (shadowUpdateIdx + 1) % maxUpdates;
		}
	}

	shadowHeightValid = true;
	return true;
}

void TerrainShadows::ReflectionsPrepass()
{
	if (auto context = globals::d3d::context) {
		std::array<ID3D11ShaderResourceView*, 1> srvs = { IsShadowMapReady() ? texShadowHeight->srv.get() : nullptr };
		context->PSSetShaderResources(60, (uint)srvs.size(), srvs.data());
		context->CSSetShaderResources(60, (uint)srvs.size(), srvs.data());
	}
}

void TerrainShadows::EarlyPrepass()
{
	const bool wasReady = IsShadowMapReady();
	if (settings.EnableTerrainShadow && globals::d3d::device && globals::d3d::context) {
		if (resourceRetryFrames) {
			--resourceRetryFrames;
		} else {
			try {
				LoadHeightmap();
				const bool refreshImmediately = needPrecompute || !shadowHeightValid;
				if (needPrecompute)
					Precompute();
				if (UpdateShadow(refreshImmediately))
					resourceFailureReported = false;
			} catch (const std::exception& error) {
				shadowHeightValid = false;
				resourceRetryFrames = 120;
				if (!std::exchange(resourceFailureReported, true))
					logger::warn("Terrain shadows unavailable; retrying resources after cooldown: {}", error.what());
			}
		}
	} else {
		shadowHeightValid = false;
	}
	ReflectionsPrepass();
	if (wasReady != IsShadowMapReady())
		globals::state->UpdateFeatureData(false);
}
