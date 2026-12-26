#pragma once

#include "V2ForceSummary.h"
#include "V2SpatialGraph.h"
#include "V2Types.h"

#include <array>
#include <cstdint>

class HouseClass;
class TechnoClass;
class TechnoTypeClass;

namespace NeuralAIv2
{
	struct V2CandEntry
	{
		int16_t EngineTypeIdx { -1 }; // -1 = Candidate 0 (Wait/Save)
		const TechnoTypeClass* Type { nullptr };
		bool IsInProgress { false };
		bool OwnsNativeSide { false };
		int32_t Cost { 0 };
	};

	struct V2QueueCandList
	{
		bool Open { false };
		bool LayerALocked { false };
		int16_t LayerAForcedTypeIdx { -1 };
		uint8_t Count { 0u }; // Includes Candidate 0 (Wait/Save) when Open && !LayerALocked
		uint8_t PoolOffset { 0u };
		int16_t InProgressTypeIdx { -1 };
		std::array<V2CandEntry, MAX_CANDIDATES> Entries {};
	};

	struct V2TickCandidatePool
	{
		std::array<V2QueueCandList, NUM_PROD_QUEUES> Queues {};
		uint8_t OpenMask { 0u };
		uint8_t LayerAMask { 0u };
		uint8_t TotalTickCands { 0u }; // Strictly <= MAX_TICK_CANDS (128)
		bool InBlackout { false };
		bool ZeroIncome { false };
		bool SavingForSoleMcv { false };
	};

	// Builds Layer A legal candidate lists across all 5 queues (Wait/Save at index 0, deterministic caps {48,24,32,12,12})
	void BuildLayerAAllQueues(HouseClass* pHouse, const V2SpatialGraph& graph,
		const V2OwnForceSummary& force, V2TickCandidatePool& outPool) noexcept;

	// Publishes joint 5-queue decisions to HouseExt and HouseClass producing indices (non-destructive Wait/Save)
	void PublishV2ProductionPicks(HouseClass* pHouse, const V2ProductionDecision& decision) noexcept;

	// Internal event notifications called from V2Lifecycle fan-out
	void NotifyProductionTechnoProduced(HouseClass* pHouse, TechnoClass* pTechno) noexcept;
	void NotifyProductionHarvestIncome(HouseClass* pHouse, TechnoClass* pGatherer, TechnoClass* pDock, int money) noexcept;

	// Queries per-type/category placement failure cooldowns populated by PlaceCompletedBuilding
	bool IsBuildingPlacementOnCooldownForV2(const HouseClass* pHouse, int bldTypeIdx) noexcept;
}
