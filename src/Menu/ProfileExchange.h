#pragma once

#include "AdaptiveBalancePresets.h"
#include <functional>

namespace MenuUI
{
	struct ProfileExchangeState
	{
		int mode = 0;
		std::string name;
		std::string nameDraft;
		std::string folderError;
		bool upperCase = false;
		bool includeVisuals = true, includeInterface = false;
		std::filesystem::path source;
		AdaptiveBalancePresets::ExportFolder importPicker, exportPicker;
	};
	/** Transfer selected settings or a performance profile; callbacks own validation and mutation. */
	void DrawProfileExchange(ProfileExchangeState& state, const char* name, const std::filesystem::path& root,
		bool acceptsPacks, const char* blocked,
		const std::function<void(const std::filesystem::path&, const std::string&)>& importProfile,
		const std::function<void(const std::filesystem::path&, const std::string&)>& exportProfile,
		const std::filesystem::path& exportRoot = {});
}
