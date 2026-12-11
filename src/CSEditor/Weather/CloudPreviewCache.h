#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace CSXEditor
{
	/** Render-owned preview references, bounded by weather layers and shared by resource path. */
	template <class View, std::size_t LayerCount>
	class CloudPreviewCache
	{
	public:
		/** Retain returned views until a later ImGui frame; destroy only after draw submission. */
		template <class Normalize, class Load>
		const View* Get(std::size_t layerIndex, std::string_view path, std::uint32_t frame, Normalize&& normalize, Load&& load)
		{
			if (layerIndex >= LayerCount)
				return nullptr;
			auto& layer = layers[layerIndex];
			if (layer.initialized && layer.path == path) {
				layer.usedFrame = frame;
				return &layer.view;
			}
			// A second request cannot replace a view already referenced by this frame's draw list.
			if (layer.initialized && layer.usedFrame == frame)
				return nullptr;

			Entry next;
			next.path = path;
			next.resourcePath = std::forward<Normalize>(normalize)(path);
			if (!next.resourcePath.empty()) {
				const Entry* shared = nullptr;
				for (const auto& candidate : layers) {
					if (candidate.initialized && candidate.resourcePath == next.resourcePath) {
						shared = &candidate;
						break;
					}
				}
				// Empty views represent completed failed loads and are shared too.
				next.view = shared ? shared->view : std::forward<Load>(load)(next.resourcePath);
			}
			next.usedFrame = frame;
			next.initialized = true;
			layer = std::move(next);
			return &layer.view;
		}

	private:
		struct Entry
		{
			std::string path;
			std::string resourcePath;
			View view;
			std::uint32_t usedFrame = 0;
			bool initialized = false;
		};
		std::array<Entry, LayerCount> layers{};
	};
}
