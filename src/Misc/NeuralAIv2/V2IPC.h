#pragma once

#include "V2ShmAbi.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace NeuralAIv2
{
	// Process-private copy of a PHV2BRN model loaded from Brain SHM or disk
	struct V2BrainSlotBuffer
	{
		std::vector<uint8_t> Bytes;
		uint64_t BrainGen { 0ULL };
		uint64_t Fnv1a64 { 0ULL };
		uint32_t StepNum { 0u };
		uint8_t Format { 0u };
		bool Loaded { false };
		char Tag[48] {};
	};

	struct V2RolloutInitParams
	{
		uint32_t MatchId { 0u };
		uint32_t SlotIndex { 0u };
		uint32_t ScenarioId { 0u };
		uint64_t RulesSignature { 0ULL };
		uint64_t FeatureSchemaHash { 0ULL };
		uint64_t BrainFnv1a64[2] {};
		uint64_t BrainGen[2] {};
		uint32_t MatchSeed { 0u };
		char MatchToken[32] {};
		char MapName[64] {};
	};

	struct V2TelemetrySnapshot
	{
		uint32_t SlotIndex { 0u };
		uint32_t MatchId { 0u };
		uint32_t Frame { 0u };
		uint32_t MaxFrames { 0u };
		uint32_t MeasuredFps { 0u };
		uint32_t AvgInferenceUs { 0u };
		uint32_t P99InferenceUs { 0u };
		uint32_t RolloutStepsWritten { 0u };
		uint8_t Finished { 0u };
		uint8_t EndReason { 0u };
		uint8_t WinnerPolicySlot { 255u };
		uint8_t ScenarioId { 0u };
		uint8_t BrainRefusalCode[2] {};
		uint8_t RuntimeErrorCode[2] {};
		uint64_t BrainFnv1a64[2] {};
	};

	// Deterministic pure-integer integrity hashes shared across IPC blocks
	uint64_t ComputeFnv1a64(const void* pData, size_t len) noexcept;
	uint32_t ComputeCrc32(const void* pData, size_t len, uint32_t init = 0xFFFFFFFFu) noexcept;
	uint32_t ComputeControlHeaderCrc32(const V2ControlShm& ctrl) noexcept;

	// Control SHM (Local\PhobosAIv2_Control_<slot>, read-only)
	bool OpenControlShm(int slotIndex, V2ControlShm& outSnapshot) noexcept;
	uint8_t PollControlStopRequested() noexcept;
	uint8_t PollControlViewRequestMode() noexcept;

	// Brain SHM two-step seqlock loader (Local\PhobosAIv2_Brain_<slot>) and read-only file fallback
	bool LoadBrainsFromShm(int slotIndex, V2BrainSlotBuffer outSlots[2]) noexcept;
	bool LoadBrainFromFile(const char* pPath, V2BrainSlotBuffer& outSlot) noexcept;

	// Rollout SPSC streaming ring (Local\PhobosAIv2_Rollout_<slot>)
	bool OpenOrCreateRolloutShm(int slotIndex, const V2RolloutInitParams& params) noexcept;
	bool IsRolloutOpen() noexcept;
	uint32_t GetRolloutStepsWritten() noexcept;
	bool PushRolloutStep(const V2RolloutStep& step) noexcept;
	void WriteRolloutTypeEntry(uint32_t index, const V2TypeTraitEntry& entry) noexcept;
	void CommitRolloutTypeTable(uint32_t count, const uint16_t typeCounts[4]) noexcept;
	void WriteRolloutOutcome(uint32_t activeSlot, const V2RolloutOutcome& outcome) noexcept;
	void WriteRolloutFate(uint32_t index, const V2UnitFateRecord& fate) noexcept;
	void FinalizeRollout(uint32_t finalFrame, V2EndReason endReason, uint8_t activeHouses,
		uint8_t winnerPolicySlot, uint8_t winnerHouseIdx, uint32_t fateCount) noexcept;

	// Telemetry seqlock SHM (Local\PhobosAIv2_Telemetry_<slot>)
	bool OpenOrCreateTelemetryShm(int slotIndex) noexcept;
	bool IsTelemetryOpen() noexcept;
	void PublishTelemetry(const V2TelemetrySnapshot& snap, const char* pJson, uint32_t jsonLen) noexcept;

	// Read-only inspector View-as-House SHM (Local\PhobosAIv2_View_<slot>: 0=closed, 1=open all, 2+house=viewAs house)
	uint32_t PollViewRequest(int slotIndex) noexcept;

	// Cleanly unmaps and closes all open v2 SHM views and handles
	void CloseAllIpc() noexcept;
}
