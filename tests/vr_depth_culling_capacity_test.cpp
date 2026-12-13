#include "Features/VRDepthCullingCapacity.h"

#include <fstream>
#include <iostream>
#include <stdexcept>

namespace
{
	using namespace VRDepthCullingCapacity::Detail;

	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}

	void CheckPatch(const Code& original)
	{
		auto patched = original;
		Require(PreparePatch(patched), "Native capacity instructions rejected");
		std::array<bool, kCodeSize> immediateBytes{};
		for (const auto& patch : kPatches) {
			const auto offset = patch.rva - kCodeBegin + patch.size - 4;
			std::uint32_t value = 0;
			for (unsigned byte = 0; byte < 4; ++byte) {
				immediateBytes[offset + byte] = true;
				value |= std::uint32_t(patched[offset + byte]) << (byte * 8);
			}
			Require(value == patch.replacement, "Capacity immediate mismatch");
		}
		for (std::size_t byte = 0; byte < original.size(); ++byte)
			Require(immediateBytes[byte] || original[byte] == patched[byte], "Unrelated native instruction changed");
		for (const auto& patch : kPatches) {
			for (std::size_t byte = 0; byte < patch.size; ++byte) {
				auto modified = original;
				modified[patch.rva - kCodeBegin + byte] ^= 0x80;
				const auto before = modified;
				Require(!PreparePatch(modified) && modified == before, "Modified instruction did not reject the entire patch");
			}
		}
		const auto alreadyPatched = patched;
		Require(!PreparePatch(patched) && patched == alreadyPatched, "Already-patched code was modified");
		Require(!PreparePatch(std::span(patched).first(patched.size() - 1)), "Truncated code accepted");
	}
}

int main(int argc, char** argv)
{
	try {
		Code original{};
		original.fill(0xCC);
		for (const auto& patch : kPatches)
			std::copy_n(patch.original.begin(), patch.size, original.begin() + patch.rva - kCodeBegin);
		CheckPatch(original);
		if (argc == 2) {
			std::ifstream input(argv[1], std::ios::binary);
			Require(bool(input.read(reinterpret_cast<char*>(original.data()), original.size())) && input.peek() == std::char_traits<char>::eof(), "Invalid native code fixture");
			CheckPatch(original);
		}
		std::cout << "VR depth-culling capacity checks passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
