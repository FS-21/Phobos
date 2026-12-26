#pragma once

#include "V2ForceSummary.h"
#include "V2ShmAbi.h"

#include <array>
#include <cstdint>
#include <vector>

class HouseClass;
class TechnoTypeClass;

namespace NeuralAIv2
{
	struct V2HistoryPickEntry
	{
		uint32_t Frame { 0u };
		uint8_t QueueOrAction { 0u };
		uint8_t IsWaitSave { 0u };
		uint8_t UnderAttack { 0u };
		uint8_t LowPower { 0u };
		uint8_t RoleOrCategory { 0u };
		uint8_t TargetNodeIdx { INVALID_NODE };
		uint8_t RepeatCount { 0u };
		uint8_t LifecycleFlags { 0u };
		int16_t TypeIndex { -1 };
		CellStruct TargetCell { CellStruct::Empty };
		int32_t MoneyAtPick { 0 };
		int32_t KillsValue { 0 };
		int16_t CompactTraits[16] {};
	};

	struct V2CandidateDescriptor
	{
		const TechnoTypeClass* Type { nullptr };
		int16_t TypeIndex { -1 };
		uint8_t InProductionNow { 0u };
		uint8_t OwnsNativeSide { 0u };
		uint8_t FreeDockAvailable { 1u };
		uint8_t MatchesDirective { 0u };
		int32_t OwnedCount { 0 };
		int32_t Cost { 0 };
		int32_t BuildTimeFrames { 0 };
	};

	// Optional read-only side context allowing V2HumanRecorder to pack identical packets with zero global AI reads
	struct V2ObservationHouseContext
	{
		const V2HistoryPickEntry* HistoryNewestFirst { nullptr };
		uint8_t HistoryCount { 0u };
		int32_t IncomeRatePer1000 { 0 };
		uint8_t IncomeFalling { 0u };
		int32_t ConsecutivePlacementFails { 0 };
		int32_t ActiveTaskCount { 0 };
		int32_t ActiveTaskUnits { 0 };
		uint32_t ActiveTaskNodeMask { 0u };
		bool IsHumanRecorded { false };
		bool (*IsEnemyBuildingKnownFn)(const HouseClass*, const BuildingClass*, const void*) { nullptr };
		const void* VisionUserData { nullptr };
	};

	uint64_t GetFeatureSchemaHash() noexcept;
	void ResetObservationStateForMatch() noexcept;

	// Builds the 16-dim compact trait summary embedded in HistoryPick tokens
	void ComputeCompactHistoryTraitsQ10(const TechnoTypeClass* pType, int16_t outCompact[16]) noexcept;

	// Records a production or tactical pick into the house's 8-slot cross-queue history buffer
	void NoteHistoryPick(const HouseClass* pHouse, uint8_t queueOrAction, const TechnoTypeClass* pType,
		int16_t typeIndex, bool isWaitSave, uint8_t targetNodeIdx = INVALID_NODE) noexcept;
	void RemapObservationHistoryNodes(const HouseClass* pHouse, const V2SpatialGraph& graph) noexcept;

	// Tracks income rate and placement failures fed from lifecycle/production hooks
	void NoteObservationIncome(const HouseClass* pHouse, int32_t money) noexcept;
	void NoteObservationPlacementResult(const HouseClass* pHouse, bool succeeded) noexcept;

	// Builds the complete fog-fair Q4.10 observation packet from SpatialGraph, ForceSummary, EventRing, and History
	void BuildObservationPacket(const HouseClass* pHouse, const V2SpatialGraph& graph,
		const V2OwnForceSummary& force, const NeuralTacticalEventRing& events,
		Phv2ObservationPacket& outPacket, bool isHumanRecorded = false) noexcept;

	// Pure-const overload using caller-supplied private context (used by V2HumanRecorder with zero global AI reads)
	void BuildObservationPacketWithContext(const HouseClass* pHouse, const V2SpatialGraph& graph,
		const V2OwnForceSummary& force, const NeuralTacticalEventRing& events,
		const V2ObservationHouseContext& ctx, Phv2ObservationPacket& outPacket) noexcept;

	// Convenience overloads reading cached per-house spatial/force/event state
	void BuildObservationPacket(const HouseClass* pHouse, Phv2ObservationPacket& outPacket) noexcept;
	void BuildObservationPacketForAI(const HouseClass* pHouse, Phv2ObservationPacket& outPacket) noexcept;

	// Packs the exact 16-dim Q4.10 dynamic candidate vector (cand 0 = Wait/Save -> [1024, 0..0])
	void FillCandidateDynQ10(const HouseClass* pHouse, const V2OwnForceSummary& force,
		const NeuralTacticalEventRing& events, uint8_t queueId, const V2CandidateDescriptor& desc,
		int32_t totalOwnedInQueue, int16_t outDyn[D_CAND_DYN]) noexcept;

	// Pure-const overload using caller-supplied private context (used by V2HumanRecorder)
	void FillCandidateDynQ10WithContext(const HouseClass* pHouse, const V2OwnForceSummary& force,
		const NeuralTacticalEventRing& events, const V2ObservationHouseContext& ctx, uint8_t queueId,
		const V2CandidateDescriptor& desc, int32_t totalOwnedInQueue, int16_t outDyn[D_CAND_DYN]) noexcept;

	// Deterministic zero-RNG candidate cap matching QUEUE_MAX_CANDS={48,24,32,12,12}
	// Keeps top (cap - 1) by (InProductionNow DESC, OwnsNativeSide DESC, Cost DESC, TypeIndex ASC),
	// then emits in ascending TypeIndex order (reserving slot 0 for Wait/Save).
	void TruncateQueueCandidates(uint8_t queueId, std::vector<V2CandidateDescriptor>& ioCandidates,
		int16_t mustKeepTypeIndex = -1) noexcept;

	// Pure-integer deterministic static trait encoder (227 dims Q4.10, clamped [-16383, +16383])
	void ComputeTypeStaticTraitsQ10(const TechnoTypeClass* pType, int16_t outTraits[D_CAND_STATIC]) noexcept;

	// Fills actor-invisible CTDE critic telemetry fields inside V2RolloutStep (training only)
	void FillPrivilegedCriticTelemetry(const HouseClass* pHouse, const V2SpatialGraph& graph,
		const V2OwnForceSummary& force, V2RolloutStep& outStep) noexcept;
}
