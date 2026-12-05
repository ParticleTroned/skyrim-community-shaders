#include "CSEditor/Weather/CloudPreviewCache.h"

#include <algorithm>
#include <cctype>
#include <iostream>
#include <memory>
#include <stdexcept>

void Require(bool condition, const char* message)
{
	if (!condition)
		throw std::runtime_error(message);
}

struct Texture
{
	static inline unsigned live = 0;
	Texture() { ++live; }
	~Texture() { --live; }
};
using View = std::shared_ptr<Texture>;
using Cache = CSXEditor::CloudPreviewCache<View, 32>;

int main()
try {
	unsigned loads = 0, normalizations = 0;
	auto normalize = [&](std::string_view path) {
		++normalizations;
		if (path.empty() || path == "invalid")
			return std::string{};
		std::string result(path);
		std::ranges::transform(result, result.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		std::replace(result.begin(), result.end(), '/', '\\');
		return result;
	};
	auto load = [&](const std::string& path) -> View {
		++loads;
		if (path == "missing")
			return {};
		if (path == "throws")
			throw std::runtime_error("load failed");
		return std::make_shared<Texture>();
	};
	{
		Cache cache;
		Require(!cache.Get(32, "a", 0, normalize, load) && !cache.Get(std::size_t(-1), "a", 0, normalize, load), "Invalid layers must not load");
		Require(loads == 0 && normalizations == 0, "Bounds rejection precedes all work");
		const auto* first = cache.Get(0, "Cloud/A.dds", 0, normalize, load);
		auto* raw = first->get();
		std::weak_ptr<Texture> original = *first;
		Require(raw && loads == 1, "First preview must load");
		Require(!cache.Get(0, "b", 0, normalize, load), "Mid-frame replacement must defer instead of freeing a submitted view");
		Require(!original.expired() && loads == 1, "Submitted view must remain owned for the frame");
		Require(cache.Get(1, "cloud\\a.dds", 0, normalize, load)->get() == raw && loads == 1, "Canonical aliases must share one texture");
		cache.Get(0, "b", 1, normalize, load);
		Require(!original.expired(), "Other layers retain shared views after a path change");
		cache.Get(1, "c", 1, normalize, load);
		Require(original.expired(), "Unused historical paths must release after prior frame submission");
		const auto workBefore = std::pair{ loads, normalizations };
		for (std::uint32_t frame = 2; frame < 5402; ++frame)
			cache.Get(0, "b", frame, normalize, load);
		Require(std::pair{ loads, normalizations } == workBefore, "Warm paths must neither normalize nor load again");
		const auto failuresBefore = loads;
		for (std::uint32_t frame = 5402; frame < 10802; ++frame)
			Require(!*cache.Get(2, "missing", frame, normalize, load), "Missing preview must remain empty");
		Require(!*cache.Get(3, "MISSING", 10802, normalize, load) && loads == failuresBefore + 1, "Failures are cached and shared by normalized path");
		Require(!*cache.Get(4, "invalid", 10802, normalize, load) && loads == failuresBefore + 1, "Invalid paths never reach the loader");
		const auto old = cache.Get(0, "b", 10802, normalize, load)->get();
		bool propagated = false;
		try {
			cache.Get(0, "throws", 10803, normalize, load);
		} catch (const std::runtime_error&) {
			propagated = true;
		}
		Require(propagated && cache.Get(0, "b", 10803, normalize, load)->get() == old, "Exceptions preserve the prior owned entry and propagate");
		for (std::uint32_t index = 0; index < 256; ++index) {
			cache.Get(index % 32, std::to_string(index), 11000 + index, normalize, load);
			Require(Texture::live <= 32, "Edited-path history must remain bounded by layer count");
		}
		cache.Get(0, "wrap", UINT32_MAX, normalize, load);
		Require(cache.Get(0, "after-wrap", 0, normalize, load), "Frame wrap must allow next-frame replacement");
	}
	Require(Texture::live == 0, "Render-boundary cache destruction must release all views");
	{
		Cache reopened;
		const auto previous = loads;
		reopened.Get(0, "missing", 0, normalize, load);
		Require(loads == previous + 1, "Reopening must retry previously failed resources");
	}
	std::cout << "Cloud preview cache contracts passed\n";
	return 0;
} catch (const std::exception& error) {
	std::cerr << error.what() << '\n';
	return 1;
}
