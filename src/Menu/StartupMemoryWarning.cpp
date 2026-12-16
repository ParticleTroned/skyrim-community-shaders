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
	constexpr const char* kAgreement = "I understand that my total commit capacity is below the recommended 128 GB and that this can increase the risk of memory-related crashes. I want to continue this session.";

	void DrawInstructions(const StartupMemoryPolicy::Session& a_snapshot)
	{
		const auto& advice = a_snapshot.advice;
		ImGui::Separator();
		ImGui::TextWrapped("Increase your Windows paging-file capacity to provide additional room. Total commit capacity comes from RAM and paging files combined; you do not need 128 GB of RAM or a 128 GB paging file.");
		ImGui::Spacing();
		if (advice.totalInitialMiB) {
			ImGui::TextWrapped("Suggested combined initial paging-file allocation: %llu MB (Windows units).",
				static_cast<unsigned long long>(*advice.totalInitialMiB));
			ImGui::TextWrapped("With one paging file, enter this as its Initial size. With multiple paging files, configure their initial sizes to total at least this amount, or assign the full amount to one file and keep the others. Do not count on system-managed files retaining their current allocation after a restart. Do not reduce an existing larger allocation.");
		} else {
			ImGui::TextWrapped("A reliable existing paging-file allocation is unavailable. In Windows Virtual memory settings, note Currently allocated and add at least %llu MB to it to find the combined initial allocation to configure, then restart and recheck.",
				static_cast<unsigned long long>(advice.additionalMiB));
		}
		ImGui::TextWrapped("This estimate adds %llu MB beyond the current allocation, including a small margin. Ensure the selected drive has enough free space for the increase.",
			static_cast<unsigned long long>(advice.additionalMiB));
		ImGui::Spacing();
		ImGui::TextWrapped("1. Select Exit game below. Open Windows Start and search for View advanced system settings.");
		ImGui::TextWrapped("2. On the Advanced tab, under Performance, select Settings.");
		ImGui::TextWrapped("3. Open Advanced, then select Change under Virtual memory.");
		ImGui::TextWrapped("4. Clear Automatically manage paging file size for all drives.");
		ImGui::TextWrapped("5. Select the drive whose paging file you want to enlarge, then choose Custom size.");
		ImGui::TextWrapped("6. Increase Initial size (MB) using the single-file amount or combined total above. Set Maximum size (MB) to at least that file's initial size; retain an existing larger maximum. Increasing only the maximum does not provide the larger initial allocation. Select Set for each drive before switching to another drive.");
		ImGui::TextWrapped("7. Select OK to apply the changes. Restart Windows.");
		ImGui::TextWrapped("8. Launch the game again. This warning disappears when the detected total commit capacity reaches 128 GB.");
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

	void Draw()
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
		if (!ImGui::IsPopupOpen(kPopupName))
			ImGui::OpenPopup(kPopupName);
		const auto* viewport = ImGui::GetMainViewport();
		const float scale = Util::GetUIScale();
		ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
		ImGui::SetNextWindowSize(ImVec2(std::min(850.0f * scale, viewport->WorkSize.x * 0.95f), viewport->WorkSize.y * 0.9f), ImGuiCond_Always);
		if (!ImGui::BeginPopupModal(kPopupName, nullptr, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings))
			return;
		const SKSE::stl::scope_exit endPopup([] { ImGui::EndPopup(); });
		g_popupVisible.store(true, std::memory_order_release);
		const auto& style = ImGui::GetStyle();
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
			ImGui::TextWrapped("Memory usage increases during loading and gameplay. Insufficient commit capacity can cause allocation failures and crashes.");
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
