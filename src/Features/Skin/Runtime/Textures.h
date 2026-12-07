#pragma once

namespace SkinTextures
{
	struct Resource
	{
		winrt::com_ptr<ID3D11ShaderResourceView> view;
		uint64_t fingerprint = 0;
		bool reconstructNormal = false;
		bool grayscale = false;
		size_t bytes = 0;
		std::string error;
	};
	Resource Load(const std::string& a_path);
	/// Decodes and validates a DDS once, returning its source format (UNKNOWN for an empty path).
	DXGI_FORMAT Validate(const std::string& a_path);
}
