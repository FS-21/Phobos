#pragma once

#include "V2Bridge.h"
#include "V2ShmAbi.h"

#include <cstddef>
#include <cstdint>
#include <string>

class HouseClass;

namespace NeuralAIv2
{
	// Early bootstrap invoked from Phobos::ExeRun before WinMain window and mutex creation
	void BootstrapEarlyFromProcess() noexcept;

	// Runs before objects and houses update on each logic frame (frame-1 scenario spawner)
	void OnLogicFrameBeforeUpdate() noexcept;

	// Master runtime state queries for V2TaskManager, V2Commander, and V2Observation
	bool IsV2Active() noexcept;
	bool IsHouseAssignedToV2(const HouseClass* pHouse) noexcept;
	int GetHousePolicySlot(const HouseClass* pHouse) noexcept;
	V2SideKind GetHouseSideKind(const HouseClass* pHouse) noexcept;

	// Loaded PHV2BRN brain buffers and metadata (per policy slot 0/1)
	bool HasLoadedBrainForSlot(int policySlot) noexcept;
	const uint8_t* GetBrainBytes(int policySlot, size_t& outSize) noexcept;
	uint64_t GetBrainFnv1a64(int policySlot) noexcept;
	uint64_t GetBrainGen(int policySlot) noexcept;
	void SetBrainLoadStatus(int policySlot, uint8_t refusalCode, uint8_t errorCode) noexcept;

	// Control block and rollout configuration queries
	bool HasControlBlock() noexcept;
	const V2ControlShm& GetControlSnapshot() noexcept;
	bool ShouldRecordHouseRollout(const HouseClass* pHouse) noexcept;
	int32_t GetExploreTempQ16(int policySlot) noexcept;
	uint64_t GetExploreSeed(int policySlot) noexcept;
	uint32_t GetTacticalTickCadence() noexcept;
	uint32_t GetProductionTickCadence() noexcept;
	uint64_t GetRulesSignature() noexcept;
	bool IsTraceDesyncEnabled() noexcept;

	// Per-match type table lookup, scenario objective, and step/reward telemetry recording
	int32_t GetScenarioObjectiveQ16(const HouseClass* pHouse) noexcept;
	int16_t FindTypeTableIndex(uint8_t queueKind, int engineTypeIdx) noexcept;
	uint32_t NextEpisodeStepIdx(const HouseClass* pHouse) noexcept;
	void RecordInferenceLatencyUs(uint32_t us) noexcept;
	void RecordHouseStepCounters(const HouseClass* pHouse, bool tacStep, bool prodStep,
		bool blackout, bool zeroIncome, bool stuck) noexcept;
	void ConsumeHouseRewardDeltas(const HouseClass* pHouse, int32_t& outKilled, int32_t& outLost,
		int32_t& outEnemyProd, int32_t& outOwnProd, int32_t& outOre) noexcept;
	void NoteProducedObjectStep(DWORD uniqueId, uint32_t producerStepIdx) noexcept;

	// Builds a read-only HD Tactical Radar JSON snapshot for human match replay (VRAD chunks)
	bool BuildHumanReplayRadarJson(std::string& outJson) noexcept;
}
