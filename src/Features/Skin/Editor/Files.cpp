#include "Files.h"

#include "../Runtime/Textures.h"
#include "Utils/FileSystem.h"

#include <commdlg.h>
#include <cwctype>
#include <fstream>
#include <mutex>
#include <set>
#include <shlobj.h>

namespace SkinEditor
{
	namespace
	{
		constexpr size_t MaxBytes = 64 * 1024 * 1024;

		std::string ResourcePath(const std::string& a_path)
		{
			std::string path = a_path;
			std::replace(path.begin(), path.end(), '/', '\\');
			if (path.size() >= 5 && _strnicmp(path.c_str(), "data\\", 5) == 0)
				path.erase(0, 5);
			if (path.empty() || path.size() > 1024 || path.front() == '\\' || path.find(':') != std::string::npos || path.find("..") != std::string::npos || path.find("\\\\") != std::string::npos || path.find_first_of("<>\"|?*") != std::string::npos || std::any_of(path.begin(), path.end(), [](unsigned char c) { return c < 32; }))
				throw std::runtime_error("Invalid game resource path");
			return path;
		}
		std::string OutputKey(const std::string& a_resource)
		{
			auto key = ResourcePath(a_resource);
			std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return key;
		}
		std::mutex outputMutex;
		std::unordered_map<std::string, std::filesystem::path> outputs;
	}

	std::optional<std::filesystem::path> SessionOutput(const std::string& a_resource)
	{
		std::lock_guard lock(outputMutex);
		const auto found = outputs.find(OutputKey(a_resource));
		return found == outputs.end() ? std::nullopt : std::optional(found->second);
	}

	void RememberOutput(const std::string& a_resource, const std::filesystem::path& a_file)
	{
		std::lock_guard lock(outputMutex);
		outputs[OutputKey(a_resource)] = std::filesystem::absolute(a_file);
	}

	void ForgetOutputs()
	{
		std::lock_guard lock(outputMutex);
		outputs.clear();
	}

	std::string UTF8(const std::filesystem::path& a_path)
	{
		return Util::PathHelpers::ToUtf8(a_path);
	}

	uint64_t Fingerprint(std::span<const uint8_t> a_bytes)
	{
		uint64_t value = 14695981039346656037ULL;
		for (auto byte : a_bytes)
			value = (value ^ byte) * 1099511628211ULL;
		return value;
	}

	std::optional<Bytes> FindResource(const std::string& a_path, size_t a_maxBytes)
	{
		// Session replacements take precedence even while virtual Data still exposes an older file.
		if (const auto file = SessionOutput(a_path); file && std::filesystem::exists(*file))
			return ReadResource(UTF8(*file), a_maxBytes);
		RE::BSResourceNiBinaryStream input(ResourcePath(a_path));
		if (!input.good() || !input.stream)
			return std::nullopt;
		if (input.stream->totalSize > std::min(a_maxBytes, MaxBytes))
			throw std::runtime_error("Cannot read asset or asset exceeds the read budget: " + a_path);
		Bytes bytes(input.stream->totalSize);
		if (!input.read(reinterpret_cast<char*>(bytes.data()), static_cast<uint32_t>(bytes.size())))
			throw std::runtime_error("Could not read the complete game resource: " + a_path);
		return bytes;
	}

	Bytes ReadResource(const std::string& a_path, size_t a_maxBytes)
	{
		const auto path = std::filesystem::u8path(a_path);
		if (path.is_absolute() || std::filesystem::is_regular_file(path)) {
			std::ifstream input(path, std::ios::binary | std::ios::ate);
			const auto size = input.tellg();
			if (!input || size < 0 || size > static_cast<std::streamoff>(std::min(a_maxBytes, MaxBytes)))
				throw std::runtime_error("Cannot read asset or asset exceeds the read budget: " + a_path);
			Bytes bytes(static_cast<size_t>(size));
			input.seekg(0);
			if (!input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size)))
				throw std::runtime_error("Could not read the complete asset: " + a_path);
			return bytes;
		}
		if (auto bytes = FindResource(a_path, a_maxBytes))
			return std::move(*bytes);
		throw std::runtime_error("Game resource is unavailable: " + a_path);
	}

	bool IsLooseResource(const std::string& a_path)
	{
		// Relative to the working directory, as elsewhere in this project, so that files which only exist
		// in a mod manager's virtual Data folder resolve.
		std::error_code error;
		return std::filesystem::exists(std::filesystem::path("Data") / std::filesystem::u8path(ResourcePath(a_path)), error);
	}

	SkinMaterials::Fingerprint ResourceFingerprint(const std::string& a_path)
	{
		const auto bytes = ReadResource(a_path);
		return { bytes.size(), Fingerprint(bytes) };
	}

	std::optional<std::filesystem::path> ChooseFolder()
	{
		std::array<wchar_t, MAX_PATH> buffer{};
		const auto title = winrt::to_hstring("Choose the mod folder that contains (or will contain) textures");
		BROWSEINFOW dialog{};
		dialog.hwndOwner = GetActiveWindow();
		dialog.pszDisplayName = buffer.data();
		dialog.lpszTitle = title.c_str();
		dialog.ulFlags = BIF_RETURNONLYFSDIRS | BIF_EDITBOX;
		const auto item = SHBrowseForFolderW(&dialog);
		if (!item)
			return std::nullopt;
		const bool resolved = SHGetPathFromIDListW(item, buffer.data()) != FALSE;
		CoTaskMemFree(item);
		if (!resolved)
			throw std::runtime_error("Choose an ordinary file system folder.");
		return std::filesystem::path(buffer.data());
	}

	std::optional<std::filesystem::path> ChooseFile(bool a_save, FileFilter a_filter, const wchar_t* a_extension, const std::filesystem::path& a_initial)
	{
		const char* label;
		const wchar_t* pattern;
		switch (a_filter) {
		case ImageFilter:
			label = "Texture images";
			pattern = L"*.dds;*.png;*.tga;*.tif;*.tiff;*.bmp";
			break;
		default:
			label = "Skin character file";
			pattern = L"*.json";
			break;
		}
		std::wstring filter = winrt::to_hstring(label).c_str();
		filter.push_back(L'\0');
		filter.append(pattern);
		filter.append(2, L'\0');
		std::array<wchar_t, 32768> buffer{};
		const auto initial = a_initial.wstring();
		if (initial.size() >= buffer.size())
			throw std::runtime_error("File path is too long");
		std::copy(initial.begin(), initial.end(), buffer.begin());
		OPENFILENAMEW dialog{};
		dialog.lStructSize = sizeof(dialog);
		dialog.hwndOwner = GetActiveWindow();
		dialog.lpstrFilter = filter.c_str();
		dialog.lpstrFile = buffer.data();
		dialog.nMaxFile = static_cast<DWORD>(buffer.size());
		dialog.lpstrDefExt = a_extension;
		dialog.Flags = OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST | (a_save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
		if (a_save ? GetSaveFileNameW(&dialog) : GetOpenFileNameW(&dialog))
			return std::filesystem::path(buffer.data());
		if (const auto error = CommDlgExtendedError())
			throw std::runtime_error(std::format("File dialog failed ({:08X})", error));
		return std::nullopt;
	}

	void Publish(std::span<const Output> a_outputs, bool a_keepBackups)
	{
		if (a_outputs.size() != 1)
			throw std::runtime_error("Publish one complete skin asset at a time");
		const auto& output = a_outputs.front();
		if (output.bytes.size() > MaxBytes)
			throw std::runtime_error("Output exceeds 64 MiB");
		const auto path = std::filesystem::absolute(output.path);
		std::filesystem::create_directories(path.parent_path());
		if (a_keepBackups && std::filesystem::exists(path)) {
			const auto backup = path.wstring() + L".cs-skin." + std::to_wstring(GetTickCount64()) + L".bak";
			std::filesystem::copy_file(path, backup);
		}
		std::string error;
		const std::string_view bytes(reinterpret_cast<const char*>(output.bytes.data()), output.bytes.size());
		if (!Util::FileHelpers::WriteTextFileAtomic(path, bytes, error, false))
			throw std::runtime_error(error);
	}

	void PublishResource(const std::filesystem::path& a_root, const std::string& a_resource, Bytes a_bytes)
	{
		const auto root = std::filesystem::weakly_canonical(std::filesystem::absolute(a_root));
		const auto file = std::filesystem::weakly_canonical(root / std::filesystem::u8path(ResourcePath(a_resource)));
		const auto relative = file.lexically_relative(root);
		if (relative.empty() || relative.is_absolute() || *relative.begin() == "..")
			throw std::runtime_error("Output escapes the selected folder");
		const Output output{ file, std::move(a_bytes) };
		Publish(std::span(&output, 1), false);
		RememberOutput(a_resource, file);
	}
}
