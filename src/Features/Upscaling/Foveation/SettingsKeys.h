#pragma once

#include <array>
#include <string_view>

namespace UpscalingFoveation
{
	/** The fitted mask and its confirmation metadata must move together between settings layers. */
	inline constexpr std::array<std::string_view, 18> kSettingsKeys{
		"foveatedVendorDispatch",
		"foveatedOuterBlendFeather",
		"foveatedDisableOuterFeather",
		"foveatedCenterArea",
		"foveatedCenterHorizontalScale",
		"foveatedBlendCurveEnabled",
		"foveatedBlendFalloff",
		"foveatedLeftEyeMaskOffsetX",
		"foveatedLeftEyeMaskOffsetY",
		"foveatedRightEyeMaskOffsetX",
		"foveatedRightEyeMaskOffsetY",
		"periphery_taa_center_area",
		"foveatedMaskSetup",
		"foveatedCalibrationReference",
		"foveatedAutomaticMaskScaling",
		"periphery_taa_enable",
		"periphery_taa_outer_scale",
		"periphery_taa_center_blend_feather"
	};
}
