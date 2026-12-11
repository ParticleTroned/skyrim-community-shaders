#include <array>
#include <cmath>
#include <iostream>
#include <memory>
#include <stdexcept>

struct Vector
{
	float x = 0, y = 0, z = 0, w = 0;
	void operator*=(float scale)
	{
		x *= scale;
		y *= scale;
		z *= scale;
		w *= scale;
	}
	void Normalize() { *this *= 1.0f / std::sqrt(x * x + y * y + z * z + w * w); }
	bool operator==(const Vector&) const = default;
};
namespace RE
{
	struct NiLight
	{
		virtual ~NiLight() = default;
	};
	struct NiDirectionalLight : NiLight
	{
		struct Runtime
		{
			struct
			{
				float red = 1, green = 2, blue = 3;
			} diffuse;
			float fade = 0.5f;
		} runtime;
		Vector direction{ 0, 3, 4, 0 };
		auto& GetLightRuntimeData() { return runtime; }
		const auto& GetWorldDirection() { return direction; }
	};
	struct ImageSpaceManager
	{
		struct Data
		{
			struct
			{
				struct
				{
					float sunlightScale = 4;
				} hdr;
			} baseData;
		} data;
		static inline ImageSpaceManager* instance = nullptr;
		static auto* GetSingleton() { return instance; }
		const auto& GetImageSpaceData() const { return data; }
	};
}
template <class T>
T skyrim_cast(RE::NiLight* light)
{
	return dynamic_cast<T>(light);
}
struct Sun
{
	std::shared_ptr<RE::NiLight> light;
};
struct Node
{
	struct Runtime
	{
		Sun* sunLight = nullptr;
	} runtime;
	const auto& GetRuntimeData() const { return runtime; }
};
struct Manager
{
	std::array<Node*, 1> shadowSceneNode{};
};
struct Shared
{
	Vector DirLightColor, DirLightDirection;
};

Shared Update(const Manager* shaderManager)
{
	Shared data{};
#include "shared_sun_under_test.h"
	return data;
}

int main()
try {
	Manager manager;
	Node node;
	Sun sun;
	RE::ImageSpaceManager imageSpace;
	auto requireDark = [&] {
		const auto data = Update(&manager);
		if (data.DirLightColor != Vector{} || data.DirLightDirection != Vector{ 0, 0, 1, 0 })
			throw std::runtime_error("Missing sun must be dark with a finite nonzero direction");
	};
	requireDark();
	manager.shadowSceneNode[0] = &node;
	requireDark();
	node.runtime.sunLight = &sun;
	requireDark();
	sun.light = std::make_shared<RE::NiLight>();
	requireDark();
	sun.light = std::make_shared<RE::NiDirectionalLight>();
	for (bool hdr : { false, true }) {
		RE::ImageSpaceManager::instance = hdr ? &imageSpace : nullptr;
		const auto data = Update(&manager);
		const auto expected = hdr ? Vector{ 2, 4, 6, 2 } : Vector{ 0.5f, 1, 1.5f, 0.5f };
		if (data.DirLightColor != expected || std::abs(data.DirLightDirection.y + 0.6f) > 1e-6f ||
			std::abs(data.DirLightDirection.z + 0.8f) > 1e-6f)
			throw std::runtime_error("Existing sun colour, fade, HDR scale or direction changed");
	}
	sun.light.reset();
	requireDark();
	std::cout << "Missing node/sun/light, wrong type, valid sun and teardown recovery passed\n";
} catch (const std::exception& error) {
	std::cerr << error.what() << '\n';
	return 1;
}
