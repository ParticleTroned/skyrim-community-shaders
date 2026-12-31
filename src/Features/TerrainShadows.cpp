#include "TerrainShadows.h"
#include "Menu/SettingsPage.h"

#include <DirectXTex.h>
#include <charconv>
#include <utility>

#include "GpuPass.h"
#include "SkySync.h"
#include "State.h"
#include "Util.h"
#include "Utils/Game.h"
#include "Utils/StringUtils.h"

namespace
{
	// Heightmaps are keyed by the worldspace that provides the land data.
	std::string_view GetLandWorldspaceID()
	{
		auto* tes = globals::game::tes;
		auto* worldspace = tes ? tes->GetRuntimeData2().worldSpace : nullptr;
		while (worldspace && worldspace->parentWorld && worldspace->parentUseFlags.any(RE::TESWorldSpace::ParentUseFlag::kUseLandData))
			worldspace = worldspace->parentWorld;
		const auto* id = worldspace ? worldspace->GetFormEditorID() : nullptr;
		return id ? id : "";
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
		MenuUI::SectionPanelScope sectionPanels;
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
		auto tes = globals::game::tes;
		if (tes) {
			auto worldspace = tes->GetRuntimeData2().worldSpace;
			if (worldspace) {
				if (const auto* id = worldspace->GetFormEditorID(); id && *id)
					curr_worldspace = id;
				if (const auto* name = worldspace->GetName(); name && *name)
					curr_worldspace_name = name;
			}
		}
		ImGui::TextUnformatted(fmt::format("Current worldspace: {} ({})", curr_worldspace, curr_worldspace_name).c_str());
		ImGui::TextUnformatted(fmt::format("Has height map: {}", heightmaps.contains(GetLandWorldspaceID())).c_str());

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

void TerrainShadows::ParseHeightmapPath(const std::filesystem::path& path, bool xlodgenStyle)
{
	if (!path.native().ends_with(L".dds") || !path.native().contains(L".HeightMap."))
		return;

	const auto filename = Util::PathToUtf8(path.filename());
	const auto separator = filename.find('.');
	const std::string_view marker = xlodgenStyle ? ".Terrain.HeightMap." : ".HeightMap.";
	if (!separator || separator == std::string::npos || !std::string_view(filename).substr(separator).starts_with(marker))
		return;

	const char* cursor = filename.data() + separator + marker.size();
	const char* end = filename.data() + filename.size();
	const auto read = [&](int& value) {
		if (cursor != end && *cursor == '+') {
			++cursor;
			if (cursor == end || *cursor == '-')
				return false;
		}
		const auto [next, error] = std::from_chars(cursor, end, value);
		if (error != std::errc{} || next == end || *next != '.')
			return false;
		cursor = next + 1;
		return true;
	};

	int west, south, east, north, low, high;
	int black = -32767, white = 32767;
	if (!read(west) || !read(south) || !read(east) || !read(north) ||
		(!xlodgenStyle && (!read(black) || !read(white))) ||
		!read(low) || !read(high) || std::string_view(cursor, end) != "dds") {
		logger::debug("Ignoring malformed terrain height map '{}'", filename);
		return;
	}

	// Cell bounds are inclusive. Check the actual float ranges used as divisors.
	HeightMapMetadata metadata{
		.path = path,
		.worldspace = filename.substr(0, separator),
		.pos0 = { west * 4096.f, (north + 1.f) * 4096.f, black * 8.f },
		.pos1 = { (east + 1.f) * 4096.f, south * 4096.f, white * 8.f },
		.zRange = { low * 8.f, high * 8.f }
	};
	if (metadata.pos0.x >= metadata.pos1.x || metadata.pos0.y <= metadata.pos1.y ||
		metadata.pos0.z >= metadata.pos1.z || metadata.zRange.x >= metadata.zRange.y) {
		logger::debug("Ignoring invalid terrain height map bounds in '{}'", filename);
		return;
	}

	auto [entry, inserted] = heightmaps.try_emplace(metadata.worldspace, std::move(metadata));
	if (!inserted) {
		if (entry->second.path == path)
			return;
		logger::warn("Multiple terrain height maps for '{}'. Using '{}' instead of '{}'.",
			entry->first, Util::PathToUtf8(path), Util::PathToUtf8(entry->second.path));
		entry->second = std::move(metadata);
	}
	logger::debug("Registered terrain height map '{}'", filename);
}

void TerrainShadows::DiscoverHeightmaps()
{
	namespace fs = std::filesystem;
	const auto visit = [](const fs::path& directory, fs::file_type type, auto&& callback) {
		std::error_code error;
		for (fs::directory_iterator it(directory, error), end; !error && it != end; it.increment(error)) {
			std::error_code statusError;
			const auto entryType = it->status(statusError).type();
			if (statusError)
				logger::warn("Cannot inspect terrain height map entry '{}': {}", Util::PathToUtf8(it->path()), statusError.message());
			else if (entryType == type)
				callback(it->path());
		}
		if (error && error != std::errc::no_such_file_or_directory)
			logger::warn("Cannot scan terrain height maps in '{}': {}", Util::PathToUtf8(directory), error.message());
	};

	// Explicit custom maps take precedence over generated xLODGen maps.
	visit(L"Data\\textures\\Terrain", fs::file_type::directory, [&](const fs::path& directory) {
		visit(directory, fs::file_type::regular, [this](const fs::path& path) {
			ParseHeightmapPath(path, true);
		});
	});
	visit(L"Data\\textures\\heightmaps", fs::file_type::regular, [this](const fs::path& path) {
		ParseHeightmapPath(path, false);
	});
	logger::info("Registered terrain height maps for {} worldspaces", heightmaps.size());
}

bool TerrainShadows::IsHeightMapReadyFor(std::string_view worldspace) const
{
	return cachedHeightmap && texHeightMap && texHeightMap->resource && texHeightMap->srv &&
	       texHeightMap->desc.Width && texHeightMap->desc.Height &&
	       cachedHeightmap->worldspace == worldspace;
}

void TerrainShadows::SetupResources()
{
	// Render targets can be recreated while the same height map is still cached.
	std::call_once(heightmapDiscovery, &TerrainShadows::DiscoverHeightmaps, this);

	auto* device = globals::d3d::device;
	if (resourceDevice != device) {
		cachedHeightmap = nullptr;
		texHeightMap.reset();
		texShadowHeight.reset();
		shadowUpdateCB.reset();
		shadowUpdateProgram.Reset();
		shadowHeightValid = false;
		needPrecompute = false;
		resourceRetryFrames = 0;
		resourceFailureReported = false;
		resourceDevice = device;
	}
	if (!device)
		return;

	shadowUpdateCB = std::make_unique<ConstantBuffer>(ConstantBufferDesc<ShadowUpdateCB>(), "TerrainShadows::UpdateCB");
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
	return cachedHeightmap && IsHeightMapReadyFor(GetLandWorldspaceID());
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
	const auto worldspace = GetLandWorldspaceID();
	if (worldspace.empty() || IsHeightMapReadyFor(worldspace))
		return;

	const auto entry = heightmaps.find(worldspace);
	if (entry == heightmaps.end())
		return;

	auto device = globals::d3d::device;

	logger::debug("Loading height map...");
	{
		const auto& target_heightmap = entry->second;
		DirectX::ScratchImage image;
		DX::ThrowIfFailed(LoadFromDDSFile(target_heightmap.path.c_str(), DirectX::DDS_FLAGS_NONE, nullptr, image));
		winrt::com_ptr<ID3D11Resource> resource;
		DX::ThrowIfFailed(CreateTexture(device, image.GetImages(), image.GetImageCount(), image.GetMetadata(), resource.put()));
		Util::SetResourceName(resource.get(), "TerrainShadows::HeightMap");
		winrt::com_ptr<ID3D11Texture2D> texture;
		DX::ThrowIfFailed(resource->QueryInterface(IID_PPV_ARGS(texture.put())));
		auto candidate = std::make_unique<Texture2D>(std::move(texture), "TerrainShadows::HeightMap");

		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {
			.Format = candidate->desc.Format,
			.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D,
			.Texture2D = {
				.MostDetailedMip = 0,
				.MipLevels = 1 }
		};
		candidate->CreateSRV(srvDesc);
		texHeightMap = std::move(candidate);

		cachedHeightmap = &target_heightmap;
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
	if (const auto celestialDirection = globals::features::skySync.GetCelestialLightDirection())
		currentLightDirection = -*celestialDirection;
	else if (currentLightDirection.z > 0)
		currentLightDirection = -currentLightDirection;

	const float currentLightDirectionLength = currentLightDirection.Unitize();
	if (!std::isfinite(currentLightDirectionLength) || currentLightDirectionLength <= FLT_EPSILON) {
		hasPreviousLightDirection = false;
		return false;
	}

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
