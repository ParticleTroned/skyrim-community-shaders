#pragma once

#include "TextureData.h"
#ifdef TRACY_SUPPORT
#	include <Tracy/Tracy.hpp>
#endif
#include <algorithm>
#include <iterator>
#include <list>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <string_view>
#include <unordered_map>

namespace StreamingTextures
{
	using TexturePixels = std::shared_ptr<const DirectX::ScratchImage>;

	/** Bounded immutable restoration pixels; resource serials prevent reuse across texture reloads. */
	class RestorationCache
	{
	public:
		struct Payload
		{
			TexturePixels image;
			std::uint32_t firstMip = 0;
			std::uint64_t headerHash = 0, fileBytes = 0;
		};
		struct Snapshot
		{
			std::uint64_t limitBytes = 0, bytes = 0, entries = 0, generation = 1;
#if defined(DEVBENCH_BRIDGE_ENABLED) || defined(TRACY_SUPPORT)
			std::uint64_t hits = 0, misses = 0, evictions = 0, storeFailures = 0;
#endif
		};

		explicit RestorationCache(std::uint64_t limit = TextureStreamingPolicy::RestorationCacheBytes)
		{
			SetLimit(limit);
		}

		/** Trim cached ownership immediately; active readers retain their immutable payloads. */
		void SetLimit(std::uint64_t bytes)
		{
			std::scoped_lock lock(mutex);
			status.limitBytes = std::min(bytes, TextureStreamingPolicy::MaximumRestorationCacheMiB * TextureStreamingPolicy::MiB);
			maximumEntries = std::max<std::uint64_t>(defaultMaximumEntries,
				status.limitBytes * defaultMaximumEntries / TextureStreamingPolicy::RestorationCacheBytes);
			while (!entries.empty() && (status.bytes > status.limitBytes || entries.size() > maximumEntries)) {
#if defined(DEVBENCH_BRIDGE_ENABLED) || defined(TRACY_SUPPORT)
				++status.evictions;
#endif
				Erase(std::prev(entries.end()));
			}
		}

		[[nodiscard]] Snapshot GetStatus() const
		{
			std::scoped_lock lock(mutex);
			auto result = status;
			result.entries = entries.size();
#ifdef TRACY_SUPPORT
			TraceStatus();
#endif
			return result;
		}

		/** Returns shared immutable pixels without duplicating an active upload's memory. */
		TexturePixels Find(std::uint64_t serial, std::string_view path, const D3D11_TEXTURE2D_DESC& full, std::uint64_t generation)
		{
			auto payload = FindPayload(serial, path, full, generation, 0);
			return payload.firstMip == 0 ? std::move(payload.image) : TexturePixels{};
		}

		/** Return a valid tail for either a hit or an upgrade that reuses its lower mips. */
		Payload FindPayload(std::uint64_t serial, std::string_view path, const D3D11_TEXTURE2D_DESC& full,
			std::uint64_t generation, std::uint32_t requestedMip)
		{
			std::scoped_lock lock(mutex);
			const auto found = index.find(serial);
			if (requestedMip >= full.MipLevels || requestedMip > TextureStreamingPolicy::MaximumDrop ||
				generation != status.generation || found == index.end() || found->second->path != path ||
				!MatchesDDS(*found->second->pixels, full, found->second->firstMip)) {
#if defined(DEVBENCH_BRIDGE_ENABLED) || defined(TRACY_SUPPORT)
				++status.misses;
#endif
#ifdef TRACY_SUPPORT
				TraceStatus();
#endif
				return {};
			}
#if defined(DEVBENCH_BRIDGE_ENABLED) || defined(TRACY_SUPPORT)
			if (found->second->firstMip <= requestedMip)
				++status.hits;
			else
				++status.misses;
#endif
#ifdef TRACY_SUPPORT
			TraceStatus();
#endif
			entries.splice(entries.begin(), entries, found->second);
			const auto& entry = *found->second;
			return { entry.pixels, entry.firstMip, entry.headerHash, entry.fileBytes };
		}

		/** Stale worker generations cannot repopulate a cleared cache. */
		bool Store(std::uint64_t serial, std::string_view path, const D3D11_TEXTURE2D_DESC& full, TexturePixels pixels, std::uint64_t generation,
			std::uint32_t firstMip = 0, std::uint64_t headerHash = 0, std::uint64_t fileBytes = 0)
		{
			if (!serial || path.empty() || path.size() > 260 || !pixels || !MatchesDDS(*pixels, full, firstMip))
				return false;
			const auto bytes = pixels->GetPixelsSize();
			std::scoped_lock lock(mutex);
			if (generation != status.generation || !bytes || bytes > status.limitBytes)
				return false;
			try {
				if (const auto found = index.find(serial); found != index.end()) {
					if (found->second->path == path && found->second->firstMip <= firstMip &&
						found->second->headerHash == headerHash && found->second->fileBytes == fileBytes &&
						MatchesDDS(*found->second->pixels, full, found->second->firstMip)) {
						entries.splice(entries.begin(), entries, found->second);
						return true;
					}
					Erase(found->second);
				}
				while (!entries.empty() && (status.bytes > status.limitBytes - bytes || entries.size() >= maximumEntries)) {
#if defined(DEVBENCH_BRIDGE_ENABLED) || defined(TRACY_SUPPORT)
					++status.evictions;
#endif
					Erase(std::prev(entries.end()));
				}
				entries.push_front({ serial, std::string(path), std::move(pixels), firstMip, headerHash, fileBytes });
				try {
					index.emplace(serial, entries.begin());
				} catch (...) {
					entries.pop_front();
					throw;
				}
				status.bytes += bytes;
#ifdef TRACY_SUPPORT
				TraceStatus();
#endif
				return true;
			} catch (const std::bad_alloc&) {
#if defined(DEVBENCH_BRIDGE_ENABLED) || defined(TRACY_SUPPORT)
				++status.storeFailures;
#endif
				ClearUnlocked();
				return false;
			}
		}

		/** Discard a changed source without affecting newer generations or pinned owners. */
		void Invalidate(std::uint64_t serial, std::uint64_t generation)
		{
			std::scoped_lock lock(mutex);
			if (generation != status.generation)
				return;
			if (const auto found = index.find(serial); found != index.end())
				Erase(found->second);
#ifdef TRACY_SUPPORT
			TraceStatus();
#endif
		}

		/** Invalidate in-flight stores while releasing retained CPU pixels. */
		void Clear(bool onlyIfPopulated = false)
		{
			std::scoped_lock lock(mutex);
			if (onlyIfPopulated && entries.empty())
				return;
			ClearUnlocked();
		}

	private:
		struct Entry
		{
			std::uint64_t serial;
			std::string path;
			TexturePixels pixels;
			std::uint32_t firstMip;
			std::uint64_t headerHash, fileBytes;
		};
		using Entries = std::list<Entry>;
		static constexpr std::size_t defaultMaximumEntries = 1024;
		std::size_t maximumEntries = defaultMaximumEntries;
		mutable std::mutex mutex;
		Snapshot status;
		Entries entries;
		std::unordered_map<std::uint64_t, Entries::iterator> index;

#ifdef TRACY_SUPPORT
		void TraceStatus() const
		{
			TracyPlot("TextureStreaming::CacheBytes", static_cast<std::int64_t>(status.bytes));
			TracyPlot("TextureStreaming::CacheEntries", static_cast<std::int64_t>(entries.size()));
			TracyPlot("TextureStreaming::CacheHits", static_cast<std::int64_t>(status.hits));
			TracyPlot("TextureStreaming::CacheMisses", static_cast<std::int64_t>(status.misses));
			TracyPlot("TextureStreaming::CacheEvictions", static_cast<std::int64_t>(status.evictions));
			TracyPlot("TextureStreaming::CacheStoreFailures", static_cast<std::int64_t>(status.storeFailures));
		}
#endif

		void ClearUnlocked()
		{
			++status.generation;
			entries.clear();
			index.clear();
			status.bytes = 0;
#ifdef TRACY_SUPPORT
			TraceStatus();
#endif
		}

		void Erase(Entries::iterator entry)
		{
			status.bytes -= entry->pixels->GetPixelsSize();
			index.erase(entry->serial);
			entries.erase(entry);
		}
	};
}
