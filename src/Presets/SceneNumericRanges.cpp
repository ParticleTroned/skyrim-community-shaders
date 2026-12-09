#include "SceneNumericRanges.h"
#include "SettingsDomains.h"
#include "Utils/Finite.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>

namespace Presets::SceneNumericRanges
{
	bool Normalize(std::string_view path, nlohmann::json& value)
	{
		if (!value.is_number() || path.empty() || path.front() != '/')
			return false;
		const auto separator = path.find('/', 1);
		if (separator == path.npos || Classify(path.substr(1, separator - 1), path.substr(separator)) != SettingsDomain::Appearance)
			return false;
		const auto entries = Entries();
		const auto found = std::ranges::lower_bound(entries, path, {}, &Entry::path);
		if (found == entries.end() || found->path != path)
			return false;
		const auto number = value.get<double>();
		if (!Util::IsFinite(number))
			throw std::invalid_argument("Non-finite scene value: " + std::string(path));
		if (number >= found->minimum && number <= found->maximum)
			return false;
		const auto clamped = std::clamp(number, found->minimum, found->maximum);
		// JSON integer syntax can author a float control whose nearest bound is fractional.
		if (value.is_number_unsigned() && clamped >= 0 && std::trunc(clamped) == clamped)
			value = static_cast<nlohmann::json::number_unsigned_t>(clamped);
		else if (value.is_number_integer() && std::trunc(clamped) == clamped)
			value = static_cast<nlohmann::json::number_integer_t>(clamped);
		else
			value = clamped;
		return true;
	}

	bool NormalizeLayer(nlohmann::json& layer)
	{
		std::string path;
		bool adjusted = false;
		const auto visit = [&](auto&& self, nlohmann::json& value, unsigned depth) -> void {
			if (depth > MaxSettingsDepth)
				throw std::invalid_argument("Scene settings are nested too deeply");
			if (!value.is_structured()) {
				adjusted |= Normalize(path, value);
				return;
			}
			for (auto& [key, child] : value.items()) {
				const auto size = path.size();
				path += '/';
				for (const char ch : key) {
					if (ch == '~')
						path += "~0";
					else if (ch == '/')
						path += "~1";
					else
						path += ch;
				}
				self(self, child, depth + 1);
				path.resize(size);
			}
		};
		visit(visit, layer, 0);
		return adjusted;
	}
}
