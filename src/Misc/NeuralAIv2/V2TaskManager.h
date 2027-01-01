#pragma once

#include "V2Bridge.h"
#include "V2Types.h"

#include <array>
#include <cstdint>
#include <vector>

class BuildingTypeClass;
class FootClass;
class HouseClass;
class TechnoClass;
class TechnoTypeClass;

namespace NeuralAIv2
{
	struct V2HouseRuntimeState
	{
		bool CommanderEnabled { false };
		uint8_t PolicySlot { 0u };
		uint16_t NextTaskId { 1u };
		V2HouseLeaseTable Leases {};
		std::vector<V2TacticalTask> ActiveTasks;
		std::array<ZoneBuildDirective, V2ZoneBuildDirectiveCapacity> BuildDirectives {};
		uint32_t AuditDivertedUnits { 0u };
		uint32_t AuditArchiveFixes { 0u };
		CellStruct IncomingHostileSwCell { CellStruct::Empty };
		int32_t IncomingHostileSwFrame { -100000 };
		int32_t LastNomadPackFrame { -100000 };
		int32_t LastRemnantSweepFrame { -100000 };
		int32_t LastKnownHostileBldFrame { -1 };
		int32_t LastKnownHostileAnyFrame { -1 };
		int32_t HelplessSinceFrame { -1 };
		int32_t LastUrbanTopupFrame { -100000 };
		int32_t LastOrphanTransSweepFrame { -100000 };
		int32_t LastHelplessCheckFrame { -100000 };
		int32_t LastArmySurgeFrame { -100000 };
		int32_t LastNavalSurgeFrame { -100000 };
		int32_t LastHarvSnipeFrame { -100000 };
		int32_t LastBridgeDemoFrame { -100000 };
		int32_t LastSubRaidFrame { -100000 };
		int32_t LastCrateSweepFrame { -100000 };
		int32_t LastImmuneClearFrame { -100000 };
		int32_t McvTransportWaitStartFrame { -1 };
		int32_t McvTransportWaitCooldownUntilFrame { -1 };
		int32_t McvFerrySaveStartFrame { -1 };
	};

	// Reset and house configuration hooks invoked by lifecycle and commander
	void ResetAllTaskStates(int32_t matchSerial) noexcept;
	void SetHouseCommanderConfig(int houseIndex, bool enabled, uint8_t policySlot) noexcept;
	void SetPolicyBrainLoaded(uint8_t policySlot, bool loaded) noexcept;
	uint8_t GetTaskHousePolicySlot(const HouseClass* pHouse) noexcept;
	V2HouseRuntimeState* GetHouseTaskState(const HouseClass* pHouse) noexcept;
	const V2HouseRuntimeState* GetHouseTaskStateConst(const HouseClass* pHouse) noexcept;

	// Factory-exit lock and ArchiveTarget anti-rubber-band invariant
	bool IsFootLeavingFactory(const FootClass* pFoot) noexcept;
	void V2SyncArchiveTarget(FootClass* pFoot, CellStruct anchorCell) noexcept;

	// Task and unit lease lifecycle
	uint16_t AllocateTaskId(V2HouseRuntimeState& state) noexcept;
	V2TacticalTask* FindActiveTask(V2HouseRuntimeState& state, uint16_t taskId) noexcept;
	const V2TacticalTask* FindActiveTaskConst(const V2HouseRuntimeState& state, uint16_t taskId) noexcept;
	V2TaskLease* FindUnitLease(V2HouseRuntimeState& state, DWORD uid) noexcept;
	const V2TaskLease* FindUnitLeaseConst(const V2HouseRuntimeState& state, DWORD uid) noexcept;

	bool MayIssueV2Order(const HouseClass* pHouse, const FootClass* pFoot, V2OrderKind kind,
		uint16_t callerTaskId = V2TaskNone) noexcept;
	bool AttachUnitToTask(HouseClass* pHouse, V2TacticalTask& task, FootClass* pFoot,
		V2TaskPriority priority, V2LeaseMode mode, uint8_t roleId, int32_t commitValue,
		DWORD targetObjectUid = 0u) noexcept;
	bool AttachPackingBuildingToTask(HouseClass* pHouse, V2TacticalTask& task, BuildingClass* pBld,
		V2TaskPriority priority, CellStruct goalCell) noexcept;
	void DetachUnitFromTask(HouseClass* pHouse, DWORD uid, uint16_t expectedTaskId = V2TaskNone) noexcept;
	void ReleaseAllTaskMembers(HouseClass* pHouse, V2TacticalTask& task) noexcept;
	void SetUnitLeaseMode(HouseClass* pHouse, DWORD uid, V2LeaseMode mode, V2TaskPriority priority,
		CellStruct goalCell = CellStruct::Empty) noexcept;
	void SetUnitLeaseRouteHop(HouseClass* pHouse, DWORD uid, CellStruct hopCell) noexcept;
	void MarkUnitRepairDetour(HouseClass* pHouse, DWORD uid, bool inDetour = true) noexcept;
	int GetTaskMemberCount(const HouseClass* pHouse, uint16_t taskId) noexcept;

	// Deploy/undeploy UniqueID successor reconciliation and end-of-tick audit
	void ReconcileDeploySuccessors(HouseClass* pHouse) noexcept;
	void AuditEndOfTickLeases(HouseClass* pHouse) noexcept;

	// Structured ZoneBuildDirective management replacing legacy placement globals
	void SetZoneBuildDirective(HouseClass* pHouse, const ZoneBuildDirective& directive) noexcept;
	void ClearBuildDirectivesForTask(HouseClass* pHouse, uint16_t taskId, bool preserveEstablishedHub) noexcept;
	void PruneExpiredBuildDirectives(HouseClass* pHouse) noexcept;
	bool HasActiveBuildDirectiveForNode(const HouseClass* pHouse, uint8_t nodeId, V2BuildDirectiveKind& outKind) noexcept;
	bool HasAnyActiveBuildDirective(const HouseClass* pHouse) noexcept;
	int CountActiveBuildDirectives(const HouseClass* pHouse) noexcept;
	bool BuildingMatchesZoneDirective(const HouseClass* pHouse, const BuildingTypeClass* pBldType) noexcept;
}
