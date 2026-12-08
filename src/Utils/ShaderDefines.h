#pragma once

#include "ContentHash.h"

#include <d3dcommon.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace Util::ShaderDefines
{
	inline constexpr std::size_t kGeneratedCapacity = 128;
	using GeneratedArray = std::array<D3D_SHADER_MACRO, kGeneratedCapacity>;

	/** @brief Rejects incomplete macro construction before cache identity or compilation. */
	class BuildError : public std::runtime_error
	{
	public:
		using std::runtime_error::runtime_error;
	};

	/** @brief Measures native output within its supplied storage, requiring a terminator. */
	inline std::size_t TerminatedCount(std::span<const D3D_SHADER_MACRO> a_defines)
	{
		const auto end = std::ranges::find_if(a_defines, [](const auto& macro) { return !macro.Name; });
		if (end == a_defines.end())
			throw BuildError("Shader macros are not terminated");
		return static_cast<std::size_t>(end - a_defines.begin());
	}

	/** @brief Appends borrowed macros within fixed storage; Finish publishes their terminator. */
	class Writer
	{
	public:
		explicit Writer(std::span<D3D_SHADER_MACRO> a_defines, std::size_t a_count = 0) :
			defines(a_defines), count(a_count)
		{
			if (count >= defines.size())
				throw BuildError("Shader macros have no terminator space");
		}

		/** @brief Appends without consuming the final terminator slot or changing macro ownership. */
		void Append(const char* a_name, const char* a_definition = nullptr)
		{
			if (!a_name)
				throw BuildError("Shader macro name is null");
			if (count >= defines.size() - 1)
				throw BuildError("Shader macro capacity exceeded");
			defines[count++] = { a_name, a_definition };
		}

		/** @brief Returns the populated prefix, excluding uninitialized or unused tail entries. */
		std::span<const D3D_SHADER_MACRO> Written() const { return defines.first(count); }

		/** @brief Terminates a complete list and returns its macro count. */
		std::size_t Finish()
		{
			defines[count] = { nullptr, nullptr };
			return count;
		}

	private:
		std::span<D3D_SHADER_MACRO> defines;
		std::size_t count;
	};

	/** @brief Checks the exact combined storage count, including its terminator, without overflow. */
	inline std::size_t CombinedCount(std::size_t a_prefix, std::size_t a_users, std::size_t a_generated, std::size_t a_maximum)
	{
		if (a_generated >= a_maximum || a_prefix > a_maximum - 1 - a_generated ||
			a_users > a_maximum - 1 - a_generated - a_prefix)
			throw BuildError("Combined shader macro capacity exceeded");
		return a_prefix + a_users + a_generated + 1;
	}

	namespace detail
	{
		template <typename Range>
		auto Canonicalize(Range& a_defines)
		{
			const auto end = std::ranges::find_if(a_defines, [](const auto& define) { return !define.Name; });
			std::stable_sort(a_defines.begin(), end, [](const auto& left, const auto& right) {
				return std::strcmp(left.Name, right.Name) < 0;
			});
			// Conflicting values retain compiler order; identical neighbors are redundant.
			return std::unique(a_defines.begin(), end, [](const auto& left, const auto& right) {
				return std::strcmp(left.Name, right.Name) == 0 &&
				       std::strcmp(left.Definition ? left.Definition : "", right.Definition ? right.Definition : "") == 0;
			});
		}
		/** Encode boundaries so macro values cannot alias another macro list. */
		template <typename Range>
		std::string SerializeOwned(Range defines)
		{
			const auto end = Canonicalize(defines);
			std::string result;
			for (auto define = defines.begin(); define != end; ++define) {
				for (std::string_view text : { std::string_view(define->Name), std::string_view(define->Definition ? define->Definition : "") }) {
					result += std::to_string(text.size());
					result += ':';
					result += text;
				}
			}
			return result;
		}
	}

	/** Serialize diagnostic text without changing the compiler's captured input. */
	template <typename Range>
	inline std::string MergeDefinesString(Range a_defines, bool a_sort = false)
	{
		const auto end = a_sort ? detail::Canonicalize(a_defines) :
		                          std::ranges::find_if(a_defines, [](const auto& define) { return !define.Name; });
		std::string result;
		for (auto define = a_defines.begin(); define != end; ++define) {
			result += define->Name;
			if (define->Definition && !std::string_view(define->Definition).empty()) {
				result += '=';
				result += define->Definition;
			}
			result += ' ';
		}
		return result;
	}

	/** Return an unambiguous identity without mutating the compiler's macros. */
	template <size_t Size>
	inline std::string Serialize(const std::array<D3D_SHADER_MACRO, Size>& a_defines)
	{
		return detail::SerializeOwned(a_defines);
	}

	/** Return an unambiguous identity for a dynamically sized macro list. */
	inline std::string Serialize(std::span<const D3D_SHADER_MACRO> a_defines)
	{
		return detail::SerializeOwned(std::vector<D3D_SHADER_MACRO>(a_defines.begin(), a_defines.end()));
	}

	/** Bind cache validity to the actual stage, feature and descriptor macros. */
	inline ContentHash::Hash128 CompileStateDigest(
		const ContentHash::Hash128& a_globalDigest,
		std::span<const D3D_SHADER_MACRO> a_defines)
	{
		return ContentHash::CombineHashes(a_globalDigest, ContentHash::HashString(Serialize(a_defines)));
	}
}
