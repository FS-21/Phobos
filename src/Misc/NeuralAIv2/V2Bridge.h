#pragma once

#include "V2Events.h"

#include <vector>

class AbstractClass;
class AircraftClass;
class BuildingClass;
class BuildingTypeClass;
class CellClass;
class FootClass;
class HouseClass;
class InfantryClass;
class SuperClass;
class TechnoClass;
class TechnoTypeClass;

// Pure Win32/YR headless suppression flag shared by v1 and v2 without coupling their training lifecycles
namespace EngineHeadless
{
	inline bool Enabled = false;
}

// Entry points invoked from NeuralAI and Hooks.NeuralAI.cpp into modular NeuralAIv2 translation units
namespace NeuralAIv2
{
	inline bool V2HeadlessMode = false;
	inline int V2TrainSlot = -1;

	// Master gate and process/scenario lifecycle
	bool UseV2Commander(const HouseClass* pHouse) noexcept;
	void ParseCommandLineArg(const char* pArg) noexcept;
	void Initialize() noexcept;
	void Shutdown() noexcept;
	void OnScenarioStart() noexcept;
	void OnScenarioEnd(bool playerWon) noexcept;
	void OnSavedGameRead(bool succeeded) noexcept;
	void OnSavedGameLoaded() noexcept;
	void OnHeadlessFrameTick() noexcept;
	void OnLogicFrameTick() noexcept;

	// Main per-house v2 strategic tick invoked from NeuralAI::UpdateExpertAI after fog and cache refresh
	int RunHouseTick(HouseClass* pHouse, int evalDelay) noexcept;
	void RequestImmediateProdTickV2(const HouseClass* pHouse) noexcept;
	bool ShouldWakeImmediateProdTickV2(const HouseClass* pHouse) noexcept;

	// Lease and micro isolation guards
	bool MayOrderUnitFromLegacyHelper(const FootClass* pFoot, CellStruct goal, int8_t legacyPriority, bool boarding) noexcept;
	bool MayApplyLocalCombatReflex(const HouseClass* pHouse, const FootClass* pFoot) noexcept;
	bool IsTaskActive(const HouseClass* pHouse, uint16_t taskId) noexcept;
	uint16_t GetUnitTaskId(const HouseClass* pHouse, DWORD uid) noexcept;
	bool IsTransportReservedByOtherTask(const HouseClass* pHouse, DWORD transportUid, uint16_t askingTaskId) noexcept;
	void OnUnitStuckReleased(HouseClass* pHouse, DWORD uid, CellStruct failedDest) noexcept;
	bool OnUnitReturnedFromRepair(HouseClass* pHouse, FootClass* pFoot) noexcept;

	// Transport operations bridge (NeuralOpClient::CommanderTask)
	void OnTransportMemberDelivered(HouseClass* pHouse, uint16_t taskId, FootClass* pFoot,
		int landedZone, CellStruct targetCell, uint8_t targetNodeId, uint8_t posture, DWORD targetUid) noexcept;
	void OnTransportMemberReleased(HouseClass* pHouse, uint16_t taskId, DWORD uid, const char* pReason) noexcept;
	void OnTransportOpEnded(HouseClass* pHouse, uint16_t taskId, int landed, int lost,
		int transportsLost, bool failed, const char* pReason) noexcept;

	// Unified tactical-to-placement directive bridge
	bool QueryZoneBuildDirective(HouseClass* pHouse, const BuildingTypeClass* pBldType,
		CellStruct& outAnchor, int& outGroundZone, uint8_t& outKind) noexcept;
	bool QueryActiveNavalYardDirectiveForPlacement(HouseClass* pHouse,
		CellStruct& outAnchor, int& outGroundZone) noexcept;
	void NoteZoneBuildDirectivePlaced(HouseClass* pHouse, const BuildingTypeClass* pBldType, CellStruct cell) noexcept;
	void NoteZoneBuildDirectiveNoRoom(HouseClass* pHouse, const BuildingTypeClass* pBldType) noexcept;

	// Combat, economy, and engine event callbacks
	void OnTechnoKilled(TechnoClass* pVictim, TechnoClass* pKiller) noexcept;
	void OnTechnoDestroyed(TechnoClass* pVictim, TechnoClass* pKiller) noexcept;
	void OnBuildingDamaged(BuildingClass* pBld, TechnoClass* pAttacker, HouseClass* pAttackerHouse) noexcept;
	void OnBuildingCaptured(BuildingClass* pBld, HouseClass* pOldOwner, HouseClass* pNewOwner) noexcept;
	void OnBuildingInfiltrated(TechnoClass* pInfiltrator, BuildingClass* pBld) noexcept;
	void OnTechnoProduced(HouseClass* pHouse, TechnoClass* pTechno) noexcept;
	void OnHarvestIncome(HouseClass* pHouse, TechnoClass* pGatherer, TechnoClass* pDock, int money) noexcept;
	void OnMapReshroud(HouseClass* pHouse) noexcept;
	void OnRevealWarhead(HouseClass* pHouse, const CoordStruct& coords, int radius) noexcept;
	void OnSuperWeaponLaunched(SuperClass* pSuper, CellStruct cell) noexcept;
	void OnPathFailure(FootClass* pFoot, CellStruct from, CellStruct to, bool hierarchical) noexcept;
}

// Thin non-template execution wrappers implemented in NeuralAI.cpp so NeuralAIv2 reuses existing v1 muscles
namespace NeuralAIv1Muscles
{
	// Retained survival and memory-only cache refreshes
	void RefreshV2MemoryCaches(HouseClass* pHouse) noexcept;
	void RunSurvivalMicroAndWatchdogs(HouseClass* pHouse) noexcept;
	void RunTransportOperationsForV2(HouseClass* pHouse) noexcept;
	void UpdatePrimaryFactoriesForV2(HouseClass* pHouse, CellStruct frontTarget, CellStruct engCaptureGoal) noexcept;

	// Order and safe-route helpers
	bool IssueMoveOrder(FootClass* pFoot, AbstractClass* pDest, double keepWithinCells) noexcept;
	void OrderFootToAttackMove(FootClass* pFoot, AbstractClass* pDest) noexcept;
	void OrderFootAttack(FootClass* pFoot, AbstractClass* pTarget) noexcept;
	bool OrderFootToEnter(FootClass* pFoot, TechnoClass* pEnterTarget) noexcept;
	bool OrderInfantryGarrisonCaptureForV2(HouseClass* pHouse, InfantryClass* pInf, BuildingClass* pBld) noexcept;
	bool IsInfantryInActiveUrbanGarrisonForV2(HouseClass* pHouse, const InfantryClass* pInf) noexcept;
	void OrderAircraftAttack(AircraftClass* pAir, AbstractClass* pTarget) noexcept;
	bool PlanSafeGroundRoute(HouseClass* pHouse, FootClass* pLead, CellStruct goal,
		std::vector<CellStruct>& outWaypoints, int& outDanger, int& outStraightDanger) noexcept;
	CellClass* GetGroundRouteHopForV2(FootClass* pFoot, CellStruct goal, int hopSteps) noexcept;

	// Transport operation dispatch helpers
	bool RequestCommanderTransport(HouseClass* pHouse, FootClass* pFoot, CellStruct target,
		uint16_t taskId, uint8_t targetNode, uint8_t posture, DWORD targetUid) noexcept;
	bool RequestCommanderStrikeTransport(HouseClass* pHouse, FootClass* pFoot, CellStruct landing, CellStruct target,
		uint16_t taskId, uint8_t targetNode, uint8_t posture, DWORD targetUid) noexcept;
	CellStruct FindSafeLandingCell(HouseClass* pHouse, CellStruct nearCell, int targetZone, bool airborne) noexcept;
	bool CanHouseCarryNow(HouseClass* pHouse, const TechnoTypeClass* pType, CellStruct from, CellStruct to) noexcept;
	bool CanHouseCarryWithOwnedTransport(HouseClass* pHouse, const TechnoTypeClass* pType, CellStruct from, CellStruct to) noexcept;
	bool CanHouseReachGroundByTransportForV2(HouseClass* pHouse, CellStruct from, CellStruct to) noexcept;
	bool IsWaterOrAirPassengerTransportTypeForV2(const TechnoTypeClass* pType) noexcept;
	void NoteCommanderCrossingNeed(HouseClass* pHouse, CellStruct from, CellStruct to, int passSize) noexcept;
	void NoteCommanderWaterDemandForV2(HouseClass* pHouse, CellStruct from, CellStruct to, int passSize, int addWaitingSize) noexcept;
	void QueryWaterCrossingDemandForV2(HouseClass* pHouse, int& outWaitingTotalSize, int& outMaxWaitingUnitSize,
		int& outSurfaceDanger, int& outAirDanger, std::vector<const TechnoTypeClass*>& outNeedTypes,
		std::vector<int>& outMissingPrereqBldIndices) noexcept;
	int GetOpCrossingDangerPenaltyForV2(HouseClass* pHouse, const TechnoTypeClass* pType) noexcept;
	bool TryBookCommanderLandTaxi(HouseClass* pHouse, InfantryClass* pInf, CellStruct goalCell, int landZone, bool specialistEnter) noexcept;
	bool IsFootInLandTaxi(const HouseClass* pHouse, DWORD uid) noexcept;
	bool IsFootInTransportOp(const HouseClass* pHouse, DWORD uid) noexcept;
	void CollectActiveEngineerTargetClaimsForV2(const HouseClass* pHouse,
		std::vector<DWORD>& outBuildingUids, std::vector<CellStruct>& outDropCells) noexcept;
	int CountPendingCarryallDemand(HouseClass* pHouse) noexcept;
	bool HasNoManualTransportTags(const TechnoTypeClass* pType) noexcept;

	// Domain execution and production legality helpers
	int AirSortieDamageVs(AircraftClass* pAir, TechnoClass* pTarget) noexcept;
	int AirStrikeRiskAt(HouseClass* pHouse, CellStruct cell) noexcept;
	bool FlyAircraftHomeSafely(HouseClass* pHouse, AircraftClass* pAir) noexcept;
	void WaitOnAirPad(HouseClass* pHouse, AircraftClass* pAir) noexcept;
	bool AssignAirPatrolAround(HouseClass* pHouse, AircraftClass* pAir, CellStruct center) noexcept;
	CellClass* NearestReachableNavalCell(FootClass* pFoot, CellStruct target) noexcept;
	bool IsOutOfNavalReach(FootClass* pFoot, CellStruct target, int rangeLeptons) noexcept;
	bool IsBuildingInWaterForV2(const BuildingClass* pBld) noexcept;
	bool HasShoreFiringCellForV2(FootClass* pFoot, BuildingClass* pBld) noexcept;
	bool OrderShoreFireForV2(FootClass* pFoot, BuildingClass* pBld) noexcept;
	bool OrderWallBreach(FootClass* pFoot, CellStruct wallCell) noexcept;
	bool TryBreachWallAroundBuildingForV2(HouseClass* pHouse, const BuildingClass* pTarget, CellStruct& outWallCell) noexcept;
	bool AdvanceSpyInfiltration(HouseClass* pHouse, InfantryClass* pSpy, BuildingClass* pTarget) noexcept;
	bool IsTacitTrucePartnerForV2(HouseClass* pHouse, const HouseClass* pOther) noexcept;
	int GetCoalitionTargetHouseForV2(HouseClass* pHouse) noexcept;
	void NoteCoalitionWaveForV2(HouseClass* pHouse, int targetHouseIdx) noexcept;
	void FormatDiplomacyTelemetryForV2(const HouseClass* pHouse, char* coalitionBuf, size_t coalitionCap,
		char* truceBuf, size_t truceCap) noexcept;
	bool MaySuperweaponHitForV2(HouseClass* pHouse, CellStruct cell) noexcept;
	void SyncTeamBoardForV2(HouseClass* pHouse, CellStruct& outAllyHelpCell, CellStruct& outTeamTargetCell) noexcept;
	void PublishTeamExpansionSiteForV2(HouseClass* pHouse, CellStruct site) noexcept;
	BuildingClass* PickBridgeRepairHut(HouseClass* pHouse, int& outSpan) noexcept;
	BuildingClass* PickShortcutBridgeRepairHutForV2(HouseClass* pHouse, CellStruct engCell, int engZone, int& outSpan) noexcept;
	void NoteBridgeRepairWorker(HouseClass* pHouse, int spanIndex, TechnoClass* pWorker, bool dispatched) noexcept;
	bool IsPassageMouthCellForV2(CellStruct cell) noexcept;
	CellStruct PickBridgeDemolitionCell(HouseClass* pHouse, CellStruct nearCell, int maxDistCells) noexcept;
	bool PickBridgeDemolitionForUnitV2(HouseClass* pHouse, TechnoClass* pUnit, CellStruct& outCell, bool& outIsSeaLane) noexcept;
	bool QueryBridgeDemolitionTargetV2(HouseClass* pHouse, CellStruct& outDeckCell, BuildingClass*& outHut,
		bool& outIsLowBridge, bool& outIsSeaLane, bool& outIsAmbushOrMoat, int& outSpan) noexcept;
	bool CanUnitDemolishBridgeV2(TechnoClass* pUnit, BuildingClass* pHut, bool isLowBridge,
		bool& outUseHutC4, bool& outUseFakeEngHut) noexcept;
	int GetBridgeDemolitionFleetZoneV2(HouseClass* pHouse) noexcept;
	void NoteBridgeDemolitionOrderedV2(HouseClass* pHouse, int spanIndex) noexcept;
	void ExpandDestroyableLowBridgeZonesForV2(HouseClass* pHouse,
		std::vector<int>& inOutEnemyNavalZones, std::vector<std::pair<int, int>>& inOutMinBldDistByZone) noexcept;
	CellStruct ScoutStandoffCell(HouseClass* pHouse, CellStruct target, CellStruct home) noexcept;
	void SendScoutHome(HouseClass* pHouse, FootClass* pFoot) noexcept;
	void NoteRemnantLeadsForV2(HouseClass* pHouse) noexcept;
	std::vector<CellStruct> FindRemnantSearchCellsForV2(HouseClass* pHouse, size_t maxCells) noexcept;
	void NoteRemnantSearcherForV2(HouseClass* pHouse, const FootClass* pFoot, CellStruct place) noexcept;
	bool CanBuildUnderHumanRules(HouseClass* pHouse, TechnoTypeClass* pType) noexcept;
	void UpdateUnitTierCapForV2(HouseClass* pHouse) noexcept;
	bool IsUnitTierAllowedForV2(HouseClass* pHouse, TechnoTypeClass* pType) noexcept;
	bool HasBuildableWaterNearBase(HouseClass* pHouse) noexcept;
	CellStruct FindNearestCoastalBeachheadAnchorForV2(HouseClass* pHouse) noexcept;
	bool IsUsefulWaterCellForV2(CellStruct cell) noexcept;
	bool CanPlaceNavalBuildingNow(HouseClass* pHouse, BuildingTypeClass* pBld) noexcept;
	CellStruct GetPlannedNavalBuildCellForV2(HouseClass* pHouse, BuildingTypeClass* pBld) noexcept;
	bool IsCaptureSiteWaitingForV2(HouseClass* pHouse) noexcept;
	bool IsProductionBanned(HouseClass* pHouse, int banQueue, int typeIdx) noexcept;
	void BanProductionType(HouseClass* pHouse, int banQueue, TechnoTypeClass* pType, int banFrames, const char* reason) noexcept;
	void WatchUndeliveredPick(HouseClass* pHouse, TechnoTypeClass* pType, int factories) noexcept;
	int GetFactoryCategoryCap(HouseClass* pHouse, int category) noexcept;
	bool SellFactoriesOverDifficultyCap(HouseClass* pHouse) noexcept;
	int GetCounterBonusForV2(HouseClass* pHouse, const TechnoTypeClass* pType, bool& outUnderAttack) noexcept;
	bool IsCellWatchedByKnownCloakDetectorForV2(HouseClass* pHouse, CellStruct cell, int marginCells) noexcept;
	int CountKnownCloakDetectorsNearForV2(HouseClass* pHouse, CellStruct cell, int radiusCells) noexcept;
}
