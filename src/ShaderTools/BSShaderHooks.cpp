#include "BSShaderHooks.h"

#include "ShaderCompiler.h"

#include <RE/B/BSShader.h>
#include <charconv>
#include <d3d11.h>
#include <exception>
#include <filesystem>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <winrt/base.h>

namespace BSShaderHooks
{
	namespace
	{
		std::optional<std::uint32_t> ParseTechniqueID(std::string_view a_text)
		{
			if (a_text.starts_with("0x") || a_text.starts_with("0X"))
				a_text.remove_prefix(2);
			if (a_text.empty())
				return std::nullopt;
			std::uint32_t value{};
			const auto [end, error] = std::from_chars(a_text.data(), a_text.data() + a_text.size(), value, 16);
			if (error != std::errc{} || end != a_text.data() + a_text.size())
				return std::nullopt;
			return value;
		}

		using TechniqueFiles = std::unordered_map<std::uint32_t, std::filesystem::path>;

		void SelectOverride(TechniqueFiles& a_files, std::uint32_t a_id, const std::filesystem::path& a_path)
		{
			const auto existing = a_files.find(a_id);
			if (existing != a_files.end()) {
				const bool existingBinary = existing->second.extension() == L".ps";
				const bool candidateBinary = a_path.extension() == L".ps";
				if (existingBinary != candidateBinary) {
					if (existingBinary)
						return;
				} else if (existing->second <= a_path) {
					return;
				}
			}
			a_files.insert_or_assign(a_id, a_path);
		}

		void LoadOverrides(RE::BSShader& a_shader, const std::filesystem::path& a_directory, bool a_legacy)
		{
			try {
				if (!std::filesystem::exists(a_directory))
					return;
				TechniqueFiles files;
				for (const auto& entry : std::filesystem::directory_iterator(a_directory)) {
					const auto filename = entry.path().filename().string();
					std::string_view idText = filename;
					if (a_legacy && idText.ends_with(".hlsl")) {
						idText.remove_suffix(5);
						idText = idText.substr(0, idText.find('_'));
					} else if (!a_legacy && idText.ends_with(".ps.hlsl")) {
						idText.remove_suffix(8);
					} else if (!a_legacy && idText.ends_with(".ps")) {
						idText.remove_suffix(3);
					} else {
						continue;
					}
					const auto id = ParseTechniqueID(idText);
					if (!id) {
						logger::warn("Ignoring shader override with invalid technique ID: {}", entry.path().string());
						continue;
					}
					if (!entry.is_regular_file())
						continue;
					SelectOverride(files, *id, entry.path());
				}
				if (files.empty())
					return;

				std::size_t successes = 0;
				std::size_t failures = 0;
				for (const auto& entry : a_shader.pixelShaders) {
					if (!entry)
						continue;
					const auto selected = files.find(entry->id);
					if (selected == files.end())
						continue;
					try {
						const auto& path = selected->second;
						winrt::com_ptr<ID3D11PixelShader> replacement;
						replacement.attach(path.extension() == L".ps" ? ShaderCompiler::RegisterPixelShader(path.native()) :
																		ShaderCompiler::CompileAndRegisterPixelShader(path.native()));
						if (!replacement) {
							++failures;
							continue;
						}
						// Transfer the new creation reference to the engine wrapper; bound D3D state retains its own references.
						auto* previous = std::exchange(entry->shader, reinterpret_cast<decltype(entry->shader)>(replacement.detach()));
						if (previous)
							previous->Release();
						++successes;
					} catch (const std::exception& error) {
						++failures;
						logger::error("Shader override {:08X} failed: {}", entry->id, error.what());
					}
				}
				logger::info("Shader overrides in {}: selected {}, replaced {}, failed {}", a_directory.string(), files.size(), successes, failures);
			} catch (const std::exception& error) {
				logger::error("Cannot load shader overrides from {}: {}", a_directory.string(), error.what());
			}
		}
	}

	void hk_LoadShaders(RE::BSShader* bsShader, std::uintptr_t)
	try {
		if (!bsShader || !bsShader->fxpFilename || bsShader->pixelShaders.empty())
			return;
		const std::string_view loaderType = bsShader->fxpFilename;
		if (loaderType.empty() || loaderType == "." || loaderType == ".." || loaderType.find_first_of("/\\:") != std::string_view::npos) {
			logger::error("Ignoring shader overrides with invalid loader name");
			return;
		}
		logger::info("BSShader::LoadShaders called on {} - ps count {}", loaderType, bsShader->pixelShaders.size());
		if (loaderType == "Lighting")
			LoadOverrides(*bsShader, L"Data/SKSE/plugins/shaders", true);
		LoadOverrides(*bsShader, std::filesystem::path(L"Data/Shaders") / loaderType, false);
	} catch (const std::exception& error) {
		logger::error("Cannot prepare shader overrides: {}", error.what());
	}
}
