#pragma once

#include <filesystem>

namespace Util
{
	enum class ReportKind
	{
		Stutter,
		Tuning
	};
	/** Keep diagnostic exports under the configured SKSE log directory. */
	inline std::filesystem::path ReportDirectory(const std::filesystem::path& logDirectory, ReportKind kind)
	{
		return logDirectory / "CSX" / (kind == ReportKind::Stutter ? "Stutter" : "Tuning");
	}
}
