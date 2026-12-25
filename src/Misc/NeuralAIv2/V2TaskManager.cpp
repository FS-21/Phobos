#include "V2TaskManager.h"
#include "V2Lifecycle.h"

#include <Misc/NeuralAI/NeuralAI.h>

#include <BuildingClass.h>
#include <BuildingTypeClass.h>
#include <CellClass.h>
#include <FootClass.h>
#include <HouseClass.h>
#include <MapClass.h>
#include <TechnoClass.h>
#include <TechnoTypeClass.h>
#include <UnitClass.h>
#include <UnitTypeClass.h>
#include <Unsorted.h>
#include <Ext/BuildingType/Body.h>
#include <Utilities/Debug.h>

#include <algorithm>
#include <cstdlib>

namespace NeuralAIv2
{
	namespace
	{
		std::array<V2HouseRuntimeState, V2MaxHouses> HouseStates {};
		std::array<bool, 2> PolicyBrainLoaded { false, false };
		int32_t CurrentMatchSerial = 0;

		inline int ManhattanCells(CellStruct a, CellStruct b) noexcept
		{
			return std::abs(static_cast<int>(a.X) - static_cast<int>(b.X))
				+ std::abs(static_cast<int>(a.Y) - static_cast<int>(b.Y));
		}

		inline bool HealthBelowPercent(const TechnoClass* pTechno, int pct) noexcept
		{
			if (!pTechno)
				return false;

			const TechnoTypeClass* const pType = pTechno->GetTechnoType();
			const int maxHp = pType ? std::max(1, pType->Strength) : 1;
			return static_cast<int64_t>(pTechno->Health) * 100LL < static_cast<int64_t>(maxHp) * pct;
		}

		inline bool IsValidHouseIndex(int idx) noexcept
		{
			return idx >= 0 && idx < static_cast<int>(V2MaxHouses);
		}

		bool BuildingMatchesDirectiveKind(const BuildingTypeClass* pBldType, V2BuildDirectiveKind kind) noexcept
		{
			if (!pBldType)
				return false;

			switch (kind)
			{
			case V2BuildDirectiveKind::ExpandBase:
				return pBldType->Refinery || pBldType->ResourceDestination || pBldType->ResourceGatherer
					|| (pBldType->PowerBonus > pBldType->PowerDrain && !pBldType->IsBaseDefense)
					|| pBldType->ConstructionYard;
			case V2BuildDirectiveKind::FortifyGround:
			{
				if (pBldType->BaseNormal && !pBldType->Explodes && pBldType->PowerBonus > pBldType->PowerDrain)
					return true;

				if (!pBldType->IsBaseDefense)
					return false;

				auto const pWS = const_cast<BuildingTypeClass*>(pBldType)->GetWeapon(0);
				auto const pW = pWS ? pWS->WeaponType : nullptr;
				return pW && pW->Damage > 0 && (!pW->Projectile || pW->Projectile->AG);
			}
			case V2BuildDirectiveKind::FortifyAA:
			{
				if (!pBldType->IsBaseDefense)
					return false;

				for (int i = 0; i < 2; ++i)
				{
					auto const pWS = const_cast<BuildingTypeClass*>(pBldType)->GetWeapon(i);
					auto const pW = pWS ? pWS->WeaponType : nullptr;

					if (pW && pW->Damage > 0 && pW->Projectile && pW->Projectile->AA)
						return true;
				}

				return false;
			}
			case V2BuildDirectiveKind::ForwardFactory:
				return pBldType->Factory == AbstractType::InfantryType
					|| (pBldType->Factory == AbstractType::UnitType && !pBldType->Naval)
					|| pBldType->WeaponsFactory
					|| (pBldType->BaseNormal && pBldType->PowerBonus > pBldType->PowerDrain && !pBldType->Explodes);
			case V2BuildDirectiveKind::ForwardRepair:
				return pBldType->UnitRepair && !pBldType->Naval;
			case V2BuildDirectiveKind::NavalYard:
				return pBldType->Factory == AbstractType::UnitType && pBldType->Naval;
			default:
				return false;
			}
		}

		void SortUniqueMembers(std::vector<DWORD>& members)
		{
			std::sort(members.begin(), members.end());
			members.erase(std::unique(members.begin(), members.end()), members.end());
		}

		void RemoveUidFromVector(std::vector<DWORD>& members, DWORD uid) noexcept
		{
			auto const it = std::find(members.begin(), members.end(), uid);

			if (it != members.end())
				members.erase(it);
		}

		void RecordDeployTrace(V2HouseRuntimeState& state, DWORD uid, const TechnoClass* pTechno,
			const V2TaskLease& lease)
		{
			if (!pTechno)
				return;

			auto const pType = pTechno->GetTechnoType();

			if (!pType)
				return;

			const bool isDeployCapable = (pTechno->WhatAmI() == AbstractType::Unit
				&& static_cast<const UnitTypeClass*>(pType)->DeploysInto != nullptr)
				|| (pTechno->WhatAmI() == AbstractType::Building
					&& static_cast<const BuildingTypeClass*>(pType)->UndeploysInto != nullptr);

			if (!isDeployCapable)
				return;

			V2DeploySuccessorTrace trace {};
			trace.PrevType = pType;
			trace.LastCell = pTechno->GetMapCoords();
			trace.LastFrame = Unsorted::CurrentFrame;
			trace.Lease = lease;
			state.Leases.DeployTraces[uid] = trace;
		}
	}

	void ResetAllTaskStates(int32_t matchSerial) noexcept
	{
		CurrentMatchSerial = matchSerial;

		for (auto& st : HouseStates)
		{
			st.CommanderEnabled = false;
			st.PolicySlot = 0u;
			st.NextTaskId = 1u;
			st.Leases.MatchSerial = matchSerial;
			st.Leases.UnitLeases.clear();
			st.Leases.DeployTraces.clear();
			st.Leases.RefusedByTaskLease = 0u;
			st.Leases.RefusedByFactoryExit = 0u;
			st.Leases.UnexpectedBypassCount = 0u;
			st.ActiveTasks.clear();
			st.BuildDirectives.fill(ZoneBuildDirective {});
			st.AuditDivertedUnits = 0u;
			st.AuditArchiveFixes = 0u;
			st.IncomingHostileSwCell = CellStruct::Empty;
			st.IncomingHostileSwFrame = -100000;
			st.LastNomadPackFrame = -100000;
			st.LastRemnantSweepFrame = -100000;
			st.LastKnownHostileBldFrame = -1;
		}
	}

	void SetHouseCommanderConfig(int houseIndex, bool enabled, uint8_t policySlot) noexcept
	{
		if (!IsValidHouseIndex(houseIndex))
			return;

		auto& st = HouseStates[static_cast<size_t>(houseIndex)];
		st.CommanderEnabled = enabled;
		st.PolicySlot = policySlot > 1u ? 1u : policySlot;
	}

	void SetPolicyBrainLoaded(uint8_t policySlot, bool loaded) noexcept
	{
		if (policySlot < 2u)
			PolicyBrainLoaded[policySlot] = loaded;
	}

	uint8_t GetTaskHousePolicySlot(const HouseClass* pHouse) noexcept
	{
		if (!pHouse || !IsValidHouseIndex(pHouse->ArrayIndex))
			return 0u;

		if (IsHouseAssignedToV2(pHouse))
			return (GetHouseSideKind(pHouse) == V2SideKind::V2PolicySlot1 && HasLoadedBrainForSlot(1)) ? 1u : 0u;

		return HouseStates[static_cast<size_t>(pHouse->ArrayIndex)].PolicySlot & 1u;
	}

	V2HouseRuntimeState* GetHouseTaskState(const HouseClass* pHouse) noexcept
	{
		if (!pHouse || !IsValidHouseIndex(pHouse->ArrayIndex))
			return nullptr;

		return &HouseStates[static_cast<size_t>(pHouse->ArrayIndex)];
	}

	const V2HouseRuntimeState* GetHouseTaskStateConst(const HouseClass* pHouse) noexcept
	{
		if (!pHouse || !IsValidHouseIndex(pHouse->ArrayIndex))
			return nullptr;

		return &HouseStates[static_cast<size_t>(pHouse->ArrayIndex)];
	}

	bool UseV2Commander(const HouseClass* pHouse) noexcept
	{
		if (!pHouse || !IsValidHouseIndex(pHouse->ArrayIndex))
			return false;

		if (!NeuralAI::IsEnabledForHouse(pHouse) || NeuralAI::IsCampaignRestricted(pHouse))
			return false;

		const int lifeSlot = GetHousePolicySlot(pHouse);

		if (IsHouseAssignedToV2(pHouse) && (lifeSlot == 0 || lifeSlot == 1))
		{
			const int brainSlot = (GetHouseSideKind(pHouse) == V2SideKind::V2PolicySlot1 && HasLoadedBrainForSlot(1))
				? 1
				: 0;
			return HasLoadedBrainForSlot(brainSlot) || PolicyBrainLoaded[static_cast<size_t>(brainSlot)];
		}

		auto const& st = HouseStates[static_cast<size_t>(pHouse->ArrayIndex)];

		if (!st.CommanderEnabled)
			return false;

		const uint8_t slot = st.PolicySlot & 1u;
		return HasLoadedBrainForSlot(static_cast<int>(slot)) || PolicyBrainLoaded[slot];
	}

	bool IsFootLeavingFactory(const FootClass* pFoot) noexcept
	{
		if (!pFoot || pFoot->WhatAmI() != AbstractType::Unit || !pFoot->HasAnyLink())
			return false;

		auto const pFactory = abstract_cast<BuildingClass*>(pFoot->GetNthLink(0));
		return pFactory && pFactory->Type && pFactory->Type->WeaponsFactory
			&& pFactory->Owner == pFoot->Owner
			&& pFactory->GetCurrentMission() == Mission::Unload;
	}

	void V2SyncArchiveTarget(FootClass* pFoot, CellStruct anchorCell) noexcept
	{
		if (!pFoot || pFoot->InLimbo || !pFoot->IsAlive)
			return;

		if (anchorCell != CellStruct::Empty)
		{
			if (CellClass* const pAnchor = MapClass::Instance.TryGetCellAt(anchorCell))
			{
				pFoot->SetArchiveTarget(pAnchor);
				return;
			}
		}

		pFoot->SetArchiveTarget(pFoot->GetCell());
	}

	uint16_t AllocateTaskId(V2HouseRuntimeState& state) noexcept
	{
		uint16_t id = state.NextTaskId++;

		if (state.NextTaskId == V2TaskNone)
			state.NextTaskId = 1u;

		if (id == V2TaskNone)
		{
			id = 1u;
			state.NextTaskId = 2u;
		}

		return id;
	}

	V2TacticalTask* FindActiveTask(V2HouseRuntimeState& state, uint16_t taskId) noexcept
	{
		if (taskId == V2TaskNone)
			return nullptr;

		for (auto& task : state.ActiveTasks)
		{
			if (task.TaskId == taskId && task.State != V2TaskState::Completed && task.State != V2TaskState::Aborted)
				return &task;
		}

		return nullptr;
	}

	const V2TacticalTask* FindActiveTaskConst(const V2HouseRuntimeState& state, uint16_t taskId) noexcept
	{
		if (taskId == V2TaskNone)
			return nullptr;

		for (auto const& task : state.ActiveTasks)
		{
			if (task.TaskId == taskId && task.State != V2TaskState::Completed && task.State != V2TaskState::Aborted)
				return &task;
		}

		return nullptr;
	}

	V2TaskLease* FindUnitLease(V2HouseRuntimeState& state, DWORD uid) noexcept
	{
		auto const it = state.Leases.UnitLeases.find(uid);
		return it != state.Leases.UnitLeases.end() ? &it->second : nullptr;
	}

	const V2TaskLease* FindUnitLeaseConst(const V2HouseRuntimeState& state, DWORD uid) noexcept
	{
		auto const it = state.Leases.UnitLeases.find(uid);
		return it != state.Leases.UnitLeases.end() ? &it->second : nullptr;
	}

	bool MayIssueV2Order(const HouseClass* pHouse, const FootClass* pFoot, V2OrderKind kind,
		uint16_t callerTaskId) noexcept
	{
		if (!pHouse || !pFoot)
			return false;

		auto* const pState = GetHouseTaskState(pHouse);

		if (!pState)
			return true;

		if (IsFootLeavingFactory(pFoot))
		{
			pState->Leases.RefusedByFactoryExit++;
			return false;
		}

		if (kind == V2OrderKind::SurvivalOverride)
			return true;

		auto const* const pLease = FindUnitLeaseConst(*pState, pFoot->UniqueID);

		if (kind == V2OrderKind::TransportOperation)
			return true;

		if (kind == V2OrderKind::LocalCombatReflex)
			return MayApplyLocalCombatReflex(pHouse, pFoot);

		if (kind == V2OrderKind::LegacyRoutine)
		{
			if (pLease && pLease->TaskId != V2TaskNone)
			{
				pState->Leases.RefusedByTaskLease++;
				return false;
			}

			return true;
		}

		if (!pLease || pLease->TaskId == V2TaskNone)
			return true;

		if (pLease->Mode == V2LeaseMode::TransportOp)
		{
			pState->Leases.RefusedByTaskLease++;
			return false;
		}

		if ((pLease->Flags & V2LeaseFlag_InRepairDetour) != 0u)
		{
			pState->Leases.RefusedByTaskLease++;
			return false;
		}

		if (pLease->TaskId == callerTaskId)
			return true;

		auto const* const pCallerTask = FindActiveTaskConst(*pState, callerTaskId);
		const bool callerUrgent = pCallerTask
			&& (pCallerTask->Primitive == V2PrimitiveId::RetreatAndRegroup
				|| (pCallerTask->Primitive == V2PrimitiveId::DefendOrInterceptZone
					&& pCallerTask->Posture == static_cast<uint8_t>(V2Posture::HoldOrSpecial)));

		if (callerUrgent && pLease->Priority <= V2TaskPriority::RoutineTask)
			return true;

		pState->Leases.RefusedByTaskLease++;
		return false;
	}

	bool AttachUnitToTask(HouseClass* pHouse, V2TacticalTask& task, FootClass* pFoot,
		V2TaskPriority priority, V2LeaseMode mode, uint8_t roleId, int32_t commitValue,
		DWORD targetObjectUid) noexcept
	{
		if (!pHouse || !pFoot || !pFoot->IsAlive || pFoot->InLimbo || task.TaskId == V2TaskNone)
			return false;

		if (IsFootLeavingFactory(pFoot))
			return false;

		auto* const pState = GetHouseTaskState(pHouse);

		if (!pState)
			return false;

		const DWORD uid = pFoot->UniqueID;

		if (auto* const pOld = FindUnitLease(*pState, uid))
		{
			if (pOld->TaskId != V2TaskNone && pOld->TaskId != task.TaskId)
			{
				const bool canReassignRoutine = pOld->Priority <= V2TaskPriority::RoutineTask
					&& (pOld->Flags & V2LeaseFlag_InRepairDetour) == 0u
					&& (pOld->Mode == V2LeaseMode::ZoneHold
						|| pOld->PrimitiveId == static_cast<uint8_t>(V2PrimitiveId::DefendOrInterceptZone));

				if (pOld->Mode == V2LeaseMode::TransportOp
					|| (pOld->Flags & V2LeaseFlag_InRepairDetour) != 0u
					|| (!canReassignRoutine && priority <= pOld->Priority))
				{
					return false;
				}

				if (auto* const pOldTask = FindActiveTask(*pState, pOld->TaskId))
					RemoveUidFromVector(pOldTask->MemberUids, uid);
			}
		}

		V2TaskLease lease {};
		lease.TaskId = task.TaskId;
		lease.PrimitiveId = static_cast<uint8_t>(task.Primitive);
		lease.TargetNodeId = task.TargetNodeId;
		lease.Priority = priority;
		lease.Mode = mode;
		lease.RoleId = roleId;
		lease.Flags = 0u;
		lease.AnchorCell = task.AnchorCell;
		lease.GoalCell = task.AnchorCell;
		lease.AssignedFrame = Unsorted::CurrentFrame;
		lease.LastOrderFrame = Unsorted::CurrentFrame;
		lease.CommitValue = commitValue;
		lease.TargetObjectId = targetObjectUid;

		if (roleId == static_cast<uint8_t>(V2RoleId::ArtillerySiege)
			&& task.Posture == static_cast<uint8_t>(V2Posture::Cautious))
		{
			lease.Flags |= V2LeaseFlag_StandoffArtillery;
		}

		pState->Leases.UnitLeases[uid] = lease;
		task.MemberUids.push_back(uid);
		SortUniqueMembers(task.MemberUids);

		V2SyncArchiveTarget(pFoot, task.AnchorCell);
		RecordDeployTrace(*pState, uid, pFoot, lease);
		return true;
	}

	bool AttachPackingBuildingToTask(HouseClass* pHouse, V2TacticalTask& task, BuildingClass* pBld,
		V2TaskPriority priority, CellStruct goalCell) noexcept
	{
		if (!pHouse || !pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || !pBld->Type->UndeploysInto)
			return false;

		auto* const pState = GetHouseTaskState(pHouse);

		if (!pState)
			return false;

		const DWORD uid = pBld->UniqueID;
		V2TaskLease lease {};
		lease.TaskId = task.TaskId;
		lease.PrimitiveId = static_cast<uint8_t>(task.Primitive);
		lease.TargetNodeId = task.TargetNodeId;
		lease.Priority = priority;
		lease.Mode = V2LeaseMode::EnterOrDeploy;
		lease.RoleId = static_cast<uint8_t>(V2RoleId::HarvesterMCV);
		lease.Flags = 0u;
		lease.AnchorCell = task.AnchorCell;
		lease.GoalCell = (goalCell != CellStruct::Empty) ? goalCell : task.AnchorCell;
		lease.AssignedFrame = Unsorted::CurrentFrame;
		lease.LastOrderFrame = Unsorted::CurrentFrame;
		lease.CommitValue = std::max(0, pBld->Type->UndeploysInto->Cost);
		lease.TargetObjectId = 0u;

		pState->Leases.UnitLeases[uid] = lease;
		task.MemberUids.push_back(uid);
		SortUniqueMembers(task.MemberUids);
		RecordDeployTrace(*pState, uid, pBld, lease);
		return true;
	}

	void DetachUnitFromTask(HouseClass* pHouse, DWORD uid, uint16_t expectedTaskId) noexcept
	{
		auto* const pState = GetHouseTaskState(pHouse);

		if (!pState)
			return;

		auto const it = pState->Leases.UnitLeases.find(uid);

		if (it == pState->Leases.UnitLeases.end())
			return;

		if (expectedTaskId != V2TaskNone && it->second.TaskId != expectedTaskId)
			return;

		const uint16_t oldTaskId = it->second.TaskId;
		pState->Leases.UnitLeases.erase(it);
		pState->Leases.DeployTraces.erase(uid);

		if (auto* const pTask = FindActiveTask(*pState, oldTaskId))
			RemoveUidFromVector(pTask->MemberUids, uid);
	}

	void ReleaseAllTaskMembers(HouseClass* pHouse, V2TacticalTask& task) noexcept
	{
		auto* const pState = GetHouseTaskState(pHouse);

		if (!pState)
			return;

		for (const DWORD uid : task.MemberUids)
		{
			auto const it = pState->Leases.UnitLeases.find(uid);

			if (it != pState->Leases.UnitLeases.end() && it->second.TaskId == task.TaskId)
				pState->Leases.UnitLeases.erase(it);

			pState->Leases.DeployTraces.erase(uid);
		}

		task.MemberUids.clear();
	}

	void SetUnitLeaseMode(HouseClass* pHouse, DWORD uid, V2LeaseMode mode, V2TaskPriority priority,
		CellStruct goalCell) noexcept
	{
		auto* const pState = GetHouseTaskState(pHouse);

		if (!pState)
			return;

		if (auto* const pLease = FindUnitLease(*pState, uid))
		{
			pLease->Mode = mode;
			pLease->Priority = priority;
			pLease->LastOrderFrame = Unsorted::CurrentFrame;

			if (goalCell != CellStruct::Empty)
				pLease->GoalCell = goalCell;
		}
	}

	void MarkUnitRepairDetour(HouseClass* pHouse, DWORD uid, bool inDetour) noexcept
	{
		auto* const pState = GetHouseTaskState(pHouse);

		if (!pState)
			return;

		if (auto* const pLease = FindUnitLease(*pState, uid))
		{
			if (inDetour)
				pLease->Flags |= V2LeaseFlag_InRepairDetour;
			else
				pLease->Flags &= static_cast<uint8_t>(~V2LeaseFlag_InRepairDetour);
		}
	}

	void ReconcileDeploySuccessors(HouseClass* pHouse) noexcept
	{
		auto* const pState = GetHouseTaskState(pHouse);

		if (!pState || pState->ActiveTasks.empty())
			return;

		const int32_t now = Unsorted::CurrentFrame;
		std::unordered_map<DWORD, TechnoClass*> liveObjects;

		for (auto const pTech : TechnoClass::Array)
		{
			if (pTech && pTech->Owner == pHouse && pTech->IsAlive && !pTech->InLimbo)
				liveObjects[pTech->UniqueID] = pTech;
		}

		for (auto& task : pState->ActiveTasks)
		{
			if (task.State == V2TaskState::Completed || task.State == V2TaskState::Aborted)
				continue;

			bool changed = false;

			for (DWORD& uid : task.MemberUids)
			{
				if (auto const itLive = liveObjects.find(uid); itLive != liveObjects.end())
				{
					if (auto const* const pLease = FindUnitLeaseConst(*pState, uid))
						RecordDeployTrace(*pState, uid, itLive->second, *pLease);

					continue;
				}

				auto const itTrace = pState->Leases.DeployTraces.find(uid);

				if (itTrace == pState->Leases.DeployTraces.end())
					continue;

				auto const& trace = itTrace->second;

				if (!trace.PrevType || now < trace.LastFrame || now - trace.LastFrame > 300)
					continue;

				const TechnoTypeClass* pExpectedNext = nullptr;

				if (trace.PrevType->WhatAmI() == AbstractType::UnitType)
					pExpectedNext = static_cast<const UnitTypeClass*>(trace.PrevType)->DeploysInto;
				else if (trace.PrevType->WhatAmI() == AbstractType::BuildingType)
					pExpectedNext = static_cast<const BuildingTypeClass*>(trace.PrevType)->UndeploysInto;

				if (!pExpectedNext)
					continue;

				DWORD bestSuccessorUid = 0u;
				TechnoClass* pSuccessor = nullptr;

				for (auto const pCand : TechnoClass::Array)
				{
					if (!pCand || pCand->Owner != pHouse || !pCand->IsAlive || pCand->InLimbo)
						continue;

					if (pCand->UniqueID <= uid || pCand->GetTechnoType() != pExpectedNext)
						continue;

					if (pState->Leases.UnitLeases.contains(pCand->UniqueID))
						continue;

					if (ManhattanCells(pCand->GetMapCoords(), trace.LastCell) > 4)
						continue;

					if (bestSuccessorUid == 0u || pCand->UniqueID < bestSuccessorUid)
					{
						bestSuccessorUid = pCand->UniqueID;
						pSuccessor = pCand;
					}
				}

				if (pSuccessor)
				{
					V2TaskLease newLease = trace.Lease;
					newLease.LastOrderFrame = now;
					pState->Leases.UnitLeases.erase(uid);
					pState->Leases.UnitLeases[bestSuccessorUid] = newLease;
					pState->Leases.DeployTraces.erase(itTrace);
					RecordDeployTrace(*pState, bestSuccessorUid, pSuccessor, newLease);

					if (auto* const pFoot = abstract_cast<FootClass*>(pSuccessor))
						V2SyncArchiveTarget(pFoot, task.AnchorCell);

					uid = bestSuccessorUid;
					changed = true;
				}
			}

			if (changed)
				SortUniqueMembers(task.MemberUids);
		}

		std::erase_if(pState->Leases.DeployTraces, [now](const auto& entry)
		{
			return now < entry.second.LastFrame || now - entry.second.LastFrame > 450;
		});
	}

	void AuditEndOfTickLeases(HouseClass* pHouse) noexcept
	{
		auto* const pState = GetHouseTaskState(pHouse);

		if (!pState || pState->ActiveTasks.empty())
			return;

		std::unordered_map<DWORD, FootClass*> liveFoots;

		for (auto const pFoot : FootClass::Array)
		{
			if (pFoot && pFoot->Owner == pHouse && pFoot->IsAlive && !pFoot->InLimbo)
				liveFoots[pFoot->UniqueID] = pFoot;
		}

		for (auto const& task : pState->ActiveTasks)
		{
			if (task.State == V2TaskState::Completed || task.State == V2TaskState::Aborted)
				continue;

			for (const DWORD uid : task.MemberUids)
			{
				auto const itFoot = liveFoots.find(uid);

				if (itFoot == liveFoots.end())
					continue;

				auto const* const pLease = FindUnitLeaseConst(*pState, uid);

				if (!pLease || pLease->Mode == V2LeaseMode::TransportOp
					|| (pLease->Flags & V2LeaseFlag_InRepairDetour) != 0u)
				{
					continue;
				}

				FootClass* const pFoot = itFoot->second;

				if (pLease->Mode == V2LeaseMode::Transit || pLease->Mode == V2LeaseMode::ZoneHold)
				{
					const CellStruct archiveCell = pFoot->ArchiveTarget
						? CellClass::Coord2Cell(pFoot->ArchiveTarget->GetCoords())
						: CellStruct::Empty;

					if (pLease->AnchorCell != CellStruct::Empty
						&& (archiveCell == CellStruct::Empty || ManhattanCells(archiveCell, pLease->AnchorCell) > 10))
					{
						V2SyncArchiveTarget(pFoot, pLease->AnchorCell);
						pState->AuditArchiveFixes++;
					}
				}
			}
		}
	}

	void SetZoneBuildDirective(HouseClass* pHouse, const ZoneBuildDirective& directive) noexcept
	{
		auto* const pState = GetHouseTaskState(pHouse);

		if (!pState || directive.Kind == V2BuildDirectiveKind::None || directive.AnchorCell == CellStruct::Empty)
			return;

		int targetSlot = -1;

		for (int i = 0; i < static_cast<int>(V2ZoneBuildDirectiveCapacity); ++i)
		{
			auto const& existing = pState->BuildDirectives[static_cast<size_t>(i)];

			if (existing.Kind == directive.Kind && existing.TargetNodeId == directive.TargetNodeId)
			{
				targetSlot = i;
				break;
			}
		}

		if (targetSlot < 0)
		{
			for (int i = 0; i < static_cast<int>(V2ZoneBuildDirectiveCapacity); ++i)
			{
				if (pState->BuildDirectives[static_cast<size_t>(i)].Kind == V2BuildDirectiveKind::None)
				{
					targetSlot = i;
					break;
				}
			}
		}

		if (targetSlot < 0)
		{
			int oldestFrame = INT32_MAX;
			uint8_t lowestPrio = 255u;

			for (int i = 0; i < static_cast<int>(V2ZoneBuildDirectiveCapacity); ++i)
			{
				auto const& d = pState->BuildDirectives[static_cast<size_t>(i)];

				if (d.Priority < lowestPrio || (d.Priority == lowestPrio && d.CreatedFrame < oldestFrame))
				{
					lowestPrio = d.Priority;
					oldestFrame = d.CreatedFrame;
					targetSlot = i;
				}
			}
		}

		if (targetSlot >= 0)
			pState->BuildDirectives[static_cast<size_t>(targetSlot)] = directive;
	}

	void PruneExpiredBuildDirectives(HouseClass* pHouse) noexcept
	{
		auto* const pState = GetHouseTaskState(pHouse);

		if (!pState)
			return;

		const int32_t now = Unsorted::CurrentFrame;

		for (auto& d : pState->BuildDirectives)
		{
			if (d.Kind == V2BuildDirectiveKind::None)
				continue;

			if (now >= d.UntilFrame || now < d.CreatedFrame || d.BuildingsPlaced >= d.BuildingsWanted)
				d = ZoneBuildDirective {};
		}
	}

	bool HasActiveBuildDirectiveForNode(const HouseClass* pHouse, uint8_t nodeId,
		V2BuildDirectiveKind& outKind) noexcept
	{
		outKind = V2BuildDirectiveKind::None;
		auto const* const pState = GetHouseTaskStateConst(pHouse);

		if (!pState || nodeId == V2InvalidNode)
			return false;

		const int32_t now = Unsorted::CurrentFrame;
		uint8_t bestPrio = 0u;
		bool found = false;

		for (auto const& d : pState->BuildDirectives)
		{
			if (d.Kind == V2BuildDirectiveKind::None || d.TargetNodeId != nodeId)
				continue;

			if (now >= d.UntilFrame || now < d.NoRoomUntilFrame || d.BuildingsPlaced >= d.BuildingsWanted)
				continue;

			if (!found || d.Priority > bestPrio)
			{
				found = true;
				bestPrio = d.Priority;
				outKind = d.Kind;
			}
		}

		return found;
	}

	int CountActiveBuildDirectives(const HouseClass* pHouse) noexcept
	{
		auto const* const pState = GetHouseTaskStateConst(pHouse);

		if (!pState)
			return 0;

		const int32_t now = Unsorted::CurrentFrame;
		int active = 0;

		for (auto const& d : pState->BuildDirectives)
		{
			if (d.Kind == V2BuildDirectiveKind::None || now >= d.UntilFrame || now < d.NoRoomUntilFrame
				|| d.BuildingsPlaced >= d.BuildingsWanted)
			{
				continue;
			}

			active++;
		}

		return active;
	}

	bool HasAnyActiveBuildDirective(const HouseClass* pHouse) noexcept
	{
		return CountActiveBuildDirectives(pHouse) > 0;
	}

	bool BuildingMatchesZoneDirective(const HouseClass* pHouse, const BuildingTypeClass* pBldType) noexcept
	{
		auto const* const pState = GetHouseTaskStateConst(pHouse);

		if (!pState || !pBldType)
			return false;

		const int32_t now = Unsorted::CurrentFrame;

		for (auto const& d : pState->BuildDirectives)
		{
			if (d.Kind == V2BuildDirectiveKind::None || now >= d.UntilFrame || now < d.NoRoomUntilFrame
				|| d.BuildingsPlaced >= d.BuildingsWanted)
			{
				continue;
			}

			if (BuildingMatchesDirectiveKind(pBldType, d.Kind))
				return true;
		}

		return false;
	}

	// V2Bridge.h lease and micro guard entry points

	bool MayOrderUnitFromLegacyHelper(const FootClass* pFoot, CellStruct goal, int8_t legacyPriority,
		bool boarding) noexcept
	{
		(void)goal;
		(void)boarding;

		if (!pFoot || !pFoot->Owner)
			return true;

		if (IsFootLeavingFactory(pFoot))
		{
			if (auto* const pState = GetHouseTaskState(pFoot->Owner))
				pState->Leases.RefusedByFactoryExit++;

			return false;
		}

		// Legacy priority 2 = Survival (UpdateRepairTrips, UpdateStuckUnits), 1 = Operation (UpdateTransportOperations)
		if (legacyPriority >= 2)
		{
			if (auto* const pState = GetHouseTaskState(pFoot->Owner))
			{
				if (auto* const pLease = FindUnitLease(*pState, pFoot->UniqueID))
				{
					if (HealthBelowPercent(pFoot, 85))
						pLease->Flags |= V2LeaseFlag_InRepairDetour;
				}
			}

			return true;
		}

		if (legacyPriority == 1)
			return true;

		return MayIssueV2Order(pFoot->Owner, pFoot, V2OrderKind::LegacyRoutine, V2TaskNone);
	}

	bool MayApplyLocalCombatReflex(const HouseClass* pHouse, const FootClass* pFoot) noexcept
	{
		if (!pHouse || !pFoot || !pFoot->IsAlive || pFoot->InLimbo)
			return false;

		if (IsFootLeavingFactory(pFoot))
			return false;

		auto const* const pState = GetHouseTaskStateConst(pHouse);

		if (!pState)
			return true;

		auto const* const pLease = FindUnitLeaseConst(*pState, pFoot->UniqueID);

		if (!pLease || pLease->TaskId == V2TaskNone)
			return true;

		if (pLease->Mode == V2LeaseMode::TransportOp || (pLease->Flags & V2LeaseFlag_InRepairDetour) != 0u)
			return false;

		const auto prim = static_cast<V2PrimitiveId>(pLease->PrimitiveId);

		if (prim == V2PrimitiveId::RetreatAndRegroup || prim == V2PrimitiveId::ScoutZone
			|| prim == V2PrimitiveId::SpecOpsZone)
		{
			return false;
		}

		return true;
	}

	bool IsTaskActive(const HouseClass* pHouse, uint16_t taskId) noexcept
	{
		auto const* const pState = GetHouseTaskStateConst(pHouse);

		if (!pState || taskId == V2TaskNone)
			return false;

		return FindActiveTaskConst(*pState, taskId) != nullptr;
	}

	uint16_t GetUnitTaskId(const HouseClass* pHouse, DWORD uid) noexcept
	{
		auto const* const pState = GetHouseTaskStateConst(pHouse);

		if (!pState)
			return V2TaskNone;

		auto const* const pLease = FindUnitLeaseConst(*pState, uid);
		return pLease ? pLease->TaskId : V2TaskNone;
	}

	bool IsTransportReservedByOtherTask(const HouseClass* pHouse, DWORD transportUid,
		uint16_t askingTaskId) noexcept
	{
		auto const* const pState = GetHouseTaskStateConst(pHouse);

		if (!pState)
			return false;

		auto const* const pLease = FindUnitLeaseConst(*pState, transportUid);

		if (!pLease || pLease->TaskId == V2TaskNone)
			return false;

		return pLease->TaskId != askingTaskId;
	}

	void OnUnitStuckReleased(HouseClass* pHouse, DWORD uid, CellStruct failedDest) noexcept
	{
		(void)failedDest;
		auto* const pState = GetHouseTaskState(pHouse);

		if (!pState)
			return;

		auto const* const pLease = FindUnitLeaseConst(*pState, uid);

		if (!pLease || pLease->TaskId == V2TaskNone)
			return;

		if (auto* const pTask = FindActiveTask(*pState, pLease->TaskId))
		{
			pTask->StuckAborts++;
			pTask->OutcomeFlags |= OutcomeAbortedPath;
		}

		DetachUnitFromTask(pHouse, uid, pLease->TaskId);
	}

	bool OnUnitReturnedFromRepair(HouseClass* pHouse, FootClass* pFoot) noexcept
	{
		if (!pHouse || !pFoot)
			return false;

		auto* const pState = GetHouseTaskState(pHouse);

		if (!pState)
			return false;

		auto* const pLease = FindUnitLease(*pState, pFoot->UniqueID);

		if (!pLease || pLease->TaskId == V2TaskNone)
			return false;

		pLease->Flags &= static_cast<uint8_t>(~V2LeaseFlag_InRepairDetour);

		auto* const pTask = FindActiveTask(*pState, pLease->TaskId);

		if (!pTask)
		{
			DetachUnitFromTask(pHouse, pFoot->UniqueID);
			return false;
		}

		V2SyncArchiveTarget(pFoot, pTask->AnchorCell);

		if (CellClass* const pCell = MapClass::Instance.TryGetCellAt(pTask->AnchorCell))
			NeuralAIv1Muscles::OrderFootToAttackMove(pFoot, pCell);

		return true;
	}

	bool QueryZoneBuildDirective(HouseClass* pHouse, const BuildingTypeClass* pBldType,
		CellStruct& outAnchor, int& outGroundZone, uint8_t& outKind) noexcept
	{
		outAnchor = CellStruct::Empty;
		outGroundZone = -1;
		outKind = 0u;

		auto* const pState = GetHouseTaskState(pHouse);

		if (!pState || !pBldType)
			return false;

		PruneExpiredBuildDirectives(pHouse);
		const int32_t now = Unsorted::CurrentFrame;
		const ZoneBuildDirective* pBest = nullptr;

		for (auto const& d : pState->BuildDirectives)
		{
			if (d.Kind == V2BuildDirectiveKind::None || now >= d.UntilFrame || now < d.NoRoomUntilFrame
				|| d.BuildingsPlaced >= d.BuildingsWanted)
			{
				continue;
			}

			if (!BuildingMatchesDirectiveKind(pBldType, d.Kind))
				continue;

			if (!pBest || d.Priority > pBest->Priority
				|| (d.Priority == pBest->Priority && d.CreatedFrame < pBest->CreatedFrame))
			{
				pBest = &d;
			}
		}

		if (!pBest)
			return false;

		outAnchor = pBest->AnchorCell;
		outGroundZone = pBest->GroundZone;
		outKind = static_cast<uint8_t>(pBest->Kind);
		return true;
	}

	void NoteZoneBuildDirectivePlaced(HouseClass* pHouse, const BuildingTypeClass* pBldType,
		CellStruct cell) noexcept
	{
		auto* const pState = GetHouseTaskState(pHouse);

		if (!pState || !pBldType)
			return;

		const int32_t now = Unsorted::CurrentFrame;

		for (auto& d : pState->BuildDirectives)
		{
			if (d.Kind == V2BuildDirectiveKind::None || now >= d.UntilFrame || d.BuildingsPlaced >= d.BuildingsWanted)
				continue;

			if (!BuildingMatchesDirectiveKind(pBldType, d.Kind))
				continue;

			if (ManhattanCells(cell, d.AnchorCell) <= 24)
			{
				d.BuildingsPlaced++;

				if (auto* const pTask = FindActiveTask(*pState, d.TaskId))
				{
					pTask->LastProgressFrame = now;
					pTask->OutcomeFlags |= OutcomeSuccess;

					if (d.BuildingsPlaced >= d.BuildingsWanted)
						pTask->State = V2TaskState::Completed;
				}

				if (d.BuildingsPlaced >= d.BuildingsWanted)
					d = ZoneBuildDirective {};

				return;
			}

			// Stepping-stone or turret-creep placed mid-crawl toward a remote ExpandBase/ForwardFactory/FortifyGround anchor:
			// keep the directive & task alive so the base-crawl / offensive turret-creep chain finishes reaching d.AnchorCell!
			if (d.Kind == V2BuildDirectiveKind::ExpandBase
				|| d.Kind == V2BuildDirectiveKind::ForwardFactory
				|| d.Kind == V2BuildDirectiveKind::FortifyGround)
			{
				if (d.UntilFrame < now + 1800)
					d.UntilFrame = now + 1800;

				if (auto* const pTask = FindActiveTask(*pState, d.TaskId))
					pTask->LastProgressFrame = now;

				return;
			}
		}
	}

	void NoteZoneBuildDirectiveNoRoom(HouseClass* pHouse, const BuildingTypeClass* pBldType) noexcept
	{
		auto* const pState = GetHouseTaskState(pHouse);

		if (!pState || !pBldType)
			return;

		const int32_t now = Unsorted::CurrentFrame;

		for (auto& d : pState->BuildDirectives)
		{
			if (d.Kind == V2BuildDirectiveKind::None || now >= d.UntilFrame || d.BuildingsPlaced >= d.BuildingsWanted)
				continue;

			if (!BuildingMatchesDirectiveKind(pBldType, d.Kind))
				continue;

			d.NoRoomUntilFrame = now + 1800;

			if (auto* const pTask = FindActiveTask(*pState, d.TaskId))
			{
				pTask->OutcomeFlags |= OutcomeAbortedPath;
				pTask->State = V2TaskState::Aborted;
			}

			return;
		}
	}
}
