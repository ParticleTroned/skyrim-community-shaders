#include "Menu/StartupMemoryWarning.h"

#define NOMINMAX
#include <Windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <imgui_internal.h>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace
{
	StartupMemoryPolicy::Session g_session;
	std::atomic_bool g_popupVisible{ false };
	std::mutex g_mutex;
	bool g_exitFailed = false;
	ImRect g_continueBounds, g_exitBounds;
	bool g_continueDisabled = false;
	float g_statusBottom = 0.0f;
	std::string g_capacityText;
	void Require(bool a_condition, const char* a_message)
	{
		if (!a_condition)
			throw std::runtime_error(a_message);
	}
}
namespace SKSE::stl
{
	template <class F>
	struct scope_exit
	{
		F function;
		explicit scope_exit(F f) : function(std::move(f)) {}
		~scope_exit() { function(); }
	};
}
namespace Util
{
	float GetUIScale() { return ImGui::GetFontSize() / 21.0f; }
	struct DisableGuard
	{
		explicit DisableGuard(bool disabled) { ImGui::BeginDisabled(disabled); }
		~DisableGuard() { ImGui::EndDisabled(); }
	};
	bool WarningButton(const char* label)
	{
		g_exitBounds = ImGui::GetCurrentContext()->LastItemData.Rect;
		const bool clicked = ImGui::Button(label);
		g_continueBounds = ImGui::GetCurrentContext()->LastItemData.Rect;
		g_continueDisabled = (ImGui::GetCurrentContext()->LastItemData.ItemFlags & ImGuiItemFlags_Disabled) != 0;
		return clicked;
	}
	namespace Text
	{
		void WrappedWarning(const char* format, ...)
		{
			va_list args;
			va_start(args, format);
			va_list copy;
			va_copy(copy, args);
			char message[512];
			std::vsnprintf(message, sizeof(message), format, copy);
			va_end(copy);
			if (std::string_view(message).starts_with("Your total Windows commit capacity:"))
				g_capacityText = message;
			ImGui::PushTextWrapPos(0.0f);
			ImGui::TextV(format, args);
			ImGui::PopTextWrapPos();
			va_end(args);
		}
	}
}
namespace
{
#include "startup_memory_helpers.h"
}
namespace StartupMemoryWarning
{
	bool IsBlocking() noexcept { return g_session.IsBlocking(); }
	bool NeedsDraw() noexcept { return IsBlocking() || g_popupVisible.load(); }
	StartupMemoryPolicy::Session GetSnapshot() { return g_session; }
	bool SetAcknowledged(bool value) { return g_session.SetAcknowledged(value); }
	bool Continue() { return g_session.Continue(); }
	bool RequestExit() { return g_session.Exit(); }
#include "startup_memory_draw.h"
}
namespace KeyboardFixture
{
	std::array<SHORT, 256> keyStates{};
	SHORT GetAsyncKeyState(int key) { return keyStates.at(key); }
	struct Menu
	{
		struct Constants
		{
			static constexpr unsigned KEY_PRESSED_MASK = 0x8000;
		};
	};
	namespace Util::Input
	{
		ImGuiKey VirtualKeyToImGuiKey(uint32_t key)
		{
			switch (key) {
			case VK_LSHIFT:
				return ImGuiKey_LeftShift;
			case VK_RSHIFT:
				return ImGuiKey_RightShift;
			case VK_LCONTROL:
				return ImGuiKey_LeftCtrl;
			case VK_RCONTROL:
				return ImGuiKey_RightCtrl;
			case VK_LMENU:
				return ImGuiKey_LeftAlt;
			case VK_RMENU:
				return ImGuiKey_RightAlt;
			default:
				return ImGuiKey_Tab;
			}
		}
	}
#include "startup_memory_keyboard.h"
}
namespace
{
	void Frame()
	{
		ImGui::NewFrame();
		StartupMemoryWarning::Draw(g_statusBottom);
		Require(ImGui::GetCurrentContext()->StyleVarStack.empty() && ImGui::GetCurrentContext()->ColorStack.empty(), "Dialog must restore ImGui styles");
		ImGui::Render();
	}
	void Click(ImVec2 point)
	{
		auto& io = ImGui::GetIO();
		io.AddMousePosEvent(point.x, point.y);
		Frame();
		io.AddMouseButtonEvent(0, true);
		Frame();
		io.AddMouseButtonEvent(0, false);
		Frame();
	}
	void Key(ImGuiKey key)
	{
		auto& io = ImGui::GetIO();
		io.AddKeyEvent(key, true);
		Frame();
		io.AddKeyEvent(key, false);
		Frame();
	}
	void Start(ImVec2 size, float fontSize, std::uint64_t capacity = 64 * StartupMemoryPolicy::GiB)
	{
		g_session = {};
		g_session.Initialize({ .valid = true, .commitLimitBytes = capacity },
			{ .valid = true, .count = 1, .allocatedBytes = 32 * StartupMemoryPolicy::GiB });
		g_popupVisible = false;
		g_statusBottom = 0.0f;
		ImGui::CreateContext();
		auto& io = ImGui::GetIO();
		io.IniFilename = nullptr;
		io.DisplaySize = size;
		io.DeltaTime = 1.0f / 60.0f;
		io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
		ImFontConfig config;
		config.SizePixels = fontSize;
		io.Fonts->AddFontDefault(&config);
		io.Fonts->Build();
		for (int i = 0; i < 4; ++i)
			Frame();
	}
	void CheckInteraction(ImVec2 size, float fontSize, float statusBottom = 0.0f)
	{
		Start(size, fontSize);
		g_statusBottom = statusBottom;
		Frame();
		Frame();
		Require(g_continueDisabled, "Continue must initially be disabled");
		auto* popup = ImGui::FindWindowByName(kPopupName);
		if (g_continueBounds.Max.y > popup->InnerRect.Max.y) {
			ImGui::SetScrollY(popup, popup->ScrollMax.y);
			Frame();
			Frame();
		}
		Require(g_exitBounds.Min.x >= 0 && g_exitBounds.Min.y >= 0 && g_continueBounds.Max.x <= size.x && g_continueBounds.Max.y <= size.y, "Both decision buttons must be reachable inside the viewport");
		Click(g_continueBounds.GetCenter());
		Require(g_session.IsBlocking() && !g_session.acknowledged, "Clicking disabled Continue must not accept");
		Key(ImGuiKey_Enter);
		Key(ImGuiKey_Escape);
		Require(g_session.IsBlocking() && !g_session.acknowledged, "Enter and Escape must not silently accept the warning");
		const float frameHeight = ImGui::GetFrameHeight();
		Click(ImVec2(g_exitBounds.Min.x + frameHeight * 0.5f,
			g_exitBounds.Min.y - ImGui::GetFrameHeightWithSpacing() + frameHeight * 0.5f));
		Require(g_session.acknowledged && !g_continueDisabled, "Checkbox must enable Continue");
		Click(g_continueBounds.GetCenter());
		Require(g_session.phase == StartupMemoryPolicy::Phase::Accepted && !StartupMemoryWarning::NeedsDraw(), "Explicit Continue must retire the dialog");
		Frame();
		Require(ImGui::GetCurrentContext()->OpenPopupStack.empty(), "Accepted dialog must remain closed");
		ImGui::DestroyContext();
	}
	void CheckStatusReservation()
	{
		Start({ 1536, 1536 }, 30);
		auto* popup = ImGui::FindWindowByName(kPopupName);
		const float originalTop = popup->Pos.y;
		const float originalHeight = popup->Size.y;
		g_statusBottom = 120.0f;
		Frame();
		Require(popup->Pos.y >= g_statusBottom && popup->Pos.y + popup->Size.y <= 1536,
			"Visible compilation status must leave a separate, on-screen warning");
		g_statusBottom = 1530.0f;
		Frame();
		Require(popup->InnerRect.GetHeight() >= ImGui::GetFrameHeightWithSpacing() * 2.0f,
			"Oversized status must not collapse the decision into an unusable strip");
		g_statusBottom = 0.0f;
		Frame();
		Require(popup->Pos.y == originalTop && popup->Size.y == originalHeight,
			"Disappearing status must restore the normal warning layout");
		ImGui::DestroyContext();
	}
}
int main()
{
	try {
		CheckInteraction({ 640, 480 }, 21);
		CheckInteraction({ 640, 480 }, 48);
		CheckInteraction({ 480, 320 }, 27);
		CheckInteraction({ 1280, 720 }, 27);
		CheckInteraction({ 1536, 1536 }, 30);
		CheckInteraction({ 1536, 1536 }, 30, 120);
		CheckInteraction({ 480, 320 }, 27, 80);
		CheckStatusReservation();
		Start({ 1280, 720 }, 21);
		for (const auto key : { VK_LSHIFT, VK_RSHIFT, VK_LCONTROL, VK_RCONTROL, VK_LMENU, VK_RMENU }) {
			KeyboardFixture::keyStates[key] = static_cast<SHORT>(0x8000);
			KeyboardFixture::ForwardKeyboardInput(key, true);
			Frame();
			const auto& io = ImGui::GetIO();
			Require(io.KeyShift || io.KeyCtrl || io.KeyAlt, "Dialog navigation must receive modifier presses");
			KeyboardFixture::keyStates[key] = 0;
			KeyboardFixture::ForwardKeyboardInput(key, true);
			Frame();
			Require(!io.KeyShift && !io.KeyCtrl && !io.KeyAlt, "OS key release must clear stale DirectInput modifier presses");
		}
		ImGui::DestroyContext();
		Start({ 1280, 720 }, 21, Util::RecommendedSystemCommitBytes - 1);
		Require(g_capacityText.find("127.99 GB") != std::string::npos, "Below-threshold capacity must not round up to the recommendation");
		ImGui::DestroyContext();
		Start({ 1280, 720 }, 21);
		StartupMemoryWarning::SetAcknowledged(true);
		StartupMemoryWarning::Continue();
		Frame();
		Require(!StartupMemoryWarning::NeedsDraw() && ImGui::GetCurrentContext()->OpenPopupStack.empty(), "Automation acceptance must retire the rendered modal");
		ImGui::DestroyContext();
		Start({ 1280, 720 }, 21);
		Click(g_exitBounds.GetCenter());
		Require(g_session.phase == StartupMemoryPolicy::Phase::Exiting && g_session.IsBlocking(), "Exit must work unchecked and retain the startup gate");
		ImGui::DestroyContext();
		std::cout << "Startup memory UI layout and interaction passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		if (ImGui::GetCurrentContext())
			ImGui::DestroyContext();
		return 1;
	}
}
