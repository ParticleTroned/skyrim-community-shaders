#pragma once

namespace ScreenSpaceGIFoveation
{
	/** Why the fitted-mask AO route cannot preserve the selected processing. */
	enum class BlockReason
	{
		None,
		NotVR,
		FeatureInactive,
		OCUSelected,
		GIRequested,
		TemporalDenoiser,
		ReducedResolution,
		StereoSync,
		SharedMaskInactive
	};

	/** Stable status tokens for automation; None does not imply a selected request. */
	constexpr const char* GetBlockReasonName(BlockReason a_reason)
	{
		switch (a_reason) {
		case BlockReason::None: return "none";
		case BlockReason::NotVR: return "not_vr";
		case BlockReason::FeatureInactive: return "feature_inactive";
		case BlockReason::OCUSelected: return "ocu_selected";
		case BlockReason::GIRequested: return "gi_requested";
		case BlockReason::TemporalDenoiser: return "temporal_denoiser";
		case BlockReason::ReducedResolution: return "reduced_resolution";
		case BlockReason::StereoSync: return "stereo_sync";
		case BlockReason::SharedMaskInactive: return "shared_mask_inactive";
		}
		return "unknown";
	}

	/** Separates the saved preference from current route eligibility. */
	struct Status
	{
		bool requested = false;
		BlockReason blockReason = BlockReason::None;

		constexpr bool IsAvailable() const { return blockReason == BlockReason::None; }
		constexpr bool IsActive() const { return requested && IsAvailable(); }
		constexpr bool NeedsSharedMask() const
		{
			return requested && (IsAvailable() || blockReason == BlockReason::SharedMaskInactive);
		}

		constexpr const char* GetDescription() const
		{
			if (!requested)
				return "SSGI FOV not selected.";
			switch (blockReason) {
			case BlockReason::None: return "SSGI FOV active: fitted-mask AO.";
			case BlockReason::NotVR: return "SSGI FOV is available only in VR.";
			case BlockReason::FeatureInactive: return "SSGI FOV requires enabled Screen Space GI.";
			case BlockReason::OCUSelected: return "OCU peripheral sampling selected; shared-mask AO bypassed.";
			case BlockReason::GIRequested: return "Regular SSGI selected to preserve GI.";
			case BlockReason::TemporalDenoiser: return "Regular SSGI selected to preserve temporal denoising.";
			case BlockReason::ReducedResolution: return "Regular SSGI selected to preserve the chosen resolution.";
			case BlockReason::StereoSync: return "Regular SSGI selected to preserve stereo processing.";
			case BlockReason::SharedMaskInactive: return "SSGI FOV needs an active shared mask.";
			}
			return "Regular SSGI selected.";
		}
	};

	/** The masked route supports full-resolution AO without temporal or stereo history. */
	template <class Settings>
	constexpr Status Resolve(const Settings& a_settings, bool a_isVR, bool a_sharedMaskActive, bool a_featureActive = true)
	{
		const auto result = [&](BlockReason a_reason) { return Status{ a_settings.EnableFoveated, a_reason }; };
		if (!a_isVR)
			return result(BlockReason::NotVR);
		if (!a_featureActive)
			return result(BlockReason::FeatureInactive);
		if (a_settings.ExperimentalOCUEffectFoveation)
			return result(BlockReason::OCUSelected);
		// A pending GI resource restart must not silently select AO-only coverage.
		if (a_settings.EnableGI)
			return result(BlockReason::GIRequested);
		if (a_settings.EnableTemporalDenoiser)
			return result(BlockReason::TemporalDenoiser);
		if (a_settings.ResolutionMode != 0)
			return result(BlockReason::ReducedResolution);
		if (a_settings.EnableStereoSync)
			return result(BlockReason::StereoSync);
		if (!a_sharedMaskActive)
			return result(BlockReason::SharedMaskInactive);
		return result(BlockReason::None);
	}
}
