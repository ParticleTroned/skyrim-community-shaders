void CheckSnowfallOnly(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11VertexShader* vertex, bool vr, bool pbr)
{
	std::vector<D3D_SHADER_MACRO> defines{ { "PSHADER", "1" }, { "SNOW_COVER", "1" } };
	if (vr)
		defines.push_back({ "VR", "1" });
	if (pbr)
		defines.push_back({ "TRUE_PBR", "1" });
	auto code = CompilePixel(defines, "SnowfallOnlyCoverage");
	ComPtr<ID3D11PixelShader> shader;
	Check(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader));
	Util::SetResourceName(shader.Get(), "SnowfallOnlyTest::PS");
	ComPtr<ID3D11ShaderReflection> reflection;
	Check(D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(&reflection)));
	ConstantBuffer features(device, reflection.Get(), "SharedData::FeatureData");
	ConstantBuffer samples(device, reflection.Get(), "Samples");
	const auto* snowName = "SharedData::snowCoverSettings";
	D3D11_SHADER_VARIABLE_DESC snowLayout{};
	D3D11_SHADER_TYPE_DESC modeLayout{};
	auto* snowVariable = features.reflection->GetVariableByName(snowName);
	Check(snowVariable->GetDesc(&snowLayout));
	Check(snowVariable->GetType()->GetMemberTypeByName("SnowfallOnly")->GetDesc(&modeLayout));
	if (snowLayout.Size != 352 || modeLayout.Offset != 204 || modeLayout.Type != D3D_SVT_UINT)
		throw std::runtime_error("Snowfall-only mode changed the packed snow buffer contract");
	features.SetMember("SharedData::snowCoverSettings", "BlendSmoothness", 1.0f);
	features.SetMember("SharedData::snowCoverSettings", "minAngle", .5f);
	features.SetMember("SharedData::snowCoverSettings", "maxAngle", 1.0f);
	features.SetMember("SharedData::snowCoverSettings", "WeatherFadeStart", 100.0f);
	features.SetMember("SharedData::snowCoverSettings", "WeatherFadeEnd", 200.0f);
	features.SetMember("SharedData::snowCoverSettings", "MainTint", Color{ 1, 1, 1, .5f });
	const auto map = Texture(device, { .5f, .5f, .5f, .5f });
	ComPtr<ID3D11SamplerState> sampler;
	D3D11_SAMPLER_DESC samplerDesc{};
	samplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
	samplerDesc.AddressU = samplerDesc.AddressV = samplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	samplerDesc.MaxLOD = D3D11_FLOAT32_MAX;
	Check(device->CreateSamplerState(&samplerDesc, &sampler));
	Util::SetResourceName(sampler.Get(), "SnowfallOnlyTest::Sampler");
	RenderTarget<1, 1> target(device);
	for (uint32_t only : { 0u, 1u })
		for (float season : { -4.0f, 4.0f })
			for (float accumulated : { -.25f, 0.0f, .5f, 2.0f })
				for (float fire : { 0.0f, .4f }) {
					features.SetMember("SharedData::snowCoverSettings", "SnowfallOnly", only);
					features.SetMember("SharedData::snowCoverSettings", "SeasonalAltitude", season);
					features.SetMember("SharedData::snowCoverSettings", "TimeSnowing", accumulated);
					samples.SetVariable("CoatingCoverage", fire);
					target.Bind(context, vertex, shader.Get());
					features.Bind(context, D3D11ShaderTest::Stage::Pixel);
					samples.Bind(context, D3D11ShaderTest::Stage::Pixel);
					context->PSSetShaderResources(118, 1, map.GetAddressOf());
					context->PSSetSamplers(0, 1, sampler.GetAddressOf());
					context->Draw(3, 0);
					context->ClearState();
					const auto actual = target.Read(context)[0];
					const float weather = std::clamp(accumulated * accumulated * accumulated, 0.0f, 1.0f);
					const float foliage = std::clamp((only ? 0.0f : .5f) + accumulated, 0.0f, 1.0f);
					const Color expected{ (only ? weather : 1.0f) * (1 - fire), foliage * (1 - fire), foliage, 8 + season };
					for (size_t channel = 0; channel < actual.size(); ++channel)
						if (!std::isfinite(actual[channel]) || std::abs(actual[channel] - expected[channel]) > 1e-5f)
							throw std::runtime_error("Snowfall-only coverage changed weather, fire melting or seasonal foliage inputs");
				}
}
