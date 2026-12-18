#include "SettingsPage.h"
#include "ThemePalette.h"

#include "Feature.h"
#include "Globals.h"
#include "Menu.h"
#include "Menu/PerformancePage.h"
#include "Menu/PerformanceTuningRenderer.h"
#include "Menu/ProfilingRenderer.h"
#include "Menu/SectionDivider.h"
#include "Menu/SettingsNavigation.h"
#include "Menu/SettingsSearch.h"
#include "Utils/ShellOpen.h"
#include "Utils/UI.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <imgui_internal.h>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace MenuUI
{
	namespace
	{
		struct Navigation
		{
			std::string selected = "overview";
			std::string lastDetail;
			std::function<bool(std::string_view)> canSelect;
			bool pending = false;
			bool singlePage = false;
			bool showOverview = true;
			bool inlineExplanation = false;
			int overviewColumns = 0;
			bool overviewRail = true;
			std::vector<Section> sections;
		};
		std::unordered_map<std::string, Navigation> navigation;
		Feature* activeFeature = nullptr;
		FeatureScope* activeFeatureScope = nullptr;
		PageNoticeScope* activeNoticeScope = nullptr;
		std::recursive_mutex navigationMutex;

		constexpr float stageGuideInset = 1.0f;
		constexpr float stageDescriptionInset = 2.2f;
		constexpr float stageMarkerRadius = .85f;
		constexpr float stageNumberScale = 1.25f;
		constexpr float stageRailWidth = 8.25f;
		constexpr float overviewTitleScale = 20.0f / 12.0f;
		constexpr float cardTitleScale = 17.0f / 12.0f;
		constexpr float cardSummaryScale = 14.0f / 12.0f;
		constexpr float stageTextScale = 1.25f;
		constexpr float cardOpacity = .846f * SettingsSurfaceOpacityScale * SettingsTileOpacityScale;
		constexpr float tabOpacityScale = 1.10f;
		constexpr float overviewCardHeight = 4.25f;
		constexpr float overviewRowGap = .35f;
		constexpr float cardTextGap = .22f;
		constexpr float cardRestoreExtent = 1.6f;
		constexpr float cardRestoreInset = .6f;
		constexpr float cardRestoreGap = .4f;
		constexpr float sectionDividerTextMix = .25f;
		constexpr float sectionDividerMinimumAlpha = .65f;
		constexpr float instructionsSpacing = 4.0f;
		constexpr float instructionsReservedLines = 2.0f;
		constexpr float instructionsMinimumLines = 5.0f;
		constexpr float instructionsMaximumLines = 14.0f;

		bool DrawSettingsCard(const Section& step, ImVec2 minimum, ImVec2 size, int ordinal, bool selected, bool compact = false, ImVec4 groupColor = {}, bool preset = false, float titleTrailingWidth = 0);

		bool IsWorkflowSuccessor(const Section& from, const Section& to)
		{
			return from.nextSectionId && std::string_view(from.nextSectionId) == to.id;
		}

		bool IsFeatureTool(const Section& step)
		{
			return step.visible && !step.showTab && (std::string_view(step.id) == "performance" || std::string_view(step.id) == "profiling");
		}

		const Section* FirstDetail(const Navigation& state, std::string_view page)
		{
			const auto found = std::ranges::find_if(state.sections, [&](const Section& step) {
				return step.visible && step.showTab && !step.disabledReason &&
				       SettingsNavigation::SectionAvailable(page, step.id, globals::game::isVR);
			});
			return found == state.sections.end() ? nullptr : &*found;
		}

		bool HideOverview()
		{
			return globals::menu->GetSettings().HideOverviewTabs;
		}

		bool HasOverviewOnlyContent(const Navigation& state)
		{
			return std::ranges::any_of(state.sections, [](const Section& step) {
				return step.visible && step.overview && !step.showTab && !IsFeatureTool(step);
			});
		}

		bool ShowSectionTab(const Navigation& state, const Section& step)
		{
			return step.visible && step.showTab && !(state.inlineExplanation && step.content == SectionContent::Explanation);
		}

		void DrawHeadingRule(float width)
		{
			auto color = ImLerp(ImGui::GetStyleColorVec4(ImGuiCol_Separator), ImGui::GetStyleColorVec4(ImGuiCol_Text), sectionDividerTextMix);
			color.w = std::max(color.w, sectionDividerMinimumAlpha);
			ImGui::Dummy({ width, SectionDividerThickness() });
			if (ImGui::IsItemVisible())
				DrawSectionDivider(ImGui::GetItemRectMin(), width, ImGui::GetColorU32(color));
		}

		bool DrawFeatureToolTab(const char* page, const Section& step, float width, ImVec4 accent, float* rightEdge, bool tabBar = true)
		{
			const auto disabled = Util::DisableGuard(step.disabledReason != nullptr);
			const bool active = navigation.at(page).selected == step.id;
			ImGui::PushID(step.id);
			ImGui::PushStyleColor(ImGuiCol_Tab, ImGui::GetStyleColorVec4(active ? ImGuiCol_Header : ImGuiCol_Tab));
			ImGui::PushStyleColor(ImGuiCol_TabDimmed, ImGui::GetStyleColorVec4(active ? ImGuiCol_Header : ImGuiCol_TabDimmed));
			ImGui::PushStyleColor(ImGuiCol_Button, SettingsBarColor(active ? ImGuiCol_Header : ImGuiCol_FrameBg));
			const SKSE::stl::scope_exit restoreStyle([] { ImGui::PopStyleColor(3); ImGui::PopID(); });
			ImGui::SetNextItemWidth(width);
			const bool clicked = tabBar ? ImGui::TabItemButton("##FeatureTool", ImGuiTabItemFlags_Trailing) :
			                              ImGui::Button("##FeatureTool", { width, SettingsBarHeight() });
			const bool activated = clicked && SettingsPage::Select(page, step.id);
			const auto minimum = ImGui::GetItemRectMin();
			const auto maximum = ImGui::GetItemRectMax();
			if (rightEdge)
				*rightEdge = maximum.x;
			const auto color = step.disabledReason ? ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled) : active ? accent :
			                                                                                                    ImGui::GetStyleColorVec4(ImGuiCol_Text);
			auto* draw = ImGui::GetWindowDrawList();
			if (active)
				draw->AddLine({ minimum.x, maximum.y - 1 }, { maximum.x, maximum.y - 1 }, ImGui::GetColorU32(accent), 2);
			Util::DrawActionGlyph(draw, std::string_view(step.id) == "profiling" ? Util::ActionGlyph::Profiling : Util::ActionGlyph::PerformanceTuning,
				minimum, maximum, ImGui::GetColorU32(color));
			Util::AddTooltip(step.disabledReason ? step.disabledReason : step.description, ImGuiHoveredFlags_AllowWhenDisabled);
			return activated;
		}

		void DrawExplanationNavigation(const char* page, Navigation& state, float& actionRightEdge)
		{
			const auto* detail = FirstDetail(state, page);
			const float width = SettingsBarHeight();
			const auto tools = std::ranges::count_if(state.sections, IsFeatureTool);
			const float right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
			if (detail && state.selected != detail->id) {
				if (ImGui::Button("Back to feature"))
					SettingsPage::Select(page, detail->id);
				Util::AddTooltip("Return to the feature explanation.");
			} else {
				ImGui::PushFont(ImGui::GetFont(), ImGui::GetStyle().FontSizeBase * cardSummaryScale);
				const SKSE::stl::scope_exit restoreFont([] { ImGui::PopFont(); });
				ImGui::AlignTextToFramePadding();
				ImGui::TextUnformatted("How it works");
			}
			const float toolsLeft = right - static_cast<float>(tools) * (width + ImGui::GetStyle().ItemSpacing.x);
			if (tools > 0 && toolsLeft > ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x + ImGui::GetStyle().ItemSpacing.x)
				ImGui::SameLine(toolsLeft);
			bool first = true;
			for (const auto& step : state.sections) {
				if (!IsFeatureTool(step))
					continue;
				if (!first)
					ImGui::SameLine();
				first = false;
				DrawFeatureToolTab(page, step, width, globals::menu->GetTheme().StatusPalette.InfoColor,
					std::string_view(step.id) == "performance" ? &actionRightEdge : nullptr, false);
			}
			DrawHeadingRule(std::max(1.0f, ImGui::GetContentRegionAvail().x));
		}

		struct CardTextLayout
		{
			float inset;
			float titleOffset;
			float titleWidth;
			float summaryY;
			float descriptionY;
			float height;
		};

		CardTextLayout MeasureCardText(const Section& step, float width, int ordinal, bool compact = false, float titleTrailingWidth = 0)
		{
			const float line = ImGui::GetTextLineHeight();
			const float inset = line * (compact ? .4f : .6f);
			const float textWidth = std::max(1.0f, width - inset * 2);
			auto* font = ImGui::GetFont();
			const float titleOffset = ordinal > 0 ? font->CalcTextSizeA(line * stageNumberScale, FLT_MAX, 0, std::format("{:02}", ordinal).c_str()).x + line * .6f : 0;
			const float titleWidth = std::max(1.0f, textWidth - titleOffset - titleTrailingWidth);
			const auto* title = step.cardTitle ? step.cardTitle : step.title;
			const float titleHeight = font->CalcTextSizeA(line * cardTitleScale, FLT_MAX, titleWidth, title).y;
			const float summaryY = inset + titleHeight + line * cardTextGap;
			const float summaryHeight = compact || step.summary.empty() ? 0 : font->CalcTextSizeA(line * cardSummaryScale, FLT_MAX, textWidth, step.summary.c_str()).y + line * cardTextGap;
			const float descriptionY = summaryY + summaryHeight;
			const float descriptionHeight = *step.description ? font->CalcTextSizeA(line, FLT_MAX, textWidth, step.description).y : 0;
			return { inset, titleOffset, titleWidth, summaryY, descriptionY, descriptionY + descriptionHeight + inset };
		}

		struct OverviewGrid
		{
			int columns;
			float rail;
			float gap;
			float width;
		};

		OverviewGrid MakeOverviewGrid(float available, bool hasCards, int columns, bool showRail)
		{
			const float line = ImGui::GetTextLineHeight();
			const float rail = showRail && hasCards && available >= line * 36 ? line * stageRailWidth : 0;
			const float gap = columns > 1 ? line * 1.25f : 0;
			return { columns, rail, gap, (available - rail - gap * (columns - 1)) / columns };
		}

		OverviewGrid GetOverviewGrid(float available, bool hasCards, const Navigation* state = nullptr)
		{
			const float line = ImGui::GetTextLineHeight();
			const bool retained = state && state->selected == "overview" && state->overviewColumns > 0;
			const int columns = retained ? state->overviewColumns : available >= line * 27 ? 2 :
			                                                                                 1;
			return MakeOverviewGrid(available, hasCards, columns, !retained || state->overviewRail);
		}

	}

	float SettingsBarHeight()
	{
		return std::floor(ImGui::GetFontSize() * (1 + SettingsBarVerticalPadding * 2));
	}

	ImVec4 SettingsBarColor(ImGuiCol source, bool inactive)
	{
		auto color = ImGui::GetStyleColorVec4(source);
		color.w = std::clamp(color.w * tabOpacityScale, 0.0f, 1.0f);
		if (inactive) {
			const float alpha = std::max(color.w, .28f);
			color = ImLerp(color, ImGui::GetStyleColorVec4(ImGuiCol_Text), .08f);
			color.w = alpha;
		}
		return color;
	}

	ImVec4 SectionPanelStyle::Background()
	{
		auto color = SettingsBarColor(ImGuiCol_FrameBg, true);
		color.w *= TabOpacityScale;
		return color;
	}

	FeatureScope::FeatureScope(Feature* a_feature, std::function<bool()> a_contentControls) :
		previous(activeFeature), previousScope(activeFeatureScope), contentControls(std::move(a_contentControls))
	{
		activeFeature = a_feature;
		activeFeatureScope = this;
	}
	FeatureScope::~FeatureScope()
	{
		activeFeature = previous;
		activeFeatureScope = previousScope;
	}
	bool FeatureScope::DrawContentControls(bool a_applyFeatureState)
	{
		auto controls = std::exchange(contentControls, {});
		const bool controlled = controls && controls();
		return controlled || (a_applyFeatureState && activeFeature && !activeFeature->AreSettingsEnabled());
	}

	ImVec2 SettingsPage::OverviewCardInsets(const char* a_page, float a_panelWidth)
	{
		std::scoped_lock lock(navigationMutex);
		const auto found = navigation.find(a_page);
		const bool hasCards = found == navigation.end() || std::ranges::any_of(found->second.sections, [](const Section& step) { return step.visible && step.overview; });
		const float padding = ImGui::GetStyle().WindowPadding.x;
		const float right = ImGui::GetStyle().ScrollbarSize;
		const bool detail = found != navigation.end() && found->second.selected != "overview";
		if (detail)
			return { 0, right };
		const auto grid = GetOverviewGrid(std::max(1.0f, a_panelWidth - right - padding), hasCards, found == navigation.end() ? nullptr : &found->second);
		return { padding + grid.rail, right };
	}

	float SettingsPage::OverviewLastColumnInset(const char* a_page, float a_panelWidth)
	{
		std::scoped_lock lock(navigationMutex);
		const auto found = navigation.find(a_page);
		if (found == navigation.end())
			return a_panelWidth;
		const bool hasCards = std::ranges::any_of(found->second.sections, [](const Section& step) { return step.visible && step.overview; });
		const float padding = ImGui::GetStyle().WindowPadding.x;
		const auto grid = GetOverviewGrid(std::max(1.0f, a_panelWidth - ImGui::GetStyle().ScrollbarSize - padding), hasCards, &found->second);
		return padding + grid.rail + (grid.columns - 1) * (grid.width + grid.gap);
	}

	float SettingsPage::OverviewTextInset(const char* a_page, float a_panelWidth)
	{
		std::scoped_lock lock(navigationMutex);
		const auto found = navigation.find(a_page);
		// Match the initial header to the setup grid before its first content frame.
		const bool hasCards = found == navigation.end() || (!found->second.singlePage &&
															   (found->second.sections.empty() || std::ranges::any_of(found->second.sections, [](const Section& step) { return step.visible && step.overview; })));
		const float padding = ImGui::GetStyle().WindowPadding.x;
		const float right = ImGui::GetStyle().ScrollbarSize;
		const auto grid = GetOverviewGrid(std::max(1.0f, a_panelWidth - right - padding), hasCards);
		return padding + (grid.rail > 0 ? ImGui::GetTextLineHeight() * stageGuideInset : 0);
	}

	bool SettingsPage::Select(const char* a_page, const char* a_section)
	{
		const std::string_view requestedSection = a_section;
		const auto location = SettingsNavigation::Resolve(a_page, a_section);
		a_page = location.page.data();
		a_section = location.section.data();
		if (!SettingsNavigation::SectionAvailable(a_page, a_section, globals::game::isVR))
			return false;
		std::scoped_lock lock(navigationMutex);
		auto& state = navigation[a_page];
		if (std::string_view(a_section) == "overview" && HideOverview() && !state.singlePage && !HasOverviewOnlyContent(state))
			if (const auto* detail = FirstDetail(state, a_page))
				a_section = detail->id;
		if ((std::string_view(a_section) == "profiling" && ProfilingRenderer::GetProfilingDisabledReason()) ||
			(std::string_view(a_section) != "profiling" && std::ranges::any_of(state.sections, [&](const Section& step) { return step.disabledReason && std::string_view(a_section) == step.id; })))
			return false;
		if (state.canSelect && !state.canSelect(a_section))
			return false;
		if (location.page == "PerformanceTuning")
			PerformanceTuningRenderer::SelectView(requestedSection);
		state.selected = a_section;
		if (state.selected != "overview") {
			state.lastDetail = state.selected;
			if (SettingsNavigation::IsPerformancePage(a_page))
				navigation["Performance"].lastDetail = state.selected;
		}
		state.pending = true;
#ifdef DEVBENCH_BRIDGE_ENABLED
		DevBenchViewport::Invalidate();
#endif
		return true;
	}

	bool SettingsPage::Open(const char* a_page)
	{
		std::scoped_lock lock(navigationMutex);
		const auto found = navigation.find(a_page);
		if (HideOverview() && found != navigation.end() && !found->second.lastDetail.empty()) {
			const auto& state = found->second;
			if (std::ranges::any_of(state.sections, [&](const Section& step) {
					return step.visible && !step.disabledReason && state.lastDetail == step.id &&
				           SettingsNavigation::SectionAvailable(a_page, step.id, globals::game::isVR) &&
				           (std::string_view(step.id) != "profiling" || !ProfilingRenderer::GetProfilingDisabledReason());
				}))
				return Select(a_page, state.lastDetail.c_str());
		}
		return Select(a_page, SettingsNavigation::PerformanceSection(a_page).data());
	}

	std::string SettingsPage::Selected(const char* a_page)
	{
		std::scoped_lock lock(navigationMutex);
		const auto found = navigation.find(a_page);
		return found != navigation.end() ? found->second.selected : std::string(SettingsNavigation::PerformanceSection(a_page));
	}

#ifdef DEVBENCH_BRIDGE_ENABLED
	bool SettingsPage::Navigate(const char* a_page, const char* a_section)
	{
		const auto* requestedPage = a_page;
		const auto* requestedSection = a_section;
		const auto location = SettingsNavigation::Resolve(a_page, a_section);
		a_page = location.page.data();
		a_section = location.section.data();
		std::scoped_lock lock(navigationMutex);
		const auto page = navigation.find(a_page);
		if (page == navigation.end() || (std::string_view(a_section) != "overview" &&
											std::ranges::none_of(page->second.sections, [&](const Section& step) { return step.visible && std::string_view(a_section) == step.id; })))
			return false;
		return Select(requestedPage, requestedSection);
	}

	nlohmann::json SettingsPage::Describe()
	{
		std::scoped_lock lock(navigationMutex);
		auto result = nlohmann::json::array();
		for (const auto& [id, state] : navigation) {
			auto tabs = nlohmann::json::array({ { { "id", "overview" }, { "title", "Overview" }, { "showTab", state.showOverview }, { "enabled", true }, { "disabledReason", "" } } });
			for (const auto& step : state.sections)
				if (step.visible) {
					const auto* reason = std::string_view(step.id) == "profiling" ? ProfilingRenderer::GetProfilingDisabledReason() : step.disabledReason;
					tabs.push_back({ { "id", step.id }, { "title", step.title }, { "summary", step.summary }, { "showTab", ShowSectionTab(state, step) }, { "enabled", !reason }, { "disabledReason", reason ? reason : "" } });
				}
			result.push_back({ { "page", id }, { "selected", state.selected }, { "inlineExplanation", state.inlineExplanation }, { "tabs", std::move(tabs) } });
		}
		return result;
	}
#endif

	SettingsPage::SettingsPage(const char* a_id, std::initializer_list<Section> a_sections, const char* a_overviewTitle, const char* a_guidance, std::function<bool(std::string_view)> a_canSelect, std::string_view a_childPageSection) :
		overviewTitle(a_overviewTitle), overviewGuidance(a_guidance), sections(a_sections)
	{
		std::scoped_lock lock(navigationMutex);
		const std::string pageId = activeFeature ? activeFeature->GetShortName() : a_id;
		a_id = pageId.c_str();
		const bool singlePage = sections.empty();
		const bool profileEdit = PerformancePage::EditedFeature() != nullptr;
		const bool measurementAvailable = !profileEdit && (activeFeature ? activeFeature->SupportsPerformanceCostMeasurement() : pageId != "PerformanceTuning");
		const bool profilingAvailable = !profileEdit && (activeFeature ? ProfilingRenderer::CanProfileFeature(pageId) : pageId != "Profiling" && pageId != "PerformanceTuning");
		if (!singlePage && !SettingsNavigation::IsPerformancePage(pageId) && (activeFeature || (pageId != "Home" && pageId != "Settings" && pageId != "Advanced" && pageId != "DevTools"))) {
			Section performance{ "performance", "Performance", "Tune this feature: compare its performance cost with the current settings.", "Measure current settings", measurementAvailable, false, nullptr, "Performance tuning" };
			Section profiling{ "profiling", "Profiling", "Profile this feature: open its live CPU and GPU timings.", "Live CPU and GPU timings", profilingAvailable, false };
			profiling.disabledReason = ProfilingRenderer::GetProfilingDisabledReason();
			profiling.active = !profiling.disabledReason;
			performance.showTab = profiling.showTab = false;
			performance.content = profiling.content = SectionContent::Diagnostics;
			sections.push_back(std::move(performance));
			sections.push_back(std::move(profiling));
		}
		ImGui::PushID(a_id);
		for (auto& section : sections)
			section.visible = section.visible && SettingsNavigation::SectionAvailable(pageId, section.id, globals::game::isVR);
		auto [entry, inserted] = navigation.try_emplace(a_id);
		auto& state = entry->second;
		state.singlePage = singlePage;
		if (inserted) {
			state.selected = SettingsNavigation::PerformanceSection(pageId);
			state.pending = true;
		}
		state.canSelect = std::move(a_canSelect);
		bool rejectedSelection = false;
		bool activatedTopTab = false;
		state.sections = sections;
		if (state.selected != "overview" && std::ranges::none_of(sections, [&](const Section& step) {
				return step.visible && !step.disabledReason && state.selected == step.id;
			})) {
			state.selected = SettingsNavigation::PerformanceSection(pageId);
			state.pending = true;
		}
		if (!singlePage && state.selected == "overview" && HideOverview())
			Select(a_id, "overview");
		const auto* firstDetail = FirstDetail(state, pageId);
		const bool showOverview = !singlePage && (!HideOverview() || state.selected == "overview" || !firstDetail || HasOverviewOnlyContent(state));
		if (state.showOverview != showOverview)
			state.pending = true;
		state.showOverview = showOverview;
		state.inlineExplanation = !singlePage && !state.showOverview &&
		                          std::ranges::count_if(sections, [](const Section& step) { return step.visible && step.showTab; }) == 1 &&
		                          firstDetail && firstDetail->content == SectionContent::Explanation;
		const bool noAdditionalSettings = std::ranges::any_of(sections, [](const Section& step) { return step.visible && step.content == SectionContent::Explanation; }) &&
		                                  std::ranges::none_of(sections, [](const Section& step) { return step.visible && step.content == SectionContent::Settings; });
		if (noAdditionalSettings && (state.selected == "overview" || std::ranges::any_of(sections, [&](const Section& step) {
				return state.selected == step.id && step.content == SectionContent::Explanation;
			})))
			PageNotice(NoAdditionalSettingsMessage);
		const bool cardOnlySelection = std::ranges::any_of(sections, [&](const Section& step) {
			return step.visible && !step.showTab && state.selected == step.id;
		});
		const auto visibleTabCount = std::ranges::count_if(sections, [](const Section& step) { return step.visible && step.showTab; });
		float performanceActionRightEdge = 0;
		if (state.inlineExplanation) {
			DrawExplanationNavigation(a_id, state, performanceActionRightEdge);
		} else if (!singlePage) {
			auto* window = ImGui::GetCurrentWindow();
			const float workRight = window->WorkRect.Max.x;
			const float contentRight = window->ContentRegionRect.Max.x;
			// Match the fixed scrollbar gutter of the settings viewport below the tabs.
			window->WorkRect.Max.x -= ImGui::GetStyle().ScrollbarSize;
			window->ContentRegionRect.Max.x -= ImGui::GetStyle().ScrollbarSize;
			const SKSE::stl::scope_exit restoreWidth([&] {
				window->WorkRect.Max.x = workRight;
				window->ContentRegionRect.Max.x = contentRight;
			});
			const float font = ImGui::GetFontSize();
			const auto accent = globals::menu->GetTheme().StatusPalette.InfoColor;
			const float tabCount = (state.showOverview ? 1.0f : 0.0f) + static_cast<float>(visibleTabCount);
			const float iconWidth = SettingsBarHeight();
			const auto toolCount = std::ranges::count_if(sections, IsFeatureTool);
			const float availableTabs = std::max(1.0f, ImGui::GetContentRegionAvail().x - (iconWidth + 1) * static_cast<float>(toolCount) - tabCount);
			float naturalTabs = state.showOverview ? ImGui::CalcTextSize("Overview").x + font * .5f : 0;
			for (const auto& step : sections)
				if (step.visible && step.showTab)
					naturalTabs += ImGui::CalcTextSize(step.title).x + font * .5f;
			const float tabScale = std::min(1.0f, availableTabs / naturalTabs);
			const float extraTabWidth = std::max(0.0f, availableTabs - naturalTabs) / tabCount;
			ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, { font * .75f, font * SettingsBarVerticalPadding });
			ImGui::PushStyleVar(ImGuiStyleVar_TabRounding, 0);
			ImGui::PushStyleVar(ImGuiStyleVar_TabBarBorderSize, 0);
			ImGui::PushStyleVar(ImGuiStyleVar_ItemInnerSpacing, { 1, ImGui::GetStyle().ItemInnerSpacing.y });
			const std::pair<ImGuiCol, ImGuiCol> tabColors[]{
				{ ImGuiCol_Tab, ImGuiCol_FrameBg },
				{ ImGuiCol_TabSelected, cardOnlySelection ? ImGuiCol_FrameBg : ImGuiCol_Header },
				{ ImGuiCol_TabHovered, ImGuiCol_TabHovered },
				{ ImGuiCol_TabDimmed, ImGuiCol_TabDimmed },
				{ ImGuiCol_TabDimmedSelected, cardOnlySelection ? ImGuiCol_TabDimmed : ImGuiCol_TabDimmedSelected }
			};
			for (const auto& [tab, source] : tabColors) {
				const bool inactive = tab == ImGuiCol_Tab || tab == ImGuiCol_TabDimmed ||
				                      (cardOnlySelection && (tab == ImGuiCol_TabSelected || tab == ImGuiCol_TabDimmedSelected));
				ImGui::PushStyleColor(tab, SettingsBarColor(source, inactive));
			}
			ImGui::PushStyleColor(ImGuiCol_TabSelectedOverline, { 0, 0, 0, 0 });
			const SKSE::stl::scope_exit restoreStyle([count = static_cast<int>(std::size(tabColors)) + 1] { ImGui::PopStyleColor(count); ImGui::PopStyleVar(4); });
			if (ImGui::BeginTabBar("##SetupTabs", ImGuiTabBarFlags_FittingPolicyResizeDown | ImGuiTabBarFlags_NoTabListScrollingButtons)) {
				const SKSE::stl::scope_exit endTabs([] { ImGui::EndTabBar(); });
				const auto requested = state.selected;
				const bool restoreSelection = state.pending || ImGui::IsWindowAppearing();
				auto* tabBar = ImGui::GetCurrentTabBar();
				const auto retainedTab = tabBar->SelectedTabId;
				const auto queuedTab = !restoreSelection ? tabBar->NextSelectedTabId : 0;
				auto tab = [&](const char* id, const char* title, const char* help, const char* disabledReason = nullptr) {
					const auto disabled = Util::DisableGuard(disabledReason != nullptr);
					ImGui::PushID(id);
					const SKSE::stl::scope_exit restoreId([] { ImGui::PopID(); });
					const bool pinned = std::string_view(id) == "overview";
					const ImGuiTabItemFlags flags = (pinned ? ImGuiTabItemFlags_Leading : ImGuiTabItemFlags_None) |
					                                (restoreSelection && requested == id ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None);
					const float titleWidth = ImGui::CalcTextSize(title).x;
					const float width = (titleWidth + font * .5f) * tabScale + extraTabWidth;
					ImGui::SetNextItemWidth(width);
					ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, { std::max(0.0f, (width - titleWidth) * .5f), font * SettingsBarVerticalPadding });
					ImGui::PushStyleColor(ImGuiCol_Text, { 0, 0, 0, 0 });
					const bool active = ImGui::BeginTabItem(title, nullptr, flags);
					ImGui::PopStyleColor();
					ImGui::PopStyleVar();
					const auto tabId = ImGui::GetItemID();
					// Native arrows and right-clicks select tabs without activating the tab item.
					const bool nativeSelection = tabBar->NextSelectedTabId == tabId || (active && queuedTab == tabId) ||
					                             (active && !restoreSelection && tabBar->SelectedTabId != retainedTab && ImGui::TabBarFindTabByID(tabBar, retainedTab));
					// ImGui can retain the previous active tab while applying SetSelected.
					if ((active && !cardOnlySelection && (!restoreSelection || requested == id)) || (cardOnlySelection && (ImGui::IsItemActivated() || ImGui::IsItemClicked(ImGuiMouseButton_Right) || nativeSelection))) {
						if (state.selected != id) {
							if (!Select(a_id, id))
								rejectedSelection = true;
							else
								activatedTopTab = cardOnlySelection;
						}
					}
					if (active)
						ImGui::EndTabItem();
					const auto minimum = ImGui::GetItemRectMin();
					const auto maximum = ImGui::GetItemRectMax();
					const auto* bar = ImGui::GetCurrentTabBar();
					const ImVec2 clipMin{ std::max(minimum.x, pinned ? bar->BarRect.Min.x : bar->ScrollingRectMinX), minimum.y };
					const ImVec2 clipMax{ std::min(maximum.x, pinned ? bar->BarRect.Max.x : bar->ScrollingRectMaxX), maximum.y };
					if (clipMin.x < clipMax.x) {
						auto* draw = ImGui::GetWindowDrawList();
						draw->PushClipRect(clipMin, clipMax, true);
						const SKSE::stl::scope_exit unclip([draw] { draw->PopClipRect(); });
						if (active && !cardOnlySelection)
							draw->AddLine({ minimum.x, maximum.y - 1 }, { maximum.x, maximum.y - 1 }, ImGui::GetColorU32(accent), 2);
						draw->AddText({ minimum.x + std::max(0.0f, (maximum.x - minimum.x - titleWidth) * .5f), minimum.y + font * SettingsBarVerticalPadding },
							ImGui::GetColorU32(active && !cardOnlySelection ? accent : ImGui::GetStyleColorVec4(ImGuiCol_Text)), title);
					}
					Util::AddTooltip(disabledReason ? disabledReason : help, ImGuiHoveredFlags_AllowWhenDisabled);
				};
				if (state.showOverview)
					tab("overview", "Overview", "Start here. Choose a card to open its settings.");
				for (const auto& step : sections)
					if (step.visible && step.showTab)
						tab(step.id, step.title, step.guidance ? step.guidance : step.description, step.disabledReason);
				for (const auto& step : sections)
					if (IsFeatureTool(step)) {
						activatedTopTab |= DrawFeatureToolTab(a_id, step, iconWidth, accent,
							std::string_view(step.id) == "performance" ? &performanceActionRightEdge : nullptr);
					}
			}
		}
		state.pending = rejectedSelection || activatedTopTab;
		selected = state.selected;
		const bool childPage = !a_childPageSection.empty() && selected == a_childPageSection;
		contentLeftPadding = !childPage && selected == "overview" ? ImGui::GetStyle().WindowPadding.x : 0;
		{
			ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, { 0, childPage ? 0 : ImGui::GetStyle().WindowPadding.y });
			const SKSE::stl::scope_exit restorePadding([] { ImGui::PopStyleVar(); });
			// Conditional controls must not change the available width and reflow neighbouring columns.
			const ImGuiWindowFlags contentFlags = childPage ? ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse : ImGuiWindowFlags_AlwaysVerticalScrollbar;
			contentVisible = ImGui::BeginChild(std::format("##SettingsContent/{}", selected).c_str(), { 0, 0 }, ImGuiChildFlags_AlwaysUseWindowPadding, contentFlags);
		}
		if (contentLeftPadding > 0)
			ImGui::Indent(contentLeftPadding);
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (contentVisible)
			devBenchViewport.emplace(pageId, selected, !PerformanceTuningRenderer::BlocksSettingsInteraction());
#endif
		if (contentVisible && selected == "performance")
			PerformancePage::DrawSaveChoice(activeFeature, performanceActionRightEdge);
		if (contentVisible && activeFeatureScope) {
			contentDisabled = activeFeatureScope->DrawContentControls(selected != "overview" && selected != "performance" && selected != "profiling");
			if (contentDisabled)
				ImGui::BeginDisabled();
		}
		if (contentVisible && !childPage && (singlePage || selected != "overview"))
			controlLayout = std::make_unique<Util::Widgets::ControlLayout>();
		if (!contentVisible || (selected != "performance" && !(SettingsNavigation::IsPerformancePage(pageId) && selected == "tuning")))
			PerformanceTuningRenderer::NotifyOverviewInactive();
		if (contentVisible && selected == "performance")
			PerformanceTuningRenderer::RenderMeasurementSuite(activeFeature);
		if (contentVisible && selected == "profiling") {
			if (!globals::profiler)
				PageNotice("Profiling is waiting for the renderer to initialize.", NoticeKind::Unavailable);
			else if (activeFeature)
				ProfilingRenderer::RenderFeatureTimers(activeFeature->GetShortName());
			else
				ProfilingRenderer::RenderStatistics();
		}
		if (contentVisible && !singlePage && selected == "overview") {
			DrawOverview(a_id);
			// A clicked card changes the next frame, keeping this frame's layout intact.
			for (const auto& step : sections)
				if (step.visible && ImGui::GetStateStorage()->GetBool(ImGui::GetID(step.id))) {
					ImGui::GetStateStorage()->SetBool(ImGui::GetID(step.id), false);
					Select(a_id, step.id);
				}
		}
	}

	SettingsPage::~SettingsPage()
	{
		SectionPanelScope::CloseCurrent();
#ifdef DEVBENCH_BRIDGE_ENABLED
		devBenchViewport.reset();
#endif
		controlLayout.reset();
		if (contentDisabled)
			ImGui::EndDisabled();
		if (contentLeftPadding > 0)
			ImGui::Unindent(contentLeftPadding);
		ImGui::EndChild();
		ImGui::PopID();
	}

	bool SettingsPage::Is(std::string_view a_section) const
	{
		return contentVisible && selected == a_section;
	}

	int ChoiceCards(const char* a_id, int a_selected, std::span<const Choice> a_choices, int* a_doubleClicked, bool a_presets, int* a_restored)
	{
		if (a_doubleClicked)
			*a_doubleClicked = -1;
		if (a_restored)
			*a_restored = -1;
		if (a_choices.empty())
			return -1;
		ImGui::PushID(a_id);
		const SKSE::stl::scope_exit restore([] { ImGui::PopID(); });
		const float line = ImGui::GetTextLineHeight();
		const auto restoreWidth = [&](const Choice& choice) { return a_restored && choice.restoreTooltip ? line * (cardRestoreExtent + cardRestoreGap) : 0.0f; };
		const float available = std::max(1.0f, ImGui::GetContentRegionAvail().x);
		const int count = static_cast<int>(a_choices.size());
		float minimumWidth = line * 8;
		int maximumColumns = 0, groupSize = 0;
		for (const auto& choice : a_choices) {
			if (choice.startNewRow) {
				maximumColumns = std::max(maximumColumns, groupSize);
				groupSize = 0;
			}
			++groupSize;
			const auto title = choice.toggle ? std::string("Off: ") + choice.title : std::string(choice.title);
			minimumWidth = std::max(minimumWidth, ImGui::GetFont()->CalcTextSizeA(line * cardTitleScale, FLT_MAX, 0, title.c_str()).x + line * 1.5f + restoreWidth(choice));
		}
		maximumColumns = std::max(maximumColumns, groupSize);
		const int columns = std::clamp(static_cast<int>((available + line * .65f) / (minimumWidth + line * .65f)), 1, maximumColumns);
		const float gap = line * .65f;
		const float width = (available - (columns - 1) * gap) / columns;
		float height = line * 3.2f;
		for (const auto& choice : a_choices) {
			const auto title = choice.toggle ? std::string("Off: ") + choice.title : std::string(choice.title);
			height = std::max(height, MeasureCardText({ choice.id, title.c_str(), choice.description }, width, 0, false, restoreWidth(choice)).height);
		}
		const auto origin = ImGui::GetCursorScreenPos();
		int clicked = -1;
		const auto lastClickId = ImGui::GetID("##LastChoiceClick");
		int cell = 0;
		for (int index = 0; index < count; ++index) {
			const auto& choice = a_choices[index];
			if (choice.startNewRow && cell % columns != 0)
				cell += columns - cell % columns;
			const ImVec2 minimum{ origin.x + (cell % columns) * (width + gap), origin.y + (cell / columns) * (height + gap) };
			++cell;
			auto guard = Util::DisableGuard(!choice.enabled);
			const float trailingWidth = restoreWidth(choice);
			const float restoreExtent = std::min(line * cardRestoreExtent, std::max(1.0f, width - line * cardRestoreInset * 2));
			const ImVec2 restoreMinimum{ minimum.x + width - line * cardRestoreInset - restoreExtent, minimum.y + line * cardRestoreInset };
			const ImVec2 restoreMaximum{ restoreMinimum.x + restoreExtent, restoreMinimum.y + restoreExtent };
			bool restoreHovered = false;
			if (trailingWidth > 0) {
				ImGui::PushID(choice.id);
				const SKSE::stl::scope_exit restoreId([] { ImGui::PopID(); });
				ImGui::SetCursorScreenPos(restoreMinimum);
				// Submit the nested action first so its click cannot activate the surrounding card.
				if (ImGui::InvisibleButton("Restore supplied preset", { restoreExtent, restoreExtent }, ImGuiButtonFlags_EnableNav))
					*a_restored = index;
				restoreHovered = ImGui::IsItemHovered() || ImGui::IsItemFocused();
				Util::AddTooltip(choice.restoreTooltip, ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_AllowWhenDisabled);
			}
			const std::string title = choice.toggle ? std::string(choice.selected ? "On: " : "Off: ") + choice.title : choice.title;
			if (DrawSettingsCard({ choice.id, title.c_str(), choice.description }, minimum, { width, height }, 0, choice.selected || index == a_selected, false, choice.groupColor, a_presets, trailingWidth)) {
				clicked = index;
				ImGui::GetStateStorage()->SetInt(lastClickId, static_cast<int>(ImGui::GetItemID()));
			}
			if (a_doubleClicked && ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) &&
				ImGui::GetStateStorage()->GetInt(lastClickId) == static_cast<int>(ImGui::GetItemID()))
				*a_doubleClicked = index;
			Util::AddTooltip(choice.tooltip, ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_AllowWhenDisabled);
			if (trailingWidth > 0) {
				auto* draw = ImGui::GetWindowDrawList();
				if (restoreHovered)
					draw->AddRectFilled(restoreMinimum, restoreMaximum, ImGui::GetColorU32(ImGuiCol_ButtonHovered), line * .2f);
				const float padding = restoreExtent * .15f;
				Util::DrawActionGlyph(draw, Util::ActionGlyph::LoadSettings,
					{ restoreMinimum.x + padding, restoreMinimum.y + padding }, { restoreMaximum.x - padding, restoreMaximum.y - padding }, ImGui::GetColorU32(ImGuiCol_Text));
			}
		}
		const int rows = (cell + columns - 1) / columns;
		ImGui::SetCursorScreenPos({ origin.x, origin.y + rows * height + (rows - 1) * gap });
		ImGui::Dummy({ available, line * .25f });
		return clicked;
	}

	bool ChoiceSetting(const char* a_label, int* a_selected, std::span<const Choice> a_choices)
	{
		if (a_choices.empty())
			return false;
		MenuUI::SectionPanelScope sectionPanels;
		SectionHeading(a_label);
		const int choice = ChoiceCards(a_label, *a_selected, a_choices);
		if (choice < 0 || choice == *a_selected)
			return false;
		*a_selected = choice;
		return true;
	}

	bool ChoiceSetting(const char* a_label, int* a_selected, const char* const a_items[], int a_count)
	{
		if (a_count <= 0)
			return false;
		std::vector<Choice> choices;
		choices.reserve(a_count);
		for (int index = 0; index < a_count; ++index)
			choices.push_back({ a_items[index], a_items[index], "", a_items[index] });
		return ChoiceSetting(a_label, a_selected, choices);
	}

	bool ChoiceSetting(const char* a_label, int* a_selected, const char* a_items)
	{
		std::vector<const char*> choices;
		for (auto* item = a_items; item && *item; item += std::strlen(item) + 1)
			choices.push_back(item);
		return ChoiceSetting(a_label, a_selected, choices.data(), static_cast<int>(choices.size()));
	}

	bool NavigationChoice(const char* a_label, int* a_selected, const char* const a_items[], int a_count)
	{
		const bool navigated = SettingsSearch::SelectNavigationChoice(a_label, *a_selected, a_items, a_count);
		return ChoiceSetting(a_label, a_selected, a_items, a_count) || navigated;
	}

	void SectionHeading(const char* a_label, const char* a_help)
	{
		if (ImGui::GetCurrentWindow()->SkipItems)
			return;
		SectionPanelScope::BeginSection();
		ImGui::PushFont(ImGui::GetFont(), ImGui::GetStyle().FontSizeBase * SectionPanelStyle::HeadingScale);
		ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_CheckMark));
		const SKSE::stl::scope_exit restore([] { ImGui::PopStyleColor(); ImGui::PopFont(); });
		ImGui::TextUnformatted(a_label, ImGui::FindRenderedTextEnd(a_label));
		SettingsSearch::NotifyControl(a_label);
		if (a_help)
			Util::AddTooltip(a_help, ImGuiHoveredFlags_AllowWhenDisabled);
		ImGui::Spacing();
	}

	void InstructionsPanel(const char* a_label, const char* a_childId, const char* a_text)
	{
		ImGui::Dummy({ 0.0f, instructionsSpacing });
		const bool expanded = ImGui::CollapsingHeader(a_label);
		Util::AddTooltip("Show or hide instructions for this section.");
		if (!expanded)
			return;
		const float lineHeight = ImGui::GetTextLineHeightWithSpacing();
		const float height = std::clamp(ImGui::GetContentRegionAvail().y - lineHeight * instructionsReservedLines,
			lineHeight * instructionsMinimumLines, lineHeight * instructionsMaximumLines);
		const bool visible = ImGui::BeginChild(a_childId, { 0.0f, height }, ImGuiChildFlags_Borders, ImGuiWindowFlags_AlwaysVerticalScrollbar);
		const SKSE::stl::scope_exit endChild([] { ImGui::EndChild(); });
		if (!visible)
			return;
		ImGui::PushTextWrapPos(0.0f);
		const SKSE::stl::scope_exit restoreWrap([] { ImGui::PopTextWrapPos(); });
		ImGui::TextUnformatted(a_text);
	}

	bool AvailabilityNotice(const char* a_text, const char* a_link)
	{
		PageNotice(a_text, NoticeKind::Unavailable);
		return a_link && ImGui::Button(a_link);
	}

	void DetailText(const char* a_text)
	{
		ImGui::PushFont(ImGui::GetFont(), ImGui::GetStyle().FontSizeBase * cardSummaryScale);
		const SKSE::stl::scope_exit restore([] { ImGui::PopFont(); });
		ImGui::TextWrapped("%s", a_text);
	}

	bool DetailNote(const char* a_text, const char* a_link)
	{
		const float line = ImGui::GetTextLineHeight();
		const float inset = line;
		const float width = std::max(1.0f, ImGui::GetContentRegionAvail().x);
		const float textWidth = std::max(1.0f, width - inset * 2);
		const float textHeight = ImGui::GetFont()->CalcTextSizeA(line * cardSummaryScale, FLT_MAX, textWidth, a_text).y;
		const float height = textHeight + inset * 2 + (a_link ? line * 3 : 0);
		const auto start = ImGui::GetCursorScreenPos();
		const ImVec2 end{ start.x + width, start.y + height };
		auto* draw = ImGui::GetWindowDrawList();
		draw->AddRectFilled(start, end, ImGui::GetColorU32(ImGuiCol_FrameBg), line * .2f);
		draw->AddLine(start, { start.x, end.y }, ImGui::GetColorU32(Util::Color::SecondaryText()), 2);
		draw->AddText(nullptr, line * cardSummaryScale, { start.x + inset, start.y + inset }, ImGui::GetColorU32(ImGuiCol_Text), a_text, nullptr, textWidth);
		bool clicked = false;
		if (a_link) {
			ImGui::SetCursorScreenPos({ start.x + inset, start.y + inset + textHeight + line * .3f });
			clicked = ImGui::Button(a_link, { std::min(textWidth, ImGui::CalcTextSize(a_link).x + line * 2), line * 2.2f });
			Util::AddTooltip("Open these settings. Your current settings are kept.");
		}
		ImGui::SetCursorScreenPos(start);
		ImGui::Dummy({ width, height });
		return clicked;
	}

	namespace
	{
		ImVec4 NoticeColor(NoticeKind kind)
		{
			switch (kind) {
			case NoticeKind::Error:
			case NoticeKind::Unavailable:
			case NoticeKind::Pending:
				return Util::Color::Readiness(false);
			default:
				return Util::Color::SecondaryText();
			}
		}
	}

	PageNoticeScope::PageNoticeScope() : previous(activeNoticeScope), owner(ImGui::GetCurrentWindow())
	{
		activeNoticeScope = this;
	}

	PageNoticeScope::~PageNoticeScope()
	{
		activeNoticeScope = previous;
		if (font && !notices.empty())
			Draw();
	}

	bool PageNoticeScope::AcceptsCurrentWindow() const
	{
		for (auto* window = ImGui::GetCurrentWindow(); window; window = window->ParentWindow) {
			if (window == owner)
				return true;
			if (window->Flags & (ImGuiWindowFlags_Popup | ImGuiWindowFlags_Tooltip))
				return false;
		}
		return false;
	}

	void PageNoticeScope::Reserve(float a_leftInset)
	{
		IM_ASSERT(ImGui::GetCurrentWindow() == owner && !font);
		font = ImGui::GetFont();
		fontBaseSize = ImGui::GetStyle().FontSizeBase;
		lineHeight = ImGui::GetTextLineHeightWithSpacing();
		position = ImGui::GetCursorScreenPos();
		position.x += a_leftInset;
		size = { std::max(1.0f, ImGui::GetContentRegionAvail().x - a_leftInset), lineHeight * 2 };
		ImGui::Dummy({ 0, size.y });
	}

	void PageNoticeScope::Draw()
	{
		IM_ASSERT(ImGui::GetCurrentWindow() == owner);
		std::stable_sort(notices.begin(), notices.end(), [](const Notice& left, const Notice& right) { return left.kind > right.kind; });
		ImGui::PushFont(font, fontBaseSize);
		const SKSE::stl::scope_exit restore([] { ImGui::PopFont(); });
		// The header already owns this space; late feedback must not advance the layout.
		if (!ImGui::ItemAdd({ position, { position.x + size.x, position.y + size.y } }, 0))
			return;
		auto* draw = ImGui::GetWindowDrawList();
		draw->PushClipRect(position, { position.x + size.x, position.y + size.y }, true);
		const SKSE::stl::scope_exit unclip([draw] { draw->PopClipRect(); });
		const auto drawLine = [&](std::string_view text, int row, NoticeKind kind) {
			const ImVec2 start{ position.x, position.y + lineHeight * row };
			const ImVec2 end{ start.x + size.x, start.y + ImGui::GetTextLineHeight() };
			const auto textSize = ImGui::CalcTextSize(text.data(), text.data() + text.size(), false);
			ImGui::PushStyleColor(ImGuiCol_Text, NoticeColor(kind));
			const SKSE::stl::scope_exit restoreColor([] { ImGui::PopStyleColor(); });
			ImGui::RenderTextEllipsis(draw, start, end, end.x, text.data(), text.data() + text.size(), &textSize);
		};
		const auto singleLine = [](const std::string& text) {
			auto result = text;
			std::ranges::replace(result, '\n', ' ');
			std::ranges::replace(result, '\r', ' ');
			return result;
		};
		const auto text = singleLine(notices.front().text);
		if (notices.size() == 1) {
			const char* begin = text.data();
			const char* end = begin + text.size();
			const char* split = font->CalcWordWrapPosition(ImGui::GetFontSize(), begin, end, size.x);
			if (split == begin)
				split = end;
			drawLine({ begin, static_cast<size_t>(split - begin) }, split == end ? 1 : 0, notices.front().kind);
			while (split < end && (*split == ' ' || *split == '\t'))
				++split;
			if (split < end)
				drawLine({ split, static_cast<size_t>(end - split) }, 1, notices.front().kind);
		} else {
			drawLine(text, 0, notices.front().kind);
			if (notices.size() == 2)
				drawLine(singleLine(notices[1].text), 1, notices[1].kind);
			else
				drawLine(std::format("{} more notifications (hover for details)", notices.size() - 1), 1, notices[1].kind);
		}
		if (auto tooltip = Util::HoverTooltipWrapper()) {
			for (const auto& notice : notices) {
				ImGui::PushStyleColor(ImGuiCol_Text, NoticeColor(notice.kind));
				const SKSE::stl::scope_exit restoreColor([] { ImGui::PopStyleColor(); });
				ImGui::TextWrapped("%s", notice.text.c_str());
				if (!notice.details.empty())
					ImGui::TextWrapped("%s", notice.details.c_str());
			}
		}
	}

	void PageNotice(std::string_view a_text, NoticeKind a_kind, std::string_view a_details)
	{
		if (a_text.empty())
			return;
		if (activeNoticeScope && activeNoticeScope->AcceptsCurrentWindow()) {
			auto& notices = activeNoticeScope->notices;
			if (std::ranges::none_of(notices, [&](const auto& notice) { return notice.text == a_text && notice.kind == a_kind; }))
				notices.push_back({ std::string(a_text), a_kind, std::string(a_details) });
			return;
		}
		ImGui::PushStyleColor(ImGuiCol_Text, NoticeColor(a_kind));
		const SKSE::stl::scope_exit restoreColor([] { ImGui::PopStyleColor(); });
		ImGui::TextWrapped("%.*s", static_cast<int>(a_text.size()), a_text.data());
		if (!a_details.empty())
			Util::AddTooltip(std::string(a_details).c_str());
	}

	void ActionFeedback::UpdateShellOpen(Util::ShellOpenRequest& request)
	{
		if (auto failure = request.Poll()) {
			error = !failure->empty();
			message = error ? std::move(*failure) : "Open request sent to the desktop. Switch to your browser or File Explorer to view it.";
		} else if (request.Pending()) {
			error = false;
			message = "Opening on the desktop...";
		}
	}

	void ActionFeedback::Draw() const
	{
		PageNotice(message, error ? NoticeKind::Error : NoticeKind::Information);
	}

	DetailGrid::DetailGrid(const char* a_id, int a_maxColumns, float a_minColumnWidth)
	{
		const float font = ImGui::GetFontSize();
		const float minimumWidth = a_minColumnWidth > 0 ? a_minColumnWidth : font * 24;
		const int columns = std::clamp(static_cast<int>(ImGui::GetContentRegionAvail().x / minimumWidth), 1, std::max(1, a_maxColumns));
		ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, { font * .6f, font * .22f });
		table = ImGui::BeginTable(a_id, columns, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoPadOuterX);
	}
	DetailGrid::~DetailGrid()
	{
		SectionPanelScope::CloseCurrent();
		if (table)
			ImGui::EndTable();
		ImGui::PopStyleVar();
	}
	void DetailGrid::Next()
	{
		SectionPanelScope::CloseCurrent();
		if (table)
			ImGui::TableNextColumn();
	}

	float ToggleColumnWidth(std::span<const ToggleChoice> a_choices)
	{
		const float font = ImGui::GetFontSize();
		float width = 0;
		for (const auto& choice : a_choices)
			width = std::max(width, ImGui::GetFont()->CalcTextSizeA(font * cardSummaryScale, FLT_MAX, 0, choice.label).x);
		return width + Util::Widgets::CheckboxSize() + ImGui::GetStyle().ItemInnerSpacing.x + font * 1.5f;
	}

	void ToggleGrid(const char* a_id, std::span<const ToggleChoice> a_choices, float a_columnWidth)
	{
		DetailGrid grid(a_id, static_cast<int>(a_choices.size()), a_columnWidth);
		for (const auto& choice : a_choices) {
			grid.Next();
			Util::Widgets::Checkbox(choice.label, choice.value);
			Util::AddTooltip(choice.tooltip, ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_AllowWhenDisabled);
		}
	}

	void SettingsPage::DrawOverview(const char* a_page)
	{
		std::vector<const Section*> cards;
		for (const auto& step : sections) {
			if (!step.visible)
				continue;
			if (step.overview)
				cards.push_back(&step);
		}
		if (cards.empty())
			return;
		const float line = ImGui::GetTextLineHeight();
		const float available = std::max(1.0f, ImGui::GetContentRegionAvail().x);
		auto grid = GetOverviewGrid(available, true);
		if (!overviewTitle.empty()) {
			const float textInset = grid.rail > 0 ? line * stageGuideInset : 0;
			if (textInset > 0)
				ImGui::Indent(textInset);
			const auto headingStart = ImGui::GetCursorScreenPos();
			const float headingWidth = ImGui::GetContentRegionAvail().x;
			const char* hint = "Click a box to open its settings.";
			const char* guidance = !overviewGuidance.empty() ? overviewGuidance.c_str() : !cards.empty() ? cards.front()->description :
			                                                                                               "";
			const float hintWidth = ImGui::CalcTextSize(hint).x;
			const float guidanceWidth = ImGui::CalcTextSize(guidance).x;
			ImGui::PushFont(ImGui::GetFont(), ImGui::GetStyle().FontSizeBase * overviewTitleScale);
			const float titleWidth = ImGui::CalcTextSize(overviewTitle.c_str()).x;
			ImGui::TextUnformatted(overviewTitle.c_str());
			const float headingBottom = std::floor(ImGui::GetItemRectMin().y) + Util::Widgets::VisibleTextEnd(overviewTitle.c_str()).y;
			ImGui::PopFont();
			const float supportingTextY = headingBottom - Util::Widgets::VisibleTextEnd(guidance).y;
			const bool inlineGuidance = titleWidth + guidanceWidth + hintWidth + line * 2 < headingWidth;
			if (*guidance && inlineGuidance) {
				ImGui::SameLine(0, line);
				ImGui::SetCursorScreenPos({ ImGui::GetCursorScreenPos().x, supportingTextY });
				ImGui::TextColored(Util::Color::SecondaryText(), "%s", guidance);
			}
			if (titleWidth + hintWidth + line < headingWidth) {
				ImGui::SameLine();
				ImGui::SetCursorScreenPos({ headingStart.x + headingWidth - hintWidth, headingBottom - Util::Widgets::VisibleTextEnd(hint).y });
			}
			ImGui::TextColored(Util::Color::SecondaryText(), "%s", hint);
			if (*guidance && !inlineGuidance) {
				ImGui::PushTextWrapPos(0);
				ImGui::TextColored(Util::Color::SecondaryText(), "%s", guidance);
				ImGui::PopTextWrapPos();
			}
			ImGui::Dummy({ 0, line * .4f });

			if (textInset > 0)
				ImGui::Unindent(textInset);
		}
		const float availableHeight = ImGui::GetContentRegionAvail().y - ImGui::GetStyle().ItemSpacing.y;
		const float rowGap = line * overviewRowGap;
		const auto cardHeight = [&](const OverviewGrid& candidate) {
			const int rows = (static_cast<int>(cards.size()) + candidate.columns - 1) / candidate.columns;
			float height = std::clamp((availableHeight - rowGap * (rows - 1)) / rows, 0.0f, line * overviewCardHeight);
			for (size_t index = 0; index < cards.size(); ++index)
				height = std::max(height, MeasureCardText(*cards[index], candidate.width, static_cast<int>(index) + 1, true).height);
			return height;
		};
		const auto gridHeight = [&](const OverviewGrid& candidate) {
			const int rows = (static_cast<int>(cards.size()) + candidate.columns - 1) / candidate.columns;
			return cardHeight(candidate) * rows + rowGap * (rows - 1);
		};
		float requiredHeight = gridHeight(grid);
		// Prefer the familiar flow; add columns before giving a short viewport a scrollbar.
		for (bool showRail : { true, false }) {
			for (int columns = 1; columns <= std::min(4, static_cast<int>(cards.size())) && requiredHeight > availableHeight; ++columns) {
				const auto candidate = MakeOverviewGrid(available, true, columns, showRail);
				if (candidate.width < line * 12)
					continue;
				const float candidateHeight = gridHeight(candidate);
				if (candidateHeight < requiredHeight) {
					grid = candidate;
					requiredHeight = candidateHeight;
				}
			}
		}
		auto& state = navigation.at(a_page);
		state.overviewColumns = grid.columns;
		state.overviewRail = grid.rail > 0;
		const auto [columns, rail, arrow, width] = grid;
		const int rows = (static_cast<int>(cards.size()) + columns - 1) / columns;
		const float height = cardHeight(grid);
		struct StageText
		{
			std::string label;
			ImVec2 size;
		};
		std::vector<StageText> stages;
		const float stageWidth = rail - line * (stageDescriptionInset + .4f);
		const float stageFontSize = ImGui::GetFontSize() * stageTextScale;
		if (rail > 0) {
			for (int row = 0; row < rows; ++row) {
				const auto& first = *cards[row * columns];
				std::string label = first.cardTitle ? first.cardTitle : first.title;
				if (first.stage)
					label = first.stage;
				else if (columns == 2 && row * columns + 1 < static_cast<int>(cards.size())) {
					const auto& next = *cards[row * columns + 1];
					label += std::format(" & {}", next.cardTitle ? next.cardTitle : next.title);
				}
				const auto size = ImGui::GetFont()->CalcTextSizeA(stageFontSize, FLT_MAX, stageWidth, label.c_str());
				stages.push_back({ std::move(label), size });
			}
		}
		const auto accent = globals::menu->GetTheme().StatusPalette.InfoColor;
		const auto origin = ImGui::GetCursorScreenPos();
		auto* draw = ImGui::GetWindowDrawList();
		const ImU32 muted = ImGui::GetColorU32(Util::Color::SecondaryText());

		for (int row = 0; row < rows; ++row) {
			const float y = origin.y + row * (height + rowGap);
			if (rail > 0) {
				const ImVec2 centre{ origin.x + line * stageGuideInset, y + height * .5f };
				if (row + 1 < rows && IsWorkflowSuccessor(*cards[(row + 1) * columns - 1], *cards[(row + 1) * columns]))
					draw->AddLine({ centre.x, centre.y + line * (stageMarkerRadius + .35f) }, { centre.x, centre.y + height + rowGap - line * (stageMarkerRadius + .35f) }, ImGui::GetColorU32(ImGuiCol_Border));
				draw->AddCircle(centre, line * stageMarkerRadius, ImGui::GetColorU32(ImGuiCol_Border));
				const auto number = std::to_string(row + 1);
				const float numberFontSize = line * stageNumberScale;
				const auto numberSize = ImGui::GetFont()->CalcTextSizeA(numberFontSize, FLT_MAX, 0, number.c_str());
				draw->AddText(nullptr, numberFontSize, { centre.x - numberSize.x * .5f, centre.y - numberSize.y * .5f }, ImGui::GetColorU32(accent), number.c_str());
				auto stage = stages[row];
				if (stage.size.y > height - line * .8f) {
					stage.label = cards[row * columns]->title;
					stage.size = ImGui::GetFont()->CalcTextSizeA(stageFontSize, FLT_MAX, stageWidth, stage.label.c_str());
				}
				draw->AddText(nullptr, stageFontSize, { origin.x + line * stageDescriptionInset, centre.y - stage.size.y * .5f }, muted, stage.label.c_str(), nullptr, stageWidth);
			}
			for (int column = 0; column < columns; ++column) {
				const int index = row * columns + column;
				if (index >= static_cast<int>(cards.size()))
					break;
				const auto& step = *cards[index];
				const ImVec2 minimum{ origin.x + rail + column * (width + arrow), y };
				DrawCard(step, minimum, { width, height }, index + 1);
				if (column + 1 >= columns || index + 1 >= static_cast<int>(cards.size()) || !IsWorkflowSuccessor(step, *cards[index + 1]))
					continue;
				const float x = minimum.x + width + arrow * .25f;
				const float middle = y + height * .5f;
				const float length = arrow * .5f;
				draw->AddLine({ x, middle }, { x + length, middle }, muted);
				draw->AddLine({ x + length - line * .25f, middle - line * .25f }, { x + length, middle }, muted);
				draw->AddLine({ x + length - line * .25f, middle + line * .25f }, { x + length, middle }, muted);
			}
		}
		ImGui::SetCursorScreenPos({ origin.x, origin.y + rows * height + (rows - 1) * rowGap });
		ImGui::Dummy({ available, 0 });
	}

	namespace
	{
		void DrawDottedCardBorder(ImDrawList* draw, ImVec2 minimum, ImVec2 maximum, float rounding, ImU32 colour, float line)
		{
			draw->PathRect(minimum, maximum, rounding);
			const std::vector<ImVec2> outline(draw->_Path.begin(), draw->_Path.end());
			draw->PathClear();
			const float spacing = std::max(3.0f, line * .16f);
			float offset = 0;
			for (size_t i = 0; i < outline.size(); ++i) {
				const auto start = outline[i];
				const auto end = outline[(i + 1) % outline.size()];
				const float length = std::hypot(end.x - start.x, end.y - start.y);
				for (; offset < length; offset += spacing)
					draw->AddCircleFilled(ImLerp(start, end, offset / length), std::max(.55f, line * .025f), colour, 6);
				offset -= length;
			}
		}

		void DrawCardSurface(ImDrawList* draw, ImVec2 minimum, ImVec2 maximum, float rounding, bool hovered, bool inactive)
		{
			const auto background = ImGui::GetStyleColorVec4(ImGuiCol_WindowBg);
			const bool light = background.x + background.y + background.z > 1.5f;
			const ImVec4 lift = light ? ImVec4(-.06f, -.05f, -.045f, 0) : ImVec4(.11f, .14f, .16f, 0);
			const float strength = inactive ? .55f : hovered ? 1.15f :
			                                                   1.0f;
			const ImVec4 top{ std::clamp(background.x + lift.x * strength, 0.0f, 1.0f),
				std::clamp(background.y + lift.y * strength, 0.0f, 1.0f),
				std::clamp(background.z + lift.z * strength, 0.0f, 1.0f), cardOpacity };
			const auto bottom = ImLerp(top, ImVec4(background.x, background.y, background.z, top.w), .22f);
			const int firstVertex = draw->VtxBuffer.Size;
			draw->AddRectFilled(minimum, maximum, ImGui::GetColorU32(top), rounding);
			ImGui::ShadeVertsLinearColorGradientKeepAlpha(draw, firstVertex, draw->VtxBuffer.Size,
				minimum, maximum, ImGui::GetColorU32(top), ImGui::GetColorU32(bottom));
		}

		bool DrawSettingsCard(const Section& step, ImVec2 minimum, ImVec2 size, int a_ordinal, bool selected, bool compact, ImVec4 groupColor, bool preset, float titleTrailingWidth)
		{
			const auto& style = ImGui::GetStyle();
			const float line = ImGui::GetTextLineHeight();
			const float width = size.x, height = size.y, y = minimum.y;
			const auto accent = preset ? ThemePalette::As<ImVec4>(ThemePalette::Info) : globals::menu->GetTheme().StatusPalette.InfoColor;
			const auto muted = ImGui::GetColorU32(Util::Color::SecondaryText());
			auto* draw = ImGui::GetWindowDrawList();
			const ImVec2 maximum{ minimum.x + width, y + height };
			ImGui::SetCursorScreenPos(minimum);
			const bool clicked = ImGui::InvisibleButton(step.id, { width, height }, ImGuiButtonFlags_EnableNav);
			const bool hovered = ImGui::IsItemHovered() || ImGui::IsItemFocused();
			const bool inactive = !step.active || (GImGui->CurrentItemFlags & ImGuiItemFlags_Disabled);
			const float rounding = line * .45f;
			const ImU32 border = ImGui::GetColorU32(hovered || selected ? accent : style.Colors[ImGuiCol_Border]);
			DrawCardSurface(draw, minimum, maximum, rounding, hovered, inactive);
			if (groupColor.w > 0)
				draw->AddLine({ minimum.x + rounding, minimum.y + line * .16f }, { maximum.x - rounding, minimum.y + line * .16f }, ImGui::GetColorU32(groupColor), std::max(2.0f, line * .1f));
			const float borderThickness = hovered || selected ? 2.0f : 1.0f;
			const float borderInset = 1.0f + borderThickness * .5f;
			// Keep the stroke and its antialiasing fringe inside pixel-aligned card edges.
			const ImVec2 borderMinimum{ std::ceil(minimum.x) + borderInset, std::ceil(minimum.y) + borderInset };
			const ImVec2 borderMaximum{ std::floor(maximum.x) - borderInset, std::floor(maximum.y) - borderInset };
			const float borderRounding = std::max(0.0f, rounding - borderInset);
			if (borderMaximum.x > borderMinimum.x && borderMaximum.y > borderMinimum.y) {
				if (inactive)
					DrawDottedCardBorder(draw, borderMinimum, borderMaximum, borderRounding, border, line);
				else {
					draw->PathRect(borderMinimum, borderMaximum, borderRounding);
					draw->PathStroke(border, ImDrawFlags_Closed, borderThickness);
				}
			}
			const auto text = MeasureCardText(step, width, a_ordinal, compact, titleTrailingWidth);
			const float inset = text.inset;
			draw->PushClipRect({ minimum.x + inset, minimum.y + inset }, { maximum.x - inset, maximum.y - inset }, true);
			const SKSE::stl::scope_exit unclip([draw] { draw->PopClipRect(); });
			const float titleX = minimum.x + inset + text.titleOffset;
			if (a_ordinal > 0) {
				const auto number = std::format("{:02}", a_ordinal);
				const float numberFontSize = line * stageNumberScale;
				const float numberY = y + inset + (line * cardTitleScale - numberFontSize) * .5f;
				draw->AddText(nullptr, numberFontSize, { minimum.x + inset, numberY }, ImGui::GetColorU32(accent), number.c_str());
				draw->AddLine({ titleX - line * .3f, numberY }, { titleX - line * .3f, numberY + numberFontSize }, ImGui::GetColorU32(ImGuiCol_Border));
			}
			draw->AddText(nullptr, line * cardTitleScale, { titleX, y + inset }, ImGui::GetColorU32(selected ? accent : style.Colors[ImGuiCol_Text]), step.cardTitle ? step.cardTitle : step.title, nullptr, text.titleWidth);
			const float textWidth = std::max(1.0f, width - inset * 2);
			if (!compact && !step.summary.empty())
				draw->AddText(nullptr, line * cardSummaryScale, { minimum.x + inset, y + text.summaryY }, inactive ? muted : ImGui::GetColorU32(ImGuiCol_Text), step.summary.c_str(), nullptr, textWidth);
			draw->AddText(nullptr, line, { minimum.x + inset, y + text.descriptionY }, muted, step.description, nullptr, textWidth);
			return clicked;
		}
	}

	void SettingsPage::DrawCard(const Section& step, ImVec2 minimum, ImVec2 size, int a_ordinal)
	{
		const auto disabled = Util::DisableGuard(step.disabledReason != nullptr);
		if (DrawSettingsCard(step, minimum, size, a_ordinal, false, true))
			ImGui::GetStateStorage()->SetBool(ImGui::GetID(step.id), true);
		Util::AddTooltip(step.disabledReason ? step.disabledReason : step.description, ImGuiHoveredFlags_AllowWhenDisabled);
	}

}
