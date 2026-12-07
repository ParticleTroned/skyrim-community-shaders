#include "Diagnostics/DevFlags.h"

#ifdef DEVBENCH_BRIDGE_ENABLED

#	include "Api/DevBenchJson.h"
#	include "Api/ServiceFoundation.h"
#	include "BuildProvenance.h"

#	include <DevBenchAPI.h>
#	include <mutex>
#	include <stdexcept>

namespace CSX::Diagnostics::DevFlags
{
	namespace
	{
		using json = nlohmann::json;
		std::mutex installMutex;
		bool registered = false;

		CSX::Api::ServiceFoundation& Foundation()
		{
			static CSX::Api::ServiceFoundation foundation({ "communityshaders.devflags", 1, 0, 1 });
			static std::once_flag metadata;
			std::call_once(metadata, [&] { foundation.SetServerMetadataProvider([] { return BuildProvenance::GetProducer(); }); });
			return foundation;
		}

		json Handle(const json& args)
		{
			try {
				if (args.contains("contractMinor") && (!args.at("contractMinor").is_number_integer() || args.at("contractMinor") != 0))
					throw std::invalid_argument("contractMinor must be 0");
				const auto action = args.at("action").get<std::string>();
				if (action != "list" && action != "set" && action != "reset")
					throw std::invalid_argument("unknown action");
				for (const auto& item : args.items()) {
					const auto& key = item.key();
					if (key != "contractMajor" && key != "contractMinor" && key != "clientId" && key != "commandId" && key != "expectedBuildId" && key != "action" && !(action == "set" && key == "flags"))
						throw std::invalid_argument("unsupported field");
				}
				if (action == "set") {
					if (!args.contains("flags") || !args.at("flags").is_object())
						throw std::invalid_argument("set requires a flags object");
					const auto& input = args.at("flags");
					if (input.size() > MaxFlags)
						throw std::invalid_argument("flags exceeds 256 entries");
					Values values;
					for (const auto& item : input.items()) {
						if (!IsValidName(item.key()) || !item.value().is_boolean())
							throw std::invalid_argument("invalid flag name or non-Boolean value");
						values.emplace(item.key(), item.value().get<bool>());
					}
					Set(values);
				} else if (action == "reset") {
					Reset();
				}
				auto response = Foundation().MakeEnvelope(args, true);
				response["result"] = { { "flags", List() }, { "bindingFailures", BindingFailures() }, { "maxFlags", MaxFlags }, { "maxNameLength", MaxNameLength } };
				return response;
			} catch (const std::invalid_argument& error) {
				return Foundation().MakeError(args, "invalid_request", error.what());
			} catch (const std::length_error& error) {
				return Foundation().MakeError(args, "capacity_exceeded", error.what());
			}
		}

		void ToolHandler(void*, const char* input, void* sink, DevBenchAPI::WriteFn write) noexcept
		{
			try {
				const std::string_view text = input ? input : "";
				if (text.size() > 65536)
					throw std::invalid_argument("request exceeds 64 KiB");
				const auto args = json::parse(text, [](int depth, json::parse_event_t, json&) {
					if (depth > 4)
						throw std::invalid_argument("request nesting exceeds 4 levels");
					return true;
				});
				if (auto mismatch = BuildProvenance::ValidateExpectedBuild(args)) {
					const auto response = CSX::Api::DumpForDevBench(Foundation().MakeError(args, mismatch->value("code", std::string("producer_mismatch")), mismatch->value("error", std::string("loaded build mismatch")), "validation", false, "expectedBuildId"));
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
		std::scoped_lock lock(installMutex);
		if (registered)
			return;
		auto* host = DevBenchAPI::GetDevBenchInterface001();
		if (!host)
			return;
		constexpr const char* descriptor = R"({
			"description":"Developer-only session flags for instrumented candidate code paths; compiled out without DEVBENCH_BRIDGE_ENABLED. list reports known flags; set takes Boolean flags and may create names before first use; reset turns all flags off without reclaiming names. All start false and disappear on restart. At most 256 distinct names of 1..128 ASCII letters, digits, underscores, dots or hyphens. Invalid batches are rejected before writes. Reads are independent relaxed atomics, not synchronization for shared settings/ownership or an atomic multi-flag snapshot. Failed bindings remain false for that callsite until restart and increment bindingFailures (which also includes logger failures). No renderer probes or player settings are added by this tool. Requests are limited to 64 KiB and four JSON nesting levels. Omit flags except with set; use a new commandId for each fresh read/update.",
			"inputSchema":{"type":"object","required":["contractMajor","clientId","commandId","action"],"additionalProperties":false,"properties":{
				"contractMajor":{"type":"integer","const":1},"contractMinor":{"type":"integer","const":0},
				"clientId":{"type":"string","minLength":1,"maxLength":128},"commandId":{"type":"string","minLength":1,"maxLength":128},"expectedBuildId":{"type":"string"},
				"action":{"type":"string","enum":["list","set","reset"]},
				"flags":{"type":"object","maxProperties":256,"propertyNames":{"type":"string","minLength":1,"maxLength":128,"not":{"pattern":"[^A-Za-z0-9_.-]"}},"additionalProperties":{"type":"boolean"}}
			},"allOf":[{"if":{"properties":{"action":{"const":"set"}}},"then":{"required":["flags"]},"else":{"not":{"required":["flags"]}}}]},
			"outputSchema":{"type":"object","required":["ok"],"properties":{"ok":{"type":"boolean"},"result":{"type":"object","required":["flags","bindingFailures","maxFlags","maxNameLength"],"properties":{"flags":{"type":"object","additionalProperties":{"type":"boolean"}},"bindingFailures":{"type":"integer","minimum":0},"maxFlags":{"const":256},"maxNameLength":{"const":128}}},"error":{"type":"object"}}}
		})";
		host->RegisterTool("communityshaders.devflags", descriptor, &ToolHandler, nullptr);
		registered = true;
	}
}

#endif
