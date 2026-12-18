#include "Menu/ReportDocument.h"
#include "ProfilerReport.h"
#include "Utils/StringUtils.h"

#include <algorithm>
#include <stdexcept>

namespace CSX::ProfilerRecording::Report
{
	namespace
	{
		using namespace Detail;
		using namespace PerformanceResults::ReportFormatting;
		namespace Document = MenuUI::ReportDocument;
		std::string Value(const Json& value) { return Escape(Display(value)); }
		std::string Ms(const Json& value) { return Value(value) + (value.is_number() ? " ms" : ""); }
		std::string Seconds(const Model& model, double qpc) { return Display((qpc - model.first) / model.frequency) + " s"; }
		std::string PartLink(const Json& value, const char* label)
		{
			if (!value.is_string())
				return {};
			const auto& name = value.get_ref<const std::string&>();
			if (name.size() > 1024 || !Util::IsSinglePathComponent(name) || !Util::IEndsWithAsciiInsensitive(name, ".jsonl"))
				return {};
			const auto html = name.substr(0, name.size() - 6) + ".html";
			std::string href = "./";
			constexpr char digits[] = "0123456789ABCDEF";
			for (const unsigned char c : html) {
				if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.')
					href += static_cast<char>(c);
				else {
					href += '%';
					href += digits[c >> 4];
					href += digits[c & 15];
				}
			}
			return " <a href=\"" + href + "\">" + label + "</a> ";
		}
		std::string CpuStageTable(const Json& stages)
		{
			std::string text = "<div class=\"scroll\"><table><thead><tr><th>Stage</th><th>Calls</th><th>CPU inclusive</th><th>CPU self</th><th>Longest call</th></tr></thead><tbody>";
			if (stages.is_array())
				for (const auto& stage : stages) {
					const bool sampled = Field(stage, "timingCoverage") == "sampled";
					const auto population = sampled ? "<br>Sample only: " + Value(Field(stage, "timedCalls")) + " timed calls" : std::string{};
					text += "<tr><td>" + Value(Field(stage, "name")) + population + "</td><td>" + Value(Field(stage, "calls")) + "</td><td>" + Ms(Field(stage, sampled ? "sampledInclusiveMs" : "inclusiveMs")) + "</td><td>" + Ms(Field(stage, sampled ? "sampledSelfMs" : "selfMs")) + "</td><td>" + Ms(Field(stage, sampled ? "sampledLongestMs" : "longestMs")) + "</td></tr>";
				}
			return text + "</tbody></table></div>";
		}

		std::array<std::string, kSources> Names(const Model& model)
		{
			const bool vr = Flag(Field(model.header, "vr"));
			return { "CSX passes CPU", "CSX passes GPU", vr ? "OpenVR CPU" : "Present interval CPU", vr ? "OpenVR GPU" : "Present interval GPU", "Engine update CPU" };
		}
		std::string Reasons(const Incident& incident, size_t source)
		{
			return incident.jumps[source] ? (incident.caps[source] ? "Jump + cap" : "Jump") : incident.caps[source] ? "Cap" :
			                                                                                                          "No timing trigger";
		}
		std::string Reference(const Sample& sample, size_t source)
		{
			if (source == 4)
				return "End frame " + std::to_string(sample.frame) + "; end QPC " + Json(sample.qpc).dump();
			std::string text = "ID " + std::to_string(sample.frame);
			if (source == 2 || source == 3)
				text += "; epoch " + (sample.epoch ? std::to_string(*sample.epoch) : "unavailable");
			return text;
		}
		std::string Pair(const Json& baseline, double value, double maximum)
		{
			const auto bar = [maximum](double ms, std::string_view label) { return Document::BarStart(0, std::clamp(ms / maximum, 0.0, 1.0) * 980, label) + "</svg>"; };
			return "<div class=\"paired-bars\"><div class=\"baseline\">" + (baseline.is_number() ? bar(baseline.get<double>(), "Baseline " + Ms(baseline)) : "<small>Baseline unavailable</small>") + "</div>" + bar(value, "Observed " + Ms(value)) + "</div>";
		}
		std::string Timeline(const Model& model)
		{
			std::string text = "<section class=\"run\"><h2>When did timings rise?</h2><p class=\"muted\">Time starts at the first saved observation. Only incident windows and their surrounding context are saved. Charts show eligible observations; loading, menu and unclassified intervals are excluded. Dots do not imply continuous coverage. Hover a dot for its value and source ID. Each row has its own vertical scale.</p>";
			const auto names = Names(model);
			const double duration = std::max(1.0, model.last - model.first);
			for (size_t source = 0; source < kSources; ++source) {
				const auto& points = model.timeline[source];
				if (points.empty())
					continue;
				double maximum = 1;
				for (const auto& point : points) maximum = std::max(maximum, point.ms);
				text += "<div class=\"timeline color-" + std::to_string(source) + "\"><h3>" + names[source] + " <small>0–" + Ms(maximum) + "</small></h3><svg viewBox=\"0 0 1000 100\" preserveAspectRatio=\"none\" role=\"img\" aria-label=\"" + names[source] + " timeline\"><line x1=\"0\" x2=\"1000\" y1=\"96\" y2=\"96\" class=\"zero\"/>";
				for (const auto& point : points) {
					const auto x = Json(5 + (point.qpc - model.first) / duration * 990).dump();
					const auto y = Json(92 - point.ms / maximum * 84).dump();
					text += "<circle cx=\"" + x + "\" cy=\"" + y + "\" r=\"3\" class=\"" + (point.jump || point.cap ? "trigger-dot" : "mean-dot") + "\"><title>" + Seconds(model, point.qpc) + " | " + Ms(point.ms) + " | " + Reference(point, source) + "</title></circle>";
				}
				text += "</svg><div class=\"axis\"><span>0 s</span><span>" + Seconds(model, model.last) + "</span></div>";
				if (model.bucketWidth[source] > 1)
					text += "<small>Peak envelope: one maximum per up to " + std::to_string(model.bucketWidth[source]) + " observations; incident comparisons below retain the largest increases separately.</small>";
				text += "</div>";
			}
			return text + "<p class=\"muted\">Outlined dots crossed a timing jump or cap. OpenVR and Present points use the associated CSX frame-boundary time, not an inferred display time. Engine updates use their own end time. Source IDs are independent; nearby dots are not proof of the same frame.</p></section>";
		}
		std::string Sources(const Model& model, const Incident& incident)
		{
			const auto names = Names(model);
			std::string text = "<h3>Which timing source increased?</h3><p class=\"muted\">Each source uses its own recent median baseline. Shown: its largest increase among samples that triggered this source; if none triggered, its largest observed increase on incident trigger frames. If those samples have no baseline, the highest timing is shown. Trigger labels summarize the entire incident; maximum timing may come from a different sample. Bars share a scale within this incident. Gray = baseline; color = observed.</p><div class=\"scroll\"><table><thead><tr><th>Source / trigger</th><th>Baseline → observed</th><th>Baseline</th><th>Observed</th><th>Increase</th><th>Maximum timing</th><th>Time / source reference</th></tr></thead><tbody>";
			double maximum = 1;
			for (const auto& sample : incident.worst)
				if (sample)
					maximum = std::max({ maximum, sample->ms, sample->baseline.value_or(0) });
			for (size_t i = 0; i < kSources; ++i) {
				if (!incident.worst[i])
					continue;
				const auto& s = *incident.worst[i];
				const Json baseline = s.baseline ? Json(*s.baseline) : Json(nullptr);
				text += "<tr class=\"color-" + std::to_string(i) + "\"><td>" + names[i] + "<br><small>" + Reasons(incident, i) + "</small></td><td class=\"bars\">" + Pair(baseline, s.ms, maximum) + "</td><td>" + Ms(baseline) + "</td><td>" + Ms(s.ms) + "</td><td>" + Ms(s.increase ? Json(*s.increase) : Json(nullptr)) + "</td><td>" + Ms(incident.peak[i]) + "</td><td>" + Seconds(model, s.qpc) + "<br><small>" + Reference(s, i) + "</small></td></tr>";
			}
			text += "</tbody></table></div>";
			if (incident.worst[4] && incident.worst[4]->accounting.is_object()) {
				const auto& a = incident.worst[4]->accounting;
				text += "<details><summary>Engine update: CPU execution and off-CPU estimate</summary><p>For the engine update shown above: accounted CPU " + Ms(Field(a, "accountedCpuMs")) + "; off-CPU estimate " + Ms(Field(a, "offCpuEstimateMs")) + "; execution cycles " + Value(Field(a, "executionCycles")) + ".</p><p class=\"muted\">Thread accounting is coarse. Off-CPU time can include waits and scheduling delays; it does not identify a wait cause or cover every game thread. Missing estimates are unavailable, not zero.</p><pre>" + Escape(a.dump(2)) + "</pre></details>";
			}
			if (incident.worst[4] && incident.worst[4]->engineUpdate.is_object()) {
				const auto& update = incident.worst[4]->engineUpdate;
				text += "<details><summary>Engine update: sampled-stack correlation</summary><p>Thread " + Value(Field(update, "threadId")) + "; QPC interval [" + Value(Field(update, "startQpc")) + ", " + Value(Field(update, "endQpc")) + ").</p>";
				const auto& stacks = Field(update, "sampledStacks");
				if (stacks.is_object())
					text += "<p>" + Value(Field(stacks, "state")) + "; trace time range: " + Value(Field(stacks, "traceTimeRangeCoverage")) + "; sampled stacks: " + Value(Field(stacks, "samplesWithStacks")) + ". Sampling identifies observed execution, not blocked time. See trace health for losses and unsupported stack records.</p><pre>" + Escape(stacks.dump(2)) + "</pre>";
				else
					text += "<p>No sampled stacks attached. Correlate this journal with a concurrent WPR trace using the offline profiler-stack-correlation tool. No stack sampler runs in the game.</p>";
				text += "</details>";
			}
			return text;
		}
		std::string Passes(const Model& model, const Incident& incident, size_t domain)
		{
			const auto& rows = incident.passes[domain];
			const std::string name = domain ? "GPU" : "CPU";
			std::string text = "<h3>" + name + " pass increases</h3>";
			if (rows.empty())
				return text + "<p class=\"muted\">No valid positive pass deltas with an established baseline were saved for this incident.</p>";
			double maximum = 1;
			for (const auto& row : rows) maximum = std::max({ maximum, row["ms"].get<double>(), row["baselineMs"].get<double>() });
			text += "<p class=\"muted\">Up to 32 largest increases, one peak increase per pass. Baseline is that pass’s preceding-frame mean, not the source median. Rows may peak on different frames: do not add them together. CPU includes waits; these are correlations, not a proven cause.</p><div class=\"scroll\"><table><thead><tr><th>Pass (self time)</th><th>Baseline → observed</th><th>Baseline</th><th>Observed</th><th>Increase</th><th>Baseline samples</th><th>Time / CSX frame</th></tr></thead><tbody>";
			for (const auto& row : rows) {
				text += "<tr class=\"color-" + std::to_string(domain) + "\"><td class=\"pass-name\">" + Value(row["pass"]) + "</td><td class=\"bars\">" + Pair(row["baselineMs"], row["ms"].get<double>(), maximum) + "</td><td>" + Ms(row["baselineMs"]) + "</td><td>" + Ms(row["ms"]) + "</td><td class=\"increase\">+" + Ms(row["deltaMs"]) + "</td><td>" + Value(row["baselineSamples"]) + "</td><td>" + Seconds(model, row["qpc"].get<double>()) + "<br><small>Frame " + Value(row["frame"]) + "</small></td></tr>";
			}
			return text + "</tbody></table></div>";
		}
		std::string Thresholds(const Model& model)
		{
			const auto names = Names(model);
			constexpr std::array keys{ "csxCpuJumpMs", "csxGpuJumpMs", "frameCpuJumpMs", "frameGpuJumpMs", "engineCpuJumpMs" };
			std::string text = "<div class=\"scroll\"><table><thead><tr><th>Source</th><th>Jump above its baseline</th><th>Absolute cap</th></tr></thead><tbody>";
			for (size_t i = 0; i < kSources; ++i) {
				if (i == 4 && !Flag(Field(model.header, "vr")))
					continue;
				const auto* domain = i == 1 || i == 3 ? "gpu" : "cpu";
				const auto& threshold = Field(model.header, keys[i]);
				const auto& shared = Field(model.header, domain == std::string_view("gpu") ? "gpuJumpMs" : "cpuJumpMs");
				text += "<tr><td>" + names[i] + "</td><td>" + Ms(threshold.is_null() && !Flag(Field(model.header, "advanced")) ? shared : threshold) + "</td><td>" + (Flag(Field(model.header, "enableCaps")) ? Ms(Field(model.header, domain == std::string_view("gpu") ? "gpuCapMs" : "cpuCapMs")) : "Off") + "</td></tr>";
			}
			return text + "</tbody></table></div><p class=\"muted\">Jumps require at least 10 valid samples and compare against a median of up to 60 preceding samples. Enabled caps trigger above their fixed value, including during baseline warm-up. Dropped OpenVR frames and increases in mispresentations are independent triggers.</p>";
		}
		std::string TimingRow(std::string_view name, const Json& timing)
		{
			std::string text = "<tr><td>" + Escape(name) + "</td>";
			for (const auto* domain : { "cpu", "gpu" }) {
				const auto& value = Field(timing, domain);
				text += "<td>" + Ms(Field(value, "inclusiveMs")) + "<br><small>" + Value(Field(value, "state")) + "</small></td><td>" + Ms(Field(value, "selfMs")) + "</td>";
			}
			return text + "</tr>";
		}
		std::string ShaderJobs(const Model& model, std::stop_token stop)
		{
			if (!model.shaderEvents)
				return {};
			std::string text = "<section><h2>Background shader preparation</h2><p>Worker wall time is separate from frame time and never triggers an incident. Overlap with a stutter is correlation, not proof of contention. Preparation includes cache and shared-compile waits; compiler and D3D consumer phases are subsets. Render-thread activation is not measured here.</p><p>The first 128 observed jobs and at most 512 KiB of inputs are shown. Omitted HTML events: " + std::to_string(model.omittedShaderEvents) + ". Missing terminal events can mean unfinished work or dropped records; stopping recording does not cancel shader work. See the JSONL and counters for coverage.</p><pre>" + Escape(Field(model.footer, "asyncShaderDetail").dump(2)) + "</pre>";
			for (const auto& job : model.shaderJobs) {
				if (stop.stop_requested())
					throw std::runtime_error("HTML shader report generation cancelled during shutdown.");
				const auto& result = Field(job, "result");
				text += "<details><summary>Job " + Value(Field(job, "job")) + " · " + Value(Field(job, "origin")) + " · " + Value(Field(job, "state")) + " · " + Ms(Field(result, "elapsedMs")) + "</summary>";
				const auto started = Number(Field(job, "startQpc")), queued = Number(Field(job, "queuedQpc")), ended = Number(Field(job, "endQpc"));
				text += "<p>Queue wait: " + (started && queued && *started >= *queued ? Ms((*started - *queued) * 1000.0 / model.frequency) : "Unavailable") + "; worker thread: " + Value(Field(job, "threadId")) + ".";
				if (started && ended) {
					text += " Overlapping incident windows:";
					bool overlap = false;
					for (const auto& incident : model.incidents)
						if (*started <= incident.last && *ended >= incident.first) {
							text += " " + std::to_string(incident.id);
							overlap = true;
						}
					if (!overlap)
						text += " none";
					text += ".";
				}
				text += "</p><pre>" + Escape(job.dump(2)) + "</pre></details>";
			}
			return text + "</section>";
		}
		std::string ShaderPreparation(const Json& detail)
		{
			if (detail.is_null())
				return {};
			if (detail.contains("omitted"))
				return "<p>" + Value(detail["omitted"]) + " Frame " + Value(detail["frame"]) + "</p>";
			const auto& work = Field(detail, "work");
			std::string text = "<details open><summary>Standalone shader preparation — frame " + Value(Field(detail, "frame")) +
			                   "</summary><p>Largest observed preparation time in this incident: " + Ms(Field(work, "elapsedMs")) +
			                   "; requests: " + Value(Field(work, "requests")) + "; failures: " + Value(Field(work, "failures")) +
			                   ". Compiler callbacks: " + Value(Field(work, "compilerCalls")) + " (" + Ms(Field(work, "compilerMs")) +
			                   "); bytecode consumers: " + Ms(Field(work, "bytecodeConsumerMs")) + ".</p>" +
			                   "<p>Recorder-thread CPU wall time, including standalone cache lookup and persistence. Compiler callbacks include source/error handling; a failed callback does not prove FXC ran. Bytecode consumers include D3D shader creation, input layouts or validation. Phases are part of preparation time and may overlap enclosing passes. Background compilation is shown separately in this report. This is a correlation with the incident, not proof of its cause.</p>" +
			                   "<div class=\"scroll\"><table><thead><tr><th>Shader / entry / profile</th><th>Bytecode source</th><th>Total</th><th>Compiler</th><th>Consumer</th><th>Succeeded</th></tr></thead><tbody>";
			const auto& requests = Field(work, "requestsDetail");
			if (requests.is_array())
				for (const auto& request : requests)
					text += "<tr><td>" + Value(Field(request, "source")) + "<br>" + Value(Field(request, "entryPoint")) + " / " + Value(Field(request, "profile")) +
					        "</td><td>" + Value(Field(request, "bytecodeSource")) + "</td><td>" + Ms(Field(request, "elapsedMs")) +
					        "</td><td>" + Ms(Field(Field(request, "cpuPhasesMs"), "compiler")) + "</td><td>" + Ms(Field(Field(request, "cpuPhasesMs"), "bytecodeConsumer")) +
					        "</td><td>" + Value(Field(request, "succeeded")) + "</td></tr>";
			return text + "</tbody></table></div><p>Showing up to eight slowest requests. The JSONL retains full permutation inputs for all captured requests, including frames without a stutter. Journal omissions: " + Value(Field(work, "omittedRequests")) +
			       ". Permutation details complete for this frame: " + Value(Field(work, "permutationDetailsComplete")) + ". Totals include omitted requests.</p><details><summary>Shader variants, retries and exact observations</summary><pre>" + Escape(work.dump(2)) + "</pre></details></details>";
		}
		std::string CaptureDetails(const Json& detail)
		{
			if (detail.is_null())
				return {};
			if (detail.contains("omitted"))
				return "<p>" + Value(detail["omitted"]) + " Frame " + Value(detail["frame"]) + "</p>";
			const auto tableStart = "<div class=\"scroll\"><table><thead><tr><th>Stage</th><th>CPU inclusive</th><th>CPU self</th><th>GPU inclusive</th><th>GPU self</th></tr></thead><tbody>";
			std::string text = "<details><summary>World details at the largest pass increase — frame " + Value(detail["frame"]) + "</summary><p>Selected by " + Value(detail["pass"]) + ". Inclusive stage timings contain nested work and must not be added to pass self times.</p>";
			const auto& runtime = Field(detail, "runtimeDetail");
			if (Flag(Field(runtime, "available"))) {
				text += "<h4>NR CPU stages and shadow uploads</h4><p>CPU wall phases include waits and overlap enclosing pass timings. Missing phases are unmeasured, not zero. Fence waits overlap command acquisition or retirement.</p>";
				const auto phaseTable = [&](const Json& phases) {
					std::string table = "<table><thead><tr><th>CPU phase</th><th>Elapsed</th></tr></thead><tbody>";
					if (phases.is_object())
						for (const auto& [name, value] : phases.items()) table += "<tr><td>" + Escape(name) + "</td><td>" + Ms(value) + "</td></tr>";
					return table + "</tbody></table>";
				};
				const auto& executions = Field(runtime, "nrExecutions");
				if (executions.is_array())
					for (const auto& execution : executions) {
						text += "<p>NR execution " + Value(Field(execution, "ordinal")) + "; source frame " + Value(Field(execution, "sourceWorldFrame")) + "; slot mask " + Value(Field(execution, "slotMask")) + "; succeeded: " + Value(Field(execution, "succeeded")) + ".</p>" + phaseTable(Field(execution, "cpuPhasesMs"));
						text += "<p>Fence waits: " + Value(Field(execution, "cpuWaitCalls")) + ", " + Ms(Field(execution, "cpuWaitMs")) + "; retained backpressure waits: " + Value(Field(execution, "retainedBackpressureCalls")) + ".</p><pre>" + Escape(Field(execution, "regions").dump(2)) + "</pre>";
					}
				const auto& uploads = Field(runtime, "shadowUploads");
				if (uploads.is_array())
					for (const auto& upload : uploads) text += "<p>Shadow-data WRITE_DISCARD upload: " + Value(Field(upload, "bytes")) + " bytes; completed: " + Value(Field(upload, "completedNormally")) + ".</p>" + phaseTable(Field(upload, "cpuPhasesMs"));
				text += "<details><summary>Exact runtime observations and coverage</summary><pre>" + Escape(runtime.dump(2)) + "</pre></details>";
			}
			const auto& grass = Field(detail, "grassUploads");
			if (Flag(Field(grass, "available")))
				text += "<details><summary>Grass upload work and batch reuse</summary><pre>" + Escape(grass.dump(2)) + "</pre></details>";
			const auto& culling = Field(detail, "culling");
			if (Flag(Field(culling, "available")))
				text += "<details><summary>Culling decisions and capacity</summary><pre>" + Escape(culling.dump(2)) + "</pre></details>";
			const auto& batches = Field(detail, "initialBatchesDetail");
			if (!batches.is_null()) {
				text += "<h4>Initial engine batches</h4><p>CPU wall intervals overlap. NativeBatch includes downstream hooks. BatchStep self includes CSX ownership bookkeeping and instrumentation, not a measured lock wait. Unattributed time remains outside observed batch steps. Shader stages include existing hooks; remaining NativeBatch self time includes all unobserved work, including shader calls outside these interfaces or skipped by incomplete coverage. No stacks are collected.</p>";
				const auto& captures = Field(batches, "captures");
				if (captures.is_array())
					for (const auto& capture : captures) {
						text += "<p>Elapsed: " + Ms(Field(capture, "elapsedMs")) + "; unattributed: " + Ms(Field(capture, "unattributedMs")) + "; collection complete: " + Value(Field(capture, "collectionComplete")) + "; batch hook available: " + Value(Field(capture, "batchHookAvailable")) + ".</p>";
						text += CpuStageTable(Field(capture, "stages"));
						text += "<p>Shader observation complete: " + Value(Field(Field(capture, "shaderObservers"), "complete")) + "; observer install/restore: " + Ms(Field(Field(capture, "shaderObservers"), "hookInstallMs")) + " / " + Ms(Field(Field(capture, "shaderObservers"), "hookRestoreMs")) + ". These management costs are included in the root interval, outside NativeBatch.</p>";
						text += "<details><summary>Slowest shader interface calls</summary><pre>" + Escape(Field(capture, "longestShaderCalls").dump(2)) + "</pre></details>";
						text += "<details><summary>Thread accounting, QPC spans and longest batches</summary><pre>" + Escape(capture.dump(2)) + "</pre></details>";
					}
				text += "<p class=\"muted\">Omitted captures: " + Value(Field(batches, "omittedCaptures")) + "; allocation failures: " + Value(Field(batches, "allocationFailures")) + "; unfinished captures: " + Value(Field(batches, "unfinishedCaptures")) + ".</p>";
			}
			for (const auto* kind : { "cubemapDetail", "skylightingDetail" }) {
				const auto& group = Field(detail, kind);
				const auto& captures = Field(group, "captures");
				const bool cube = std::string_view(kind) == "cubemapDetail";
				text += std::string("<h4>") + (cube ? "Engine cubemap captures" : "Skylighting scheduling and stages") + "</h4>";
				if (!captures.is_array() || captures.empty())
					text += "<p class=\"muted\">No detail captures saved for this frame.</p>";
				else
					for (const auto& capture : captures) {
						if (cube) {
							text += "<p>Capture " + Value(Field(capture, "ordinal")) + " · camera " + Value(Field(capture, "cameraName")) + " · caller " + Value(Field(capture, "caller")) + "<br>Requested faces: " + Value(Field(capture, "requestedFaces")) + "; observed faces: " + Value(Field(Field(capture, "faceWork"), "observedFaceCount")) + "; draw observations: " + Value(Field(capture, "drawObservations")) + ".</p>";
							text += tableStart + TimingRow("Engine cubemap capture", Field(capture, "timing")) + "</tbody></table></div>";
							const auto& issue = Field(Field(capture, "timing"), "timestampIssueCpu");
							text += "<p>GPU timestamp issue CPU: begin " + Ms(Field(issue, "beginMs")) + "; end " + Ms(Field(issue, "endMs")) + "; total " + Ms(Field(issue, "totalMs")) + " (" + Value(Field(issue, "state")) + "). These D3D11 calls are outside this capture's CPU interval, may overlap enclosing CPU scopes, and are not GPU execution time. Do not add them to frame totals.</p>";
						} else {
							text += "<p>Decision: " + Value(Field(capture, "decision")) + " · kind: " + Value(Field(capture, "captureKind")) + " · completed: " + Value(Field(capture, "completed")) + "</p><p>Scheduling conditions: <code>" + Value(Field(capture, "conditions")) + "</code></p>";
							text += tableStart;
							const auto& stages = Field(capture, "stages");
							if (stages.is_object())
								for (const auto& [name, timing] : stages.items()) text += TimingRow(name, timing);
							text += "</tbody></table></div>";
							const auto& setup = Field(capture, "setupCpu");
							if (setup.is_object()) {
								text += "<h5>Mask setup CPU breakdown</h5><p>Engine call: " + Ms(Field(setup, "elapsedMs")) + "; unattributed: " + Ms(Field(setup, "unattributedMs")) + "; collection complete: " + Value(Field(setup, "collectionComplete")) + "; omitted scopes: " + Value(Field(setup, "omittedScopes")) + ".</p>";
								text += CpuStageTable(Field(setup, "stages"));
								if (!Field(setup, "propertyTimingStride").is_null())
									text += "<p>Geometry counts include every visit. Property timing samples one in " + Value(Field(setup, "propertyTimingStride")) + " visits, rotating between captures. Sample times and maxima describe only timed calls, without extrapolation. The full engine-call interval remains measured; unattributed time is unavailable when property calls are untimed.</p>";
								text += "<p>Nested inclusive times overlap. Self times exclude measured children; remaining engine work is not automatically traversal or batch preparation. Hook management is outside the engine interval: install " + Ms(Field(setup, "hookInstallMs")) + ", restore " + Ms(Field(setup, "hookRestoreMs")) + ". Geometry outcomes: <code>" + Value(Field(setup, "geometryOutcomes")) + "</code>.</p>";
							}
						}
						text += "<details><summary>Inputs, work counts and availability</summary><pre>" + Escape(capture.dump(2)) + "</pre></details>";
					}
				if (!group.is_null())
					text += "<p class=\"muted\">Omitted captures: " + Value(Field(group, "omittedCaptures")) + "; allocation failures: " + Value(Field(group, "allocationFailures")) + ".</p>";
			}
			return text + "<p class=\"muted\">An engine cubemap capture does not establish that Dynamic Cubemaps or water caused it. Requested faces, observed draw work and input scene roots do not establish completed geometry or the consumer’s purpose.</p></details>";
		}
	}

	std::string Html(const Model& model, std::stop_token stop)
	{
		if (stop.stop_requested())
			throw std::runtime_error("HTML generation cancelled during shutdown.");
		if (!std::isfinite(model.frequency) || model.frequency <= 0)
			throw std::runtime_error("Report clock is unavailable.");
		const std::string style = std::string(Document::ChartStyle()) + R"css(
.summary-grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(170px,1fr));gap:16px}.stat{padding:18px;border:1px solid var(--line);border-radius:8px;background:var(--control)}.stat strong{display:block;font-size:28px;color:var(--accent)}.stat small{display:block;margin-top:8px}.timeline{--series:var(--series-0);margin:24px 0}.timeline h3{margin:8px 0}.timeline svg{width:100%;height:100px;background:var(--control);border-radius:6px}.timeline circle{vector-effect:non-scaling-stroke}.trigger-dot{fill:var(--series);stroke:var(--text);stroke-width:1.5}.axis{display:flex;justify-content:space-between;font-size:12px;color:var(--muted)}.bars{min-width:170px;width:23%}.paired-bars .bar-chart{height:16px;display:block;margin:3px 0}.baseline{--series:var(--muted)}tr{--series:var(--series-0)}.pass-name{max-width:330px;overflow-wrap:anywhere}.increase{color:var(--accent);font-weight:600}td{font-variant-numeric:tabular-nums}code{overflow-wrap:anywhere}h3 small{font-weight:400;font-size:13px}.incident-index td:first-child{white-space:nowrap}.source-info{line-height:1.7}.empty{padding:30px;text-align:center}.color-1{--series:var(--series-1)}.color-2{--series:var(--series-2)}.color-3{--series:var(--series-3)}.color-4{--series:var(--series-4)}
)css";
		std::string text = Document::Begin("Stutter report", "See when CPU and GPU timings changed, then compare the rendering passes behind each incident.", model.header, style);
		const auto& part = Field(model.header, "part");
		if (part.is_object()) {
			text += "<p class=\"comparison-notice\">Recording part " + Value(Field(part, "number")) + ". Charts and saved-frame counts cover this file. Processed-frame, detected-incident and health counters are cumulative for the session and must not be added across parts. Incidents and shader jobs can span adjacent files.";
			text += PartLink(Field(part, "previousFile"), "Previous part") + PartLink(Field(Field(model.footer, "part"), "nextFile"), "Next part") + "</p>";
			const auto rejected = Identity(Field(Field(model.footer, "part"), "rejectedRecords"));
			if (rejected)
				text += "<p class=\"comparison-notice\">Storage stopped the recording; " + std::to_string(rejected) + " tail records were not saved.</p>";
		}
		text += "<p class=\"muted\">" + Value(Field(model.header, "started")) + " · " + (Flag(Field(model.header, "vr")) ? "Skyrim VR" : "Skyrim SE / AE") + " · finished: " + Value(Field(model.footer, "reason")) + "</p><div class=\"summary-grid\">";
		for (const auto& [value, label] : std::array<std::pair<Json, const char*>, 4>{ { { Field(model.footer, "incidents"), "Detected incidents" }, { model.triggeredFrames, "Saved trigger frames" }, { model.savedFrames, "Saved context + trigger frames" }, { Field(model.footer, "frames"), "Processed engine frames" } } })
			text += "<div class=\"stat\"><strong>" + Value(value) + "</strong><small>" + label + "</small></div>";
		text += "</div><details><summary>Detection settings, coverage and recording health</summary>" + Thresholds(model) + "<p class=\"source-info\">CSX CPU/GPU totals cover instrumented pass self times. OpenVR CPU covers render/submission and compositor CPU; OpenVR GPU uses its reported render GPU time. Engine update covers the main update call including waits, not every game thread. SE/AE Present CPU excludes the Present call; Present GPU covers the D3D11 timestamp interval. These sources overlap and must not be added. Recording adds profiling overhead.</p><p>Missing or incomplete samples are not zero. Only finalized JSONL data is used; intervals retained as unclassified at stop: " + std::to_string(model.unclassifiedUpdates) + ". The JSONL is the complete export; HTML retains at most 128 incidents, 32 pass increases per domain and 1,024 timeline points per source.</p><div class=\"metadata\"><details open><summary>Settings and source definitions</summary><pre>" + Escape(model.header.dump(2)) + "</pre></details><details open><summary>Final counters and data gaps</summary><pre>" + Escape(model.footer.dump(2)) + "</pre></details></div></details>";
		std::string gaps;
		for (const auto& [key, label] : std::array<std::pair<const char*, const char*>, 13>{ { { "externalGpuDropped", "dropped external GPU contributions" }, { "droppedPackets", "dropped packets" }, { "unmatchedTimingPackets", "unmatched timing packets" },
				 { "incompleteCpuFrames", "incomplete CPU frames" }, { "incompleteGpuFrames", "incomplete GPU frames" },
				 { "incompleteFlatCpuFrames", "incomplete Present CPU frames" }, { "incompleteFlatGpuFrames", "incomplete Present GPU frames" },
				 { "nativeFrameIndexGaps", "missing OpenVR frame IDs" }, { "nativeUnavailableFrames", "frames without OpenVR history" },
				 { "engineUpdateLost", "lost engine updates" }, { "engineEligibilityUnknown", "unclassified engine updates" },
				 { "worldDetailSkippedScopes", "skipped detail scopes" }, { "engineUpdateUndrained", "engine updates retained only in JSONL" } } }) {
			const auto& count = Field(model.footer, key);
			if (Number(count).value_or(0) > 0)
				gaps += Value(count) + " " + label + "; ";
		}
		if (!gaps.empty())
			text += "<p class=\"comparison-notice\">Coverage gaps: " + gaps + "see recording health above. Missing work can limit the explanation of a spike.</p>";
		if (!Field(model.footer, "failure").is_null())
			text += "<p class=\"comparison-notice\">Recording reported a failure: " + Value(Field(model.footer, "failure")) + ". This report may cover only part of the recording.</p>";
		if (model.omittedIncidents)
			text += "<p class=\"comparison-notice\">Additional incidents exceed the HTML limit. All saved incidents remain in the JSONL.</p>";
		text += ShaderJobs(model, stop);
		if (model.externalGpuSamples) {
			text += "<section><h2>Completed external GPU samples</h2><p>Retained queue contributions in this part: " + std::to_string(model.externalGpuSamples) +
			        "; session observations: " + Value(Field(model.footer, "externalGpuObserved")) + "; dropped contributions: " + Value(Field(model.footer, "externalGpuDropped")) +
			        ". The largest 32 individual contributions are shown below. Sum contributions with the same pass, capture epoch and source frame across all JSONL parts for a frame total. These overlap D3D11 timing and must not be added to it. Unresolved or failed GPU queries are not measurements; recording does not wait for them at shutdown.</p><pre>" +
			        Escape(Json(model.externalGpuPeaks).dump(2)) + "</pre></section>";
		}
		if (model.incidents.empty())
			text += "<section class=\"run empty\"><h2>No incidents detected</h2><p>No trigger frames were saved. Check recording health and thresholds above; this does not prove that no perceptible stutter occurred.</p></section>";
		else {
			text += Timeline(model);
			text += "<section class=\"run incident-index\"><h2>Recorded incidents</h2><p class=\"muted\">Times span first to last trigger frame, not continuous hitch duration. Closely spaced triggers can belong to one incident.</p><div class=\"scroll\"><table><thead><tr><th>Incident</th><th>Trigger window</th><th>Trigger frames</th><th>Timing triggers</th><th>OpenVR events</th></tr></thead><tbody>";
			const auto names = Names(model);
			for (const auto& incident : model.incidents) {
				const auto id = std::to_string(incident.id);
				text += "<tr><td><a href=\"#incident-" + id + "\">Incident " + id + " ↓</a></td><td>" + Seconds(model, incident.first) + " – " + Seconds(model, incident.last) + "</td><td>" + std::to_string(incident.frames) + "</td><td>";
				for (size_t i = 0; i < kSources; ++i)
					if (incident.jumps[i] || incident.caps[i])
						text += names[i] + ": " + Reasons(incident, i) + "<br>";
				text += "</td><td>" + (Flag(Field(model.header, "vr")) ? std::to_string(incident.drops) + " dropped; " + std::to_string(incident.mispresentations) + " mispresentation increases" : "Not applicable") + "</td></tr>";
			}
			text += "</tbody></table></div></section>";
			for (const auto& incident : model.incidents) {
				if (stop.stop_requested())
					throw std::runtime_error("HTML generation cancelled during shutdown.");
				text += "<section class=\"run\" id=\"incident-" + std::to_string(incident.id) + "\"><div class=\"eyebrow\">" + Seconds(model, incident.first) + " – " + Seconds(model, incident.last) + "</div><h2>Incident " + std::to_string(incident.id) + "</h2>" + Sources(model, incident);
				for (size_t domain = 0; domain < 2; ++domain) text += Passes(model, incident, domain) + CaptureDetails(incident.details[domain]);
				text += ShaderPreparation(incident.shaderPreparation);
				text += "</section>";
				if (text.size() > 32 * 1024 * 1024)
					throw std::runtime_error("HTML report exceeds its 32 MiB limit; JSONL remains available.");
			}
		}
		if (text.size() > 32 * 1024 * 1024)
			throw std::runtime_error("HTML report exceeds its 32 MiB limit; JSONL remains available.");
		return text + "</main></body></html>";
	}
}
