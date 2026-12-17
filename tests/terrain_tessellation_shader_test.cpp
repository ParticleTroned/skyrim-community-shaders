#include "Features/TerrainTessellation/TerrainTessellationCullingPolicy.h"
#include "Features/TerrainTessellation/TerrainTessellationDecalSurface.h"
#include "Features/TerrainTessellation/TerrainTessellationDrawState.h"
#include "Features/TerrainTessellation/TerrainTessellationSurface.h"
#include "ShaderPackageIncludes.h"
#include "d3d_resource_naming.h"

#include <DirectXPackedVector.h>
#include <d3d11sdklayers.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace
{
	using Microsoft::WRL::ComPtr;
	using Vector = std::array<float, 4>;
	using Heights = TerrainTessellationSurface::Heights;
	using HeightTexture = TerrainTessellationSurface::HeightTexture;
	constexpr uint32_t Columns = 3;
	constexpr uint32_t Rows = 2;
	constexpr uint32_t PatchCount = Columns * Rows;
	constexpr uint32_t MaximumVertices = PatchCount * 16 * 16 * 6;
	void VerifyEdges(const std::vector<Vector>& vertices);

	void Check(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}

	void Check(HRESULT result)
	{
		Check(SUCCEEDED(result), "D3D operation failed");
	}

	struct Parameters
	{
		Vector origin{ 0, 0, 0, 0 };
		Vector range{ 0, 0, 0, 0 };
		Vector previousRange{};
		Vector quality{ 8, 16, 1, 0 };
		Vector surface{ 1, 16, 0.125f, 1024 };
		Vector previousSurface{};
		Vector bounds{ -2048, -2048, 2048, 2048 };
		Vector eye{ -100, -100, 256, 0 };
		Vector shape{ 1, 256, 0, 0 };
		Vector previousShape{ 1, 256, 0, 0 };
		Vector material{}, previousMaterial{};
		Vector materialBlend{ 1, 1, 0, 0 };
		Vector previousBounds{};
	};

	struct CullingCase
	{
		std::array<std::array<Vector, 4>, 2> projection{};
		std::array<Vector, 2> eyeClip{ Vector{ -1, 0, 0, 1 }, Vector{ 1, 0, 0, 1 } };
		std::array<float, 2> eyeOffset{ -0.5f, 0.5f };
		uint32_t shadow = 0;
		bool missingBounds = false;
		float stereo = 1;
		float worldOffset = 0;
	};

	struct ContractVertex
	{
		Vector position, previous, native, material;
		Vector tangent, bitangent, normal;
	};

	float Curve(float a, float b, float c, float d, float t, float rise, float curvature = 1)
	{
		const auto tangent = [rise, curvature](float previous, float knot, float next) {
			const float slack = rise * 27.0f / 8.0f;
			return std::clamp((next - previous) * 0.5f * curvature, 3 * std::min(0.0f, knot - previous) - slack,
				3 * std::max(0.0f, next - knot) + slack);
		};
		const float t2 = t * t;
		const float t3 = t2 * t;
		return b * (2 * t3 - 3 * t2 + 1) + tangent(a, b, c) * (t3 - 2 * t2 + t) +
		       c * (3 * t2 - 2 * t3) + tangent(b, c, d) * (t3 - t2);
	}

	float NativeHeight(const Heights& heights, float x, float y)
	{
		const int ix = static_cast<int>(std::floor(x));
		const int iy = static_cast<int>(std::floor(y));
		const float fx = x - ix, fy = y - iy;
		using TerrainTessellationSurface::Height;
		const float a = Height(heights, ix, iy), b = Height(heights, ix + 1, iy);
		const float c = Height(heights, ix, iy + 1), d = Height(heights, ix + 1, iy + 1);
		if (((ix ^ iy) & 1) == 0)
			return fy <= fx ? a + fx * (b - a) + fy * (d - b) : a + fy * (c - a) + fx * (d - c);
		return fx + fy <= 1 ? a + fx * (b - a) + fy * (c - a) : d + (1 - fx) * (c - d) + (1 - fy) * (b - d);
	}

	float SurfaceInfluence(Vector position, const Parameters& parameters)
	{
		const auto smoothstep = [](float value) {
			value = std::clamp(value, 0.0f, 1.0f);
			return value * value * (3 - 2 * value);
		};
		const float border = std::min({ position[0] - parameters.bounds[0], position[1] - parameters.bounds[1],
			parameters.bounds[2] - position[0], parameters.bounds[3] - position[1] });
		float influence = parameters.surface[0] * smoothstep(border / 128);
		if (parameters.range[3] > 0) {
			const float distance = std::hypot(position[0] + parameters.origin[0] - parameters.range[0], position[1] + parameters.origin[1] - parameters.range[1]);
			influence *= smoothstep((parameters.range[3] - distance) / std::max(1.0f, parameters.range[3] * parameters.surface[2]));
		}
		return influence;
	}

	float SurfaceHeight(const Heights& heights, Vector position, const Parameters& parameters, const HeightTexture* texture = nullptr)
	{
		const float x = (position[0] + 2048) / 128, y = (position[1] + 2048) / 128;
		const int ix = static_cast<int>(std::floor(x)), iy = static_cast<int>(std::floor(y));
		std::array<float, 4> rows{};
		const auto sample = [&](int column, int row) {
			if (!texture || parameters.shape[1] == 0 || parameters.shape[2] == 0)
				return TerrainTessellationSurface::Height(heights, column, row);
			const auto& levels = (*texture)[(row + 1) * 35 + column + 1];
			const float radius = parameters.shape[1];
			const size_t first = radius <= 128 ? 0 : (radius <= 256 ? 1 : 2);
			const float fraction = first == 0 ? radius / 128 : (first == 1 ? (radius - 128) / 128 : (radius - 256) / 256);
			const float filtered = std::lerp(levels[first], levels[first + 1], fraction);
			return std::lerp(levels[0], filtered, parameters.shape[2]);
		};
		for (int row = -1; row <= 2; ++row)
			rows[row + 1] = Curve(sample(ix - 1, iy + row), sample(ix, iy + row),
				sample(ix + 1, iy + row), sample(ix + 2, iy + row), x - ix, parameters.surface[1] * 0.5f, parameters.shape[0]);
		const float smooth = Curve(rows[0], rows[1], rows[2], rows[3], y - iy, parameters.surface[1] * 0.5f, parameters.shape[0]);
		const float native = NativeHeight(heights, x, y);
		return native + (smooth - native) * SurfaceInfluence(position, parameters);
	}

	float Dot3(const Vector& first, const Vector& second)
	{
		return first[0] * second[0] + first[1] * second[1] + first[2] * second[2];
	}

	Vector Normalize3(Vector value)
	{
		const float length = std::sqrt(Dot3(value, value));
		for (size_t i = 0; i < 3; ++i)
			value[i] /= length;
		return value;
	}

	void VerifyNormals(const std::vector<ContractVertex>& vertices, const Heights& heights, const Parameters& parameters, bool mirrored = false, bool checkGradient = true)
	{
		const auto texture = TerrainTessellationSurface::BuildHeightTexture(heights);
		uint32_t checkedGradients = 0;
		for (const auto& vertex : vertices) {
			const std::array<const Vector*, 3> basis{ &vertex.tangent, &vertex.bitangent, &vertex.normal };
			for (size_t axis = 0; axis < basis.size(); ++axis) {
				for (float value : *basis[axis])
					Check(std::isfinite(value), "Surface normal basis is not finite");
				Check(std::abs(Dot3(*basis[axis], *basis[axis]) - 1) < 0.00002f, "Surface normal basis is not normalized");
				if (SurfaceInfluence(vertex.native, parameters) >= 0.99999f) {
					const float error = std::abs(Dot3(*basis[axis], *basis[(axis + 1) % basis.size()]));
					if (error >= 0.00002f)
						std::cerr << "Normal basis orthogonality error " << error << " at " << vertex.native[0] << ',' << vertex.native[1] << " axis " << axis << '\n';
					Check(error < 0.00002f, "Surface normal basis is not orthogonal");
				}
			}
			const auto& t = vertex.tangent;
			const auto& b = vertex.bitangent;
			const Vector cross{ t[1] * b[2] - t[2] * b[1], t[2] * b[0] - t[0] * b[2], t[0] * b[1] - t[1] * b[0], 0 };
			Check(Dot3(cross, vertex.normal) * (mirrored ? -1.0f : 1.0f) > 0.0f, "Surface normal basis changed handedness");
			const float fx = (vertex.native[0] + 2048) / 128 - std::floor((vertex.native[0] + 2048) / 128);
			const float fy = (vertex.native[1] + 2048) / 128 - std::floor((vertex.native[1] + 2048) / 128);
			if (!checkGradient || fx < 0.01f || fy < 0.01f || fx > 0.99f || fy > 0.99f ||
				std::abs(fx - fy) < 0.01f || std::abs(fx + fy - 1) < 0.01f)
				continue;
			Vector normal{ 0, 0, 1, 0 };
			for (size_t axis = 0; axis < 2; ++axis) {
				auto before = vertex.native, after = vertex.native;
				before[axis] -= 0.02f;
				after[axis] += 0.02f;
				normal[axis] = -(SurfaceHeight(heights, after, parameters, &texture) - SurfaceHeight(heights, before, parameters, &texture)) / 0.04f;
			}
			normal = Normalize3(normal);
			const float influence = SurfaceInfluence(vertex.native, parameters);
			for (size_t axis = 0; axis < 3; ++axis)
				normal[axis] = std::lerp(axis == 2 ? 1.0f : 0.0f, normal[axis], influence);
			normal = Normalize3(normal);
			Check(Dot3(normal, vertex.normal) > 0.9999f, "Analytic surface normal differs from independent height derivatives");
			++checkedGradients;
		}
		Check(!checkGradient || checkedGradients > 0, "Surface normal test did not exercise interior derivatives");
	}

	class Renderer
	{
	public:
		Renderer(const std::filesystem::path& root, const Heights& heights, bool hardware, const std::filesystem::path& reference = {})
		{
			ComPtr<IDXGIAdapter1> adapter;
			if (hardware) {
				ComPtr<IDXGIFactory6> factory;
				Check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
				Check(factory->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)));
				DXGI_ADAPTER_DESC1 description{};
				Check(adapter->GetDesc1(&description));
				Check((description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0, "No hardware adapter available");
				std::wcout << L"Adapter: " << description.Description << L'\n';
			}
			const auto type = hardware ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_WARP;
			HRESULT result = D3D11CreateDevice(adapter.Get(), type, nullptr, D3D11_CREATE_DEVICE_DEBUG, nullptr, 0,
				D3D11_SDK_VERSION, &device, nullptr, &context);
			if (result == DXGI_ERROR_SDK_COMPONENT_MISSING) {
				std::cout << "D3D11 debug layer unavailable.\n";
				result = D3D11CreateDevice(adapter.Get(), type, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context);
			}
			Check(result);
			if (SUCCEEDED(device.As(&messages)))
				std::cout << "D3D11 debug layer enabled.\n";
			std::ifstream file(reference.empty() ? root / "features/Terrain Tessellation/Shaders/TerrainTessellation/Terrain.hlsli" : reference, std::ios::binary);
			Check(file.good(), "Cannot read production terrain shader");
			std::string source{ std::istreambuf_iterator<char>{ file }, {} };
			if (!reference.empty())
				source += "\n#define TEST_ORIGINAL_SURFACE\n";
			source += R"(
StructuredBuffer<float4> Controls : register(t1);
struct Output { float4 Position : SV_POSITION; };
TerrainControlPoint TestVS(uint id : SV_VertexID) {
    TerrainControlPoint result = (TerrainControlPoint)0;
    result.Position = Controls[id];
    result.InstanceID = id / 4;
    return result;
}
[domain("quad")]
Output TestDS(TerrainFactors factors, float2 uv : SV_DomainLocation, const OutputPatch<TerrainControlPoint,4> patch) {
    TerrainControlPoint control = TerrainInterpolate(patch, uv);
#ifdef TEST_ORIGINAL_SURFACE
    control.Position.z = TerrainHeight(control.Position.xyz, TerrainPlayerRange, TerrainSurface);
#else
    float previousHeight;
    TerrainDisplace(control, patch, uv, false, factors, previousHeight);
    if (TerrainEyePosition.w != 0.0) {
        float4 samples[4] = {0.0.xxxx, 0.0.xxxx, 0.0.xxxx, 0.0.xxxx};
        control.Position.z = TerrainDeviation(0.0.xxx, 0.5.xx, samples, samples, 10.0, 20.0);
    }
#endif
    Output result;
    result.Position = float4(control.Position.xyz, control.InstanceID);
    return result;
}
[maxvertexcount(3)]
void TestGS(triangle Output input[3], inout TriangleStream<Output> stream) {
    stream.Append(input[0]); stream.Append(input[1]); stream.Append(input[2]);
}
)";
			CreateShaders(source);
			CreateInputs(heights);
			CreateOutputs();
		}

		std::vector<Vector> Draw(const Parameters& parameters)
		{
			auto uploaded = parameters;
			if (uploaded.previousBounds == Vector{})
				uploaded.previousBounds = uploaded.bounds;
			context->UpdateSubresource(constants.Get(), 0, nullptr, &uploaded, 0, 0);
			context->VSSetShader(vs.Get(), nullptr, 0);
			context->HSSetShader(hs.Get(), nullptr, 0);
			context->DSSetShader(ds.Get(), nullptr, 0);
			context->GSSetShader(gs.Get(), nullptr, 0);
			context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_4_CONTROL_POINT_PATCHLIST);
			ID3D11ShaderResourceView* view = controls.Get();
			context->VSSetShaderResources(1, 1, &view);
			view = field.Get();
			context->HSSetShaderResources(0, 1, &view);
			context->DSSetShaderResources(0, 1, &view);
			ID3D11Buffer* buffer = constants.Get();
			context->HSSetConstantBuffers(3, 1, &buffer);
			context->DSSetConstantBuffers(3, 1, &buffer);
			buffer = output.Get();
			UINT offset = 0;
			context->SOSetTargets(1, &buffer, &offset);
			context->Begin(statistics.Get());
			context->Draw(PatchCount * 4, 0);
			context->End(statistics.Get());
			buffer = nullptr;
			context->SOSetTargets(1, &buffer, &offset);
			context->CopyResource(readback.Get(), output.Get());
			D3D11_MAPPED_SUBRESOURCE mapped{};
			Check(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped));
			D3D11_QUERY_DATA_SO_STATISTICS result{};
			const auto status = context->GetData(statistics.Get(), &result, sizeof(result), 0);
			if (status != S_OK || result.NumPrimitivesWritten != result.PrimitivesStorageNeeded || result.NumPrimitivesWritten * 3 > MaximumVertices) {
				context->Unmap(readback.Get(), 0);
				throw std::runtime_error("Incomplete tessellation stream output");
			}
			const auto* begin = static_cast<const Vector*>(mapped.pData);
			std::vector<Vector> vertices(begin, begin + result.NumPrimitivesWritten * 3);
			context->Unmap(readback.Get(), 0);
			return vertices;
		}

		void VerifyDebugMessages() const
		{
			if (!messages)
				return;
			bool valid = true;
			const auto count = messages->GetNumStoredMessages();
			for (UINT64 i = 0; i < count; ++i) {
				SIZE_T size = 0;
				Check(messages->GetMessage(i, nullptr, &size));
				std::vector<std::byte> storage(size);
				auto* message = reinterpret_cast<D3D11_MESSAGE*>(storage.data());
				Check(messages->GetMessage(i, message, &size));
				if (message->Severity <= D3D11_MESSAGE_SEVERITY_WARNING) {
					std::cerr << message->pDescription << '\n';
					valid = false;
				}
			}
			Check(valid, "D3D11 debug layer reported warnings or errors");
			std::cout << "D3D11 debug layer: zero warnings/errors.\n";
		}

		void VerifyDrawState()
		{
			ComPtr<ID3D11DeviceContext1> ranged;
			Check(context.As(&ranged));
			ranged->VSSetShader(vs.Get(), nullptr, 0);
			D3D11_BUFFER_DESC desc{};
			desc.ByteWidth = 512;
			desc.Usage = D3D11_USAGE_DEFAULT;
			desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
			ComPtr<ID3D11Buffer> firstBuffer, secondBuffer;
			Check(device->CreateBuffer(&desc, nullptr, &firstBuffer));
			Util::SetResourceName(firstBuffer.Get(), "TerrainTessellationTest::FirstConstants");
			Check(device->CreateBuffer(&desc, nullptr, &secondBuffer));
			Util::SetResourceName(secondBuffer.Get(), "TerrainTessellationTest::SecondConstants");
			desc.ByteWidth = 12;
			desc.BindFlags = D3D11_BIND_INDEX_BUFFER;
			ComPtr<ID3D11Buffer> firstIndices, secondIndices;
			Check(device->CreateBuffer(&desc, nullptr, &firstIndices));
			Util::SetResourceName(firstIndices.Get(), "TerrainTessellationTest::FirstIndices");
			Check(device->CreateBuffer(&desc, nullptr, &secondIndices));
			Util::SetResourceName(secondIndices.Get(), "TerrainTessellationTest::SecondIndices");
			ID3D11Buffer* first = firstBuffer.Get();
			ID3D11Buffer* second = secondBuffer.Get();
			const UINT start = 16, count = 16;
			ranged->VSSetConstantBuffers1(0, 1, &first, &start, &count);
			ranged->VSSetConstantBuffers1(12, 1, &second, &start, &count);
			ranged->VSSetConstantBuffers1(13, 1, &first, &start, &count);
			ranged->DSSetConstantBuffers1(0, 1, &second, &start, &count);
			ranged->DSSetConstantBuffers1(13, 1, &second, &start, &count);
			ranged->HSSetConstantBuffers1(3, 1, &second, &start, &count);
			for (UINT slot : { 2u, 12u, 13u })
				ranged->HSSetConstantBuffers1(slot, 1, &second, &start, &count);
			ranged->HSSetConstantBuffers1(4, 1, &second, &start, &count);
			ranged->IASetIndexBuffer(firstIndices.Get(), DXGI_FORMAT_R16_UINT, 0);
			ranged->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
			ID3D11ShaderResourceView* originalView = controls.Get();
			ranged->HSSetShaderResources(0, 1, &originalView);
			ranged->HSSetShaderResources(2, 1, &originalView);
			ranged->DSSetShaderResources(0, 1, &originalView);
			ranged->VSSetShaderResources(1, 1, &originalView);
			ranged->DSSetShaderResources(1, 1, &originalView);
			ranged->HSSetShader(nullptr, nullptr, 0);
			ranged->DSSetShader(nullptr, nullptr, 0);
			{
				TerrainTessellationD3D::DrawState native(ranged.Get());
				Check(!native.NativeFailureReason(vs.Get()), "Native draw admission rejected the matching pipeline");
				Check(!native.UsesFrameBuffer(second, 16), "Camera snapshot must not match a shifted constant range");
				Check(!native.NativeFailureReason(vs.Get(), firstIndices.Get()), "Native draw admission rejected its original index buffer");
				const auto* reason = native.NativeFailureReason(vs.Get(), secondIndices.Get());
				Check(reason && std::string_view(reason) == "The terrain index buffer changed before drawing", "Native draw admission did not identify a replaced index buffer");
			}
			ranged->VSSetConstantBuffers(12, 1, &second);
			{
				TerrainTessellationD3D::DrawState native(ranged.Get());
				Check(native.UsesFrameBuffer(second, 32) && !native.UsesFrameBuffer(first, 32) && !native.UsesFrameBuffer(nullptr, 32), "Camera snapshot identity must match the bound buffer");
			}
			const UINT zero = 0;
			ranged->VSSetConstantBuffers1(12, 1, &second, &zero, &count);
			{
				TerrainTessellationD3D::DrawState native(ranged.Get());
				Check(!native.UsesFrameBuffer(second, 32), "A truncated camera buffer range must not use the full cached snapshot");
			}
			ranged->VSSetConstantBuffers1(12, 1, &second, &start, &count);
			for (bool clip : { false, true }) {
				D3D11_RASTERIZER_DESC rasterizerDescription{};
				rasterizerDescription.FillMode = D3D11_FILL_SOLID;
				rasterizerDescription.CullMode = D3D11_CULL_BACK;
				rasterizerDescription.DepthClipEnable = clip;
				ComPtr<ID3D11RasterizerState> rasterizer;
				Check(device->CreateRasterizerState(&rasterizerDescription, &rasterizer));
				Util::SetResourceName(rasterizer.Get(), "TerrainTessellationTest::DepthClipState");
				ranged->RSSetState(rasterizer.Get());
				TerrainTessellationD3D::DrawState native(ranged.Get());
				Check(native.DepthClipEnabled() == clip, "Aggressive culling ignored the pass depth-clip state");
			}
			ranged->RSSetState(nullptr);
			const auto verifyRejection = [&](const char* expected) {
				TerrainTessellationD3D::DrawState native(ranged.Get());
				const auto* reason = native.NativeFailureReason(vs.Get(), firstIndices.Get());
				Check(reason && std::string_view(reason) == expected, "Native draw admission reported the wrong binding mismatch");
			};
			ranged->VSSetShader(nullptr, nullptr, 0);
			verifyRejection("The terrain vertex shader changed before drawing");
			ranged->VSSetShader(vs.Get(), nullptr, 0);
			ranged->HSSetShader(hs.Get(), nullptr, 0);
			verifyRejection("Another hull shader is active on a terrain pass");
			ranged->HSSetShader(nullptr, nullptr, 0);
			ranged->DSSetShader(ds.Get(), nullptr, 0);
			verifyRejection("Another domain shader is active on a terrain pass");
			ranged->DSSetShader(nullptr, nullptr, 0);
			ranged->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
			verifyRejection("A terrain pass does not use a triangle list");
			ranged->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
			ranged->IASetIndexBuffer(firstIndices.Get(), DXGI_FORMAT_R32_UINT, 0);
			verifyRejection("A terrain pass does not use 16-bit indices");
			ranged->IASetIndexBuffer(firstIndices.Get(), DXGI_FORMAT_R16_UINT, 2);
			verifyRejection("A terrain pass uses a nonzero index buffer offset");
			ranged->IASetIndexBuffer(firstIndices.Get(), DXGI_FORMAT_R16_UINT, 0);
			ranged->HSSetShader(hs.Get(), nullptr, 0);
			ranged->DSSetShader(ds.Get(), nullptr, 0);
			std::array<ID3D11ShaderResourceView*, 7> originalMaterials;
			originalMaterials.fill(originalView);
			ranged->DSSetShaderResources(3, 7, originalMaterials.data());
			ranged->HSSetShaderResources(9, 1, &originalView);
			ranged->HSSetConstantBuffers1(7, 1, &second, &start, &count);
			ranged->DSSetConstantBuffers1(7, 1, &second, &start, &count);
			D3D11_SAMPLER_DESC sampling{};
			sampling.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
			sampling.AddressU = sampling.AddressV = sampling.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
			sampling.MaxLOD = D3D11_FLOAT32_MAX;
			ComPtr<ID3D11SamplerState> originalSampler;
			Check(device->CreateSamplerState(&sampling, &originalSampler));
			Util::SetResourceName(originalSampler.Get(), "TerrainTessellationTest::OriginalMaterialSampler");
			auto* sampler = originalSampler.Get();
			ranged->DSSetSamplers(0, 1, &sampler);
			ConstantState vertexConstants, domainConstants;
			ranged->VSGetConstantBuffers1(0, ConstantState::Count, vertexConstants.buffers.Put(), vertexConstants.first.data(), vertexConstants.count.data());
			ranged->DSGetConstantBuffers1(0, ConstantState::Count, domainConstants.buffers.Put(), domainConstants.first.data(), domainConstants.count.data());
			{
				TerrainTessellationD3D::DrawState restore(ranged.Get(), true, true);
				Check(restore.NativeFailureReason(vs.Get()) != nullptr, "Native draw admission accepted existing tessellation");
				restore.BindDomainConstants();
				restore.BindCullConstants();
				restore.BindCullConstants();
				for (UINT slot : { 2u, 12u, 13u }) {
					ComPtr<ID3D11Buffer> actual;
					UINT firstRange{}, rangeCount{};
					ranged->HSGetConstantBuffers1(slot, 1, &actual, &firstRange, &rangeCount);
					Check(actual.Get() == vertexConstants.buffers.values[slot] && firstRange == vertexConstants.first[slot] && rangeCount == vertexConstants.count[slot],
						"Cull stage did not inherit the active native CB ranges");
				}
				VerifyDomainConstants(ranged.Get(), vertexConstants);
				std::array<ID3D11ShaderResourceView*, 7> materialViews;
				materialViews.fill(field.Get());
				restore.BindMaterial(first, materialViews.data(), sampler);
				ComPtr<ID3D11ShaderResourceView> hullAttributes;
				ranged->HSGetShaderResources(9, 1, &hullAttributes);
				Check(hullAttributes.Get() == field.Get(), "Material detail did not bind hull attributes");
				materialViews.fill(nullptr);
				restore.BindMaterial(first, materialViews.data(), nullptr);

				ranged->VSSetShader(nullptr, nullptr, 0);
				ranged->HSSetShader(nullptr, nullptr, 0);
				ranged->DSSetShader(nullptr, nullptr, 0);
				ranged->DSSetConstantBuffers(0, 1, &first);
				ranged->HSSetConstantBuffers(3, 1, &first);
				ranged->HSSetConstantBuffers(4, 1, &first);
				ID3D11ShaderResourceView* replacement = field.Get();
				ranged->HSSetShaderResources(0, 1, &replacement);
				ranged->HSSetShaderResources(2, 1, &replacement);
				ranged->DSSetShaderResources(0, 1, &replacement);
				ranged->VSSetShaderResources(1, 1, &replacement);
				ranged->DSSetShaderResources(1, 1, &replacement);
				ranged->IASetIndexBuffer(secondIndices.Get(), DXGI_FORMAT_R32_UINT, 4);
				ranged->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_4_CONTROL_POINT_PATCHLIST);
			}
			VerifyDomainConstants(ranged.Get(), domainConstants);
			ComPtr<ID3D11ShaderResourceView> restoredAttributes;
			ranged->HSGetShaderResources(9, 1, &restoredAttributes);
			Check(restoredAttributes.Get() == originalView, "Material hull attributes were not restored");
			ComPtr<ID3D11Buffer> restoredMaterialBuffer;
			UINT materialFirst{}, materialCount{};
			ranged->HSGetConstantBuffers1(7, 1, &restoredMaterialBuffer, &materialFirst, &materialCount);
			Check(restoredMaterialBuffer.Get() == second && materialFirst == start && materialCount == count, "Material hull constant range was not restored");
			for (UINT slot = 3; slot < 10; ++slot) {
				ComPtr<ID3D11ShaderResourceView> actual;
				ranged->DSGetShaderResources(slot, 1, &actual);
				Check(actual.Get() == originalView, "Material SRV state leaked from a terrain draw");
			}
			ComPtr<ID3D11SamplerState> restoredSampler;
			ranged->DSGetSamplers(0, 1, &restoredSampler);
			Check(restoredSampler.Get() == originalSampler.Get(), "Material sampler state was not restored");

			ComPtr<ID3D11VertexShader> restoredVS;
			ComPtr<ID3D11HullShader> restoredHS;
			ComPtr<ID3D11DomainShader> restoredDS;
			ranged->VSGetShader(&restoredVS, nullptr, nullptr);
			ranged->HSGetShader(&restoredHS, nullptr, nullptr);
			ranged->DSGetShader(&restoredDS, nullptr, nullptr);
			Check(restoredVS.Get() == vs.Get() && restoredHS.Get() == hs.Get() && restoredDS.Get() == ds.Get(), "Draw state did not restore every shader stage");
			ComPtr<ID3D11Buffer> restoredBuffer;
			UINT restoredStart = 0, restoredCount = 0;
			ranged->HSGetConstantBuffers1(3, 1, &restoredBuffer, &restoredStart, &restoredCount);
			Check(restoredBuffer.Get() == secondBuffer.Get() && restoredStart == start && restoredCount == count, "Hull CB range was not restored");
			for (UINT slot : { 2u, 12u, 13u }) {
				restoredBuffer.Reset();
				ranged->HSGetConstantBuffers1(slot, 1, &restoredBuffer, &restoredStart, &restoredCount);
				Check(restoredBuffer.Get() == secondBuffer.Get() && restoredStart == start && restoredCount == count, "Cull CB range was not restored");
			}
			ComPtr<ID3D11ShaderResourceView> boundsView;
			ranged->HSGetShaderResources(2, 1, &boundsView);
			Check(boundsView.Get() == originalView, "Patch bounds SRV was not restored");
			ComPtr<ID3D11ShaderResourceView> hullView, domainView;
			ranged->HSGetShaderResources(0, 1, &hullView);
			ranged->DSGetShaderResources(0, 1, &domainView);
			Check(hullView.Get() == originalView && domainView.Get() == originalView, "Height resource slots were not restored");
			restoredBuffer.Reset();
			ranged->HSGetConstantBuffers1(4, 1, &restoredBuffer, &restoredStart, &restoredCount);
			Check(restoredBuffer.Get() == secondBuffer.Get() && restoredStart == start && restoredCount == count, "Decal hull CB range was not restored");
			hullView.Reset();
			domainView.Reset();
			ranged->VSGetShaderResources(1, 1, &hullView);
			ranged->DSGetShaderResources(1, 1, &domainView);
			Check(hullView.Get() == originalView && domainView.Get() == originalView, "Decal SRV bindings were not restored");
			ComPtr<ID3D11Buffer> restoredIndices;
			DXGI_FORMAT format;
			UINT offset;
			D3D11_PRIMITIVE_TOPOLOGY topology;
			ranged->IAGetIndexBuffer(&restoredIndices, &format, &offset);
			ranged->IAGetPrimitiveTopology(&topology);
			Check(restoredIndices.Get() == firstIndices.Get() && format == DXGI_FORMAT_R16_UINT && offset == 0 && topology == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST,
				"Index buffer or topology was not restored");
		}

		static CullingCase CullView(float shift = 0, float scale = 0.002f)
		{
			CullingCase view;
			for (auto& projection : view.projection)
				projection = { Vector{ scale, 0, 0, shift }, Vector{ 0, scale, 0, 0 }, Vector{ 0, 0, 0.0001f, 0.5f }, Vector{ 0, 0, 0, 1 } };
			return view;
		}

		static bool TriangleMayBeVisible(const ContractVertex* triangle, bool stereo, bool depth)
		{
			// Independent clip-space oracle: only a common outside plane can reject a triangle.
			for (uint32_t plane = 0; plane < (stereo ? 7u : 6u); ++plane) {
				if (!depth && (plane == 4 || plane == 5))
					continue;
				bool outside = true;
				for (uint32_t vertex = 0; vertex < 3; ++vertex) {
					const auto& p = triangle[vertex].position;
					const float distance = plane == 6 ? triangle[vertex].normal[3] :
					                       plane == 4 ? p[2] :
					                       plane == 5 ? p[3] - p[2] :
					                                    p[3] + (plane % 2 == 0 ? p[plane / 2] : -p[plane / 2]);
					outside = outside && std::isfinite(distance) && distance < -1e-6f;
				}
				if (outside)
					return false;
			}
			return true;
		}

		void VerifyPatchCulling(const std::filesystem::path& root)
		{
			uint64_t triangles = 0, removed = 0;
			const auto compare = [&](Parameters parameters, CullingCase view, bool vr, bool lighting, bool reversed, bool offset = false, float cullMode = 1) {
				parameters.eye[3] = offset ? 5.0f : 0.0f;
				parameters.origin[3] = 0;
				const auto reference = CaptureNativeContract(root, parameters, vr, lighting, offset, reversed, false, 0, false, nullptr, &view);
				parameters.origin[3] = cullMode;
				const auto culled = CaptureNativeContract(root, parameters, vr, lighting, offset, reversed, false, 0, false, nullptr, &view);
				size_t retained = 0;
				for (size_t i = 0; i < reference.size(); i += 3) {
					bool equal = retained + 3 <= culled.size();
					if (equal)
						for (size_t vertex = 0; vertex < 3; ++vertex)
							equal = equal && std::memcmp(&reference[i + vertex], &culled[retained + vertex], sizeof(ContractVertex)) == 0;
					if (equal)
						retained += 3;
					else
						Check(!TriangleMayBeVisible(reference.data() + i, vr && view.stereo != 0, cullMode >= 4), "Culling removed or changed a potentially visible triangle");
				}
				Check(retained == culled.size(), "Culling changed retained domain output");
				triangles += reference.size() / 3;
				removed += (reference.size() - culled.size()) / 3;
				if (view.shadow == 3 || view.missingBounds)
					Check(reference.size() == culled.size(), "Unsupported projection or missing bounds did not retain every patch");
				return std::pair{ reference.size(), culled.size() };
			};
			Parameters parameters;
			parameters.quality = { 3, 8, 1, 0 };
			parameters.surface[1] = 128;
			parameters.shape = { 2, 512, 1, 0 };
			for (float cullMode : { 1.0f, 7.0f })
				for (bool reversed : { false, true }) {
					auto view = CullView();
					for (auto& projection : view.projection)
						projection[2] = { 0, 0, 0, reversed ? 5.5f : -4.5f };
					view.eyeClip.fill({ 0, 0, reversed ? -1.0f : 1.0f, reversed ? 1.0f : 0.0f });
					const auto offset = compare(parameters, view, true, false, reversed, true, cullMode);
					Check(offset.first == offset.second, "Offset-depth stereo clip plane removed visible terrain");
					view.shadow = 2;
					for (auto& projection : view.projection)
						projection[2] = { 0, 0, 0, -2 };
					view.eyeClip.fill({ 0, 0, 1, 0.5f });
					const auto clamped = compare(parameters, view, true, false, reversed, false, cullMode);
					Check(clamped.first == clamped.second, "Clamped-shadow stereo clip plane removed visible terrain");
				}
			for (float cullMode : { 1.0f, 7.0f }) {
				for (bool vr : { false, true })
					for (bool lighting : { false, true })
						for (bool reversed : { false, true })
							for (uint32_t shadow = 0; shadow < (lighting ? 1u : 4u); ++shadow) {
								for (float shift : { 0.0f, 1.2f, 4.0f }) {
									auto view = CullView(shift);
									view.shadow = shadow;
									const auto [before, after] = compare(parameters, view, vr, lighting, reversed, false, cullMode);
									if (shadow != 3)
										Check(shift == 0 ? after == before : (shift == 4 ? after == 0 : after > 0 && after < before), "Synthetic visibility case did not exercise expected culling");
								}
								if (shadow == 0 && !lighting)
									compare(parameters, CullView(1.2f), vr, lighting, reversed, true, cullMode);
							}
				for (bool vr : { false, true }) {
					auto view = CullView(4);
					view.missingBounds = true;
					compare(parameters, view, vr, false, false, false, cullMode);
					view = CullView(4);
					view.projection[0][0][0] = std::numeric_limits<float>::quiet_NaN();
					compare(parameters, view, vr, false, false, false, cullMode);
					view = CullView();
					view.stereo = 0;
					compare(parameters, view, vr, false, false, false, cullMode);
				}
				for (float translation : { 100000.0f, 10000000.0f, 1000000000.0f }) {
					auto view = CullView(1.2f, 1.0f / 512);
					view.worldOffset = translation;
					for (auto& projection : view.projection) {
						projection[0][3] -= translation / 512;
						projection[1][3] += translation / 512;
					}
					compare(parameters, view, true, true, false, false, cullMode);
				}
				for (uint32_t eye = 0; eye < 2; ++eye) {
					auto view = CullView(4);
					view.projection[eye] = CullView().projection[eye];
					const auto [before, after] = compare(parameters, view, true, false, false, false, cullMode);
					Check(cullMode == 1 ? before == after : after * 2 == before, "Conservative union or aggressive per-eye rejection failed");
				}
				std::mt19937 random(9471);
				std::uniform_real_distribution<float> unit(-1, 1);
				for (uint32_t i = 0; i < 96; ++i) {
					auto view = CullView(unit(random) * 3, 0.002f + std::abs(unit(random)) * 0.01f);
					if (i % 4 == 0) {
						for (auto& edge : view.eyeClip)
							edge = { unit(random), unit(random), unit(random), unit(random) };
						for (auto& offset : view.eyeOffset)
							offset = unit(random);
					}
					for (auto& projection : view.projection) {
						projection[0][1] = unit(random) * 0.005f;
						projection[1][0] = unit(random) * 0.005f;
						projection[1][2] = unit(random) * 0.002f;
						projection[3] = { 0, unit(random) * 0.005f, unit(random) * 0.002f, unit(random) };
					}
					parameters.quality = { float(1 + i % 4), 8, 1, float(i % 2) };
					parameters.shape = { float(i % 3), float((i % 5) * 128), float(i % 3) * 0.5f, 0 };
					parameters.range = { -64, -128, 0, i % 3 == 0 ? 160.0f : 0.0f };
					parameters.previousRange = parameters.range;
					compare(parameters, view, i % 2 != 0, i % 3 == 0, i % 4 == 0, false, cullMode);
				}
				for (float depth : { -2.0f, 0.0f, 0.5f, 1.0f, 2.0f }) {
					auto view = CullView();
					for (auto& projection : view.projection)
						projection[2] = { 0, 0, 0, depth };
					parameters.quality = { 3, 8, 1, 0 };
					const auto [before, after] = compare(parameters, view, true, false, false, false, cullMode);
					Check(cullMode == 1 || (depth >= 0 && depth <= 1) ? before == after : after == 0, "Depth-only rejection did not match clipping");
					compare(parameters, view, true, false, true, true, cullMode);
					view.shadow = 2;
					compare(parameters, view, true, false, false, false, cullMode);
					view.shadow = 3;
					compare(parameters, view, true, false, false, false, cullMode);
					view.shadow = 0;
					if (cullMode > 1) {
						const auto retained = compare(parameters, view, true, false, false, false, 3);
						Check(retained.first == retained.second, "Depth-clamp fallback removed depth-only patches");
					}
				}
			}
			Check(removed > 0, "Culling assay did not skip any geometry");
			std::cout << "Culling oracle: " << triangles << " reference triangles, " << removed << " safely removed; no visible losses.\n";
		}

		std::pair<double, UINT64> MeasureCullingDraw(UINT patches = PatchCount, UINT instances = 64, UINT draws = 16, UINT warmup = 1, UINT resolution = 256, ID3D11RenderTargetView* colour = nullptr)
		{
			context->GSSetShader(nullptr, nullptr, 0);
			D3D11_TEXTURE2D_DESC textureDescription{};
			textureDescription.Width = textureDescription.Height = resolution;
			textureDescription.MipLevels = textureDescription.ArraySize = 1;
			textureDescription.Format = DXGI_FORMAT_D32_FLOAT;
			textureDescription.SampleDesc.Count = 1;
			textureDescription.BindFlags = D3D11_BIND_DEPTH_STENCIL;
			ComPtr<ID3D11Texture2D> depth;
			ComPtr<ID3D11DepthStencilView> depthView;
			Check(device->CreateTexture2D(&textureDescription, nullptr, &depth));
			Util::SetResourceName(depth.Get(), "TerrainTessellationTest::BenchmarkDepth");
			Check(device->CreateDepthStencilView(depth.Get(), nullptr, &depthView));
			Util::SetResourceName(depthView.Get(), "TerrainTessellationTest::BenchmarkDepth DSV");
			context->OMSetRenderTargets(colour ? 1 : 0, colour ? &colour : nullptr, depthView.Get());
			const D3D11_VIEWPORT viewport{ 0, 0, float(resolution), float(resolution), 0, 1 };
			context->RSSetViewports(1, &viewport);
			std::array<ComPtr<ID3D11Query>, 4> queries;
			const std::array kinds{ D3D11_QUERY_TIMESTAMP_DISJOINT, D3D11_QUERY_TIMESTAMP, D3D11_QUERY_TIMESTAMP, D3D11_QUERY_PIPELINE_STATISTICS };
			for (size_t i = 0; i < queries.size(); ++i) {
				const D3D11_QUERY_DESC description{ kinds[i], 0 };
				Check(device->CreateQuery(&description, &queries[i]));
				Util::SetResourceName(queries[i].Get(), "TerrainTessellationTest::BenchmarkQuery");
			}
			context->ClearDepthStencilView(depthView.Get(), D3D11_CLEAR_DEPTH, 1, 0);
			for (UINT i = 0; i < warmup; ++i)
				context->DrawInstanced(patches * 4, instances, 0, 0);
			context->Begin(queries[0].Get());
			context->Begin(queries[3].Get());
			context->End(queries[1].Get());
			for (UINT i = 0; i < draws; ++i)
				context->DrawInstanced(patches * 4, instances, 0, 0);
			context->End(queries[2].Get());
			context->End(queries[3].Get());
			context->End(queries[0].Get());
			context->CopyResource(readback.Get(), output.Get());
			D3D11_MAPPED_SUBRESOURCE mapped{};
			Check(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped));
			context->Unmap(readback.Get(), 0);
			D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint{};
			D3D11_QUERY_DATA_PIPELINE_STATISTICS counts{};
			UINT64 first{}, last{};
			Check(context->GetData(queries[0].Get(), &disjoint, sizeof(disjoint), 0) == S_OK && !disjoint.Disjoint && disjoint.Frequency != 0, "GPU timestamp sample unavailable");
			Check(context->GetData(queries[1].Get(), &first, sizeof(first), 0) == S_OK && context->GetData(queries[2].Get(), &last, sizeof(last), 0) == S_OK, "GPU timestamps incomplete");
			Check(context->GetData(queries[3].Get(), &counts, sizeof(counts), 0) == S_OK, "GPU pipeline counts incomplete");
			return { double(last - first) * 1000 / disjoint.Frequency / draws, counts.DSInvocations / draws };
		}

		void BenchmarkCulling(const std::filesystem::path& root)
		{
			std::cout << "Synthetic depth workload: 384 patches/draw, 16 draws/sample, median of 7 rotating triplets. Times are not game frame times.\nmode,visibility,off_ms,side_ms,full_ms,off_ds,side_ds,full_ds\n";
			for (uint32_t mode = 0; mode < 5; ++mode)
				for (uint32_t visibility = 0; visibility < 5; ++visibility) {
					Parameters parameters;
					constexpr std::array<float, 5> factors{ 1, 3, 8, 16, 8 };
					parameters.quality = { factors[mode], 8, 1, mode == 4 ? 1.0f : 0.0f };
					parameters.shape = { 1.5f, 75, 0.15f, 0 };
					parameters.previousShape = parameters.shape;
					parameters.previousSurface = parameters.surface;
					parameters.previousRange = parameters.range;
					auto view = CullView(visibility == 1 ? 1.2f : visibility == 2 ? 4.0f :
																					0.0f);
					if (visibility == 3)
						view.projection[1][0][3] = 4;
					if (visibility == 4)
						for (auto& projection : view.projection)
							projection[2] = { 0, 0, 0, 2 };
					std::array<std::vector<double>, 3> timings;
					std::array<UINT64, 3> counts{};
					for (uint32_t repeat = 0; repeat < 7; ++repeat)
						for (uint32_t condition = 0; condition < 3; ++condition) {
							const auto enabled = (condition + repeat) % 3;
							parameters.origin[3] = enabled == 2 ? 7.0f : float(enabled);
							CaptureNativeContract(root, parameters, true, false, false, false, false, 0, false, nullptr, &view);
							const auto [ms, invocations] = MeasureCullingDraw();
							timings[enabled].push_back(ms);
							counts[enabled] = invocations;
						}
					for (auto& values : timings)
						std::sort(values.begin(), values.end());
					Check(counts[0] > 0 && (visibility == 1 || visibility == 2 ? counts[1] < counts[0] : counts[1] == counts[0]) &&
							  (visibility == 3 ? counts[2] * 2 == counts[0] : visibility == 4 ? counts[2] == 0 :
																								counts[2] == counts[1]),
						"Benchmark did not execute the expected domain workload");
					constexpr std::array labels{ "visible", "partial", "hidden", "one-eye", "depth-only" };
					std::cout << (mode == 4 ? "adaptive8" : std::to_string(uint32_t(factors[mode]))) << ',' << labels[visibility]
							  << ','
							  << timings[0][3] << ',' << timings[1][3] << ',' << timings[2][3] << ',' << counts[0] << ',' << counts[1] << ',' << counts[2] << '\n';
				}
		}

		void BenchmarkCullingBindings()
		{
			context->ClearState();
			ComPtr<ID3D11DeviceContext1> ranged;
			Check(context.As(&ranged));
			std::array<std::vector<double>, 2> times;
			for (uint32_t repeat = 0; repeat < 7; ++repeat)
				for (uint32_t condition = 0; condition < 2; ++condition) {
					const bool cull = (condition + repeat) % 2 != 0;
					constexpr uint32_t draws = 4096;
					const auto begin = std::chrono::steady_clock::now();
					for (uint32_t draw = 0; draw < draws; ++draw) {
						TerrainTessellationD3D::DrawState restore(ranged.Get());
						restore.BindDomainConstants();
						if (cull) {
							restore.BindCullConstants();
							auto* bounds = patchBounds.Get();
							context->HSSetShaderResources(2, 1, &bounds);
						}
					}
					times[cull].push_back(std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - begin).count() / draws);
				}
			for (auto& values : times)
				std::sort(values.begin(), values.end());
			std::cout << "CPU state capture/bind/restore (debug-layer diagnostic), off_ns=" << times[0][3]
					  << ",cull_ns=" << times[1][3] << '\n';
		}

		void BenchmarkCullingThreshold(const std::filesystem::path& root, const Heights& heights, bool automatic = false, bool rangeEdge = false, bool flatTerrain = false)
		{
			const auto grid = CreateControls(ControlVertices(heights, 16, 16, 0, 0));
			if (flatTerrain)
				std::cout << "Adversarial workload: flat terrain with adaptive subdivision.\n";
			if (rangeEdge)
				std::cout << "Adversarial workload: 256-unit range within the visible edge of the quad.\n";
			std::cout << "Synthetic full terrain quad: 256 distinct patches x 2 eyes, 256 draws/sample after 16 warmup draws, median of 7 rotating condition orders.\n"
						 "factor,hidden_columns,off_ms,side_ms,full_ms,off_ds,side_ds,full_ds";
			if (automatic)
				std::cout << ",auto_side_ms,auto_full_ms,auto_side_on,auto_full_on";
			std::cout << '\n';
			for (uint32_t mode : flatTerrain ? std::vector<uint32_t>{ 17, 18 } : std::vector<uint32_t>{ 1, 2, 3, 4, 5, 6, 8, 16, 17, 18 })
				for (uint32_t hidden = 0; hidden <= 16; hidden += 2) {
					Parameters parameters;
					parameters.quality = { float(std::min(mode, 16u)), mode == 18 ? 16.0f : 8.0f, 4, mode > 16 ? 1.0f : 0.0f };
					parameters.shape = { 1.5f, 75, 0.15f, 0 };
					parameters.surface = { 1, 5, 0.25f, 1024 };
					parameters.range = rangeEdge ? Vector{ -1792, -1024, 0, 256 } : Vector{ -1024, -1024, 0, 3000 };
					parameters.bounds = { -2048, -2048, 0, 0 };
					parameters.previousShape = parameters.shape;
					parameters.previousSurface = parameters.surface;
					parameters.previousRange = parameters.range;
					auto view = CullView(1 + float(hidden) / 8 + 2.0f / 1024, 1.0f / 1024);
					for (auto& projection : view.projection) {
						projection[1][3] = 1;
						projection[2] = { 0, 0, 0, 0.5f };
					}
					TerrainTessellationCulling::Source source;
					source.eyes = 2;
					for (uint32_t eye = 0; eye < 2; ++eye) {
						std::memcpy(source.projection[eye].data(), view.projection[eye].data(), sizeof(source.projection[eye]));
						source.cameraOrigin[eye] = { -float(eye * 3 + 1), -(float(eye) * 2 - 2), -7 };
					}
					const auto policyView = TerrainTessellationCulling::Prepare(source);
					const auto interval = TerrainTessellationSurface::QuadBounds(TerrainTessellationSurface::BuildPatchBounds(TerrainTessellationSurface::BuildHeightTexture(heights)), 0);
					const TerrainTessellationCulling::Point center{ -1024, -1024, (interval.minimum + interval.maximum) * .5f };
					const TerrainTessellationCulling::Point extent{ 1024, 1024, (interval.maximum - interval.minimum) * .5f };
					const auto threshold = TerrainTessellationCulling::MinimumHiddenFraction(mode <= 16, std::min(mode, 16u), !rangeEdge);
					const std::array<uint32_t, 5> selection{ 0, 1, 2,
						TerrainTessellationCulling::HiddenFraction(policyView, center, extent, false) >= threshold ? 1u : 0u,
						TerrainTessellationCulling::HiddenFraction(policyView, center, extent, true) >= threshold ? 2u : 0u };
					const uint32_t conditions = automatic ? 5u : 3u;
					std::array<std::vector<double>, 5> timings;
					std::array<UINT64, 5> counts{};
					for (uint32_t repeat = 0; repeat < 7; ++repeat)
						for (uint32_t condition = 0; condition < conditions; ++condition) {
							const auto enabled = (condition + repeat) % conditions;
							const auto chosen = selection[enabled];
							parameters.origin[3] = chosen == 2 ? 7.0f : float(chosen);
							CaptureNativeContract(root, parameters, true, false, false, false, false, 0, false, nullptr, &view);
							auto* binding = grid.Get();
							context->VSSetShaderResources(1, 1, &binding);
							const auto [ms, invocations] = MeasureCullingDraw(256, 2, 256, 16);
							timings[enabled].push_back(ms);
							counts[enabled] = invocations;
						}
					for (auto& values : timings)
						std::sort(values.begin(), values.end());
					Check(counts[0] > 0 && counts[1] == counts[2] &&
							  (hidden == 0 ? counts[1] == counts[0] : hidden == 16 ? counts[1] == 0 :
																					 counts[1] > 0 && counts[1] < counts[0]),
						"Threshold sweep did not execute its expected visibility workload");
					std::cout << (mode > 16 ? (mode == 18 ? "adaptive16" : "adaptive8") : std::to_string(mode)) << ',' << hidden
							  << ',' << timings[0][3] << ',' << timings[1][3] << ',' << timings[2][3]
							  << ',' << counts[0] << ',' << counts[1] << ',' << counts[2];
					if (automatic) {
						Check(counts[3] == counts[selection[3]] && counts[4] == counts[selection[4]], "Automatic selection changed the selected shader workload");
						std::cout << ',' << timings[3][3] << ',' << timings[4][3] << ',' << (selection[3] != 0) << ',' << (selection[4] != 0);
					}
					std::cout << '\n';
				}
		}

		void VerifyNativeContracts(const std::filesystem::path& root, const Heights& heights)
		{
			const auto texture = TerrainTessellationSurface::BuildHeightTexture(heights);
			Parameters parameters;
			parameters.quality = { 4, 8, 0.5f, 1 };
			parameters.previousSurface = { 0.35f, 2, 0.5f, 1024 };
			parameters.previousRange = { -32, -80, 0, 150 };
			parameters.shape = { 1.65f, 192, 0.7f, 1 };
			parameters.previousShape = { 0.6f, 384, 0.25f, 0 };
			for (bool vr : { false, true }) {
				std::cout << "Native Lighting/Utility contracts: " << (vr ? "VR" : "flat") << '\n';
				const auto lighting = CaptureNativeContract(root, parameters, vr, true);
				const auto utility = CaptureNativeContract(root, parameters, vr, false);
				VerifyNormals(lighting, heights, parameters);
				Check(lighting.size() == utility.size(), "Lighting and Utility tessellation differ");
				std::array<bool, 2> eyes{};
				for (size_t i = 0; i < lighting.size(); ++i) {
					const auto& vertex = lighting[i];
					const auto eye = static_cast<uint32_t>(vertex.native[3]);
					Check(eye < (vr ? 2u : 1u), "Terrain domain stage changed the eye index");
					eyes[eye] = true;
					Check(vertex.native == utility[i].native && vertex.position == utility[i].position,
						"Material and depth passes produced different clip positions");
					const float currentHeight = SurfaceHeight(heights, vertex.native, parameters, &texture);
					const Vector expectedPosition{ (vertex.native[0] + eye * 3 + 1) * 0.002f * (vr ? 0.5f : 1.0f) + (vr ? (eye == 0 ? -0.5f : 0.5f) : 0.0f),
						(vertex.native[1] + eye * 2 - 2) * 0.003f, (currentHeight + 7) * 0.004f, 1 };
					auto previous = parameters;
					previous.range = parameters.previousRange;
					previous.surface = parameters.previousSurface;
					previous.shape = parameters.previousShape;
					const Vector expectedPrevious{ vertex.native[0] + eye * 5 + 3, vertex.native[1] + eye * 2 - 4,
						SurfaceHeight(heights, vertex.native, previous, &texture) + 11, 1 };
					const Vector material{ vertex.native[0] * 0.5f + 0.25f, vertex.native[1] * 0.75f - 0.5f,
						vertex.native[0] * 0.001f + 0.5f, (vertex.native[0] + 256) * 0.001f };
					for (size_t component = 0; component < 4; ++component) {
						Check(std::abs(vertex.position[component] - expectedPosition[component]) <= 0.00002f,
							"Native world/projection/stereo transform was not preserved");
						Check(std::abs(vertex.previous[component] - expectedPrevious[component]) <= 0.002f,
							"Previous height or world transform was not preserved");
						Check(std::abs(vertex.material[component] - material[component]) <= 0.0001f,
							"Native texture coordinates, blend weights or vertex colour changed");
					}
					Check(std::abs(utility[i].material[0] - material[0]) <= 0.0001f &&
							  std::abs(utility[i].material[1] - material[1]) <= 0.0001f &&
							  std::abs(utility[i].material[2] - material[3]) <= 0.0001f,
						"Utility alpha-test coordinates or vertex alpha changed");
				}
				Check(eyes[0] && (!vr || eyes[1]), "Native contract test did not draw every eye");
				for (bool reversed : { false, true }) {
					const auto depth = CaptureNativeContract(root, parameters, vr, false, false, reversed);
					const auto offset = CaptureNativeContract(root, parameters, vr, false, true, reversed);
					Check(depth.size() == offset.size(), "Offset depth changed the tessellated surface");
					for (size_t i = 0; i < depth.size(); ++i) {
						Check(depth[i].native == offset[i].native && depth[i].material == offset[i].material,
							"Offset depth changed terrain geometry or alpha-test inputs");
						for (size_t component = 0; component < 4; ++component) {
							const float expected = depth[i].position[component] + (component == 2 ? (reversed ? -5.0f : 5.0f) : 0.0f);
							Check(std::abs(offset[i].position[component] - expected) < 0.00002f,
								"Terrain blending offset did not survive the domain or stereo transform");
						}
					}
				}
			}
		}

		void VerifyFootprintTransitions(const std::filesystem::path& root, const Heights& heights)
		{
			for (bool aligned : { false, true }) {
				Parameters parameters;
				parameters.quality = { 8, 16, 1, 0 };
				parameters.surface[1] = 16;
				parameters.previousSurface = { 0.6f, 4, 0.25f, 1024 };
				parameters.shape = { 1.6f, 192, 0.8f, 1 };
				parameters.previousShape = { 0.3f, 384, 0.2f, 0 };
				TerrainTessellationDecals::SurfaceConstants footprints{};
				footprints.counts = { 2, 1, TerrainTessellationDecals::FootprintFade, 0 };
				footprints.footprints[0] = { -280, -280, -192, -192 };
				footprints.footprints[1] = { -144, -144, -80, -80 };
				footprints.previousFootprints[0] = { -96, -300, -32, -100 };
				if (aligned) {
					footprints.footprints[0] = TerrainTessellationDecals::Footprint::FromSphere(-220, -220, 10).Aligned(0, 0).bounds;
					footprints.footprints[1] = TerrainTessellationDecals::Footprint::FromSphere(-48, -200, 10).Aligned(0, 0).bounds;
					footprints.previousFootprints[0] = TerrainTessellationDecals::Footprint::FromSphere(-20, -30, 10).Aligned(0, 0).bounds;
				}
				const auto texture = TerrainTessellationSurface::BuildHeightTexture(heights);
				const auto maskAt = [&](const Vector& position, bool previous) {
					float result = 1;
					const auto& masks = previous ? footprints.previousFootprints : footprints.footprints;
					for (uint32_t index = 0; index < uint32_t(footprints.counts[previous ? 1 : 0]); ++index) {
						const auto& box = masks[index];
						const float x = position[0] - std::clamp(position[0], box[0], box[2]);
						const float y = position[1] - std::clamp(position[1], box[1], box[3]);
						const float t = std::clamp(std::hypot(x, y) / footprints.counts[2], 0.0f, 1.0f);
						result *= t * t * (3 - 2 * t);
					}
					return result;
				};
				const auto heightAt = [&](Vector position, bool previous) {
					auto settings = parameters;
					if (previous) {
						settings.surface = parameters.previousSurface;
						settings.shape = parameters.previousShape;
						settings.range = parameters.previousRange;
					}
					settings.surface[0] *= maskAt(position, previous);
					return SurfaceHeight(heights, position, settings, &texture);
				};
				const auto vertices = CaptureNativeContract(root, parameters, false, true, false, false, false, 0, false, &footprints);
				size_t native = 0, fade = 0, normalChecks = 0;
				for (const auto& vertex : vertices) {
					const float mask = maskAt(vertex.native, false);
					native += mask == 0;
					fade += mask > 0 && mask < 1;
					Check(std::abs(vertex.position[2] - (heightAt(vertex.native, false) + 7) * 0.004f) < 0.00002f,
						"Footprint masks failed to preserve native height or smooth transition");
					Check(std::abs(vertex.previous[2] - heightAt(vertex.native, true) - 11) < 0.003f,
						"Footprint transitions lost previous-frame geometry");
					const float x = (vertex.native[0] + 2048) / 128, y = (vertex.native[1] + 2048) / 128;
					const float fx = x - std::floor(x), fy = y - std::floor(y);
					if (fx < 0.01f || fy < 0.01f || fx > 0.99f || fy > 0.99f || std::abs(fx - fy) < 0.01f || std::abs(fx + fy - 1) < 0.01f)
						continue;
					Vector normal{ 0, 0, 1, 0 };
					for (size_t axis = 0; axis < 2; ++axis) {
						auto before = vertex.native, after = vertex.native;
						before[axis] -= 0.02f;
						after[axis] += 0.02f;
						normal[axis] = -(heightAt(after, false) - heightAt(before, false)) / 0.04f;
					}
					normal = Normalize3(normal);
					const float influence = mask * SurfaceInfluence(vertex.native, parameters);
					for (size_t axis = 0; axis < 3; ++axis) normal[axis] = std::lerp(axis == 2 ? 1.0f : 0.0f, normal[axis], influence);
					Check(Dot3(Normalize3(normal), vertex.normal) > 0.9999f, "Footprint normal gradients disagree with displaced geometry");
					++normalChecks;
				}
				Check(native && fade && normalChecks, "Footprint tests did not exercise native interiors, fade and normals");
				std::cout << "Footprint overlap, native interior, smooth fade, previous surface and normal derivatives passed.\n";
			}
		}

		void VerifySharedBorders(const std::filesystem::path& root, const Heights& heights)
		{
			const auto originalControls = controls;
			const auto inputs = ControlVertices(heights, Columns, Rows, 14, 14);
			const auto texture = TerrainTessellationSurface::BuildHeightTexture(heights);
			for (bool vr : { false, true })
				for (float mode : { 0.0f, 1.0f })
					for (int history : { 0, 1, 2 }) {
						const bool opening = history != 0;
						std::cout << "Shared borders: VR=" << vr << ", mode=" << mode << ", history=" << history << '\n';
						std::array<std::map<std::pair<float, float>, Vector>, 2> edges;
						size_t moved = 0;
						for (uint32_t side = 0; side < 2; ++side) {
							Parameters parameters;
							parameters.quality = { 3, 8, 0.5f, mode };
							parameters.shape = parameters.previousShape = { 1.5f, 256, 0.5f, 1 };
							parameters.previousSurface = parameters.surface;
							const Vector nativeBounds{ side ? 0.0f : -2048.0f, -2048, side ? 2048.0f : 0.0f, 0 };
							parameters.previousBounds = opening ? nativeBounds : parameters.bounds;
							if (!opening)
								parameters.bounds = nativeBounds;
							parameters.materialBlend[3] = opening ? 1.0f : 0.0f;
							if (history == 2) {
								parameters.surface[0] = 0.001f;
								parameters.shape = { 0, 0, 0, 1 };
								parameters.previousShape = { 2, 512, 1, 1 };
								parameters.previousSurface[0] = side ? 0.0f : 1.0f;
								parameters.previousBounds = side ? nativeBounds : parameters.bounds;
							}
							controls = CreateControls({ inputs.begin() + (side + 1) * 4, inputs.begin() + (side + 2) * 4 });
							const auto vertices = CaptureNativeContract(root, parameters, vr, true, false, false, false, 0, false, nullptr, nullptr, 1);
							auto previous = parameters;
							previous.bounds = parameters.previousBounds;
							previous.surface = parameters.previousSurface;
							previous.shape = parameters.previousShape;
							previous.range = parameters.previousRange;
							for (const auto& vertex : vertices) {
								Check(std::abs(vertex.previous[2] - SurfaceHeight(heights, vertex.native, previous, &texture) - 11) < 0.003f,
									"Joining or separating chunks lost the previous border surface");
								if (vertex.native[0] != 0)
									continue;
								const auto key = std::pair{ vertex.native[1], vertex.native[3] };
								const auto [found, inserted] = edges[side].try_emplace(key, vertex.position);
								Check(inserted || found->second == vertex.position, "An edge contains inconsistent duplicate vertices");
								const float difference = std::abs(vertex.position[2] - (vertex.native[2] + 7) * 0.004f);
								moved += difference > 0.00002f;
								if (!opening)
									Check(difference < 0.00002f, "Fallback borders must return to the native edge");
							}
						}
						if (edges[0] != edges[1]) {
							std::cerr << "Edge counts " << edges[0].size() << ' ' << edges[1].size() << '\n';
							for (const auto& [key, position] : edges[0]) {
								const auto other = edges[1].find(key);
								if (other == edges[1].end() || position != other->second)
									std::cerr << "Edge mismatch y=" << key.first << " eye=" << key.second << " z=" << position[2] << " other=" << (other == edges[1].end() ? -999.0f : other->second[2]) << '\n';
							}
						}
						Check(!edges[0].empty() && edges[0] == edges[1], "Adjacent chunks disagree on shared edge subdivision or positions");
						Check(history != 1 || moved != 0, "Shared borders must actually displace the previously protected edge");
					}
			std::cout << "Shared borders: exact adjacent edges, fixed/adaptive, flat/VR, native fallback and motion history passed.\n";
			controls = originalControls;
		}

		void VerifyDecalProjection(const std::filesystem::path& root)
		{
			Parameters parameters;
			parameters.previousSurface = { 0.4f, 4, 0.25f, 1024 };
			parameters.shape = { 1.7f, 384, 0.8f, 0 };
			parameters.previousShape = { 0.3f, 64, 0.25f, 0 };
			TerrainTessellationDecals::SurfaceConstants footprints{};
			footprints.counts = { 1, 1, TerrainTessellationDecals::FootprintFade, 0 };
			footprints.footprints[0] = { -300, -300, -200, -170 };
			footprints.previousFootprints[0] = { -150, -300, -50, -170 };
			for (bool vr : { false, true })
				for (bool reversed : { false, true })
					for (bool masked : { false, true })
						for (float mode : { 0.0f, 1.0f }) {
							parameters.quality[3] = mode;
							const auto* masks = masked ? &footprints : nullptr;
							const auto ground = CaptureNativeContract(root, parameters, vr, true, false, reversed, false, 0, false, masks);
							const auto decal = CaptureNativeContract(root, parameters, vr, true, false, reversed, false, 0, true, masks);
							const auto depth = CaptureNativeContract(root, parameters, vr, false, false, reversed, false, 0, true, masks);
							Check(ground.size() == decal.size() && decal.size() == depth.size(), "Decals and ground must have identical tessellation sampling");
							size_t inside = 0;
							for (size_t i = 0; i < decal.size(); ++i) {
								const auto& vertex = decal[i];
								Check(vertex.native == ground[i].native && vertex.native == depth[i].native, "Projected patches differ from ground patches");
								if (vertex.tangent[0] < -0.00001f || vertex.tangent[1] < -0.00001f || vertex.tangent[2] < -0.00001f)
									continue;
								++inside;
								for (size_t component = 0; component < 4; ++component) {
									const float clipOffset = component == 2 ? 0.004f : 0;
									const float motionOffset = component == 2 ? 1.0f : 0;
									Check(std::abs(vertex.position[component] - ground[i].position[component] - clipOffset) < 0.00003f,
										"Decal projection detached from the tessellated ground");
									Check(std::abs(vertex.position[component] - depth[i].position[component]) < 0.00003f,
										"Decal material and depth passes disagree");
									Check(std::abs(vertex.previous[component] - ground[i].previous[component] - motionOffset) < 0.003f,
										"Decal motion lost the previous terrain surface");
								}
								Check(std::abs(vertex.material[0] - ground[i].material[0]) < 0.0001f &&
										  std::abs(vertex.material[1] - ground[i].material[1]) < 0.0001f &&
										  std::abs(vertex.material[3] - ground[i].material[3]) < 0.0001f,
									"Clipped decal projection changed texture coordinates or alpha");
								const float sum = vertex.tangent[0] + vertex.tangent[1] + vertex.tangent[2];
								Check(std::abs(sum - 1) < 0.00001f, "Decal clipping barycentrics are not normalized");
							}
							Check(inside > 0, "Decal test did not cover any projected triangle interior");
						}
			std::cout << "Decal projection: flat/VR, depth directions, fixed/adaptive, footprints, material/depth, UVs and motion passed.\n";
		}

		void VerifySurfaceNormalTransitions(const std::filesystem::path& root, const Heights& heights)
		{
			Parameters parameters;
			parameters.quality = { 4, 8, 0.5f, 0 };
			parameters.shape = { 1.7f, 384, 0.8f, 0 };
			parameters.previousShape = { 0.25f, 64, 0.4f, 0 };
			parameters.previousSurface = { 0.5f, 7, 0.25f, 1024 };
			parameters.range = { -64, -128, 0, 300 };
			parameters.bounds = { -256, -256, 128, 0 };
			for (bool vr : { false, true }) {
				const auto original = CaptureNativeContract(root, parameters, vr, true);
				parameters.shape[3] = 1;
				const auto normal = CaptureNativeContract(root, parameters, vr, true);
				VerifyNormals(normal, heights, parameters);
				Check(original.size() == normal.size(), "Surface normals changed tessellation density");
				for (size_t i = 0; i < normal.size(); ++i)
					Check(original[i].position == normal[i].position && original[i].previous == normal[i].previous && original[i].material == normal[i].material,
						"Surface normals changed geometry, motion or material coordinates");
				parameters.shape[3] = 0;
			}
			parameters.shape[3] = 1;
			parameters.range[3] = 0;
			parameters.bounds = { -2048, -2048, 2048, 2048 };
			VerifyNormals(CaptureNativeContract(root, parameters, false, true, false, false, true), heights, parameters, true);
			for (uint32_t basis : { 2u, 3u })
				VerifyNormals(CaptureNativeContract(root, parameters, false, true, false, false, false, basis), heights, parameters, false, false);
			parameters.surface[0] = 0.000001f;
			parameters.shape[3] = 0;
			const auto boundary = CaptureNativeContract(root, parameters, false, true, false, false, false, 1);
			parameters.shape[3] = 1;
			const auto nearBoundary = CaptureNativeContract(root, parameters, false, true, false, false, false, 1);
			Check(boundary.size() == nearBoundary.size(), "Boundary basis test requires equal sampling");
			for (size_t i = 0; i < boundary.size(); ++i) {
				const std::array<Vector, 3> oldBasis{ boundary[i].tangent, boundary[i].bitangent, boundary[i].normal };
				const std::array<Vector, 3> newBasis{ nearBoundary[i].tangent, nearBoundary[i].bitangent, nearBoundary[i].normal };
				for (size_t axis = 0; axis < 3; ++axis)
					for (size_t component = 0; component < 3; ++component)
						Check(std::abs(oldBasis[axis][component] - newBasis[axis][component]) < 0.00001f,
							"Surface normals change native tangent directions at the coverage boundary");
			}
		}

		void VerifyExtremeNormals(const std::filesystem::path& root, const Heights& heights)
		{
			Parameters parameters;
			parameters.shape = { 2, 512, 1, 1 };
			parameters.quality[0] = 4;
			parameters.range = { -128, -128, 0, 400 };
			VerifyNormals(CaptureNativeContract(root, parameters, false, true, false, false, false, 2), heights, parameters, false, false);
		}

#include "terrain_tessellation_material_test.inl"

	private:
		struct ContractPipeline
		{
			ComPtr<ID3D11VertexShader> vertex;
			ComPtr<ID3D11HullShader> hull;
			ComPtr<ID3D11DomainShader> domain;
			ComPtr<ID3D11GeometryShader> geometry;
		};

		bool reusePatchSurface = false;

	public:
		void VerifyPatchSurfaceReuse(const std::filesystem::path& root, const Heights& heights)
		{
			size_t vertices = 0;
			float maximumError = 0;
			const auto originalControls = controls;
			controls = CreateControls(ControlVertices(heights, 1, 1, 0, 0));
			for (bool vr : { false, true })
				for (bool rangeExit : { false, true }) {
					Parameters parameters;
					parameters.bounds = parameters.previousBounds = { -4096, -4096, 4096, 4096 };
					parameters.surface[0] = rangeExit ? 1.0f : 0.0f;
					parameters.range = { 0, 0, 0, rangeExit ? 128.0f : 0.0f };
					parameters.previousSurface = { 1, 5, .25f, 1024 };
					parameters.previousShape = { 1.5f, 384, .6f, 0 };
					reusePatchSurface = false;
					const auto baseline = CaptureNativeContract(root, parameters, vr, true, false, false, false, 0, false, nullptr, nullptr, 1);
					reusePatchSurface = true;
					const auto reused = CaptureNativeContract(root, parameters, vr, true, false, false, false, 0, false, nullptr, nullptr, 1);
					Check(!baseline.empty() && baseline.size() == reused.size(), "Previous-only first cell changed topology");
					for (size_t i = 0; i < baseline.size(); ++i)
						Check(baseline[i].position == reused[i].position && baseline[i].previous == reused[i].previous,
							"Unprepared first-cell cache changed previous-frame geometry");
					vertices += reused.size();
				}
			controls = originalControls;
			for (bool vr : { false, true })
				for (uint32_t pass = 0; pass < 6; ++pass)
					for (float mode : { 0.0f, 1.0f })
						for (uint32_t condition = 0; condition < 6; ++condition) {
							Parameters parameters;
							parameters.quality = { 8, 8, .5f, mode };
							parameters.shape = { 1.5f, 75, .15f, 1 };
							parameters.previousShape = { .75f, 384, .6f, 1 };
							parameters.previousSurface = { .7f, 5, .25f, 1024 };
							parameters.previousBounds = parameters.bounds;
							if (condition == 0) {
								parameters.shape[2] = parameters.previousShape[2] = 0;
							} else if (condition == 1) {
								parameters.previousShape = parameters.shape;
								parameters.previousSurface = parameters.surface;
							} else if (condition == 2) {
								parameters.range = { -64, -128, 0, 170 };
								parameters.previousRange = { -128, 64, 0, 220 };
							} else if (condition == 3) {
								parameters.surface[0] = 0;
								parameters.shape = { 0, 0, 0, 0 };
							} else if (condition == 4) {
								parameters.material = parameters.previousMaterial = { 1, 8, .8f, 0 };
							} else {
								parameters.quality[0] = parameters.quality[1] = 1;
							}
							const bool lighting = pass == 0 || pass == 5;
							const bool decal = pass == 5;
							auto projection = CullView();
							projection.shadow = pass >= 2 && pass <= 4 ? pass - 1 : 0;
							reusePatchSurface = false;
							const auto baseline = CaptureNativeContract(root, parameters, vr, lighting, false, false, false, 0, decal, nullptr, &projection);
							reusePatchSurface = true;
							const auto reused = CaptureNativeContract(root, parameters, vr, lighting, false, false, false, 0, decal, nullptr, &projection);
							Check(!baseline.empty() && baseline.size() == reused.size(), "Patch reuse changed subdivision or visibility");
							for (size_t i = 0; i < baseline.size(); ++i) {
								const auto& a = baseline[i];
								const auto& b = reused[i];
								Check(a.native == b.native && a.material == b.material, "Patch reuse changed native attributes or material samples");
								for (const auto& pair : { std::pair{ a.position, b.position }, std::pair{ a.previous, b.previous },
										 std::pair{ a.tangent, b.tangent }, std::pair{ a.bitangent, b.bitangent }, std::pair{ a.normal, b.normal } })
									for (size_t component = 0; component < 4; ++component) {
										const float error = std::abs(pair.first[component] - pair.second[component]);
										maximumError = std::max(maximumError, error);
										if (!std::isfinite(error) || error > .001f)
											std::cerr << "vr=" << vr << " pass=" << pass << " mode=" << mode << " condition=" << condition << " vertex=" << i
													  << " xy=" << a.native[0] << ',' << a.native[1] << " component=" << component << " baseline=" << pair.first[component] << " reused=" << pair.second[component] << " error=" << error << " positionZ=" << a.position[2] << "," << b.position[2] << " previousZ=" << a.previous[2] << "," << b.previous[2] << " normalZ=" << a.normal[2] << "," << b.normal[2] << '\n';
										Check(std::isfinite(error) && error <= .001f, "Patch reuse changed surface position, motion history or normals");
									}
							}
							vertices += reused.size();
						}
			reusePatchSurface = false;
			std::cout << "Patch surface reuse: " << vertices << " vertices, maximum component error " << maximumError
					  << "; flat/VR, fixed/adaptive, normals, history, material, shadows and decals passed\n";
		}

	private:
		const ContractPipeline& ContractShaders(const std::filesystem::path& root, bool vr, bool lighting, bool offsetDepth, bool reversed, bool mirrored, uint32_t nativeBasis, bool decal, bool footprints, uint32_t shadow = 0, uint32_t cullingMode = 0, bool material = false)
		{
			const uint32_t key = uint32_t(vr) | (uint32_t(lighting) << 1) | (uint32_t(offsetDepth) << 2) |
			                     (uint32_t(reversed) << 3) | (uint32_t(mirrored) << 4) | (nativeBasis << 5) | (uint32_t(decal) << 8) | (uint32_t(footprints) << 9) | (shadow << 10) | (cullingMode << 12) | (uint32_t(material) << 14) | (uint32_t(reusePatchSurface) << 15);
			if (const auto found = contractPipelines.find(key); found != contractPipelines.end())
				return found->second;
			auto includes = PackageIncludes::AllFeatures(root);
			std::vector<D3D_SHADER_MACRO> defines;
			if (reusePatchSurface)
				defines.push_back({ "TERRAIN_REUSE_PATCH_SURFACE", "1" });
			if (material) {
				defines.push_back({ "TERRAIN_TESSELLATION", "1" });
				defines.push_back({ "TERRAIN_MATERIAL_DISPLACEMENT", "1" });
			}
			if (decal)
				defines.push_back({ "TEST_DECAL", "1" });
			if (footprints)
				defines.push_back({ "TERRAIN_DECAL_FOOTPRINTS", "1" });
			if (vr)
				defines.push_back({ "VR", "1" });
			if (lighting)
				defines.push_back({ "TEST_LIGHTING", "1" });
			if (offsetDepth)
				defines.push_back({ "OFFSET_DEPTH", "1" });
			if (reversed)
				defines.push_back({ "REVERSE_Z", "1" });
			if (mirrored)
				defines.push_back({ "TEST_MIRRORED_TANGENTS", "1" });
			constexpr std::array<const char*, 4> bases{ "0", "1", "2", "3" };
			defines.push_back({ "TEST_NATIVE_BASIS", bases.at(nativeBasis) });
			defines.push_back({ "TEST_SHADOW", bases.at(shadow) });
			defines.push_back({ "TERRAIN_CULLING_MODE", bases.at(cullingMode) });
			defines.push_back({ nullptr, nullptr });
			const auto compile = [&](const char* entry, const char* profile) {
				ComPtr<ID3DBlob> code, errors;
				const auto result = D3DCompileFromFile((root / "tests/terrain_tessellation_contract.hlsl").c_str(), defines.data(), &includes,
					entry, profile, D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
				if (errors)
					std::cerr << static_cast<const char*>(errors->GetBufferPointer());
				Check(result);
				return code;
			};
			if (cullingMode) {
				const auto& base = ContractShaders(root, vr, lighting, offsetDepth, reversed, mirrored, nativeBasis, decal, footprints, shadow, 0, material);
				const auto code = compile("TerrainHS", "hs_5_0");
				ComPtr<ID3D11HullShader> hull;
				Check(device->CreateHullShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &hull));
				Util::SetResourceName(hull.Get(), "TerrainTessellationTest::CullingHS");
				return contractPipelines.emplace(key, ContractPipeline{ base.vertex, hull, base.domain, base.geometry }).first->second;
			}

			ComPtr<ID3D11VertexShader> vertex;
			ComPtr<ID3D11HullShader> hull;
			ComPtr<ID3D11DomainShader> domain;
			ComPtr<ID3D11GeometryShader> geometry;
			auto code = compile("CaptureVS", "vs_5_0");
			Check(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &vertex));
			Util::SetResourceName(vertex.Get(), "TerrainTessellationTest::ContractVS");
			code = compile("TerrainHS", "hs_5_0");
			Check(device->CreateHullShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &hull));
			Util::SetResourceName(hull.Get(), "TerrainTessellationTest::ContractHS");
			code = compile("CaptureDS", "ds_5_0");
			Check(device->CreateDomainShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &domain));
			Util::SetResourceName(domain.Get(), "TerrainTessellationTest::ContractDS");
			code = compile("CaptureGS", "gs_5_0");
			const D3D11_SO_DECLARATION_ENTRY layout[]{ { 0, "SV_POSITION", 0, 0, 4, 0 }, { 0, "TEXCOORD", 10, 0, 4, 0 },
				{ 0, "TEXCOORD", 11, 0, 4, 0 }, { 0, "TEXCOORD", 12, 0, 4, 0 },
				{ 0, "TEXCOORD", 13, 0, 4, 0 }, { 0, "TEXCOORD", 14, 0, 4, 0 }, { 0, "TEXCOORD", 15, 0, 4, 0 } };
			const UINT stride = sizeof(ContractVertex);
			Check(device->CreateGeometryShaderWithStreamOutput(code->GetBufferPointer(), code->GetBufferSize(), layout, static_cast<UINT>(std::size(layout)),
				&stride, 1, D3D11_SO_NO_RASTERIZED_STREAM, nullptr, &geometry));
			Util::SetResourceName(geometry.Get(), "TerrainTessellationTest::ContractGS");
			return contractPipelines.emplace(key, ContractPipeline{ vertex, hull, domain, geometry }).first->second;
		}

		std::vector<ContractVertex> CaptureNativeContract(const std::filesystem::path& root, const Parameters& parameters, bool vr, bool lighting, bool offsetDepth = false, bool reversed = false, bool mirrored = false, uint32_t nativeBasis = 0, bool decal = false, const TerrainTessellationDecals::SurfaceConstants* footprints = nullptr, const CullingCase* culling = nullptr, uint32_t patchCount = PatchCount)
		{
			context->ClearState();
			const auto& shaders = ContractShaders(root, vr, lighting, offsetDepth, reversed, mirrored, nativeBasis, decal, footprints != nullptr, culling ? culling->shadow : 0, parameters.origin[3] == 0 ? 0 : parameters.origin[3] > 1 ? 2 :
																																																											1,
				parameters.material[0] != 0);
			if (parameters.material[0] != 0)
				BindMaterialFixture(parameters);
			std::array<std::array<Vector, 96>, 5> values{};
			values[1][lighting ? 2 : 0] = { 0.25f, -0.5f, 2, 3 };
			for (uint32_t eye = 0; eye < (vr ? 2u : 1u); ++eye) {
				const auto cameraProjection = (vr ? 8u : 4u) + eye * 4;
				values[3][cameraProjection + 2][2] = reversed ? -1.0f : 1.0f;
				values[3][cameraProjection + 3][2] = 1.0f;
				const auto current = lighting ? eye * 3 : 1 + eye * 4;
				values[2][current] = { 1, 0, 0, float(eye * 3 + 1) };
				values[2][current + 1] = { 0, 1, 0, float(eye) * 2 - 2 };
				values[2][current + 2] = { 0, 0, 1, 7 };
				if (culling) {
					values[2][current][3] += culling->worldOffset;
					values[2][current + 1][3] -= culling->worldOffset;
				}
				if (lighting) {
					const auto previous = (vr ? 6u : 3u) + eye * 3;
					values[2][previous] = { 1, 0, 0, float(eye * 5 + 3) };
					values[2][previous + 1] = { 0, 1, 0, float(eye) * 2 - 4 };
					values[2][previous + 2] = { 0, 0, 1, 11 };
				} else {
					values[2][current + 3] = { 0, 0, 0, 1 };
				}
				const auto projection = (vr ? 16u : 8u) + eye * 4;
				values[3][projection] = { 0.002f, 0, 0, 0 };
				values[3][projection + 1] = { 0, 0.003f, 0, 0 };
				values[3][projection + 2] = { 0, 0, 0.004f, 0 };
				values[3][projection + 3] = { 0, 0, 0, 1 };
			}
			values[4][0] = { 0, 1, -0.5f, 0.5f };
			values[4][1] = values[4][2] = { 0, 0, 0, 1 };
			if (culling) {
				for (uint32_t eye = 0; eye < (vr ? 2u : 1u); ++eye)
					for (uint32_t row = 0; row < 4; ++row)
						values[3][(vr ? 16u : 8u) + eye * 4 + row] = culling->projection[eye][row];
				values[4][0][1] = culling->stereo;
				values[4][0][2] = culling->eyeOffset[0];
				values[4][0][3] = culling->eyeOffset[1];
				values[4][1] = culling->eyeClip[0];
				values[4][2] = culling->eyeClip[1];
				values[0][1] = { 0.001f, 1, 0, 0 };
			}
			std::array<ComPtr<ID3D11Buffer>, 5> bindings;
			constexpr std::array<UINT, 5> slots{ 0, 1, 2, 12, 13 };
			for (size_t i = 0; i < bindings.size(); ++i) {
				D3D11_BUFFER_DESC description{};
				description.ByteWidth = sizeof(values[i]);
				description.Usage = D3D11_USAGE_IMMUTABLE;
				description.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
				const D3D11_SUBRESOURCE_DATA initial{ values[i].data(), 0, 0 };
				Check(device->CreateBuffer(&description, &initial, &bindings[i]));
				Util::SetResourceName(bindings[i].Get(), "TerrainTessellationTest::ContractConstants");
				auto* buffer = bindings[i].Get();
				context->DSSetConstantBuffers(slots[i], 1, &buffer);
				context->HSSetConstantBuffers(slots[i], 1, &buffer);
			}
			D3D11_BUFFER_DESC description{};
			description.ByteWidth = MaximumVertices * 2 * sizeof(ContractVertex);
			description.Usage = D3D11_USAGE_DEFAULT;
			description.BindFlags = D3D11_BIND_STREAM_OUTPUT;
			ComPtr<ID3D11Buffer> capture, staging;
			Check(device->CreateBuffer(&description, nullptr, &capture));
			Util::SetResourceName(capture.Get(), "TerrainTessellationTest::ContractOutput");
			description.Usage = D3D11_USAGE_STAGING;
			description.BindFlags = 0;
			description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			Check(device->CreateBuffer(&description, nullptr, &staging));
			Util::SetResourceName(staging.Get(), "TerrainTessellationTest::ContractReadback");
			auto uploaded = parameters;
			if (uploaded.previousBounds == Vector{})
				uploaded.previousBounds = uploaded.bounds;
			context->UpdateSubresource(constants.Get(), 0, nullptr, &uploaded, 0, 0);
			auto* buffer = constants.Get();
			context->VSSetConstantBuffers(3, 1, &buffer);
			context->HSSetConstantBuffers(3, 1, &buffer);
			context->DSSetConstantBuffers(3, 1, &buffer);
			ComPtr<ID3D11Buffer> decalConstants;
			if (decal || footprints) {
				TerrainTessellationDecals::SurfaceConstants decalParameters = footprints ? *footprints : TerrainTessellationDecals::SurfaceConstants{};
				decalParameters.terrainToDecal = { Vector{ 1, 0, 0, 0 }, Vector{ 0, 1, 0, 0 }, Vector{ 0, 0, 1, 0 } };
				D3D11_BUFFER_DESC decalDescription{};
				decalDescription.ByteWidth = sizeof(decalParameters);
				decalDescription.Usage = D3D11_USAGE_IMMUTABLE;
				decalDescription.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
				D3D11_SUBRESOURCE_DATA initial{ &decalParameters, 0, 0 };
				Check(device->CreateBuffer(&decalDescription, &initial, &decalConstants));
				Util::SetResourceName(decalConstants.Get(), "TerrainTessellationTest::DecalConstants");
				auto* binding = decalConstants.Get();
				context->HSSetConstantBuffers(4, 1, &binding);
				context->DSSetConstantBuffers(4, 1, &binding);
			}
			auto* view = decal ? decalPatches.Get() : controls.Get();
			context->VSSetShaderResources(1, 1, &view);
			if (decal)
				context->DSSetShaderResources(1, 1, &view);
			view = culling && culling->missingBounds ? nullptr : patchBounds.Get();
			context->HSSetShaderResources(2, 1, &view);
			view = field.Get();
			context->HSSetShaderResources(0, 1, &view);
			context->DSSetShaderResources(0, 1, &view);
			context->VSSetShader(shaders.vertex.Get(), nullptr, 0);
			context->HSSetShader(shaders.hull.Get(), nullptr, 0);
			context->DSSetShader(shaders.domain.Get(), nullptr, 0);
			context->GSSetShader(shaders.geometry.Get(), nullptr, 0);
			context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_4_CONTROL_POINT_PATCHLIST);
			buffer = capture.Get();
			const UINT offset = 0;
			context->SOSetTargets(1, &buffer, &offset);
			context->Begin(statistics.Get());
			context->DrawInstanced(patchCount * 4, vr ? 2 : 1, 0, 0);
			context->End(statistics.Get());
			context->SOSetTargets(0, nullptr, nullptr);
			context->CopyResource(staging.Get(), capture.Get());
			D3D11_MAPPED_SUBRESOURCE mapped{};
			Check(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
			D3D11_QUERY_DATA_SO_STATISTICS result{};
			const auto status = context->GetData(statistics.Get(), &result, sizeof(result), 0);
			if (status != S_OK || result.NumPrimitivesWritten != result.PrimitivesStorageNeeded || result.NumPrimitivesWritten * 3 > MaximumVertices * 2) {
				context->Unmap(staging.Get(), 0);
				throw std::runtime_error("Incomplete native contract stream output");
			}
			const auto* begin = static_cast<const ContractVertex*>(mapped.pData);
			std::vector<ContractVertex> vertices(begin, begin + result.NumPrimitivesWritten * 3);
			context->Unmap(staging.Get(), 0);
			return vertices;
		}

		struct ConstantState
		{
			static constexpr UINT Count = D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT;
			Util::detail::StateReferences<ID3D11Buffer, Count> buffers;
			std::array<UINT, Count> first{}, count{};
		};

		static void VerifyDomainConstants(ID3D11DeviceContext1* context, const ConstantState& expected)
		{
			ConstantState actual;
			context->DSGetConstantBuffers1(0, ConstantState::Count, actual.buffers.Put(), actual.first.data(), actual.count.data());
			Check(actual.buffers.values == expected.buffers.values && actual.first == expected.first && actual.count == expected.count,
				"Domain constant buffers or ranges differ");
		}

		void CreateShaders(const std::string& source)
		{
			const auto compile = [&](const char* entry, const char* profile) {
				ComPtr<ID3DBlob> code, errors;
				const auto result = D3DCompile(source.data(), source.size(), "TerrainTessellationTest", nullptr, nullptr,
					entry, profile, D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
				if (errors)
					std::cerr << static_cast<const char*>(errors->GetBufferPointer());
				Check(result);
				return code;
			};
			auto code = compile("TestVS", "vs_5_0");
			Check(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &vs));
			Util::SetResourceName(vs.Get(), "TerrainTessellationTest::VS");
			code = compile("TerrainHS", "hs_5_0");
			Check(device->CreateHullShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &hs));
			Util::SetResourceName(hs.Get(), "TerrainTessellationTest::HS");
			code = compile("TestDS", "ds_5_0");
			Check(device->CreateDomainShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &ds));
			Util::SetResourceName(ds.Get(), "TerrainTessellationTest::DS");
			code = compile("TestGS", "gs_5_0");
			const D3D11_SO_DECLARATION_ENTRY entry{ 0, "SV_POSITION", 0, 0, 4, 0 };
			const UINT stride = sizeof(Vector);
			Check(device->CreateGeometryShaderWithStreamOutput(code->GetBufferPointer(), code->GetBufferSize(), &entry, 1,
				&stride, 1, D3D11_SO_NO_RASTERIZED_STREAM, nullptr, &gs));
			Util::SetResourceName(gs.Get(), "TerrainTessellationTest::GS");
		}

		static std::vector<Vector> ControlVertices(const Heights& heights, uint32_t columns, uint32_t rows, uint32_t firstX, uint32_t firstY)
		{
			std::vector<Vector> vertices;
			const auto indices = TerrainTessellationSurface::PatchIndices();
			for (uint32_t y = 0; y < rows; ++y)
				for (uint32_t x = 0; x < columns; ++x)
					for (uint32_t corner = 0; corner < 4; ++corner) {
						const uint32_t index = indices[(y * 16 + x) * 4 + corner];
						const uint32_t gx = index % 17 + firstX, gy = index / 17 + firstY;
						vertices.push_back({ static_cast<float>(gx * 128) - 2048, static_cast<float>(gy * 128) - 2048,
							heights[gy * 33 + gx], 1 });
					}
			return vertices;
		}

		ComPtr<ID3D11ShaderResourceView> CreateControls(const std::vector<Vector>& vertices)
		{
			D3D11_BUFFER_DESC desc{};
			desc.ByteWidth = static_cast<UINT>(vertices.size() * sizeof(Vector));
			desc.Usage = D3D11_USAGE_IMMUTABLE;
			desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
			desc.StructureByteStride = sizeof(Vector);
			const D3D11_SUBRESOURCE_DATA data{ vertices.data(), 0, 0 };
			ComPtr<ID3D11Buffer> buffer;
			Check(device->CreateBuffer(&desc, &data, &buffer));
			Util::SetResourceName(buffer.Get(), "TerrainTessellationTest::Controls");
			ComPtr<ID3D11ShaderResourceView> view;
			Check(device->CreateShaderResourceView(buffer.Get(), nullptr, &view));
			Util::SetResourceName(view.Get(), "TerrainTessellationTest::Controls SRV");
			return view;
		}

		void CreateInputs(const Heights& heights)
		{
			const auto apron = TerrainTessellationSurface::BuildHeightTexture(heights);
			D3D11_TEXTURE2D_DESC textureDesc{};
			textureDesc.Width = textureDesc.Height = 35;
			textureDesc.MipLevels = textureDesc.ArraySize = textureDesc.SampleDesc.Count = 1;
			textureDesc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
			textureDesc.Usage = D3D11_USAGE_IMMUTABLE;
			textureDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			D3D11_SUBRESOURCE_DATA textureData{ apron.data(), 35 * sizeof(apron[0]), 0 };
			ComPtr<ID3D11Texture2D> texture;
			Check(device->CreateTexture2D(&textureDesc, &textureData, &texture));
			Util::SetResourceName(texture.Get(), "TerrainTessellationTest::Heights");
			Check(device->CreateShaderResourceView(texture.Get(), nullptr, &field));
			Util::SetResourceName(field.Get(), "TerrainTessellationTest::Heights SRV");
			const auto bounds = TerrainTessellationSurface::BuildPatchBounds(apron);
			textureDesc.Width = textureDesc.Height = TerrainTessellationSurface::PatchDimension;
			textureDesc.Format = DXGI_FORMAT_R32G32_FLOAT;
			textureData.pSysMem = bounds.data();
			textureData.SysMemPitch = TerrainTessellationSurface::PatchDimension * sizeof(TerrainTessellationSurface::Interval);
			texture.Reset();
			Check(device->CreateTexture2D(&textureDesc, &textureData, &texture));
			Util::SetResourceName(texture.Get(), "TerrainTessellationTest::PatchBounds");
			Check(device->CreateShaderResourceView(texture.Get(), nullptr, &patchBounds));
			Util::SetResourceName(patchBounds.Get(), "TerrainTessellationTest::PatchBounds SRV");
			const auto vertices = ControlVertices(heights, Columns, Rows, 14, 14);
			controls = CreateControls(vertices);
			std::vector<TerrainTessellationDecals::Patch> patches(PatchCount);
			for (size_t index = 0; index < patches.size(); ++index) {
				auto& patch = patches[index];
				for (size_t corner = 0; corner < 4; ++corner) patch.corners[corner] = vertices[index * 4 + corner];
				const auto& a = patch.corners[0];
				const auto& b = patch.corners[1];
				const auto& c = patch.corners[2];
				for (size_t corner = 0; corner < 3; ++corner) {
					Vector position{};
					for (size_t axis = 0; axis < 3; ++axis)
						position[axis] = patch.corners[corner][axis] * 0.75f + (a[axis] + b[axis] + c[axis]) / 12;
					position[2] += 1;
					position[3] = 1;
					patch.triangle[corner] = position;
					auto& vertex = patch.vertices[corner];
					vertex.position = position;
					vertex.texcoord = { position[0] * 0.25f, position[1] * 0.25f, 0, 0 };
					vertex.normal = { 0.5f, 0.5f, 1, 0.5f };
					vertex.bitangent = { 0.5f, 1, 0.5f, 0.5f };
					vertex.color.fill((position[0] + 256) * 0.001f);
				}
			}
			D3D11_BUFFER_DESC desc{};
			desc.Usage = D3D11_USAGE_IMMUTABLE;
			desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
			desc.ByteWidth = static_cast<UINT>(patches.size() * sizeof(patches[0]));
			desc.StructureByteStride = sizeof(patches[0]);
			const D3D11_SUBRESOURCE_DATA decals{ patches.data(), 0, 0 };
			ComPtr<ID3D11Buffer> buffer;
			Check(device->CreateBuffer(&desc, &decals, &buffer));
			Util::SetResourceName(buffer.Get(), "TerrainTessellationTest::DecalPatches");
			Check(device->CreateShaderResourceView(buffer.Get(), nullptr, &decalPatches));
			Util::SetResourceName(decalPatches.Get(), "TerrainTessellationTest::DecalPatches SRV");
		}

		void CreateOutputs()
		{
			D3D11_BUFFER_DESC desc{};
			desc.ByteWidth = MaximumVertices * sizeof(Vector);
			desc.BindFlags = D3D11_BIND_STREAM_OUTPUT;
			desc.Usage = D3D11_USAGE_DEFAULT;
			Check(device->CreateBuffer(&desc, nullptr, &output));
			Util::SetResourceName(output.Get(), "TerrainTessellationTest::Output");
			desc.BindFlags = 0;
			desc.Usage = D3D11_USAGE_STAGING;
			desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			Check(device->CreateBuffer(&desc, nullptr, &readback));
			Util::SetResourceName(readback.Get(), "TerrainTessellationTest::Readback");
			desc.ByteWidth = sizeof(Parameters);
			desc.Usage = D3D11_USAGE_DEFAULT;
			desc.CPUAccessFlags = 0;
			desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
			Check(device->CreateBuffer(&desc, nullptr, &constants));
			Util::SetResourceName(constants.Get(), "TerrainTessellationTest::Parameters");
			const D3D11_QUERY_DESC query{ D3D11_QUERY_SO_STATISTICS, 0 };
			Check(device->CreateQuery(&query, &statistics));
			Util::SetResourceName(statistics.Get(), "TerrainTessellationTest::Statistics");
		}

		ComPtr<ID3D11Device> device;
		ComPtr<ID3D11DeviceContext> context;
		ComPtr<ID3D11InfoQueue> messages;
		ComPtr<ID3D11VertexShader> vs;
		ComPtr<ID3D11HullShader> hs;
		ComPtr<ID3D11DomainShader> ds;
		ComPtr<ID3D11GeometryShader> gs;
		ComPtr<ID3D11ShaderResourceView> controls, field, decalPatches;
		ComPtr<ID3D11Buffer> constants, output, readback;
		ComPtr<ID3D11Query> statistics;
		ComPtr<ID3D11ShaderResourceView> patchBounds;
		std::map<uint32_t, ContractPipeline> contractPipelines;
	};

	void VerifyEdges(const std::vector<Vector>& vertices)
	{
		using Position = std::array<uint32_t, 3>;
		const auto edge = [&](uint32_t patch, uint32_t axis, float coordinate) {
			std::set<Position> result;
			for (const auto& vertex : vertices) {
				if (vertex[3] == static_cast<float>(patch) && vertex[axis] == coordinate)
					result.insert({ std::bit_cast<uint32_t>(vertex[0]), std::bit_cast<uint32_t>(vertex[1]), std::bit_cast<uint32_t>(vertex[2]) });
			}
			return result;
		};
		for (uint32_t y = 0; y < Rows; ++y) {
			for (uint32_t x = 0; x < Columns; ++x) {
				const uint32_t patch = y * Columns + x;
				if (x + 1 < Columns) {
					const float coordinate = static_cast<float>(x * 128) - 128;
					const auto first = edge(patch, 0, coordinate);
					const auto second = edge(patch + 1, 0, coordinate);
					Check(first.size() >= 2 && first == second, "Neighbouring X edges differ");
				}
				if (y + 1 < Rows) {
					const float coordinate = static_cast<float>(y * 128) - 128;
					const auto first = edge(patch, 1, coordinate);
					Check(first.size() >= 2 && first == edge(patch + Columns, 1, coordinate), "Neighbouring Y edges differ");
				}
			}
		}
	}

	void VerifyVertices(const std::vector<Vector>& vertices, const Heights& heights, const Parameters& parameters, bool nativeOnly = false)
	{
		Check(!vertices.empty(), "Tessellation emitted no terrain");
		const auto texture = TerrainTessellationSurface::BuildHeightTexture(heights);
		for (const auto& vertex : vertices) {
			const float expected = SurfaceHeight(heights, vertex, parameters, &texture);
			Check(std::isfinite(vertex[2]) && std::abs(vertex[2] - expected) <= 0.002f, "Domain height differs from the rise-limited reference");
		}
		for (size_t i = 0; i < vertices.size(); i += 3) {
			const auto& a = vertices[i];
			const auto& b = vertices[i + 1];
			const auto& c = vertices[i + 2];
			const float area = (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
			Check(area > 0, "Tessellation changed the native triangle winding");
			if (nativeOnly || (parameters.quality[0] == 1 && parameters.quality[3] == 0) || parameters.surface[0] == 0) {
				const float x = ((a[0] + b[0] + c[0]) / 3 + 2048) / 128;
				const float y = ((a[1] + b[1] + c[1]) / 3 + 2048) / 128;
				const float difference = std::abs((a[2] + b[2] + c[2]) / 3 - NativeHeight(heights, x, y));
				Check(difference < 0.002f,
					"Native-height triangle crosses the native checkerboard crease");
			}
		}
		VerifyEdges(vertices);
	}
}

int main(int argc, char** argv)
{
	try {
		std::cout << std::unitbuf;
		bool materialTest = false, materialBenchmark = false, bordersOnly = false, patchSurfaceOnly = false;
		bool hardware = false, cullingOnly = false, benchmark = false, threshold = false, automaticBenchmark = false, rangeEdgeBenchmark = false, flatBenchmark = false;
		auto root = std::filesystem::current_path();
		std::filesystem::path reference;
		for (int argument = 1; argument < argc; ++argument) {
			if (std::string_view(argv[argument]) == "--hardware")
				hardware = true;
			else if (std::string_view(argv[argument]) == "--patch-surface")
				patchSurfaceOnly = true;
			else if (std::string_view(argv[argument]) == "--material")
				materialTest = true;
			else if (std::string_view(argv[argument]) == "--borders-only")
				bordersOnly = true;
			else if (std::string_view(argv[argument]) == "--benchmark-material")
				materialBenchmark = true;
			else if (std::string_view(argv[argument]) == "--culling-only")
				cullingOnly = true;
			else if (std::string_view(argv[argument]) == "--benchmark-culling")
				benchmark = true;
			else if (std::string_view(argv[argument]) == "--benchmark-auto-flat")
				flatBenchmark = automaticBenchmark = threshold = true;
			else if (std::string_view(argv[argument]) == "--benchmark-auto-range")
				rangeEdgeBenchmark = automaticBenchmark = threshold = true;
			else if (std::string_view(argv[argument]) == "--benchmark-auto")
				automaticBenchmark = threshold = true;
			else if (std::string_view(argv[argument]) == "--benchmark-threshold")
				threshold = true;
			else if (std::string_view(argv[argument]) == "--reference") {
				Check(++argument < argc, "--reference requires an original Terrain.hlsli path");
				reference = argv[argument];
			} else {
				Check(argument == 1, "Expected an optional repository root, --hardware and --reference path");
				root = argv[argument];
			}
		}
		Heights heights{};
		for (uint32_t y = 0; y < 33; ++y)
			for (uint32_t x = 0; x < 33; ++x) {
				const float slope = std::max(0.0f, static_cast<float>(x) - 16);
				heights[y * 33 + x] = flatBenchmark ? 0 : 20 * slope * slope + 30 * std::sin(static_cast<float>(y) * 1.3f) + 40 * (static_cast<float>(x) - 15) * (static_cast<float>(y) - 15);
			}
		Renderer renderer(root, heights, hardware);
		Parameters parameters;
		if (patchSurfaceOnly) {
			renderer.VerifyPatchSurfaceReuse(root, heights);
			renderer.VerifyDebugMessages();
			return 0;
		}
		if (bordersOnly) {
			renderer.VerifySharedBorders(root, heights);
			renderer.VerifyDebugMessages();
			return 0;
		}
		if (materialTest || materialBenchmark) {
			renderer.VerifyMaterialDisplacement(root);
			if (materialBenchmark)
				renderer.BenchmarkMaterial(root);
			renderer.VerifyDebugMessages();
			return 0;
		}
		if (cullingOnly || benchmark || threshold) {
			if (cullingOnly) {
				renderer.VerifyPatchCulling(root);
				renderer.Draw(parameters);
				renderer.VerifyDrawState();
			}
			if (benchmark)
				renderer.BenchmarkCulling(root);
			if (automaticBenchmark)
				renderer.BenchmarkCullingBindings();
			if (threshold)
				renderer.BenchmarkCullingThreshold(root, heights, automaticBenchmark, rangeEdgeBenchmark, flatBenchmark);
			renderer.VerifyDebugMessages();
			return 0;
		}
		if (!reference.empty()) {
			Renderer original(root, heights, hardware, reference);
			for (float mode : { 0.0f, 1.0f }) {
				parameters.quality = { 4, 16, 0.5f, mode };
				for (float range : { 0.0f, 160.0f }) {
					parameters.range = { -64, -128, 0, range };
					Check(renderer.Draw(parameters) == original.Draw(parameters), "Disabled shape controls differ from the pinned original GPU surface");
				}
			}
			original.VerifyDebugMessages();
			std::cout << "Pinned original surface: bit-identical fixed/adaptive controls-off output\n";
			parameters = {};
		}
		for (float factor : { 1.0f, 2.0f, 3.0f, 4.0f, 8.0f, 16.0f }) {
			std::cout << "Fixed factor " << factor << '\n';
			parameters.quality[0] = factor;
			VerifyVertices(renderer.Draw(parameters), heights, parameters);
		}
		parameters.quality[0] = 4;
		const auto originalShape = renderer.Draw(parameters);
		for (float radius : { 0.0f, 64.0f, 128.0f, 192.0f, 256.0f, 384.0f, 512.0f }) {
			parameters.shape[1] = radius;
			Check(renderer.Draw(parameters) == originalShape, "Zero smoothing amount changed the original surface");
			parameters.shape[2] = 0.7f;
			const auto smoothed = renderer.Draw(parameters);
			VerifyVertices(smoothed, heights, parameters);
			Check(radius == 0 ? smoothed == originalShape : smoothed != originalShape, "Smoothing radius/amount did not control the broad surface");
			parameters.shape[2] = 0;
		}
		for (float curvature : { 0.0f, 2.0f }) {
			parameters.shape[0] = curvature;
			const auto curved = renderer.Draw(parameters);
			VerifyVertices(curved, heights, parameters);
			Check(curved != originalShape, "Curvature did not alter the interpolated surface");
		}
		parameters = {};
		parameters.quality[3] = 1;
		std::cout << "Adaptive detail\n";
		const auto adaptive = renderer.Draw(parameters);
		VerifyVertices(adaptive, heights, parameters);
		std::array<uint32_t, PatchCount> counts{};
		for (const auto& vertex : adaptive)
			++counts[static_cast<size_t>(vertex[3])];
		Check(std::set<uint32_t>(counts.begin(), counts.end()).size() > 1, "Adaptive test did not exercise mixed patch detail");
		parameters.shape = { 1.7f, 384, 0.8f, 0 };
		parameters.previousShape = { 0.3f, 64, 0.4f, 0 };
		parameters.previousSurface = parameters.surface;
		VerifyVertices(renderer.Draw(parameters), heights, parameters);
		parameters.range = { -128, -128, 0, 96 };
		std::cout << "Adaptive range\n";
		VerifyVertices(renderer.Draw(parameters), heights, parameters);
		parameters.quality[3] = 0;
		std::cout << "Fixed range\n";
		VerifyVertices(renderer.Draw(parameters), heights, parameters);
		parameters.range[3] = 0;
		parameters.bounds = { -256, -256, 128, 0 };
		std::cout << "Quad borders\n";
		VerifyVertices(renderer.Draw(parameters), heights, parameters);
		parameters.surface[0] = 0;
		std::cout << "Disabled\n";
		const auto disabled = renderer.Draw(parameters);
		VerifyVertices(disabled, heights, parameters);
		Check(disabled.size() == PatchCount * 6, "Zero-strength terrain still subdivides");
		parameters.bounds = { -2048, -2048, 2048, 2048 };
		parameters.previousSurface = parameters.surface;
		parameters.previousSurface[0] = 1;
		for (float mode : { 0.0f, 1.0f }) {
			std::cout << "Disable transition mode " << mode << '\n';
			parameters.quality[3] = mode;
			const auto transitioning = renderer.Draw(parameters);
			VerifyVertices(transitioning, heights, parameters);
			Check(transitioning.size() == disabled.size(), "Previous smoothing subdivided a wholly native patch");
		}
		parameters.surface[0] = 1;
		parameters.range = { 10000, 10000, 0, 96 };
		parameters.previousRange = { -128, -128, 0, 96 };
		for (float mode : { 0.0f, 1.0f }) {
			std::cout << "Moving range mode " << mode << '\n';
			parameters.quality[3] = mode;
			const auto transitioning = renderer.Draw(parameters);
			VerifyVertices(transitioning, heights, parameters, true);
			Check(transitioning.size() == disabled.size(), "Previous range subdivided a wholly native patch");
		}
		renderer.VerifyDrawState();
		renderer.VerifyNativeContracts(root, heights);
		renderer.VerifySurfaceNormalTransitions(root, heights);
		renderer.VerifyDecalProjection(root);
		renderer.VerifyFootprintTransitions(root, heights);
		renderer.VerifySharedBorders(root, heights);
		Parameters outsideInfluence;
		outsideInfluence.surface[0] = 0;
		outsideInfluence.previousSurface[0] = 0;
		outsideInfluence.shape = outsideInfluence.previousShape = { 1, 512, 1, 0 };
		outsideInfluence.eye[3] = 1;
		for (const auto& vertex : renderer.Draw(outsideInfluence))
			Check(vertex[2] == 20, "Adaptive error ignored displaced corners outside the probe influence");
		renderer.VerifyDebugMessages();
		Heights quadratic{};
		for (uint32_t y = 0; y < 33; ++y)
			for (uint32_t x = 0; x < 33; ++x) {
				const float modelX = float(x) * 128 - 2048;
				quadratic[y * 33 + x] = modelX * modelX * 0.0005f;
			}
		Renderer quadraticRenderer(root, quadratic, hardware);
		Parameters quadraticParameters;
		quadraticParameters.shape = { 1, 512, 1, 0 };
		quadraticParameters.quality = { 4, 16, 4, 1 };
		quadraticParameters.surface[3] = 32;
		quadraticParameters.eye = { -64, -64, 0, 0 };
		const auto displacedPlane = quadraticRenderer.Draw(quadraticParameters);
		VerifyVertices(displacedPlane, quadratic, quadraticParameters);
		Check(displacedPlane.size() == PatchCount * 6, "Adaptive detail counted a broad uniform offset as curvature");
		Check(displacedPlane[0][2] - NativeHeight(quadratic, (displacedPlane[0][0] + 2048) / 128, (displacedPlane[0][1] + 2048) / 128) > 30,
			"Adaptive displacement fixture did not move its coarse knots");
		quadraticRenderer.VerifyDebugMessages();
		Heights extreme{};
		for (uint32_t y = 0; y < 33; ++y)
			for (uint32_t x = 0; x < 33; ++x)
				extreme[y * 33 + x] = ((x + y) & 1) != 0 ? -1000000.0f : 1000000.0f;
		Renderer extremeRenderer(root, extreme, hardware);
		extremeRenderer.VerifyExtremeNormals(root, extreme);
		extremeRenderer.VerifyDebugMessages();
		Heights lobeHeights{};
		lobeHeights[14 * 33 + 14] = lobeHeights[17 * 33 + 14] = 400;
		lobeHeights[14 * 33 + 17] = lobeHeights[17 * 33 + 17] = -400;
		Renderer lobeRenderer(root, lobeHeights, hardware);
		Parameters lobeParameters;
		lobeParameters.quality = { 8, 16, 0.125f, 1 };
		lobeParameters.surface[1] = 128;
		lobeParameters.eye = { -64, -64, 32, 0 };
		Check(std::abs(SurfaceHeight(lobeHeights, { -64, -64, 0, 0 }, lobeParameters)) < 0.001f,
			"Interior-lobe fixture must have an unchanged center");
		Check(std::abs(SurfaceHeight(lobeHeights, { -96, -96, 0, 0 }, lobeParameters)) > 1.0f,
			"Interior-lobe fixture must differ away from its center");
		const auto lobes = lobeRenderer.Draw(lobeParameters);
		VerifyVertices(lobes, lobeHeights, lobeParameters);
		const auto centerVertices = std::ranges::count_if(lobes, [](const auto& vertex) { return vertex[3] == 4; });
		Check(centerVertices > 6, "Adaptive detail missed an interior lobe with flat edges and center");
		lobeRenderer.VerifyDebugMessages();
		std::cout << "Passed native checkerboard, fixed/adaptive surfaces and joins, range/native transitions, interior lobes, flat/VR material-depth-motion contracts and D3D state restoration.\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
