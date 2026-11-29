// Included inside the colour-test namespace after its shared D3D fixture.
unsigned VerifyLightFalloff(ID3D11Device* device, ID3D11DeviceContext* context)
{
	constexpr unsigned inverseSquare = 1u << 10, particle = 1u << 12, linearColor = 1u << 11, disabled = 1u << 9;
	constexpr std::array falloffs{ 0.0f, 1e-8f, 0.05f, 0.5f, 0.75f, 0.9999f, 1.0f, 0.2f };
	constexpr std::array distances{ 0.0f, 1e-8f, 0.05f, 0.5f, 0.9f, 0.99999994f, 1.0f, 2.0f };
	unsigned checked = 0;
	for (bool vr : { false, true }) {
		for (bool sceneGate : { false, true }) {
			Fixture fixture(device, vr, ShaderMode::LightFalloff,
				sceneGate ? std::vector<const char*>{ "LL_COLOR_ADJUSTMENTS_USE_EXTRA_FLAGS" } : std::vector<const char*>{});
			for (const Pixel geometry : { Pixel{ 100, 0.01f, 4, 0.2f }, Pixel{ 0, 0, -1, -1 }, Pixel{ 1, -1, 0, 1e5f } }) {
				auto inputs = samples;
				for (size_t i = 0; i < inputs.size(); ++i)
					inputs[i] = { falloffs[i], distances[i] * std::max(geometry[0], 1.0f), 0, 0 };
				fixture.inputs->SetVariable("colors", inputs);
				fixture.inputs->SetVariable("geometryParameters", geometry);
				for (unsigned flags : { 0u, linearColor, particle, particle | linearColor, inverseSquare,
						 inverseSquare | linearColor, inverseSquare | particle, disabled, disabled | inverseSquare }) {
					fixture.inputs->SetVariable("lightParameters", std::array<unsigned, 4>{ flags, 0, 0, 0 });
					for (unsigned scene : { 0u, 1u, 2u, 3u, 4u }) {
						if (sceneGate)
							fixture.permutation->SetVariable("Permutation::ExtraShaderDescriptor", scene);
						for (float gamma : { 1.0f, 1.8f, 2.2f }) {
							fixture.feature->SetMember("SharedData::linearLightingSettings", "lightGamma", gamma);
							Pixels unconverted{};
							for (bool linear : { false, true }) {
								fixture.feature->SetMember("SharedData::linearLightingSettings", "enableLinearLighting", unsigned(linear));
								// Adaptive Brightness alone must not turn on the transfer curve.
								fixture.feature->SetMember("SharedData::linearLightingSettings", "enableAdaptiveBrightnessColorAdjustments", 1u);
								const auto result = fixture.Dispatch(context);
								const bool convert = linear && (!sceneGate || (scene & 3u) != 0) && (flags & (particle | inverseSquare)) == 0;
								if (!linear)
									unconverted = result;
								for (size_t i = 0; i < inputs.size(); ++i) {
									const float expectedFalloff = convert ? std::pow(falloffs[i], 1.6f) : falloffs[i];
									Require(std::isfinite(result[i][0]) && Close(result[i][0], expectedFalloff), "Legacy falloff transfer or gate differs");
									if (!convert) {
										Require(std::bit_cast<unsigned>(result[i][0]) == std::bit_cast<unsigned>(result[i][2]), "Bypassed falloff changed bits");
										Require(std::bit_cast<unsigned>(result[i][1]) == std::bit_cast<unsigned>(unconverted[i][1]), "Bypassed ISL attenuation changed bits");
									}
									const float distance = inputs[i][1];
									float expected = 0;
									if ((flags & disabled) == 0) {
										if (flags & inverseSquare) {
											const float fade = std::clamp((std::max(geometry[0], 1e-3f) - distance) * std::clamp(geometry[3], 0.0f, 1e3f), 0.0f, 1.0f);
											expected = 3920.0f / (std::max(distance * distance, 1e-6f) + std::max(geometry[2], 0.0f)) * fade * fade * (3 - 2 * fade);
											expected = std::min(expected, 1e6f);
										} else {
											const float ratio = std::clamp(distance * std::max(geometry[1], 0.0f), 0.0f, 1.0f);
											expected = 1 - ratio * ratio;
											if (convert)
												expected = std::pow(expected, 1.6f);
										}
									}
									Require(std::isfinite(result[i][1]) && Close(result[i][1], expected), "ISL attenuation or safety guard differs");
									checked += 2;
								}
							}
						}
					}
				}
			}
		}
	}
	std::cout << checked << " legacy falloff channels passed on WARP (SE/AE and VR).\n";
	return checked;
}
