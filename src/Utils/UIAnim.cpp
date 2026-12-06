#include "Utils/UIAnim.h"

#include "Globals.h"
#include "Menu.h"
#include "Menu/ThemeManager.h"
#include "Utils/UI.h"
#include "Utils/UISurface.h"

#include <imgui_internal.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <unordered_map>
#include <vector>
#include <winrt/base.h>

namespace Util::Anim
{
	using Constants = ThemeManager::Constants;
	static bool animationVisible = false;

	namespace
	{
		/// True when `frameKey` was not touched last frame (a new visit); marks it touched this frame.
		bool FirstFrameOfVisit(ImGuiStorage* storage, ImGuiID frameKey)
		{
			const int frame = ImGui::GetFrameCount();
			const bool fresh = storage->GetInt(frameKey, -10) < frame - 1;
			storage->SetInt(frameKey, frame);
			return fresh;
		}
	}

	bool ReducedMotion()
	{
		return !animationVisible || !globals::menu || globals::menu->GetSettings().ReduceUIAnimations;
	}

	float Speed()
	{
		const float speed = globals::menu ? globals::menu->GetSettings().AnimationSpeed : 1.0f;
		return std::isfinite(speed) ? std::clamp(speed, Constants::ANIM_SPEED_MIN, Constants::ANIM_SPEED_MAX) : 1.0f;
	}

	float EaseOutCubic(float t)
	{
		t = std::clamp(t, 0.0f, 1.0f);
		const float inv = 1.0f - t;
		return 1.0f - inv * inv * inv;
	}

	float EaseInOut(float t)
	{
		t = std::clamp(t, 0.0f, 1.0f);
		return t * t * (3.0f - 2.0f * t);
	}

	float Smooth(float current, float target, float rate)
	{
		if (ReducedMotion() || std::abs(target - current) < Constants::ANIM_EPSILON)
			return target;
		struct Coefficient
		{
			float rate = 0, amount = 0;
		};
		static std::array<Coefficient, 16> coefficients{};
		static int frame = -1;
		static size_t count = 0;
		static float speed = 0, deltaTime = -1;
		static ImGuiContext* context = nullptr;
		const float requestedSpeed = Speed();
		if (frame != ImGui::GetFrameCount() || speed != requestedSpeed || deltaTime != ImGui::GetIO().DeltaTime || context != ImGui::GetCurrentContext()) {
			frame = ImGui::GetFrameCount();
			speed = requestedSpeed;
			deltaTime = ImGui::GetIO().DeltaTime;
			context = ImGui::GetCurrentContext();
			count = 0;
		}
		for (size_t i = 0; i < count; ++i)
			if (coefficients[i].rate == rate)
				return current + (target - current) * coefficients[i].amount;
		const float amount = 1.0f - std::exp(-ImGui::GetIO().DeltaTime * rate * speed);
		if (count < coefficients.size())
			coefficients[count++] = { rate, amount };
		return current + (target - current) * amount;
	}

	float Approach(ImGuiID id, float target, float rate, float initial)
	{
		if (ReducedMotion())
			return target;
		ImGuiStorage* storage = ImGui::GetStateStorage();
		const bool fresh = FirstFrameOfVisit(storage, id ^ 0xC2B2AE35u);
		const float start = std::isnan(initial) ? target : initial;
		const float value = Smooth(fresh ? start : storage->GetFloat(id, start), target, rate);
		storage->SetFloat(id, value);
		return value;
	}

	float Toggle(ImGuiID id, bool on, float rate)
	{
		return Approach(id, on ? 1.0f : 0.0f, rate > 0.0f ? rate : Constants::ANIM_HOVER_RATE);
	}

	Blend ItemBlend(ImGuiID id, bool hovered, bool held, bool selected)
	{
		if (ReducedMotion())
			return { hovered ? 1.0f : 0.0f, held ? 1.0f : 0.0f, selected ? 1.0f : 0.0f };
		Blend blend;
		blend.hover = Approach(ImGui::GetID("hv") + id, hovered ? 1.0f : 0.0f, Constants::ANIM_HOVER_RATE);
		blend.press = Approach(ImGui::GetID("pr") + id, held ? 1.0f : 0.0f, Constants::ANIM_HOVER_RATE);
		blend.selected = Approach(ImGui::GetID("sl") + id, selected ? 1.0f : 0.0f, Constants::ANIM_SELECT_RATE);
		return blend;
	}

	float EnterProgress(ImGuiID key, float delay, float duration)
	{
		if (ReducedMotion())
			return 1.0f;
		if (duration <= 0.0f)
			duration = Constants::ANIM_PAGE_ENTER_SECONDS;
		ImGuiStorage* storage = ImGui::GetStateStorage();
		const ImGuiID frameKey = key + 1;
		const ImGuiID startKey = key + 2;
		if (FirstFrameOfVisit(storage, frameKey))
			storage->SetFloat(startKey, static_cast<float>(ImGui::GetTime()));
		const float elapsed = static_cast<float>(ImGui::GetTime()) - storage->GetFloat(startKey, 0.0f) - delay;
		return EaseOutCubic(elapsed * Speed() / duration);
	}

	GlideRect SelectionGlide(ImGuiID listId, const ImVec2& targetMin, const ImVec2& targetMax, float rate)
	{
		if (ReducedMotion())
			return { targetMin, targetMax };
		if (rate <= 0.0f)
			rate = Constants::ANIM_GLIDE_RATE;
		ImGuiStorage* storage = ImGui::GetStateStorage();
		const ImVec2 origin(ImGui::GetWindowPos().x - ImGui::GetScrollX(), ImGui::GetWindowPos().y - ImGui::GetScrollY());
		const float target[4] = { targetMin.x - origin.x, targetMin.y - origin.y, targetMax.x - origin.x, targetMax.y - origin.y };
		const bool fresh = FirstFrameOfVisit(storage, listId + 5);

		float value[4];
		for (ImGuiID n = 0; n < 4; ++n) {
			value[n] = Smooth(fresh ? target[n] : storage->GetFloat(listId + 1 + n, target[n]), target[n], rate);
			storage->SetFloat(listId + 1 + n, value[n]);
		}
		return { ImVec2(value[0] + origin.x, value[1] + origin.y), ImVec2(value[2] + origin.x, value[3] + origin.y) };
	}

	EnterGroup::EnterGroup(ImGuiID groupId, float stagger) :
		groupId(groupId),
		stagger(stagger > 0.0f ? stagger : Constants::ANIM_CARD_STAGGER_SECONDS)
	{}

	float EnterGroup::Next(ImGuiID memberId)
	{
		return EnterProgress(groupId + memberId, stagger * static_cast<float>(index++));
	}

	float Pulse(float periodSeconds)
	{
		if (ReducedMotion())
			return 0.0f;
		if (periodSeconds <= 0.0f)
			periodSeconds = Constants::ANIM_PULSE_PERIOD;
		constexpr float twoPi = 6.28318530718f;
		return 0.5f + 0.5f * std::sin(static_cast<float>(ImGui::GetTime()) * twoPi / periodSeconds);
	}

	ImVec4 Lerp(const ImVec4& a, const ImVec4& b, float t)
	{
		return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
	}

	ImU32 LerpU32(ImU32 a, ImU32 b, float t)
	{
		return ImGui::ColorConvertFloat4ToU32(Lerp(ImGui::ColorConvertU32ToFloat4(a), ImGui::ColorConvertU32ToFloat4(b), t));
	}

	ImVec4 ScaleAlpha(const ImVec4& color, float alpha)
	{
		return ImVec4(color.x, color.y, color.z, color.w * alpha);
	}

	ImU32 ScaleAlphaU32(ImU32 color, float alpha)
	{
		ImVec4 c = ImGui::ColorConvertU32ToFloat4(color);
		c.w *= alpha;
		return ImGui::ColorConvertFloat4ToU32(c);
	}

	void FillLayer(ImDrawList* drawList, const ImVec2& min, const ImVec2& max, float rounding, ImGuiCol color, float strength)
	{
		if (strength > 0.0f)
			drawList->AddRectFilled(min, max, ScaleAlphaU32(ImGui::GetColorU32(color), strength), rounding);
	}

	void FillBlend(ImDrawList* drawList, const ImVec2& min, const ImVec2& max, float rounding, const Blend& blend,
		ImGuiCol hoverColor, ImGuiCol pressColor, ImGuiCol selectedColor)
	{
		FillLayer(drawList, min, max, rounding, hoverColor, blend.hover);
		FillLayer(drawList, min, max, rounding, pressColor, blend.press);
		FillLayer(drawList, min, max, rounding, selectedColor, blend.selected);
	}

	float BeginFadeIn(ImGuiID key, float duration, float fromAlpha)
	{
		const float t = EnterProgress(key, 0.0f, duration > 0.0f ? duration : Constants::ANIM_POPUP_SECONDS);
		ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * (fromAlpha + (1.0f - fromAlpha) * t));
		return t;
	}

	void EndFadeIn()
	{
		ImGui::PopStyleVar();
	}

	namespace
	{
		std::uint32_t g_pageEpoch = 0;

		/// True when a widget's eased state should start at rest: it was not drawn last frame, or the page changed.
		/// Marks it drawn this frame. `salt` separates the keys of different widget kinds that share an id.
		bool StartsAtRest(ImGuiStorage* storage, ImGuiID id, ImGuiID salt)
		{
			const ImGuiID frameKey = id ^ salt;
			const ImGuiID epochKey = id ^ (salt * 31u + 7u);
			const int epoch = static_cast<int>(g_pageEpoch);
			const bool newEpoch = storage->GetInt(epochKey, -1) != epoch;
			storage->SetInt(epochKey, epoch);
			return FirstFrameOfVisit(storage, frameKey) || newEpoch;
		}
	}

	bool EasedSliderScalar(SliderScalarFn real, const char* label, ImGuiDataType dataType, void* data, const void* min,
		const void* max, const char* format, ImGuiSliderFlags flags)
	{
		if (ReducedMotion() || ImGui::GetCurrentWindow()->SkipItems)
			return real(label, dataType, data, min, max, format, flags);
		const bool isFloat = dataType == ImGuiDataType_Float;
		const bool isInt = dataType == ImGuiDataType_S32;
		ImGuiContext& context = *ImGui::GetCurrentContext();
		const ImGuiID id = ImGui::GetID(label);
		// Logarithmic sliders map value to position differently, and the text-entry mode has no grab: leave both to ImGui
		if (ImGui::GetStyleColorVec4(ImGuiCol_SliderGrab).w == 0 || (!isFloat && !isInt) || (flags & ImGuiSliderFlags_Logarithmic) || context.TempInputId == id)
			return real(label, dataType, data, min, max, format, flags);

		const auto read = [&](const void* value) {
			return isFloat ? *static_cast<const float*>(value) : static_cast<float>(*static_cast<const int*>(value));
		};
		// ImGui's slider frame: the item width from the cursor, as tall as the label's line plus padding
		const ImGuiStyle& style = ImGui::GetStyle();
		const float frameWidth = ImGui::CalcItemWidth();
		const float frameHeight = ImGui::CalcTextSize(label, nullptr, true).y + style.FramePadding.y * 2.0f;
		const ImU32 grabColor = ImGui::GetColorU32(ImGuiCol_SliderGrab);
		const ImU32 grabActiveColor = ImGui::GetColorU32(ImGuiCol_SliderGrabActive);
		const ImU32 frameColor = ImGui::GetColorU32(ImGuiCol_FrameBg);
		const ImU32 frameHoveredColor = ImGui::GetColorU32(ImGuiCol_FrameBgHovered);
		const ImU32 frameActiveColor = ImGui::GetColorU32(ImGuiCol_FrameBgActive);

		// The value changes the instant the user acts, so nothing downstream is delayed; only ImGui's own grab is hidden
		// and drawn again below, gliding to where the value now is. That covers a click that jumps a long way, a drag,
		// and a value changed from outside, whichever way it moved. ImGui draws on the upper channel with its fill hidden;
		// the fill and the grab go on the lower one, so the value text stays on top of the grab.
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		ImDrawListSplitter splitter;
		splitter.Split(drawList, 2);
		splitter.SetCurrentChannel(drawList, 1);
		ImGui::PushStyleColor(ImGuiCol_SliderGrab, IM_COL32_BLACK_TRANS);
		ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, IM_COL32_BLACK_TRANS);
		ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32_BLACK_TRANS);
		ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, IM_COL32_BLACK_TRANS);
		ImGui::PushStyleColor(ImGuiCol_FrameBgActive, IM_COL32_BLACK_TRANS);
		const bool changed = real(label, dataType, data, min, max, format, flags);
		ImGui::PopStyleColor(5);
		splitter.SetCurrentChannel(drawList, 0);
		struct MergeOnExit
		{
			ImDrawListSplitter& splitter;
			ImDrawList* drawList;
			~MergeOnExit() { splitter.Merge(drawList); }
		} mergeOnExit{ splitter, drawList };
		if (!ImGui::IsItemVisible())
			return changed;

		// ImGui's frame fill, as RenderFrame draws it
		const bool active = context.ActiveId == id;
		const ImVec2 frameMin = ImGui::GetItemRectMin();
		const ImVec2 frameMax(frameMin.x + frameWidth, frameMin.y + frameHeight);
		drawList->AddRectFilled(frameMin, frameMax, active ? frameActiveColor : (context.HoveredId == id ? frameHoveredColor : frameColor), style.FrameRounding);

		const float vMin = read(min);
		const float vMax = read(max);
		const float range = vMax - vMin;
		const float grabPadding = 2.0f;  // ImGui's own (hard-coded there)
		const float sliderSize = frameWidth - grabPadding * 2.0f;
		float grabSize = style.GrabMinSize;
		if (isInt && range != 0.0f)
			grabSize = std::max(sliderSize / (std::abs(range) + 1.0f), style.GrabMinSize);
		grabSize = std::min(grabSize, sliderSize);
		const float usableSize = sliderSize - grabSize;
		if (usableSize <= 0.0f || range == 0.0f || !std::isfinite(range))
			return changed;

		ImGuiStorage* storage = ImGui::GetStateStorage();
		const ImGuiID ratioKey = id ^ 0xA5A5A5A5u;
		const float target = std::clamp((read(data) - vMin) / range, 0.0f, 1.0f);

		// A slider that was not drawn last frame, or that belongs to a page that was just opened, starts at rest
		const bool fresh = StartsAtRest(storage, id, 0x3C3C3C3Cu);

		// Held and dragged it follows closely; on its own it glides
		float ratio = target;
		if (!fresh) {
			ratio = Smooth(storage->GetFloat(ratioKey, target), target, active ? Constants::ANIM_SLIDER_DRAG_RATE : Constants::ANIM_SLIDER_RATE);
			if (std::abs(ratio - target) <= Constants::ANIM_SLIDER_SNAP_FRACTION)
				ratio = target;
		}
		storage->SetFloat(ratioKey, ratio);

		const float usableMin = frameMin.x + grabPadding + grabSize * 0.5f;
		const float grabCenter = usableMin + ratio * usableSize;
		drawList->AddRectFilled(ImVec2(grabCenter - grabSize * 0.5f, frameMin.y + grabPadding),
			ImVec2(grabCenter + grabSize * 0.5f, frameMin.y + frameHeight - grabPadding), active ? grabActiveColor : grabColor, style.GrabRounding);
		return changed;
	}

	bool EasedCheckbox(CheckboxFn real, const char* label, bool* value)
	{
		if (ReducedMotion())
			return real(label, value);
		ImGuiWindow* window = ImGui::GetCurrentWindow();
		const ImGuiContext& context = *ImGui::GetCurrentContext();
		if (window->SkipItems || (context.CurrentItemFlags & ImGuiItemFlags_MixedValue))
			return real(label, value);

		const ImGuiID id = window->GetID(label);
		const ImU32 checkColor = ImGui::GetColorU32(ImGuiCol_CheckMark);

		// ImGui draws the frame and handles the click; only its instant check mark is hidden and redrawn below
		ImGui::PushStyleColor(ImGuiCol_CheckMark, IM_COL32_BLACK_TRANS);
		const bool pressed = real(label, value);
		ImGui::PopStyleColor();
		if (!ImGui::IsItemVisible())
			return pressed;

		ImGuiStorage* storage = ImGui::GetStateStorage();
		const ImGuiID markKey = id ^ 0xB7E15163u;
		const float target = *value ? 1.0f : 0.0f;
		const bool fresh = StartsAtRest(storage, id, 0x9E3779B9u);
		const float mark = fresh ? target : Smooth(storage->GetFloat(markKey, target), target, Constants::ANIM_CHECK_RATE);
		storage->SetFloat(markKey, mark);
		if (mark <= Constants::ANIM_EPSILON)
			return pressed;

		// The mark fades with its alpha and grows slightly from the centre as it appears (the box is the item's first square)
		const float square = ImGui::GetFrameHeight();
		const float pad = std::max(1.0f, std::floor(square / 6.0f));
		const float size = square - pad * 2.0f;
		const float scaled = size * (Constants::ANIM_CHECK_POP_FROM + (1.0f - Constants::ANIM_CHECK_POP_FROM) * mark);
		const ImVec2 itemMin = ImGui::GetItemRectMin();
		const float inset = pad + (size - scaled) * 0.5f;
		ImGui::RenderCheckMark(window->DrawList, ImVec2(itemMin.x + inset, itemMin.y + inset), ScaleAlphaU32(checkColor, mark), scaled);
		return pressed;
	}

	PageFade::PageFade(ImGuiID pageId)
	{
		active = !ReducedMotion();
		if (!active)
			return;
		auto* storage = ImGui::GetStateStorage();
		const auto key = ImGui::GetID("##PageFadeSlot");
		if (pageId != static_cast<ImGuiID>(storage->GetInt(key))) {
			storage->SetInt(key, static_cast<int>(pageId));
			++g_pageEpoch;
		}
		BeginFadeIn(pageId, Constants::ANIM_PAGE_ENTER_SECONDS, Constants::ANIM_PAGE_FADE_FROM);
	}

	PageFade::~PageFade()
	{
		if (active)
			EndFadeIn();
	}

	namespace
	{
		int g_noListHighlight = 0;

		// Salts that separate one list's state keys; the list key is its window's id
		constexpr ImGuiID kHoverIdSalt = 0x1B873593u;
		constexpr ImGuiID kHoverFrameSalt = 0x2C4F8E15u;
		constexpr ImGuiID kDrawnFrameSalt = 0x4E27B5D9u;
		constexpr ImGuiID kLastDrawSalt = 0x5F6A93E1u;
		constexpr ImGuiID kVisSalt = 0x6A09E667u;
		constexpr ImGuiID kSelSalt = 0x7B3C1D8Fu;
		constexpr ImGuiID kPressSalt = 0x8C5E2A47u;
		constexpr ImGuiID kRectSalt = 0x9D7F4B63u;     // + 0..3
		constexpr ImGuiID kSelRectSalt = 0xAE1C5F27u;  // + 0..3: the selected row's fill, relative to the list origin
		constexpr ImGuiID kSelRectFrameSalt = 0xBF4D2A91u;

		/// The highlight's look: the accent at the NavSelected surface's strength, fainter on hover, darker once selected
		/// or pressed, with the accent bar fading in on a selected row.
		void DrawListHighlight(ImDrawList* drawList, const ImVec2& min, const ImVec2& max, float visibility, float selectedness, float press)
		{
			const auto& surface = Surface::Get(Surface::Role::NavSelected);
			if (!surface.enabled || visibility <= 0.0f)
				return;
			const ImVec4 accent = ImGui::GetStyleColorVec4(ImGuiCol_CheckMark);
			const float darken = (1.0f - (1.0f - Constants::LIST_HIGHLIGHT_SELECTED_DARKEN) * selectedness) *
			                     (1.0f - (1.0f - Constants::LIST_HIGHLIGHT_PRESS_DARKEN) * press);
			const float strength = (Constants::LIST_HIGHLIGHT_HOVER_RATIO + (1.0f - Constants::LIST_HIGHLIGHT_HOVER_RATIO) * selectedness) *
			                       (1.0f + (Constants::LIST_HIGHLIGHT_PRESS_BOOST - 1.0f) * press);
			const float rounding = ImGui::GetStyle().FrameRounding;
			drawList->AddRectFilled(min, max,
				ImGui::GetColorU32(ImVec4(accent.x * darken, accent.y * darken, accent.z * darken, std::min(1.0f, surface.fillAlpha * strength * visibility))),
				rounding);
			const float barWidth = surface.accentBarWidth * GetUIScale();
			if (surface.accentBar && barWidth > 0.0f && selectedness > 0.0f) {
				const float inset = (max.y - min.y) * Constants::NAV_SELECTED_BAR_INSET;
				drawList->AddRectFilled(ImVec2(min.x, min.y + inset), ImVec2(min.x + barWidth, max.y - inset),
					ImGui::GetColorU32(ScaleAlpha(accent, selectedness * visibility)), barWidth * 0.5f);
			}
		}
	}

	NoListHighlight::NoListHighlight()
	{
		++g_noListHighlight;
	}

	NoListHighlight::~NoListHighlight()
	{
		--g_noListHighlight;
	}

	bool GlideSelectable(SelectableFn real, const char* label, bool selected, ImGuiSelectableFlags flags, const ImVec2& size)
	{
		ImGuiWindow* window = ImGui::GetCurrentWindow();
		if (g_noListHighlight > 0 || ReducedMotion() || window->SkipItems || ImGui::GetCurrentTable() ||
			window->DrawList->_Splitter._Count > 1 || window->DC.LayoutType == ImGuiLayoutType_Horizontal)
			return real(label, selected, flags, size);

		const ImGuiID id = window->GetID(label);
		const ImGuiID list = window->ID;
		ImGuiStorage* storage = ImGui::GetStateStorage();

		// ImGui's own fills are hidden; the list highlight below replaces them
		struct Underlay
		{
			ImDrawList* list = ImGui::GetWindowDrawList();
			Underlay()
			{
				list->ChannelsSplit(2);
				list->ChannelsSetCurrent(1);
			}
			~Underlay() { list->ChannelsMerge(); }
			ImDrawList* Background()
			{
				list->ChannelsSetCurrent(0);
				return list;
			}
		} underlay;
		ImGui::PushStyleColor(ImGuiCol_Header, IM_COL32_BLACK_TRANS);
		ImGui::PushStyleColor(ImGuiCol_HeaderHovered, IM_COL32_BLACK_TRANS);
		ImGui::PushStyleColor(ImGuiCol_HeaderActive, IM_COL32_BLACK_TRANS);
		const bool clicked = real(label, selected, flags, size);
		ImGui::PopStyleColor(3);
		if (!ImGui::IsItemVisible())
			return clicked;

		const int frame = ImGui::GetFrameCount();
		const bool disabled = (flags & ImGuiSelectableFlags_Disabled) != 0;
		const bool hovered = !disabled && ImGui::IsItemHovered();
		const bool held = hovered && ImGui::IsItemActive();
		const auto key = [list](ImGuiID salt) { return list ^ salt; };

		if (hovered) {
			storage->SetInt(key(kHoverIdSalt), static_cast<int>(id));
			storage->SetInt(key(kHoverFrameSalt), frame);
		}

		// The rect is kept relative to the window's scrolled origin, so it stays put while the list scrolls
		const ImVec2 origin(window->Pos.x - window->Scroll.x, window->Pos.y - window->Scroll.y);
		ImRect rect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
		// The fill reaches half an item spacing past the row; keep it inside the window so a pane's edge never cuts the bar
		rect.Min.x = std::max(rect.Min.x, window->InnerClipRect.Min.x);
		rect.Max.x = std::min(rect.Max.x, window->InnerClipRect.Max.x);

		// The selected row keeps its own fill and accent bar in place, fading in and out as the selection changes
		const float selectedTarget = selected && !disabled ? 1.0f : 0.0f;
		const bool selectionFresh = StartsAtRest(storage, id, kVisSalt);
		const float selectedness = selectionFresh ? selectedTarget : Smooth(storage->GetFloat(id ^ kSelSalt, selectedTarget), selectedTarget, Constants::ANIM_SELECT_RATE);
		storage->SetFloat(id ^ kSelSalt, selectedness);
		if (selectedness > Constants::ANIM_EPSILON)
			DrawListHighlight(underlay.Background(), rect.Min, rect.Max, selectedness, 1.0f, 0.0f);
		if (selected && !disabled) {
			const float selRel[4] = { rect.Min.x - origin.x, rect.Min.y - origin.y, rect.Max.x - origin.x, rect.Max.y - origin.y };
			for (ImGuiID n = 0; n < 4; ++n)
				storage->SetFloat(key(kSelRectSalt + n), selRel[n]);
			storage->SetInt(key(kSelRectFrameSalt), frame);
		}

		// The hover highlight is one shape per list that glides after the mouse, and fades out where it is once the mouse
		// is over nothing clickable (a divider, a gap), rather than going back to the selected row
		const bool hoverRecent = storage->GetInt(key(kHoverFrameSalt), -10) >= frame - 1;
		const ImGuiID hoverId = hoverRecent ? static_cast<ImGuiID>(storage->GetInt(key(kHoverIdSalt), 0)) : 0;
		const bool drawnThisFrame = storage->GetInt(key(kDrawnFrameSalt), -1) == frame;
		const int lastDraw = storage->GetInt(key(kLastDrawSalt), -10);

		if (!disabled && hoverId == id && !drawnThisFrame) {
			storage->SetInt(key(kDrawnFrameSalt), frame);
			float targetRel[4] = { rect.Min.x - origin.x, rect.Min.y - origin.y, rect.Max.x - origin.x, rect.Max.y - origin.y };
			// Beside the selected row the hover gives way to its fill, shrinking to just touch it rather than overlap
			if (!selected && storage->GetInt(key(kSelRectFrameSalt), -10) >= frame - 1) {
				const float selTop = storage->GetFloat(key(kSelRectSalt + 1), 0.0f);
				const float selBottom = storage->GetFloat(key(kSelRectSalt + 3), 0.0f);
				const bool sameColumn = storage->GetFloat(key(kSelRectSalt), 0.0f) < targetRel[2] && storage->GetFloat(key(kSelRectSalt + 2), 0.0f) > targetRel[0];
				if (sameColumn && targetRel[1] < selTop && targetRel[3] > selTop)
					targetRel[3] = selTop;
				else if (sameColumn && targetRel[1] < selBottom && targetRel[3] > selBottom)
					targetRel[1] = selBottom;
			}
			const bool fresh = lastDraw < frame - 1;
			float rel[4];
			float stored[4];
			for (ImGuiID n = 0; n < 4; ++n)
				stored[n] = storage->GetFloat(key(kRectSalt + n), targetRel[n]);
			// A jump of many rows is another list in the same window, so it appears there instead of sweeping across
			const bool snap = fresh || std::abs(targetRel[1] - stored[1]) > rect.GetHeight() * Constants::LIST_HIGHLIGHT_SNAP_ROWS;
			for (ImGuiID n = 0; n < 4; ++n) {
				rel[n] = snap ? targetRel[n] : Smooth(stored[n], targetRel[n], Constants::ANIM_GLIDE_RATE);
				storage->SetFloat(key(kRectSalt + n), rel[n]);
			}
			const float visibility = Smooth(fresh ? 0.0f : storage->GetFloat(key(kVisSalt), 0.0f), 1.0f, Constants::ANIM_HOVER_RATE);
			const float press = Smooth(fresh ? 0.0f : storage->GetFloat(key(kPressSalt), 0.0f), held ? 1.0f : 0.0f, Constants::ANIM_HOVER_RATE);
			storage->SetFloat(key(kVisSalt), visibility);
			storage->SetFloat(key(kPressSalt), press);
			storage->SetInt(key(kLastDrawSalt), frame);
			DrawListHighlight(underlay.Background(), ImVec2(rel[0] + origin.x, rel[1] + origin.y), ImVec2(rel[2] + origin.x, rel[3] + origin.y),
				visibility, 0.0f, press);
		} else if (hoverId == 0 && !drawnThisFrame && lastDraw >= frame - 1) {
			const float visibility = Smooth(storage->GetFloat(key(kVisSalt), 0.0f), 0.0f, Constants::ANIM_HOVER_RATE);
			storage->SetFloat(key(kVisSalt), visibility);
			if (visibility > Constants::ANIM_EPSILON) {
				storage->SetInt(key(kDrawnFrameSalt), frame);
				storage->SetInt(key(kLastDrawSalt), frame);
				const ImVec2 min(storage->GetFloat(key(kRectSalt), 0.0f) + origin.x, storage->GetFloat(key(kRectSalt + 1), 0.0f) + origin.y);
				const ImVec2 max(storage->GetFloat(key(kRectSalt + 2), 0.0f) + origin.x, storage->GetFloat(key(kRectSalt + 3), 0.0f) + origin.y);
				DrawListHighlight(underlay.Background(), min, max, visibility, 0.0f, storage->GetFloat(key(kPressSalt), 0.0f));
			}
		}
		return clicked;
	}

	namespace
	{
		/// What a popup drew while it was open, and when it closed, so it can fade out over the screen.
		struct DrawListDeleter
		{
			void operator()(ImDrawList* list) const { IM_DELETE(list); }
		};

		struct PopupSnapshot
		{
			std::unique_ptr<ImDrawList, DrawListDeleter> list;
			std::vector<winrt::com_ptr<ID3D11ShaderResourceView>> textures;
			bool wasOpen = false;
			double lastOpenTime = 0.0;
			double closedAt = -1.0;
		};

		std::unordered_map<ImGuiID, PopupSnapshot> g_popupSnapshots;

		constexpr size_t MaxPopupSnapshots = 16;
		constexpr size_t MaxPopupBytes = 2 * 1024 * 1024;

		// Preserve indexed geometry; callbacks and invalid offsets are never replayed.
		void DrawSnapshot(const ImDrawList& src, float alpha)
		{
			auto* dst = ImGui::GetForegroundDrawList();
			for (const auto& cmd : src.CmdBuffer) {
				if (cmd.UserCallback || !cmd.ElemCount || cmd.IdxOffset > static_cast<unsigned>(src.IdxBuffer.Size) ||
					cmd.ElemCount > static_cast<unsigned>(src.IdxBuffer.Size) - cmd.IdxOffset)
					continue;
				unsigned first = std::numeric_limits<unsigned>::max(), last = 0;
				for (unsigned i = 0; i < cmd.ElemCount; ++i) {
					const unsigned vertex = src.IdxBuffer[cmd.IdxOffset + i];
					first = std::min(first, vertex);
					last = std::max(last, vertex);
				}
				const unsigned span = last - first + 1;
				const bool indexed = span <= cmd.ElemCount;
				const unsigned count = std::min(span, cmd.ElemCount);
				if (count > 60000 || cmd.VtxOffset > static_cast<unsigned>(src.VtxBuffer.Size) ||
					last >= static_cast<unsigned>(src.VtxBuffer.Size) - cmd.VtxOffset)
					continue;
				dst->PushClipRect({ cmd.ClipRect.x, cmd.ClipRect.y }, { cmd.ClipRect.z, cmd.ClipRect.w }, false);
				dst->PushTexture(cmd.TexRef);
				dst->PrimReserve(static_cast<int>(cmd.ElemCount), static_cast<int>(count));
				const auto base = dst->_VtxCurrentIdx;
				for (unsigned i = 0; i < count; ++i) {
					const unsigned vertexIndex = indexed ? first + i : src.IdxBuffer[cmd.IdxOffset + i];
					const auto& vertex = src.VtxBuffer[cmd.VtxOffset + vertexIndex];
					const ImU32 faded = (vertex.col & ~IM_COL32_A_MASK) |
					                    (static_cast<ImU32>(static_cast<float>(vertex.col >> IM_COL32_A_SHIFT) * alpha) << IM_COL32_A_SHIFT);
					dst->PrimWriteVtx(vertex.pos, vertex.uv, faded);
				}
				for (unsigned i = 0; i < cmd.ElemCount; ++i)
					dst->PrimWriteIdx(static_cast<ImDrawIdx>(base + (indexed ? src.IdxBuffer[cmd.IdxOffset + i] - first : i)));
				dst->PopTexture();
				dst->PopClipRect();
			}
		}
	}

	namespace
	{
		/// Draws the fade-out of a popup that closed, and notes whether it is open now.
		void GhostUpdate(ImGuiID id, bool open)
		{
			if (ReducedMotion())
				return;
			auto found = g_popupSnapshots.find(id);
			if (found == g_popupSnapshots.end()) {
				if (!open || g_popupSnapshots.size() >= MaxPopupSnapshots)
					return;
				found = g_popupSnapshots.try_emplace(id).first;
			}
			auto& snapshot = found->second;
			const double now = ImGui::GetTime();
			if (open) {
				snapshot.wasOpen = true;
				snapshot.lastOpenTime = now;
				snapshot.closedAt = -1.0;
				return;
			}
			// Closed since last frame: start the fade, unless the menu itself was hidden in between
			if (snapshot.wasOpen) {
				snapshot.wasOpen = false;
				if (now - snapshot.lastOpenTime < Constants::ANIM_POPUP_GHOST_MAX_GAP_SECONDS)
					snapshot.closedAt = now;
			}
			if (snapshot.closedAt >= 0.0 && snapshot.list) {
				const float t = static_cast<float>(now - snapshot.closedAt) * Speed() / Constants::ANIM_POPUP_SECONDS;
				if (t >= 1.0f)
					snapshot.closedAt = -1.0;
				else
					DrawSnapshot(*snapshot.list, 1.0f - EaseOutCubic(t));
			}
		}

		/// Remembers what an open popup drew, for GhostUpdate to replay once it closes.
		void GhostCapture(ImGuiID id, const ImGuiWindow* window)
		{
			if (ReducedMotion() || !window || !window->WasActive)
				return;
			auto found = g_popupSnapshots.find(id);
			if (found == g_popupSnapshots.end())
				return;
			const auto* draw = window->DrawList;
			const size_t bytes = draw->CmdBuffer.Size * sizeof(ImDrawCmd) + draw->IdxBuffer.Size * sizeof(ImDrawIdx) + draw->VtxBuffer.Size * sizeof(ImDrawVert);
			auto& snapshot = found->second;
			if (bytes > MaxPopupBytes / MaxPopupSnapshots) {
				snapshot.list.reset();
				snapshot.textures.clear();
				return;
			}
			if (!snapshot.list)
				snapshot.list.reset(IM_NEW(ImDrawList)(ImGui::GetDrawListSharedData()));
			snapshot.list->CmdBuffer = window->DrawList->CmdBuffer;
			snapshot.list->IdxBuffer = window->DrawList->IdxBuffer;
			snapshot.list->VtxBuffer = window->DrawList->VtxBuffer;
			snapshot.textures.clear();
			for (auto& command : snapshot.list->CmdBuffer) {
				if (command.UserCallback || command.ElemCount == 0)
					continue;
				const auto textureId = command.TexRef.GetTexID();
				if (textureId == ImTextureID_Invalid) {
					snapshot.list.reset();
					snapshot.textures.clear();
					return;
				}
				// A font atlas rebuild or preset switch can release textures before the closing animation finishes.
				command.TexRef = ImTextureRef(textureId);
				auto* texture = reinterpret_cast<ID3D11ShaderResourceView*>(textureId);
				if (std::ranges::none_of(snapshot.textures, [texture](const auto& owned) { return owned.get() == texture; })) {
					winrt::com_ptr<ID3D11ShaderResourceView> owned;
					owned.copy_from(texture);
					snapshot.textures.push_back(std::move(owned));
				}
			}
		}

		/// A popup the universal hooks faded in, so EndPopup knows to unwind it.
		struct FadedPopup
		{
			const ImGuiWindow* window;
			ImGuiID id;
			bool ghost;
		};
		std::vector<FadedPopup> g_fadedPopups;

		/// Fades a popup in around `begin`, which opens its window; true when the window is open.
		template <class BeginFn>
		bool FadeInPopup(ImGuiID id, bool ghost, BeginFn begin)
		{
			if (ReducedMotion())
				return begin();
			const bool open = ImGui::IsPopupOpen(id, ImGuiPopupFlags_None);
			if (ghost)
				GhostUpdate(id, open);
			if (!open)
				return begin();
			BeginFadeIn(id, Constants::ANIM_POPUP_SECONDS, Constants::ANIM_PAGE_FADE_FROM);
			if (!begin()) {
				EndFadeIn();
				return false;
			}
			g_fadedPopups.push_back({ ImGui::GetCurrentWindow(), id, ghost });
			return true;
		}
	}

	void Reset()
	{
		animationVisible = false;
		g_popupSnapshots.clear();
		g_fadedPopups.clear();
		g_pageEpoch = 0;
	}

	void BeginFrame(bool visible)
	{
		animationVisible = visible;
		if (!visible || ReducedMotion()) {
			Reset();
			return;
		}
		const double now = ImGui::GetTime();
		const double lifetime = Constants::ANIM_POPUP_GHOST_MAX_GAP_SECONDS + Constants::ANIM_POPUP_SECONDS / Speed();
		std::erase_if(g_popupSnapshots, [now, lifetime](const auto& entry) {
			return now - entry.second.lastOpenTime > lifetime;
		});
	}

	bool FadedBeginPopup(BeginPopupExFn real, ImGuiID id, ImGuiWindowFlags flags)
	{
		return FadeInPopup(id, true, [&] { return real(id, flags); });
	}

	bool FadedBeginComboPopup(BeginComboPopupFn real, ImGuiID id, const ImRect& bb, ImGuiComboFlags flags)
	{
		return FadeInPopup(id, false, [&] { return real(id, bb, flags); });
	}

	void FadedEndPopup(EndPopupFn real)
	{
		const ImGuiWindow* window = ImGui::GetCurrentWindow();
		if (g_fadedPopups.empty() || g_fadedPopups.back().window != window) {
			real();
			return;
		}
		const FadedPopup popup = g_fadedPopups.back();
		g_fadedPopups.pop_back();
		real();
		if (popup.ghost && ImGui::IsPopupOpen(popup.id, ImGuiPopupFlags_None))
			GhostCapture(popup.id, window);
		EndFadeIn();
	}
}
