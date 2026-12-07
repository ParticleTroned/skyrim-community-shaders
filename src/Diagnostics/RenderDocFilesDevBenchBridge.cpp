#include "Diagnostics/RenderDocFiles.h"

#ifdef DEVBENCH_BRIDGE_ENABLED

#	include "Api/DevBenchJson.h"
#	include "Api/DevBenchMainThreadDispatch.h"
#	include "Api/ServiceFoundation.h"
#	include "BuildProvenance.h"
#	include "Features/RenderDoc.h"

#	include <DevBenchAPI.h>
#	include <algorithm>
#	include <mutex>
#	include <stdexcept>

namespace CSX::Diagnostics::RenderDocFiles
{
	namespace
	{
		using json = nlohmann::json;
		Store store;
		std::mutex installMutex;
		bool registered = false;

		CSX::Api::ServiceFoundation& Foundation()
		{
			static CSX::Api::ServiceFoundation foundation({ "communityshaders.renderdoc_files", 1, 0, 1 }, { .maximumCommands = 64, .maximumEvents = 1 });
			static std::once_flag metadata;
			std::call_once(metadata, [&] { foundation.SetServerMetadataProvider([] { return BuildProvenance::GetProducer(); }); });
			return foundation;
		}

		std::size_t Index(const json& args, const char* key, std::size_t fallback, std::size_t maximum, std::size_t minimum = 0)
		{
			if (!args.contains(key))
				return fallback;
			const auto& value = args.at(key);
			if (!value.is_number_integer() || (!value.is_number_unsigned() && value.get<std::int64_t>() < 0))
				throw std::invalid_argument(std::string(key) + " must be an unsigned integer");
			const auto number = value.get<std::uint64_t>();
			if (number < minimum || number > maximum)
				throw std::invalid_argument(std::string(key) + " is outside its permitted range");
			return static_cast<std::size_t>(number);
		}

		void Validate(const json& args)
		{
			Index(args, "contractMinor", 0, 0);
			const auto action = args.at("action").get<std::string>();
			if (action != "list" && action != "page" && action != "delete")
				throw std::invalid_argument("unknown action");
			for (const auto& item : args.items()) {
				const auto& key = item.key();
				if (key == "contractMajor" || key == "contractMinor" || key == "clientId" || key == "commandId" || key == "expectedBuildId" || key == "action")
					continue;
				if ((action != "list" && key == "listingId") || (action != "delete" && key == "limit") ||
					(action == "page" && key == "offset") || (action == "delete" && (key == "index" || key == "confirm")))
					continue;
				throw std::invalid_argument("unsupported field");
			}
			if (action != "list") {
				if (!args.contains("listingId") || !args.at("listingId").is_string())
					throw std::invalid_argument("listingId is required");
				const auto& id = args.at("listingId").get_ref<const std::string&>();
				if (id.empty() || id.size() > 64)
					throw std::invalid_argument("listingId must contain 1..64 bytes");
			}
			if (action == "delete") {
				if (!args.contains("index") || !args.contains("confirm") || !args.at("confirm").is_boolean() || !args.at("confirm").get<bool>())
					throw std::invalid_argument("delete requires index and confirm=true");
				Index(args, "index", 0, MaxCaptures - 1);
			} else {
				Index(args, "limit", 64, MaxPageSize, 1);
				Index(args, "offset", 0, MaxCaptures);
			}
		}

		json Page(const Listing& listing, std::size_t offset, std::size_t limit, bool captureBusy)
		{
			if (offset > listing.captures.size())
				throw std::invalid_argument("offset exceeds the listing size");
			const auto end = std::min(listing.captures.size(), offset + limit);
			json files = json::array();
			for (auto index = offset; index < end; ++index) {
				const auto& file = listing.captures[index];
				files.push_back({ { "index", index }, { "name", file.name },
					{ "bytes", file.revision.empty() ? json(nullptr) : json(file.bytes) },
					{ "deletable", !file.revision.empty() && !file.deletionAccepted && !captureBusy },
					{ "deletionAccepted", file.deletionAccepted }, { "error", file.error } });
			}
			return { { "listingId", listing.id }, { "captureBusy", captureBusy }, { "total", listing.captures.size() }, { "scanned", listing.scanned },
				{ "offset", offset }, { "nextOffset", end < listing.captures.size() ? json(end) : json(nullptr) }, { "files", std::move(files) } };
		}

		json Execute(const json& args)
		{
			try {
				auto& capture = *RenderDoc::GetSingleton();
				const auto action = args.at("action").get<std::string>();
				const bool busy = capture.IsFrameCapturing() || capture.GetVRCaptureState().IsActive() || capture.GetVRCaptureState().Pending() != 0;
				json result;
				if (action == "list") {
					result = Page(store.Refresh(capture.GetCapturesPath(), CSX::Api::ServiceFoundation::NewId()), 0, Index(args, "limit", 64, MaxPageSize, 1), busy);
				} else {
					const auto id = args.at("listingId").get<std::string>();
					if (action == "page") {
						result = Page(store.Get(id), Index(args, "offset", 0, MaxCaptures), Index(args, "limit", 64, MaxPageSize, 1), busy);
					} else {
						const auto index = Index(args, "index", 0, MaxCaptures - 1);
						const bool changed = store.Delete(capture.GetCapturesPath(), id, index, true, busy);
						if (changed)
							capture.NotifyCaptureFileChange();
						result = { { "listingId", id }, { "index", index }, { "deletionAccepted", true }, { "alreadyAccepted", !changed } };
					}
				}
				auto response = Foundation().MakeEnvelope(args, true);
				response["result"] = std::move(result);
				return response;
			} catch (const std::logic_error& error) {
				return Foundation().MakeError(args, "invalid_request", error.what());
			} catch (const std::exception& error) {
				return Foundation().MakeError(args, "file_operation_failed", error.what(), "execution");
			}
		}

		json Handle(const json& args)
		{
			try {
				Validate(args);
			} catch (const std::logic_error& error) {
				return Foundation().MakeError(args, "invalid_request", error.what());
			}
			auto response = CSX::Api::RunDevBenchMainThreadTask(SKSE::GetTaskInterface(), [args] { return Execute(args); }, CSX::Api::DevBenchDispatchErrorFormat::screenshot);
			if (!response.contains("contract")) {
				const auto& error = response.at("error");
				return Foundation().MakeError(args, error.value("code", "dispatcher_failed"), error.value("message", "runtime task failed"), "dispatch", error.value("retryable", false));
			}
			return response;
		}

		void ToolHandler(void*, const char* input, void* sink, DevBenchAPI::WriteFn write) noexcept
		{
			try {
				const std::string_view text = input ? input : "";
				if (text.size() > 8192)
					throw std::invalid_argument("request exceeds 8 KiB");
				const auto args = json::parse(text, [](int depth, json::parse_event_t, json&) {
					if (depth > 4)
						throw std::invalid_argument("request nesting exceeds 4 levels");
					return true;
				});
				const auto mismatch = BuildProvenance::ValidateExpectedBuild(args);
				const auto reply = mismatch ? Foundation().MakeError(args, mismatch->value("code", "producer_mismatch"), mismatch->value("error", "loaded build mismatch")) : Foundation().Dispatch(args, &Handle);
				const auto serialized = CSX::Api::DumpForDevBench(reply);
				write(sink, serialized.c_str());
			} catch (const std::exception& error) {
				try {
					const auto serialized = CSX::Api::DumpForDevBench(Foundation().MakeError(json::object(), "invalid_request", error.what()));
					write(sink, serialized.c_str());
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
            "description":"Developer-only RenderDoc capture-file management, compiled out without DEVBENCH_BRIDGE_ENABLED. Works with capture disabled. list inspects the existing managed Captures directory without reading capture contents or creating folders, replacing the retained listing; page reads that listing. Listings expire after five minutes and hold at most 1024 captures from 4096 directory entries; exceeding a limit fails without publishing a partial listing. Pages contain at most 128 entries. Unverifiable files have null bytes, deletable=false and an error. captureBusy is observed at request admission; every deletion rechecks eligibility. delete requires a current listingId, index and confirm=true, rejects active captures and CSX queued stereo captures, then validates file identity/size/timestamps while denying writes and replacement. No input paths are accepted; reparse points, hard links and directories cannot be deleted. Deletion is non-recursive and irreversible: deletionAccepted means Windows accepted deletion, with final removal delayed until existing readers close. Repeating an accepted deletion cannot delete a replacement file. Calls run on the runtime main thread; a task cancelled before admission cannot mutate later. At most 64 command receipts are retained. Use fresh commandIds for fresh operations; replaying list returns its original snapshot receipt. Existing CSX UI and capture configuration are unchanged. Requests are limited to 8 KiB and four JSON nesting levels.",
            "inputSchema":{"type":"object","required":["contractMajor","clientId","commandId","action"],"additionalProperties":false,"properties":{
                "contractMajor":{"type":"integer","const":1},"contractMinor":{"type":"integer","const":0},"clientId":{"type":"string","minLength":1,"maxLength":128},"commandId":{"type":"string","minLength":1,"maxLength":128},"expectedBuildId":{"type":"string"},
                "action":{"enum":["list","page","delete"]},"listingId":{"type":"string","minLength":1,"maxLength":64},"index":{"type":"integer","minimum":0,"maximum":1023},"confirm":{"const":true},"offset":{"type":"integer","minimum":0,"maximum":1024},"limit":{"type":"integer","minimum":1,"maximum":128}},
                "oneOf":[{"properties":{"action":{"const":"list"}},"not":{"anyOf":[{"required":["listingId"]},{"required":["index"]},{"required":["confirm"]},{"required":["offset"]}]}},{"properties":{"action":{"const":"page"}},"required":["listingId"],"not":{"anyOf":[{"required":["index"]},{"required":["confirm"]}]}},{"properties":{"action":{"const":"delete"}},"required":["listingId","index","confirm"],"not":{"anyOf":[{"required":["offset"]},{"required":["limit"]}]}}]},
            "outputSchema":{"type":"object","required":["ok"],"properties":{"ok":{"type":"boolean"},"result":{"type":"object"},"error":{"type":"object"}}}
        })";
		host->RegisterTool("communityshaders.renderdoc_files", descriptor, &ToolHandler, nullptr);
		registered = true;
	}
}

#endif
