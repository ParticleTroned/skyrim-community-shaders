#ifndef CSX_UV_GRADIENTS_HLSLI
#define CSX_UV_GRADIENTS_HLSLI

namespace UVGradients
{
	struct Basis
	{
		float2 Dx;
		float2 Dy;
		float Scale;
		float Determinant;
		bool Stable;
	};

	/// Normalize UV derivatives evaluated before divergent flow and reject unstable bases.
	Basis GetBasis(float2 uvDx, float2 uvDy)
	{
		Basis basis = (Basis)0;
		basis.Scale = max(max(abs(uvDx.x), abs(uvDx.y)), max(abs(uvDy.x), abs(uvDy.y)));
		if (basis.Scale > 0.0 && isfinite(basis.Scale)) {
			basis.Dx = uvDx / basis.Scale;
			basis.Dy = uvDy / basis.Scale;
			basis.Determinant = basis.Dx.x * basis.Dy.y - basis.Dx.y * basis.Dy.x;
			// Nearly parallel UV gradients cannot define a stable screen-space offset.
			basis.Stable = basis.Determinant * basis.Determinant > 1e-10 * dot(basis.Dx, basis.Dx) * dot(basis.Dy, basis.Dy);
		}
		return basis;
	}

	/// Map a UV offset to render pixels; callers validate the result in their target space.
	bool TryGetScreenOffset(float2 uvOffset, float2 uvDx, float2 uvDy, out float2 screenOffset)
	{
		screenOffset = 0.0;
		Basis basis = GetBasis(uvDx, uvDy);
		if (basis.Stable) {
			float2 delta = uvOffset / basis.Scale;
			screenOffset = float2(delta.x * basis.Dy.y - delta.y * basis.Dy.x, delta.y * basis.Dx.x - delta.x * basis.Dx.y) / basis.Determinant;
		}
		return basis.Stable;
	}
}

#endif
