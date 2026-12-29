#pragma once

#include "V2Events.h"

#include <array>
#include <cstdint>
#include <vector>

class BuildingClass;
class CellClass;
class FootClass;
class HouseClass;
class SuperClass;
class TechnoClass;
class TechnoTypeClass;

namespace NeuralAIv2
{
	struct V2NodeRuntimeStats
	{
		int32_t OwnBuildingCost { 0 };
		int32_t OwnConYardOrMcvCount { 0 };
		int32_t OwnRefineryCount { 0 };
		int32_t OwnHarvesterCount { 0 };
		int32_t OwnProductionCount { 0 };
		int32_t OwnGroundDefVal { 0 };
		int32_t OwnAADefVal { 0 };
		int32_t OwnGroundPower { 0 };
		int32_t OwnNavalPower { 0 };
		int32_t OwnAirPower { 0 };
		int32_t OwnUnderAttackUrgency { 0 };

		int32_t EnemyBuildingCost { 0 };
		int32_t EnemyKeyBuildingCount { 0 };
		int32_t EnemyEcoVal { 0 };
		int32_t EnemyGroundDefVal { 0 };
		int32_t EnemyAADefVal { 0 };
		int32_t EnemyGroundArmyVal { 0 };
		int32_t EnemyArtyVal { 0 };
		int32_t EnemyNavalVal { 0 };
		int32_t EnemyAirVal { 0 };
		int32_t OpDangerGround { 0 };
		int32_t OpDangerAir { 0 };
		int32_t RouteHeatVal { 0 };

		int32_t FogFairOreVal { 0 };
		uint8_t OreObservedFlag { 0u };
		uint8_t OreSpawnerFlag { 0u };
		int32_t NeutralTechScore { 0 };
		int32_t UrbanEmptySeats { 0 };
		int32_t UrbanOwnSeats { 0 };
		int32_t UrbanEnemySeats { 0 };

		int16_t BridgeStateQ10 { 0 };
		int16_t BridgeTacticalQ10 { 0 };
		int16_t ChokeScoreQ10 { 0 };
		int16_t VisionStateQ10 { 0 };
		int16_t IntelStalenessQ10 { 1024 };

		int32_t ActiveTaskPower { 0 };
		int32_t ActiveTaskCount { 0 };
		int32_t AlliedPresenceVal { 0 };
		int32_t DistNearestEnemyDefCells { 32 };
	};

	struct V2HouseIntelSummary
	{
		int32_t StrongestEnemyArmyVal { 0 };
		int32_t PrimaryEnemyHouseIndex { -1 };
		int32_t KnownEnemyBuildings { 0 };
		int32_t KnownEnemyDefenses { 0 };
		int32_t KnownEnemyAADefenses { 0 };
		int32_t EnemyCategoryVal[5] {};
		int32_t EnemyTotalVal { 0 };
		int32_t EnemyAirThreatVal { 0 };
		int32_t RushPressure { 0 };
		int32_t KnownBrokenBridges { 0 };
		int32_t TotalBridgeSpans { 0 };
		int32_t ExploredPctQ10 { 0 };
		int32_t FreeOreHomeCount { 0 };
		int32_t FreeOreIslandCount { 0 };
		int32_t NeutralTechHomeCount { 0 };
		int32_t NeutralTechIslandCount { 0 };
		int32_t EmptyUrbanCount { 0 };
		int32_t EnemyUrbanCount { 0 };
		int32_t DistinctMajorZones { 1 };
		int32_t UsefulWaterFracQ10 { 0 };
		int32_t FrontlineDistQ10 { 0 };
		int32_t NearestEnemyBaseDistQ10 { 2048 };
		uint32_t ScoutedEnemyMask { 0u };
		uint8_t DetectionNeedMask { 0u };
		uint8_t SeaLaneBlocked { 0u };
		uint8_t FleetBlockActive { 0u };
		uint8_t BridgeContested { 0u };
		uint8_t NavalCombatActive { 0u };
		uint8_t AirCombatActive { 0u };
		int32_t LastBaseRaidedFrame { -100000 };
		int32_t LastHarvRaidedFrame { -100000 };
	};

	struct V2SpatialGraph
	{
		int32_t MatchSerial { -1 };
		int32_t LastAnchorRebuildFrame { -100000 };
		int32_t LastFeatureRefreshFrame { -100000 };
		int32_t LastConYardCount { -1 };
		uint32_t LastScoutedMask { 0u };

		CellStruct HomeAnchor { CellStruct::Empty };
		CellStruct MapCenter { CellStruct::Empty };
		int32_t MapLeft { 0 };
		int32_t MapTop { 0 };
		int32_t MapWidth { 128 };
		int32_t MapHeight { 128 };
		int32_t MapDiag { 181 };
		int32_t FwdX_Q10 { 1024 };
		int32_t FwdY_Q10 { 0 };
		int32_t RightX_Q10 { 0 };
		int32_t RightY_Q10 { 1024 };
		int32_t HomeGroundZone { -1 };

		uint8_t NodeCount { 0u };
		std::array<NeuralSpatialNodeMeta, MAX_SPATIAL_NODES> NodeMeta {};
		std::array<std::array<uint16_t, MAX_SPATIAL_NODES>, MAX_SPATIAL_NODES> EdgeMatrix {};
		std::array<V2NodeRuntimeStats, MAX_SPATIAL_NODES> NodeStats {};
		V2HouseIntelSummary Intel {};

		void ProjectCell(CellStruct cell, int16_t& outFwdQ10, int16_t& outRightQ10, uint16_t& outDistHomeQ10) const noexcept;
	};

	// Match lifecycle and spatial state management
	void ResetSpatialStateForMatch() noexcept;
	void UpdateSpatialGraph(const HouseClass* pHouse) noexcept;
	const V2SpatialGraph& GetSpatialGraph(const HouseClass* pHouse) noexcept;
	V2SpatialGraph& GetSpatialGraphMutable(const HouseClass* pHouse) noexcept;
	uint8_t FindNearestSpatialNode(const V2SpatialGraph& graph, CellStruct cell, int32_t maxDistSq = 0x7FFFFFFF) noexcept;
	CellStruct GetSpatialNodeCell(const HouseClass* pHouse, uint8_t nodeIdx) noexcept;
	bool AreGroundZonesBridgeReachableV2(const HouseClass* pHouse, int32_t zoneA, int32_t zoneB) noexcept;
	void QueryFogFairOreScarcityV2(const HouseClass* pHouse, int32_t& outKnownOreVal,
		int32_t& outKnownSpawnerTrees, int32_t& outExploredOreBlocks) noexcept;

	// Fog-fair vision and intel queries (pure integer, 32-house safe)
	bool IsFogOfWarMatchV2() noexcept;
	bool IsCellInSightOfV2(const HouseClass* pHouse, CellStruct cell) noexcept;
	bool IsCellExploredByV2(const HouseClass* pHouse, CellStruct cell) noexcept;
	bool IsCellKnownToV2(const HouseClass* pHouse, CellStruct cell) noexcept;
	bool IsEnemyBuildingKnownToV2(const HouseClass* pHouse, const BuildingClass* pBld) noexcept;

	// Event notifications from V2Lifecycle fan-out into spatial memory
	void NoteSpatialMapReshroud(const HouseClass* pHouse) noexcept;
	void NoteSpatialRevealWarhead(const HouseClass* pHouse, const CoordStruct& coords, int radius) noexcept;
	void NoteSpatialPathFailure(const HouseClass* pHouse, CellStruct to, bool hierarchical) noexcept;
	void NoteSpatialBaseRaided(const HouseClass* pHouse, CellStruct cell, bool isHarvester) noexcept;
	void NoteSpatialEnemyAirAttacker(const HouseClass* pVictimHouse, const TechnoClass* pAttacker, CellStruct raidCell) noexcept;
	void NoteSpatialActiveTaskPresence(const HouseClass* pHouse, uint8_t nodeIdx, int32_t commitPower) noexcept;
	void ClearSpatialActiveTaskPresence(const HouseClass* pHouse) noexcept;

	// Event ring utilities implemented in V2Events.cpp
	void ResetAllEventRings() noexcept;
	const NeuralTacticalEventRing& GetEventRing(const HouseClass* pHouse) noexcept;
	void RemapEventRingNodes(const HouseClass* pHouse, const V2SpatialGraph& graph) noexcept;
	void OnEventTechnoDestroyed(TechnoClass* pVictim, TechnoClass* pKiller) noexcept;
	void OnEventBuildingDamaged(BuildingClass* pBld, TechnoClass* pAttacker, HouseClass* pAttackerHouse) noexcept;
	void OnEventBuildingCaptured(BuildingClass* pBld, HouseClass* pOldOwner, HouseClass* pNewOwner) noexcept;
	void OnEventBuildingInfiltrated(TechnoClass* pInfiltrator, BuildingClass* pBld) noexcept;
	void OnEventSuperWeaponLaunched(SuperClass* pSuper, CellStruct cell) noexcept;
	void OnEventPathBlocked(const HouseClass* pHouse, CellStruct to) noexcept;
}
