#include "Features/TerrainTessellation/TerrainTessellationDrawState.h"
#include "Features/TerrainTessellation/TerrainTessellationSurface.h"
#include "ShaderPackageIncludes.h"
#include "d3d_resource_naming.h"

#include <d3d11sdklayers.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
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
		Vector origin{ 0, 0, 0, 1 };
		Vector range{ 0, 0, 0, 0 };
		Vector previousRange{};
		Vector quality{ 8, 16, 1, 0 };
		Vector surface{ 1, 16, 0.125f, 1024 };
		Vector previousSurface{};
		Vector bounds{ -2048, -2048, 2048, 2048 };
		Vector eye{ -100, -100, 256, 0 };
		Vector shape{ 1, 256, 0, 0 };
		Vector previousShape{ 1, 256, 0, 0 };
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
    TerrainDisplace(control, patch, uv, false, previousHeight);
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
			context->UpdateSubresource(constants.Get(), 0, nullptr, &parameters, 0, 0);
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
			ranged->IASetIndexBuffer(firstIndices.Get(), DXGI_FORMAT_R16_UINT, 0);
			ranged->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
			ID3D11ShaderResourceView* originalView = controls.Get();
			ranged->HSSetShaderResources(0, 1, &originalView);
			ranged->DSSetShaderResources(0, 1, &originalView);
			ranged->HSSetShader(nullptr, nullptr, 0);
			ranged->DSSetShader(nullptr, nullptr, 0);
			{
				TerrainTessellationD3D::DrawState native(ranged.Get());
				Check(!native.NativeFailureReason(vs.Get()), "Native draw admission rejected the matching pipeline");
				Check(!native.NativeFailureReason(vs.Get(), firstIndices.Get()), "Native draw admission rejected its original index buffer");
				const auto* reason = native.NativeFailureReason(vs.Get(), secondIndices.Get());
				Check(reason && std::string_view(reason) == "The terrain index buffer changed before drawing", "Native draw admission did not identify a replaced index buffer");
			}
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
			ConstantState vertexConstants, domainConstants;
			ranged->VSGetConstantBuffers1(0, ConstantState::Count, vertexConstants.buffers.Put(), vertexConstants.first.data(), vertexConstants.count.data());
			ranged->DSGetConstantBuffers1(0, ConstantState::Count, domainConstants.buffers.Put(), domainConstants.first.data(), domainConstants.count.data());
			{
				TerrainTessellationD3D::DrawState restore(ranged.Get());
				Check(restore.NativeFailureReason(vs.Get()) != nullptr, "Native draw admission accepted existing tessellation");
				restore.BindDomainConstants();
				VerifyDomainConstants(ranged.Get(), vertexConstants);
				ranged->VSSetShader(nullptr, nullptr, 0);
				ranged->HSSetShader(nullptr, nullptr, 0);
				ranged->DSSetShader(nullptr, nullptr, 0);
				ranged->DSSetConstantBuffers(0, 1, &first);
				ranged->HSSetConstantBuffers(3, 1, &first);
				ID3D11ShaderResourceView* replacement = field.Get();
				ranged->HSSetShaderResources(0, 1, &replacement);
				ranged->DSSetShaderResources(0, 1, &replacement);
				ranged->IASetIndexBuffer(secondIndices.Get(), DXGI_FORMAT_R32_UINT, 4);
				ranged->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_4_CONTROL_POINT_PATCHLIST);
			}
			VerifyDomainConstants(ranged.Get(), domainConstants);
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
			ComPtr<ID3D11ShaderResourceView> hullView, domainView;
			ranged->HSGetShaderResources(0, 1, &hullView);
			ranged->DSGetShaderResources(0, 1, &domainView);
			Check(hullView.Get() == originalView && domainView.Get() == originalView, "Height resource slots were not restored");
			ComPtr<ID3D11Buffer> restoredIndices;
			DXGI_FORMAT format;
			UINT offset;
			D3D11_PRIMITIVE_TOPOLOGY topology;
			ranged->IAGetIndexBuffer(&restoredIndices, &format, &offset);
			ranged->IAGetPrimitiveTopology(&topology);
			Check(restoredIndices.Get() == firstIndices.Get() && format == DXGI_FORMAT_R16_UINT && offset == 0 && topology == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST,
				"Index buffer or topology was not restored");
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

	private:
		struct ContractPipeline
		{
			ComPtr<ID3D11VertexShader> vertex;
			ComPtr<ID3D11HullShader> hull;
			ComPtr<ID3D11DomainShader> domain;
			ComPtr<ID3D11GeometryShader> geometry;
		};

		const ContractPipeline& ContractShaders(const std::filesystem::path& root, bool vr, bool lighting, bool offsetDepth, bool reversed, bool mirrored, uint32_t nativeBasis)
		{
			const uint32_t key = uint32_t(vr) | (uint32_t(lighting) << 1) | (uint32_t(offsetDepth) << 2) |
			                     (uint32_t(reversed) << 3) | (uint32_t(mirrored) << 4) | (nativeBasis << 5);
			if (const auto found = contractPipelines.find(key); found != contractPipelines.end())
				return found->second;
			auto includes = PackageIncludes::AllFeatures(root);
			std::vector<D3D_SHADER_MACRO> defines;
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

		std::vector<ContractVertex> CaptureNativeContract(const std::filesystem::path& root, const Parameters& parameters, bool vr, bool lighting, bool offsetDepth = false, bool reversed = false, bool mirrored = false, uint32_t nativeBasis = 0)
		{
			context->ClearState();
			const auto& shaders = ContractShaders(root, vr, lighting, offsetDepth, reversed, mirrored, nativeBasis);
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
			context->UpdateSubresource(constants.Get(), 0, nullptr, &parameters, 0, 0);
			auto* buffer = constants.Get();
			context->HSSetConstantBuffers(3, 1, &buffer);
			context->DSSetConstantBuffers(3, 1, &buffer);
			auto* view = controls.Get();
			context->VSSetShaderResources(1, 1, &view);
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
			context->DrawInstanced(PatchCount * 4, vr ? 2 : 1, 0, 0);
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

		void CreateInputs(const Heights& heights)
		{
			const auto apron = TerrainTessellationSurface::BuildHeightTexture(heights);
			D3D11_TEXTURE2D_DESC textureDesc{};
			textureDesc.Width = textureDesc.Height = 35;
			textureDesc.MipLevels = textureDesc.ArraySize = textureDesc.SampleDesc.Count = 1;
			textureDesc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
			textureDesc.Usage = D3D11_USAGE_IMMUTABLE;
			textureDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			const D3D11_SUBRESOURCE_DATA textureData{ apron.data(), 35 * sizeof(apron[0]), 0 };
			ComPtr<ID3D11Texture2D> texture;
			Check(device->CreateTexture2D(&textureDesc, &textureData, &texture));
			Util::SetResourceName(texture.Get(), "TerrainTessellationTest::Heights");
			Check(device->CreateShaderResourceView(texture.Get(), nullptr, &field));
			Util::SetResourceName(field.Get(), "TerrainTessellationTest::Heights SRV");
			std::vector<Vector> vertices;
			const auto indices = TerrainTessellationSurface::PatchIndices();
			for (uint32_t y = 0; y < Rows; ++y) {
				for (uint32_t x = 0; x < Columns; ++x) {
					for (uint32_t corner = 0; corner < 4; ++corner) {
						const uint32_t index = indices[(y * 16 + x) * 4 + corner];
						const uint32_t gx = index % 17 + 14, gy = index / 17 + 14;
						vertices.push_back({ static_cast<float>(gx * 128) - 2048, static_cast<float>(gy * 128) - 2048,
							heights[gy * 33 + gx], 1 });
					}
				}
			}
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
			Check(device->CreateShaderResourceView(buffer.Get(), nullptr, &controls));
			Util::SetResourceName(controls.Get(), "TerrainTessellationTest::Controls SRV");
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
		ComPtr<ID3D11ShaderResourceView> controls, field;
		ComPtr<ID3D11Buffer> constants, output, readback;
		ComPtr<ID3D11Query> statistics;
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
		bool hardware = false;
		auto root = std::filesystem::current_path();
		std::filesystem::path reference;
		for (int argument = 1; argument < argc; ++argument) {
			if (std::string_view(argv[argument]) == "--hardware")
				hardware = true;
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
				heights[y * 33 + x] = 20 * slope * slope + 30 * std::sin(static_cast<float>(y) * 1.3f) +
				                      40 * (static_cast<float>(x) - 15) * (static_cast<float>(y) - 15);
			}
		Renderer renderer(root, heights, hardware);
		Parameters parameters;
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
