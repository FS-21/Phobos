#include "V2Lifecycle.h"

#include <BuildingClass.h>
#include <HouseClass.h>
#include <InfantryClass.h>
#include <TechnoClass.h>
#include <UnitClass.h>

#include <Utilities/Macro.h>

namespace
{
	long V2HarvesterUnloadBalanceBefore = 0;
	long V2SlaveUnloadBalanceBefore = 0;
}

// Run frame-1 mini-scenario spawner before houses execute their first AI tick
DEFINE_HOOK(0x55B4E1, LogicClass_Update_BeforeAll_NeuralAIv2, 0x5)
{
	NeuralAIv2::OnLogicFrameBeforeUpdate();

	return 0;
}

// Post-logic-frame hook for optional const Human Match Recorder and non-headless v2 tracking
DEFINE_HOOK(0x55B6B3, LogicClass_AI_After_NeuralAIv2, 0x5)
{
	NeuralAIv2::OnLogicFrameTick();

	return 0;
}

// Forward combat kills and destructions into v2 event rings, task credit, and rollout FATE tracking
DEFINE_HOOK(0x702E4E, TechnoClass_RegisterDestruction_NeuralAIv2, 0x6)
{
	GET(TechnoClass*, pKiller, EDI);
	GET(TechnoClass*, pVictim, ECX);

	if (pKiller && pVictim)
		NeuralAIv2::OnTechnoKilled(pVictim, pKiller);

	if (pVictim)
		NeuralAIv2::OnTechnoDestroyed(pVictim, pKiller);

	return 0;
}

// Forward spy building infiltrations into v2 SpecOps outcome tracking
DEFINE_HOOK(0x51A002, InfantryClass_UpdatePosition_InfiltrateBuilding_NeuralAIv2, 0x6)
{
	GET(InfantryClass*, pThis, ESI);
	GET(BuildingClass*, pBuilding, EDI);

	if (pThis && pBuilding)
		NeuralAIv2::OnBuildingInfiltrated(pThis, pBuilding);

	return 0;
}

// Forward completed unit and building production for rollout FATE records and history tokens
DEFINE_HOOK(0x4FB6B0, HouseClass_JustBuilt_NeuralAIv2, 0x5)
{
	GET(HouseClass* const, pThis, ECX);
	GET_STACK(TechnoClass*, pTechno, 0x4);

	if (pThis && pTechno)
		NeuralAIv2::OnTechnoProduced(pThis, pTechno);

	return 0;
}

// Capture harvester unload balance delta for v2 dense economy reward telemetry
DEFINE_HOOK(0x73E3DB, UnitClass_Mission_Unload_NoteBalanceBefore_NeuralAIv2, 0x6)
{
	GET(HouseClass* const, pHouse, EBX);

	if (pHouse)
		V2HarvesterUnloadBalanceBefore = pHouse->Available_Money();

	return 0;
}

DEFINE_HOOK(0x73E4D0, UnitClass_Mission_Unload_CheckBalanceAfter_NeuralAIv2, 0xA)
{
	GET(UnitClass* const, pThis, ESI);
	GET(HouseClass* const, pHouse, EBX);
	GET(BuildingClass* const, pDock, EDI);

	if (pHouse)
	{
		const int money = pHouse->Available_Money() - V2HarvesterUnloadBalanceBefore;
		NeuralAIv2::OnHarvestIncome(pHouse, pThis, pDock, money);
	}

	return 0;
}

// Capture slave miner unload balance delta for v2 dense economy reward telemetry
DEFINE_HOOK(0x522D50, InfantryClass_SlaveGiveMoney_RecordBalanceBefore_NeuralAIv2, 0x5)
{
	GET_STACK(TechnoClass* const, pSlaveMiner, 0x4);

	if (pSlaveMiner && pSlaveMiner->Owner)
		V2SlaveUnloadBalanceBefore = pSlaveMiner->Owner->Available_Money();

	return 0;
}

DEFINE_HOOK(0x522E4F, InfantryClass_SlaveGiveMoney_CheckBalanceAfter_NeuralAIv2, 0x6)
{
	GET_STACK(TechnoClass* const, pSlaveMiner, STACK_OFFSET(0x18, 0x4));

	if (pSlaveMiner && pSlaveMiner->Owner)
	{
		const int money = pSlaveMiner->Owner->Available_Money() - V2SlaveUnloadBalanceBefore;
		NeuralAIv2::OnHarvestIncome(pSlaveMiner->Owner, pSlaveMiner, nullptr, money);
	}

	return 0;
}
