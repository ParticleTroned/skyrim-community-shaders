#include "TexturePreview.h"

#ifdef DEVBENCH_BRIDGE_ENABLED
#	include "Buffer.h"
#	include "Features/ScreenSpaceGI.h"
#	include "Features/Skylighting.h"
#	include "Features/TerrainShadows.h"
#	include "Globals.h"
#	include "GpuPass.h"
#	include "State.h"
#	include "Utils/DeviceContextState.h"
#	include "Utils/ShaderCompiler.h"
#	include <array>
#	include <algorithm>
#	include <cmath>
#	include <imgui.h>
#	include <limits>
#	include <mutex>
#	include <optional>
#	include <stdexcept>
#	include <utility>

namespace Util::TexturePreview
{
	namespace
	{
		using json = nlohmann::json;
		constexpr UINT kMaxDimension = 512;
		constexpr std::array kTargets{ "terrain_height", "terrain_shadow", "ssgi_ao", "ssgi_luminance", "ssgi_chroma", "ssgi_specular", "skylighting_probes" };
		constexpr std::array kChannels{ "RGB", "R", "G", "B", "A" };
		struct alignas(16) Parameters
		{
			UINT mip = 0, slice = 0, channel = 0, volume = 0;
			float2 range{ 0, 1 };
			UINT padding[2]{};
		};
		static_assert(sizeof(Parameters) == 32);
		struct Request
		{
			uint64_t id = 0;
			bool clear = false;
			int target = 0;
			Parameters parameters;
		};
		struct Mailbox
		{
			std::mutex mutex;
			uint64_t nextId = 0;
			std::optional<Request> pending;
			json status{ { "status", "idle" }, { "requestId", 0 }, { "completedRequestId", 0 } };
		};
		Mailbox& Requests()
		{
			static Mailbox value;
			return value;
		}
		struct Preview
		{
			std::unique_ptr<Texture2D> texture;
			uint64_t id = 0;
		};
		Preview& Output()
		{
			static Preview value;
			return value;
		}

		ID3D11ShaderResourceView* Resolve(int target)
		{
			auto& terrain = globals::features::terrainShadows;
			if (target == 0)
				return terrain.loaded && terrain.IsHeightMapReady() ? terrain.texHeightMap->srv.get() : nullptr;
			if (target == 1)
				return terrain.IsShadowMapReady() ? terrain.texShadowHeight->srv.get() : nullptr;
			if (target >= 2 && target <= 5) {
				const auto [ao, y, cocg, specular] = globals::features::screenSpaceGI.GetOutputTextures();
				return std::array{ ao, y, cocg, specular }[target - 2];
			}
			auto& sky = globals::features::skylighting;
			return sky.loaded && sky.texProbeArray ? sky.texProbeArray->srv.get() : nullptr;
		}

		bool Supported(DXGI_FORMAT format)
		{
			switch (format) {
			case DXGI_FORMAT_R8_UNORM:
			case DXGI_FORMAT_R8G8_UNORM:
			case DXGI_FORMAT_R8G8B8A8_UNORM:
			case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
			case DXGI_FORMAT_R16_UNORM:
			case DXGI_FORMAT_R16G16_UNORM:
			case DXGI_FORMAT_R16_FLOAT:
			case DXGI_FORMAT_R16G16_FLOAT:
			case DXGI_FORMAT_R16G16B16A16_FLOAT:
			case DXGI_FORMAT_R32_FLOAT:
			case DXGI_FORMAT_R32G32_FLOAT:
			case DXGI_FORMAT_R32G32B32A32_FLOAT:
			case DXGI_FORMAT_R11G11B10_FLOAT:
				return true;
			default:
				return false;
			}
		}

		struct Dimensions
		{
			UINT width = 0, height = 0, depth = 1, levels = 0;
		};
		Dimensions Inspect(ID3D11ShaderResourceView* view, Parameters& parameters)
		{
			D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
			view->GetDesc(&desc);
			if (!Supported(desc.Format))
				throw std::runtime_error("Unsupported preview format; a float or normalized SRV is required");
			winrt::com_ptr<ID3D11Resource> resource;
			view->GetResource(resource.put());
			Dimensions size;
			UINT firstMip = 0, viewLevels = 0;
			if (desc.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D) {
				D3D11_TEXTURE2D_DESC texture{};
				resource.as<ID3D11Texture2D>()->GetDesc(&texture);
				if (texture.ArraySize != 1 || texture.SampleDesc.Count != 1)
					throw std::runtime_error("Array and multisample previews are unsupported");
				size = { texture.Width, texture.Height, 1, texture.MipLevels };
				firstMip = desc.Texture2D.MostDetailedMip;
				viewLevels = desc.Texture2D.MipLevels;
			} else if (desc.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE3D) {
				D3D11_TEXTURE3D_DESC texture{};
				resource.as<ID3D11Texture3D>()->GetDesc(&texture);
				size = { texture.Width, texture.Height, texture.Depth, texture.MipLevels };
				firstMip = desc.Texture3D.MostDetailedMip;
				viewLevels = desc.Texture3D.MipLevels;
				parameters.volume = 1;
			} else {
				throw std::runtime_error("Only single 2D textures and 3D volumes are supported");
			}
			if (firstMip >= size.levels || firstMip + parameters.mip >= 32)
				throw std::runtime_error("Invalid source mip range");
			size.levels = std::min(viewLevels, size.levels - firstMip);
			if (parameters.mip >= size.levels)
				throw std::runtime_error("Requested mip is outside this SRV");
			const UINT shift = firstMip + parameters.mip;
			size.width = std::max(1u, size.width >> shift);
			size.height = std::max(1u, size.height >> shift);
			size.depth = std::max(1u, size.depth >> shift);
			if (parameters.slice >= size.depth)
				throw std::runtime_error("Requested slice is outside this mip");
			return size;
		}

		json Render(Request request)
		{
			auto* context = globals::d3d::context;
			auto* device = globals::d3d::device;
			if (!context || !device)
				throw std::runtime_error("Renderer is unavailable");
			winrt::com_ptr<ID3D11ShaderResourceView> source;
			source.copy_from(Resolve(request.target));
			if (!source)
				throw std::runtime_error("Selected feature has no ready texture");
			const auto size = Inspect(source.get(), request.parameters);
			const float scale = std::min(1.0f, float(kMaxDimension) / std::max(size.width, size.height));
			const UINT width = std::max(1u, UINT(size.width * scale)), height = std::max(1u, UINT(size.height * scale));
			winrt::com_ptr<ID3D11ComputeShader> shader;
			shader.attach(static_cast<ID3D11ComputeShader*>(CompileShader(L"Data\\Shaders\\TexturePreview.cs.hlsl", {}, "cs_5_0")));
			if (!shader)
				throw std::runtime_error("Preview shader is unavailable");
			D3D11_TEXTURE2D_DESC desc{ width, height, 1, 1, DXGI_FORMAT_R16G16B16A16_FLOAT,
				{ 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, 0, 0 };
			auto output = std::make_unique<Texture2D>(desc, "TexturePreview::Output");
			D3D11_SHADER_RESOURCE_VIEW_DESC srv{ desc.Format, D3D11_SRV_DIMENSION_TEXTURE2D };
			srv.Texture2D = { 0, 1 };
			output->CreateSRV(srv);
			D3D11_UNORDERED_ACCESS_VIEW_DESC uav{ desc.Format, D3D11_UAV_DIMENSION_TEXTURE2D };
			uav.Texture2D.MipSlice = 0;
			output->CreateUAV(uav);
			ConstantBuffer parameters(ConstantBufferDesc<Parameters>(), "TexturePreview::Parameters");
			winrt::com_ptr<ID3D11DeviceContext1> context1;
			std::unique_ptr<IsolatedDeviceContextState> isolated;
			if (!CreateIsolatedDeviceContextState(device, context, context1, isolated, "TexturePreview::Context"))
				throw std::runtime_error("Safe context isolation is unavailable");
			{
				ScopedDeviceContextState restore(context1.get(), isolated.get());
				if (!restore)
					throw std::runtime_error("Cannot isolate preview bindings");
				CS_GPU_PASS("TexturePreview::Render");
				parameters.Update(request.parameters);
				auto* buffer = parameters.CB();
				ID3D11ShaderResourceView* inputs[]{ request.parameters.volume ? nullptr : source.get(), request.parameters.volume ? source.get() : nullptr };
				auto* destination = output->uav.get();
				context->CSSetConstantBuffers(1, 1, &buffer);
				context->CSSetShaderResources(0, 2, inputs);
				context->CSSetUnorderedAccessViews(0, 1, &destination, nullptr);
				context->CSSetShader(shader.get(), nullptr, 0);
				context->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
			}
			Output() = { std::move(output), request.id };
			return { { "status", "complete" }, { "requestId", request.id }, { "completedRequestId", request.id },
				{ "target", kTargets[request.target] }, { "width", width }, { "height", height },
				{ "sourceWidth", size.width }, { "sourceHeight", size.height }, { "depth", size.depth }, { "mipLevels", size.levels },
				{ "mip", request.parameters.mip }, { "slice", request.parameters.slice }, { "captureFrame", globals::state->frameCount } };
		}
	}

	json Schema()
	{
		return { { "type", "object" }, { "additionalProperties", false }, { "properties", { { "operation", { { "type", "string" }, { "enum", { "inspect", "refresh", "clear" } } } }, { "target", { { "type", "string" }, { "enum", kTargets } } }, { "mip", { { "type", "integer" }, { "minimum", 0 }, { "maximum", 15 } } }, { "slice", { { "type", "integer" }, { "minimum", 0 }, { "maximum", 2047 } } }, { "channel", { { "type", "integer" }, { "minimum", 0 }, { "maximum", 4 } } }, { "range", { { "type", "array" }, { "minItems", 2 }, { "maxItems", 2 }, { "items", { { "type", "number" }, { "minimum", -1000000 }, { "maximum", 1000000 } } } } } } } };
	}

	json Control(const json& args)
	{
		if (!args.is_object())
			throw std::invalid_argument("texturePreview must be an object");
		const auto operation = args.value("operation", std::string("inspect"));
		if (operation != "inspect" && operation != "refresh" && operation != "clear")
			throw std::invalid_argument("Expected inspect, refresh or clear");
		for (const auto& [key, value] : args.items()) {
			if (key != "operation" && (operation != "refresh" ||
										  (key != "target" && key != "mip" && key != "slice" && key != "channel" && key != "range")))
				throw std::invalid_argument("Unexpected texture preview field: " + key);
		}
		auto& mailbox = Requests();
		if (operation == "inspect") {
			std::lock_guard lock(mailbox.mutex);
			return mailbox.status;
		}
		Request request;
		request.clear = operation == "clear";
		const auto target = args.value("target", std::string(kTargets[0]));
		const auto found = std::ranges::find(kTargets, target);
		if (found == kTargets.end())
			throw std::invalid_argument("Unknown preview target");
		request.target = static_cast<int>(found - kTargets.begin());
		const auto number = [&](const char* name, UINT maximum) -> UINT {
			if (!args.contains(name))
				return 0;
			const auto& value = args.at(name);
			if (!value.is_number_integer() || value.get<double>() < 0 || value.get<double>() > maximum)
				throw std::invalid_argument(std::string("Invalid preview ") + name);
			return value.get<UINT>();
		};
		request.parameters.mip = number("mip", 15);
		request.parameters.slice = number("slice", 2047);
		request.parameters.channel = number("channel", 4);
		if (args.contains("range")) {
			const auto& range = args.at("range");
			if (!range.is_array() || range.size() != 2 || !range[0].is_number() || !range[1].is_number())
				throw std::invalid_argument("range must contain two numbers");
			request.parameters.range = float2{ range[0].get<float>(), range[1].get<float>() };
		}
		const auto range = request.parameters.range;
		if (!std::isfinite(range.x) || !std::isfinite(range.y) || range.x < -1000000 || range.y > 1000000 || range.y - range.x < 1e-6f)
			throw std::invalid_argument("range must increase by at least 0.000001 within [-1000000,1000000]");
		std::lock_guard lock(mailbox.mutex);
		if (mailbox.nextId == std::numeric_limits<uint64_t>::max())
			throw std::overflow_error("Preview request IDs exhausted");
		request.id = mailbox.nextId + 1;
		json status{ { "status", "pending" }, { "requestId", request.id }, { "completedRequestId", 0 } };
		mailbox.nextId = request.id;
		mailbox.pending = request;
		mailbox.status = std::move(status);
		return mailbox.status;
	}

	void ProcessPending()
	{
		auto& mailbox = Requests();
		std::optional<Request> request;
		{
			std::lock_guard lock(mailbox.mutex);
			request = std::exchange(mailbox.pending, std::nullopt);
		}
		if (!request)
			return;
		json result;
		try {
			if (request->clear) {
				Output() = {};
				result = { { "status", "idle" }, { "requestId", request->id }, { "completedRequestId", request->id } };
			} else {
				result = Render(*request);
			}
		} catch (const std::exception& error) {
			Output() = {};
			result = { { "status", "failed" }, { "requestId", request->id }, { "completedRequestId", request->id }, { "error", error.what() } };
			logger::warn("Texture preview failed: {}", error.what());
		}
		std::lock_guard lock(mailbox.mutex);
		if (mailbox.nextId == request->id)
			mailbox.status = std::move(result);
	}

	void Draw()
	{
		static int target = 0, mip = 0, slice = 0, channel = 0;
		static float2 range{ 0, 1 };
		static std::string inputError;
		ImGui::TextUnformatted("Developer texture preview (one refresh per request)");
		ImGui::Combo("Resource", &target, kTargets.data(), static_cast<int>(kTargets.size()));
		ImGui::SliderInt("Mip (relative to SRV)", &mip, 0, 15);
		ImGui::SliderInt("Volume slice", &slice, 0, 2047);
		ImGui::Combo("Channel", &channel, kChannels.data(), static_cast<int>(kChannels.size()));
		ImGui::InputFloat2("Display range", &range.x);
		if (ImGui::Button("Reset range"))
			range = float2{ 0, 1 };
		try {
			if (ImGui::Button("Refresh preview")) {
				Control({ { "operation", "refresh" }, { "target", kTargets[target] }, { "mip", mip },
					{ "slice", slice }, { "channel", channel }, { "range", { range.x, range.y } } });
				inputError.clear();
			}
			ImGui::SameLine();
			if (ImGui::Button("Clear preview")) {
				Control({ { "operation", "clear" } });
				inputError.clear();
			}
		} catch (const std::exception& error) {
			inputError = error.what();
		}
		if (!inputError.empty())
			ImGui::TextWrapped("%s", inputError.c_str());
		const auto status = Control(json::object());
		ImGui::TextWrapped("%s", status.dump().c_str());
		const auto& output = Output();
		if (output.texture && output.id == status.at("completedRequestId").get<uint64_t>() && status.at("status") == "complete") {
			const float scale = std::min(1.0f, ImGui::GetContentRegionAvail().x / output.texture->desc.Width);
			ImGui::Image(reinterpret_cast<ImTextureID>(output.texture->srv.get()),
				{ output.texture->desc.Width * scale, output.texture->desc.Height * scale });
		}
	}
}
#endif
