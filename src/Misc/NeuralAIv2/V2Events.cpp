#include "V2Events.h"
#include "V2SpatialGraph.h"
#include "V2ForceSummary.h"

#include <BuildingClass.h>
#include <BuildingTypeClass.h>
#include <HouseClass.h>
#include <InfantryClass.h>
#include <InfantryTypeClass.h>
#include <SuperClass.h>
#include <SuperWeaponTypeClass.h>
#include <TechnoClass.h>
#include <UnitClass.h>
#include <UnitTypeClass.h>
#include <Unsorted.h>
#include <Ext/BuildingType/Body.h>

#include <algorithm>
#include <array>

namespace NeuralAIv2
{
	namespace
	{
		std::array<NeuralTacticalEventRing, MAX_HOUSES> HouseEventRings {};

		inline int32_t ClampHouseIdx(const HouseClass* pHouse) noexcept
		{
			if (!pHouse)
				return -1;

			if (pHouse->ArrayIndex < 0 || pHouse->ArrayIndex >= static_cast<int>(MAX_HOUSES))
				return -1;

			return pHouse->ArrayIndex;
		}

		int32_t CoalesceWindowFor(uint8_t kind) noexcept
		{
			switch (static_cast<NeuralTacticalEventKind>(kind))
			{
			case NeuralTacticalEventKind::BaseRaided:
				return 240;
			case NeuralTacticalEventKind::PathBlocked:
				return 450;
			case NeuralTacticalEventKind::BridgeStateChanged:
				return 180;
			case NeuralTacticalEventKind::KeyBuildingLostOrTaken:
				return 90;
			default:
				return 0;
			}
		}

		bool IsKeyBuildingType(const BuildingTypeClass* pType) noexcept
		{
			if (!pType)
				return false;

			return pType->ConstructionYard || pType->Factory != AbstractType::None
				|| pType->TechLevel >= 6 || pType->SuperWeapon != -1
				|| pType->ProduceCashAmount > 0 || pType->ProduceCashStartup > 0;
		}
	}

	void ResetAllEventRings() noexcept
	{
		for (auto& ring : HouseEventRings)
			ring.Reset();
	}

	const NeuralTacticalEventRing& GetEventRing(const HouseClass* pHouse) noexcept
	{
		const int32_t hIdx = ClampHouseIdx(pHouse);
		return HouseEventRings[static_cast<size_t>(hIdx >= 0 ? hIdx : 0)];
	}

	void RecordTacticalEvent(const HouseClass* pHouse, const NeuralTacticalEvent& ev, CellStruct eventCell) noexcept
	{
		const int32_t hIdx = ClampHouseIdx(pHouse);

		if (hIdx < 0 || ev.EventKind == static_cast<uint8_t>(NeuralTacticalEventKind::None))
			return;

		auto& ring = HouseEventRings[static_cast<size_t>(hIdx)];
		NeuralTacticalEvent copy = ev;

		if (copy.Frame == 0u)
			copy.Frame = static_cast<uint32_t>(std::max<int32_t>(0, Unsorted::CurrentFrame));

		const auto& graph = GetSpatialGraph(pHouse);

		if (eventCell == CellStruct::Empty && copy.NodeIndex < graph.NodeCount)
			eventCell = CellStruct { graph.NodeMeta[copy.NodeIndex].CellX, graph.NodeMeta[copy.NodeIndex].CellY };
		else if (copy.NodeIndex == INVALID_NODE && eventCell != CellStruct::Empty)
			copy.NodeIndex = FindNearestSpatialNode(graph, eventCell);

		// Anti-spam coalescing across the 3 most recent entries
		const int32_t window = CoalesceWindowFor(copy.EventKind);
		const uint32_t inspect = std::min<uint32_t>(ring.Count, 3u);

		for (uint32_t k = 0u; k < inspect; ++k)
		{
			const uint32_t slot = (ring.Head + NeuralTacticalEventRing::Capacity - 1u - k) & (NeuralTacticalEventRing::Capacity - 1u);
			auto& prev = ring.Entries[slot];
			const bool sameTask = copy.TaskId != V2TaskNone && prev.TaskId == copy.TaskId && prev.EventKind == copy.EventKind;
			const bool samePassive = window > 0 && copy.TaskId == V2TaskNone && prev.TaskId == V2TaskNone
				&& prev.EventKind == copy.EventKind && prev.NodeIndex == copy.NodeIndex
				&& copy.Frame >= prev.Frame && static_cast<int32_t>(copy.Frame - prev.Frame) <= window;

			if (sameTask || samePassive)
			{
				prev.Frame = copy.Frame;
				prev.ValueCommitted = std::max(prev.ValueCommitted, copy.ValueCommitted);
				prev.ValueKilled += copy.ValueKilled;
				prev.ValueLost += copy.ValueLost;
				prev.OutcomeFlags |= copy.OutcomeFlags;

				if (eventCell != CellStruct::Empty)
					ring.EventCells[slot] = eventCell;

				return;
			}
		}

		ring.Entries[ring.Head] = copy;
		ring.EventCells[ring.Head] = eventCell;
		ring.Head = (ring.Head + 1u) & (NeuralTacticalEventRing::Capacity - 1u);

		if (ring.Count < NeuralTacticalEventRing::Capacity)
			ring.Count++;
	}

	void RemapEventRingNodes(const HouseClass* pHouse, const V2SpatialGraph& graph) noexcept
	{
		const int32_t hIdx = ClampHouseIdx(pHouse);

		if (hIdx < 0 || graph.NodeCount == 0u)
			return;

		auto& ring = HouseEventRings[static_cast<size_t>(hIdx)];

		for (uint32_t i = 0u; i < ring.Count; ++i)
		{
			const uint32_t slot = (ring.Head + NeuralTacticalEventRing::Capacity - 1u - i) & (NeuralTacticalEventRing::Capacity - 1u);

			if (ring.EventCells[slot] != CellStruct::Empty)
				ring.Entries[slot].NodeIndex = FindNearestSpatialNode(graph, ring.EventCells[slot]);
		}
	}

	void OnEventTechnoDestroyed(TechnoClass* pVictim, TechnoClass* pKiller) noexcept
	{
		if (!pVictim || !pVictim->Owner)
			return;

		const auto* pVictimType = pVictim->GetTechnoType();

		if (!pVictimType)
			return;

		const HouseClass* pVictimHouse = pVictim->Owner;
		const HouseClass* pKillerHouse = (pKiller && pKiller->Owner) ? pKiller->Owner : nullptr;
		const CellStruct at = pVictim->GetMapCoords();
		const int32_t cost = std::max<int32_t>(0, pVictimType->Cost);
		const uint32_t now = static_cast<uint32_t>(std::max<int32_t>(0, Unsorted::CurrentFrame));

		// Victim-side event (always fog-fair for own losses)
		if (pVictimHouse && !pVictimHouse->IsNeutral())
		{
			const bool isHostileKiller = pKillerHouse && pKillerHouse != pVictimHouse && !pVictimHouse->IsAlliedWith(pKillerHouse);
			const bool isBld = (pVictim->WhatAmI() == AbstractType::Building);
			const bool isHarv = (pVictim->WhatAmI() == AbstractType::Unit)
				&& (static_cast<const UnitTypeClass*>(pVictimType)->Harvester || pVictimType->ResourceGatherer);
			const bool isLoadedTransport = pVictim->Passengers.NumPassengers > 0;
			const bool hiddenKiller = pKiller && (pKiller->CloakState != CloakState::Uncloaked || pKiller->Disguised
				|| !IsCellKnownToV2(pVictimHouse, pKiller->GetMapCoords()));

			if (isHostileKiller && pKiller)
				NoteSpatialEnemyAirAttacker(pVictimHouse, pKiller, at);

			if (isBld && IsKeyBuildingType(static_cast<const BuildingTypeClass*>(pVictimType)))
			{
				NeuralTacticalEvent ev {};
				ev.Frame = now;
				ev.EventKind = static_cast<uint8_t>(NeuralTacticalEventKind::KeyBuildingLostOrTaken);
				ev.NodeIndex = INVALID_NODE;
				ev.TargetOwner = isHostileKiller ? static_cast<int8_t>(ClampHouseIdx(pKillerHouse)) : static_cast<int8_t>(-1);
				ev.PrimaryRole = INVALID_ROLE;
				ev.ValueLost = cost;
				ev.OutcomeFlags = static_cast<uint16_t>(OutcomeFailed | OutcomeEnemyInitiated
					| (hiddenKiller ? OutcomeStoppedByStealth : 0u));
				RecordTacticalEvent(pVictimHouse, ev, at);
				NoteSpatialBaseRaided(pVictimHouse, at, false);
			}
			else if (isBld || isHarv || isLoadedTransport)
			{
				NeuralTacticalEvent ev {};
				ev.Frame = now;
				ev.EventKind = static_cast<uint8_t>(NeuralTacticalEventKind::BaseRaided);
				ev.NodeIndex = INVALID_NODE;
				ev.TargetOwner = isHostileKiller ? static_cast<int8_t>(ClampHouseIdx(pKillerHouse)) : static_cast<int8_t>(-1);
				ev.PrimaryRole = static_cast<uint8_t>(GetCachedRoleId(pVictimType));
				ev.ValueLost = cost;
				ev.OutcomeFlags = static_cast<uint16_t>(OutcomeEnemyInitiated
					| (hiddenKiller ? OutcomeStoppedByStealth : 0u)
					| (isLoadedTransport ? OutcomeTransportLost : 0u));
				RecordTacticalEvent(pVictimHouse, ev, at);
				NoteSpatialBaseRaided(pVictimHouse, at, isHarv);
			}
		}

		// Killer-side event for enemy key buildings destroyed in sight
		if (pKillerHouse && pKillerHouse != pVictimHouse && !pKillerHouse->IsAlliedWith(pVictimHouse)
			&& !pVictimHouse->IsNeutral() && pVictim->WhatAmI() == AbstractType::Building
			&& IsKeyBuildingType(static_cast<const BuildingTypeClass*>(pVictimType)))
		{
			NeuralTacticalEvent ev {};
			ev.Frame = now;
			ev.EventKind = static_cast<uint8_t>(NeuralTacticalEventKind::KeyBuildingLostOrTaken);
			ev.NodeIndex = INVALID_NODE;
			ev.TargetOwner = static_cast<int8_t>(ClampHouseIdx(pVictimHouse));
			ev.PrimaryRole = pKiller && pKiller->GetTechnoType()
				? static_cast<uint8_t>(GetCachedRoleId(pKiller->GetTechnoType()))
				: INVALID_ROLE;
			ev.ValueKilled = cost;
			ev.OutcomeFlags = OutcomeSuccess;
			RecordTacticalEvent(pKillerHouse, ev, at);
		}
	}

	void OnEventBuildingDamaged(BuildingClass* pBld, TechnoClass* pAttacker, HouseClass* pAttackerHouse) noexcept
	{
		if (!pBld || !pBld->Owner || !pBld->Type || pBld->Type->Wall || pBld->Type->Strength <= 0)
			return;

		const HouseClass* pOwner = pBld->Owner;

		if (pOwner->IsNeutral())
			return;

		const bool isHostileHit = (pAttacker && pAttacker->Owner && pAttacker->Owner != pOwner && !pOwner->IsAlliedWith(pAttacker->Owner))
			|| (pAttackerHouse && pAttackerHouse != pOwner && !pOwner->IsAlliedWith(pAttackerHouse));

		if (isHostileHit)
		{
			NoteSpatialBaseRaided(pOwner, pBld->GetMapCoords(), false);

			if (pAttacker)
				NoteSpatialEnemyAirAttacker(pOwner, pAttacker, pBld->GetMapCoords());
		}

		// Only record full tactical raid event for significant base-raid damage (below 60% health)
		if (pBld->Health * 100 >= pBld->Type->Strength * 60)
			return;

		const CellStruct at = pBld->GetMapCoords();
		const bool knownAttacker = pAttacker && pAttacker->Owner && IsCellKnownToV2(pOwner, pAttacker->GetMapCoords());
		const int8_t attackerIdx = knownAttacker
			? static_cast<int8_t>(ClampHouseIdx(pAttacker->Owner))
			: (pAttackerHouse ? static_cast<int8_t>(ClampHouseIdx(pAttackerHouse)) : static_cast<int8_t>(-1));

		NeuralTacticalEvent ev {};
		ev.Frame = static_cast<uint32_t>(std::max<int32_t>(0, Unsorted::CurrentFrame));
		ev.EventKind = static_cast<uint8_t>(NeuralTacticalEventKind::BaseRaided);
		ev.NodeIndex = INVALID_NODE;
		ev.TargetOwner = attackerIdx;
		ev.PrimaryRole = INVALID_ROLE;
		ev.OutcomeFlags = OutcomeEnemyInitiated;
		RecordTacticalEvent(pOwner, ev, at);

		if (!isHostileHit)
			NoteSpatialBaseRaided(pOwner, at, false);
	}

	void OnEventBuildingCaptured(BuildingClass* pBld, HouseClass* pOldOwner, HouseClass* pNewOwner) noexcept
	{
		if (!pBld || !pBld->Type || !pNewOwner || pNewOwner == pOldOwner)
			return;

		const CellStruct at = pBld->GetMapCoords();
		const uint32_t now = static_cast<uint32_t>(std::max<int32_t>(0, Unsorted::CurrentFrame));
		const int32_t worth = std::max<int32_t>(500, pBld->Type->Cost);

		NeuralTacticalEvent gainEv {};
		gainEv.Frame = now;
		gainEv.EventKind = static_cast<uint8_t>(NeuralTacticalEventKind::SpecOpsOutcome);
		gainEv.NodeIndex = INVALID_NODE;
		gainEv.TargetOwner = (pOldOwner && !pOldOwner->IsNeutral()) ? static_cast<int8_t>(ClampHouseIdx(pOldOwner)) : static_cast<int8_t>(-1);
		gainEv.PrimaryRole = static_cast<uint8_t>(V2RoleId::SpecOpsEngSpy);
		gainEv.ValueKilled = worth;
		gainEv.OutcomeFlags = OutcomeSuccess;
		RecordTacticalEvent(pNewOwner, gainEv, at);

		if (pOldOwner && !pOldOwner->IsNeutral() && !pOldOwner->IsAlliedWith(pNewOwner))
		{
			NeuralTacticalEvent lossEv {};
			lossEv.Frame = now;
			lossEv.EventKind = static_cast<uint8_t>(NeuralTacticalEventKind::KeyBuildingLostOrTaken);
			lossEv.NodeIndex = INVALID_NODE;
			lossEv.TargetOwner = static_cast<int8_t>(ClampHouseIdx(pNewOwner));
			lossEv.PrimaryRole = INVALID_ROLE;
			lossEv.ValueLost = worth;
			lossEv.OutcomeFlags = static_cast<uint16_t>(OutcomeFailed | OutcomeEnemyInitiated);
			RecordTacticalEvent(pOldOwner, lossEv, at);
			NoteSpatialBaseRaided(pOldOwner, at, false);
		}
	}

	void OnEventBuildingInfiltrated(TechnoClass* pInfiltrator, BuildingClass* pBld) noexcept
	{
		if (!pInfiltrator || !pInfiltrator->Owner || !pBld || !pBld->Type || !pBld->Owner)
			return;

		const HouseClass* pSpyHouse = pInfiltrator->Owner;
		const HouseClass* pVictimHouse = pBld->Owner;

		if (pSpyHouse == pVictimHouse || pSpyHouse->IsAlliedWith(pVictimHouse) || pVictimHouse->IsNeutral())
			return;

		const CellStruct at = pBld->GetMapCoords();
		const auto* pBldExt = BuildingTypeExt::TryFetch(pBld->Type);
		const int32_t worth = (pBldExt && pBldExt->SpyEffect_AIWorth >= 0)
			? std::clamp(pBldExt->SpyEffect_AIWorth * 7, 350, 1300)
			: 850;

		NeuralTacticalEvent ev {};
		ev.Frame = static_cast<uint32_t>(std::max<int32_t>(0, Unsorted::CurrentFrame));
		ev.EventKind = static_cast<uint8_t>(NeuralTacticalEventKind::SpecOpsOutcome);
		ev.NodeIndex = INVALID_NODE;
		ev.TargetOwner = static_cast<int8_t>(ClampHouseIdx(pVictimHouse));
		ev.PrimaryRole = static_cast<uint8_t>(V2RoleId::SpecOpsEngSpy);
		ev.ValueKilled = worth;
		ev.OutcomeFlags = OutcomeSuccess;
		RecordTacticalEvent(pSpyHouse, ev, at);
	}

	void OnEventSuperWeaponLaunched(SuperClass* pSuper, CellStruct cell) noexcept
	{
		if (!pSuper || !pSuper->Owner || !pSuper->Type || cell == CellStruct::Empty)
			return;

		const HouseClass* pLauncher = pSuper->Owner;
		const uint32_t now = static_cast<uint32_t>(std::max<int32_t>(0, Unsorted::CurrentFrame));

		NeuralTacticalEvent ownEv {};
		ownEv.Frame = now;
		ownEv.EventKind = static_cast<uint8_t>(NeuralTacticalEventKind::SuperweaponImpact);
		ownEv.NodeIndex = INVALID_NODE;
		ownEv.TargetOwner = -1;
		ownEv.PrimaryRole = INVALID_ROLE;
		ownEv.OutcomeFlags = OutcomeSuccess;
		RecordTacticalEvent(pLauncher, ownEv, cell);

		// Fog-fair enemy notification only if target cell is known or hits near own assets
		for (const auto* pOther : HouseClass::Array)
		{
			if (!pOther || pOther == pLauncher || pOther->IsAlliedWith(pLauncher) || pOther->IsNeutral() || pOther->Defeated)
				continue;

			bool nearOwn = IsCellKnownToV2(pOther, cell);

			if (!nearOwn)
			{
				for (const auto* pBld : pOther->Buildings)
				{
					if (pBld && pBld->IsAlive && !pBld->InLimbo)
					{
						const CellStruct bc = pBld->GetMapCoords();
						const int32_t dx = static_cast<int32_t>(bc.X) - static_cast<int32_t>(cell.X);
						const int32_t dy = static_cast<int32_t>(bc.Y) - static_cast<int32_t>(cell.Y);

						if (dx * dx + dy * dy <= 256)
						{
							nearOwn = true;
							break;
						}
					}
				}
			}

			if (!nearOwn)
				continue;

			NeuralTacticalEvent hitEv {};
			hitEv.Frame = now;
			hitEv.EventKind = static_cast<uint8_t>(NeuralTacticalEventKind::SuperweaponImpact);
			hitEv.NodeIndex = INVALID_NODE;
			hitEv.TargetOwner = static_cast<int8_t>(ClampHouseIdx(pLauncher));
			hitEv.PrimaryRole = INVALID_ROLE;
			hitEv.OutcomeFlags = OutcomeEnemyInitiated;
			RecordTacticalEvent(pOther, hitEv, cell);
		}
	}

	void OnEventPathBlocked(const HouseClass* pHouse, CellStruct to) noexcept
	{
		if (!pHouse || to == CellStruct::Empty)
			return;

		NeuralTacticalEvent ev {};
		ev.Frame = static_cast<uint32_t>(std::max<int32_t>(0, Unsorted::CurrentFrame));
		ev.EventKind = static_cast<uint8_t>(NeuralTacticalEventKind::PathBlocked);
		ev.NodeIndex = INVALID_NODE;
		ev.TargetOwner = -1;
		ev.PrimaryRole = INVALID_ROLE;
		ev.OutcomeFlags = OutcomeAbortedPath;
		RecordTacticalEvent(pHouse, ev, to);
	}
}
