#pragma once

#include "V2ForceSummary.h"
#include "V2SpatialGraph.h"
#include "V2TaskManager.h"
#include "V2Types.h"

#include <cstdint>

class BuildingClass;
class FootClass;
class HouseClass;
class SuperClass;
class TechnoClass;

namespace NeuralAIv2
{
	struct V2TacticalLegalityMasks
	{
		uint16_t LegalPrimitiveMask { 1u };
		uint32_t LegalNodeMaskByPrim[NUM_PRIMITIVES] {};
		uint16_t RoleHasEligibleUnitMask { 0u };
		uint16_t RoleHasPreemptableMask { 0u };
		uint16_t RoleHasRetreatEligibleMask { 0u };
		bool HasReadySuperweapon { false };
		bool HasAnyTransport { false };
		bool HasOwnMcvOrDeployer { false };
		bool HasArmedSpecOps { false };
	};

	// Computes deterministic primitive and per-primitive node masks from fog-fair spatial and force state
	void BuildTacticalLegalityMasks(const HouseClass* pHouse, const V2SpatialGraph& graph,
		const V2OwnForceSummary& force, V2TacticalLegalityMasks& outMasks) noexcept;

	// Computes conditional legality masks for sub-heads once primitive and target node are selected
	uint16_t ComputeLegalRoleMask(const HouseClass* pHouse, const V2SpatialGraph& graph,
		const V2OwnForceSummary& force, const V2TacticalLegalityMasks& baseMasks,
		V2PrimitiveId primitive, uint8_t targetNodeId) noexcept;
	uint8_t ComputeLegalForceFracMask(V2PrimitiveId primitive, uint16_t roleMask) noexcept;
	uint8_t ComputeLegalPostureMask(const HouseClass* pHouse, const V2SpatialGraph& graph,
		V2PrimitiveId primitive, uint8_t targetNodeId) noexcept;
	bool PrimitiveRequiresUnits(V2PrimitiveId primitive) noexcept;

	// Spawns and dispatches a tactical task from the decoded neural action (returns 0 on NoOp or no-dispatch)
	uint16_t ExecuteTacticalAction(HouseClass* pHouse, const V2SpatialGraph& graph,
		const V2OwnForceSummary& force, V2TacticalAction& inOutAction) noexcept;

	// Advances all active tactical task state machines, updates spatial presence, and emits completion events
	void TickAllActiveTasks(HouseClass* pHouse, const V2SpatialGraph& graph) noexcept;
	void ResetPrimitivesSuperweaponState() noexcept;

	// Internal combat and engine event notifications called from V2Lifecycle fan-out
	void NotifyPrimitivesTechnoKilled(TechnoClass* pVictim, TechnoClass* pKiller) noexcept;
	void NotifyPrimitivesTechnoDestroyed(TechnoClass* pVictim, TechnoClass* pKiller) noexcept;
	void NotifyPrimitivesBuildingDamaged(BuildingClass* pBld, TechnoClass* pAttacker, HouseClass* pAttackerHouse) noexcept;
	void NotifyPrimitivesBuildingCaptured(BuildingClass* pBld, HouseClass* pOldOwner, HouseClass* pNewOwner) noexcept;
	void NotifyPrimitivesBuildingInfiltrated(TechnoClass* pInfiltrator, BuildingClass* pBld) noexcept;
	void NotifyPrimitivesSuperWeaponLaunched(SuperClass* pSuper, CellStruct cell) noexcept;
	void NotifyPrimitivesPathFailure(FootClass* pFoot, CellStruct from, CellStruct to, bool hierarchical) noexcept;
}
