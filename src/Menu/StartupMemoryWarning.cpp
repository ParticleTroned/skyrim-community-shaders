#include "StartupMemoryWarning.h"

#include "Globals.h"
#include "Utils/UI.h"

#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <dxgi.h>
#include <imgui.h>
#include <mutex>

namespace
{
	std::once_flag g_initialized;
	std::mutex g_mutex;
	StartupMemoryPolicy::Session g_session;
	std::atomic_bool g_blocking{ false };
	std::atomic_bool g_popupVisible{ false };
	bool g_exitFailed = false;
	constexpr const char* kPopupName = "Low commit capacity###StartupMemoryWarning";
	constexpr const char* kAgreement = "I understand that my total commit capacity is below the recommended 128 GB and that this can increase the risk of memory-related crashes and render-scale/upscaling failures. I want to continue this session.";

	void DrawInstructions(const StartupMemoryPolicy::Session& a_snapshot)
	{
		const auto& advice = a_snapshot.advice;
		ImGui::Separator();
		ImGui::TextWrapped("CSX expects at least 128 GB of total commit capacity for robust play. Commit capacity is RAM plus Windows paging files (pagefile.sys on disk).");
		ImGui::Spacing();
		if (advice.totalInitialMiB) {
			ImGui::TextWrapped("Suggested Initial size (MB): %llu",
				static_cast<unsigned long long>(*advice.totalInitialMiB));
		} else {
			ImGui::TextWrapped("Initial size (MB): add %llu MB to Currently allocated in Windows Virtual memory settings.",
				static_cast<unsigned long long>(advice.additionalMiB));
		}
		ImGui::Spacing();
		ImGui::TextWrapped("1. Exit game. In Windows Start, search for View advanced system settings.");
		ImGui::TextWrapped("2. Open Advanced > Performance > Settings > Advanced > Virtual memory > Change.");
		ImGui::TextWrapped("3. Clear Automatically manage paging file size for all drives. Choose your fastest drive with enough free space, ideally an NVMe SSD, then select Custom size.");
		ImGui::TextWrapped("4. Set Initial size (MB) to the amount above. Keep any larger value and leave other paging files unchanged.");
		ImGui::TextWrapped("5. Set Maximum size (MB) to at least Initial size, keeping any larger value. Click Set, then OK.");
		ImGui::TextWrapped("6. Restart Windows, then launch the game.");
	}
}

namespace StartupMemoryWarning
{
	void Initialize()
	{
		std::call_once(g_initialized, [] {
			const auto memory = Util::QuerySystemMemory();
			const bool needsWarning = memory.valid && memory.commitLimitBytes < Util::RecommendedSystemCommitBytes;
			const auto pagefiles = needsWarning ? Util::QuerySystemPagefiles() : Util::SystemPagefileSample{};
			std::scoped_lock lock(g_mutex);
			g_session.Initialize(memory, pagefiles);
			g_blocking.store(g_session.IsBlocking(), std::memory_order_release);
			if (g_session.phase == StartupMemoryPolicy::Phase::Unavailable) {
				logger::warn("[Memory][startup-check] Commit capacity unavailable (Windows error {}); allowing startup.", memory.error);
			} else {
				logger::info("[Memory][startup-check] Total commit={} MiB recommended={} MiB acknowledgementRequired={}.",
					memory.commitLimitBytes / StartupMemoryPolicy::MiB,
					Util::RecommendedSystemCommitBytes / StartupMemoryPolicy::MiB, g_session.IsBlocking());
			}
			if (needsWarning && !pagefiles.valid)
				logger::warn("[Memory][startup-check] Paging-file allocation unavailable (Windows error {}); showing additional allocation guidance.", pagefiles.error);
		});
	}

	bool IsBlocking() noexcept
	{
		return g_blocking.load(std::memory_order_acquire);
	}

	bool NeedsDraw() noexcept
	{
		return IsBlocking() || g_popupVisible.load(std::memory_order_acquire);
	}

	StartupMemoryPolicy::Session GetSnapshot()
	{
		std::scoped_lock lock(g_mutex);
		return g_session;
	}

	bool SetAcknowledged(bool a_acknowledged)
	{
		std::scoped_lock lock(g_mutex);
		return g_session.SetAcknowledged(a_acknowledged);
	}

	bool Continue()
	{
		std::scoped_lock lock(g_mutex);
		if (!g_session.Continue())
			return false;
		g_blocking.store(false, std::memory_order_release);
		logger::warn("[Memory][startup-check] User acknowledged {} MiB total commit below {} MiB and chose to continue this session.",
			g_session.memory.commitLimitBytes / StartupMemoryPolicy::MiB,
			Util::RecommendedSystemCommitBytes / StartupMemoryPolicy::MiB);
		return true;
	}

	bool RequestExit()
	{
		std::scoped_lock lock(g_mutex);
		if (g_session.phase != StartupMemoryPolicy::Phase::AwaitingDecision)
			return false;
		DXGI_SWAP_CHAIN_DESC description{};
		if (!globals::d3d::swapChain || FAILED(globals::d3d::swapChain->GetDesc(&description)) ||
			!description.OutputWindow || !::PostMessageW(description.OutputWindow, WM_CLOSE, 0, 0)) {
			g_exitFailed = true;
			logger::warn("[Memory][startup-check] Could not request game-window shutdown; retaining startup warning.");
			return false;
		}
		g_session.Exit();
		g_exitFailed = false;
		logger::info("[Memory][startup-check] User chose Exit game; window shutdown requested.");
		return true;
	}

	void Draw(float a_statusBottom)
	{
		if (!IsBlocking()) {
			if (g_popupVisible.load(std::memory_order_acquire)) {
				if (!ImGui::IsPopupOpen(kPopupName)) {
					g_popupVisible.store(false, std::memory_order_release);
				} else if (ImGui::BeginPopupModal(kPopupName, nullptr)) {
					ImGui::CloseCurrentPopup();
					ImGui::EndPopup();
					g_popupVisible.store(false, std::memory_order_release);
				}
			}
			return;
		}
		const auto snapshot = GetSnapshot();
		auto& io = ImGui::GetIO();
		io.MouseDrawCursor = true;
		io.WantCaptureMouse = io.WantCaptureKeyboard = true;
		const auto* viewport = ImGui::GetMainViewport();
		if (viewport->WorkSize.x <= 0.0f || viewport->WorkSize.y <= 0.0f)
			return;
		if (!ImGui::IsPopupOpen(kPopupName))
			ImGui::OpenPopup(kPopupName);
		const float scale = Util::GetUIScale();
		const auto& style = ImGui::GetStyle();
		const float bottom = viewport->WorkPos.y + viewport->WorkSize.y * 0.95f;
		const float normalTop = viewport->WorkPos.y + viewport->WorkSize.y * 0.05f;
		const float statusTop = std::max(normalTop, a_statusBottom);
		const float minimumHeight = std::max(style.WindowMinSize.y, ImGui::GetFrameHeightWithSpacing() * 4.0f + style.WindowPadding.y * 2.0f);
		// A tall status panel must not consume the warning's usable scrolling area.
		const float top = bottom - statusTop >= minimumHeight ? statusTop : normalTop;
		ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f, top), ImGuiCond_Always, ImVec2(0.5f, 0.0f));
		ImGui::SetNextWindowSize(ImVec2(std::min(850.0f * scale, viewport->WorkSize.x * 0.95f), bottom - top), ImGuiCond_Always);
		if (!ImGui::BeginPopupModal(kPopupName, nullptr, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings))
			return;
		const SKSE::stl::scope_exit endPopup([] { ImGui::EndPopup(); });
		g_popupVisible.store(true, std::memory_order_release);
		const float availableWidth = std::max(1.0f, ImGui::GetContentRegionAvail().x - style.ScrollbarSize);
		const bool buttonsShareRow = ImGui::CalcTextSize("Exit game").x + ImGui::CalcTextSize("Continue anyway").x +
		                                 style.FramePadding.x * 4.0f + style.ItemSpacing.x <=
		                             availableWidth;
		const float agreementHeight = ImGui::CalcTextSize(kAgreement, nullptr, false, availableWidth).y;
		const float footerHeight = agreementHeight + ImGui::GetTextLineHeightWithSpacing() * 2.0f +
		                           ImGui::GetFrameHeightWithSpacing() * (buttonsShareRow ? 2.0f : 3.0f);
		// Keep decisions fixed when they fit; otherwise let the entire dialog scroll.
		const bool pinDecisions = ImGui::GetContentRegionAvail().y >= footerHeight + ImGui::GetTextLineHeightWithSpacing() * 4.0f;
		if (!pinDecisions || ImGui::BeginChild("Instructions", ImVec2(0, -footerHeight))) {
			const double capacityGB = std::floor(static_cast<double>(snapshot.memory.commitLimitBytes) / StartupMemoryPolicy::GiB * 100.0) / 100.0;
			Util::Text::WrappedWarning("Your total Windows commit capacity: %.2f GB", capacityGB);
			ImGui::TextWrapped("Recommended total capacity: 128 GB or more");
			ImGui::Spacing();
			DrawInstructions(snapshot);
		}
		if (pinDecisions)
			ImGui::EndChild();
		ImGui::Separator();
		ImGui::TextWrapped("%s", kAgreement);
		bool acknowledged = snapshot.acknowledged;
		const Util::DisableGuard exiting(snapshot.phase == StartupMemoryPolicy::Phase::Exiting);
		if (ImGui::Checkbox("I understand the risk.", &acknowledged))
			SetAcknowledged(acknowledged);
		if (ImGui::Button("Exit game"))
			RequestExit();
		if (buttonsShareRow)
			ImGui::SameLine();
		{
			const Util::DisableGuard disabled(!acknowledged);
			if (Util::WarningButton("Continue anyway") && Continue()) {
				ImGui::CloseCurrentPopup();
				g_popupVisible.store(false, std::memory_order_release);
				io.ClearInputKeys();
				io.ClearInputMouse();
			}
		}
		bool exitFailed;
		{
			std::scoped_lock lock(g_mutex);
			exitFailed = g_exitFailed;
		}
		if (exitFailed)
			Util::Text::WrappedWarning("Could not close the game. Try Exit game again or use Alt+F4.");
		if (snapshot.phase == StartupMemoryPolicy::Phase::Exiting)
			ImGui::TextUnformatted("Closing game...");
	}
}
