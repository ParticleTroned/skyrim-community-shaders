#include "Features/LightLimitFix/ShadowCullingPolicy.h"
#include "Features/LightLimitFix/ShadowCullingSubtreePolicy.h"
#include <iostream>
#include <random>
#include <source_location>
#include <vector>

namespace C = LightLimitFixDetail::ShadowCulling;
namespace S = C::SubtreePolicy;
void Require(bool value, std::source_location location = std::source_location::current())
{
	if (!value)
		throw std::runtime_error("Subtree regression at line " + std::to_string(location.line()));
}
struct Object
{
	S::Bound bound{ { 10000, 0, 0 }, 1 };
	S::Visit kind = S::Visit::Geometry;
	std::vector<Object*> children;
};
unsigned Proof(Object& root)
{
	const auto bound = S::Inflate(root.bound);
	if (!bound)
		return 0;
	return S::Prove(&root, [&](Object* object, const auto& enqueue) {
		if (!S::Contains(*bound, object->bound))
			return S::Visit::Reject;
		for (auto* child : object->children)
			enqueue(child);
		return object->kind;
	});
}
bool Cull(const S::Bound& bound, const std::array<std::array<double, 3>, 2>& eyes, double sun, unsigned cascade)
{
	C::Demand demand;
	demand.pass = C::Pass::Sun;
	demand.dynamic = false;
	demand.radius = bound.radius;
	demand.sunElevationSine = sun;
	demand.cascade = cascade;
	demand.eyeCount = 2;
	for (unsigned eye = 0; eye < eyes.size(); ++eye)
		demand.eyeDistance[eye] = C::SurfaceDistance(bound.center, bound.radius, eyes[eye]) - C::EyeDistanceMargin;
	return C::ShouldCull({}, demand);
}
int main()
{
	try {
		const auto settings = C::Parse({ { "sunSubtreePruning", false } });
		Require(C::Settings{}.sunSubtreePruning && !settings.sunSubtreePruning && nlohmann::json(settings).get<C::Settings>() == settings);
		bool rejected = false;
		try {
			(void)C::Parse({ { "sunSubtreePruning", 1 } });
		} catch (const std::invalid_argument&) {
			rejected = true;
		}
		Require(rejected);
		Object first, second, root{ { { 10000, 0, 0 }, 5 }, S::Visit::Branch, { &first, &second } };
		Require(Proof(root) == 2);
		first.kind = S::Visit::Reject;
		Require(Proof(root) == 0);
		first.kind = S::Visit::Geometry;
		second.bound.center[1] = 10;
		Require(Proof(root) == 0);
		second.bound.center[1] = 0;
		root.children.pop_back();
		Require(Proof(root) == 0);
		root.children.push_back(&second);
		Require(Proof(root) == 2);
		root.children.push_back(nullptr);
		Require(Proof(root) == 0);
		root.children.back() = &root;
		Require(Proof(root) == 0);
		root.children.pop_back();
		std::vector<Object> wide(S::MaximumObjects);
		root.children.clear();
		for (auto& leaf : wide)
			root.children.push_back(&leaf);
		Require(Proof(root) == 0);
		root.children.pop_back();
		Require(Proof(root) == S::MaximumObjects - 1);
		std::vector<Object> deep(S::MaximumDepth + 2);
		for (unsigned i = 0; i + 1 < deep.size(); ++i) {
			deep[i].kind = S::Visit::Branch;
			deep[i].children = { &deep[i + 1], &first };
		}
		Require(Proof(deep.front()) == 0);
		const double invalid = std::numeric_limits<double>::quiet_NaN();
		Require(!S::Inflate({ {}, 0 }) && !S::Inflate({ {}, -1 }) && !S::Inflate({ { invalid, 0, 0 }, 1 }));
		Require(!S::Contains({ {}, invalid }, { {}, 1 }) && !S::Contains({ { invalid, 0, 0 }, 5 }, { {}, 1 }));
		Require(!S::Contains({ {}, 5 }, { {}, invalid }) && !S::Contains({ {}, 5 }, { {}, 6 }));
		Require(S::Contains({ {}, 5 }, { { 4, 0, 0 }, 1 }) && !S::Contains({ {}, 5 }, { { 4.0001, 0, 0 }, 1 }));

		// A containing sphere's cull must imply each leaf's authoritative stereo decision.
		std::mt19937 random(19372);
		std::uniform_real_distribution<double> unit(0, 1), axis(-1, 1);
		unsigned pruned = 0;
		for (unsigned i = 0; i < 100000; ++i) {
			S::Bound parent{ { axis(random) * 20000, axis(random) * 20000, axis(random) * 20000 }, unit(random) * 200 + 0.01 };
			const auto inflated = *S::Inflate(parent);
			S::Bound leaf = parent;
			leaf.radius *= unit(random);
			const auto direction = std::array{ axis(random), axis(random), axis(random) };
			const auto length = std::hypot(direction[0], direction[1], direction[2]);
			for (unsigned coordinate = 0; coordinate < 3; ++coordinate)
				leaf.center[coordinate] += direction[coordinate] / length * (parent.radius - leaf.radius) * unit(random);
			if (!S::Contains(inflated, leaf))
				continue;
			const std::array<std::array<double, 3>, 2> eyes{ { { axis(random) * 10000, 0, 0 }, { axis(random) * 10000, 0, 0 } } };
			const double sun = unit(random);
			const unsigned cascade = random() % 4;
			if (Cull(inflated, eyes, sun, cascade)) {
				++pruned;
				Require(Cull(leaf, eyes, sun, cascade));
			}
		}
		Require(pruned > 10000);
		Require(!Cull({ { 10000, 0, 0 }, 1 }, {}, 1, 0));
		Require(!Cull({ { 10000, 0, 0 }, 1 }, {}, 0, 1));
		Require(!Cull({ { 10000, 0, 0 }, 1 }, { { {}, { 10000, 0, 0 } } }, 1, 1));
		std::cout << "Bounded branch proofs and 100000 stereo containment cases passed\n";
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
