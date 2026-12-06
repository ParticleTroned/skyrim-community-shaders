#include "Notifications.h"
#include "UI.h"
#include <algorithm>
#include <cmath>
#include <format>
#include <imgui_internal.h>
#include <string>
#include <vector>
namespace Util::Notifications
{
	namespace
	{
		struct Toast
		{
			std::string message;
			ImVec4 color;
			double start;
			float duration;
		};
		std::vector<Toast> messages;
		int drawnFrame = -1;
		constexpr size_t MaxToasts = 6, MaxMessageBytes = 2048;
		constexpr float ToastFillLift = .04f, ToastBorderAlpha = .08f;
		constexpr float ToastShadowSpread = 2.0f, ToastShadowAlpha = .30f;
		constexpr ImVec2 ToastShadowOffset{ 3.0f, 4.0f };

		// Editor toasts own their decoration without replacing shared menu surfaces.
		void DrawToastSurface(ImDrawList* draw, ImVec2 minimum, ImVec2 maximum)
		{
			const float scale = GetUIScale();
			const float rounding = ImGui::GetStyle().ChildRounding;
			const float spread = ToastShadowSpread * scale;
			const ImVec2 offset{ ToastShadowOffset.x * scale, ToastShadowOffset.y * scale };
			{
				draw->PushClipRectFullScreen();
				const SKSE::stl::scope_exit restoreClip([draw] { draw->PopClipRect(); });
				draw->AddRectFilled({ minimum.x - spread + offset.x, minimum.y - spread + offset.y },
					{ maximum.x + spread + offset.x, maximum.y + spread + offset.y },
					ImGui::GetColorU32(ImVec4(0, 0, 0, ToastShadowAlpha)), rounding + spread);
			}
			draw->PushClipRect(minimum, maximum, false);
			const SKSE::stl::scope_exit restoreClip([draw] { draw->PopClipRect(); });
			const ImVec4 background = ImGui::GetStyleColorVec4(ImGuiCol_WindowBg);
			draw->AddRectFilled(minimum, maximum,
				ImGui::GetColorU32(ImLerp(background, ImVec4(1, 1, 1, background.w), ToastFillLift)), rounding);
			draw->AddRect(minimum, maximum, ImGui::GetColorU32(ImVec4(1, 1, 1, ToastBorderAlpha)), rounding);
		}
	}
	void Show(std::string_view message, const ImVec4& color, float duration)
	{
		if (!ImGui::GetCurrentContext() || message.empty())
			return;
		if (message.size() > MaxMessageBytes) {
			size_t end = MaxMessageBytes;
			while (end && (static_cast<unsigned char>(message[end]) & 0xC0) == 0x80)
				--end;
			message = message.substr(0, end);
		}
		const float lifetime = std::isfinite(duration) ? std::clamp(duration, 1.0f, 10.0f) : 3.0f;
		const auto found = std::ranges::find(messages, message, &Toast::message);
		if (found != messages.end()) {
			*found = { std::string(message), color, ImGui::GetTime(), lifetime };
			return;
		}
		if (messages.size() == MaxToasts)
			messages.erase(messages.begin());
		messages.push_back({ std::string(message), color, ImGui::GetTime(), lifetime });
	}
	void Reset()
	{
		messages.clear();
		drawnFrame = -1;
	}
	void Draw()
	{
		if (!ImGui::GetCurrentContext() || drawnFrame == ImGui::GetFrameCount())
			return;
		drawnFrame = ImGui::GetFrameCount();
		const double now = ImGui::GetTime();
		std::erase_if(messages, [now](const Toast& toast) { return now - toast.start >= toast.duration; });
		if (messages.empty())
			return;
		const auto* viewport = ImGui::GetMainViewport();
		const float margin = ImGui::GetFontSize() * .5f;
		float bottom = viewport->WorkPos.y + viewport->WorkSize.y - margin;
		const float width = std::max(1.0f, std::min(ImGui::GetFontSize() * 24, viewport->WorkSize.x - margin * 2));
		for (size_t i = 0; i < messages.size(); ++i) {
			const auto& toast = messages[i];
			ImGui::SetNextWindowPos({ viewport->WorkPos.x + viewport->WorkSize.x - margin, bottom }, ImGuiCond_Always, { 1, 1 });
			ImGui::SetNextWindowSize({ width, 0 });
			const auto name = std::format("##CSXToast{}", i);
			if (ImGui::Begin(name.c_str(), nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoBackground)) {
				const auto pos = ImGui::GetWindowPos(), size = ImGui::GetWindowSize();
				DrawToastSurface(ImGui::GetWindowDrawList(), pos, { pos.x + size.x, pos.y + size.y });
				ImGui::PushStyleColor(ImGuiCol_Text, toast.color);
				ImGui::PushTextWrapPos(0);
				ImGui::TextUnformatted(toast.message.c_str());
				ImGui::PopTextWrapPos();
				ImGui::PopStyleColor();
				bottom -= size.y + margin;
			}
			ImGui::End();
		}
	}
}
