#include "Diagnostics/FrameRecorder.h"

#ifdef DEVBENCH_BRIDGE_ENABLED

#	include "Api/DevBenchJson.h"
#	include "Api/ServiceFoundation.h"
#	include "BuildProvenance.h"

#	include <DevBenchAPI.h>
#	include <atomic>
#	include <cmath>
#	include <mutex>
#	include <nlohmann/json.hpp>
#	include <set>
#	include <stdexcept>

namespace CSX::Diagnostics::FrameRecorder
{
	namespace
	{
		using json = nlohmann::json;
		std::atomic_bool registered{ false };

		CSX::Api::ServiceFoundation& Foundation()
		{
			static CSX::Api::ServiceFoundation foundation({ "communityshaders.frames", 1, 0, 1 });
			static std::once_flag metadata;
			std::call_once(metadata, [&] { foundation.SetServerMetadataProvider([] { return BuildProvenance::GetProducer(); }); });
			return foundation;
		}

		std::uint64_t Unsigned(const json& args, const char* key, std::uint64_t fallback, std::uint64_t minimum, std::uint64_t maximum)
		{
			if (!args.contains(key))
				return fallback;
			const auto& value = args.at(key);
			if (!value.is_number_integer() || (!value.is_number_unsigned() && value.get<std::int64_t>() < 0))
				throw std::invalid_argument(std::string(key) + " must be an unsigned integer");
			const auto number = value.get<std::uint64_t>();
			if (number < minimum || number > maximum)
				throw std::invalid_argument(std::string(key) + " is outside its permitted range");
			return number;
		}

		json StatusJson(const Status& status)
		{
			return { { "id", status.id }, { "recording", status.recording }, { "pending", status.pending }, { "full", status.full },
				{ "frames", status.frames }, { "presentThreadId", status.presentThreadId }, { "error", status.error } };
		}

		json FrameJson(const Frame& frame, std::int64_t qpcFrequency, double estimatedTscHz)
		{
			const auto ms = [](std::uint64_t cycles, double hz) -> json {
				const double value = static_cast<double>(cycles) * 1000.0 / hz;
				return std::isfinite(value) ? json(value) : json(nullptr);
			};
			return { { "ordinal", frame.ordinal }, { "gameFrame", frame.gameFrame },
				{ "observedCompositorFrame", frame.observedCompositorFrame ? json(*frame.observedCompositorFrame) : json(nullptr) },
				{ "presentThreadId", frame.presentThreadId }, { "presentSucceeded", frame.presentSucceeded },
				{ "frameGeneration", frame.frameGeneration }, { "qpc", frame.qpc }, { "qpcDelta", frame.qpcDelta },
				{ "frameMs", qpcFrequency > 0 ? ms(frame.qpcDelta, static_cast<double>(qpcFrequency)) : json(nullptr) },
				{ "tsc", frame.tsc }, { "tscDelta", frame.tscDelta ? json(*frame.tscDelta) : json(nullptr) },
				{ "threadCycles", frame.threadCycleDelta ? json(*frame.threadCycleDelta) : json(nullptr) },
				{ "processCycles", frame.processCycleDelta ? json(*frame.processCycleDelta) : json(nullptr) },
				{ "presentThreadCpuEstimatedMs", frame.threadCycleDelta && estimatedTscHz > 0.0 ? ms(*frame.threadCycleDelta, estimatedTscHz) : json(nullptr) },
				{ "processCpuEstimatedMs", frame.processCycleDelta && estimatedTscHz > 0.0 ? ms(*frame.processCycleDelta, estimatedTscHz) : json(nullptr) } };
		}

		json Handle(const json& args)
		{
			Unsigned(args, "contractMinor", 0, 0, 0);
			const auto action = args.value("action", std::string{});
			std::set<std::string_view> allowed{ "contractMajor", "contractMinor", "clientId", "commandId", "expectedBuildId", "action" };
			if (action == "stop")
				allowed.insert("id");
			else if (action == "read")
				allowed.insert({ "id", "offset", "limit" });
			else if (action != "start" && action != "status")
				throw std::invalid_argument("unknown action");
			for (const auto& item : args.items())
				if (!allowed.contains(item.key()))
					throw std::invalid_argument("unsupported field: " + item.key());

			json result;
			if (action == "start") {
				std::uint64_t id = 0;
				std::string error;
				if (!Start(id, error))
					return Foundation().MakeError(args, "recording_rejected", error, "execution");
				result = { { "id", id }, { "pending", true } };
			} else if (action == "status") {
				result = StatusJson(GetStatus());
			} else {
				if (!args.contains("id"))
					throw std::invalid_argument("id is required");
				const auto id = Unsigned(args, "id", 0, 1, UINT64_MAX);
				if (action == "stop") {
					result = { { "stopped", Stop(id) }, { "status", StatusJson(GetStatus()) } };
				} else {
					const auto offset = static_cast<std::size_t>(Unsigned(args, "offset", 0, 0, MaxFrames));
					const auto limit = static_cast<std::size_t>(Unsigned(args, "limit", 64, 1, MaxReadPage));
					const auto page = Read(offset, limit);
					if (page.status.id != id)
						return Foundation().MakeError(args, "recording_not_retained", "Only the latest recording is retained.");
					json frames = json::array();
					for (const auto& frame : page.frames)
						frames.push_back(FrameJson(frame, page.qpcFrequency, page.estimatedTscHz));
					const auto end = page.offset + page.frames.size();
					result = { { "status", StatusJson(page.status) }, { "qpcFrequency", page.qpcFrequency },
						{ "estimatedTscHz", std::isfinite(page.estimatedTscHz) && page.estimatedTscHz > 0.0 ? json(page.estimatedTscHz) : json(nullptr) },
						{ "offset", page.offset }, { "nextOffset", end < page.status.frames ? json(end) : json(nullptr) },
						{ "frames", std::move(frames) } };
				}
			}
			auto response = Foundation().MakeEnvelope(args, true);
			response["result"] = std::move(result);
			return response;
		}

		void ToolHandler(void*, const char* input, void* sink, DevBenchAPI::WriteFn write) noexcept
		{
			try {
				const std::string_view text = input ? input : "";
				if (text.size() > 32768)
					throw std::invalid_argument("request exceeds 32 KiB");
				const auto args = json::parse(text);
				if (BuildProvenance::ValidateExpectedBuild(args)) {
					const auto response = CSX::Api::DumpForDevBench(Foundation().MakeError(args, "producer_mismatch", "loaded build differs from expectedBuildId"));
					write(sink, response.c_str());
					return;
				}
				const auto response = CSX::Api::DumpForDevBench(Foundation().Dispatch(args, &Handle));
				write(sink, response.c_str());
			} catch (const std::exception& error) {
				try {
					const auto response = CSX::Api::DumpForDevBench(Foundation().MakeError(json::object(), "invalid_request", error.what()));
					write(sink, response.c_str());
				} catch (...) {
					write(sink, R"({"ok":false,"error":{"code":"serialization_failed"}})");
				}
			} catch (...) {
				write(sink, R"({"ok":false,"error":{"code":"internal_error"}})");
			}
		}
	}

	void InstallDevBench()
	{
		if (registered.load(std::memory_order_acquire))
			return;
		auto* host = DevBenchAPI::GetDevBenchInterface001();
		if (!host)
			return;
		constexpr const char* descriptor = R"({
			"description":"Developer-only bounded Present interval recorder. Disabled until start and compiled out when DEVBENCH_BRIDGE_ENABLED is off. start begins at the next Present; stop with id ends immediately, retaining frames. status reports state. read with id returns at most 128 frames per page. Each frame has a CSX gameFrame, raw QPC/TSC and checked thread/process cycle deltas, frame-generation state and an optional latest observed VR compositor index (which may lag that Present). frameMs uses QPC; CPU milliseconds are estimates scaled by observed TSC rate, not compositor CPU time. Missing or invalid counters are null. No GPU queries are added.",
			"inputSchema":{"type":"object","required":["contractMajor","clientId","commandId","action"],"additionalProperties":false,"properties":{
				"contractMajor":{"type":"integer","const":1},"contractMinor":{"type":"integer","minimum":0,"maximum":0},
				"clientId":{"type":"string","minLength":1,"maxLength":128},"commandId":{"type":"string","minLength":1,"maxLength":128},"expectedBuildId":{"type":"string"},
				"action":{"type":"string","enum":["start","stop","status","read"]},"id":{"type":"integer","minimum":1},
				"offset":{"type":"integer","minimum":0,"maximum":16384},"limit":{"type":"integer","minimum":1,"maximum":128}
			}},"outputSchema":{"type":"object","required":["ok"],"properties":{"ok":{"type":"boolean"},"result":{"type":"object"},"error":{"type":"object"}}}
		})";
		host->RegisterTool("communityshaders.frames", descriptor, &ToolHandler, nullptr);
		registered.store(true, std::memory_order_release);
	}
}

#endif
