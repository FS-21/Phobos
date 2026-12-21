#pragma once

#include "V2ShmAbi.h"

#include <cstdint>

class TechnoClass;

namespace NeuralAIv2
{
	// Resets per-match mini-scenario spawner and objective tracking state
	void ResetScenarioSpawner() noexcept;

	// Runs once at logic frame 1 when ScenarioId > 0 or ScenarioOverrides are provided
	bool TrySpawnScenarioAtFrame1(const V2ControlShm& ctrl, const int8_t housePolicySlot[MAX_HOUSES]) noexcept;

	// Tracks destroyed scenario targets (defenses, air units, key/coastal/island assets) immune to rebuilding
	void NotifyScenarioTechnoDestroyed(TechnoClass* pVictim) noexcept;

	// Query helpers for lifecycle telemetry and rollout reward shaping
	bool IsScenarioActive() noexcept;
	uint16_t GetActiveScenarioId() noexcept;
	int32_t GetScenarioObjectiveForHouse(int houseIdx) noexcept;

	// Evaluates per-house objective progress [0..65536] and early-win predicates on deterministic ticks
	bool EvaluateScenarioStatus(int frame, const int8_t housePolicySlot[MAX_HOUSES],
		uint8_t& outWinnerPolicySlot, uint8_t& outWinnerHouseIdx) noexcept;
}
