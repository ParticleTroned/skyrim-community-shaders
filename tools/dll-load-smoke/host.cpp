#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace
{
	// SKSEVR 2.0.12 passes this ABI before plugin services are available.
	struct QueryInterface
	{
		std::uint32_t skseVersion = 0x020000C0;
		std::uint32_t runtimeVersion = 0x010400F1;
		std::uint32_t editorVersion = 0;
		std::uint32_t isEditor = 0;
		void* callbacks[4]{};
	};
	struct PluginInfo
	{
		std::uint32_t infoVersion;
		const char* name;
		std::uint32_t version;
	};
	static_assert(sizeof(QueryInterface) == 48 && sizeof(PluginInfo) == 24);
	using Query = bool (*)(const QueryInterface*, PluginInfo*);

	bool CheckQuery(HMODULE module)
	{
		const auto query = std::bit_cast<Query>(GetProcAddress(module, "SKSEPlugin_Query"));
		if (!query) {
			std::fputs("Missing SKSEPlugin_Query\n", stderr);
			return false;
		}

		QueryInterface skse;
		PluginInfo info{};
		skse.isEditor = 1;
		if (query(&skse, &info) || info.infoVersion || info.name || info.version) {
			std::fputs("Editor query accepted or wrote plugin metadata\n", stderr);
			return false;
		}
		skse.isEditor = 0;
		if (!query(&skse, &info) || info.infoVersion != 1 || !info.name ||
			std::strcmp(info.name, "CommunityShaders") != 0 || !info.version) {
			std::fprintf(stderr, "Invalid plugin response for SKSEVR runtime %08X\n", skse.runtimeVersion);
			return false;
		}
		return true;
	}
}

int wmain(int argc, wchar_t** argv)
{
	if (argc != 2)
		return 2;

	SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
	const HMODULE module = LoadLibraryExW(argv[1], nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
	if (!module) {
		std::fprintf(stderr, "DLL load failed with error %lu\n", GetLastError());
		return 1;
	}
	const bool accepted = CheckQuery(module);
	if (!FreeLibrary(module)) {
		std::fprintf(stderr, "DLL unload failed with error %lu\n", GetLastError());
		return 1;
	}
	if (!accepted)
		return 1;

	if (std::puts("CSX_DLL_LOAD_OK") == EOF || std::fflush(stdout) != 0) {
		std::fputs("Could not write the DLL query result\n", stderr);
		return 1;
	}
	return 0;
}
