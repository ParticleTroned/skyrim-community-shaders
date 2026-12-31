#include "../src/Features/SubsurfaceScattering/Regions.h"

#include <iostream>
#include <stdexcept>

namespace
{
	void Require(bool a_condition, const char* a_message)
	{
		if (!a_condition)
			throw std::runtime_error(a_message);
	}

	void CheckRows()
	{
		const SSS::Regions producers{ SSS::Rect{ 3, 0, 29, 80 }, SSS::Rect{ 52, 8, 94, 96 } };
		const SSS::Regions receivers{ SSS::Rect{ 3, 20, 29, 31 }, SSS::Rect{ 52, 50, 94, 68 } };
		Require(SSS::SelectReceiverRows(producers, receivers) == receivers, "Each eye lost its receiver rows");
		Require(SSS::SelectReceiverRows(producers, producers) == producers, "Full or uncertain coverage was narrowed");
		const SSS::Regions full{ SSS::Rect{ 0, 0, 101, 99 }, SSS::Rect{} };
		const SSS::Regions merged{ SSS::Rect{ 0, 20, 101, 68 }, SSS::Rect{} };
		Require(SSS::SelectReceiverRows(full, receivers) == merged, "Full producer fallback dropped one eye's receivers");
		const SSS::Regions shortProducer{ SSS::Rect{ 0, 0, 101, 8 }, SSS::Rect{} };
		const SSS::Regions shortReceiver{ SSS::Rect{ 0, 2, 101, 7 }, SSS::Rect{} };
		Require(SSS::SelectReceiverRows(shortProducer, shortReceiver) == shortProducer, "No group saving still changed the dispatch bounds");
		const auto empty = SSS::SelectReceiverRows(producers, {});
		Require(empty[0].Empty() && empty[1].Empty(), "An empty receiver set scheduled output work");
		Require(empty[0].left == producers[0].left && empty[1].right == producers[1].right, "Empty rows changed the producer column mapping");
	}

	void CheckCoverage()
	{
		// Asymmetric eye widths, a full-width fallback and rows across group boundaries.
		for (bool merged : { false, true }) {
			const SSS::Regions producers = merged ? SSS::Regions{ SSS::Rect{ 0, 0, 101, 71 }, SSS::Rect{} } :
			                                        SSS::Regions{ SSS::Rect{ 0, 0, 50, 71 }, SSS::Rect{ 50, 0, 101, 71 } };
			for (unsigned top = 0; top < 63; ++top) {
				for (unsigned span = 1; span <= 9; ++span) {
					const SSS::Regions receivers{ SSS::Rect{ 7, top, 44, top + span }, SSS::Rect{ 56, 63 - top, 98, 63 - top + span } };
					const auto result = SSS::SelectReceiverRows(producers, receivers);
					Require(SSS::Dispatch(result).y <= SSS::Dispatch(producers).y, "Receiver dispatch grew");
					for (unsigned region = 0; region < 2; ++region) {
						Require(result[region].left == producers[region].left && result[region].right == producers[region].right,
							"Receiver dispatch changed horizontal source ownership");
						for (const auto& receiver : receivers) {
							if (receiver.left >= producers[region].right || receiver.right <= producers[region].left)
								continue;
							Require(result[region].top <= receiver.top && result[region].bottom >= std::min(receiver.bottom, producers[region].bottom),
								"A projected skin receiver was excluded");
						}
					}
				}
			}
		}
	}
}

int main()
{
	try {
		CheckRows();
		CheckCoverage();
		std::cout << "PASS: SSS receiver rows retain skin, eye ownership and full fallback\n";
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
