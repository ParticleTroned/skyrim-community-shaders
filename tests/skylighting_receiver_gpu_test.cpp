#define main ExistingProbeSliceTestMain
#include "skylighting_probe_slice_test.cpp"
#undef main
#include "skylighting_receiver_scene.h"
#include <chrono>
#include <dxgi1_2.h>
#include <iomanip>
#include <thread>

using namespace SkylightingReceiverCulling;

namespace
{
	constexpr unsigned maskResolution = 1024;

	void HardwareDevice(const std::wstring& required, ComPtr<ID3D11Device>& device, ComPtr<ID3D11DeviceContext>& context)
	{
		if (required == L"--warp") {
			Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
				D3D11_SDK_VERSION, device.GetAddressOf(), nullptr, context.GetAddressOf()));
			return;
		}
		ComPtr<IDXGIFactory1> factory;
		Check(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf())));
		for (unsigned index = 0;; ++index) {
			ComPtr<IDXGIAdapter1> adapter;
			const auto status = factory->EnumAdapters1(index, adapter.GetAddressOf());
			if (status == DXGI_ERROR_NOT_FOUND)
				break;
			Check(status);
			DXGI_ADAPTER_DESC1 desc{};
			Check(adapter->GetDesc1(&desc));
			if (!(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && std::wstring(desc.Description).find(required) != std::wstring::npos) {
				Check(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
					D3D11_SDK_VERSION, device.GetAddressOf(), nullptr, context.GetAddressOf()));
				std::wcout << L"Hardware adapter: " << desc.Description << L"\n";
				return;
			}
		}
		throw std::runtime_error("Required hardware adapter not found; software fallback prohibited");
	}

	struct MaskRaster
	{
		ComPtr<ID3D11Texture2D> texture;
		ComPtr<ID3D11DepthStencilView> depthView;
		ComPtr<ID3D11ShaderResourceView> view;
		ComPtr<ID3D11RasterizerState> raster;
		ComPtr<ID3D11DepthStencilState> depth;
		ComPtr<ID3D11VertexShader> shader;
		ComPtr<ID3D11InputLayout> layout;
		ComPtr<ID3D11Buffer> vertices;
		std::vector<ComPtr<ID3D11Buffer>> transforms;
		std::vector<Box> boxes;

		MaskRaster(ID3D11Device* device)
		{
			D3D11_TEXTURE2D_DESC desc{};
			desc.Width = desc.Height = maskResolution;
			desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
			desc.Format = DXGI_FORMAT_R32_TYPELESS;
			desc.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
			Check(device->CreateTexture2D(&desc, nullptr, texture.GetAddressOf()));
			Util::SetResourceName(texture.Get(), "SkylightingReceiverTest::Mask");
			D3D11_DEPTH_STENCIL_VIEW_DESC dsv{};
			dsv.Format = DXGI_FORMAT_D32_FLOAT;
			dsv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
			Check(device->CreateDepthStencilView(texture.Get(), &dsv, depthView.GetAddressOf()));
			Util::SetResourceName(depthView.Get(), "SkylightingReceiverTest::Mask DSV");
			D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
			srv.Format = DXGI_FORMAT_R32_FLOAT;
			srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
			srv.Texture2D.MipLevels = 1;
			Check(device->CreateShaderResourceView(texture.Get(), &srv, view.GetAddressOf()));
			Util::SetResourceName(view.Get(), "SkylightingReceiverTest::Mask SRV");
			D3D11_RASTERIZER_DESC rs{};
			rs.FillMode = D3D11_FILL_SOLID;
			rs.CullMode = D3D11_CULL_NONE;
			rs.DepthClipEnable = TRUE;
			Check(device->CreateRasterizerState(&rs, raster.GetAddressOf()));
			Util::SetResourceName(raster.Get(), "SkylightingReceiverTest::Raster");
			D3D11_DEPTH_STENCIL_DESC ds{};
			ds.DepthEnable = TRUE;
			ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
			ds.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
			Check(device->CreateDepthStencilState(&ds, depth.GetAddressOf()));
			Util::SetResourceName(depth.Get(), "SkylightingReceiverTest::Depth");
			constexpr char source[] =
				"cbuffer Object:register(b0){row_major float4x4 transform;}"
				"float4 main(float3 position:POSITION):SV_Position{return mul(transform,float4(position,1));}";
			ComPtr<ID3DBlob> bytecode, errors;
			Check(D3DCompile(source, sizeof(source) - 1, "MaskVertex", nullptr, nullptr, "main", "vs_5_0",
				D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_WARNINGS_ARE_ERRORS, 0, bytecode.GetAddressOf(), errors.GetAddressOf()));
			Check(device->CreateVertexShader(bytecode->GetBufferPointer(), bytecode->GetBufferSize(), nullptr, shader.GetAddressOf()));
			Util::SetResourceName(shader.Get(), "SkylightingReceiverTest::VS");
			const D3D11_INPUT_ELEMENT_DESC input{ "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 };
			Check(device->CreateInputLayout(&input, 1, bytecode->GetBufferPointer(), bytecode->GetBufferSize(), layout.GetAddressOf()));
			Util::SetResourceName(layout.Get(), "SkylightingReceiverTest::Layout");
		}

		void Scene(ID3D11Device* device, std::vector<Box> scene, const Matrix& projection)
		{
			boxes = std::move(scene);
			constexpr unsigned indices[]{ 0, 1, 3, 0, 3, 2, 4, 6, 7, 4, 7, 5, 0, 4, 5, 0, 5, 1,
				2, 3, 7, 2, 7, 6, 0, 2, 6, 0, 6, 4, 1, 5, 7, 1, 7, 3 };
			std::vector<Vector> data;
			transforms.clear();
			transforms.reserve(boxes.size());
			for (const auto& box : boxes) {
				Matrix transform{};
				transform[15] = 1;
				for (unsigned row = 0; row < 3; ++row) {
					transform[row * 4 + 3] = projection[row * 4 + 3];
					for (unsigned axis = 0; axis < 3; ++axis) {
						transform[row * 4 + axis] = projection[row * 4 + axis] * box.halfSize[axis];
						transform[row * 4 + 3] += projection[row * 4 + axis] * box.sphere.center[axis];
					}
				}
				D3D11_BUFFER_DESC constants{};
				constants.ByteWidth = sizeof(transform);
				constants.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
				constants.Usage = D3D11_USAGE_IMMUTABLE;
				D3D11_SUBRESOURCE_DATA initial{ transform.data() };
				ComPtr<ID3D11Buffer> buffer;
				Check(device->CreateBuffer(&constants, &initial, buffer.GetAddressOf()));
				Util::SetResourceName(buffer.Get(), "SkylightingReceiverTest::ObjectTransform");
				transforms.push_back(std::move(buffer));
			}
			for (unsigned index : indices)
				data.push_back({ index & 1 ? 1.0f : -1.0f, index & 2 ? 1.0f : -1.0f, index & 4 ? 1.0f : -1.0f });
			D3D11_BUFFER_DESC desc{};
			desc.ByteWidth = static_cast<UINT>(data.size() * sizeof(Vector));
			desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
			desc.Usage = D3D11_USAGE_IMMUTABLE;
			D3D11_SUBRESOURCE_DATA initial{ data.data() };
			Check(device->CreateBuffer(&desc, &initial, vertices.ReleaseAndGetAddressOf()));
			Util::SetResourceName(vertices.Get(), "SkylightingReceiverTest::Geometry");
		}

		unsigned Draw(ID3D11DeviceContext* context, const Footprint* footprint, bool empty = false)
		{
			context->ClearState();
			context->ClearDepthStencilView(depthView.Get(), D3D11_CLEAR_DEPTH, 1, 0);
			context->OMSetRenderTargets(0, nullptr, depthView.Get());
			context->OMSetDepthStencilState(depth.Get(), 0);
			context->RSSetState(raster.Get());
			const D3D11_VIEWPORT viewport{ 0, 0, maskResolution, maskResolution, 0, 1 };
			context->RSSetViewports(1, &viewport);
			context->IASetInputLayout(layout.Get());
			context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
			auto* buffer = vertices.Get();
			const UINT stride = sizeof(Vector), offset = 0;
			context->IASetVertexBuffers(0, 1, &buffer, &stride, &offset);
			context->VSSetShader(shader.Get(), nullptr, 0);
			unsigned submitted = 0;
			if (!empty)
				for (unsigned i = 0; i < boxes.size(); ++i)
					if (!footprint || footprint->Retain(boxes[i].sphere)) {
						auto* transform = transforms[i].Get();
						context->VSSetConstantBuffers(0, 1, &transform);
						context->Draw(36, 0);
						++submitted;
					}
			context->ClearState();
			return submitted;
		}
	};

	std::vector<Box> ExistingFrustum(std::vector<Box> boxes, const Matrix& matrix, size_t limit = SIZE_MAX)
	{
		std::vector<Box> result;
		const auto planes = Util::Frustum::ExtractPlanes(matrix);
		for (const auto& box : boxes) {
			bool inside = true;
			for (const auto& plane : planes) {
				double center = plane[3], length2 = 0;
				for (unsigned axis = 0; axis < 3; ++axis) {
					center += static_cast<double>(plane[axis]) * box.sphere.center[axis];
					length2 += static_cast<double>(plane[axis]) * plane[axis];
				}
				inside &= center + std::sqrt(length2) * box.sphere.radius >= 0;
			}
			if (inside)
				result.push_back(box);
			if (result.size() >= limit)
				break;
		}
		return result;
	}

	ProbeState ReadProbe(ProbeFixture& fixture)
	{
		ProbeState result;
		result.lighting = fixture.probes.Read(fixture.context);
		result.accumulation = fixture.accumulation.Read(fixture.context);
		result.history = fixture.history.Read(fixture.context);
		result.visibility = fixture.visibility.Read(fixture.context);
		return result;
	}

	void UseMask(ID3D11Device* device, ProbeFixture& fixture, MaskRaster& mask)
	{
		fixture.shadow.occlusionDepth = mask.texture;
		fixture.shadow.occlusionView = mask.view;
		D3D11_SAMPLER_DESC desc{};
		desc.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_MIP_LINEAR;
		desc.AddressU = desc.AddressV = desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		desc.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL;
		desc.MaxLOD = D3D11_FLOAT32_MAX;
		Check(device->CreateSamplerState(&desc, fixture.shadow.sampler.ReleaseAndGetAddressOf()));
		Util::SetResourceName(fixture.shadow.sampler.Get(), "SkylightingReceiverTest::LinearComparison");
	}

	void Correctness(ID3D11Device* device, ID3D11DeviceContext* context, bool vr)
	{
		ProbeFixture fixture(device, context, "features/Skylighting/Shaders/Skylighting/UpdateProbesCS.hlsl", vr);
		MaskRaster mask(device);
		UseMask(device, fixture, mask);
		unsigned cases = 0, changedWithEmptyMask = 0;
		uint64_t baselineDraws = 0, candidateDraws = 0;
		for (double degrees : { 0.0001, 0.1, 3.0, 15.0, 45.0, 75.0, 89.9999, 90.0 })
			for (unsigned corner = 0; corner < 4; ++corner)
				for (unsigned start : { 0u, 2u, 3u, volumeDepth - (volumeDepth > 8 ? 11u : 2u) }) {
					if (volumeDepth > 8 && (degrees == 0.1 || degrees == 3 || degrees == 75 || degrees == 89.9999 ||
											   corner == 1 || corner == 2 || start == 0 || start == 3))
						continue;
					Grid grid = TestGrid();
					grid.dimensions = { volumeWidth, volumeWidth, volumeDepth };
					grid.start = start;
					grid.count = volumeDepth > 8 ? 11 : 2;
					auto view = MakeView(degrees * std::numbers::pi / 180, 0.773, corner);
					grid.offset = corner & 1 ? Vector{ 65536, -131072, 16000 } : Vector{};
					Vector eye{}, captureEye{}, receiverOffset = !vr ? Vector{} : (corner < 2 ? Vector{ -0.00586f, 2.0127f, 0.5933f } : Vector{ 57, 230, -121 });
					SliceCase test{ "receiver footprint", start, grid.count, grid.count, false, false };
					for (unsigned axis = 0; axis < 3; ++axis) {
						eye[axis] = grid.offset[axis] + Vector{ 137, -89, 51 }[axis];
						captureEye[axis] = eye[axis] + receiverOffset[axis];
						receiverOffset[axis] = captureEye[axis] - eye[axis];
						test.positionOffset[axis] = grid.offset[axis] - eye[axis];
						for (unsigned row = 0; row < 3; ++row) {
							view.matrix[row * 4 + 3] -= view.matrix[row * 4 + axis] * grid.offset[axis];
							view.native[row * 4 + 3] -= view.native[row * 4 + axis] * grid.offset[axis];
						}
					}
					const auto footprint = Footprint::FromCamera(grid, view.native, view.frustum, true, maskResolution, receiverOffset);
					auto probeProjection = view.matrix;
					for (unsigned row = 0; row < 3; ++row)
						for (unsigned axis = 0; axis < 3; ++axis)
							probeProjection[row * 4 + 3] += probeProjection[row * 4 + axis] * captureEye[axis];
					if (!footprint.count || !footprint.MatchesProjection(probeProjection, eye, grid.offset, maskResolution))
						throw std::runtime_error("Camera conversion did not enable a matching footprint");
					auto scene = MakeScene(600, 12345 + start);
					for (auto& object : scene)
						for (unsigned axis = 0; axis < 3; ++axis)
							object.sphere.center[axis] += grid.offset[axis];
					mask.Scene(device, ExistingFrustum(std::move(scene), view.matrix), view.matrix);
					ProbeState initial;
					fixture.Reset(initial);
					baselineDraws += mask.Draw(context, nullptr);
					fixture.Dispatch(test, &probeProjection);
					const auto expected = ReadProbe(fixture);
					fixture.Reset(initial);
					candidateDraws += mask.Draw(context, &footprint);
					fixture.Dispatch(test, &probeProjection);
					const auto actual = ReadProbe(fixture);
					if (actual.lighting != expected.lighting || actual.accumulation != expected.accumulation ||
						actual.history != expected.history || actual.visibility != expected.visibility)
						throw std::runtime_error("Receiver footprint output differs at case " + std::to_string(cases));
					fixture.Reset(initial);
					mask.Draw(context, nullptr, true);
					fixture.Dispatch(test, &probeProjection);
					changedWithEmptyMask += ReadProbe(fixture).lighting != expected.lighting;
					++cases;
				}
		if (changedWithEmptyMask < cases / 2 || candidateDraws >= baselineDraws)
			throw std::runtime_error("GPU test did not exercise contributing and rejected geometry");
		std::cout << (vr ? "VR" : "SE/AE") << " GPU exact agreement: " << cases << " scenes x " << volumeElements
				  << " probes (" << volumeWidth << 'x' << volumeWidth << 'x' << volumeDepth << ") x four output volumes; baseline draws="
				  << baselineDraws << " candidate draws=" << candidateDraws << " empty-mask negative controls changed=" << changedWithEmptyMask << '\n';
	}

	struct Timing
	{
		double cpu, gpu, completed;
		unsigned draws;
	};

	struct Timers
	{
		ComPtr<ID3D11Query> disjoint, begin, end, complete;
		Timers(ID3D11Device* device)
		{
			D3D11_QUERY_DESC desc{ D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
			Check(device->CreateQuery(&desc, disjoint.GetAddressOf()));
			Util::SetResourceName(disjoint.Get(), "SkylightingReceiverTest::Disjoint");
			desc.Query = D3D11_QUERY_TIMESTAMP;
			Check(device->CreateQuery(&desc, begin.GetAddressOf()));
			Util::SetResourceName(begin.Get(), "SkylightingReceiverTest::Begin");
			Check(device->CreateQuery(&desc, end.GetAddressOf()));
			Util::SetResourceName(end.Get(), "SkylightingReceiverTest::End");
			desc.Query = D3D11_QUERY_EVENT;
			Check(device->CreateQuery(&desc, complete.GetAddressOf()));
			Util::SetResourceName(complete.Get(), "SkylightingReceiverTest::Complete");
		}
		void Wait(ID3D11DeviceContext* context)
		{
			context->End(complete.Get());
			context->Flush();
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
			while (true) {
				const HRESULT status = context->GetData(complete.Get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH);
				Check(status);
				if (status == S_OK)
					return;
				if (std::chrono::steady_clock::now() > deadline)
					throw std::runtime_error("GPU completion timed out");
				std::this_thread::yield();
			}
		}
		Timing Measure(ID3D11DeviceContext* context, MaskRaster& mask, const Footprint* footprint)
		{
			Wait(context);
			context->Begin(disjoint.Get());
			context->End(begin.Get());
			const auto start = std::chrono::steady_clock::now();
			const unsigned draws = mask.Draw(context, footprint);
			const auto submitted = std::chrono::steady_clock::now();
			context->End(end.Get());
			context->End(disjoint.Get());
			Wait(context);
			const auto finished = std::chrono::steady_clock::now();
			UINT64 first{}, last{};
			D3D11_QUERY_DATA_TIMESTAMP_DISJOINT info{};
			if (context->GetData(disjoint.Get(), &info, sizeof(info), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK || info.Disjoint || !info.Frequency ||
				context->GetData(begin.Get(), &first, sizeof(first), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
				context->GetData(end.Get(), &last, sizeof(last), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK || last < first)
				throw std::runtime_error("Invalid GPU timestamp interval");
			return { std::chrono::duration<double, std::milli>(submitted - start).count(),
				(last - first) * 1000.0 / info.Frequency, std::chrono::duration<double, std::milli>(finished - start).count(), draws };
		}
	};

	double Median(std::vector<double> values)
	{
		std::sort(values.begin(), values.end());
		return values[values.size() / 2];
	}

	void Benchmark(ID3D11Device* device, ID3D11DeviceContext* context)
	{
		MaskRaster mask(device);
		Timers timer(device);
		for (unsigned count : { 5185u, 5739u })
			for (double degrees : { 3.0, 45.0, 90.0 })
				for (bool allRetained : { false, true }) {
					Grid grid = TestGrid();
					grid.dimensions = { 256, 256, 128 };
					grid.origin = { 1, 2, 3 };
					grid.start = 3;
					grid.count = 13;
					const auto view = MakeView(degrees * std::numbers::pi / 180, 0.773);
					const auto footprint = Footprint::Build(grid, view.matrix, maskResolution);
					mask.Scene(device, ExistingFrustum(MakeScene(count * 5, 9876), view.matrix, count), view.matrix);
					if (mask.boxes.size() != count)
						throw std::runtime_error("Not enough frustum-eligible boxes");
					if (allRetained)
						for (auto& box : mask.boxes) box.sphere.radius = 30000;
					std::array<std::vector<double>, 9> values;
					unsigned retained = 0;
					const auto warmupUntil = std::chrono::steady_clock::now() + std::chrono::seconds(2);
					while (std::chrono::steady_clock::now() < warmupUntil) {
						timer.Measure(context, mask, nullptr);
						timer.Measure(context, mask, &footprint);
					}
					for (unsigned round = 0; round < 69; ++round) {
						Timing a{}, b{};
						if (round & 1) {
							b = timer.Measure(context, mask, &footprint);
							a = timer.Measure(context, mask, nullptr);
						} else {
							a = timer.Measure(context, mask, nullptr);
							b = timer.Measure(context, mask, &footprint);
						}
						retained = b.draws;
						if (round >= 5) {
							const std::array sample{ a.cpu, b.cpu, b.cpu - a.cpu, a.gpu, b.gpu, b.gpu - a.gpu, a.completed, b.completed, b.completed - a.completed };
							for (unsigned i = 0; i < sample.size(); ++i) values[i].push_back(sample[i]);
						}
					}
					std::cout << "GPU_MASK count=" << count << " altitude=" << degrees << " " << (allRetained ? "all-retained" : "synthetic-mixed")
							  << " retained=" << retained << " CPU_base,candidate,delta=" << Median(values[0]) << ',' << Median(values[1]) << ',' << Median(values[2])
							  << " GPU_base,candidate,delta=" << Median(values[3]) << ',' << Median(values[4]) << ',' << Median(values[5])
							  << " completed_base,candidate,delta=" << Median(values[6]) << ',' << Median(values[7]) << ',' << Median(values[8]) << '\n';
				}
	}
}

int main(int argc, char** argv)
{
	try {
		const std::string required = argc > 1 ? argv[1] : "--warp";
		ComPtr<ID3D11Device> device;
		ComPtr<ID3D11DeviceContext> context;
		HardwareDevice(std::wstring(required.begin(), required.end()), device, context);
		std::cout << std::fixed << std::setprecision(6);
		if (argc > 2 && std::string(argv[2]) == "--benchmark") {
			if (required == "--warp")
				throw std::runtime_error("Performance tests require explicit hardware selection");
			Benchmark(device.Get(), context.Get());
		} else if (argc > 2 && std::string(argv[2]) == "--footprint-only") {
			if (volumeDepth == 8)
				Correctness(device.Get(), context.Get(), false);
			Correctness(device.Get(), context.Get(), true);
		} else {
			CheckReceiverShaders(false);
			CheckReceiverShaders(true);
			CheckReceiverSampling(device.Get(), context.Get(), false);
			CheckReceiverSampling(device.Get(), context.Get(), true);
			RunPermutation(device.Get(), context.Get(), "features/Skylighting/Shaders/Skylighting/UpdateProbesCS.hlsl", false);
			RunPermutation(device.Get(), context.Get(), "features/Skylighting/Shaders/Skylighting/UpdateProbesCS.hlsl", true);
			Correctness(device.Get(), context.Get(), false);
			Correctness(device.Get(), context.Get(), true);
		}
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
