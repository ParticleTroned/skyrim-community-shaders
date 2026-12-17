// Included inside Renderer to reuse its device, native-pass fixtures and GPU readback.
struct MaterialFixture
{
	Vector uvTransform{ 0, 0, 1, 1 }, landBlend{};
	std::array<Vector, 6> layers{};
	Vector geometry{ 128, 1, 0, 32 };
};
float materialFixtureScale = 1;
float materialFixtureHeight = .75f;
uint32_t materialFixtureActiveLayer = 0, materialFixtureWeightLayer = 0;

void VerifyMaterialPixelShaders(const std::filesystem::path& root)
{
	for (bool vr : { false, true })
		for (bool pbr : { false, true })
			for (bool variation : { false, true }) {
				auto includes = PackageIncludes::AllFeatures(root);
				std::vector<D3D_SHADER_MACRO> definitions{ { "PSHADER", "1" }, { "LANDSCAPE", "1" }, { "VC", "1" },
					{ "EXTENDED_MATERIALS", "1" }, { "TERRAIN_TESSELLATION", "1" } };
				if (vr)
					definitions.push_back({ "VR", "1" });
				if (pbr)
					definitions.push_back({ "TRUE_PBR", "1" });
				if (variation)
					definitions.push_back({ "TERRAIN_VARIATION", "1" });
				definitions.push_back({ nullptr, nullptr });
				ComPtr<ID3DBlob> code, errors;
				const auto result = D3DCompileFromFile((root / "package/Shaders/Lighting.hlsl").c_str(), definitions.data(), &includes,
					"main", "ps_5_0", D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
				if (errors)
					std::cerr << static_cast<const char*>(errors->GetBufferPointer());
				Check(result);
				ComPtr<ID3D11PixelShader> shader;
				Check(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader));
				Util::SetResourceName(shader.Get(), "TerrainMaterialTest::ProductionPS");
			}
}

void VerifyResidualParallax(const std::filesystem::path& root)
{
	context->ClearState();
	BindMaterialFixture({});
	auto includes = PackageIncludes::AllFeatures(root);
	const D3D_SHADER_MACRO definitions[]{ { "MATERIAL_PIXEL", "1" }, { nullptr, nullptr } };
	ComPtr<ID3DBlob> code, errors;
	const auto result = D3DCompileFromFile((root / "tests/terrain_material_benchmark.hlsl").c_str(), definitions, &includes,
		"ResidualCS", "cs_5_0", D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
	if (errors)
		std::cerr << static_cast<const char*>(errors->GetBufferPointer());
	Check(result);
	ComPtr<ID3D11ComputeShader> shader;
	Check(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader));
	Util::SetResourceName(shader.Get(), "TerrainMaterialTest::ResidualCS");
	Util::detail::StateReferences<ID3D11ShaderResourceView, 6> heights;
	context->DSGetShaderResources(3, 6, heights.Put());
	context->CSSetShaderResources(3, 6, heights.Data());
	ComPtr<ID3D11SamplerState> sampler;
	context->DSGetSamplers(0, 1, &sampler);
	auto* sampling = sampler.Get();
	context->CSSetSamplers(0, 1, &sampling);
	D3D11_BUFFER_DESC description{};
	description.ByteWidth = sizeof(Vector) * 3;
	description.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
	description.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	description.StructureByteStride = sizeof(Vector);
	ComPtr<ID3D11Buffer> residualBuffer, staging;
	Check(device->CreateBuffer(&description, nullptr, &residualBuffer));
	Util::SetResourceName(residualBuffer.Get(), "TerrainMaterialTest::Residual");
	ComPtr<ID3D11UnorderedAccessView> view;
	Check(device->CreateUnorderedAccessView(residualBuffer.Get(), nullptr, &view));
	Util::SetResourceName(view.Get(), "TerrainMaterialTest::Residual UAV");
	description.BindFlags = description.MiscFlags = 0;
	description.Usage = D3D11_USAGE_STAGING;
	description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	Check(device->CreateBuffer(&description, nullptr, &staging));
	Util::SetResourceName(staging.Get(), "TerrainMaterialTest::ResidualReadback");
	auto* target = view.Get();
	context->CSSetUnorderedAccessViews(0, 1, &target, nullptr);
	context->CSSetShader(shader.Get(), nullptr, 0);
	context->Dispatch(3, 1, 1);
	target = nullptr;
	context->CSSetUnorderedAccessViews(0, 1, &target, nullptr);
	context->CopyResource(staging.Get(), residualBuffer.Get());
	D3D11_MAPPED_SUBRESOURCE mapped{};
	Check(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
	std::array<Vector, 3> values;
	std::memcpy(values.data(), mapped.pData, sizeof(values));
	context->Unmap(staging.Get(), 0);
	for (size_t index = 0; index < values.size(); ++index) {
		const float expected = .5f + (.025f - float(index) * .0125f) * (.6f / (.8f * .7f + .3f));
		Check(std::abs(values[index][0] - expected) < 1e-5f && std::abs(values[index][1] - .5f) < 1e-6f && values[index][3] == 1,
			"Residual POM double-counted the geometric surface or changed its layer weights");
	}
	context->ClearState();
}

void BindMaterialFixture(const Parameters& parameters)
{
	MaterialFixture material;
	material.layers[materialFixtureActiveLayer] = { materialFixtureScale, 0, 0, 0 };
	const bool pattern = parameters.materialBlend[2] != 0;
	if (pattern) {
		material.uvTransform = { .13f, -.27f, .75f, 1.25f };
		material.layers[1] = { .5f, 3, 0, 0 };
		material.geometry[1] = 3;
	}
	D3D11_BUFFER_DESC bufferDescription{};
	bufferDescription.ByteWidth = sizeof(material);
	bufferDescription.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	D3D11_SUBRESOURCE_DATA initial{ &material, 0, 0 };
	ComPtr<ID3D11Buffer> buffer;
	Check(device->CreateBuffer(&bufferDescription, &initial, &buffer));
	Util::SetResourceName(buffer.Get(), "TerrainMaterialTest::Parameters");
	auto* binding = buffer.Get();
	context->HSSetConstantBuffers(7, 1, &binding);
	context->DSSetConstantBuffers(7, 1, &binding);
	D3D11_TEXTURE2D_DESC description{};
	description.Width = description.Height = 17;
	description.MipLevels = description.ArraySize = 1;
	description.Format = DXGI_FORMAT_R32G32B32A32_UINT;
	description.SampleDesc.Count = 1;
	description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	std::array<std::array<uint32_t, 4>, 17 * 17> attributes{};
	for (uint32_t y = 0; y < 17; ++y)
		for (uint32_t x = 0; x < 17; ++x) {
			const uint32_t weight = 32 + (x * 17 + y * 29) % 160;
			attributes[y * 17 + x] = { uint32_t(DirectX::PackedVector::XMConvertFloatToHalf(float(x) * (pattern ? .3125f : 1))) |
										   (uint32_t(DirectX::PackedVector::XMConvertFloatToHalf(float(y) * (pattern ? .1875f : 1))) << 16),
				pattern ? weight | ((255 - weight) << 8) : 255u, 0, 0 };
			if (!pattern) {
				attributes[y * 17 + x][1] = 0;
				attributes[y * 17 + x][1 + materialFixtureWeightLayer / 4] = 255u << ((materialFixtureWeightLayer % 4) * 8);
			}
		}
	initial = { attributes.data(), 17 * 16, 0 };
	ComPtr<ID3D11Texture2D> texture;
	ComPtr<ID3D11ShaderResourceView> view;
	Check(device->CreateTexture2D(&description, &initial, &texture));
	Util::SetResourceName(texture.Get(), "TerrainMaterialTest::Attributes");
	Check(device->CreateShaderResourceView(texture.Get(), nullptr, &view));
	Util::SetResourceName(view.Get(), "TerrainMaterialTest::Attributes SRV");
	auto* resource = view.Get();
	context->HSSetShaderResources(9, 1, &resource);
	context->DSSetShaderResources(9, 1, &resource);
	description.Width = description.Height = pattern ? 4 : 1;
	description.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
	std::array<Vector, 16> heights;
	for (size_t index = 0; index < heights.size(); ++index) {
		const float height = pattern ? float((index * 7) % 16) / 15 : materialFixtureHeight;
		heights[index] = { height, height, height, pattern ? 1 - height : height };
	}
	initial = { heights.data(), description.Width * 16, 0 };
	texture.Reset();
	view.Reset();
	Check(device->CreateTexture2D(&description, &initial, &texture));
	Util::SetResourceName(texture.Get(), "TerrainMaterialTest::Height");
	Check(device->CreateShaderResourceView(texture.Get(), nullptr, &view));
	Util::SetResourceName(view.Get(), "TerrainMaterialTest::Height SRV");
	resource = view.Get();
	for (UINT layer = 0; layer < 6; ++layer)
		context->DSSetShaderResources(3 + layer, 1, &resource);
	D3D11_SAMPLER_DESC sampling{};
	sampling.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
	sampling.AddressU = sampling.AddressV = sampling.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
	sampling.MaxLOD = D3D11_FLOAT32_MAX;
	ComPtr<ID3D11SamplerState> sampler;
	Check(device->CreateSamplerState(&sampling, &sampler));
	Util::SetResourceName(sampler.Get(), "TerrainMaterialTest::Sampler");
	auto* samplerBinding = sampler.Get();
	context->DSSetSamplers(0, 1, &samplerBinding);
}

void VerifyMaterialDisplacement(const std::filesystem::path& root)
{
	VerifyMaterialSubdivision(root);
	VerifyDetailSurface(root);
	Parameters parameters;
	parameters.surface[0] = parameters.previousSurface[0] = 0;
	parameters.bounds = { -1024, -1024, 1024, 1024 };
	parameters.quality[0] = 8;
	size_t checked = 0;
	for (bool vr : { false, true })
		for (bool lighting : { false, true })
			for (bool decal : { false, true })
				for (bool variation : { false, true }) {
					parameters.material = { 1, 8, 1, variation ? 1.0f : 0.0f };
					materialFixtureHeight = .5f;
					const auto reference = CaptureNativeContract(root, parameters, vr, lighting, false, false, false, 0, decal);
					materialFixtureHeight = .75f;
					const auto displaced = CaptureNativeContract(root, parameters, vr, lighting, false, false, false, 0, decal);
					parameters.material[0] = 2;
					const auto aggressive = CaptureNativeContract(root, parameters, vr, lighting, false, false, false, 0, decal);
					Check(reference.size() == displaced.size() && displaced.size() == aggressive.size(), "Material modes changed fixed topology");
					for (size_t i = 0; i < reference.size(); ++i) {
						Check(std::abs(displaced[i].position[2] - reference[i].position[2] - 3.2f * .004f) < 2e-5f,
							"Material-only displacement differs across native passes or stereo");
						Check(displaced[i].position == aggressive[i].position && displaced[i].previous == aggressive[i].previous,
							"Aggressive material mode must retain conservative geometry and motion");
						if (lighting && !decal) {
							for (size_t axis = 0; axis < 4; ++axis)
								Check(std::abs(displaced[i].previous[axis] - reference[i].previous[axis]) < 2e-4f, "New material admission moved previous-frame geometry");
							Check(std::abs(displaced[i].material[0] - .025f) < 1e-6f && displaced[i].material[1] == 1 && displaced[i].material[2] == 1,
								"Pixel replacement metadata does not match displaced geometry");
						}
						++checked;
					}
				}
	parameters.material = { 1, 8, 1, 0 };
	parameters.previousMaterial = parameters.material;
	const auto previous = CaptureNativeContract(root, parameters, true, true);
	parameters.previousMaterial = {};
	const auto admitted = CaptureNativeContract(root, parameters, true, true);
	for (size_t i = 0; i < previous.size(); ++i)
		Check(std::abs(previous[i].previous[2] - admitted[i].previous[2] - 3.2f) < 1e-4f, "Previous material surface did not retain displacement");
	parameters.materialBlend = { .25f, .5f, 0, 0 };
	parameters.previousMaterial = parameters.material;
	const auto fading = CaptureNativeContract(root, parameters, true, true);
	materialFixtureHeight = .5f;
	const auto unfaded = CaptureNativeContract(root, parameters, true, true);
	materialFixtureHeight = .75f;
	for (size_t i = 0; i < fading.size(); ++i) {
		Check(std::abs(fading[i].position[2] - unfaded[i].position[2] - .8f * .004f) < 2e-5f &&
				  std::abs(fading[i].previous[2] - unfaded[i].previous[2] - 1.6f) < 2e-4f && fading[i].material[1] == .25f,
			"Automatic geometry fade did not preserve current/previous surface and residual POM coverage");
	}
	parameters.materialBlend = { 1, 1, 0, 0 };
	parameters.previousMaterial = {};
	materialFixtureScale = 64;
	const auto clamped = CaptureNativeContract(root, parameters, false, true);
	materialFixtureHeight = .5f;
	const auto native = CaptureNativeContract(root, parameters, false, true);
	for (size_t i = 0; i < native.size(); ++i)
		Check(std::abs(clamped[i].position[2] - native[i].position[2] - 32 * .004f) < 2e-5f, "Authored height escaped the material bound");
	materialFixtureScale = 1;
	materialFixtureHeight = .75f;
	parameters.quality[0] = 1;
	parameters.material = { 1, 4, 1, 0 };
	const auto floor = CaptureNativeContract(root, parameters, false, true);
	parameters.material = {};
	const auto coarse = CaptureNativeContract(root, parameters, false, true);
	Check(floor.size() > coarse.size() * 4, "Nearby material detail was not applied without smoothing");
	parameters.material = { 1, 4, 1, 0 };
	parameters.quality[3] = 1;
	parameters.quality[1] = 16;
	Check(CaptureNativeContract(root, parameters, false, true).size() == floor.size(),
		"Material-only adaptive mode must skip shape probes and match material detail");
	parameters = {};
	parameters.bounds = { -1024, -1024, 1024, 1024 };
	parameters.materialBlend = { 1, 1, 1, 0 };
	parameters.surface[0] = 0;
	parameters.previousSurface[0] = 0;
	for (bool vr : { false, true })
		for (bool variation : { false, true }) {
			parameters.material = { 1, 8, 1, variation ? 1.0f : 0.0f };
			const auto colour = CaptureNativeContract(root, parameters, vr, true);
			const auto depth = CaptureNativeContract(root, parameters, vr, false);
			Check(colour.size() == depth.size(), "Mixed material colour/depth topology diverged");
			for (size_t index = 0; index < colour.size(); ++index)
				for (size_t component = 0; component < 4; ++component)
					Check(std::abs(colour[index].position[component] - depth[index].position[component]) < 2e-5f,
						"Packed native attributes and colour controls produced different material surfaces");
		}
	VerifyMaterialPixelShaders(root);
	VerifyResidualParallax(root);
	VerifyDrawState();
	std::cout << "Material geometry: " << checked << " vertices; flat/VR, colour/depth, variation, aggressive equality, previous surface, bounds, mixed-layer colour/depth parity and material-only subdivision passed.\n";
}

void VerifyMaterialSubdivision(const std::filesystem::path& root)
{
	Parameters parameters;
	parameters.bounds = { -1024, -1024, 1024, 1024 };
	parameters.surface[0] = parameters.previousSurface[0] = 0;
	parameters.quality[0] = 1;
	parameters.material = { 1, 8, 1, 0 };
	parameters.quality[2] = .125f;
	for (uint32_t factor = 4; factor <= 16; ++factor) {
		parameters.material[1] = float(factor);
		Check(CaptureNativeContract(root, parameters, false, false).size() == PatchCount * 6 * factor * factor,
			"Nearby material did not retain the requested subdivision maximum");
	}
	parameters.quality[2] = 1;
	parameters.material[1] = 8;
	const auto originalControls = controls;
	controls = CreateControls({ Vector{ -128, -128, 30000, 1 }, { 0, -128, 0, 1 }, { -128, 0, 0, 1 }, { 0, 0, 30000, 1 } });
	const auto originalEye = parameters.eye;
	parameters.eye = { -64, -64, 0, 0 };
	const auto valley = CaptureNativeContract(root, parameters, false, false, false, false, false, 0, false, nullptr, nullptr, 1);
	controls = originalControls;
	parameters.eye = originalEye;
	Check(!valley.empty() && valley.front().tangent[3] == parameters.material[1], "Interior detail used the off-surface diagonal height");
	const auto nearby = CaptureNativeContract(root, parameters, false, false);
	parameters.eye[2] = 8192;
	const auto distant = CaptureNativeContract(root, parameters, false, false);
	Check(distant.size() < nearby.size(), "Distant material retained uniform maximum subdivision");
	for (bool vr : { false, true })
		for (bool lighting : { false, true })
			for (bool decal : { false, true })
				Check(CaptureNativeContract(root, parameters, vr, lighting, false, false, false, 0, decal).size() == distant.size() * (vr ? 2 : 1),
					"Selective material topology diverged across passes, decals or stereo");
	parameters.eye[2] = 256;
	materialFixtureActiveLayer = 5;
	Check(CaptureNativeContract(root, parameters, false, false).size() == PatchCount * 6, "Absent material layers allocated subdivisions");
	materialFixtureWeightLayer = 5;
	Check(CaptureNativeContract(root, parameters, false, false).size() == nearby.size(), "The sixth material layer lost subdivision coverage");
	materialFixtureActiveLayer = materialFixtureWeightLayer = 0;
	materialFixtureScale = 0;
	const auto inactive = CaptureNativeContract(root, parameters, false, false);
	Check(inactive.size() == PatchCount * 6, "Inactive height layers allocated material subdivisions");
	materialFixtureScale = 1;
	parameters.materialBlend = {};
	Check(CaptureNativeContract(root, parameters, false, false).size() == inactive.size(), "Zero material influence retained subdivisions");
	parameters.previousMaterial = parameters.material;
	parameters.materialBlend[1] = 1;
	Check(CaptureNativeContract(root, parameters, false, false).size() == nearby.size(), "Previous material surface lost subdivision during fade-out");
	parameters.previousMaterial = {};
	parameters.materialBlend = { 1, 1, 0, 0 };
	parameters.surface[0] = 1;
	parameters.quality[0] = 8;
	materialFixtureScale = 0;
	Check(CaptureNativeContract(root, parameters, false, false).size() == nearby.size(), "Inactive materials reduced fixed smoothing detail");
	materialFixtureScale = 1;
	parameters.surface[0] = 0;
	parameters.quality[0] = 1;
	parameters.range = { -256, -256, 0, 256 };
	parameters.eye[2] = 1024;
	const auto transition = CaptureNativeContract(root, parameters, false, false);
	std::vector<Vector> edges;
	for (const auto& vertex : transition)
		edges.push_back({ vertex.native[0], vertex.native[1], vertex.position[2], vertex.bitangent[3] });
	VerifyEdges(edges);
	std::cout << "Selective material subdivision: near=" << nearby.size() << ", distant=" << distant.size()
		<< ", inactive=" << inactive.size() << "; pass/stereo parity, shared edges and previous-surface retention passed.\n";
}

void VerifyDetailSurface(const std::filesystem::path& root)
{
	Parameters original;
	original.bounds = { -1024, -1024, 1024, 1024 };
	original.quality = { 8, 8, .125f, 0 };
	original.material = { 1, 8, 1, 0 };
	original.previousMaterial = original.material;
	original.materialBlend = { 1, 1, 1, 0 };
	uint64_t checked = 0;
	for (bool vr : { false, true })
		for (bool reversed : { false, true })
			for (bool decal : { false, true })
				for (uint32_t pass = 0; pass < 5; ++pass)
					for (bool adaptive : { false, true }) {
						original.quality[3] = adaptive ? 1.0f : 0.0f;
						auto view = CullView();
						view.shadow = pass >= 2 ? pass - 1 : 0;
						const bool lighting = pass == 0;
						const auto full = CaptureNativeContract(root, original, vr, lighting, false, reversed, false, 0, decal, nullptr, &view);
						for (float cap : { 1.0f, 2.0f, 4.0f }) {
							auto limited = original;
							limited.quality[0] = limited.quality[1] = limited.material[1] = cap;
							const auto coarse = CaptureNativeContract(root, limited, vr, lighting, false, reversed, false, 0, decal, nullptr, &view);
							Check(!coarse.empty() && coarse.size() < full.size() && coarse.size() <= PatchCount * 6 * cap * cap * (vr ? 2 : 1),
								"Terrain geometry escaped its subdivision budget");
							for (const auto& vertex : coarse) {
								const auto match = std::ranges::find_if(full, [&](const auto& candidate) {
									return candidate.native == vertex.native && candidate.bitangent[3] == vertex.bitangent[3];
								});
								Check(match != full.end(), "Capped terrain geometry lost the common surface lattice");
								Check(match->material == vertex.material, "Detail cap changed residual pixel parallax coverage");
								for (uint32_t axis = 0; axis < 4; ++axis)
									Check(std::abs(match->position[axis] - vertex.position[axis]) < 1e-5f &&
											  std::abs(match->previous[axis] - vertex.previous[axis]) < 1e-5f,
										"Detail cap changed displacement or history at a shared vertex");
							}
							checked += coarse.size();
						}
					}
	std::cout << "Stable detail surface: " << checked << " vertices; flat/VR, standard/reverse Z, fixed/adaptive, colour/depth/shadows, decals, history and common surface heights passed.\n";
}

void BenchmarkMaterial(const std::filesystem::path& root)
{
	std::array<ComPtr<ID3D11HullShader>, 2> hull;
	std::array<ComPtr<ID3D11DomainShader>, 2> domain;
	std::array<ComPtr<ID3D11PixelShader>, 2> pixel;
	ComPtr<ID3D11VertexShader> vertex;
	const auto compile = [&](const char* entry, const char* profile, bool material, bool variation) {
		auto includes = PackageIncludes::AllFeatures(root);
		std::vector<D3D_SHADER_MACRO> definitions;
		if (material)
			definitions.push_back({ "TERRAIN_MATERIAL_DISPLACEMENT", "1" });
		if (variation)
			definitions.push_back({ "TERRAIN_VARIATION", "1" });
		if (std::string_view(profile) == "ps_5_0")
			definitions.push_back({ "MATERIAL_PIXEL", "1" });
		definitions.push_back({ nullptr, nullptr });
		ComPtr<ID3DBlob> code, errors;
		const auto result = D3DCompileFromFile((root / "tests/terrain_material_benchmark.hlsl").c_str(), definitions.data(), &includes,
			entry, profile, D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
		if (errors)
			std::cerr << static_cast<const char*>(errors->GetBufferPointer());
		Check(result);
		return code;
	};
	for (uint32_t variant = 0; variant < 2; ++variant) {
		auto code = compile("TerrainHS", "hs_5_0", variant != 0, false);
		Check(device->CreateHullShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &hull[variant]));
		Util::SetResourceName(hull[variant].Get(), "TerrainMaterialBenchmark::HS");
		code = compile("MaterialDS", "ds_5_0", variant != 0, false);
		Check(device->CreateDomainShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &domain[variant]));
		Util::SetResourceName(domain[variant].Get(), "TerrainMaterialBenchmark::DS");
		code = compile("MaterialPS", "ps_5_0", false, variant != 0);
		Check(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &pixel[variant]));
		Util::SetResourceName(pixel[variant].Get(), "TerrainMaterialBenchmark::PS");
	}
	auto code = compile("MaterialVS", "vs_5_0", false, false);
	Check(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &vertex));
	Util::SetResourceName(vertex.Get(), "TerrainMaterialBenchmark::VS");
	std::cout << "Synthetic material workload: 256 patches, real production POM/height-blend/self-shadow, 8 draws/sample, median of 7 rotating triplets. Not game frame time.\nresolution,layers,variation,factor,off_ms,conservative_ms,aggressive_ms,off_ds,material_ds\n";
	for (UINT resolution : { 256u, 1024u })
		for (UINT layers : { 1u, 6u })
			for (bool variation : { false, true }) {
				context->ClearState();
				Parameters parameters;
				parameters.surface[0] = parameters.previousSurface[0] = 0;
				parameters.bounds = { -1024, -1024, 1024, 1024 };
				parameters.eye[3] = float(layers);
				parameters.quality[0] = 3;
				BindMaterialFixture(parameters);
				MaterialFixture material;
				for (UINT layer = 0; layer < layers; ++layer)
					material.layers[layer] = { 1, 3, 0, 0 };
				ComPtr<ID3D11Buffer> materialBuffer;
				context->DSGetConstantBuffers(7, 1, &materialBuffer);
				context->UpdateSubresource(materialBuffer.Get(), 0, nullptr, &material, 0, 0);
				// A changing spatial height field prevents texture or POM constant folding.
				std::array<Vector, 64 * 64> texels;
				for (UINT y = 0; y < 64; ++y)
					for (UINT x = 0; x < 64; ++x) {
						const float height = .5f + .35f * std::sin(x * .17f) * std::cos(y * .21f);
						texels[y * 64 + x] = { height, height, height, height };
					}
				D3D11_TEXTURE2D_DESC description{};
				description.Width = description.Height = 64;
				description.MipLevels = description.ArraySize = 1;
				description.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
				description.SampleDesc.Count = 1;
				description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
				D3D11_SUBRESOURCE_DATA initial{ texels.data(), 64 * 16, 0 };
				ComPtr<ID3D11Texture2D> texture;
				ComPtr<ID3D11ShaderResourceView> view;
				Check(device->CreateTexture2D(&description, &initial, &texture));
				Util::SetResourceName(texture.Get(), "TerrainMaterialBenchmark::Height");
				Check(device->CreateShaderResourceView(texture.Get(), nullptr, &view));
				Util::SetResourceName(view.Get(), "TerrainMaterialBenchmark::Height SRV");
				std::array<ID3D11ShaderResourceView*, 6> views;
				views.fill(view.Get());
				context->DSSetShaderResources(3, 6, views.data());
				context->PSSetShaderResources(3, 6, views.data());
				ComPtr<ID3D11SamplerState> sampler;
				context->DSGetSamplers(0, 1, &sampler);
				auto* sampling = sampler.Get();
				context->PSSetSamplers(0, 1, &sampling);
				// Pack the same six native weights used by the pixel fixture.
				if (layers == 6) {
					ComPtr<ID3D11ShaderResourceView> attributes;
					context->DSGetShaderResources(9, 1, &attributes);
					ComPtr<ID3D11Resource> resource;
					attributes->GetResource(&resource);
					std::array<std::array<uint32_t, 4>, 289> packed{};
					for (UINT y = 0; y < 17; ++y)
						for (UINT x = 0; x < 17; ++x)
							packed[y * 17 + x] = { uint32_t(DirectX::PackedVector::XMConvertFloatToHalf(float(x))) |
													   (uint32_t(DirectX::PackedVector::XMConvertFloatToHalf(float(y))) << 16),
								0x2a2a2a2a, 0x2a2a, 0 };
					context->UpdateSubresource(resource.Get(), 0, nullptr, packed.data(), 17 * 16, 0);
				}
				description.Width = description.Height = resolution;
				description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
				description.BindFlags = D3D11_BIND_RENDER_TARGET;
				ComPtr<ID3D11Texture2D> colour;
				ComPtr<ID3D11RenderTargetView> target;
				Check(device->CreateTexture2D(&description, nullptr, &colour));
				Util::SetResourceName(colour.Get(), "TerrainMaterialBenchmark::Colour");
				Check(device->CreateRenderTargetView(colour.Get(), nullptr, &target));
				Util::SetResourceName(target.Get(), "TerrainMaterialBenchmark::Colour RTV");
				D3D11_DEPTH_STENCIL_DESC depthDescription{};
				ComPtr<ID3D11DepthStencilState> depthState;
				Check(device->CreateDepthStencilState(&depthDescription, &depthState));
				Util::SetResourceName(depthState.Get(), "TerrainMaterialBenchmark::DepthState");
				context->OMSetDepthStencilState(depthState.Get(), 0);
				D3D11_RASTERIZER_DESC rasterizerDescription{};
				rasterizerDescription.FillMode = D3D11_FILL_SOLID;
				rasterizerDescription.CullMode = D3D11_CULL_NONE;
				rasterizerDescription.DepthClipEnable = true;
				ComPtr<ID3D11RasterizerState> rasterizer;
				Check(device->CreateRasterizerState(&rasterizerDescription, &rasterizer));
				Util::SetResourceName(rasterizer.Get(), "TerrainMaterialBenchmark::Rasterizer");
				context->RSSetState(rasterizer.Get());
				context->VSSetShader(vertex.Get(), nullptr, 0);
				context->PSSetShader(pixel[variation].Get(), nullptr, 0);
				context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_4_CONTROL_POINT_PATCHLIST);
				auto* constant = constants.Get();
				context->HSSetConstantBuffers(3, 1, &constant);
				context->DSSetConstantBuffers(3, 1, &constant);
				context->PSSetConstantBuffers(3, 1, &constant);
				for (UINT factor : { 4u, 8u, 16u }) {
					std::array<std::array<double, 7>, 3> samples{};
					std::array<UINT64, 3> counts{};
					for (UINT repeat = 0; repeat < 7; ++repeat)
						for (UINT ordinal = 0; ordinal < 3; ++ordinal) {
							const UINT mode = (repeat + ordinal) % 3;
							parameters.material = { float(mode), float(factor), 1, variation ? 1.0f : 0.0f };
							context->UpdateSubresource(constants.Get(), 0, nullptr, &parameters, 0, 0);
							context->HSSetShader(hull[mode != 0].Get(), nullptr, 0);
							context->DSSetShader(domain[mode != 0].Get(), nullptr, 0);
							const auto [time, count] = MeasureCullingDraw(256, 1, 8, 2, resolution, target.Get());
							samples[mode][repeat] = time;
							counts[mode] = count;
						}
					for (auto& sample : samples) std::ranges::sort(sample);
					Check(counts[1] == counts[2] && counts[1] > counts[0], "Material benchmark did not execute matching subdivided work");
					std::cout << resolution << ',' << layers << ',' << variation << ',' << factor << ',' << samples[0][3] << ',' << samples[1][3] << ',' << samples[2][3] << ',' << counts[0] << ',' << counts[1] << '\n';
				}
			}
	context->ClearState();
}
