#pragma once

#include <exception>
#include <string>
#include <string_view>
#include <utility>

namespace UpscalingDetail
{
	void LogWarnOnce(bool& logged, std::string_view message);

	void LogWarnOnce(bool& logged, std::string_view message, const std::exception& e);

	template <class... Args>
	void LogWarnOnceFmt(bool& logged, const char* format, Args&&... args)
	{
		if (logged)
			return;

		try {
			logger::warn(fmt::runtime(format), std::forward<Args>(args)...);
		} catch (...) {
			try {
				logger::warn("{}", format);
			} catch (...) {
				// Do not rethrow from logging paths.
			}
		}
		logged = true;
	}
}
