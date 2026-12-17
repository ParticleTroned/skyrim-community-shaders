#pragma once

#include <algorithm>
#include <imgui.h>
#include <imgui_internal.h>
#include <memory>
#include <vector>

namespace MenuUI
{
	/** Shared spacing and theme mixing for flat groups of settings. */
	struct SectionPanelStyle
	{
		static constexpr float Padding = .55f;
		static constexpr float Gap = .35f;
		static constexpr float Rounding = .18f;
		static constexpr float HeadingScale = 16.0f / 12.0f;
		static constexpr float TabOpacityScale = .50f;
		/** Use the navigation surface at half its opacity before compositing. */
		static ImVec4 Background();
	};

	/** Owns flat section backgrounds; close before leaving the owning window or layout. */
	class SectionPanelScope
	{
	public:
		SectionPanelScope() : previous(current) { current = this; }
		~SectionPanelScope()
		{
			End();
			current = previous;
		}
		SectionPanelScope(const SectionPanelScope&) = delete;
		SectionPanelScope& operator=(const SectionPanelScope&) = delete;

		/** Start a flat sibling panel, reusing an enclosing surface inside nested layouts. */
		static void BeginSection()
		{
			if (current)
				current->Begin();
		}

		/** Finish panels owned by the layout that is about to advance or close. */
		static void CloseCurrent()
		{
			for (auto* scope = current; scope; scope = scope->previous)
				if (scope->open && scope->OwnsCurrentLayout())
					scope->End();
		}

		/** Combined section opacity beneath this window, excluding popup owners. */
		static float BackgroundOpacity()
		{
			float alpha = 0;
			for (auto* owner = ImGui::GetCurrentWindow(); owner; owner = owner->ParentWindow) {
				for (auto* scope = current; scope; scope = scope->previous)
					if (scope->open && scope->window == owner)
						alpha += (1 - alpha) * ImGui::ColorConvertU32ToFloat4(scope->color).w;
				if (!(owner->Flags & ImGuiWindowFlags_ChildWindow) || (owner->Flags & ImGuiWindowFlags_Popup))
					break;
			}
			return alpha;
		}

		/** Resolve an overlay alpha that reaches the target opacity over enclosing sections. */
		static ImVec4 OverlayColor(ImVec4 target)
		{
			const float styleAlpha = ImGui::GetStyle().Alpha;
			const float backgroundAlpha = BackgroundOpacity();
			target.w = styleAlpha > 0 && backgroundAlpha < 1 ?
			               std::clamp((target.w * styleAlpha - backgroundAlpha) / ((1 - backgroundAlpha) * styleAlpha), 0.0f, 1.0f) :
			               0;
			return target;
		}

	private:
		inline static thread_local SectionPanelScope* current = nullptr;
		struct SplitterPool
		{
			std::vector<std::unique_ptr<ImDrawListSplitter>> splitters;
			size_t active = 0;
		};
		static SplitterPool& GetSplitterPool()
		{
			static thread_local SplitterPool pool;
			return pool;
		}
		SectionPanelScope* previous;
		ImGuiWindow* window = nullptr;
		ImGuiTable* table = nullptr;
		ImGuiOldColumns* legacyColumns = nullptr;
		ImDrawListSplitter* splitter = nullptr;
		ImVec2 minimum{};
		float width = 0;
		float padding = 0;
		float workRight = 0;
		float contentRight = 0;
		float indent = 0;
		float rounding = 0;
		ImU32 color = 0;
		int column = -1;
		int legacyColumn = -1;
		int groupDepth = 0;
		bool open = false;

		bool OwnsCurrentLayout() const
		{
			return ImGui::GetCurrentWindow() == window && ImGui::GetCurrentTable() == table &&
			       (!table || table->CurrentColumn == column) && GImGui->GroupStack.Size == groupDepth &&
			       window->DC.CurrentColumns == legacyColumns && (!legacyColumns || legacyColumns->Current == legacyColumn) &&
			       ImAbs(window->DC.Indent.x - indent) < .01f;
		}

		void Begin()
		{
			End();
			CloseCurrent();
			window = ImGui::GetCurrentWindow();
			if (window->SkipItems)
				return;
			for (auto* scope = previous; scope; scope = scope->previous)
				if (scope->open && scope->window == window)
					return;

			const float font = ImGui::GetFontSize();
			width = std::max(1.0f, ImGui::GetContentRegionAvail().x);
			padding = std::min(font * SectionPanelStyle::Padding, width * .1f);
			rounding = std::min(ImGui::GetStyle().FrameRounding, font * SectionPanelStyle::Rounding);
			color = ImGui::GetColorU32(OverlayColor(SectionPanelStyle::Background()));
			ImGui::Dummy({ 0, font * SectionPanelStyle::Gap });
			minimum = ImGui::GetCursorScreenPos();
			table = ImGui::GetCurrentTable();
			column = table ? table->CurrentColumn : -1;
			legacyColumns = window->DC.CurrentColumns;
			legacyColumn = legacyColumns ? legacyColumns->Current : -1;
			workRight = window->WorkRect.Max.x;
			contentRight = window->ContentRegionRect.Max.x;
			// Retain channel buffers across frames; nested windows need independent splitters.
			auto& pool = GetSplitterPool();
			if (pool.active == pool.splitters.size())
				pool.splitters.push_back(std::make_unique<ImDrawListSplitter>());
			splitter = pool.splitters[pool.active++].get();
			splitter->Split(window->DrawList, 2);
			splitter->SetCurrentChannel(window->DrawList, 1);
			ImGui::BeginGroup();
			groupDepth = GImGui->GroupStack.Size;
			ImGui::Indent(padding);
			indent = window->DC.Indent.x;
			window->WorkRect.Max.x -= padding;
			window->ContentRegionRect.Max.x -= padding;
			ImGui::PushItemWidth(std::max(1.0f, width - padding * 2));
			ImGui::Dummy({ 0, padding });
			open = true;
		}

		void End()
		{
			if (!open)
				return;
			IM_ASSERT(OwnsCurrentLayout() && "Close section panels before leaving their window, table cell or group");
			ImGui::Dummy({ std::max(1.0f, width - padding * 2), padding });
			ImGui::PopItemWidth();
			window->WorkRect.Max.x = workRight;
			window->ContentRegionRect.Max.x = contentRight;
			ImGui::Unindent(padding);
			ImGui::EndGroup();
			const ImVec2 maximum{ minimum.x + width, ImGui::GetItemRectMax().y };
			splitter->SetCurrentChannel(window->DrawList, 0);
			window->DrawList->AddRectFilled(minimum, maximum, color, rounding);
			splitter->Merge(window->DrawList);
			auto& pool = GetSplitterPool();
			IM_ASSERT(pool.active > 0 && pool.splitters[pool.active - 1].get() == splitter);
			--pool.active;
			open = false;
		}
	};
}
