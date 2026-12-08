#include "AdvancedSettingsRenderer.h"
#include "FeatureListRenderer.h"
#include "Menu/SettingsPage.h"
#include "Menu/SettingsSearch.h"
#include "SettingsActions.h"
#include "SettingsTabRenderer.h"
#include "Utils/WinApi.h"

#include <algorithm>
#include <cfloat>
#include <format>
#include <imgui.h>
#include <imgui_stdlib.h>
#include <thread>
#include <utility>

#include "CSEditor/EditorWindow.h"
#include "FeatureIssues.h"
#include "Features/PerformanceOverlay/ABTesting/ABTesting.h"
#include "Features/RenderDoc.h"
#include "Features/ReverseZ.h"
#include "Features/VR.h"
#include "Fonts.h"
#include "Globals.h"
#include "Menu.h"
#include "MenuDevBenchBridge.h"
#include "ShaderCache.h"
#include "ShaderCompilationSchedulingPolicy.h"
#include "State.h"
#include "Util.h"
#include "Utils/Format.h"
#include "Utils/ShaderCachePack.h"
#include "Utils/TracyZones.h"
#include "Utils/UI.h"

#ifdef DEVBENCH_BRIDGE_ENABLED
#	include "Diagnostics/NvPerf.h"
#endif

namespace
{
	std::string HardwareCounterSummary()
	{
#ifdef DEVBENCH_BRIDGE_ENABLED
		const auto device = NvPerf::GetDeviceInfo();
		if (!device.built)
			return "Not included in this build";
		if (!device.probed)
			return "Open the counter panel to check GPU support";
		if (!device.available || !device.gpuSupported)
			return "Unavailable; open for details";
		return "GPU supported; D3D11 counters";
#else
		return "Requires a developer build";
#endif
	}

	const char* DevBenchSummary()
	{
		if (!MenuDevBenchBridge::IsBuilt())
			return "Requires a developer build";
		return MenuDevBenchBridge::IsRegistered() ? "CSX menu controls registered" : "CSX menu controls not registered";
	}
}

void AdvancedSettingsRenderer::RenderAdvancedSettings()
{
	RenderPage({});
}

void AdvancedSettingsRenderer::RenderRenderDocSettings(const std::function<void()>& a_draw)
{
	RenderPage(a_draw);
}

void AdvancedSettingsRenderer::RenderPage(const std::function<void()>& a_renderDoc)
{
	const MenuUI::FeatureScope builtinScope(nullptr);
	const bool overview = MenuUI::SettingsPage::Selected("DevTools") == "overview";
	const auto tool = [](const char* id, const char* title, const char* description, std::string summary) {
		MenuUI::Section section{ id, title, description, std::move(summary) };
		section.showCompactSummary = true;
		return section;
	};
	MenuUI::SettingsPage page("DevTools", { tool("renderdoc", "RenderDoc", "Capture frames, inspect storage use, and manage recorded files.", overview ? std::string(globals::features::renderDoc.GetSettingsHeaderStatus().label) : "Frame captures and recorded files"), tool("nsightperf", "Nsight Perf", "Inspect NVIDIA D3D11 hardware counters.", overview ? HardwareCounterSummary() : "NVIDIA hardware counters"), tool("devbench", "DevBench", "Inspect availability of CSX automation controls.", DevBenchSummary()), { "shaders", "Shaders & Cache", "Configure shader compilation and cache behaviour.", "Compilation, flags and file watching" }, { "shader_debug", "Shader Debug", "Inspect active shaders, replacements and blocking.", "Active shaders and replacement controls" }, { "testing", "Testing", "Compare controlled settings and test scenes.", "Controlled A/B tests and scene preparation" }, { "logging", "Logging", "Choose logging and inspect runtime state.", "Developer mode, logs and runtime data" }, { "vr_diagnostics", "VR Diagnostics", "Inspect headset and controller diagnostics.", "Headset, controller and input state", globals::game::isVR } }, "Dev Tools", "Capture frames and hardware counters, inspect automation, or manage and test shaders.");
	if (a_renderDoc) {
		if (page.Is("renderdoc")) {
			const MenuUI::SettingsSearch::PageScope searchScope("DevTools");
			a_renderDoc();
		} else if (MenuUI::SettingsPage::Selected("DevTools") != "renderdoc")
			globals::menu->SelectFeatureMenu(FeatureListRenderer::GetBuiltInPageMenuEntryId("DevTools"));
		return;
	}
	if (page.Is("nsightperf")) {
		const MenuUI::SettingsSearch::PageScope searchScope("DevTools");
		MenuUI::SectionHeading("Nsight Perf", "NVIDIA D3D11 counters use live frames and perturb timing. D3D12 NR eye queues are not measured. Detach RenderDoc before capturing.");
#ifdef DEVBENCH_BRIDGE_ENABLED
		NvPerf::DrawSettings();
#else
		MenuUI::AvailabilityNotice("Hardware counters require a developer build with DevBench and Nsight Perf support.");
#endif
	}
	if (page.Is("devbench")) {
		MenuUI::SectionHeading("DevBench", DevBenchSummary());
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (MenuDevBenchBridge::IsRegistered()) {
			ImGui::TextWrapped("CSX menu controls are registered with the DevBench host. Registration does not indicate that a client is connected or a recording is active.");
			ImGui::TextWrapped("Use communityshaders.menu: ui_status lists available pages and sections; open_feature and select_tab navigate without changing settings. search_settings finds controls; reveal_setting reveals them without activating them.");
			ImGui::TextWrapped("For hardware-counter captures, query communityshaders.nvperf status to check availability before requesting a capture.");
		} else {
			MenuUI::AvailabilityNotice("CSX menu controls were not registered. Check that the DevBench host is installed and loaded, then restart the game. CSX.log records registration failures.");
		}
#else
		MenuUI::AvailabilityNotice("DevBench automation is not included in this build. Use a developer build with the DevBench bridge enabled.");
#endif
	}
	if (page.Is("vr_diagnostics"))
		VR::DrawInterfaceDiagnostics();
	if (page.Is("shaders")) {
		RenderShaderCacheStatus();
		SettingsTabRenderer::RenderShaderSettings();
		RenderShadersSection();
	}
	if (page.Is("shader_debug")) {
		SettingsTabRenderer::RenderDeveloperShortcuts();
		RenderShaderReplacementTable();
		if (globals::state->IsDeveloperMode())
			RenderShaderBlockingPanel();
		else if (MenuUI::AvailabilityNotice("Active-shader inspection requires Debug or Trace logging.", "Open Logging"))
			MenuUI::SettingsPage::Select("DevTools", "logging");
	}
	if (page.Is("logging"))
		RenderDiagnosticsSection();
	if (page.Is("renderdoc")) {
		globals::menu->SelectFeatureMenu(globals::features::renderDoc.GetShortName());
	}

	if (page.Is("testing"))
		RenderTestingSection();
}

// -----------------------------------------------------------------------------
// Shaders tab
// -----------------------------------------------------------------------------

void AdvancedSettingsRenderer::RenderShaderCacheStatus()
{
	auto* shaderCache = globals::shaderCache;
	if (!shaderCache) {
		Util::Text::WrappedWarning("Shader cache status is not available yet.");
		return;
	}
	using InstallationIssue = Util::ShaderCachePack::InstallationIssue;
	const auto installationIssue = shaderCache->GetDiskCacheInstallationIssue();
	if (installationIssue == InstallationIssue::NotChecked) {
		MenuUI::AvailabilityNotice("Shader cache installation has not been checked yet.");
		return;
	}
	if (Util::ShaderCachePack::RequiresInstallationRepair(installationIssue)) {
		if (installationIssue == InstallationIssue::InvalidPack) {
			MenuUI::SectionHeading("Shader Cache Unavailable");
			Util::Text::WrappedWarning("CSX could not validate or open the installed shader cache.");
		} else {
			MenuUI::SectionHeading("Wrong Shader Cache Installed");
			Util::Text::WrappedWarning(installationIssue == InstallationIssue::FlatCacheInVR ?
										   "This shader cache was built for Skyrim SE/AE, but you are running Skyrim VR." :
										   "This shader cache was built for Skyrim VR, but you are running Skyrim SE/AE.");
		}
		ImGui::TextWrapped("%s", "Shaders compiled in this session cannot be saved. They will need to compile again after restarting until the cache installation is repaired.");
		ImGui::Spacing();
		if (installationIssue == InstallationIssue::InvalidPack) {
			ImGui::TextWrapped("%s", "Check CSX.log for the cause. Resolve any file-access or compatibility issue, or reinstall the matching shader cache from the CSX installer, then restart the game.");
		} else {
			ImGui::TextWrapped("%s", installationIssue == InstallationIssue::FlatCacheInVR ?
										 "Reinstall the Skyrim VR shader cache from the CSX installer, then restart the game." :
										 "Reinstall the Skyrim SE/AE shader cache from the CSX installer, then restart the game.");
		}
		return;
	}
	const auto flags = shaderCache->GetRollbackFlags();
	if (!flags.diskCacheHeld && !flags.featureSetChanged &&
		!flags.featureSetRevertPending && !flags.previousDiskCacheAvailable) {
		ImGui::TextDisabled("Shader cache ready.");
		Util::AddTooltip("Your shader cache matches the current feature setup. No cache action is needed.");
		return;
	}

	const auto rollback = shaderCache->GetRollbackState();
	const bool featureSetChanged = rollback.flags.featureSetChanged;
	const bool revertPending = rollback.flags.featureSetRevertPending;
	const bool featureSetCacheBackedUp = rollback.flags.featureSetCacheBackedUp;
	const bool featureSetCacheSelectivelySeeded = rollback.flags.featureSetCacheSelectivelySeeded;
	const bool previousCacheAvailable = rollback.flags.previousDiskCacheAvailable;
	const bool cacheHeld = rollback.flags.diskCacheHeld && !featureSetChanged && !revertPending;
	const bool featureChangeHeld = rollback.flags.diskCacheHeld && featureSetChanged && !featureSetCacheBackedUp;

	MenuUI::SectionHeading("Shader Cache Changes");

	if (revertPending) {
		Util::Text::Warning("Cache restored; restart required");
		Util::AddTooltip("Restart the game to use the restored shader cache and earlier feature setup.");
		return;
	}

	const char* summaryText = "A previous cache is available. Restore it if you want to go back to the earlier feature setup.";
	const char* actionText = "To go back, restore the previous cache and restart:";
	if (cacheHeld) {
		summaryText = "Saved shader cache cannot be used because a required feature is missing or failed to load.";
		actionText = "Check CSX > Feature Issues if present. Fix the install and restart to use the saved cache, or rebuild for this setup if the change was intentional:";
	} else if (featureChangeHeld) {
		summaryText = "Feature setup changed; no usable previous cache could be kept. CSX is compiling this session's shaders and will rebuild the cache when finished.";
		actionText = "Restore unavailable: no usable previous cache was kept. Let compilation finish to rebuild for this setup.";
	} else if (featureSetChanged && featureSetCacheBackedUp) {
		if (!featureSetCacheSelectivelySeeded) {
			summaryText = "Feature setup changed. The complete previous cache was saved, but individual shader families could not be retained safely. The active cache is rebuilding.";
			actionText = previousCacheAvailable ?
			                 "Let rebuilding finish; the previous cache can then be restored." :
			                 "Let compilation finish so CSX can verify the saved previous cache.";
		} else if (previousCacheAvailable) {
			summaryText = "Feature setup changed. Unaffected shaders were kept and the complete previous cache saved. Only affected shaders are compiling. Restore becomes available when compilation finishes.";
		} else {
			summaryText = "Feature setup changed. Unaffected shaders were kept; only affected shaders are compiling. Restore availability is checked after compilation finishes.";
			actionText = "Let compilation finish so CSX can verify the saved previous cache.";
		}
	} else if (featureSetChanged) {
		summaryText = "Feature setup changed. CSX is building a new cache; no previous cache is available to restore.";
		actionText = "Let compilation finish to rebuild the cache for the current setup.";
	}

	ImGui::TextWrapped("%s", summaryText);
	ImGui::Spacing();

	using MismatchKind = Util::CacheInvalidation::CacheMismatch::Kind;
	const auto& mismatches = (cacheHeld || featureChangeHeld) ? rollback.cacheMismatches :
	                                                            rollback.previousCacheMismatches;
	for (const auto& mismatch : mismatches) {
		const char* detail = mismatch.detail.c_str();
		if (mismatch.kind == MismatchKind::EnabledFlip) {
			if (cacheHeld) {
				detail = mismatch.nowPresent ?
				             "enabled now, but missing from the saved cache" :
				             "in the saved cache, but missing or failed now";
			} else {
				detail = mismatch.nowPresent ?
				             "enabled now; previous cache had it disabled" :
				             "disabled now; previous cache had it enabled";
			}
		}
		ImGui::BulletText("%s: %s", mismatch.feature.c_str(), detail);
	}
	ImGui::Spacing();

	ImGui::TextWrapped("%s", actionText);

	if (!cacheHeld && !featureChangeHeld) {
		const bool restoreDisabled = shaderCache->IsCompiling() || !previousCacheAvailable || (featureSetChanged && !featureSetCacheBackedUp);
		if (restoreDisabled)
			ImGui::BeginDisabled();

		const bool restoreClicked = ImGui::Button("Restore Previous Cache");
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::TextUnformatted("Go back to the earlier shader setup. Restart required.");
		}
		if (restoreClicked)
			shaderCache->RestorePreviousDiskCache();

		if (restoreDisabled)
			ImGui::EndDisabled();

		if (shaderCache->IsCompiling())
			ImGui::TextDisabled("Available after shader compilation finishes.");
	}

	if (cacheHeld) {
		if (ImGui::Button("Rebuild Cache for Current Features")) {
			shaderCache->AcceptCacheRebuild();
		}
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::TextUnformatted("Keep the current feature setup and rebuild shaders for it.");
		}
	}
}

void AdvancedSettingsRenderer::RenderShadersSection()
{
	RenderShaderCompileFlags();

	RenderShaderThreading();

	RenderShaderCacheControls();

	RenderShaderCompileStatistics();
}

void AdvancedSettingsRenderer::RenderShaderCompileFlags()
{
	auto shaderCache = globals::shaderCache;

	MenuUI::SectionHeading("Compile Flags");

	// Keep drafts private until application; a hidden field abandons its draft.
	static std::string shaderDefines;
	static std::string appliedDefines;
	static bool editingDefines = false;
	static uint32_t lastDefinesFrame = 0;
	const auto frame = globals::state->frameCount;
	if (!editingDefines || (frame != lastDefinesFrame && frame != lastDefinesFrame + 1u)) {
		shaderDefines = globals::state->GetShaderDefinesSnapshot()->authoredText;
		appliedDefines = shaderDefines;
	}
	lastDefinesFrame = frame;
	const bool applyDefines = Util::Widgets::InputText("Shader Defines", &shaderDefines, ImGuiInputTextFlags_EnterReturnsTrue);
	editingDefines = ImGui::IsItemActive();
	if ((applyDefines || ImGui::IsItemDeactivatedAfterEdit()) &&
		!ImGui::IsKeyPressed(ImGuiKey_Escape, false) && shaderDefines != appliedDefines) {
		const auto previousDefines = globals::state->GetShaderDefinesSnapshot();
		if (shaderDefines != previousDefines->authoredText) {
			globals::state->SetDefines(shaderDefines);
			if (globals::state->GetShaderDefinesSnapshot()->canonicalText != previousDefines->canonicalText)
				shaderCache->Clear();
		}
		appliedDefines = shaderDefines;
	}
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("Semicolon-separated shader defines; leave empty to clear. Press Enter or leave the field to apply. Closing this page discards unapplied edits. Compute shaders need a restart to recompile.");
	}

	// Half-precision (partial precision) shader compile flag
	bool partialPrecision = globals::state->enablePartialPrecision.load(std::memory_order_relaxed);
	if (Util::Widgets::Checkbox("Half Precision (Partial Precision)", &partialPrecision)) {
		globals::state->enablePartialPrecision.store(partialPrecision, std::memory_order_relaxed);
		// Force a recompile so the flag actually takes effect on subsequent shader builds.
		shaderCache->Clear();
	}
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text(
			"Allows less precise graphics calculations, which may change performance or image quality. Off keeps normal precision. Changing this rebuilds affected shaders.");
	}

	// Avoid flow control compiler flag (transient — not saved to config because the
	// right setting depends on the current scene, not the user).
	bool avoidFlowControl = globals::state->enableAvoidFlowControl.load(std::memory_order_relaxed);
	if (Util::Widgets::Checkbox("Avoid Flow Control", &avoidFlowControl)) {
		globals::state->enableAvoidFlowControl.store(avoidFlowControl, std::memory_order_relaxed);
		// Force a recompile so the flag actually takes effect on subsequent shader builds.
		shaderCache->Clear();
	}
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text(
			"Asks graphics effects to calculate alternatives instead of skipping unused work. May improve or worsen performance. Resets each launch; changing it rebuilds affected shaders.");
	}
}

void AdvancedSettingsRenderer::RenderShaderThreading()
{
	auto shaderCache = globals::shaderCache;

	MenuUI::SectionHeading("Threading");

	// Pool capacity enforces the same CPU headroom for both compilation modes.
	const int32_t poolThreads = static_cast<int32_t>(shaderCache->compilationPool.get_thread_count());
	const int32_t maxThreads = std::max(1, poolThreads);

	const auto previousLimits = shaderCache->GetCompilationThreadLimits();
	auto normalThreads = std::clamp(previousLimits.first, 1, maxThreads);
	auto backgroundThreads = std::clamp(previousLimits.second, 1, maxThreads);
	Util::Widgets::SliderInt("Compiler Threads", &normalThreads, 1, maxThreads, "%d", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text(
			"Startup shader workers. Default: %d%% of logical processors. Maximum: %d%%, rounded down, with at least one worker. Higher values may finish sooner but leave less capacity for other programs.",
			ShaderCompilationSchedulingPolicy::kStartupCompilationCpuSharePercent,
			ShaderCompilationSchedulingPolicy::kMaximumCompilationCpuSharePercent);
	}
	Util::Widgets::SliderInt("Background Compiler Threads", &backgroundThreads, 1, maxThreads, "%d", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text(
			"Background shader workers. Default: half the logical processors on the highest efficiency class (including SMT). Maximum: %d%% of all logical processors, rounded down, with at least one worker. More workers may increase frame-time variation.",
			ShaderCompilationSchedulingPolicy::kMaximumCompilationCpuSharePercent);
	}

	if (normalThreads != previousLimits.first || backgroundThreads != previousLimits.second)
		shaderCache->SetCompilationThreadLimits(normalThreads, backgroundThreads);

	auto& menuSettings = globals::menu->GetSettings();
	Util::Widgets::Checkbox("Background Compile on Boot", &menuSettings.BackgroundShaderCompilationOnBoot);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text(
			"Open the menu immediately; compile shaders in the background at startup. Skips waiting, not compilation. Applies next launch; default off.");
	}

	if (globals::game::isVR) {
		Util::Widgets::Checkbox("Show Compilation HUD in VR", &menuSettings.ShowCompilationHUDInVR);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text(
				"On: show compilation status in HMD and desktop. Off (default): desktop only.");
		}
	}
	SettingsTabRenderer::RenderShaderShortcuts();
}

void AdvancedSettingsRenderer::RenderShaderCacheControls()
{
	auto shaderCache = globals::shaderCache;

	MenuUI::SectionHeading("Cache & File Watcher");
	SettingsTabRenderer::RenderShaderCacheActions();

	// File Watcher option
	bool useFileWatcher = shaderCache->UseFileWatcher();
	if (Util::Widgets::Checkbox("Enable File Watcher", &useFileWatcher)) {
		shaderCache->SetFileWatcher(useFileWatcher);
	}
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text(
			"Automatically recompile shaders on file change. "
			"Intended for development.");
	}

	// Dump Shaders option
	bool useDump = shaderCache->IsDump();
	if (Util::Widgets::Checkbox("Dump Shaders", &useDump)) {
		shaderCache->SetDump(useDump);
	}
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("Dump shaders at startup for reverse engineering. Unneeded for normal use.");
	}

	MenuUI::DrawGlobalSettingsButton(MenuUI::GlobalSettingsAction::ClearShaderCache, "Clear Shader Cache", { -1, 0 });
	if (auto count = shaderCache->GetLastScopedClearCount(); count > 0) {
		ImGui::TextDisabled(
			"Last smart clear: %zu shader(s) (%.1f ms)",
			count,
			shaderCache->GetLastScopedClearMs());
	}
}

void AdvancedSettingsRenderer::RenderShaderReplacementTable()
{
	auto state = globals::state;

	MenuUI::SectionHeading("Replace Original Shaders");
	ImGui::BeginDisabled(globals::features::reverseZ.IsActive());
	const SKSE::stl::scope_exit restoreDisabled([]() noexcept { ImGui::EndDisabled(); });
	if (globals::features::reverseZ.IsActive())
		ImGui::TextUnformatted("Reverse Z requires shader replacements. Disable Reverse Z and restart to change them.");

	if (ImGui::BeginTable("##ReplaceToggles", 3, ImGuiTableFlags_SizingStretchSame)) {
		globals::state->ForEachShaderTypeWithIndex([&](auto type, int classIndex) {
			ImGui::TableNextColumn();

			if (!(SIE::ShaderCache::IsSupportedShader(type) || state->IsDeveloperMode())) {
				ImGui::BeginDisabled();
				Util::Widgets::Checkbox(std::format("{}", magic_enum::enum_name(type)).c_str(), &state->enabledClasses[classIndex]);
				ImGui::EndDisabled();
			} else
				Util::Widgets::Checkbox(std::format("{}", magic_enum::enum_name(type)).c_str(), &state->enabledClasses[classIndex]);
		});
		if (state->IsDeveloperMode()) {
			Util::Widgets::Checkbox("Vertex", &state->enableVShaders);
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::Text(
					"Replace vertex shaders for the types above. Off uses vanilla shaders for developer comparisons.");
			}

			Util::Widgets::Checkbox("Pixel", &state->enablePShaders);
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::Text(
					"Replace pixel shaders for the types above. Off uses vanilla shaders for developer comparisons.");
			}

			Util::Widgets::Checkbox("Compute", &state->enableCShaders);
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::Text(
					"Replace compute shaders for the types above. Off uses vanilla shaders for developer comparisons.");
			}
		}
		ImGui::EndTable();
	}
}

void AdvancedSettingsRenderer::RenderShaderCompileStatistics()
{
	auto shaderCache = globals::shaderCache;

	if (!ImGui::TreeNodeEx("Statistics")) {
		return;
	}

	ImGui::Text("Shader Compiler : %s", shaderCache->GetShaderStatsString().c_str());

	// Derived parallelism metrics are computed lazily on demand and only shown
	// once compilation has completed to avoid per-frame analysis while compiling.
	if (!shaderCache->IsCompiling()) {
		auto parallelism = shaderCache->GetParallelismStats();
		if (parallelism.has_value()) {
			const auto& p = parallelism.value();
			ImGui::Spacing();
			ImGui::TextDisabled("Parallelism (derived from %zu compiled tasks)", p.sampleCount);
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::Text("Computed lazily from the last completed build.");
				ImGui::Text("Only evaluated when this Statistics section is open.");
			}
			ImGui::Text("Work (W, sum of task wall times): %s", Util::FormatDuration(p.workMs).c_str());
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::Text("Total compile work: sum of all per-shader wall-clock compile times.");
				ImGui::Text("This is not CPU time; it is accumulated task elapsed time.");
				ImGui::Text("Equivalent serial time on one worker if overhead stayed the same.");
			}
			ImGui::Text("Span (S, longest): %s", Util::FormatDuration(p.spanMs).c_str());
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::Text("Critical-path lower bound, approximated by the single slowest shader.");
				ImGui::Text("Even infinite cores cannot finish faster than this.");
			}
			ImGui::Text("Makespan (T_p): %s", Util::FormatDuration(p.makespanMs).c_str());
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::Text("Observed wall-clock duration for the full shader build.");
			}
			ImGui::Text("Queue wait (avg/max): %s / %s",
				Util::FormatDuration(p.avgQueueWaitMs).c_str(),
				Util::FormatDuration(p.maxQueueWaitMs).c_str());
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::Text("Time spent waiting in the ready queue before a worker started compilation.");
				ImGui::Text("Useful for identifying scheduler-induced delay separate from compile cost.");
			}
			ImGui::Text("Average parallelism (W/S): %.2fx", p.avgParallelism);
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::Text("Average useful concurrency in this workload.");
				ImGui::Text("Roughly the worker count where adding more cores gives diminishing returns.");
			}
			ImGui::Text("Infinite-core efficiency (S/T_p): %.1f%%", 100.0 * p.infiniteCoreEfficiency);
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::Text("How close runtime is to the infinite-core lower bound.");
				ImGui::Text("100%% means T_p == S.");
			}
			ImGui::Text("Infinite-core gap: %.1f%%", p.infiniteCoreGapPercent);
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::Text("Distance from ideal infinite-core time.");
				ImGui::Text("Defined as 100 * (1 - S / T_p). Lower is better.");
			}

			ImGui::Spacing();
			ImGui::TextDisabled("Infinite-core efficiency");
			float efficiency = static_cast<float>(std::clamp(p.infiniteCoreEfficiency, 0.0, 1.0));
			ImGui::ProgressBar(efficiency, ImVec2(-1.0f, 0.0f), std::format("{:.1f}% efficient / {:.1f}% gap", 100.0 * p.infiniteCoreEfficiency, p.infiniteCoreGapPercent).c_str());

			ImGui::Spacing();
			ImGui::TextDisabled("Relative durations (normalized)");
			double maxMs = std::max({ p.workMs, p.spanMs, p.makespanMs, 1.0 });
			auto drawRelativeBar = [maxMs](const char* label, double value) {
				float ratio = static_cast<float>(std::clamp(value / maxMs, 0.0, 1.0));
				ImGui::TextUnformatted(label);
				ImGui::SameLine();
				ImGui::ProgressBar(ratio, ImVec2(-1.0f, 0.0f), std::format("{} ({:.1f}%)", Util::FormatDuration(value), 100.0 * ratio).c_str());
			};
			drawRelativeBar("Span (S)", p.spanMs);
			drawRelativeBar("Makespan (T_p)", p.makespanMs);
			drawRelativeBar("Work (W)", p.workMs);
		}
	}

	// Top-3 slowest shaders from the last build
	auto topSlow = shaderCache->GetTopSlowTasks(3);
	if (!topSlow.empty()) {
		ImGui::Spacing();
		ImGui::TextDisabled("Top %zu Slowest Shaders (last build)", topSlow.size());
		for (size_t i = 0; i < topSlow.size(); ++i) {
			const auto& rec = topSlow[i];
			ImGui::Text("#%zu  %s  (weight %d)", i + 1,
				Util::FormatDuration(rec.elapsedMs).c_str(), rec.priority);
			ImGui::SameLine();
			ImGui::TextDisabled("%s", rec.key.c_str());
			if (ImGui::IsItemHovered()) {
				if (auto _tt = Util::HoverTooltipWrapper()) {
					ImGui::Text("%s", rec.key.c_str());
				}
			}
			// Allow copying the full key with a right-click
			if (ImGui::BeginPopupContextItem(std::format("##slowcopy{}", i).c_str())) {
				if (ImGui::MenuItem("Copy key")) {
					ImGui::SetClipboardText(rec.key.c_str());
				}
				ImGui::EndPopup();
			}
		}
	}

	if (ImGui::TreeNodeEx("All Compiled Tasks", ImGuiTreeNodeFlags_DefaultOpen)) {
		using SlowTaskRecord = SIE::CompilationSet::SlowTaskRecord;

		static std::vector<SlowTaskRecord> cachedRows;
		static int64_t cachedResetQpc = -1;
		const int64_t resetQpc = shaderCache->GetLastResetQpc();
		if (resetQpc != cachedResetQpc || shaderCache->IsCompiling()) {
			cachedResetQpc = resetQpc;
			cachedRows = shaderCache->GetAllTaskRecords();
		}

		static std::string taskFilterText;
		static int taskSearchColumn = 0;
		static size_t taskSortColumn = 7;
		static bool taskSortAscending = false;

		auto queuePercent = [](const SlowTaskRecord& a_record) {
			const double total = a_record.queueWaitMs + a_record.elapsedMs;
			return total > 0.0 ? 100.0 * a_record.queueWaitMs / total : 0.0;
		};

		const int64_t qpcFrequency = shaderCache->GetQpcFrequency();
		auto completedSinceStartMs = [resetQpc, qpcFrequency](const SlowTaskRecord& a_record) {
			return static_cast<double>(a_record.startQpc - resetQpc) * 1000.0 /
			           static_cast<double>(qpcFrequency) +
			       a_record.elapsedMs;
		};

		std::vector<Util::TableColumnConfig<SlowTaskRecord>> columns = {
			{ "Key", "Shader file, class, and active defines", [](const SlowTaskRecord& a_record) {
				 return a_record.key;
			 },
				/*truncate=*/true, /*widthWeight=*/4.0f },
			{ "Elapsed", "Wall-clock compile time for this task", [](const SlowTaskRecord& a_record) {
				 return Util::FormatDuration(a_record.elapsedMs);
			 } },
			{ "Queue Wait", "Time waiting for a free worker", [](const SlowTaskRecord& a_record) {
				 return Util::FormatDuration(a_record.queueWaitMs);
			 } },
			{ "Queue %", "Queue wait as a share of wait plus compile time", [queuePercent](const SlowTaskRecord& a_record) {
				 return Util::FormatPercent(static_cast<float>(queuePercent(a_record)));
			 } },
			{ "Weight", "Estimated compile-cost scheduling priority", [](const SlowTaskRecord& a_record) {
				 return std::to_string(a_record.priority);
			 } },
			{ "Defines", "Active define permutations", [](const SlowTaskRecord& a_record) {
				 return std::to_string(a_record.defineCount);
			 } },
			{ "Source KB", "HLSL source file size at compile time", [](const SlowTaskRecord& a_record) {
				 return std::format("{:.1f}", static_cast<double>(a_record.sourceSizeBytes) / 1024.0);
			 } },
			{ "Completed", "Time from build start until task completion", [completedSinceStartMs](const SlowTaskRecord& a_record) {
				 return Util::FormatDuration(completedSinceStartMs(a_record));
			 } }
		};

		std::vector<std::function<bool(const SlowTaskRecord&, const SlowTaskRecord&, bool)>> sorters = {
			[](const SlowTaskRecord& a, const SlowTaskRecord& b, bool ascending) { return ascending ? a.key < b.key : a.key > b.key; },
			[](const SlowTaskRecord& a, const SlowTaskRecord& b, bool ascending) { return ascending ? a.elapsedMs < b.elapsedMs : a.elapsedMs > b.elapsedMs; },
			[](const SlowTaskRecord& a, const SlowTaskRecord& b, bool ascending) { return ascending ? a.queueWaitMs < b.queueWaitMs : a.queueWaitMs > b.queueWaitMs; },
			[queuePercent](const SlowTaskRecord& a, const SlowTaskRecord& b, bool ascending) {
				return ascending ? queuePercent(a) < queuePercent(b) : queuePercent(a) > queuePercent(b);
			},
			[](const SlowTaskRecord& a, const SlowTaskRecord& b, bool ascending) { return ascending ? a.priority < b.priority : a.priority > b.priority; },
			[](const SlowTaskRecord& a, const SlowTaskRecord& b, bool ascending) { return ascending ? a.defineCount < b.defineCount : a.defineCount > b.defineCount; },
			[](const SlowTaskRecord& a, const SlowTaskRecord& b, bool ascending) { return ascending ? a.sourceSizeBytes < b.sourceSizeBytes : a.sourceSizeBytes > b.sourceSizeBytes; },
			[completedSinceStartMs](const SlowTaskRecord& a, const SlowTaskRecord& b, bool ascending) {
				return ascending ? completedSinceStartMs(a) < completedSinceStartMs(b) : completedSinceStartMs(a) > completedSinceStartMs(b);
			}
		};

		auto getFilterableFields = [queuePercent, completedSinceStartMs](const SlowTaskRecord& a_record) -> std::vector<std::string> {
			return {
				a_record.key,
				Util::FormatDuration(a_record.elapsedMs),
				Util::FormatDuration(a_record.queueWaitMs),
				Util::FormatPercent(static_cast<float>(queuePercent(a_record))),
				std::to_string(a_record.priority),
				std::to_string(a_record.defineCount),
				std::format("{:.1f}", static_cast<double>(a_record.sourceSizeBytes) / 1024.0),
				Util::FormatDuration(completedSinceStartMs(a_record))
			};
		};

		Util::TableFilterState<SlowTaskRecord> filterState(getFilterableFields);
		filterState.filterText.swap(taskFilterText);
		const SKSE::stl::scope_exit restoreTaskFilter([&] { filterState.filterText.swap(taskFilterText); });
		filterState.searchColumn = taskSearchColumn;
		std::vector<Util::TableInputEvent<SlowTaskRecord>> inputEvents = {
			{ Util::TableInputEventType::ContextMenu,
				[](const SlowTaskRecord& a_record) { ImGui::SetClipboardText(a_record.key.c_str()); },
				"Copy key", 1 }
		};

		Util::ShowInteractiveTable<SlowTaskRecord>(
			"##AllCompiledTasksTable",
			columns,
			cachedRows,
			taskSortColumn,
			taskSortAscending,
			sorters,
			filterState,
			inputEvents);

		taskSearchColumn = filterState.searchColumn;
		ImGui::TreePop();
	}

	ImGui::TreePop();

	RenderCompileTraceExport();
}

// -----------------------------------------------------------------------------
// Logging tab
// -----------------------------------------------------------------------------

void AdvancedSettingsRenderer::RenderDiagnosticsSection()
{
	RenderLoggingControls();

	RenderRuntimeDebugControls();

	ImGui::Text("Developer mode: %s", globals::state->IsDeveloperMode() ? "On" : "Off");
	Util::AddTooltip("Debug or Trace logging enables developer mode.");
}

void AdvancedSettingsRenderer::RenderCompileTraceExport()
{
	MenuUI::SectionHeading("Compile Trace Export");
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("Writes every compiled task from the current build to Chrome Trace JSON.");
		ImGui::Text("Open the result in Perfetto to compare compile cost with queue contention.");
	}

	auto shaderCache = globals::shaderCache;
	const auto logPath = Util::PathHelpers::GetLogPath();
	const bool canExport = !shaderCache->IsCompiling() && !logPath.empty();
	static bool lastExportOk = false;
	static std::string lastExportPath;

	ImGui::BeginDisabled(!canExport);
	if (ImGui::Button("Export Trace (Perfetto)", { -1, 0 })) {
		const auto path = logPath.parent_path() / "compile-trace.json";
		lastExportOk = shaderCache->ExportCompileTrace(path);
		lastExportPath = path.string();
	}
	ImGui::EndDisabled();
	if (shaderCache->IsCompiling()) {
		Util::AddTooltip(
			"Wait for the current build to finish before exporting.",
			ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_AllowWhenDisabled);
	} else if (logPath.empty()) {
		Util::AddTooltip(
			"The Community Shaders log directory is unavailable.",
			ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_AllowWhenDisabled);
	}

	if (!lastExportPath.empty()) {
		if (lastExportOk) {
			MenuUI::PageNotice("Shader compilation statistics exported.", MenuUI::NoticeKind::Information, lastExportPath);
		} else {
			MenuUI::PageNotice("Export failed; check CSX.log.", MenuUI::NoticeKind::Error);
		}
	}
}

void AdvancedSettingsRenderer::RenderLoggingControls()
{
	MenuUI::SectionHeading("Logging");

	// Log Level selection. Resync from state every frame so external changes
	// (config reload, console command, another caller of SetLogLevel) don't
	// leave the combo displaying a stale selection.
	spdlog::level::level_enum logLevel = globals::state->GetLogLevel();
	const char* items[] = {
		"trace",
		"debug",
		"info",
		"warn",
		"err",
		"critical",
		"off"
	};
	int item_current = static_cast<int>(logLevel);
	if (Util::Widgets::Combo("Log Level", &item_current, items, IM_ARRAYSIZE(items))) {
		globals::state->SetLogLevel(static_cast<spdlog::level::level_enum>(item_current));
	}
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("Log level. Trace is most verbose. Default is info.");
	}

	ImGui::Columns(2, nullptr, false);

	// Dump Ini Settings button
	if (ImGui::Button("Dump Ini Settings", { -1, 0 })) {
		Util::DumpSettingsOptions();
	}

	ImGui::NextColumn();

	static MenuUI::ActionFeedback feedback;
	// Open Logs button
	std::filesystem::path logPath = Util::PathHelpers::GetLogPath();
	if (!logPath.empty() && ImGui::Button("Open Logs", { -1, 0 })) {
		feedback.error = !Util::OpenInShell(logPath, feedback.message);
	}

	ImGui::Columns(1);
	feedback.Draw();
}

void AdvancedSettingsRenderer::RenderRuntimeDebugControls()
{
	MenuUI::SectionHeading("Runtime Debug");

	// Frame annotations toggle
	Util::Widgets::Checkbox("Frame Annotations", &globals::state->frameAnnotations);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("Adds labels to graphics captures so maintainers can identify each effect. Off avoids this extra recording work.");
	}

#ifdef TRACY_SUPPORT
	bool perDrawZones = Util::TracyZones::PerDrawZonesEnabled();
	if (Util::Widgets::Checkbox("Tracy Per-Draw Zones", &perDrawZones))
		Util::TracyZones::SetPerDrawZones(perDrawZones);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::TextUnformatted("Records detailed drawing times in Tracy for troubleshooting. Off keeps captures smaller. Use briefly: detailed recording can slow the game and use substantial memory.");
	}
#endif

	// Debug addresses section
	if (ImGui::TreeNodeEx("Addresses")) {
		auto Renderer = globals::game::renderer;
		auto BSShaderAccumulator = *globals::game::currentAccumulator.get();
		auto RendererShadowState = globals::game::shadowState;
		ADDRESS_NODE(Renderer)
		ADDRESS_NODE(BSShaderAccumulator)
		ADDRESS_NODE(RendererShadowState)
		ImGui::TreePop();
	}
}

void AdvancedSettingsRenderer::RenderShaderBlockingPanel()
{
	auto shaderCache = globals::shaderCache;

	MenuUI::SectionHeading("Shader Blocking");

	// Show blocked shader status as a regular section
	if (!shaderCache->blockedKey.empty()) {
		// Create a visually distinct box for the blocked shader info with rounded corners and border
		const float scale = Util::GetUIScale();
		ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 8.0f * scale);
		ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, ImGui::GetStyle().WindowBorderSize);
		ImVec4 blockedBgColor = Util::Colors::GetError();
		blockedBgColor.w = 0.15f;  // Semi-transparent background
		ImGui::PushStyleColor(ImGuiCol_ChildBg, blockedBgColor);
		const auto restoreStyle = SKSE::stl::scope_exit([] {
			ImGui::PopStyleColor();
			ImGui::PopStyleVar(2);
		});

		const float maxHeight = std::max(1.0f, ImGui::GetContentRegionAvail().y * 0.3f);
		ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(FLT_MAX, maxHeight));
		const bool childVisible = ImGui::BeginChild("##BlockedShaderInfo", ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
		const auto endChild = SKSE::stl::scope_exit([] { ImGui::EndChild(); });
		if (childVisible) {
			Util::Text::Error("Shader Blocking Active");
			ImGui::SameLine();
			if (ImGui::Button("Stop Blocking##Section")) {
				shaderCache->DisableShaderBlocking();
			}

			ImGui::Text("Blocked: %s", shaderCache->blockedKey.c_str());

			// Try to get more details from active shaders
			auto activeShaders = shaderCache->GetActiveShaders();
			for (const auto& shader : activeShaders) {
				if (shader.key == shaderCache->blockedKey) {
					ImGui::Text("Type: %s", magic_enum::enum_name(shader.shaderType).data());
					ImGui::Text("Class: %s", magic_enum::enum_name(shader.shaderClass).data());
					ImGui::Text("Descriptor: 0x%X", shader.descriptor);

					// Add button to copy shader info to clipboard
					ImGui::PushID(shader.key.c_str());
					if (ImGui::Button("Copy Info##BlockedShader")) {
						std::string diskPathStr;
						diskPathStr.reserve(shader.diskPath.size());
						for (wchar_t wc : shader.diskPath) {
							diskPathStr += static_cast<char>(wc);
						}

						std::string fullInfo = std::format("Type: {}\nClass: {}\nDescriptor: 0x{:X}\nKey: {}\nCache Path: {}",
							magic_enum::enum_name(shader.shaderType).data(),
							magic_enum::enum_name(shader.shaderClass).data(),
							shader.descriptor,
							shader.key,
							diskPathStr);
						ImGui::SetClipboardText(fullInfo.c_str());
					}
					ImGui::PopID();
					if (ImGui::IsItemHovered()) {
						if (auto _tt = Util::HoverTooltipWrapper()) {
							ImGui::Text("Copy complete shader information including cache path to clipboard");
						}
					}

					break;
				}
			}
		}
	}

	// Blocking hotkeys + enable toggle
	{
		auto menu = globals::menu;
		auto& menuSettings = menu->GetSettings();
		auto& themeSettings = menuSettings.Theme;

		if (Util::Widgets::Checkbox("Enable Shader Blocking", &menuSettings.EnableShaderBlocking)) {
			// Setting saved automatically on next save
		}
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("Enables hotkeys to cycle through and block individual shaders for debugging purposes.");
		}

		if (menuSettings.EnableShaderBlocking) {
			ImGui::Indent();

			// Shader Block Previous Key
			if (menu->settingShaderBlockPrevKey) {
				ImGui::Text("Press any key for Shader Block Previous...");
			} else {
				ImGui::AlignTextToFramePadding();
				ImGui::Text("Block Previous:");
				ImGui::SameLine();
				ImGui::AlignTextToFramePadding();
				ImGui::TextColored(themeSettings.StatusPalette.CurrentHotkey, "%s",
					Util::Input::KeyIdToString(menuSettings.ShaderBlockPrevKey).c_str());
				ImGui::SameLine();
				if (ImGui::Button("Change##ShaderBlockPrev")) {
					menu->settingShaderBlockPrevKey = true;
				}
			}

			// Shader Block Next Key
			if (menu->settingShaderBlockNextKey) {
				ImGui::Text("Press any key for Shader Block Next...");
			} else {
				ImGui::AlignTextToFramePadding();
				ImGui::Text("Block Next:");
				ImGui::SameLine();
				ImGui::AlignTextToFramePadding();
				ImGui::TextColored(themeSettings.StatusPalette.CurrentHotkey, "%s",
					Util::Input::KeyIdToString(menuSettings.ShaderBlockNextKey).c_str());
				ImGui::SameLine();
				if (ImGui::Button("Change##ShaderBlockNext")) {
					menu->settingShaderBlockNextKey = true;
				}
			}

			ImGui::Unindent();
		}
	}

	// Active shaders list — rendered inline; the parent panel already says
	// "Shader Blocking", so a nested CollapsingHeader was redundant noise.
	{
		ImGui::Spacing();
		MenuUI::SectionHeading("Active Shaders (Used Recently)");
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text(
				"Recently used shaders; entries expire after about one second. Enable Shader Blocking above to cycle/block them with hotkeys.");
		}

		// Get fresh active shaders data for accurate count and table
		auto activeShaders = shaderCache->GetActiveShaders();
		uint32_t totalDrawCalls = 0;
		for (const auto& shader : activeShaders) {
			totalDrawCalls += shader.drawCalls;
		}

		// Static variables to maintain table filter state
		static std::string filterText;
		static int searchColumn = 0;        // 0 = All Columns, 1 = Type, 2 = Class, 3 = Descriptor, 4 = Draw Calls, 5 = Key
		static size_t sortColumn = 4;       // Default sort by Frame % (draw calls)
		static bool sortAscending = false;  // Descending by default (highest usage first)		// Create shader rows for the table utility (simplified - no filter data needed)
		struct ShaderRow
		{
			SIE::ShaderCache::ActiveShaderInfo shader;
			uint32_t totalDrawCalls;
		};

		std::vector<ShaderRow> shaderRows;
		for (const auto& shader : activeShaders) {
			shaderRows.push_back({ shader, totalDrawCalls });
		}

		// Build column configurations
		std::vector<Util::TableColumnConfig<ShaderRow>> columns = {
			{ "Type", "Shader type", [](const ShaderRow& row) {
				 return std::string(magic_enum::enum_name(row.shader.shaderType));
			 } },
			{ "Class", "Shader class", [](const ShaderRow& row) {
				 return std::string(magic_enum::enum_name(row.shader.shaderClass));
			 } },
			{ "Descriptor", "Shader descriptor", [](const ShaderRow& row) {
				 return std::format("0x{:X}", row.shader.descriptor);
			 } },
			{ "Frame %", "Percentage of draw calls this frame", [](const ShaderRow& row) {
				 float percentage = Util::CalculatePercentage(static_cast<float>(row.shader.drawCalls), static_cast<float>(row.totalDrawCalls));
				 return Util::FormatPercent(percentage);
			 } },
			{ "Key", "Shader key", [](const ShaderRow& row) {
				 return row.shader.key;
			 } }
		};

		// Row click callbacks
		auto onRowLeftClick = [shaderCache](const ShaderRow& row) {
			if (row.shader.key == shaderCache->blockedKey) {
				shaderCache->DisableShaderBlocking();
			} else {
				// Block this shader - use IterateShaderBlock to find and block it
				// Or set blockedKey directly (simpler for click-to-block)
				shaderCache->blockedKey = row.shader.key;
				logger::info("Blocking shader: {}", row.shader.key);
			}
		};

		auto onRowRightClick = [shaderCache](const ShaderRow& row) {
			std::string diskPathStr;
			diskPathStr.reserve(row.shader.diskPath.size());
			for (wchar_t wc : row.shader.diskPath) {
				diskPathStr += static_cast<char>(wc);
			}

			std::string fullInfo = std::format("Type: {}\nClass: {}\nDescriptor: 0x{:X}\nKey: {}\nCache Path: {}",
				magic_enum::enum_name(row.shader.shaderType).data(),
				magic_enum::enum_name(row.shader.shaderClass).data(),
				row.shader.descriptor,
				row.shader.key,
				diskPathStr);
			ImGui::SetClipboardText(fullInfo.c_str());
		};
		auto getRowTooltip = [shaderCache](const ShaderRow& row) {
			std::string clickAction = (row.shader.key == shaderCache->blockedKey) ? "Left-click to unblock this shader" : "Left-click to block this shader";

			return std::format("Type: {}\nClass: {}\nDescriptor: 0x{:X}\nKey: {}\n\n{}",
				magic_enum::enum_name(row.shader.shaderType).data(),
				magic_enum::enum_name(row.shader.shaderClass).data(),
				row.shader.descriptor,
				row.shader.key,
				clickAction);
		};

		// Define function to extract filterable fields (for TableFilterState)
		auto getFilterableFields = [](const ShaderRow& row) -> std::vector<std::string> {
			return {
				std::string(magic_enum::enum_name(row.shader.shaderType)),                                                                         // Type
				std::string(magic_enum::enum_name(row.shader.shaderClass)),                                                                        // Class
				std::format("0x{:X}", row.shader.descriptor),                                                                                      // Descriptor
				Util::FormatPercent(Util::CalculatePercentage(static_cast<float>(row.shader.drawCalls), static_cast<float>(row.totalDrawCalls))),  // Frame %
				row.shader.key                                                                                                                     // Key
			};
		};

		// Define sorting comparators (customSorts parameter)
		std::vector<std::function<bool(const ShaderRow&, const ShaderRow&, bool)>> sorters = {
			// Type - string sort
			[](const ShaderRow& a, const ShaderRow& b, bool ascending) {
				std::string aVal = std::string(magic_enum::enum_name(a.shader.shaderType));
				std::string bVal = std::string(magic_enum::enum_name(b.shader.shaderType));
				return ascending ? (aVal < bVal) : (aVal > bVal);
			},
			// Class - string sort
			[](const ShaderRow& a, const ShaderRow& b, bool ascending) {
				std::string aVal = std::string(magic_enum::enum_name(a.shader.shaderClass));
				std::string bVal = std::string(magic_enum::enum_name(b.shader.shaderClass));
				return ascending ? (aVal < bVal) : (aVal > bVal);
			},
			// Descriptor - numeric sort
			[](const ShaderRow& a, const ShaderRow& b, bool ascending) {
				return ascending ? (a.shader.descriptor < b.shader.descriptor) : (a.shader.descriptor > b.shader.descriptor);
			},
			// Frame % - numeric sort
			[](const ShaderRow& a, const ShaderRow& b, bool ascending) {
				float aPercent = Util::CalculatePercentage(static_cast<float>(a.shader.drawCalls), static_cast<float>(a.totalDrawCalls));
				float bPercent = Util::CalculatePercentage(static_cast<float>(b.shader.drawCalls), static_cast<float>(b.totalDrawCalls));
				return ascending ? (aPercent < bPercent) : (aPercent > bPercent);
			},
			// Key - string sort
			[](const ShaderRow& a, const ShaderRow& b, bool ascending) {
				return ascending ? (a.shader.key < b.shader.key) : (a.shader.key > b.shader.key);
			}
		};

		// Create filter state
		Util::TableFilterState<ShaderRow> filterState(getFilterableFields);

		// Initialize filter state from existing variables
		filterState.filterText.swap(filterText);
		const SKSE::stl::scope_exit restoreFilter([&] { filterState.filterText.swap(filterText); });
		filterState.searchColumn = searchColumn;

		// Define input events for row interactions
		std::vector<Util::TableInputEvent<ShaderRow>> inputEvents = {
			// Left-click to block/unblock shader
			{ Util::TableInputEventType::MouseClick, onRowLeftClick, "", 0 },
			// Right-click context menu for copying info
			{ Util::TableInputEventType::ContextMenu, onRowRightClick, "Copy Info", 1 }
		};

		// Render the table with all configurations
		Util::ShowInteractiveTable<ShaderRow>(
			"##ActiveShadersTable",
			columns,
			shaderRows,
			sortColumn,
			sortAscending,
			sorters,
			filterState,
			inputEvents,
			getRowTooltip);

		// Update static variables with modified filter state
		searchColumn = filterState.searchColumn;
	}
}

// -----------------------------------------------------------------------------
// Disable at Boot tab
// -----------------------------------------------------------------------------

void AdvancedSettingsRenderer::RenderTestingSection()
{
	// A/B Testing settings
	auto* abTestingManager = ABTestingManager::GetSingleton();
	abTestingManager->DrawSettingsUI();

	// Developer Mode Testing UI + scene-prep button (previously on the "Developer" tab)
	if (globals::state->IsDeveloperMode()) {
		ImGui::Spacing();
		ImGui::Separator();
		ImGui::Spacing();

		FeatureIssues::Test::DrawDeveloperModeTestingUI();

		ImGui::Spacing();
		// Test Conditions button - runs a set of console commands to prepare the player for testing
		if (ImGui::Button("Test Conditions", { -1, 0 })) {
			auto* player = RE::PlayerCharacter::GetSingleton();
			if (auto ui = RE::UI::GetSingleton(); ui && !ui->menuStack.empty() && player && player->GetParentCell() &&
												  !globals::state->IsMainOrLoadingMenuOpen(ui) && !globals::state->IsWorldLoadTransitionActive()) {
				RE::Console::ExecuteCommand("player.setav speedmult 1000");
				RE::Console::ExecuteCommand("tgm");
				RE::Console::ExecuteCommand("tcl");
				EditorWindow::GetSingleton()->PauseTime();
				RE::Console::ExecuteCommand("set gamehour to 12");
				RE::Console::ExecuteCommand("coc whiterun");
				RE::Console::ExecuteCommand("fw 81a");
			}
		}
	}
}
