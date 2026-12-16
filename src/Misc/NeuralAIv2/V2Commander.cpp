#include "V2Commander.h"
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
#include <HouseClass.h>
#include <InfantryClass.h>
#include <InfantryTypeClass.h>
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

	int RunHouseTick(HouseClass* pHouse, int evalDelay) noexcept
	{
		if (!pHouse || pHouse->Defeated)
			return evalDelay;

		const int houseIdx = pHouse->ArrayIndex;

		if (houseIdx < 0 || houseIdx >= static_cast<int>(V2MaxHouses))
			return evalDelay;

		const int32_t now = Unsorted::CurrentFrame;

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

		if (policySlot < 0 || policySlot >= Phv2NumPolicySlots || !SyncPolicySlotModel(policySlot))
		{
			TickAllActiveTasks(pHouse, graph);
			NeuralAIv1Muscles::RunSurvivalMicroAndWatchdogs(pHouse);
			NeuralAIv1Muscles::RunTransportOperationsForV2(pHouse);
			AuditEndOfTickLeases(pHouse);
			return evalDelay;
		}

		const Phv2Model* const pModel = GetPolicySlotModel(policySlot);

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
		const bool wantProduction = (now - hCmd.LastProductionFrame >= static_cast<int32_t>(prodCadence))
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
						if (!FetchOrCacheStaticEmbedding(policySlot, q, entry.EngineTypeIdx, entry.Type, dModel,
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

			ans = RunPolicySlotTickV2(policySlot, tickInput, Phv2Backend::SSE2, nullptr);

			QueryPerformanceCounter(&t1);
			RecordInferenceLatencyUs(ElapsedMicros(t0, t1));

			if (ans.Err == Phv2Error::None)
			{
				ranNeuralOk = true;
			}
			else
			{
				SetBrainLoadStatus(policySlot, 0u, static_cast<uint8_t>(ans.Err));
				Debug::Log("[NeuralAIv2] Inference error on house %d slot %d: %u (%s)\n",
					houseIdx, policySlot, static_cast<unsigned>(ans.Err), Phv2ErrorName(ans.Err));
			}

			if (wantTactical)
				hCmd.LastTacticalFrame = now;

			if (wantProduction)
				hCmd.LastProductionFrame = now;
		}
		else if (wantProduction)
		{
			hCmd.LastProductionFrame = now;
		}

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

				if (!qList.Open)
				{
					prodDec.ChosenCandIdx[q] = -1;
					prodDec.ChosenTypeIdx[q] = -1;
					continue;
				}

				if (qList.LayerALocked)
				{
					prodDec.ChosenCandIdx[q] = -1;
					prodDec.ChosenTypeIdx[q] = qList.LayerAForcedTypeIdx;
					continue;
				}

				int32_t chosenCand = 0;

				if (ranNeuralOk && ans.ProdChosen[q] >= 0 && ans.ProdChosen[q] < static_cast<int32_t>(qList.Count))
					chosenCand = ans.ProdChosen[q];

				const V2CandEntry& picked = qList.Entries[static_cast<size_t>(chosenCand)];
				prodDec.ChosenCandIdx[q] = static_cast<int8_t>(chosenCand);
				prodDec.ChosenTypeIdx[q] = picked.EngineTypeIdx;

				NoteHistoryPick(pHouse, q, picked.Type, picked.EngineTypeIdx, chosenCand == 0, INVALID_NODE);
			}

			PublishV2ProductionPicks(pHouse, prodDec);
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
			step.BrainGen = GetBrainGen(policySlot);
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
