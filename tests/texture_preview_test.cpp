#include "Utils/TexturePreview.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <utility>

using UINT = unsigned;
struct float2
{
	float x, y;
};
struct Texture2D
{};
namespace logger
{
	template <class... Args>
	void warn(Args&&...)
	{}
}
namespace Util::TexturePreview
{
	namespace
	{
#include "texture_preview_state.h"
		unsigned renders = 0;
		bool fail = false, supersede = false;
		json Render(Request request)
		{
			++renders;
			if (fail)
				throw std::runtime_error("injected renderer failure");
			if (std::exchange(supersede, false))
				Control({ { "operation", "refresh" } });
			Output() = { std::make_unique<Texture2D>(), request.id };
			return { { "status", "complete" }, { "requestId", request.id }, { "completedRequestId", request.id } };
		}
	}
#include "texture_preview_control.h"
}

void Require(bool condition)
{
	if (!condition)
		throw std::runtime_error("Texture preview assertion failed");
}

int main()
{
	using namespace Util::TexturePreview;
	using json = nlohmann::json;
	const auto inspect = [] { return Control(json::object()); };
	Require(inspect().at("status") == "idle");
	ProcessPending();
	Require(renders == 0);
	const auto first = Control({ { "operation", "refresh" } }).at("requestId");
	const auto second = Control({ { "operation", "refresh" }, { "target", "ssgi_ao" }, { "mip", 15 }, { "slice", 2047 }, { "channel", 4 } }).at("requestId");
	Require(second != first && inspect().at("completedRequestId") == 0);
	ProcessPending();
	Require(renders == 1 && inspect().at("completedRequestId") == second);
	ProcessPending();
	Require(renders == 1);
	for (const auto& invalid : std::array{
			 json{ { "operation", "unknown" } }, json{ { "operation", "inspect" }, { "mip", 0 } },
			 json{ { "operation", "refresh" }, { "target", "unknown" } }, json{ { "operation", "refresh" }, { "slice", -1 } },
			 json{ { "operation", "refresh" }, { "slice", 2048 } }, json{ { "operation", "refresh" }, { "mip", 1.5 } },
			 json{ { "operation", "refresh" }, { "channel", true } }, json{ { "operation", "refresh" }, { "range", { 1, 0 } } },
			 json{ { "operation", "refresh" }, { "range", { 1, 1 } } }, json{ { "operation", "refresh" }, { "range", { 0, std::numeric_limits<double>::infinity() } } },
			 json{ { "operation", "refresh" }, { "range", { -1000001, 0 } } }, json{ { "operation", "refresh" }, { "range", { 0 } } },
			 json{ { "operation", "clear" }, { "target", "ssgi_ao" } }, json::array() }) {
		bool rejected = false;
		try {
			Control(invalid);
		} catch (const std::exception&) {
			rejected = true;
		}
		Require(rejected && inspect().at("requestId") == second);
	}
	Control({ { "operation", "refresh" } });
	fail = true;
	ProcessPending();
	Require(inspect().at("status") == "failed" && !Output().texture);
	fail = false;
	Control({ { "operation", "refresh" } });
	supersede = true;
	ProcessPending();
	Require(inspect().at("status") == "pending");
	ProcessPending();
	Require(inspect().at("status") == "complete" && Output().id == inspect().at("completedRequestId"));
	Control({ { "operation", "clear" } });
	const auto beforeClear = renders;
	ProcessPending();
	Require(inspect().at("status") == "idle" && !Output().texture && renders == beforeClear);
	Require(Schema().at("properties").at("target").at("enum").size() == 7);
	{
		auto& mailbox = Requests();
		std::lock_guard lock(mailbox.mutex);
		mailbox.nextId = std::numeric_limits<uint64_t>::max();
	}
	bool overflow = false;
	try {
		Control({ { "operation", "refresh" } });
	} catch (const std::overflow_error&) {
		overflow = true;
	}
	Require(overflow && !Requests().pending);
}
