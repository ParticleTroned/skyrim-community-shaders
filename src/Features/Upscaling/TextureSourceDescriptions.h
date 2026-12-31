#pragma once

#include <cstdint>
#include <d3d11.h>
#include <winrt/base.h>

namespace UpscalingTextures
{
	/// Both subresource-zero copies must fit before either changes the combined target.
	[[nodiscard]] inline bool CanCopyStereoPair(const D3D11_TEXTURE2D_DESC& destination,
		const D3D11_TEXTURE2D_DESC& left, const D3D11_TEXTURE2D_DESC& right,
		std::uint32_t eyeWidth, std::uint32_t eyeHeight) noexcept
	{
		const auto coversEye = [&](const D3D11_TEXTURE2D_DESC& source) {
			return source.Width >= eyeWidth && source.Height >= eyeHeight &&
			       source.Format == destination.Format && source.SampleDesc.Count == 1;
		};
		return eyeWidth && eyeHeight && eyeWidth <= destination.Width / 2 && eyeHeight <= destination.Height &&
		       destination.SampleDesc.Count == 1 && destination.Format != DXGI_FORMAT_UNKNOWN &&
		       coversEye(left) && coversEye(right);
	}

	/** Operation-local immutable geometry; the COM reference keeps its exact source alive. */
	class TextureSourceDescription
	{
	public:
		/** Captures or reuses the exact owned source; failure clears the description. */
		[[nodiscard]] bool Capture(ID3D11Resource* a_source);
		/** Reuse requires the exact captured interface and its retained texture owner. */
		[[nodiscard]] bool Matches(ID3D11Resource* a_source) const
		{
			return texture_ && source_ == a_source;
		}
		/** Returns immutable captured geometry, or an empty description after failure. */
		[[nodiscard]] const D3D11_TEXTURE2D_DESC& Desc() const { return desc_; }

	private:
		winrt::com_ptr<ID3D11Texture2D> texture_;
		ID3D11Resource* source_ = nullptr;
		D3D11_TEXTURE2D_DESC desc_{};
	};

	/** Source geometry only; callers must still validate the current vendor contract and destinations. */
	struct VRInputSourceDescriptions
	{
		TextureSourceDescription color, motion, reactive, transparency;

		/** Retains all four sources as one group; failed recapture clears the entire group. */
		[[nodiscard]] bool Capture(ID3D11Resource* a_color, ID3D11Resource* a_motion,
			ID3D11Resource* a_reactive, ID3D11Resource* a_transparency);
		[[nodiscard]] bool Matches(ID3D11Resource* a_color, ID3D11Resource* a_motion,
			ID3D11Resource* a_reactive, ID3D11Resource* a_transparency) const
		{
			return color.Matches(a_color) && motion.Matches(a_motion) &&
			       reactive.Matches(a_reactive) && transparency.Matches(a_transparency);
		}
	};
}
