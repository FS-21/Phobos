#include "V2Commander.h"
#include "V2Backpack.h"
#include "V2Events.h"
#include "V2ForceSummary.h"
#include "V2IPC.h"
#include "V2InferenceSSE2.h"
#include "V2Lifecycle.h"
#include "V2Observation.h"
#include "V2Primitives.h"
#include "V2Production.h"
#include "V2SpatialGraph.h"
#include "V2TaskManager.h"

#include <AircraftClass.h>
#include <AircraftTypeClass.h>
#include <BuildingClass.h>
#include <BuildingTypeClass.h>
#include <Ext/House/Body.h>
#include <FactoryClass.h>
#include <HouseClass.h>
#include <InfantryClass.h>
#include <InfantryTypeClass.h>
#include <MapClass.h>
#include <SessionClass.h>
#include <TechnoClass.h>
#include <TechnoTypeClass.h>
#include <UnitClass.h>
#include <UnitTypeClass.h>
#include <Unsorted.h>
#include <Utilities/Debug.h>

#include <Windows.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <vector>

namespace NeuralAIv2
{
	namespace
	{
		struct HouseCommanderState
		{
			int32_t LastTickFrame { -100000 };
			int32_t LastTacticalFrame { -100000 };
			int32_t LastProductionFrame { -100000 };
			uint32_t LastLoggedEventTotal { 0u };
			uint32_t LastAuditDiverted { 0u };
			bool PendingProdWakeup { false };
		};

		struct PolicySlotCache
		{
			uint64_t BrainFnv1a64 { 0ULL };
			uint64_t BrainGen { 0ULL };
			size_t BrainSize { 0u };
			bool LoadFailed { false };

			uint16_t CachedDModel { 0u };
			bool WaitSaveReady { false };
			std::array<int16_t, Phv2MaxDModel> WaitSaveEmb {};
			std::array<std::vector<uint8_t>, NUM_PROD_QUEUES> HasTypeEmb {};
			std::array<std::vector<int16_t>, NUM_PROD_QUEUES> TypeEmbData {};

			void InvalidateStaticCache() noexcept
			{
				CachedDModel = 0u;
				WaitSaveReady = false;
				WaitSaveEmb.fill(0);

				for (size_t q = 0u; q < NUM_PROD_QUEUES; ++q)
				{
					HasTypeEmb[q].clear();
					TypeEmbData[q].clear();
				}
			}
		};

		// Process-lifetime scratchpad so large observation/rollout/candidate buffers never touch the x86 stack
		struct CommanderScratch
		{
			Phv2ObservationPacket ObsPacket {};
			V2TickCandidatePool CandPool {};
			V2TacticalLegalityMasks TacMasks {};
			Phv2TickAnswerV2 TickAnswer {};
			V2RolloutStep RolloutStep {};
			std::array<int16_t, D_CAND_STATIC> RawStaticTraits {};
			std::array<int16_t, MAX_TICK_CANDS * Phv2MaxDModel> CandStaticEmb {};
			std::array<int16_t, MAX_TICK_CANDS * D_CAND_DYN> CandDyn {};
			std::array<int16_t, MAX_TICK_CANDS> CandTableIdx {};
		};

		struct TacticalMaskCallbackCtx
		{
			const HouseClass* House { nullptr };
			const V2SpatialGraph* Graph { nullptr };
			const V2OwnForceSummary* Force { nullptr };
			const V2TacticalLegalityMasks* BaseMasks { nullptr };
		};

		std::array<HouseCommanderState, V2MaxHouses> HouseCmdStates {};
		std::array<PolicySlotCache, Phv2NumPolicySlots> SlotCaches {};
		std::unique_ptr<CommanderScratch> ScratchPtr;
		int32_t CommanderMatchSerial = -1;
		LARGE_INTEGER PerfFreq {};
		bool PerfFreqReady = false;

		CommanderScratch& GetScratch() noexcept
		{
			if (!ScratchPtr)
				ScratchPtr = std::make_unique<CommanderScratch>();

			return *ScratchPtr;
		}

		void EnsurePerfFreq() noexcept
		{
			if (!PerfFreqReady)
			{
				QueryPerformanceFrequency(&PerfFreq);
				PerfFreqReady = true;
			}
		}

		uint32_t ElapsedMicros(LARGE_INTEGER t0, LARGE_INTEGER t1) noexcept
		{
			if (PerfFreq.QuadPart <= 0 || t1.QuadPart <= t0.QuadPart)
				return 0u;

			const int64_t ticks = t1.QuadPart - t0.QuadPart;
			const int64_t us = (ticks * 1000000LL) / PerfFreq.QuadPart;
			return us > 0xFFFFFFFFLL ? 0xFFFFFFFFu : static_cast<uint32_t>(us);
		}

		uint32_t CommanderResolveNodeMask(uint8_t primId, void* pUser) noexcept
		{
			auto const* const pCtx = static_cast<const TacticalMaskCallbackCtx*>(pUser);

			if (!pCtx || !pCtx->BaseMasks || primId >= NUM_PRIMITIVES)
				return 0u;

			return pCtx->BaseMasks->LegalNodeMaskByPrim[primId];
		}

		void CommanderResolveSubMasks(
			uint8_t primId,
			uint8_t nodeId,
			uint16_t& outRoleMask,
			uint8_t& outFracMask,
			uint8_t& outPostureMask,
			bool& outUnitRequired,
			void* pUser) noexcept
		{
			auto const* const pCtx = static_cast<const TacticalMaskCallbackCtx*>(pUser);

			if (!pCtx || !pCtx->House || !pCtx->Graph || !pCtx->Force || !pCtx->BaseMasks || primId >= NUM_PRIMITIVES)
			{
				outRoleMask = 0u;
				outFracMask = 1u;
				outPostureMask = 1u;
				outUnitRequired = false;
				return;
			}

			const auto prim = static_cast<V2PrimitiveId>(primId);
			outUnitRequired = PrimitiveRequiresUnits(prim);
			outRoleMask = ComputeLegalRoleMask(pCtx->House, *pCtx->Graph, *pCtx->Force, *pCtx->BaseMasks, prim, nodeId);
			outFracMask = ComputeLegalForceFracMask(prim, outRoleMask);
			outPostureMask = ComputeLegalPostureMask(pCtx->House, *pCtx->Graph, prim, nodeId);
		}

		bool SyncPolicySlotModel(int policySlot) noexcept
		{
			if (policySlot < 0 || policySlot >= Phv2NumPolicySlots)
				return false;

			size_t brainSize = 0u;
			const uint8_t* const pBytes = GetBrainBytes(policySlot, brainSize);

			if (!pBytes || brainSize == 0u)
			{
				SetPolicyBrainLoaded(static_cast<uint8_t>(policySlot), false);
				return false;
			}

			const uint64_t brainFnv = GetBrainFnv1a64(policySlot);
			const uint64_t brainGen = GetBrainGen(policySlot);
			auto& cache = SlotCaches[static_cast<size_t>(policySlot)];

			const bool unchanged = (cache.BrainFnv1a64 == brainFnv)
				&& (cache.BrainGen == brainGen)
				&& (cache.BrainSize == brainSize);

			if (unchanged && IsPolicySlotModelLoaded(policySlot))
				return true;

			if (unchanged && cache.LoadFailed)
				return false;

			uint64_t expectedSchema = 0ULL;
			uint64_t expectedRules = 0ULL;

			if (HasControlBlock())
			{
				const V2ControlShm& ctrl = GetControlSnapshot();
				expectedSchema = ctrl.FeatureSchemaHashExpected;
				expectedRules = ctrl.RulesSignatureExpected;
			}

			uint8_t refusalCode = 0u;
			const bool loaded = LoadPolicySlotModel(policySlot, pBytes, brainSize, refusalCode,
				expectedSchema, expectedRules);

			cache.BrainFnv1a64 = brainFnv;
			cache.BrainGen = brainGen;
			cache.BrainSize = brainSize;
			cache.LoadFailed = !loaded;
			cache.InvalidateStaticCache();

			SetBrainLoadStatus(policySlot, refusalCode, 0u);
			SetPolicyBrainLoaded(static_cast<uint8_t>(policySlot), loaded);

			if (!loaded)
			{
				Debug::Log("[NeuralAIv2] Policy slot %d failed to load PHV2BRN (refusal=%u: %s, size=%u)\n",
					policySlot, static_cast<unsigned>(refusalCode),
					Phv2RefusalName(static_cast<Phv2Refusal>(refusalCode)),
					static_cast<unsigned>(brainSize));
			}

			return loaded;
		}

		bool FetchOrCacheStaticEmbedding(int policySlot, uint8_t queueId, int16_t engineTypeIdx,
			const TechnoTypeClass* pType, uint16_t dModel, int16_t* pDstEmb,
			std::array<int16_t, D_CAND_STATIC>& rawBuf) noexcept
		{
			if (policySlot < 0 || policySlot >= Phv2NumPolicySlots || queueId >= NUM_PROD_QUEUES
				|| dModel == 0u || dModel > Phv2MaxDModel || !pDstEmb)
			{
				return false;
			}

			auto& cache = SlotCaches[static_cast<size_t>(policySlot)];

			if (cache.CachedDModel != dModel)
			{
				cache.InvalidateStaticCache();
				cache.CachedDModel = dModel;
			}

			// Candidate 0 = Wait/Save (all-zero static traits)
			if (engineTypeIdx < 0 || !pType)
			{
				if (!cache.WaitSaveReady)
				{
					rawBuf.fill(0);

					if (PrecomputePolicySlotStatic(policySlot, rawBuf.data(), 1, cache.WaitSaveEmb.data()) != Phv2Error::None)
						return false;

					cache.WaitSaveReady = true;
				}

				std::memcpy(pDstEmb, cache.WaitSaveEmb.data(), static_cast<size_t>(dModel) * sizeof(int16_t));
				return true;
			}

			const size_t idx = static_cast<size_t>(engineTypeIdx);
			auto& hasVec = cache.HasTypeEmb[queueId];
			auto& embVec = cache.TypeEmbData[queueId];

			if (idx >= hasVec.size())
			{
				const size_t newSize = idx + 16u;
				hasVec.resize(newSize, 0u);
				embVec.resize(newSize * static_cast<size_t>(dModel), 0);
			}

			int16_t* const pSlotEmb = embVec.data() + (idx * static_cast<size_t>(dModel));

			if (hasVec[idx] == 0u)
			{
				ComputeTypeStaticTraitsQ10(pType, rawBuf.data());

				if (PrecomputePolicySlotStatic(policySlot, rawBuf.data(), 1, pSlotEmb) != Phv2Error::None)
					return false;

				hasVec[idx] = 1u;
			}

			std::memcpy(pDstEmb, pSlotEmb, static_cast<size_t>(dModel) * sizeof(int16_t));
			return true;
		}

		int32_t CountTotalOwnedInQueue(const HouseClass* pHouse, uint8_t queueId) noexcept
		{
			if (!pHouse)
				return 0;

			switch (queueId)
			{
			case 0u:
				return std::max(0, pHouse->Buildings.Count);
			case 1u:
				return std::max(0, pHouse->OwnedInfantry);
			case 2u:
			case 3u:
			{
				int32_t count = 0;
				const bool wantNaval = (queueId == 3u);

				for (auto const pUnit : UnitClass::Array)
				{
					if (pUnit && pUnit->Owner == pHouse && pUnit->IsAlive && !pUnit->InLimbo
						&& pUnit->Type && (pUnit->Type->Naval == wantNaval))
					{
						count++;
					}
				}

				return count;
			}
			case 4u:
				return std::max(0, pHouse->OwnedAircraft);
			default:
				return 0;
			}
		}

		int32_t CountOwnedOfType(const HouseClass* pHouse, const TechnoTypeClass* pType) noexcept
		{
			if (!pHouse || !pType)
				return 0;

			return std::max(0, const_cast<HouseClass*>(pHouse)->CountOwnedNow(pType));
		}

		void SyncMatchSerialIfChanged(const V2SpatialGraph& graph) noexcept
		{
			if (graph.MatchSerial >= 0 && graph.MatchSerial != CommanderMatchSerial)
				ResetCommanderForMatch(graph.MatchSerial);
		}

		bool IsHouseAheadInNetWorthInt(const HouseClass* pHouse) noexcept
		{
			if (!pHouse)
				return false;

			std::array<int32_t, V2MaxHouses> nw {};

			for (auto const pH : HouseClass::Array)
			{
				if (!pH || pH->ArrayIndex < 0 || pH->ArrayIndex >= static_cast<int>(V2MaxHouses))
					continue;

				const int32_t rawCash = std::max<int32_t>(0, static_cast<int32_t>(pH->Available_Money()));
				nw[static_cast<size_t>(pH->ArrayIndex)] = (rawCash <= 1500)
					? rawCash
					: static_cast<int32_t>(1500LL + (static_cast<int64_t>(rawCash - 1500) * 4LL) / 10LL);
			}

			for (auto const pTechno : TechnoClass::Array)
			{
				if (!pTechno || !pTechno->IsAlive || pTechno->InLimbo || !pTechno->Owner)
					continue;

				const int hIdx = pTechno->Owner->ArrayIndex;

				if (hIdx < 0 || hIdx >= static_cast<int>(V2MaxHouses))
					continue;

				auto const pType = pTechno->GetTechnoType();

				if (pType && pType->Cost > 0)
				{
					int32_t technoVal = pType->Cost;

					if (pTechno->WhatAmI() == AbstractType::Building)
					{
						auto const pBT = static_cast<const BuildingTypeClass*>(pType);

						if (pBT->FreeUnit && pBT->FreeUnit->Cost > 0)
							technoVal = std::max<int32_t>(0, pType->Cost - pBT->FreeUnit->Cost);
					}

					nw[static_cast<size_t>(hIdx)] += technoVal;
				}
			}

			for (auto const pFac : FactoryClass::Array)
			{
				if (!pFac || !pFac->Owner || !pFac->Object || !pFac->Object->InLimbo)
					continue;

				const int hIdx = pFac->Owner->ArrayIndex;

				if (hIdx < 0 || hIdx >= static_cast<int>(V2MaxHouses))
					continue;

				auto const pType = pFac->Object->GetTechnoType();

				if (!pType)
					continue;

				const int32_t totalCost = (pFac->OriginalBalance > 0)
					? static_cast<int32_t>(pFac->OriginalBalance)
					: std::max<int32_t>(0, pType->GetActualCost(pFac->Owner));

				if (totalCost > 0)
					nw[static_cast<size_t>(hIdx)] += std::clamp<int32_t>(totalCost - pFac->Balance, 0, totalCost);
			}

			const int32_t ownNw = nw[static_cast<size_t>(pHouse->ArrayIndex)];
			int32_t bestOppNw = 0;

			for (auto const pOther : HouseClass::Array)
			{
				if (!pOther || pOther == pHouse || pOther->IsNeutral() || pHouse->IsAlliedWith(pOther))
					continue;

				if (pOther->ArrayIndex < 0 || pOther->ArrayIndex >= static_cast<int>(V2MaxHouses))
					continue;

				bestOppNw = std::max(bestOppNw, nw[static_cast<size_t>(pOther->ArrayIndex)]);
			}

			return ownNw > bestOppNw;
		}

		CellStruct PickPrimaryFactoryFrontTargetV2(const HouseClass* pHouse, const V2SpatialGraph& graph) noexcept
		{
			if (!pHouse)
				return CellStruct::Empty;

			CellStruct bestTaskCell = CellStruct::Empty;
			int bestTaskPrio = -1;
			uint16_t bestTaskId = 0xFFFFu;

			if (auto const* const pTaskState = GetHouseTaskStateConst(pHouse))
			{
				for (auto const& task : pTaskState->ActiveTasks)
				{
					if (task.State == V2TaskState::Completed || task.State == V2TaskState::Aborted
						|| task.AnchorCell == CellStruct::Empty)
					{
						continue;
					}

					int prio = -1;

					if (task.Primitive == V2PrimitiveId::AmphibiousOrAirborneAssaultZone)
						prio = 500;
					else if (task.Primitive == V2PrimitiveId::AttackZone)
						prio = 450;
					else if (task.Primitive == V2PrimitiveId::HarassEcoZone)
						prio = 350;
					else if (task.Primitive == V2PrimitiveId::DefendOrInterceptZone
						&& task.TargetNodeId < graph.NodeCount
						&& (graph.NodeStats[task.TargetNodeId].OwnUnderAttackUrgency > 0
							|| graph.NodeStats[task.TargetNodeId].EnemyGroundArmyVal > 0))
					{
						prio = 480;
					}
					else if (task.Primitive == V2PrimitiveId::ExpandOrFortifyZone
						&& (task.Posture == static_cast<uint8_t>(V2Posture::Aggressive)
							|| (task.TargetGroundZone > 1 && graph.HomeGroundZone > 1
								&& task.TargetGroundZone != graph.HomeGroundZone)))
					{
						prio = 300;
					}

					if (prio > bestTaskPrio || (prio == bestTaskPrio && task.TaskId < bestTaskId))
					{
						bestTaskPrio = prio;
						bestTaskId = task.TaskId;
						bestTaskCell = task.AnchorCell;
					}
				}
			}

			if (bestTaskCell != CellStruct::Empty)
				return bestTaskCell;

			CellStruct fallbackCell = CellStruct::Empty;
			int bestNodeScore = INT32_MIN;

			for (uint8_t ni = 1u; ni < graph.NodeCount && ni < MAX_SPATIAL_NODES; ++ni)
			{
				auto const& meta = graph.NodeMeta[ni];
				auto const& stats = graph.NodeStats[ni];
				const CellStruct nc { meta.CellX, meta.CellY };

				if (nc == CellStruct::Empty)
					continue;

				int score = INT32_MIN;

				if ((meta.AnchorFlags & AnchorFrontline) != 0u)
					score = 4000;
				else if ((meta.AnchorFlags & AnchorEnemyBase) != 0u || stats.EnemyBuildingCost > 0)
				{
					const int distHome = (graph.HomeAnchor != CellStruct::Empty)
						? (std::abs(static_cast<int>(nc.X) - static_cast<int>(graph.HomeAnchor.X))
							+ std::abs(static_cast<int>(nc.Y) - static_cast<int>(graph.HomeAnchor.Y)))
						: 0;
					score = 3000 - distHome;
				}

				if (score > bestNodeScore)
				{
					bestNodeScore = score;
					fallbackCell = nc;
				}
			}

			if (fallbackCell != CellStruct::Empty)
				return fallbackCell;

			return graph.MapCenter != CellStruct::Empty ? graph.MapCenter : graph.HomeAnchor;
		}

		CellStruct PickPrimaryBarracksCaptureGoalV2(const HouseClass* pHouse, const V2SpatialGraph& graph) noexcept
		{
			if (!pHouse)
				return CellStruct::Empty;

			auto buildingGroundZone = [](const BuildingClass* pBld) noexcept -> int
			{
				if (!pBld || !pBld->Type)
					return -1;

				const CellStruct bc = pBld->GetMapCoords();
				int z = MapClass::Instance.GetMovementZoneType(bc, MovementZone::Normal, pBld->OnBridge);

				if (z > 1)
					return z;

				const int w = std::max<int>(1, pBld->Type->GetFoundationWidth());
				const int h = std::max<int>(1, pBld->Type->GetFoundationHeight(false));

				for (int dy = -2; dy <= h + 1; ++dy)
				{
					for (int dx = -2; dx <= w + 1; ++dx)
					{
						if (dx >= 0 && dx < w && dy >= 0 && dy < h)
							continue;

						const CellStruct around {
							static_cast<short>(bc.X + dx),
							static_cast<short>(bc.Y + dy)
						};

						if (MapClass::Instance.CoordinatesLegal(around))
						{
							const int cz = MapClass::Instance.GetMovementZoneType(around, MovementZone::Normal, false);

							if (cz > 1)
								return cz;
						}
					}
				}

				return z;
			};

			std::vector<int> ownBarracksZones;
			ownBarracksZones.reserve(8u);

			for (auto const pBld : pHouse->Buildings)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type)
					continue;

				if (pBld->Type->Factory != AbstractType::InfantryType || pBld->Type->Naval)
					continue;

				if (pBld->CurrentMission == Mission::Selling || pBld->QueuedMission == Mission::Selling)
					continue;

				const int bz = buildingGroundZone(pBld);

				if (bz > 1 && std::find(ownBarracksZones.begin(), ownBarracksZones.end(), bz) == ownBarracksZones.end())
					ownBarracksZones.push_back(bz);
			}

			if (ownBarracksZones.empty())
				return CellStruct::Empty;

			auto hasOwnBarracksInZone = [&](int zone) -> bool
			{
				return zone > 1 && std::find(ownBarracksZones.begin(), ownBarracksZones.end(), zone) != ownBarracksZones.end();
			};

			auto hasEngineerNearCell = [&](CellStruct target, int zone) -> bool
			{
				for (auto const pInf : InfantryClass::Array)
				{
					if (!pInf || pInf->Owner != pHouse || !pInf->IsAlive || pInf->InLimbo || !pInf->Type || !pInf->Type->Engineer)
						continue;

					const CellStruct ic = pInf->GetMapCoords();

					if (std::abs(static_cast<int>(ic.X) - static_cast<int>(target.X))
							+ std::abs(static_cast<int>(ic.Y) - static_cast<int>(target.Y)) <= 14
						&& MapClass::Instance.GetMovementZoneType(ic, MovementZone::Normal, pInf->OnBridge) == zone)
					{
						return true;
					}
				}

				return false;
			};

			// First honor any active neural SpecOpsZone anchor on a landmass where we already own a Barracks.
			if (auto const* const pTaskState = GetHouseTaskStateConst(pHouse))
			{
				for (auto const& task : pTaskState->ActiveTasks)
				{
					if (task.Primitive != V2PrimitiveId::SpecOpsZone
						|| task.State == V2TaskState::Completed || task.State == V2TaskState::Aborted
						|| task.AnchorCell == CellStruct::Empty)
					{
						continue;
					}

					const int tz = task.TargetGroundZone > 1
						? task.TargetGroundZone
						: MapClass::Instance.GetMovementZoneType(task.AnchorCell, MovementZone::Normal, false);

					if (hasOwnBarracksInZone(tz) && !hasEngineerNearCell(task.AnchorCell, tz))
						return task.AnchorCell;
				}
			}

			// Otherwise pick the best explored uncaptured Capturable building sharing a landmass with one of our Barracks
			// (preferring off-home islands so island Barracks train Engineers locally with zero water-crossing risk).
			CellStruct bestGoal = CellStruct::Empty;
			int32_t bestScore = INT32_MIN;
			DWORD bestUid = 0xFFFFFFFFu;

			for (auto const pBld : BuildingClass::Array)
			{
				// Capturable neutral tech landmarks (Oil Derricks, Hospitals, Airports, etc.) are marked Insignificant=yes
				// in RA2/YR/mods so owning them does not keep a defeated house alive; allow Capturable buildings here.
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || !pBld->Type->Capturable
					|| pBld->Type->InvisibleInGame)
				{
					continue;
				}

				const bool isNeutral = !pBld->Owner || pBld->Owner->IsNeutral();
				const bool isHostile = pBld->Owner && pBld->Owner != pHouse && !pHouse->IsAlliedWith(pBld->Owner) && !isNeutral;

				if (!isNeutral && !isHostile)
					continue;

				const CellStruct bc = pBld->GetMapCoords();

				if (isHostile && !IsEnemyBuildingKnownToV2(pHouse, pBld))
					continue;

				if (isNeutral && !IsCellExploredByV2(pHouse, bc))
					continue;

				const int bz = buildingGroundZone(pBld);

				if (!hasOwnBarracksInZone(bz) || hasEngineerNearCell(bc, bz))
					continue;

				int minBarracksDist = INT32_MAX;

				for (auto const pOwnB : pHouse->Buildings)
				{
					if (!pOwnB || !pOwnB->IsAlive || pOwnB->InLimbo || !pOwnB->Type
						|| pOwnB->Type->Factory != AbstractType::InfantryType || pOwnB->Type->Naval
						|| pOwnB->CurrentMission == Mission::Selling || pOwnB->QueuedMission == Mission::Selling)
					{
						continue;
					}

					if (MapClass::Instance.GetMovementZoneType(pOwnB->GetMapCoords(), MovementZone::Normal, pOwnB->OnBridge) != bz)
						continue;

					const CellStruct obc = pOwnB->GetMapCoords();
					const int d = std::abs(static_cast<int>(obc.X) - static_cast<int>(bc.X))
						+ std::abs(static_cast<int>(obc.Y) - static_cast<int>(bc.Y));

					if (d < minBarracksDist)
						minBarracksDist = d;
				}

				if (minBarracksDist == INT32_MAX || (isHostile && minBarracksDist > 24))
					continue;

				int32_t score = (bz != graph.HomeGroundZone && graph.HomeGroundZone > 1) ? 4000 : 1000;

				if (pBld->Type->ProduceCashAmount > 0 || pBld->Type->ProduceCashStartup > 0)
					score += 2000;
				else if (pBld->Type->ConstructionYard)
					score += 2500;
				else if (isNeutral)
					score += 1200;

				score -= minBarracksDist * 20;

				if (score > bestScore || (score == bestScore && pBld->UniqueID < bestUid))
				{
					bestScore = score;
					bestUid = pBld->UniqueID;
					bestGoal = bc;
				}
			}

			return bestGoal;
		}
	} // namespace

	void ResetCommanderForMatch(int32_t matchSerial) noexcept
	{
		CommanderMatchSerial = matchSerial;
		HouseCmdStates.fill(HouseCommanderState {});

		for (auto& cache : SlotCaches)
			cache.InvalidateStaticCache();
	}

	void ShutdownCommander() noexcept
	{
		UnloadAllPolicySlotModels();

		for (auto& cache : SlotCaches)
		{
			cache.BrainFnv1a64 = 0ULL;
			cache.BrainGen = 0ULL;
			cache.BrainSize = 0u;
			cache.LoadFailed = false;
			cache.InvalidateStaticCache();
		}

		HouseCmdStates.fill(HouseCommanderState {});
		ScratchPtr.reset();
		CommanderMatchSerial = -1;
	}

	void RequestImmediateProdTickV2(const HouseClass* pHouse) noexcept
	{
		if (!pHouse || pHouse->Defeated)
			return;

		const int houseIdx = pHouse->ArrayIndex;

		if (houseIdx < 0 || houseIdx >= static_cast<int>(V2MaxHouses))
			return;

		HouseCmdStates[static_cast<size_t>(houseIdx)].PendingProdWakeup = true;
	}

	bool ShouldWakeImmediateProdTickV2(const HouseClass* pHouse) noexcept
	{
		if (!pHouse || pHouse->Defeated)
			return false;

		const int houseIdx = pHouse->ArrayIndex;

		if (houseIdx < 0 || houseIdx >= static_cast<int>(V2MaxHouses))
			return false;

		const auto& hCmd = HouseCmdStates[static_cast<size_t>(houseIdx)];

		if (!hCmd.PendingProdWakeup)
			return false;

		const int32_t now = Unsorted::CurrentFrame;
		return (now - hCmd.LastProductionFrame >= 8) || (now < hCmd.LastProductionFrame);
	}

	int RunHouseTick(HouseClass* pHouse, int evalDelay) noexcept
	{
		if (!pHouse || pHouse->Defeated)
			return evalDelay;

		const int houseIdx = pHouse->ArrayIndex;

		if (houseIdx < 0 || houseIdx >= static_cast<int>(V2MaxHouses))
			return evalDelay;

		const int32_t now = Unsorted::CurrentFrame;

		// Defer Frame 0 tick to Frame 1 so TrySpawnScenarioAtFrame1 and initial objective snapshot finish before Step 0
		if (now < 1)
			return 1;

		if (auto const pExt = HouseExt::TryFetch(pHouse))
			pExt->NeuralAI_LastInferenceFrame = now;

		// Refresh fog-fair v1 memory caches and reconcile deploy/undeploy UniqueID successors
		NeuralAIv1Muscles::RefreshV2MemoryCaches(pHouse);
		ReconcileDeploySuccessors(pHouse);

		// Update canonical 24-node spatial graph and single-pass force summary
		UpdateSpatialGraph(pHouse);
		V2SpatialGraph& graph = GetSpatialGraphMutable(pHouse);
		SyncMatchSerialIfChanged(graph);
		UpdateOwnForceSummary(pHouse, graph);
		const V2OwnForceSummary& force = GetForceSummary(pHouse);

		auto& hCmd = HouseCmdStates[static_cast<size_t>(houseIdx)];

		if (now < hCmd.LastTickFrame)
			hCmd = HouseCommanderState {};

		hCmd.LastTickFrame = now;

		const int policySlot = GetHousePolicySlot(pHouse);
		const int brainSlot = static_cast<int>(GetTaskHousePolicySlot(pHouse));

		if (policySlot < 0 || policySlot >= Phv2NumPolicySlots
			|| brainSlot < 0 || brainSlot >= Phv2NumPolicySlots
			|| !SyncPolicySlotModel(brainSlot))
		{
			TickAllActiveTasks(pHouse, graph);
			NeuralAIv1Muscles::RunSurvivalMicroAndWatchdogs(pHouse);
			NeuralAIv1Muscles::RunTransportOperationsForV2(pHouse);
			AuditEndOfTickLeases(pHouse);
			return evalDelay;
		}

		const Phv2Model* const pModel = GetPolicySlotModel(brainSlot);

		if (!pModel || !pModel->IsLoaded())
		{
			TickAllActiveTasks(pHouse, graph);
			NeuralAIv1Muscles::RunSurvivalMicroAndWatchdogs(pHouse);
			NeuralAIv1Muscles::RunTransportOperationsForV2(pHouse);
			AuditEndOfTickLeases(pHouse);
			return evalDelay;
		}

		const uint32_t tacCadence = GetTacticalTickCadence();
		const uint32_t prodCadence = GetProductionTickCadence();
		const bool wantTactical = (now - hCmd.LastTacticalFrame >= static_cast<int32_t>(tacCadence))
			|| (now < hCmd.LastTacticalFrame);
		const bool prodWakeup = hCmd.PendingProdWakeup
			&& ((now - hCmd.LastProductionFrame >= 8) || (now < hCmd.LastProductionFrame));
		const bool wantProduction = prodWakeup
			|| (now - hCmd.LastProductionFrame >= static_cast<int32_t>(prodCadence))
			|| (now < hCmd.LastProductionFrame);

		CommanderScratch& scratch = GetScratch();
		scratch.CandPool = V2TickCandidatePool {};

		if (wantProduction)
			BuildLayerAAllQueues(pHouse, graph, force, scratch.CandPool);

		const bool needProdInference = wantProduction && (scratch.CandPool.TotalTickCands > 0u);
		const bool needNeuralPass = wantTactical || needProdInference;

		Phv2TickAnswerV2& ans = scratch.TickAnswer;
		ans = Phv2TickAnswerV2 {};
		uint32_t episodeStepIdx = 0u;
		uint16_t issuedTaskId = V2TaskNone;
		const int32_t exploreTempQ16 = GetExploreTempQ16(policySlot);
		const uint64_t exploreSeed = GetExploreSeed(policySlot);
		bool ranNeuralOk = false;
		V2ProductionDecision prodDec {};
		prodDec.ChosenCandIdx[0] = -1;
		prodDec.ChosenCandIdx[1] = -1;
		prodDec.ChosenCandIdx[2] = -1;
		prodDec.ChosenCandIdx[3] = -1;
		prodDec.ChosenCandIdx[4] = -1;
		prodDec.ChosenTypeIdx[0] = -1;
		prodDec.ChosenTypeIdx[1] = -1;
		prodDec.ChosenTypeIdx[2] = -1;
		prodDec.ChosenTypeIdx[3] = -1;
		prodDec.ChosenTypeIdx[4] = -1;

		if (needNeuralPass)
		{
			const NeuralTacticalEventRing& evRing = GetEventRing(pHouse);
			BuildObservationPacket(pHouse, graph, force, evRing, scratch.ObsPacket, false);

			scratch.TacMasks = V2TacticalLegalityMasks {};

			if (wantTactical)
				BuildTacticalLegalityMasks(pHouse, graph, force, scratch.TacMasks);

			const uint16_t dModel = pModel->Header().DModel;
			bool staticCacheOk = (dModel > 0u && dModel <= Phv2MaxDModel
				&& pModel->Header().DCandStatic == D_CAND_STATIC);

			Phv2TickInputV2 tickInput {};
			tickInput.SitIn = scratch.ObsPacket.SitIn;
			tickInput.NumSeq = static_cast<int32_t>(N_SEQ_FIXED);
			tickInput.SeqTokens = &scratch.ObsPacket.SeqTokens[0][0];
			tickInput.SeqTypes = scratch.ObsPacket.SeqTypes;
			tickInput.NodeCount = scratch.ObsPacket.NodeCount;
			tickInput.EdgeMatrix = &scratch.ObsPacket.EdgeMatrix[0][0];

			int32_t flatIdx = 0;

			for (uint8_t q = 0u; q < NUM_PROD_QUEUES; ++q)
			{
				const auto& qList = scratch.CandPool.Queues[q];

				if (!needProdInference || !qList.Open || qList.LayerALocked || qList.Count == 0u)
				{
					tickInput.QueueCandCount[q] = 0;
					continue;
				}

				const int32_t qCount = static_cast<int32_t>(qList.Count);
				tickInput.QueueCandCount[q] = qCount;
				const int32_t totalOwnedInQueue = CountTotalOwnedInQueue(pHouse, q);

				for (int32_t ci = 0; ci < qCount && flatIdx < static_cast<int32_t>(MAX_TICK_CANDS); ++ci)
				{
					const V2CandEntry& entry = qList.Entries[static_cast<size_t>(ci)];
					V2CandidateDescriptor desc {};

					if (entry.EngineTypeIdx >= 0 && entry.Type)
					{
						desc.Type = entry.Type;
						desc.TypeIndex = entry.EngineTypeIdx;
						desc.InProductionNow = entry.IsInProgress ? 1u : 0u;
						desc.OwnsNativeSide = entry.OwnsNativeSide ? 1u : 0u;
						desc.FreeDockAvailable = (q == 4u) ? (force.OwnFreeAirDocks > 0 ? 1u : 0u) : 1u;
						desc.MatchesDirective = (q == 0u && entry.Type->WhatAmI() == AbstractType::BuildingType
							&& BuildingMatchesZoneDirective(pHouse, static_cast<const BuildingTypeClass*>(entry.Type)))
							? 1u : 0u;
						desc.OwnedCount = CountOwnedOfType(pHouse, entry.Type);
						desc.Cost = entry.Cost;
						desc.BuildTimeFrames = std::max(1, entry.Cost / 2);
					}

					FillCandidateDynQ10(pHouse, force, evRing, q, desc, totalOwnedInQueue,
						&scratch.CandDyn[static_cast<size_t>(flatIdx) * D_CAND_DYN]);

					if (staticCacheOk)
					{
						if (!FetchOrCacheStaticEmbedding(brainSlot, q, entry.EngineTypeIdx, entry.Type, dModel,
							&scratch.CandStaticEmb[static_cast<size_t>(flatIdx) * static_cast<size_t>(dModel)],
							scratch.RawStaticTraits))
						{
							staticCacheOk = false;
						}
					}

					scratch.CandTableIdx[static_cast<size_t>(flatIdx)] = (entry.EngineTypeIdx < 0)
						? static_cast<int16_t>(-1)
						: FindTypeTableIndex(q, entry.EngineTypeIdx);
					flatIdx++;
				}
			}

			if (flatIdx > 0)
			{
				tickInput.CandDyn = scratch.CandDyn.data();

				if (staticCacheOk)
					tickInput.CandStaticPrecomputed = scratch.CandStaticEmb.data();
			}

			TacticalMaskCallbackCtx maskCtx {};
			maskCtx.House = pHouse;
			maskCtx.Graph = &graph;
			maskCtx.Force = &force;
			maskCtx.BaseMasks = &scratch.TacMasks;

			tickInput.RunTactical = wantTactical && pModel->Header().HasTacticalHead();
			tickInput.LegalPrimMask = scratch.TacMasks.LegalPrimitiveMask;
			tickInput.ResolveNodeMask = &CommanderResolveNodeMask;
			tickInput.ResolveSubMasks = &CommanderResolveSubMasks;
			tickInput.MaskUser = &maskCtx;

			episodeStepIdx = NextEpisodeStepIdx(pHouse);
			tickInput.ExploreTempQ16 = exploreTempQ16;
			tickInput.ExploreSeed = exploreSeed;
			tickInput.HouseIndex = static_cast<uint8_t>(houseIdx);
			tickInput.EpisodeStep = episodeStepIdx;

			// Non-deterministic latency measurement for telemetry only (never enters game logic)
			EnsurePerfFreq();
			LARGE_INTEGER t0 {};
			LARGE_INTEGER t1 {};
			QueryPerformanceCounter(&t0);

			ans = RunPolicySlotTickV2(brainSlot, tickInput, Phv2Backend::SSE2, nullptr);

			QueryPerformanceCounter(&t1);
			RecordInferenceLatencyUs(ElapsedMicros(t0, t1));

			if (ans.Err == Phv2Error::None)
			{
				ranNeuralOk = true;
			}
			else
			{
				SetBrainLoadStatus(brainSlot, 0u, static_cast<uint8_t>(ans.Err));
				Debug::Log("[NeuralAIv2] Inference error on house %d slot %d (brain %d): %u (%s)\n",
					houseIdx, policySlot, brainSlot, static_cast<unsigned>(ans.Err), Phv2ErrorName(ans.Err));
			}

			if (wantTactical)
				hCmd.LastTacticalFrame = now;

			if (wantProduction)
			{
				hCmd.LastProductionFrame = now;
				hCmd.PendingProdWakeup = false;
			}
		}
		else if (wantProduction)
		{
			hCmd.LastProductionFrame = now;
			hCmd.PendingProdWakeup = false;
		}

		const bool bpkActive = ranNeuralOk
			&& IsBackpackActive()
			&& policySlot == 0
			&& !ShouldRecordHouseRollout(pHouse)
			&& SessionClass::Instance.GameMode == GameMode::Skirmish;
		const uint8_t bpkCtx = bpkActive
			? ComputeBackpackContext(now, pHouse->SideIndex, IsHouseAheadInNetWorthInt(pHouse))
			: 0u;

		// Execute decoded tactical primitive before advancing active tasks
		if (wantTactical && ranNeuralOk && pModel->Header().HasTacticalHead())
		{
			V2TacticalAction tacAct {};
			tacAct.PrimitiveId = ans.TacPrim;
			tacAct.TargetNodeId = ans.TacNode;
			tacAct.RoleMask = ans.TacRoleMask;
			tacAct.ForceFrac = ans.TacFrac;
			tacAct.Posture = ans.TacPosture;
			tacAct.IssuedTaskId = V2TaskNone;

			if (bpkActive && ans.EffPrimMask != 0u)
			{
				uint8_t bestPrim = ans.TacPrim;
				int64_t bestPrimScore = INT64_MIN;

				for (uint8_t p = 0u; p < static_cast<uint8_t>(V2BackpackNumPrimitives); ++p)
				{
					if ((ans.EffPrimMask & static_cast<uint16_t>(1u << p)) == 0u)
						continue;

					if (ans.PrimLogitsQ16[p] == INT32_MIN)
						continue;

					const int64_t s = static_cast<int64_t>(ans.PrimLogitsQ16[p])
						+ (static_cast<int64_t>(GetBackpackTacPrimBiasQ10(bpkCtx, p)) << 6);

					if (s > bestPrimScore)
					{
						bestPrimScore = s;
						bestPrim = p;
					}
				}

				uint16_t effRoleMask = ans.EffRoleMask;
				uint8_t effFracMask = ans.EffFracMask;
				uint8_t effPostureMask = ans.EffPostureMask;
				bool unitRequired = (effRoleMask != 0u);

				// Never post-hoc switch to a different non-NoOp primitive whose conditioned
				// Node/Role/Frac/Posture logits were never evaluated in RunTickV2; only allow
				// suppressing an underperforming non-NoOp primitive back to NoOp.
				if (ans.TacPrim == static_cast<uint8_t>(V2PrimitiveId::NoOp)
					|| bestPrim == static_cast<uint8_t>(V2PrimitiveId::NoOp))
				{
					tacAct.PrimitiveId = static_cast<uint8_t>(V2PrimitiveId::NoOp);
					tacAct.TargetNodeId = V2InvalidNode;
					tacAct.ForceFrac = 0u;
					tacAct.Posture = 0u;
					effRoleMask = 0u;
					effFracMask = 0u;
					effPostureMask = 0u;
					unitRequired = false;
				}

				if (effFracMask != 0u)
				{
					uint8_t bestFrac = tacAct.ForceFrac;
					int64_t bestFracScore = INT64_MIN;

					for (uint8_t f = 0u; f < static_cast<uint8_t>(V2BackpackNumFracs); ++f)
					{
						if ((effFracMask & static_cast<uint8_t>(1u << f)) == 0u)
							continue;

						if (ans.FracLogitsQ16[f] == INT32_MIN)
							continue;

						const int64_t s = static_cast<int64_t>(ans.FracLogitsQ16[f])
							+ (static_cast<int64_t>(GetBackpackTacFracBiasQ10(bpkCtx, f)) << 6);

						if (s > bestFracScore)
						{
							bestFracScore = s;
							bestFrac = f;
						}
					}

					tacAct.ForceFrac = bestFrac;
				}

				if (effPostureMask != 0u)
				{
					uint8_t bestPost = tacAct.Posture;
					int64_t bestPostScore = INT64_MIN;

					for (uint8_t po = 0u; po < static_cast<uint8_t>(V2BackpackNumPostures); ++po)
					{
						if ((effPostureMask & static_cast<uint8_t>(1u << po)) == 0u)
							continue;

						if (ans.PostureLogitsQ16[po] == INT32_MIN)
							continue;

						const int64_t s = static_cast<int64_t>(ans.PostureLogitsQ16[po])
							+ (static_cast<int64_t>(GetBackpackTacPostureBiasQ10(bpkCtx, po)) << 6);

						if (s > bestPostScore)
						{
							bestPostScore = s;
							bestPost = po;
						}
					}

					tacAct.Posture = bestPost;
				}

				if (effRoleMask != 0u)
				{
					uint16_t newRoleMask = 0u;
					uint8_t bestRole = 0u;
					int64_t bestRoleScore = INT64_MIN;
					bool anyValidRoleLogit = false;

					for (uint8_t r = 0u; r < static_cast<uint8_t>(V2BackpackNumRoles); ++r)
					{
						if ((effRoleMask & static_cast<uint16_t>(1u << r)) == 0u)
							continue;

						if (ans.RoleLogitsQ16[r] == INT32_MIN)
							continue;

						anyValidRoleLogit = true;
						const int64_t s = static_cast<int64_t>(ans.RoleLogitsQ16[r])
							+ (static_cast<int64_t>(GetBackpackTacRoleBiasQ10(bpkCtx, r)) << 6);

						if (s > bestRoleScore)
						{
							bestRoleScore = s;
							bestRole = r;
						}

						if (s > 0LL)
							newRoleMask |= static_cast<uint16_t>(1u << r);
					}

					if (anyValidRoleLogit)
					{
						if (unitRequired && newRoleMask == 0u)
							newRoleMask = static_cast<uint16_t>(1u << bestRole);

						tacAct.RoleMask = newRoleMask;
					}
				}
				else
				{
					tacAct.RoleMask = 0u;
				}

				if (IsBackpackLearningEnabled())
				{
					RecordBackpackTacticalPick(houseIdx, bpkCtx, tacAct.PrimitiveId,
						tacAct.ForceFrac, tacAct.Posture, tacAct.RoleMask);
				}
			}

			issuedTaskId = ExecuteTacticalAction(pHouse, graph, force, tacAct);

			if (tacAct.PrimitiveId != static_cast<uint8_t>(V2PrimitiveId::NoOp))
			{
				NoteHistoryPick(pHouse, static_cast<uint8_t>(5u + tacAct.PrimitiveId), nullptr, -1,
					false, tacAct.TargetNodeId);
			}
		}

		// Advance active task state machines, then run retained survival micro and transport operations
		TickAllActiveTasks(pHouse, graph);
		NeuralAIv1Muscles::RunSurvivalMicroAndWatchdogs(pHouse);
		NeuralAIv1Muscles::RunTransportOperationsForV2(pHouse);

		// Publish joint 5-queue production picks (Layer A locks + Layer B neural picks)
		if (wantProduction)
		{
			prodDec.LayerAMask = scratch.CandPool.LayerAMask;

			for (uint8_t q = 0u; q < NUM_PROD_QUEUES; ++q)
			{
				const auto& qList = scratch.CandPool.Queues[q];
				prodDec.CandCount[q] = qList.Count;

				if (qList.LayerALocked)
				{
					prodDec.ChosenCandIdx[q] = -1;
					prodDec.ChosenTypeIdx[q] = qList.LayerAForcedTypeIdx;
					continue;
				}

				if (!qList.Open)
				{
					prodDec.ChosenCandIdx[q] = -1;
					prodDec.ChosenTypeIdx[q] = -1;
					continue;
				}

				int32_t chosenCand = 0;

				if (bpkActive && qList.Count > 0u)
				{
					int64_t bestCandScore = INT64_MIN;

					for (int32_t ci = 0; ci < static_cast<int32_t>(qList.Count); ++ci)
					{
						const size_t flatPos = static_cast<size_t>(qList.PoolOffset) + static_cast<size_t>(ci);

						if (flatPos >= Phv2MaxTickCands)
							break;

						const V2CandEntry& cand = qList.Entries[static_cast<size_t>(ci)];
						const uint8_t roleSlot = (!cand.Type || cand.EngineTypeIdx < 0)
							? static_cast<uint8_t>(V2BackpackProdRoleWaitSave)
							: std::min<uint8_t>(14u, static_cast<uint8_t>(GetCachedRoleId(cand.Type)));
						const uint16_t typeBucket = (!cand.Type || cand.EngineTypeIdx < 0 || !cand.Type->ID[0])
							? static_cast<uint16_t>(0xFFFFu)
							: ComputeBackpackTypeHash512(cand.Type->ID);
						int32_t biasQ10 = static_cast<int32_t>(GetBackpackProdRoleBiasQ10(bpkCtx, q, roleSlot));

						if (typeBucket < V2BackpackNumTypeBuckets)
							biasQ10 += static_cast<int32_t>(GetBackpackProdTypeBiasQ10(typeBucket));

						biasQ10 = std::clamp<int32_t>(biasQ10, -V2BackpackMaxBiasQ10, V2BackpackMaxBiasQ10);
						const int64_t scoreQ16 = static_cast<int64_t>(ans.ProdScoresQ16[flatPos])
							+ (static_cast<int64_t>(biasQ10) << 6);

						if (scoreQ16 > bestCandScore)
						{
							bestCandScore = scoreQ16;
							chosenCand = ci;
						}
					}
				}
				else if (ranNeuralOk && ans.ProdChosen[q] >= 0 && ans.ProdChosen[q] < static_cast<int32_t>(qList.Count))
				{
					chosenCand = ans.ProdChosen[q];
				}

				const V2CandEntry& picked = qList.Entries[static_cast<size_t>(chosenCand)];
				prodDec.ChosenCandIdx[q] = static_cast<int8_t>(chosenCand);
				prodDec.ChosenTypeIdx[q] = picked.EngineTypeIdx;

				if (bpkActive && IsBackpackLearningEnabled())
				{
					const uint8_t pickedRole = (!picked.Type || picked.EngineTypeIdx < 0)
						? static_cast<uint8_t>(V2BackpackProdRoleWaitSave)
						: std::min<uint8_t>(14u, static_cast<uint8_t>(GetCachedRoleId(picked.Type)));
					const uint16_t pickedBucket = (!picked.Type || picked.EngineTypeIdx < 0 || !picked.Type->ID[0])
						? static_cast<uint16_t>(0xFFFFu)
						: ComputeBackpackTypeHash512(picked.Type->ID);
					RecordBackpackProdPick(houseIdx, bpkCtx, q, pickedRole, pickedBucket);
				}

				NoteHistoryPick(pHouse, q, picked.Type, picked.EngineTypeIdx, picked.EngineTypeIdx < 0, INVALID_NODE);
			}

			PublishV2ProductionPicks(pHouse, prodDec);
		}

		// Route primary factories to v2's neural frontline / local island capture barracks / empty refineries
		if (const CellStruct frontTarget = PickPrimaryFactoryFrontTargetV2(pHouse, graph); frontTarget != CellStruct::Empty)
		{
			const CellStruct engCapGoal = PickPrimaryBarracksCaptureGoalV2(pHouse, graph);
			NeuralAIv1Muscles::UpdatePrimaryFactoriesForV2(pHouse, frontTarget, engCapGoal);
		}

		// End-of-tick lease and ArchiveTarget integrity sweep
		AuditEndOfTickLeases(pHouse);

		bool hadStuckOrDiverted = false;

		if (auto const* const pTaskState = GetHouseTaskStateConst(pHouse))
		{
			if (pTaskState->AuditDivertedUnits != hCmd.LastAuditDiverted)
			{
				hadStuckOrDiverted = true;
				hCmd.LastAuditDiverted = pTaskState->AuditDivertedUnits;
			}
		}

		RecordHouseStepCounters(pHouse, wantTactical && ranNeuralOk, wantProduction,
			scratch.CandPool.InBlackout, scratch.CandPool.ZeroIncome, hadStuckOrDiverted);

		// Stream rollout step into Local\PhobosAIv2_Rollout_<slot> when recording this house
		if (needNeuralPass && ranNeuralOk && ShouldRecordHouseRollout(pHouse) && IsRolloutOpen())
		{
			V2RolloutStep& step = scratch.RolloutStep;
			std::memset(&step, 0, sizeof(step));

			step.Frame = now >= 0 ? static_cast<uint32_t>(now) : 0u;
			step.EpisodeStepIdx = episodeStepIdx;
			step.ExploreTempQ16 = exploreTempQ16;
			step.BrainGen = GetBrainGen(brainSlot);
			step.HouseIdx = static_cast<uint8_t>(houseIdx);
			step.PolicySlot = static_cast<uint8_t>(policySlot);
			step.IsTerminal = 0u;
			step.NumSpatialNodes = scratch.ObsPacket.NodeCount;

			if (auto const* const pTaskState = GetHouseTaskStateConst(pHouse))
			{
				step.NumActiveTasks = static_cast<uint8_t>(std::min<size_t>(255u, pTaskState->ActiveTasks.size()));
			}

			uint8_t stepFlags = 0u;

			if (wantTactical && pModel->Header().HasTacticalHead())
				stepFlags |= 0x01u;

			if (needProdInference)
				stepFlags |= 0x02u;

			if (exploreTempQ16 > 0)
				stepFlags |= 0x04u;

			step.StepFlags = stepFlags;
			step.IssuedTaskId = issuedTaskId;

			// Copy fog-fair actor observation snapshot
			std::memcpy(step.SitIn, scratch.ObsPacket.SitIn, sizeof(step.SitIn));
			std::memcpy(step.SeqTokens, scratch.ObsPacket.SeqTokens, sizeof(step.SeqTokens));
			std::memcpy(step.SeqTypes, scratch.ObsPacket.SeqTypes, sizeof(step.SeqTypes));
			std::memcpy(step.SpatialAdj, scratch.ObsPacket.EdgeMatrix, sizeof(step.SpatialAdj));

			// Copy factored 5-head tactical action, effective masks, and exact Q30 behavior probabilities
			step.PrimitiveId = ans.TacPrim;
			step.TargetNodeId = ans.TacNode;
			step.RoleMaskChosen = ans.TacRoleMask;
			step.ForceFrac = ans.TacFrac;
			step.Posture = ans.TacPosture;
			step.ActiveFactorMask = ans.ActiveFactorMask;
			step.LegalPrimitiveMask = ans.EffPrimMask;
			step.LegalRoleMask = ans.EffRoleMask;
			step.LegalNodeMask = ans.EffNodeMask;
			step.LegalForceFracMask = ans.EffFracMask;
			step.LegalPostureMask = ans.EffPostureMask;
			step.ProbPrimQ30 = ans.TacProbPrimQ30;
			step.ProbNodeQ30 = ans.TacProbNodeQ30;
			std::memcpy(step.ProbRoleMaskQ30, ans.TacProbRoleQ30.data(), sizeof(step.ProbRoleMaskQ30));
			step.ProbForceFracQ30 = ans.TacProbFracQ30;
			step.ProbPostureQ30 = ans.TacProbPostureQ30;

			// Copy joint 5-queue production actions and flattened tick candidate pool
			step.ProdLayerAMask = scratch.CandPool.LayerAMask;
			step.ProdOpenMask = scratch.CandPool.OpenMask;
			step.TotalTickCands = scratch.CandPool.TotalTickCands;

			for (uint8_t q = 0u; q < NUM_PROD_QUEUES; ++q)
			{
				const auto& qList = scratch.CandPool.Queues[q];
				step.ProdCandIdx[q] = prodDec.ChosenCandIdx[q];
				step.ProdCandOffset[q] = qList.PoolOffset;
				step.ProdCandCount[q] = qList.Count;
				step.ProbProdQ30[q] = ans.ProdProbQ30[q];

				if (prodDec.ChosenTypeIdx[q] >= 0)
					step.ProdTypeIdx[q] = FindTypeTableIndex(q, prodDec.ChosenTypeIdx[q]);
				else
					step.ProdTypeIdx[q] = -1;
			}

			const size_t totalCands = std::min<size_t>(scratch.CandPool.TotalTickCands, MAX_TICK_CANDS);

			if (totalCands > 0u)
			{
				std::memcpy(step.TickCandTableIdx, scratch.CandTableIdx.data(), totalCands * sizeof(int16_t));
				std::memcpy(step.TickCandDynQ10, scratch.CandDyn.data(), totalCands * D_CAND_DYN * sizeof(int16_t));
			}

			// Dense reward deltas, scenario progress, and privileged CTDE critic telemetry
			ConsumeHouseRewardDeltas(pHouse, step.EnemyKilledValueDelta, step.OwnLostValueDelta,
				step.EnemyProdDmgDelta, step.OwnProdLostDelta, step.OreHarvestedDelta);
			step.ScenarioObjectiveQ16 = GetScenarioObjectiveQ16(pHouse);
			FillPrivilegedCriticTelemetry(pHouse, graph, force, step);

			// Attach up to 6 newest tactical events emitted since the previous logged step
			const NeuralTacticalEventRing& postRing = GetEventRing(pHouse);
			const uint32_t totalEv = postRing.Count;
			uint32_t deltaEv = (totalEv >= hCmd.LastLoggedEventTotal) ? (totalEv - hCmd.LastLoggedEventTotal) : totalEv;

			if (deltaEv > 6u)
				deltaEv = 6u;

			const uint32_t avail = std::min<uint32_t>(postRing.Count, NeuralTacticalEventRing::Capacity);

			if (deltaEv > avail)
				deltaEv = avail;

			step.NewEventsCount = static_cast<uint8_t>(deltaEv);

			for (uint32_t i = 0u; i < deltaEv; ++i)
			{
				const uint32_t backOffset = deltaEv - i;
				const uint32_t idx = (postRing.Head + NeuralTacticalEventRing::Capacity - backOffset)
					& (NeuralTacticalEventRing::Capacity - 1u);
				step.NewEvents[i] = postRing.Entries[idx];
			}

			hCmd.LastLoggedEventTotal = totalEv;

			PushRolloutStep(step);
		}

		return evalDelay;
	}
}
