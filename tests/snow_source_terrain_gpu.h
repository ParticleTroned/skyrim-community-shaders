size_t CheckSnowSourceTerrain(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11VertexShader* vertex, bool vr)
{
	std::vector<D3D_SHADER_MACRO> defines{ { "PSHADER", "1" }, { "SNOW_COVER", "1" }, { "TRUE_PBR", "1" }, { "LANDSCAPE", "1" } };
	if (vr)
		defines.push_back({ "VR", "1" });
	for (bool seams : { false, true })
		for (bool deferred : { false, true }) {
			auto production = defines;
			if (seams)
				production.push_back({ "LANDSCAPE_SEAMS", "1" });
			if (deferred)
				production.push_back({ "DEFERRED", "1" });
			CompilePixel(std::move(production), "ProductionLightingMain");
		}
	auto bytecode = CompilePixel(defines, "main", L"tests/snow_source_terrain.hlsl");
	ComPtr<ID3D11PixelShader> shader;
	Check(device->CreatePixelShader(bytecode->GetBufferPointer(), bytecode->GetBufferSize(), nullptr, shader.GetAddressOf()));
	Util::SetResourceName(shader.Get(), "SnowSourceTerrainTest::PS");
	ComPtr<ID3D11ShaderReflection> reflection;
	Check(D3DReflect(bytecode->GetBufferPointer(), bytecode->GetBufferSize(), IID_PPV_ARGS(reflection.GetAddressOf())));
	D3D11_SHADER_DESC desc{};
	Check(reflection->GetDesc(&desc));
	for (UINT i = 0; i < desc.BoundResources; ++i) {
		D3D11_SHADER_INPUT_BIND_DESC resource{};
		Check(reflection->GetResourceBindingDesc(i, &resource));
		if (resource.Type != D3D_SIT_CBUFFER)
			throw std::runtime_error("Snow source conversion introduced a texture or buffer lookup");
	}
	ConstantBuffer features(device, reflection.Get(), "SharedData::FeatureData");
	ConstantBuffer samples(device, reflection.Get(), "TerrainSamples");
	ConstantBuffer permutation(device, reflection.Get(), "Permutation::PerShader");
	Target target(device);
	const Color source{ 0.4f, 0.65f, 0.9f, 1 };
	const Color other{ 0.15f, 0.3f, 0.5f, 1 };
	samples.SetVariable("SourceColor", source);
	samples.SetVariable("OtherColor", other);
	auto toLinear = [](float x) { return std::pow(std::abs(x), 2.2f); };
	auto toSrgb = [](float x) { return std::pow(std::abs(x), 1.0f / 2.2f); };
	size_t count = 0;
	for (uint32_t tile = 0; tile < 6; ++tile)
		for (bool available : { false, true })
			for (bool enabled : { false, true })
				for (bool linear : { false, true })
					for (const auto controls : { std::array{ 1.8f, 0.8f }, std::array{ 2.4f, 1.2f } })
						for (bool pbrSource : { false, true })
							for (bool matched : { false, true })
								for (uint32_t slot : { 0u, 1u })
									for (float weight : { 1.0f, 0.65f, 0.0f }) {
										const float scale = linear ? 1.0f : 0.65f;
										features.SetMember("SharedData::linearLightingSettings", "enableLinearLighting", uint32_t(linear));
										features.SetMember("SharedData::linearLightingSettings", "colorGamma", controls[0]);
										features.SetMember("SharedData::linearLightingSettings", "vanillaDiffuseColorMult", controls[1]);
										features.SetMember("SharedData::snowCoverSettings", "EnableSnowCover", uint32_t(enabled));
										features.SetMember("SharedData::snowCoverSettings", "LandscapeSnowColorMask", available ? (pbrSource ? 5u : 1u) << slot : 0u);
										samples.SetVariable("SourceSlot", slot);
										samples.SetVariable("SourceTile", tile);
										samples.SetVariable("PBRFlags", (pbrSource ? 1u << tile : 0u) | (matched ? 1u << (SnowSourceColor::MaterialFlagShift + tile) : 0u));
										samples.SetVariable("SeamFlags", pbrSource ? 1u << (tile % 2) : 0u);
										samples.SetVariable("Weight", weight);
										// Projected-texture colour metadata must not classify a borrowed layer as snow.
										permutation.SetVariable("Permutation::ExtraFeatureDescriptor", (1u << 12) | (matched ? 1u << (SnowSourceColor::SeamFlagShift + tile % 2) : 0u));
										target.Bind(context, vertex, shader.Get());
										features.Bind(context, D3D11ShaderTest::Stage::Pixel);
										samples.Bind(context, D3D11ShaderTest::Stage::Pixel);
										permutation.Bind(context, D3D11ShaderTest::Stage::Pixel);
										context->Draw(3, 0);
										const auto result = target.Read(context);
										for (size_t channel = 0; channel < 3; ++channel) {
											float sourceMaterial = source[channel];
											if (!pbrSource)
												sourceMaterial = matched && enabled && available && linear ? std::pow(source[channel], controls[0]) * controls[1] : toLinear(source[channel] / scale);
											const float blended = sourceMaterial * weight + toLinear(other[channel] / scale) * (1 - weight);
											const float expected = (linear ? blended : toSrgb(blended)) * scale;
											for (size_t route = 0; route < 2; ++route)
												if (!std::isfinite(result[route][channel]) || std::abs(result[route][channel] - expected) > 3e-5f)
													throw std::runtime_error("Terrain snow source conversion or borrowed layer differs from its material contract");
											if (matched && enabled && available && weight == 1 && std::abs(result[0][channel] - result[2][channel]) > 3e-5f)
												throw std::runtime_error("Terrain snow differs from source-matched coating color");
											++count;
										}
									}
	return count;
}
