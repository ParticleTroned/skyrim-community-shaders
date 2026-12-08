#pragma once

#ifdef DEVBENCH_BRIDGE_ENABLED
namespace CSX::Diagnostics::DevelopmentConditions
{
	/** @brief Registers in-place developer setup and its main-menu reset listener. */
	void InstallDevBench();
	/** @brief Invalidates queued requests and releases this workflow's camera lease; safe from lifecycle callbacks. */
	void ResetGame();
}
#endif
