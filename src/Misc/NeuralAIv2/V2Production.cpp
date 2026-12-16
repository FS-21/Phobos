#include "V2Production.h"
#include "V2TaskManager.h"

#include <Misc/NeuralAI/NeuralAI.h>

#include <AircraftClass.h>
#include <AircraftTypeClass.h>
#include <BuildingClass.h>
#include <BuildingTypeClass.h>
#include <FactoryClass.h>
#include <HouseClass.h>
#include <InfantryTypeClass.h>
#include <TechnoClass.h>
#include <TechnoTypeClass.h>
#include <UnitClass.h>
#include <UnitTypeClass.h>
#include <Ext/BuildingType/Body.h>
#include <Ext/House/Body.h>

#include <algorithm>
#include <vector>

namespace NeuralAIv2
{
	namespace
	{
		int FactoryCapCategoryV2(const BuildingTypeClass* pBld) noexcept
		{
			if (!pBld)
				return -1;

			if (pBld->Factory == AbstractType::InfantryType)
				return 0;

			if (pBld->Factory == AbstractType::UnitType && !pBld->Naval)
				return 1;

			if (pBld->Factory == AbstractType::UnitType && pBld->Naval)
				return 2;

			return -1;
		}

		// Deterministic truncation key aligned 1:1 with phase2_spatial_observation.md and phase2_rl_curriculum.md:
		// select top (maxReal) by (InProductionNow DESC, OwnsNativeSide DESC, Cost DESC, ArrayIndex ASC),
		// then emit selected entries in strict ascending ArrayIndex order.
		void FinalizeQueueCandidates(V2QueueCandList& qList, std::vector<V2CandEntry>& rawReal,
			uint16_t maxTotalCands, uint8_t& inOutPoolOffset) noexcept
		{
			const size_t maxReal = maxTotalCands > 1u ? static_cast<size_t>(maxTotalCands - 1u) : 0u;

			if (rawReal.size() > maxReal)
			{
				std::sort(rawReal.begin(), rawReal.end(), [](const V2CandEntry& a, const V2CandEntry& b)
				{
					if (a.IsInProgress != b.IsInProgress)
						return a.IsInProgress > b.IsInProgress;

					if (a.OwnsNativeSide != b.OwnsNativeSide)
						return a.OwnsNativeSide > b.OwnsNativeSide;

					if (a.Cost != b.Cost)
						return a.Cost > b.Cost;

					return a.EngineTypeIdx < b.EngineTypeIdx;
				});
				rawReal.resize(maxReal);
			}

			std::sort(rawReal.begin(), rawReal.end(), [](const V2CandEntry& a, const V2CandEntry& b)
			{
				return a.EngineTypeIdx < b.EngineTypeIdx;
			});

			qList.PoolOffset = inOutPoolOffset;
			qList.Count = 0u;

			// Candidate 0 is ALWAYS Wait/Save (EngineTypeIdx = -1)
			V2CandEntry waitEntry {};
			waitEntry.EngineTypeIdx = -1;
			waitEntry.Type = nullptr;
			waitEntry.IsInProgress = false;
			waitEntry.OwnsNativeSide = true;
			waitEntry.Cost = 0;
			qList.Entries[qList.Count++] = waitEntry;

			for (auto const& item : rawReal)
			{
				if (qList.Count >= maxTotalCands || static_cast<uint16_t>(inOutPoolOffset + qList.Count) >= MAX_TICK_CANDS)
					break;

				qList.Entries[qList.Count++] = item;
			}

			inOutPoolOffset = static_cast<uint8_t>(inOutPoolOffset + qList.Count);
		}
	}

	void BuildLayerAAllQueues(HouseClass* pHouse, const V2SpatialGraph& graph,
		const V2OwnForceSummary& force, V2TickCandidatePool& outPool) noexcept
	{
		(void)graph;
		(void)force;
		outPool = V2TickCandidatePool {};

		if (!pHouse || pHouse->Defeated)
			return;

		// Enforce factory difficulty caps cleanly at Layer A
		NeuralAIv1Muscles::SellFactoriesOverDifficultyCap(pHouse);

		const int money = pHouse->Available_Money();
		const int rawParentIdx = pHouse->Type ? pHouse->Type->FindParentCountryIndex() : -1;
		const int parentCountryIdx = rawParentIdx >= 0 ? rawParentIdx : (pHouse->Type ? pHouse->Type->ArrayIndex2 : -1);
		const unsigned int ownHouseBit = (parentCountryIdx >= 0 && parentCountryIdx < 32)
			? (1u << static_cast<unsigned int>(parentCountryIdx))
			: 0u;

		// Single pass over factories to identify currently constructing items per queue
		std::array<int16_t, NUM_PROD_QUEUES> inProg { -1, -1, -1, -1, -1 };
		int16_t inProgDef = -1;
		int ownedDockingAircraft = 0;

		for (auto const pFac : FactoryClass::Array)
		{
			if (!pFac || pFac->Owner != pHouse || !pFac->Object)
				continue;

			auto const pObjType = pFac->Object->GetTechnoType();

			if (!pObjType)
				continue;

			const int16_t idx = static_cast<int16_t>(pObjType->GetArrayIndex());

			switch (pFac->Object->WhatAmI())
			{
			case AbstractType::Building:
				if (static_cast<BuildingTypeClass*>(pObjType)->BuildCat == BuildCat::Combat)
					inProgDef = idx;
				else
					inProg[0] = idx;
				break;
			case AbstractType::Infantry:
				inProg[1] = idx;
				break;
			case AbstractType::Unit:
				inProg[static_cast<UnitTypeClass*>(pObjType)->Naval ? 3 : 2] = idx;
				break;
			case AbstractType::Aircraft:
				inProg[4] = idx;
				if (auto const pAT = static_cast<AircraftTypeClass*>(pObjType);
					pAT->AirportBound || pAT->Dock.Count > 0)
				{
					ownedDockingAircraft++;
				}
				break;
			default:
				break;
			}
		}

		for (auto const pOwnAir : AircraftClass::Array)
		{
			if (pOwnAir && pOwnAir->Owner == pHouse && pOwnAir->IsAlive && !pOwnAir->InLimbo && pOwnAir->Type
				&& !pOwnAir->SpawnOwner && (pOwnAir->Type->AirportBound || pOwnAir->Type->Dock.Count > 0))
			{
				ownedDockingAircraft++;
			}
		}

		// Economy, MCV, and factory category counts for Layer A safety shields
		int ownedRefineries = 0;
		int ownedCashProduces = 0;
		int ownedHarvesters = 0;
		int ownsUndeployedMcv = 0;
		std::array<int, 3> facCatCounts { 0, 0, 0 };

		for (auto const pBld : pHouse->Buildings)
		{
			if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type)
				continue;

			if (pBld->Type->Refinery || pBld->Type->ResourceDestination)
				ownedRefineries++;

			if (pBld->Type->ProduceCashAmount > 0)
				ownedCashProduces++;

			const int cat = FactoryCapCategoryV2(pBld->Type);

			if (cat >= 0)
				facCatCounts[static_cast<size_t>(cat)]++;
		}

		for (auto const pUnit : UnitClass::Array)
		{
			if (!pUnit || pUnit->Owner != pHouse || !pUnit->IsAlive || pUnit->InLimbo || !pUnit->Type)
				continue;

			if (pUnit->Type->Harvester || pUnit->Type->ResourceGatherer || pUnit->Type->Weeder)
				ownedHarvesters++;

			if (pUnit->Type->DeploysInto && pUnit->Type->DeploysInto->ConstructionYard)
				ownsUndeployedMcv++;
		}

		const bool hasActiveIncome = (ownedHarvesters > 0 && ownedRefineries > 0) || ownedCashProduces > 0;
		outPool.InBlackout = pHouse->HasLowPower();
		outPool.ZeroIncome = !hasActiveIncome;

		// Check whether a sole MCV replacement is buildable right now when ConYards == 0
		int rebuildMcvIdx = -1;
		int rebuildMcvCost = INT32_MAX;

		if (pHouse->NumConYards == 0 && ownsUndeployedMcv == 0 && pHouse->NumWarFactories > 0)
		{
			for (auto const pUnit : UnitTypeClass::Array)
			{
				if (!pUnit || pUnit->Naval || !pUnit->DeploysInto || !pUnit->DeploysInto->ConstructionYard)
					continue;

				if (!NeuralAIv1Muscles::CanBuildUnderHumanRules(pHouse, pUnit))
					continue;

				const int c = pUnit->GetActualCost(pHouse);

				if (rebuildMcvIdx < 0 || c < rebuildMcvCost)
				{
					rebuildMcvIdx = pUnit->ArrayIndex;
					rebuildMcvCost = c;
				}
			}
		}

		const bool savingForSoleMcv = rebuildMcvIdx >= 0 && money < rebuildMcvCost;
		outPool.SavingForSoleMcv = savingForSoleMcv;

		const std::array<int, 3> facCatCaps = {
			NeuralAIv1Muscles::GetFactoryCategoryCap(pHouse, 0),
			NeuralAIv1Muscles::GetFactoryCategoryCap(pHouse, 1),
			NeuralAIv1Muscles::GetFactoryCategoryCap(pHouse, 2)
		};

		uint8_t poolCursor = 0u;

		// Q0: Buildings
		if (pHouse->ConYards.Count > 0)
		{
			auto& q0 = outPool.Queues[0];
			q0.InProgressTypeIdx = inProg[0];

			std::vector<V2CandEntry> allLegal;
			std::vector<V2CandEntry> powerLegal;

			for (auto const pBld : BuildingTypeClass::Array)
			{
				if (!pBld || pBld->Wall || pBld->FirestormWall || pBld->Gate || pBld->LaserFence
					|| pBld->LaserFencePost || pBld->ToTile || !pBld->Selectable)
				{
					continue;
				}

				if (HouseExt::IsDisabledFromShell(pHouse, pBld))
					continue;

				if (NeuralAI::PracticeRefusesFactoryType(pHouse, pBld))
					continue;

				if (!NeuralAIv1Muscles::CanBuildUnderHumanRules(pHouse, pBld))
					continue;

				const bool isInProg = pBld->ArrayIndex == inProg[0] || pBld->ArrayIndex == inProgDef;

				if (!isInProg && NeuralAIv1Muscles::IsProductionBanned(pHouse, 0, pBld->ArrayIndex))
					continue;

				const int cat = FactoryCapCategoryV2(pBld);

				if (!isInProg && cat >= 0 && facCatCounts[static_cast<size_t>(cat)] >= facCatCaps[static_cast<size_t>(cat)])
				{
					const int owned = BuildingTypeExt::CountOwnedNowWithDeployOrUpgrade(pBld, pHouse);

					if (owned > 0)
						continue;
				}

				const int cost = pBld->GetActualCost(pHouse);
				const bool isPowerPlant = pBld->PowerBonus > pBld->PowerDrain && !pBld->IsBaseDefense;
				const bool isIncomeRec = pBld->Refinery || pBld->ResourceDestination || pBld->ResourceGatherer
					|| (isPowerPlant && outPool.InBlackout)
					|| (pBld->Factory == AbstractType::UnitType && !pBld->Naval && pHouse->NumWarFactories == 0 && ownedHarvesters == 0);

				if (!hasActiveIncome && !isInProg && !isIncomeRec && cost > money)
					continue;

				V2CandEntry entry {};
				entry.EngineTypeIdx = static_cast<int16_t>(pBld->ArrayIndex);
				entry.Type = pBld;
				entry.IsInProgress = isInProg;
				entry.OwnsNativeSide = ownHouseBit == 0u || pBld->InOwners(ownHouseBit);
				entry.Cost = cost;
				allLegal.push_back(entry);

				if (isPowerPlant)
					powerLegal.push_back(entry);
			}

			// Hard Blackout Shield: during actual blackout, restrict Q0 to power-positive buildings if legal
			if (outPool.InBlackout && !powerLegal.empty())
			{
				q0.Open = true;
				q0.LayerALocked = false;
				outPool.LayerAMask |= (1u << 0);
				outPool.OpenMask |= (1u << 0);
				FinalizeQueueCandidates(q0, powerLegal, QUEUE_MAX_CANDS[0], poolCursor);
			}
			else if (!allLegal.empty())
			{
				q0.Open = true;
				outPool.OpenMask |= (1u << 0);
				FinalizeQueueCandidates(q0, allLegal, QUEUE_MAX_CANDS[0], poolCursor);
			}
		}

		// Q1: Infantry
		if (pHouse->NumBarracks > 0)
		{
			auto& q1 = outPool.Queues[1];
			q1.InProgressTypeIdx = inProg[1];

			if (savingForSoleMcv)
			{
				q1.Open = false;
				q1.LayerALocked = true;
				q1.LayerAForcedTypeIdx = -1;
				outPool.LayerAMask |= (1u << 1);
			}
			else
			{
				std::vector<V2CandEntry> legal;

				for (auto const pInf : InfantryTypeClass::Array)
				{
					if (!pInf || !NeuralAIv1Muscles::CanBuildUnderHumanRules(pHouse, pInf))
						continue;

					if (NeuralAI::PracticeRefusesFactoryType(pHouse, pInf))
						continue;

					const bool isInProg = pInf->ArrayIndex == inProg[1];

					if (!isInProg && NeuralAIv1Muscles::IsProductionBanned(pHouse, 2, pInf->ArrayIndex))
						continue;

					const int cost = pInf->GetActualCost(pHouse);

					if (!hasActiveIncome && !isInProg && !pInf->Engineer && cost > money)
						continue;

					V2CandEntry entry {};
					entry.EngineTypeIdx = static_cast<int16_t>(pInf->ArrayIndex);
					entry.Type = pInf;
					entry.IsInProgress = isInProg;
					entry.OwnsNativeSide = ownHouseBit == 0u || pInf->InOwners(ownHouseBit);
					entry.Cost = cost;
					legal.push_back(entry);
				}

				if (!legal.empty())
				{
					q1.Open = true;
					outPool.OpenMask |= (1u << 1);
					FinalizeQueueCandidates(q1, legal, QUEUE_MAX_CANDS[1], poolCursor);
				}
			}
		}

		// Q2: Ground Vehicles & Q3: Naval Ships
		if (pHouse->NumWarFactories > 0 || pHouse->NumShipyards > 0)
		{
			std::vector<V2CandEntry> vehLegal;
			std::vector<V2CandEntry> shipLegal;

			for (auto const pUnit : UnitTypeClass::Array)
			{
				if (!pUnit || !NeuralAIv1Muscles::CanBuildUnderHumanRules(pHouse, pUnit))
					continue;

				if (NeuralAI::PracticeRefusesFactoryType(pHouse, pUnit))
					continue;

				const bool isNaval = pUnit->Naval;

				if ((isNaval && pHouse->NumShipyards <= 0) || (!isNaval && pHouse->NumWarFactories <= 0))
					continue;

				const int qIdx = isNaval ? 3 : 2;
				const int banQueue = isNaval ? 3 : 1;
				const bool isInProg = pUnit->ArrayIndex == inProg[static_cast<size_t>(qIdx)];

				if (!isInProg && NeuralAIv1Muscles::IsProductionBanned(pHouse, banQueue, pUnit->ArrayIndex))
					continue;

				const bool isMcv = pUnit->DeploysInto && pUnit->DeploysInto->ConstructionYard;

				if (isMcv && !isInProg && ownsUndeployedMcv >= 2)
					continue;

				if (!isNaval && savingForSoleMcv && !isMcv && !isInProg)
					continue;

				const int cost = pUnit->GetActualCost(pHouse);
				const bool isEcoRec = pUnit->Harvester || pUnit->ResourceGatherer || isMcv;

				if (!hasActiveIncome && !isInProg && !isEcoRec && cost > money)
					continue;

				V2CandEntry entry {};
				entry.EngineTypeIdx = static_cast<int16_t>(pUnit->ArrayIndex);
				entry.Type = pUnit;
				entry.IsInProgress = isInProg;
				entry.OwnsNativeSide = ownHouseBit == 0u || pUnit->InOwners(ownHouseBit);
				entry.Cost = cost;

				if (isNaval)
					shipLegal.push_back(entry);
				else
					vehLegal.push_back(entry);
			}

			if (pHouse->NumWarFactories > 0)
			{
				auto& q2 = outPool.Queues[2];
				q2.InProgressTypeIdx = inProg[2];

				if (savingForSoleMcv)
					outPool.LayerAMask |= (1u << 2);

				if (!vehLegal.empty())
				{
					q2.Open = true;
					outPool.OpenMask |= (1u << 2);
					FinalizeQueueCandidates(q2, vehLegal, QUEUE_MAX_CANDS[2], poolCursor);
				}
			}

			if (pHouse->NumShipyards > 0)
			{
				auto& q3 = outPool.Queues[3];
				q3.InProgressTypeIdx = inProg[3];

				if (savingForSoleMcv)
				{
					q3.Open = false;
					q3.LayerALocked = true;
					q3.LayerAForcedTypeIdx = -1;
					outPool.LayerAMask |= (1u << 3);
				}
				else if (!shipLegal.empty())
				{
					q3.Open = true;
					outPool.OpenMask |= (1u << 3);
					FinalizeQueueCandidates(q3, shipLegal, QUEUE_MAX_CANDS[3], poolCursor);
				}
			}
		}

		// Q4: Aircraft
		if (pHouse->NumAirpads > 0)
		{
			auto& q4 = outPool.Queues[4];
			q4.InProgressTypeIdx = inProg[4];

			if (savingForSoleMcv)
			{
				q4.Open = false;
				q4.LayerALocked = true;
				q4.LayerAForcedTypeIdx = -1;
				outPool.LayerAMask |= (1u << 4);
			}
			else
			{
				std::vector<V2CandEntry> legal;

				for (auto const pAir : AircraftTypeClass::Array)
				{
					if (!pAir || !NeuralAIv1Muscles::CanBuildUnderHumanRules(pHouse, pAir))
						continue;

					if (NeuralAI::PracticeRefusesFactoryType(pHouse, pAir))
						continue;

					const bool isInProg = pAir->ArrayIndex == inProg[4];

					if (!isInProg && NeuralAIv1Muscles::IsProductionBanned(pHouse, 4, pAir->ArrayIndex))
						continue;

					// Airport Dock Overflow Hard Shield: never queue dock-bound aircraft when docks are full
					if (!isInProg && (pAir->AirportBound || pAir->Dock.Count > 0)
						&& ownedDockingAircraft >= pHouse->AirportDocks)
					{
						continue;
					}

					const int cost = pAir->GetActualCost(pHouse);

					if (!hasActiveIncome && !isInProg && !pAir->Carryall && cost > money)
						continue;

					V2CandEntry entry {};
					entry.EngineTypeIdx = static_cast<int16_t>(pAir->ArrayIndex);
					entry.Type = pAir;
					entry.IsInProgress = isInProg;
					entry.OwnsNativeSide = ownHouseBit == 0u || pAir->InOwners(ownHouseBit);
					entry.Cost = cost;
					legal.push_back(entry);
				}

				if (!legal.empty())
				{
					q4.Open = true;
					outPool.OpenMask |= (1u << 4);
					FinalizeQueueCandidates(q4, legal, QUEUE_MAX_CANDS[4], poolCursor);
				}
			}
		}

		outPool.TotalTickCands = poolCursor;
	}

	void PublishV2ProductionPicks(HouseClass* pHouse, const V2ProductionDecision& decision) noexcept
	{
		if (!pHouse)
			return;

		auto* const pExt = HouseExt::Fetch(pHouse);

		if (!pExt)
			return;

		// Non-destructive Wait/Save: ChosenTypeIdx == -1 leaves any in-progress FactoryClass::Object intact
		// while pausing new starts until credits or strategy favor another pick.
		const int bldIdx = (decision.ChosenTypeIdx[0] >= 0 && decision.ChosenTypeIdx[0] < BuildingTypeClass::Array.Count)
			? static_cast<int>(decision.ChosenTypeIdx[0])
			: -1;
		const int infIdx = (decision.ChosenTypeIdx[1] >= 0 && decision.ChosenTypeIdx[1] < InfantryTypeClass::Array.Count)
			? static_cast<int>(decision.ChosenTypeIdx[1])
			: -1;
		const int unitIdx = (decision.ChosenTypeIdx[2] >= 0 && decision.ChosenTypeIdx[2] < UnitTypeClass::Array.Count)
			? static_cast<int>(decision.ChosenTypeIdx[2])
			: -1;
		const int navalIdx = (decision.ChosenTypeIdx[3] >= 0 && decision.ChosenTypeIdx[3] < UnitTypeClass::Array.Count)
			? static_cast<int>(decision.ChosenTypeIdx[3])
			: -1;
		const int airIdx = (decision.ChosenTypeIdx[4] >= 0 && decision.ChosenTypeIdx[4] < AircraftTypeClass::Array.Count)
			? static_cast<int>(decision.ChosenTypeIdx[4])
			: -1;

		pExt->NeuralAI_NextBuildingTarget = bldIdx;
		pExt->NeuralAI_NextInfantryTarget = infIdx;
		pExt->NeuralAI_NextUnitTarget = unitIdx;
		pExt->NeuralAI_NextNavalTarget = navalIdx;
		pExt->NeuralAI_NextAircraftTarget = airIdx;

		// Publish directly to engine indices for Ares compatibility (Ares skips AI_Infantry / AI_Aircraft hooks)
		pHouse->ProducingBuildingTypeIndex = bldIdx;
		pHouse->ProducingInfantryTypeIndex = infIdx;
		pHouse->ProducingUnitTypeIndex = unitIdx;
		pExt->ProducingNavalUnitTypeIndex = navalIdx;
		pHouse->ProducingAircraftTypeIndex = airIdx;

		if (unitIdx >= 0)
			NeuralAIv1Muscles::WatchUndeliveredPick(pHouse, UnitTypeClass::Array.GetItem(unitIdx), pHouse->NumWarFactories);

		if (navalIdx >= 0)
			NeuralAIv1Muscles::WatchUndeliveredPick(pHouse, UnitTypeClass::Array.GetItem(navalIdx), pHouse->NumShipyards);

		if (infIdx >= 0)
			NeuralAIv1Muscles::WatchUndeliveredPick(pHouse, InfantryTypeClass::Array.GetItem(infIdx), pHouse->NumBarracks);

		if (airIdx >= 0)
			NeuralAIv1Muscles::WatchUndeliveredPick(pHouse, AircraftTypeClass::Array.GetItem(airIdx), pHouse->NumAirpads);
	}

	void NotifyProductionTechnoProduced(HouseClass* pHouse, TechnoClass* pTechno) noexcept
	{
		(void)pHouse;
		(void)pTechno;
	}

	void NotifyProductionHarvestIncome(HouseClass* pHouse, TechnoClass* pGatherer, TechnoClass* pDock, int money) noexcept
	{
		(void)pHouse;
		(void)pGatherer;
		(void)pDock;
		(void)money;
	}
}
