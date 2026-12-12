#include "Features/ScreenSpaceShadows/bend_sss_cpu.h"

#include <array>
#include <iostream>
#include <stdexcept>

namespace
{
	void Require(bool value, const char* message)
	{
		if (!value)
			throw std::runtime_error(message);
	}

	Bend::DispatchList Dispatch(float lightX, float lightY, std::array<int, 2> minimum, std::array<int, 2> maximum)
	{
		int viewport[2]{ 256, 256 };
		float projection[4]{ lightX / 128.0f - 1.0f, 1.0f - lightY / 128.0f, 0.5f, 1.0f };
		return Bend::BuildDispatchList(projection, viewport, minimum.data(), maximum.data());
	}

	bool ContainsRay(const Bend::DispatchList& list, int rayX, int rayY)
	{
		Require(list.DispatchCount > 0 && list.DispatchCount <= 8, "Invalid dispatch count");
		for (int i = 0; i < list.DispatchCount; ++i) {
			const auto& dispatch = list.Dispatch[i];
			for (int x = 0; x < dispatch.WaveCount[0]; ++x) {
				for (int y = 0; y < dispatch.WaveCount[1]; ++y) {
					for (int z = 0; z < dispatch.WaveCount[2]; ++z) {
						int originX = y * 64 + dispatch.WaveOffset_Shader[0];
						int originY = z * 64 + dispatch.WaveOffset_Shader[1];
						int signX = (originX > 0) - (originX < 0);
						int signY = (originY > 0) - (originY < 0);
						bool horizontal = std::abs(originX + signY) < std::abs(originY - signX);
						originX += horizontal ? signY * x : 0;
						originY -= horizontal ? 0 : signX * x;
						if (originX == rayX && originY == rayY)
							return true;
					}
				}
			}
		}
		return false;
	}
}

int main()
{
	try {
		for (auto target : { std::array{ 64, 0 }, std::array{ 0, 64 }, std::array{ 64, 64 }, std::array{ 1, 64 } }) {
			auto dispatch = Dispatch(0, 0, target, { target[0] + 1, target[1] + 1 });
			Require(ContainsRay(dispatch, target[0], target[1]), "Dispatch omitted a boundary texel's owning ray");
		}
		const auto negative = Dispatch(-0.75f, -0.25f, { 0, 0 }, { 128, 128 });
		const auto translated = Dispatch(1.25f, 1.75f, { 2, 2 }, { 130, 130 });
		Require(negative.DispatchCount == translated.DispatchCount, "Negative origin changed translated dispatch count");
		for (int i = 0; i < negative.DispatchCount; ++i) {
			for (int axis = 0; axis < 3; ++axis)
				Require(negative.Dispatch[i].WaveCount[axis] == translated.Dispatch[i].WaveCount[axis], "Translated wave count differs");
			for (int axis = 0; axis < 2; ++axis)
				Require(negative.Dispatch[i].WaveOffset_Shader[axis] == translated.Dispatch[i].WaveOffset_Shader[axis], "Translated wave origin differs");
		}
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
	return 0;
}
