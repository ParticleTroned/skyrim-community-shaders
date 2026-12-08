#pragma once

#ifdef DEVBENCH_BRIDGE_ENABLED
#	include <atomic>
#	include <cstdint>
#	include <limits>
#	include <stdexcept>
#	include <string>
#	include <nlohmann/json.hpp>

namespace CSX::Diagnostics::DevelopmentConditions
{
	enum class Action
	{
		Status,
		Apply,
		Release
	};
	enum class Toggle
	{
		Unrequested,
		Attempted,
		Dispatched
	};
	struct Request
	{
		Action action = Action::Status;
		std::uint64_t generation = 0;
		bool toggleAI = false;
		bool togglePlayerCollision = false;
		bool suppressIdleCamera = true;
	};

	/** @brief Validates domain fields before any game-thread dispatch; envelope validation belongs to ServiceFoundation. */
	inline Request ParseRequest(const nlohmann::json& args)
	{
		Request request;
		if (!args.is_object())
			throw std::invalid_argument("request must be an object");
		if (args.contains("contractMinor") && (!args.at("contractMinor").is_number_integer() || args.at("contractMinor") != 0))
			throw std::invalid_argument("contractMinor must be 0");
		const auto action = args.at("action").get<std::string>();
		if (action == "apply")
			request.action = Action::Apply;
		else if (action == "release")
			request.action = Action::Release;
		else if (action != "status")
			throw std::invalid_argument("unknown action");
		for (const auto& item : args.items()) {
			const auto& key = item.key();
			if (key == "contractMajor" || key == "contractMinor" || key == "clientId" || key == "commandId" || key == "expectedBuildId" || key == "action")
				continue;
			if (key == "expectedGeneration" && request.action != Action::Status)
				continue;
			if (request.action == Action::Apply && (key == "toggleAI" || key == "togglePlayerCollision" || key == "suppressIdleCamera") && item.value().is_boolean())
				continue;
			throw std::invalid_argument("unsupported field or non-Boolean setup option");
		}
		if (request.action != Action::Status) {
			const auto& generation = args.at("expectedGeneration");
			if (!generation.is_number_integer() || (!generation.is_number_unsigned() && generation.get<std::int64_t>() <= 0))
				throw std::invalid_argument("expectedGeneration must be a positive uint64 integer from status");
			request.generation = generation.get<std::uint64_t>();
			if (!request.generation)
				throw std::invalid_argument("expectedGeneration must be positive");
		}
		if (request.action == Action::Apply) {
			request.toggleAI = args.value("toggleAI", false);
			request.togglePlayerCollision = args.value("togglePlayerCollision", false);
			request.suppressIdleCamera = args.value("suppressIdleCamera", true);
		}
		return request;
	}

	/** @brief Lifecycle callbacks invalidate queued work without waiting for engine calls; zero fails closed. */
	class LoadGeneration
	{
	public:
		explicit LoadGeneration(std::uint64_t initial = 1) : generation(initial) {}
		std::uint64_t Current() const { return generation.load(std::memory_order_acquire); }
		bool Matches(std::uint64_t expected) const { return expected != 0 && Current() == expected; }
		void Invalidate()
		{
			auto previous = Current();
			while (previous != 0) {
				const auto next = previous == std::numeric_limits<std::uint64_t>::max() ? 0 : previous + 1;
				if (generation.compare_exchange_weak(previous, next, std::memory_order_acq_rel))
					return;
			}
		}

	private:
		std::atomic<std::uint64_t> generation;
	};

	/** @brief Main-thread-owned toggle receipts; failed attempts remain consumed until the load generation changes. */
	struct Session
	{
		std::uint64_t generation = 0;
		Toggle ai = Toggle::Unrequested;
		Toggle collision = Toggle::Unrequested;
		void Observe(std::uint64_t current)
		{
			if (generation == current)
				return;
			generation = current;
			ai = collision = Toggle::Unrequested;
		}
		static bool Claim(Toggle& toggle)
		{
			if (toggle != Toggle::Unrequested)
				return false;
			toggle = Toggle::Attempted;
			return true;
		}
	};
}
#endif
