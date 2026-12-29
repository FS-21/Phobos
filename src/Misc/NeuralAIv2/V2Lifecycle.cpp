#include "V2Lifecycle.h"
#include "V2Backpack.h"
#include "V2Commander.h"
#include "V2ForceSummary.h"
#include "V2HumanRecorder.h"
#include "V2InferenceSSE2.h"
#include "V2IPC.h"
#include "V2Observation.h"
#include "V2Primitives.h"
#include "V2Production.h"
#include "V2ScenarioSpawner.h"
#include "V2SpatialGraph.h"
#include "V2TaskManager.h"

#include <Misc/NeuralAI/NeuralAI.h>

#include <AircraftClass.h>
#include <AircraftTypeClass.h>
#include <BuildingClass.h>
#include <BuildingTypeClass.h>
#include <Ext/House/Body.h>
#include <Ext/Rules/Body.h>
#include <Ext/SWType/Body.h>

#include <cwchar>
#include <Ext/TechnoType/Body.h>
#include <Ext/Unit/Body.h>
#include <FactoryClass.h>
#include <FootClass.h>
#include <HouseClass.h>
#include <InfantryClass.h>
#include <InfantryTypeClass.h>
#include <LocomotionClass.h>
#include <MapClass.h>
#include <RulesClass.h>
#include <ScenarioClass.h>
#include <SessionClass.h>
#include <SideClass.h>
#include <SuperClass.h>
#include <TechnoClass.h>
#include <TerrainClass.h>
#include <TerrainTypeClass.h>
#include <UnitClass.h>
#include <UnitTypeClass.h>
#include <Unsorted.h>
#include <Utilities/Debug.h>

#include <Windows.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace NeuralAIv2
{
	void AppendSuperweaponTelemetryJson(std::string& outJson, bool hasIsoBounds, int mapW, int localX, int localY,
		int localW, int localH, int minMapX, int minMapY, int spanX, int spanY, size_t maxBufBytes) noexcept;

	namespace
	{
		constexpr uint32_t DefaultTacticalCadence = 45u;
		constexpr uint32_t DefaultProductionCadence = 30u;
		constexpr uint32_t DefaultFullStalemateFrames = 9000u;
		constexpr size_t LatencyRingCapacity = 128u;
		constexpr size_t TelemetryJsonBufBytes = 260000u;
		constexpr int TelemetrySightGridSide = 128;
		constexpr size_t TelemetrySightGridBytes = static_cast<size_t>(TelemetrySightGridSide * TelemetrySightGridSide) / 8u;
		constexpr int TelemetryVisionSide = 512;
		constexpr size_t TelemetryVisionCells = static_cast<size_t>(TelemetryVisionSide * TelemetryVisionSide);
		constexpr int TelemetryProductionSteps = 54;
		constexpr int RadarNavalFlag = 16;
		constexpr size_t TelemetrySwStrikeRingCapacity = 16u;
		constexpr int32_t TelemetrySwStrikeWindowFrames = 9000;

		struct TelemetrySwStrikeEntry
		{
			uint32_t Seq { 0u };
			int32_t Frame { 0 };
			int32_t HouseIdx { -1 };
			char Id[32] {};
			char Name[48] {};
			CellStruct Cell { CellStruct::Empty };
		};

		struct TelemetryOreField
		{
			CellStruct Cell { CellStruct::Empty };
			CellStruct TreeCell { CellStruct::Empty };
			int32_t OreCells { 0 };
			bool HasSpawnerTree { false };
		};

		struct HouseMatchCounters
		{
			uint32_t EpisodeStepIdx { 0u };
			uint32_t SurvivedFrames { 0u };
			int32_t TotalValueKilled { 0 };
			int32_t TotalValueLost { 0 };
			int32_t EnemyProdDestroyedVal { 0 };
			int32_t OwnProdLostVal { 0 };
			int32_t TotalOreHarvested { 0 };
			uint32_t UnitsBuilt[5] {};
			uint32_t TacticalSteps { 0u };
			uint32_t ProdSteps { 0u };
			uint32_t StuckUnitTicks { 0u };
			uint32_t BlackoutTicks { 0u };
			uint32_t ZeroIncomeTicks { 0u };

			// Step deltas consumed and cleared on each logged V2RolloutStep
			int32_t DeltaKilled { 0 };
			int32_t DeltaLost { 0 };
			int32_t DeltaEnemyProd { 0 };
			int32_t DeltaOwnProd { 0 };
			int32_t DeltaOre { 0 };
		};

		struct RuntimeState
		{
			bool Active { false };
			bool ConflictRefused { false };
			bool EarlyBootstrapped { false };
			bool ControlLoaded { false };
			bool MatchFinalized { false };
			bool LoadedFromSave { false };
			bool SavedGameReadOk { false };
			bool TraceDesync { false };
			int32_t MatchSerial { 0 };
			int32_t SyncLoggedMatchSerial { -1 };

			V2ControlShm Control {};
			V2BrainSlotBuffer BrainSlots[2] {};
			uint8_t BrainRefusalCode[2] {};
			uint8_t RuntimeErrorCode[2] {};

			uint64_t RulesSignature { 0ULL };
			uint64_t FeatureSchemaHash { 0ULL };
			uint32_t EffectiveMaxFrames { 0u };
			uint32_t EffectiveStalemateFrames { 0u };

			std::array<bool, MAX_HOUSES> HouseAssignedToV2 {};
			std::array<int8_t, MAX_HOUSES> HousePolicySlot {};
			std::array<V2SideKind, MAX_HOUSES> HouseSideKind {};
			std::array<HouseMatchCounters, MAX_HOUSES> HouseCounters {};

			// Flat lookup from (queueKind, engineTypeIdx) -> V2TypeTraitEntry index (-1 if absent)
			std::vector<int16_t> TypeTableLookup[5];
			uint32_t TypeTableCount { 0u };

			// Produced object FATE records flushed at match end
			std::vector<V2UnitFateRecord> Fates;
			std::unordered_map<DWORD, size_t> FateIndexByUid;

			// Non-deterministic telemetry-only timing and FPS counters
			int LastCombatFrame { 0 };
			int LastTotalKillsAndCaptures { 0 };
			DWORD LastFpsTick { 0u };
			uint32_t FramesSinceFpsTick { 0u };
			uint32_t MeasuredFps { 0u };
			std::array<uint32_t, LatencyRingCapacity> LatencyRing {};
			uint32_t LatencyWriteCount { 0u };
			int32_t OreCacheMatchSerial { -1 };
			int32_t OreCacheFrame { -100000 };
			std::vector<TelemetryOreField> CachedOreFields;
			std::vector<uint8_t> TelemetrySightBits;
			std::vector<uint8_t> TelemetryGapBits;
			std::vector<uint8_t> TelemetryExploredBits;
			std::array<int, 8> TelemetryViewerHouseIdx {};
			std::array<uint8_t, TelemetrySightGridBytes> SightBitScratch {};
			std::array<uint8_t, TelemetrySightGridBytes> ExploredBitScratch {};
			std::array<TelemetrySwStrikeEntry, TelemetrySwStrikeRingCapacity> TelemetrySwStrikes {};
			uint32_t TelemetrySwStrikeWriteSeq { 0u };
			std::string TelemetryJsonScratch;
		};

		RuntimeState State {};

		bool ReadEnvString(const char* pName, char* pOut, size_t outSize) noexcept
		{
			if (!pName || !pOut || outSize == 0)
				return false;

			pOut[0] = '\0';
			const DWORD len = GetEnvironmentVariableA(pName, pOut, static_cast<DWORD>(outSize));
			return len > 0u && len < outSize;
		}

		bool ReadEnvBoolFlag(const char* pName) noexcept
		{
			char buf[16] {};

			if (!ReadEnvString(pName, buf, sizeof(buf)))
				return false;

			return buf[0] == '1' || _stricmp(buf, "true") == 0;
		}

		bool ReadEnvU64(const char* pName, uint64_t& outVal) noexcept
		{
			char buf[64] {};

			if (!ReadEnvString(pName, buf, sizeof(buf)))
				return false;

			char* pEnd = nullptr;
			const unsigned long long parsed = std::strtoull(buf, &pEnd, 0);

			if (pEnd == buf)
				return false;

			outVal = static_cast<uint64_t>(parsed);
			return true;
		}

		bool HasV1TrainingFlagsOnCmdOrEnv() noexcept
		{
			if (NeuralAI::HeadlessMode || NeuralAI::TrainingMode)
				return true;

			const char* pCmd = GetCommandLineA();

			if (pCmd)
			{
				if (std::strstr(pCmd, "-TRAIN_HEADLESS") != nullptr
					|| std::strstr(pCmd, "-TrainHeadless") != nullptr
					|| std::strstr(pCmd, "-TrainSlot=") != nullptr)
				{
					return true;
				}
			}

			char envBuf[16] {};

			if (ReadEnvString("PHOBOS_HEADLESS", envBuf, sizeof(envBuf)) && envBuf[0] != '0')
				return true;

			return false;
		}

		void RejectV1V2Conflict() noexcept
		{
			State.ConflictRefused = true;
			State.Active = false;
			V2HeadlessMode = false;
			V2TrainSlot = -1;
			NeuralAI::V2ExclusiveHeadless = false;
			Debug::Log("[NeuralAIv2] FATAL: Conflicting v1 and v2 headless/slot flags detected; refusing v2 activation.\n");
		}

		void FeedFnvBytes(uint64_t& hash, const void* pData, size_t len) noexcept
		{
			const uint8_t* pBytes = static_cast<const uint8_t*>(pData);

			for (size_t i = 0; i < len; ++i)
			{
				hash ^= static_cast<uint64_t>(pBytes[i]);
				hash *= 1099511628211ULL;
			}
		}

		template <typename T>
		void FeedFnvVal(uint64_t& hash, const T& val) noexcept
		{
			FeedFnvBytes(hash, &val, sizeof(T));
		}

		uint64_t ComputeV2RulesSignature() noexcept
		{
			uint64_t hash = 14695981039346656037ULL;
			auto const pRules = RulesClass::Instance;

			if (!pRules)
				return hash;

			FeedFnvVal(hash, pRules->HarvestersPerRefinery[0]);
			FeedFnvVal(hash, pRules->AISlaveMinerNumber[0]);
			FeedFnvVal(hash, pRules->PowerSurplus);

			for (auto const pBld : BuildingTypeClass::Array)
			{
				if (!pBld)
					continue;

				FeedFnvVal(hash, pBld->Cost);
				FeedFnvVal(hash, pBld->Strength);
				FeedFnvVal(hash, pBld->TechLevel);
				FeedFnvVal(hash, pBld->PowerBonus);
				FeedFnvVal(hash, pBld->PowerDrain);
				FeedFnvVal(hash, pBld->GetOwners());
			}

			for (auto const pUnit : UnitTypeClass::Array)
			{
				if (!pUnit)
					continue;

				FeedFnvVal(hash, pUnit->Cost);
				FeedFnvVal(hash, pUnit->Strength);
				FeedFnvVal(hash, pUnit->Speed);
				FeedFnvVal(hash, pUnit->TechLevel);
				FeedFnvVal(hash, pUnit->GetOwners());
			}

			for (auto const pInf : InfantryTypeClass::Array)
			{
				if (!pInf)
					continue;

				FeedFnvVal(hash, pInf->Cost);
				FeedFnvVal(hash, pInf->Strength);
				FeedFnvVal(hash, pInf->TechLevel);
				FeedFnvVal(hash, pInf->GetOwners());
			}

			for (auto const pAir : AircraftTypeClass::Array)
			{
				if (!pAir)
					continue;

				FeedFnvVal(hash, pAir->Cost);
				FeedFnvVal(hash, pAir->Strength);
				FeedFnvVal(hash, pAir->TechLevel);
				FeedFnvVal(hash, pAir->GetOwners());
			}

			return hash;
		}

		uint8_t QueueKindForTechnoType(const TechnoTypeClass* pType) noexcept
		{
			if (!pType)
				return 0u;

			switch (pType->WhatAmI())
			{
			case AbstractType::BuildingType:
				return 0u;
			case AbstractType::InfantryType:
				return 1u;
			case AbstractType::UnitType:
				return pType->Naval ? 3u : 2u;
			case AbstractType::AircraftType:
				return 4u;
			default:
				return 0u;
			}
		}

		bool IsProductionOrKeyBuilding(const BuildingTypeClass* pBld) noexcept
		{
			if (!pBld)
				return false;

			return pBld->ConstructionYard
				|| pBld->Factory != AbstractType::None
				|| pBld->Helipad
				|| pBld->Refinery
				|| pBld->ResourceDestination
				|| pBld->Radar
				|| (pBld->TechLevel >= 6 && !pBld->IsBaseDefense && pBld->Cost >= 1500);
		}

		uint32_t ComputeTypeTraitFlags(const TechnoTypeClass* pType) noexcept
		{
			uint32_t flags = 0u;

			if (!pType)
				return flags;

			if (pType->WhatAmI() == AbstractType::BuildingType)
			{
				auto const pBld = static_cast<const BuildingTypeClass*>(pType);

				if (pBld->Factory != AbstractType::None || pBld->Helipad)
					flags |= 1u << 0;

				if (pBld->ConstructionYard)
					flags |= 1u << 1;

				if (pBld->Refinery || pBld->ResourceDestination)
					flags |= 1u << 2;

				if (pBld->IsBaseDefense)
					flags |= 1u << 3;

				if (pBld->Radar || (pBld->TechLevel >= 6 && !pBld->IsBaseDefense && pBld->Cost >= 1500))
					flags |= 1u << 4;

				if (pBld->SuperWeapon >= 0)
					flags |= 1u << 5;
			}
			else
			{
				if (pType->ResourceGatherer)
					flags |= 1u << 6;

				if (pType->WhatAmI() == AbstractType::UnitType)
				{
					auto const pUnit = static_cast<const UnitTypeClass*>(pType);

					if (pUnit->Harvester)
						flags |= 1u << 6;

					if (pUnit->Passengers >= 3 && !pUnit->OpenTopped)
						flags |= 1u << 7;
				}
				else if (pType->WhatAmI() == AbstractType::AircraftType)
				{
					auto const pAir = static_cast<const AircraftTypeClass*>(pType);

					if (pAir->Carryall || pAir->Passengers >= 3)
						flags |= 1u << 7;
				}
			}

			return flags;
		}

		void PopulateTypeTableForMatch() noexcept
		{
			for (int q = 0; q < 5; ++q)
				State.TypeTableLookup[q].clear();

			State.TypeTableLookup[0].assign(static_cast<size_t>(std::max(0, BuildingTypeClass::Array.Count)), -1);
			State.TypeTableLookup[1].assign(static_cast<size_t>(std::max(0, InfantryTypeClass::Array.Count)), -1);
			State.TypeTableLookup[2].assign(static_cast<size_t>(std::max(0, UnitTypeClass::Array.Count)), -1);
			State.TypeTableLookup[3].assign(static_cast<size_t>(std::max(0, UnitTypeClass::Array.Count)), -1);
			State.TypeTableLookup[4].assign(static_cast<size_t>(std::max(0, AircraftTypeClass::Array.Count)), -1);

			uint32_t tableIdx = 0u;
			uint16_t typeCounts[4] {};

			auto emitType = [&](uint8_t queueKind, int engineIdx, const TechnoTypeClass* pType)
			{
				if (!pType || tableIdx >= MAX_TYPE_TABLE)
					return;

				if (engineIdx < 0 || static_cast<size_t>(engineIdx) >= State.TypeTableLookup[queueKind].size())
					return;

				State.TypeTableLookup[queueKind][static_cast<size_t>(engineIdx)] = static_cast<int16_t>(tableIdx);

				if (IsRolloutOpen())
				{
					V2TypeTraitEntry entry {};
					entry.QueueKind = queueKind;
					entry.FunctionalRole = static_cast<uint8_t>(GetCachedRoleId(pType));
					entry.EngineTypeIdx = static_cast<int16_t>(engineIdx);
					entry.Cost = pType->Cost;
					entry.Flags = ComputeTypeTraitFlags(pType);

					if (pType->ID && pType->ID[0])
						std::strncpy(entry.TypeId, pType->ID, sizeof(entry.TypeId) - 1u);

					ComputeTypeStaticTraitsQ10(pType, entry.StaticTraitsQ10);
					WriteRolloutTypeEntry(tableIdx, entry);
				}

				tableIdx++;
			};

			for (int i = 0; i < BuildingTypeClass::Array.Count && tableIdx < MAX_TYPE_TABLE; ++i)
			{
				auto const pBld = BuildingTypeClass::Array.GetItem(i);

				if (!pBld || pBld->Insignificant || pBld->InvisibleInGame || pBld->Wall)
					continue;

				emitType(0u, i, pBld);
				typeCounts[0]++;
			}

			for (int i = 0; i < InfantryTypeClass::Array.Count && tableIdx < MAX_TYPE_TABLE; ++i)
			{
				auto const pInf = InfantryTypeClass::Array.GetItem(i);

				if (!pInf || pInf->Insignificant)
					continue;

				emitType(1u, i, pInf);
				typeCounts[1]++;
			}

			for (int i = 0; i < UnitTypeClass::Array.Count && tableIdx < MAX_TYPE_TABLE; ++i)
			{
				auto const pUnit = UnitTypeClass::Array.GetItem(i);

				if (!pUnit || pUnit->Insignificant)
					continue;

				emitType(pUnit->Naval ? 3u : 2u, i, pUnit);
				typeCounts[2]++;
			}

			for (int i = 0; i < AircraftTypeClass::Array.Count && tableIdx < MAX_TYPE_TABLE; ++i)
			{
				auto const pAir = AircraftTypeClass::Array.GetItem(i);

				if (!pAir || pAir->Insignificant)
					continue;

				emitType(4u, i, pAir);
				typeCounts[3]++;
			}

			State.TypeTableCount = tableIdx;

			if (IsRolloutOpen())
				CommitRolloutTypeTable(tableIdx, typeCounts);
		}

		void ApplyEnvControlDefaults(V2ControlShm& ctrl) noexcept
		{
			std::memset(&ctrl, 0, sizeof(V2ControlShm));
			std::memcpy(ctrl.Magic, "PHV2CTL\0", 8);
			ctrl.AbiVersion = SHM_ABI_VERSION;
			ctrl.TotalBytes = sizeof(V2ControlShm);
			ctrl.SlotIndex = (V2TrainSlot >= 0) ? static_cast<uint32_t>(V2TrainSlot) : 0u;
			ctrl.Mode = static_cast<uint8_t>(V2HeadlessMode ? V2RunMode::TrainFull : V2RunMode::DeployVisible);
			ctrl.SideKind[0] = static_cast<uint8_t>(V2SideKind::V2PolicySlot0);
			ctrl.SideKind[1] = static_cast<uint8_t>(V2SideKind::V2PolicySlot1);
			ctrl.RecordRollout = ReadEnvBoolFlag("PHOBOS_V2_ROLLOUT_SHM") ? 1u : 0u;
			ctrl.RecordSidesMask = 0x03u;
			ctrl.TraceDesync = ReadEnvBoolFlag("PHOBOS_V2_TRACE_DESYNC") ? 1u : 0u;
			ctrl.TacticalTickCadence = DefaultTacticalCadence;
			ctrl.ProductionTickCadence = DefaultProductionCadence;
			ctrl.SideDifficultyOverride[0] = -1;
			ctrl.SideDifficultyOverride[1] = -1;
			std::memset(ctrl.HousePolicyMap, 0xFF, sizeof(ctrl.HousePolicyMap));
			std::snprintf(ctrl.V1FrozenDir, sizeof(ctrl.V1FrozenDir), "Resources\\AI_v1_frozen");

			char modeBuf[32] {};

			if (ReadEnvString("PHOBOS_V2_MODE", modeBuf, sizeof(modeBuf)))
			{
				if (_stricmp(modeBuf, "curriculum") == 0 || std::strcmp(modeBuf, "1") == 0)
					ctrl.Mode = static_cast<uint8_t>(V2RunMode::TrainCurriculum);
				else if (_stricmp(modeBuf, "full") == 0 || std::strcmp(modeBuf, "2") == 0)
					ctrl.Mode = static_cast<uint8_t>(V2RunMode::TrainFull);
				else if (_stricmp(modeBuf, "eval") == 0 || std::strcmp(modeBuf, "3") == 0)
					ctrl.Mode = static_cast<uint8_t>(V2RunMode::EvalAB);
				else if (_stricmp(modeBuf, "desync") == 0 || std::strcmp(modeBuf, "4") == 0)
					ctrl.Mode = static_cast<uint8_t>(V2RunMode::DesyncLAN);
				else if (_stricmp(modeBuf, "deploy") == 0 || std::strcmp(modeBuf, "5") == 0)
					ctrl.Mode = static_cast<uint8_t>(V2RunMode::DeployVisible);
			}

			uint64_t val = 0ULL;

			if (ReadEnvU64("PHOBOS_V2_SCENARIO_ID", val) && val <= 22ULL)
				ctrl.ScenarioId = static_cast<uint16_t>(val);

			if (ReadEnvU64("PHOBOS_V2_SCENARIO_SEED", val))
				ctrl.ScenarioSeed = val;

			if (ReadEnvU64("PHOBOS_V2_MAX_FRAMES", val) && val <= 0xFFFFFFFFULL)
				ctrl.MaxFrames = static_cast<uint32_t>(val);

			if (ctrl.ScenarioId > 0u)
			{
				ctrl.ScenarioFlags |= 1u;
				ctrl.NoCombatStalemateFrames = 0u;
			}
			else if (V2HeadlessMode)
			{
				ctrl.NoCombatStalemateFrames = DefaultFullStalemateFrames;
			}
		}

		void TryLoadFallbackDiskBrains() noexcept
		{
			if (State.BrainSlots[0].Loaded)
				return;

			char modelDir[MAX_PATH] {};
			std::vector<std::string> candidates;

			if (ReadEnvString("PHOBOS_V2_MODEL_DIR", modelDir, sizeof(modelDir)))
			{
				candidates.push_back(std::string(modelDir) + "\\ai_v2_brain.bin");
				candidates.push_back(std::string(modelDir) + "\\v2_champion.bin");
			}

			candidates.push_back("Resources\\AIv2\\ai_v2_brain.bin");
			candidates.push_back("Resources\\AIv2\\v2_champion.bin");
			candidates.push_back("AIv2\\ai_v2_brain.bin");
			candidates.push_back("AIv2\\v2_champion.bin");

			for (const std::string& path : candidates)
			{
				if (LoadBrainFromFile(path.c_str(), State.BrainSlots[0]))
				{
					Debug::Log("[NeuralAIv2] Loaded PHV2BRN slot 0 from %s (%u bytes, fnv=%016llX).\n",
						path.c_str(), static_cast<uint32_t>(State.BrainSlots[0].Bytes.size()), State.BrainSlots[0].Fnv1a64);
					break;
				}
			}
		}

		bool ShouldEnableV2FromRulesOrSpawn() noexcept
		{
			auto const pRulesExt = RulesExt::Global();
			int desiredVer = pRulesExt ? pRulesExt->NeuralAI_Version.Get() : 1;
			const bool neuralEnabled = !pRulesExt || pRulesExt->NeuralAI_Enabled.Get();
			const int spawnVer = static_cast<int>(GetPrivateProfileIntA("Settings", "NeuralAIVersion", -1, ".\\spawn.ini"));

			if (spawnVer >= 0 && spawnVer <= 2)
				desiredVer = spawnVer;

			return neuralEnabled && desiredVer == 2;
		}

		void AssignHousesToV2ForMatch() noexcept
		{
			int activeAiCount = 0;
			HouseClass* pFirstAi = nullptr;

			auto isAssignableAiHouse = [](const HouseClass* pHouse) noexcept -> bool
			{
				if (!pHouse || pHouse->IsControlledByHuman() || pHouse->IsNeutral()
					|| NeuralAI::IsSpectatorHouse(pHouse) || pHouse->Defeated)
				{
					return false;
				}

				if (pHouse->Type && pHouse->Type->MultiplayPassive)
					return false;

				return true;
			};

			for (auto const pHouse : HouseClass::Array)
			{
				if (!isAssignableAiHouse(pHouse))
					continue;

				if (pHouse->ArrayIndex < 0 || pHouse->ArrayIndex >= static_cast<int>(MAX_HOUSES))
					continue;

				const size_t h = static_cast<size_t>(pHouse->ArrayIndex);
				activeAiCount++;
				int pSlot = 0;

				if (State.ControlLoaded && State.Control.HousePolicyMap[h] <= 1u)
				{
					pSlot = static_cast<int>(State.Control.HousePolicyMap[h]);
				}
				else if (!V2HeadlessMode && !State.ControlLoaded)
				{
					pSlot = 0;
				}
				else if (!pFirstAi)
				{
					pFirstAi = pHouse;
					pSlot = 0;
				}
				else if (pHouse->IsAlliedWith(pFirstAi))
				{
					pSlot = 0;
				}
				else
				{
					bool alliedSlot0 = false;
					bool alliedSlot1 = false;

					for (auto const pPrev : HouseClass::Array)
					{
						if (!pPrev || pPrev == pHouse || !isAssignableAiHouse(pPrev))
							continue;

						if (pPrev->ArrayIndex >= pHouse->ArrayIndex)
							break;

						if (pHouse->IsAlliedWith(pPrev) && pPrev->ArrayIndex >= 0
							&& pPrev->ArrayIndex < static_cast<int>(MAX_HOUSES))
						{
							if (State.HousePolicySlot[static_cast<size_t>(pPrev->ArrayIndex)] == 0)
								alliedSlot0 = true;
							else if (State.HousePolicySlot[static_cast<size_t>(pPrev->ArrayIndex)] == 1)
								alliedSlot1 = true;
						}
					}

					if (alliedSlot0)
						pSlot = 0;
					else if (alliedSlot1)
						pSlot = 1;
					else
						pSlot = (activeAiCount - 1) % 2;
				}

				State.HousePolicySlot[h] = static_cast<int8_t>(pSlot);

				if (auto const pExt = HouseExt::TryFetch(pHouse))
					pExt->NeuralAI_PolicySlot = pSlot;

				if (State.ControlLoaded && State.Control.SideDifficultyOverride[pSlot] >= 0
					&& State.Control.SideDifficultyOverride[pSlot] <= 2)
				{
					pHouse->AIDifficulty = static_cast<AIDifficulty>(State.Control.SideDifficultyOverride[pSlot]);
				}

				const V2SideKind kind = static_cast<V2SideKind>(State.Control.SideKind[pSlot]);
				State.HouseSideKind[h] = kind;

				const bool assignV2 = State.Active && NeuralAI::IsEnabledForHouse(pHouse)
					&& (kind == V2SideKind::V2PolicySlot0 || kind == V2SideKind::V2PolicySlot1);
				State.HouseAssignedToV2[h] = assignV2;

				const uint8_t brainSlot = (kind == V2SideKind::V2PolicySlot1 && HasLoadedBrainForSlot(1)) ? 1u : 0u;
				SetHouseCommanderConfig(pHouse->ArrayIndex, assignV2, brainSlot);
			}
		}

		int32_t ComputeHouseNetWorth(const HouseClass* pHouse) noexcept
		{
			if (!pHouse)
				return 0;

			const int32_t rawCash = std::max<int32_t>(0, static_cast<int32_t>(pHouse->Available_Money()));
			int32_t total = (rawCash <= 1500)
				? rawCash
				: static_cast<int32_t>(1500LL + (static_cast<int64_t>(rawCash - 1500) * 4LL) / 10LL);

			for (auto const pTechno : TechnoClass::Array)
			{
				if (!pTechno || !pTechno->IsAlive || pTechno->InLimbo || pTechno->Owner != pHouse)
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

					total += technoVal;
				}
			}

			for (auto const pFac : FactoryClass::Array)
			{
				if (!pFac || pFac->Owner != pHouse || !pFac->Object || !pFac->Object->InLimbo)
					continue;

				auto const pType = pFac->Object->GetTechnoType();

				if (!pType)
					continue;

				const int32_t totalCost = (pFac->OriginalBalance > 0)
					? static_cast<int32_t>(pFac->OriginalBalance)
					: std::max<int32_t>(0, pType->GetActualCost(pFac->Owner));

				if (totalCost > 0)
					total += std::clamp<int32_t>(totalCost - pFac->Balance, 0, totalCost);
			}

			return total;
		}

		int32_t ComputeHouseScore(const HouseClass* pHouse) noexcept
		{
			if (!pHouse)
				return 0;

			return ComputeHouseNetWorth(pHouse)
				+ (pHouse->TotalKilledUnits * 250)
				+ (pHouse->TotalKilledBuildings * 600);
		}

		void ComputeInferenceLatencyStats(uint32_t& outAvgUs, uint32_t& outP99Us) noexcept
		{
			const uint32_t count = std::min<uint32_t>(State.LatencyWriteCount, static_cast<uint32_t>(LatencyRingCapacity));

			if (count == 0u)
			{
				outAvgUs = 0u;
				outP99Us = 0u;
				return;
			}

			std::array<uint32_t, LatencyRingCapacity> sorted {};
			uint64_t sum = 0ULL;

			for (uint32_t i = 0u; i < count; ++i)
			{
				sorted[i] = State.LatencyRing[i];
				sum += sorted[i];
			}

			std::sort(sorted.begin(), sorted.begin() + static_cast<ptrdiff_t>(count));
			outAvgUs = static_cast<uint32_t>(sum / count);
			const uint32_t p99Idx = std::min<uint32_t>(count - 1u, (count * 99u) / 100u);
			outP99Us = sorted[p99Idx];
		}

		void AppendJsonEscaped(std::string& out, const char* pStr) noexcept
		{
			out.push_back('"');

			if (pStr)
			{
				for (const unsigned char* p = reinterpret_cast<const unsigned char*>(pStr); *p != 0u; ++p)
				{
					const unsigned char c = *p;

					if (c == '"' || c == '\\')
					{
						out.push_back('\\');
						out.push_back(static_cast<char>(c));
					}
					else if (c >= 0x20u && c != 0x7Fu)
					{
						out.push_back(static_cast<char>(c));
					}
				}
			}

			out.push_back('"');
		}

		void AppendBase64(std::string& out, const uint8_t* pData, size_t size) noexcept
		{
			static constexpr char Alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

			if (!pData || size == 0u)
				return;

			for (size_t i = 0u; i < size; i += 3u)
			{
				const uint32_t b0 = pData[i];
				const uint32_t b1 = (i + 1u < size) ? pData[i + 1u] : 0u;
				const uint32_t b2 = (i + 2u < size) ? pData[i + 2u] : 0u;
				const uint32_t chunk = (b0 << 16) | (b1 << 8) | b2;

				out.push_back(Alphabet[(chunk >> 18) & 63u]);
				out.push_back(Alphabet[(chunk >> 12) & 63u]);
				out.push_back((i + 1u < size) ? Alphabet[(chunk >> 6) & 63u] : '=');
				out.push_back((i + 2u < size) ? Alphabet[chunk & 63u] : '=');
			}
		}

		const char* PrimitiveShortName(V2PrimitiveId id) noexcept
		{
			switch (id)
			{
			case V2PrimitiveId::AttackZone:
				return "AttackZone";
			case V2PrimitiveId::HarassEcoZone:
				return "HarassEco";
			case V2PrimitiveId::DefendOrInterceptZone:
				return "DefendZone";
			case V2PrimitiveId::RetreatAndRegroup:
				return "Retreat";
			case V2PrimitiveId::ScoutZone:
				return "ScoutZone";
			case V2PrimitiveId::AmphibiousOrAirborneAssaultZone:
				return "AmphibAir";
			case V2PrimitiveId::AirStrikeZone:
				return "AirStrike";
			case V2PrimitiveId::NavalStrikeZone:
				return "NavalStrike";
			case V2PrimitiveId::SpecOpsZone:
				return "SpecOps";
			case V2PrimitiveId::ExpandOrFortifyZone:
				return "ExpandFortify";
			case V2PrimitiveId::SuperweaponStrikeZone:
				return "Superweapon";
			default:
				return "NoOp";
			}
		}

		struct RadarProjection
		{
			int MapW { 0 };
			int MapH { 0 };
			int LocalX { 0 };
			int LocalY { 0 };
			int LocalW { 0 };
			int LocalH { 0 };
			bool HasIsoBounds { false };
			int MinMapX { 0 };
			int MinMapY { 0 };
			int SpanX { 256 };
			int SpanY { 256 };

			static int64_t DivRoundNearest(int64_t num, int64_t den) noexcept
			{
				if (den <= 0LL)
					return 0LL;

				return (num >= 0LL) ? ((num + (den / 2LL)) / den) : ((num - (den / 2LL)) / den);
			}

			void ProjectTenths(CellStruct c, int& outRx10, int& outRy10) const noexcept
			{
				if (HasIsoBounds)
				{
					const int64_t isoX = static_cast<int64_t>(c.X) - static_cast<int64_t>(c.Y) + MapW - 1 - (2LL * LocalX);
					const int64_t isoY = static_cast<int64_t>(c.X) + static_cast<int64_t>(c.Y) - MapW - 1 - (2LL * LocalY);
					const int64_t denomW = std::max<int64_t>(1LL, 2LL * LocalW);
					const int64_t denomH = std::max<int64_t>(1LL, 2LL * LocalH);
					outRx10 = static_cast<int>(std::clamp<int64_t>(30LL + (isoX * 1210LL) / denomW, 20LL, 1250LL));
					outRy10 = static_cast<int>(std::clamp<int64_t>(30LL + (isoY * 1210LL) / denomH, 20LL, 1250LL));
				}
				else
				{
					const int64_t dx = static_cast<int64_t>(c.X) - MinMapX;
					const int64_t dy = static_cast<int64_t>(c.Y) - MinMapY;
					outRx10 = static_cast<int>(std::clamp<int64_t>(60LL + (dx * 1150LL) / std::max<int64_t>(1LL, SpanX), 40LL, 1230LL));
					outRy10 = static_cast<int>(std::clamp<int64_t>(60LL + (dy * 1150LL) / std::max<int64_t>(1LL, SpanY), 40LL, 1230LL));
				}
			}

			void AppendPair(std::string& out, CellStruct c) const noexcept
			{
				int rx10 = 0;
				int ry10 = 0;
				ProjectTenths(c, rx10, ry10);
				char buf[32] {};
				const int n = std::snprintf(buf, sizeof(buf), "%d.%d,%d.%d", rx10 / 10, rx10 % 10, ry10 / 10, ry10 % 10);

				if (n > 0)
					out.append(buf, static_cast<size_t>(n));
			}

			void AppendWithCell(std::string& out, CellStruct c) const noexcept
			{
				int rx10 = 0;
				int ry10 = 0;
				ProjectTenths(c, rx10, ry10);
				char buf[48] {};
				const int n = std::snprintf(buf, sizeof(buf), "%d.%d,%d.%d,%d,%d",
					rx10 / 10, rx10 % 10, ry10 / 10, ry10 % 10, static_cast<int>(c.X), static_cast<int>(c.Y));

				if (n > 0)
					out.append(buf, static_cast<size_t>(n));
			}

			CellStruct UnprojectPixelCenter(int px, int py) const noexcept
			{
				if (HasIsoBounds)
				{
					const int64_t diff = DivRoundNearest((2LL * px - 5LL) * (2LL * LocalW), 242LL) + (2LL * LocalX);
					const int64_t sum = DivRoundNearest((2LL * py - 5LL) * (2LL * LocalH), 242LL) + (2LL * LocalY);
					return CellStruct {
						static_cast<short>(DivRoundNearest(diff + sum + 2LL, 2LL)),
						static_cast<short>(DivRoundNearest(sum - diff + (2LL * MapW), 2LL))
					};
				}

				return CellStruct {
					static_cast<short>(MinMapX + DivRoundNearest((2LL * px - 11LL) * SpanX, 230LL)),
					static_cast<short>(MinMapY + DivRoundNearest((2LL * py - 11LL) * SpanY, 230LL))
				};
			}
		};

		void CopyAsciiSafeText(const char* pSrc, char* pDst, size_t dstCap) noexcept
		{
			if (!pDst || dstCap == 0u)
				return;

			size_t w = 0u;

			if (pSrc)
			{
				for (const unsigned char* p = reinterpret_cast<const unsigned char*>(pSrc); *p != 0u && (w + 1u) < dstCap; ++p)
				{
					if (*p >= 0x20u && *p != 0x7Fu)
						pDst[w++] = static_cast<char>(*p);
				}

				// Trim any incomplete trailing UTF-8 multi-byte sequence so truncated names stay valid UTF-8
				if (w > 0u && (static_cast<unsigned char>(pDst[w - 1u]) & 0x80u) != 0u)
				{
					size_t lead = w - 1u;

					while (lead > 0u && (static_cast<unsigned char>(pDst[lead]) & 0xC0u) == 0x80u)
						lead--;

					const unsigned char leadByte = static_cast<unsigned char>(pDst[lead]);
					size_t needed = 1u;

					if ((leadByte & 0xE0u) == 0xC0u)
						needed = 2u;
					else if ((leadByte & 0xF0u) == 0xE0u)
						needed = 3u;
					else if ((leadByte & 0xF8u) == 0xF0u)
						needed = 4u;
					else
						w = lead;

					if (w > lead && (w - lead) < needed)
						w = lead;
				}
			}

			pDst[w] = '\0';
		}

		void ExtractSuperweaponDisplayName(const SuperWeaponTypeClass* pType, char* pOut, size_t outCap) noexcept
		{
			if (!pOut || outCap == 0u)
				return;

			pOut[0] = '\0';

			if (!pType)
				return;

			if (pType->UIName && pType->UIName[0] != L'\0' && _wcsnicmp(pType->UIName, L"MISSING:", 8) != 0)
			{
				char utf8Buf[128] {};
				WideCharToMultiByte(CP_UTF8, 0u, pType->UIName, -1, utf8Buf, static_cast<int>(sizeof(utf8Buf)), nullptr, nullptr);
				utf8Buf[sizeof(utf8Buf) - 1u] = '\0';
				CopyAsciiSafeText(utf8Buf, pOut, outCap);
			}

			if (pOut[0] == '\0' && pType->Name[0] != '\0')
				CopyAsciiSafeText(pType->Name, pOut, outCap);

			if (pOut[0] == '\0')
				CopyAsciiSafeText(pType->ID, pOut, outCap);
		}

		bool IsInternalHiddenAutoFireSuperweapon(const SuperWeaponTypeClass* pType) noexcept
		{
			if (!pType)
				return true;

			auto const pSWExt = SWTypeExt::TryFetch(pType);

			if (!pSWExt)
				return false;

			if (!pSWExt->SW_ShowCameo && pSWExt->SW_AutoFire)
				return true;

			if (!pSWExt->LimboDelivery_Types.empty()
				|| !pSWExt->LimboKill_IDs.empty()
				|| !pSWExt->Convert_Pairs.empty())
			{
				return true;
			}

			return false;
		}

		void ResetTelemetrySwStrikes() noexcept
		{
			State.TelemetrySwStrikes.fill(TelemetrySwStrikeEntry {});
			State.TelemetrySwStrikeWriteSeq = 0u;
		}

		void RecordTelemetrySwStrike(const SuperClass* pSuper, CellStruct cell) noexcept
		{
			if (!pSuper || !pSuper->Type || !pSuper->Owner || !pSuper->Type->ID[0])
				return;

			if (cell == CellStruct::Empty || cell.X < 0 || cell.Y < 0)
				return;

			const HouseClass* pOwner = pSuper->Owner;

			if (pOwner->IsNeutral() || NeuralAI::IsSpectatorHouse(pOwner))
				return;

			if (pOwner->ArrayIndex < 0 || pOwner->ArrayIndex >= static_cast<int>(MAX_HOUSES))
				return;

			if (IsInternalHiddenAutoFireSuperweapon(pSuper->Type))
				return;

			const int32_t nowFrame = static_cast<int32_t>(std::max(0, Unsorted::CurrentFrame));
			const int32_t houseIdx = pOwner->ArrayIndex;

			if (State.TelemetrySwStrikeWriteSeq > 0u)
			{
				const TelemetrySwStrikeEntry& prev = State.TelemetrySwStrikes[
					static_cast<size_t>((State.TelemetrySwStrikeWriteSeq - 1u) % TelemetrySwStrikeRingCapacity)];

				if (prev.Frame == nowFrame && prev.HouseIdx == houseIdx && prev.Cell == cell
					&& std::strncmp(prev.Id, pSuper->Type->ID, sizeof(prev.Id) - 1u) == 0)
				{
					return;
				}
			}

			State.TelemetrySwStrikeWriteSeq++;
			const uint32_t seq = State.TelemetrySwStrikeWriteSeq;
			TelemetrySwStrikeEntry& dst = State.TelemetrySwStrikes[
				static_cast<size_t>((seq - 1u) % TelemetrySwStrikeRingCapacity)];

			dst = TelemetrySwStrikeEntry {};
			dst.Seq = seq;
			dst.Frame = nowFrame;
			dst.HouseIdx = houseIdx;
			CopyAsciiSafeText(pSuper->Type->ID, dst.Id, sizeof(dst.Id));
			ExtractSuperweaponDisplayName(pSuper->Type, dst.Name, sizeof(dst.Name));
			dst.Cell = cell;
		}

		int ComputeTechnoHealthPctInt(const TechnoClass* pTechno) noexcept
		{
			if (!pTechno)
				return -1;

			auto const pType = pTechno->GetTechnoType();

			if (!pType || pType->Strength <= 0)
				return 100;

			const int64_t num = static_cast<int64_t>(pTechno->Health) * 100LL + (static_cast<int64_t>(pType->Strength) / 2LL);
			return std::clamp<int>(static_cast<int>(num / static_cast<int64_t>(pType->Strength)), 0, 100);
		}

		RadarProjection BuildRadarProjection() noexcept
		{
			RadarProjection proj {};
			int minX = 99999;
			int maxX = -99999;
			int minY = 99999;
			int maxY = -99999;

			auto track = [&](CellStruct c)
			{
				if (c.X > 0 && c.Y > 0)
				{
					if (c.X < minX)
						minX = c.X;

					if (c.X > maxX)
						maxX = c.X;

					if (c.Y < minY)
						minY = c.Y;

					if (c.Y > maxY)
						maxY = c.Y;
				}
			};

			for (auto const pBld : BuildingClass::Array)
			{
				if (!pBld || pBld->InLimbo || !pBld->IsAlive || !pBld->Owner || !pBld->Type
					|| pBld->Type->InvisibleInGame || pBld->Owner->IsNeutral())
				{
					continue;
				}

				const CellStruct c = pBld->GetMapCoords();

				if (c.X > 1 || c.Y > 1)
					track(c);
			}

			for (auto const pUnit : UnitClass::Array)
			{
				if (pUnit && !pUnit->InLimbo && pUnit->IsAlive && pUnit->Owner && !pUnit->Owner->IsNeutral())
					track(pUnit->GetMapCoords());
			}

			for (auto const pInf : InfantryClass::Array)
			{
				if (pInf && !pInf->InLimbo && pInf->IsAlive && pInf->Owner && !pInf->Owner->IsNeutral())
					track(pInf->GetMapCoords());
			}

			if (minX > maxX)
			{
				proj.MinMapX = 0;
				proj.MinMapY = 0;
				proj.SpanX = 256;
				proj.SpanY = 256;
			}
			else
			{
				proj.MinMapX = std::max(0, minX - 10);
				proj.MinMapY = std::max(0, minY - 10);
				proj.SpanX = std::max(32, (maxX + 10) - proj.MinMapX);
				proj.SpanY = std::max(32, (maxY + 10) - proj.MinMapY);
			}

			proj.MapW = MapClass::Instance.MapRect.Width;
			proj.MapH = MapClass::Instance.MapRect.Height;
			proj.LocalX = MapClass::Instance.VisibleRect.X;
			proj.LocalY = MapClass::Instance.VisibleRect.Y;
			proj.LocalW = MapClass::Instance.VisibleRect.Width;
			proj.LocalH = MapClass::Instance.VisibleRect.Height;
			proj.HasIsoBounds = (proj.MapW > 0 && proj.LocalW > 0 && proj.LocalH > 0);
			return proj;
		}

		void RefreshCachedOreFields(int nowFrame) noexcept
		{
			if (nowFrame <= 0)
				return;

			if (State.OreCacheMatchSerial == State.MatchSerial && nowFrame >= State.OreCacheFrame
				&& (nowFrame - State.OreCacheFrame) < 900)
			{
				return;
			}

			State.OreCacheMatchSerial = State.MatchSerial;
			State.OreCacheFrame = nowFrame;
			State.CachedOreFields.clear();

			const int maxIso = MapClass::Instance.MapRect.Width + MapClass::Instance.MapRect.Height;
			const int right = std::clamp<int>((maxIso > 0) ? (maxIso + 8) : 255, 0, 255);
			const int bottom = right;

			for (int by = 0; by <= bottom; by += 12)
			{
				for (int bx = 0; bx <= right; bx += 12)
				{
					int oreCells = 0;
					int sumX = 0;
					int sumY = 0;
					bool hasTree = false;
					CellStruct treeCell { CellStruct::Empty };

					for (int y = by; y < by + 12 && y <= bottom; ++y)
					{
						for (int x = bx; x < bx + 12 && x <= right; ++x)
						{
							const CellStruct c { static_cast<short>(x), static_cast<short>(y) };
							auto const pCell = MapClass::Instance.TryGetCellAt(c);

							if (!pCell)
								continue;

							if (pCell->GetContainedTiberiumValue() > 0)
							{
								oreCells++;
								sumX += x;
								sumY += y;
							}

							if (!hasTree)
							{
								if (auto const pTerr = pCell->GetTerrain(false))
								{
									if (pTerr->IsAlive && pTerr->Type && pTerr->Type->SpawnsTiberium)
									{
										hasTree = true;
										treeCell = c;
									}
								}
							}
						}
					}

					if (oreCells < 4 && !hasTree)
						continue;

					TelemetryOreField field {};
					field.Cell = (oreCells > 0)
						? CellStruct { static_cast<short>(sumX / oreCells), static_cast<short>(sumY / oreCells) }
						: treeCell;
					field.TreeCell = treeCell;
					field.OreCells = oreCells;
					field.HasSpawnerTree = hasTree;
					State.CachedOreFields.push_back(field);

					if (State.CachedOreFields.size() >= 120u)
						return;
				}
			}
		}

		void StampTelemetryBitCircle(std::vector<uint8_t>& grid, CellStruct center, int radius, uint8_t bitMask) noexcept
		{
			if (bitMask == 0u || radius <= 0 || grid.size() != TelemetryVisionCells)
				return;

			const int r = std::clamp(radius, 1, 24);
			const int r2 = r * r;
			const int cy = static_cast<int>(center.Y);
			const int cx = static_cast<int>(center.X);
			const int y0 = std::max(0, cy - r);
			const int y1 = std::min(TelemetryVisionSide - 1, cy + r);

			for (int y = y0; y <= y1; ++y)
			{
				const int dy = y - cy;
				const int rem = r2 - (dy * dy);
				int dxMax = 0;

				while ((dxMax + 1) * (dxMax + 1) <= rem)
					dxMax++;

				const int x0 = std::max(0, cx - dxMax);
				const int x1 = std::min(TelemetryVisionSide - 1, cx + dxMax);
				uint8_t* pRow = grid.data() + (static_cast<size_t>(y) * TelemetryVisionSide);

				for (int x = x0; x <= x1; ++x)
					pRow[x] |= bitMask;
			}
		}

		void UpdateTelemetryVisionGrids(const std::vector<const HouseClass*>& viewers, bool rebuildSightAndGap) noexcept
		{
			if (State.TelemetryExploredBits.size() != TelemetryVisionCells)
				State.TelemetryExploredBits.assign(TelemetryVisionCells, 0u);

			State.TelemetryViewerHouseIdx.fill(-1);

			for (size_t v = 0u; v < viewers.size() && v < 8u; ++v)
				State.TelemetryViewerHouseIdx[v] = viewers[v]->ArrayIndex;

			if (rebuildSightAndGap)
			{
				State.TelemetrySightBits.assign(TelemetryVisionCells, 0u);
				State.TelemetryGapBits.assign(TelemetryVisionCells, 0u);
			}

			uint8_t clearAllMask = 0u;

			for (size_t v = 0u; v < viewers.size() && v < 8u; ++v)
			{
				if (viewers[v]->MapIsClear)
					clearAllMask |= static_cast<uint8_t>(1u << v);
			}

			if (clearAllMask != 0u)
			{
				for (size_t i = 0u; i < TelemetryVisionCells; ++i)
					State.TelemetryExploredBits[i] |= clearAllMask;
			}

			for (auto const pTechno : TechnoClass::Array)
			{
				if (!pTechno || !pTechno->IsAlive || pTechno->InLimbo || !pTechno->Owner || pTechno->Owner->IsNeutral())
					continue;

				auto const pType = pTechno->GetTechnoType();

				if (!pType)
					continue;

				const int sight = std::clamp(pType->Sight, 0, 20);

				if (sight <= 0)
					continue;

				uint8_t mask = 0u;

				for (size_t v = 0u; v < viewers.size() && v < 8u; ++v)
				{
					if (pTechno->Owner == viewers[v] || viewers[v]->IsAlliedWith(pTechno->Owner))
						mask |= static_cast<uint8_t>(1u << v);
				}

				if (mask == 0u)
					continue;

				const CellStruct c = pTechno->GetMapCoords();
				StampTelemetryBitCircle(State.TelemetryExploredBits, c, sight, mask);

				if (rebuildSightAndGap)
					StampTelemetryBitCircle(State.TelemetrySightBits, c, sight, mask);
			}

			if (rebuildSightAndGap)
			{
				for (auto const pBld : BuildingClass::Array)
				{
					if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Owner || !pBld->Type
						|| !pBld->Type->GapGenerator || !pBld->HasPower || pBld->IsUnderEMP())
					{
						continue;
					}

					const int gapRadius = std::clamp<int>(static_cast<int>(pBld->Type->GapRadiusInCells), 0, 24);

					if (gapRadius <= 0)
						continue;

					uint8_t enemyMask = 0u;

					for (size_t v = 0u; v < viewers.size() && v < 8u; ++v)
					{
						if (pBld->Owner != viewers[v] && !viewers[v]->IsAlliedWith(pBld->Owner))
							enemyMask |= static_cast<uint8_t>(1u << v);
					}

					if (enemyMask != 0u)
						StampTelemetryBitCircle(State.TelemetryGapBits, pBld->GetMapCoords(), gapRadius, enemyMask);
				}
			}
		}

		void ClearTelemetryExploredForHouse(const HouseClass* pHouse) noexcept
		{
			if (State.TelemetryExploredBits.size() != TelemetryVisionCells)
				return;

			if (!pHouse)
			{
				std::memset(State.TelemetryExploredBits.data(), 0, State.TelemetryExploredBits.size());
				return;
			}

			for (size_t v = 0u; v < 8u; ++v)
			{
				if (State.TelemetryViewerHouseIdx[v] == pHouse->ArrayIndex)
				{
					const uint8_t keepMask = static_cast<uint8_t>(~(1u << v));

					for (uint8_t& cellBits : State.TelemetryExploredBits)
						cellBits &= keepMask;

					break;
				}
			}
		}

		void RevealTelemetryExploredForHouse(const HouseClass* pHouse, const CoordStruct& coords, int radius) noexcept
		{
			if (!pHouse || radius == 0 || State.TelemetryExploredBits.size() != TelemetryVisionCells)
				return;

			uint8_t bit = 0u;

			for (size_t v = 0u; v < 8u; ++v)
			{
				if (State.TelemetryViewerHouseIdx[v] == pHouse->ArrayIndex)
				{
					bit = static_cast<uint8_t>(1u << v);
					break;
				}
			}

			if (bit == 0u)
				return;

			if (radius < 0)
			{
				for (uint8_t& cellBits : State.TelemetryExploredBits)
					cellBits |= bit;

				return;
			}

			StampTelemetryBitCircle(State.TelemetryExploredBits, CellClass::Coord2Cell(coords), radius, bit);
		}

		uint32_t ComputeTelemetrySeenMask(CellStruct cell, const HouseClass* pOwner,
			const std::vector<const HouseClass*>& viewers, bool fogMatch) noexcept
		{
			uint32_t mask = 0u;
			const bool validCell = (cell.X >= 0 && cell.X < TelemetryVisionSide && cell.Y >= 0 && cell.Y < TelemetryVisionSide);
			const size_t cellIdx = validCell
				? (static_cast<size_t>(cell.Y) * TelemetryVisionSide + static_cast<size_t>(cell.X))
				: 0u;
			const uint8_t sightBits = (validCell && State.TelemetrySightBits.size() == TelemetryVisionCells)
				? State.TelemetrySightBits[cellIdx]
				: 0u;
			const uint8_t gapBits = (validCell && State.TelemetryGapBits.size() == TelemetryVisionCells)
				? State.TelemetryGapBits[cellIdx]
				: 0u;
			const uint8_t expBits = (validCell && State.TelemetryExploredBits.size() == TelemetryVisionCells)
				? State.TelemetryExploredBits[cellIdx]
				: 0u;

			for (size_t v = 0u; v < viewers.size() && v < 8u; ++v)
			{
				const HouseClass* pViewer = viewers[v];

				if (!pViewer || pViewer->ArrayIndex < 0 || pViewer->ArrayIndex >= 32)
					continue;

				const uint8_t vBit = static_cast<uint8_t>(1u << v);
				const bool allied = pOwner && (pViewer == pOwner || pViewer->IsAlliedWith(pOwner));
				const bool inSight = (sightBits & vBit) != 0u;
				const bool underGap = (gapBits & vBit) != 0u;
				const bool explored = (expBits & vBit) != 0u;

				if (allied || inSight || (!fogMatch && !underGap && explored))
					mask |= (1u << static_cast<uint32_t>(pViewer->ArrayIndex));
			}

			return mask;
		}

		uint32_t ComputeTelemetryKnownBuildingMask(const BuildingClass* pBld, uint32_t seenMask,
			const std::vector<const HouseClass*>& viewers) noexcept
		{
			if (!pBld)
				return 0u;

			uint32_t mask = 0u;

			for (size_t v = 0u; v < viewers.size() && v < 8u; ++v)
			{
				const HouseClass* pViewer = viewers[v];

				if (!pViewer || pViewer->ArrayIndex < 0 || pViewer->ArrayIndex >= 32)
					continue;

				if (pBld->Owner && (pViewer == pBld->Owner || pViewer->IsAlliedWith(pBld->Owner)))
					continue;

				const uint32_t hBit = (1u << static_cast<uint32_t>(pViewer->ArrayIndex));

				if ((seenMask & hBit) != 0u || IsEnemyBuildingKnownToV2(pViewer, pBld))
					mask |= hBit;
			}

			return mask;
		}

		void AppendTopTypeCounts(std::string& out, const std::unordered_map<const char*, int>& counts, size_t maxEntries) noexcept
		{
			std::vector<std::pair<const char*, int>> items;
			items.reserve(counts.size());

			for (const auto& kv : counts)
			{
				if (kv.first && kv.first[0] && kv.second > 0)
					items.emplace_back(kv.first, kv.second);
			}

			std::sort(items.begin(), items.end(), [](const auto& a, const auto& b)
			{
				if (a.second != b.second)
					return a.second > b.second;

				return std::strcmp(a.first, b.first) < 0;
			});

			if (items.size() > maxEntries)
				items.resize(maxEntries);

			std::string joined;

			for (size_t i = 0u; i < items.size(); ++i)
			{
				if (i > 0u)
					joined.push_back(';');

				joined.append(items[i].first);
				char numBuf[16] {};
				const int n = std::snprintf(numBuf, sizeof(numBuf), ":%d", items[i].second);

				if (n > 0)
					joined.append(numBuf, static_cast<size_t>(n));
			}

			AppendJsonEscaped(out, joined.c_str());
		}

		void AppendRadarPointDetails(std::string& out, const TechnoClass* pTechno, const RadarProjection& proj,
			bool withWaypoints) noexcept
		{
			const int hp = ComputeTechnoHealthPctInt(pTechno);
			auto const pFoot = abstract_cast<const FootClass*>(pTechno);
			const int mega = pFoot ? static_cast<int>(pFoot->MegaMission) : -1;

			char headBuf[64] {};
			const int nHead = std::snprintf(headBuf, sizeof(headBuf), ",%u,%d,%d,%d,",
				static_cast<unsigned>(pTechno->UniqueID), hp, static_cast<int>(pTechno->CurrentMission), mega);

			if (nHead > 0)
				out.append(headBuf, static_cast<size_t>(nHead));

			if (AbstractClass* const pTarget = pTechno->Target)
			{
				const CellStruct targetCell = CellClass::Coord2Cell(pTarget->GetCoords());
				auto const pTargetTechno = abstract_cast<const TechnoClass*>(pTarget);
				const int targetHp = pTargetTechno ? ComputeTechnoHealthPctInt(pTargetTechno) : -1;
				out.push_back('[');
				proj.AppendPair(out, targetCell);
				char tBuf[64] {};
				const int tn = std::snprintf(tBuf, sizeof(tBuf), ",%d,%u,%d,%d]",
					targetHp,
					pTargetTechno ? static_cast<unsigned>(pTargetTechno->UniqueID) : 0u,
					static_cast<int>(targetCell.X),
					static_cast<int>(targetCell.Y));

				if (tn > 0)
					out.append(tBuf, static_cast<size_t>(tn));
			}
			else
			{
				out.push_back('0');
			}

			out.push_back(',');

			if (pFoot)
			{
				AbstractClass* const pDest = pFoot->Destination ? pFoot->Destination : pFoot->MegaDestination;
				const CellStruct immCell = pDest ? CellClass::Coord2Cell(pDest->GetCoords()) : CellStruct::Empty;

				if (!withWaypoints)
				{
					if (pDest)
					{
						out.push_back('[');
						proj.AppendWithCell(out, immCell);
						out.push_back(']');
					}
					else
					{
						out.push_back('0');
					}
				}
				else
				{
					std::vector<CellStruct> wps;
					wps.reserve(12);

					auto pushWp = [&](CellStruct c)
					{
						if (c == CellStruct::Empty || wps.size() >= 12u)
							return;

						if (!wps.empty() && wps.back() == c)
							return;

						wps.push_back(c);
					};

					if (pDest)
						pushWp(immCell);

					for (int k = 0; k < pFoot->NavQueue.Count && k < 12; ++k)
					{
						if (auto const pNav = pFoot->NavQueue.GetItem(k))
							pushWp(CellClass::Coord2Cell(pNav->GetCoords()));
					}

					if (pFoot->Owner)
					{
						if (auto const pTaskState = GetHouseTaskStateConst(pFoot->Owner))
						{
							auto const itLease = pTaskState->Leases.UnitLeases.find(pFoot->UniqueID);

							if (itLease != pTaskState->Leases.UnitLeases.end())
							{
								const V2TaskLease& lease = itLease->second;

								if (lease.GoalCell != CellStruct::Empty)
									pushWp(lease.GoalCell);

								if (auto const pTask = FindActiveTaskConst(*pTaskState, lease.TaskId))
								{
									for (size_t wi = static_cast<size_t>(pTask->WaypointCursor);
										wi < pTask->RouteWaypoints.size() && wps.size() < 12u; ++wi)
									{
										pushWp(pTask->RouteWaypoints[wi]);
									}

									if (pTask->AnchorCell != CellStruct::Empty)
										pushWp(pTask->AnchorCell);
								}
							}
						}
					}

					if (!wps.empty())
					{
						out.push_back('[');

						for (size_t wi = 0u; wi < wps.size(); ++wi)
						{
							if (wi > 0u)
								out.push_back(',');

							proj.AppendWithCell(out, wps[wi]);
						}

						out.push_back(']');
					}
					else
					{
						out.push_back('0');
					}
				}
			}
			else
			{
				out.push_back('0');
			}

			out.push_back(',');

			const char* transformId = "";
			auto const pType = pTechno->GetTechnoType();

			if (auto const pUnitType = abstract_cast<const UnitTypeClass*>(pType); pUnitType && pUnitType->DeploysInto)
				transformId = pUnitType->DeploysInto->ID;
			else if (auto const pBldType = abstract_cast<const BuildingTypeClass*>(pType); pBldType && pBldType->UndeploysInto)
				transformId = pBldType->UndeploysInto->ID;

			AppendJsonEscaped(out, transformId);

			const CellStruct ownCell = pTechno->GetMapCoords();
			auto const pAsBld = abstract_cast<const BuildingClass*>(pTechno);
			const int garrison = pAsBld ? pAsBld->Occupants.Count : 0;
			const int bunkered = (pAsBld && pAsBld->BunkerLinkedItem) ? 1 : 0;

			char tailBuf[64] {};
			const int tn = std::snprintf(tailBuf, sizeof(tailBuf), ",%d,%d,%d,%d,",
				static_cast<int>(ownCell.X), static_cast<int>(ownCell.Y), garrison, bunkered);

			if (tn > 0)
				out.append(tailBuf, static_cast<size_t>(tn));

			std::vector<std::pair<const char*, int>> insideTypes;

			auto addInside = [&insideTypes](const TechnoClass* pInside)
			{
				auto const pInsideType = pInside ? pInside->GetTechnoType() : nullptr;

				if (!pInsideType || !pInsideType->ID[0])
					return;

				for (auto& entry : insideTypes)
				{
					if (entry.first == pInsideType->ID)
					{
						entry.second++;
						return;
					}
				}

				if (insideTypes.size() < 6u)
					insideTypes.emplace_back(pInsideType->ID, 1);
			};

			if (pAsBld)
			{
				for (int i = 0; i < pAsBld->Occupants.Count; ++i)
					addInside(pAsBld->Occupants.GetItem(i));

				addInside(pAsBld->BunkerLinkedItem);
			}

			auto const pTechnoTypeExt = pType ? TechnoTypeExt::TryFetch(pType) : nullptr;
			const bool fixedPassengers = pTechnoTypeExt && pTechnoTypeExt->NoManualUnload.Get(false);
			int paxGuard = 0;

			for (auto pPax = fixedPassengers ? nullptr : pTechno->Passengers.GetFirstPassenger();
				pPax && paxGuard < 32;
				pPax = abstract_cast<FootClass*>(pPax->NextObject), ++paxGuard)
			{
				addInside(pPax);
			}

			if (auto const pAsUnit = abstract_cast<const UnitClass*>(pTechno))
			{
				if (auto const pUnitExt = UnitExt::TryFetch(pAsUnit); pUnitExt && pUnitExt->CarryallCargo)
					addInside(pUnitExt->CarryallCargo);
			}

			std::string insideStr;

			for (size_t i = 0u; i < insideTypes.size(); ++i)
			{
				if (i > 0u)
					insideStr.push_back(';');

				insideStr.append(insideTypes[i].first);
				char cBuf[16] {};
				const int cn = std::snprintf(cBuf, sizeof(cBuf), ":%d", insideTypes[i].second);

				if (cn > 0)
					insideStr.append(cBuf, static_cast<size_t>(cn));
			}

			AppendJsonEscaped(out, insideStr.c_str());
		}

		void SerializeTelemetryJson(std::string& json, const V2TelemetrySnapshot& snap,
			uint32_t viewRequest = 0u) noexcept
		{
			const bool withVision = (viewRequest != 0u);
			const int viewHouse = (viewRequest >= 2u) ? static_cast<int>(viewRequest - 2u) : -1;
			const bool fogMatch = IsFogOfWarMatchV2();

			const RadarProjection proj = BuildRadarProjection();
			RefreshCachedOreFields(static_cast<int>(snap.Frame));

			std::vector<const HouseClass*> combatHouses;
			combatHouses.reserve(8);

			for (auto const pHouse : HouseClass::Array)
			{
				if (!pHouse || pHouse->IsNeutral() || NeuralAI::IsSpectatorHouse(pHouse))
					continue;

				if (pHouse->ArrayIndex < 0 || pHouse->ArrayIndex >= static_cast<int>(MAX_HOUSES))
					continue;

				if (combatHouses.size() >= 8u)
					break;

				combatHouses.push_back(pHouse);
			}

			UpdateTelemetryVisionGrids(combatHouses, withVision);

			// Precompute per-house defense counts, building/unit compositions, and refinery hubs
			std::array<int, MAX_HOUSES> houseDefenses {};
			std::array<std::unordered_map<const char*, int>, MAX_HOUSES> houseBldCounts;
			std::array<std::unordered_map<const char*, int>, MAX_HOUSES> houseUnitCounts;
			std::vector<std::pair<CellStruct, int>> refineryHubs;

			for (auto const pBld : BuildingClass::Array)
			{
				if (!pBld || pBld->InLimbo || !pBld->IsAlive || !pBld->Owner || !pBld->Type
					|| pBld->Type->InvisibleInGame || pBld->Owner->IsNeutral())
				{
					continue;
				}

				const int hIdx = pBld->Owner->ArrayIndex;

				if (hIdx < 0 || hIdx >= static_cast<int>(MAX_HOUSES))
					continue;

				if (pBld->Type->IsBaseDefense)
					houseDefenses[static_cast<size_t>(hIdx)]++;

				if (pBld->Type->Refinery || pBld->Type->ResourceDestination)
					refineryHubs.emplace_back(pBld->GetMapCoords(), hIdx);

				if (pBld->Type->ID[0])
					houseBldCounts[static_cast<size_t>(hIdx)][pBld->Type->ID]++;
			}

			auto tallyMobile = [&](const TechnoClass* pTechno)
			{
				if (!pTechno || pTechno->InLimbo || !pTechno->IsAlive || !pTechno->Owner || pTechno->Owner->IsNeutral())
					return;

				const int hIdx = pTechno->Owner->ArrayIndex;

				if (hIdx < 0 || hIdx >= static_cast<int>(MAX_HOUSES))
					return;

				auto const pType = pTechno->GetTechnoType();

				if (pType && pType->ID[0])
					houseUnitCounts[static_cast<size_t>(hIdx)][pType->ID]++;
			};

			for (auto const pUnit : UnitClass::Array)
				tallyMobile(pUnit);

			for (auto const pInf : InfantryClass::Array)
				tallyMobile(pInf);

			for (auto const pAir : AircraftClass::Array)
				tallyMobile(pAir);

			// Compute holder house for each cached ore field (nearest refinery within Chebyshev 14)
			std::vector<int> oreHolders(State.CachedOreFields.size(), -1);

			for (size_t fi = 0u; fi < State.CachedOreFields.size(); ++fi)
			{
				int holder = -1;
				int bestDist = 15;
				const CellStruct fc = State.CachedOreFields[fi].Cell;

				for (const auto& [hubCell, hubHouse] : refineryHubs)
				{
					const int d = std::max(std::abs(hubCell.X - fc.X), std::abs(hubCell.Y - fc.Y));

					if (d < bestDist)
					{
						bestDist = d;
						holder = hubHouse;
					}
				}

				oreHolders[fi] = holder;
			}

			const char* mapFile = (ScenarioClass::Instance && ScenarioClass::Instance->FileName[0])
				? ScenarioClass::Instance->FileName
				: "";
			char mapNameBuf[96] {};

			if (ScenarioClass::Instance && ScenarioClass::Instance->Name[0])
			{
				WideCharToMultiByte(CP_UTF8, 0u, ScenarioClass::Instance->Name, -1,
					mapNameBuf, static_cast<int>(sizeof(mapNameBuf)), nullptr, nullptr);
				mapNameBuf[sizeof(mapNameBuf) - 1u] = '\0';
			}

			const char* mapName = mapNameBuf[0]
				? mapNameBuf
				: ((ScenarioClass::Instance && ScenarioClass::Instance->UIName[0]) ? ScenarioClass::Instance->UIName : mapFile);

			char scenarioCode[16] {};

			if (snap.ScenarioId == 0u)
				std::snprintf(scenarioCode, sizeof(scenarioCode), "FULL");
			else
				std::snprintf(scenarioCode, sizeof(scenarioCode), "S%02u", static_cast<unsigned>(snap.ScenarioId));

			if (json.capacity() < TelemetryJsonBufBytes)
				json.reserve(TelemetryJsonBufBytes);

			json.clear();

			char tmp[640] {};
			int n = std::snprintf(tmp, sizeof(tmp),
				"{\"slot\":%u,\"matchId\":%u,\"pid\":%u,\"mapFile\":",
				snap.SlotIndex, snap.MatchId, static_cast<unsigned>(GetCurrentProcessId()));

			if (n > 0)
				json.append(tmp, static_cast<size_t>(n));

			AppendJsonEscaped(json, mapFile);
			json.append(",\"mapName\":");
			AppendJsonEscaped(json, mapName);

			n = std::snprintf(tmp, sizeof(tmp),
				",\"scenarioId\":%u,\"scenarioCode\":\"%s\",\"frame\":%u,\"maxFrames\":%u,\"fps\":%u,"
				"\"avgInfUs\":%u,\"p99InfUs\":%u,\"steps\":%u,\"stepsWritten\":%u,\"finished\":%s,"
				"\"endReason\":%u,\"winnerSlot\":%u,"
				"\"mapGeom\":{\"mapRect\":[%d,%d],\"visibleRect\":[%d,%d,%d,%d],\"iso\":%s,\"bounds\":[%d,%d,%d,%d]},"
				"\"houses\":[",
				static_cast<unsigned>(snap.ScenarioId), scenarioCode,
				snap.Frame, snap.MaxFrames, snap.MeasuredFps,
				snap.AvgInferenceUs, snap.P99InferenceUs,
				snap.RolloutStepsWritten, snap.RolloutStepsWritten,
				(snap.Finished != 0u) ? "true" : "false",
				static_cast<unsigned>(snap.EndReason),
				static_cast<unsigned>(snap.WinnerPolicySlot),
				proj.MapW, proj.MapH,
				proj.LocalX, proj.LocalY, proj.LocalW, proj.LocalH,
				proj.HasIsoBounds ? "true" : "false",
				proj.MinMapX, proj.MinMapY, proj.SpanX, proj.SpanY);

			if (n > 0)
				json.append(tmp, static_cast<size_t>(n));

			for (size_t hi = 0u; hi < combatHouses.size(); ++hi)
			{
				const HouseClass* pHouse = combatHouses[hi];
				const size_t h = static_cast<size_t>(pHouse->ArrayIndex);

				if (hi > 0u)
					json.push_back(',');

				const char* countryName = (pHouse->Type && pHouse->Type->ID[0])
					? pHouse->Type->ID
					: (pHouse->PlainName[0] ? pHouse->PlainName : "House");

				const char* sideName = "Unknown";

				if (pHouse->SideIndex >= 0 && pHouse->SideIndex < SideClass::Array.Count)
				{
					if (auto const pSide = SideClass::Array.GetItem(pHouse->SideIndex))
					{
						if (pSide->ID[0])
							sideName = pSide->ID;
					}
				}

				const char* aiKind = "stock";

				if (State.HouseAssignedToV2[h])
					aiKind = "v2";
				else if (pHouse->IsControlledByHuman())
					aiKind = "human";
				else if (State.HouseSideKind[h] == V2SideKind::FrozenV1Sparring)
					aiKind = "v1";

				const int32_t nw = ComputeHouseNetWorth(pHouse);
				const int32_t score = ComputeHouseScore(pHouse);
				const int totalMobile = pHouse->OwnedUnits + pHouse->OwnedInfantry + pHouse->OwnedAircraft;
				const int policyOut = (State.HousePolicySlot[h] >= 0) ? static_cast<int>(State.HousePolicySlot[h]) : 0;

				n = std::snprintf(tmp, sizeof(tmp),
					"{\"idx\":%d,\"side\":%d,\"country\":%d,\"credits\":%ld,\"killedUnits\":%d,\"killedBlds\":%d,"
					"\"ownedUnits\":%d,\"ownedBlds\":%d,\"score\":%d,\"defeated\":%d,\"policy\":%d,"
					"\"conYards\":%d,\"harvesters\":%d,\"refineries\":%d,\"warFactories\":%d,\"barracks\":%d,\"defenses\":%d,"
					"\"aiKind\":\"%s\",\"powerOutput\":%d,\"powerDrain\":%d,\"ownedInf\":%d,\"ownedAir\":%d,"
					"\"netWorth\":%d,\"objQ16\":%d,\"color\":[%u,%u,%u],\"sideName\":",
					pHouse->ArrayIndex,
					pHouse->SideIndex,
					pHouse->Type ? pHouse->Type->ArrayIndex : -1,
					pHouse->Available_Money(),
					pHouse->TotalKilledUnits,
					pHouse->TotalKilledBuildings,
					totalMobile,
					pHouse->OwnedBuildings,
					score,
					pHouse->Defeated ? 1 : 0,
					policyOut,
					pHouse->NumConYards,
					pHouse->CountResourceGatherers,
					pHouse->CountResourceDestinations,
					pHouse->NumWarFactories,
					pHouse->NumBarracks,
					houseDefenses[h],
					aiKind,
					pHouse->PowerOutput,
					pHouse->PowerDrain,
					pHouse->OwnedInfantry,
					pHouse->OwnedAircraft,
					nw,
					GetScenarioObjectiveForHouse(pHouse->ArrayIndex),
					static_cast<unsigned>(pHouse->Color.R),
					static_cast<unsigned>(pHouse->Color.G),
					static_cast<unsigned>(pHouse->Color.B));

				if (n > 0)
					json.append(tmp, static_cast<size_t>(n));

				AppendJsonEscaped(json, sideName);
				json.append(",\"countryName\":");
				AppendJsonEscaped(json, countryName);

				json.append(",\"blds\":");
				AppendTopTypeCounts(json, houseBldCounts[h], 10u);

				json.append(",\"units\":");
				AppendTopTypeCounts(json, houseUnitCounts[h], 12u);

				json.append(",\"prod\":[");
				int prodEntries = 0;

				for (auto const pFac : FactoryClass::Array)
				{
					if (prodEntries >= 10)
						break;

					if (!pFac || pFac->Owner != pHouse || !pFac->Object)
						continue;

					auto const pType = pFac->Object->GetTechnoType();

					if (!pType || !pType->ID[0])
						continue;

					int kind = 2;

					switch (pFac->Object->WhatAmI())
					{
					case AbstractType::Building:
						kind = 0;
						break;
					case AbstractType::Infantry:
						kind = 1;
						break;
					case AbstractType::Aircraft:
						kind = 3;
						break;
					default:
						if (pType->Naval)
							kind = 4;

						break;
					}

					const int pct = std::clamp((pFac->Production.Value * 100) / TelemetryProductionSteps, 0, 100);

					if (prodEntries > 0)
						json.push_back(',');

					json.push_back('[');
					AppendJsonEscaped(json, pType->ID);
					n = std::snprintf(tmp, sizeof(tmp), ",%d,%d]", kind, pct);

					if (n > 0)
						json.append(tmp, static_cast<size_t>(n));

					prodEntries++;
				}

				json.append("],\"activeTasks\":[");
				CellStruct expandClaimCell { CellStruct::Empty };

				if (auto const pTaskState = GetHouseTaskStateConst(pHouse))
				{
					int emittedTasks = 0;

					for (const V2TacticalTask& task : pTaskState->ActiveTasks)
					{
						if (task.State == V2TaskState::Completed || task.State == V2TaskState::Aborted)
							continue;

						if (task.Primitive == V2PrimitiveId::ExpandOrFortifyZone
							&& expandClaimCell == CellStruct::Empty && task.AnchorCell != CellStruct::Empty)
						{
							expandClaimCell = task.AnchorCell;
						}

						if (emittedTasks >= 4)
							continue;

						if (emittedTasks > 0)
							json.push_back(',');

						char taskLabel[64] {};

						if (task.TargetNodeId != V2InvalidNode)
						{
							std::snprintf(taskLabel, sizeof(taskLabel), "%s->N%u",
								PrimitiveShortName(task.Primitive), static_cast<unsigned>(task.TargetNodeId));
						}
						else
						{
							std::snprintf(taskLabel, sizeof(taskLabel), "%s", PrimitiveShortName(task.Primitive));
						}

						AppendJsonEscaped(json, taskLabel);
						emittedTasks++;
					}
				}

				json.append("],\"claim\":");

				if (expandClaimCell != CellStruct::Empty)
				{
					json.push_back('[');
					proj.AppendWithCell(json, expandClaimCell);
					json.append(",1,-1,-1]");
				}
				else
				{
					const CellStruct baseCell = (pHouse->ConYards.Count > 0 && pHouse->ConYards[0])
						? pHouse->ConYards[0]->GetMapCoords()
						: pHouse->BaseCenter;
					int bestOreIdx = -1;
					int bestOreDist = 0x7FFFFFFF;

					if (baseCell != CellStruct::Empty)
					{
						for (size_t fi = 0u; fi < State.CachedOreFields.size(); ++fi)
						{
							if (oreHolders[fi] != -1)
								continue;

							const CellStruct fc = State.CachedOreFields[fi].Cell;
							const int d = std::abs(fc.X - baseCell.X) + std::abs(fc.Y - baseCell.Y);

							if (d < bestOreDist)
							{
								bestOreDist = d;
								bestOreIdx = static_cast<int>(fi);
							}
						}
					}

					if (bestOreIdx >= 0)
					{
						const TelemetryOreField& f = State.CachedOreFields[static_cast<size_t>(bestOreIdx)];
						json.push_back('[');
						proj.AppendWithCell(json, f.Cell);
						n = std::snprintf(tmp, sizeof(tmp), ",0,%d,%d]",
							f.HasSpawnerTree ? static_cast<int>(f.TreeCell.X) : -1,
							f.HasSpawnerTree ? static_cast<int>(f.TreeCell.Y) : -1);

						if (n > 0)
							json.append(tmp, static_cast<size_t>(n));
					}
					else
					{
						json.append("null");
					}
				}

				json.push_back('}');
			}

			json.append("],\"oreFields\":[");
			const size_t oreStartLen = json.size();

			for (size_t fi = 0u; fi < State.CachedOreFields.size(); ++fi)
			{
				if (json.size() - oreStartLen > 12000u)
					break;

				const TelemetryOreField& f = State.CachedOreFields[fi];

				if (fi > 0u)
					json.push_back(',');

				json.push_back('[');
				proj.AppendWithCell(json, f.Cell);
				n = std::snprintf(tmp, sizeof(tmp), ",%d,%d,%d]",
					f.OreCells, f.HasSpawnerTree ? 1 : 0, oreHolders[fi]);

				if (n > 0)
					json.append(tmp, static_cast<size_t>(n));
			}

			json.append("],\"radar\":[");
			bool firstPt = true;
			int ptCount = 0;

			auto emitRadarPoint = [&](const TechnoClass* pTechno, CellStruct c, int ownerIdx, int ptKind,
				const char* pId, const char* pName, const BuildingClass* pBldForKnown)
			{
				if (!firstPt)
					json.push_back(',');

				firstPt = false;
				json.push_back('[');
				proj.AppendPair(json, c);
				n = std::snprintf(tmp, sizeof(tmp), ",%d,%d,", ownerIdx, ptKind);

				if (n > 0)
					json.append(tmp, static_cast<size_t>(n));

				AppendJsonEscaped(json, pId ? pId : "");
				json.push_back(',');
				AppendJsonEscaped(json, pName ? pName : "");
				AppendRadarPointDetails(json, pTechno, proj, withVision);

				if (withVision)
				{
					const uint32_t seenMask = ComputeTelemetrySeenMask(c, pTechno->Owner, combatHouses, fogMatch);
					const uint32_t knownMask = pBldForKnown
						? ComputeTelemetryKnownBuildingMask(pBldForKnown, seenMask, combatHouses)
						: 0u;
					n = std::snprintf(tmp, sizeof(tmp), ",%u,%u", seenMask, knownMask);

					if (n > 0)
						json.append(tmp, static_cast<size_t>(n));
				}

				json.push_back(']');
				ptCount++;
			};

			for (auto const pBld : BuildingClass::Array)
			{
				if (!pBld || pBld->InLimbo || !pBld->IsAlive || !pBld->Owner || !pBld->Type
					|| pBld->Type->InvisibleInGame || pBld->Owner->IsNeutral() || NeuralAI::IsSpectatorHouse(pBld->Owner))
				{
					continue;
				}

				if (pBld->Type->CanBeOccupied && !pBld->Type->BaseNormal && !pBld->Type->ConstructionYard
					&& pBld->Type->TechLevel < 0 && pBld->Occupants.Count == 0)
				{
					continue;
				}

				if (ptCount >= 900 || json.size() > 185000u)
					break;

				const CellStruct c = pBld->GetMapCoords();

				if (c.X <= 1 && c.Y <= 1)
					continue;

				const bool isDeployedVehicleBld = pBld->Type->ResourceGatherer
					|| (pBld->Type->UndeploysInto != nullptr && !pBld->Type->ConstructionYard
						&& !pBld->Type->BaseNormal && !pBld->Type->Refinery);
				auto const pBldCell = pBld->GetCell();
				const bool navalBld = pBld->Type->Naval || (pBldCell && pBldCell->LandType == LandType::Water);
				const int ptKind = (isDeployedVehicleBld ? 3 : (pBld->Type->IsBaseDefense ? 2 : 1))
					+ (navalBld ? RadarNavalFlag : 0);

				emitRadarPoint(pBld, c, pBld->Owner->ArrayIndex, ptKind, pBld->Type->ID, pBld->Type->Name, pBld);
			}

			for (auto const pUnit : UnitClass::Array)
			{
				if (!pUnit || pUnit->InLimbo || !pUnit->IsAlive || !pUnit->Owner
					|| pUnit->Owner->IsNeutral() || NeuralAI::IsSpectatorHouse(pUnit->Owner))
				{
					continue;
				}

				if (ptCount >= 1700 || json.size() > 215000u)
					break;

				auto const pUnitType = pUnit->Type;
				const bool flies = pUnitType && (pUnitType->JumpJet || pUnitType->BalloonHover
					|| pUnitType->ConsideredAircraft || pUnitType->MovementZone == MovementZone::Fly || pUnit->IsInAir());
				const MovementZone unitZone = pUnitType ? pUnitType->MovementZone : MovementZone::None;
				const bool amphibious = pUnitType && (pUnitType->SpeedType == SpeedType::Amphibious
					|| unitZone == MovementZone::Amphibious || unitZone == MovementZone::AmphibiousCrusher
					|| unitZone == MovementZone::AmphibiousDestroyer);
				const bool hover = pUnitType && (pUnitType->SpeedType == SpeedType::Hover
					|| pUnitType->Locomotor == LocomotionClass::CLSIDs::Hover);
				auto const pUnitCell = pUnit->GetCell();
				const bool amphibiousOnWater = amphibious && !hover && !pUnit->OnBridge
					&& pUnitCell && pUnitCell->LandType == LandType::Water;
				const bool naval = pUnitType && !flies && (pUnitType->Naval || amphibiousOnWater);
				const int ptKind = (flies ? 4 : 0) + (naval ? RadarNavalFlag : 0);

				emitRadarPoint(pUnit, pUnit->GetMapCoords(), pUnit->Owner->ArrayIndex, ptKind,
					pUnitType ? pUnitType->ID : "", pUnitType ? pUnitType->Name : "", nullptr);
			}

			for (auto const pAir : AircraftClass::Array)
			{
				if (!pAir || pAir->InLimbo || !pAir->IsAlive || !pAir->Owner
					|| pAir->Owner->IsNeutral() || NeuralAI::IsSpectatorHouse(pAir->Owner))
				{
					continue;
				}

				if (ptCount >= 1700 || json.size() > 215000u)
					break;

				emitRadarPoint(pAir, pAir->GetMapCoords(), pAir->Owner->ArrayIndex, 4,
					pAir->Type ? pAir->Type->ID : "", pAir->Type ? pAir->Type->Name : "", nullptr);
			}

			for (auto const pInf : InfantryClass::Array)
			{
				if (!pInf || pInf->InLimbo || !pInf->IsAlive || !pInf->Owner
					|| pInf->Owner->IsNeutral() || NeuralAI::IsSpectatorHouse(pInf->Owner))
				{
					continue;
				}

				if (ptCount >= 2400 || json.size() > 240000u)
					break;

				auto const pInfCell = pInf->GetCell();
				const bool swimming = !pInf->SlaveOwner && !pInf->OnBridge && !pInf->IsInAir()
					&& pInfCell && pInfCell->LandType == LandType::Water;
				const int ptKind = pInf->SlaveOwner ? -1 : (swimming ? RadarNavalFlag : 0);

				emitRadarPoint(pInf, pInf->GetMapCoords(), pInf->Owner->ArrayIndex, ptKind,
					pInf->Type ? pInf->Type->ID : "", pInf->Type ? pInf->Type->Name : "", nullptr);
			}

			json.push_back(']');

			if (withVision && viewHouse >= 0)
			{
				int viewPos = -1;

				for (size_t v = 0u; v < combatHouses.size() && v < 8u; ++v)
				{
					if (combatHouses[v]->ArrayIndex == viewHouse)
					{
						viewPos = static_cast<int>(v);
						break;
					}
				}

				if (viewPos >= 0 && State.TelemetrySightBits.size() == TelemetryVisionCells
					&& State.TelemetryGapBits.size() == TelemetryVisionCells
					&& State.TelemetryExploredBits.size() == TelemetryVisionCells)
				{
					State.SightBitScratch.fill(0u);
					State.ExploredBitScratch.fill(0u);
					const uint8_t vBit = static_cast<uint8_t>(1u << viewPos);

					for (int py = 0; py < TelemetrySightGridSide; ++py)
					{
						for (int px = 0; px < TelemetrySightGridSide; ++px)
						{
							const CellStruct c = proj.UnprojectPixelCenter(px, py);

							if (c.X < 0 || c.X >= TelemetryVisionSide || c.Y < 0 || c.Y >= TelemetryVisionSide)
								continue;

							const size_t cellIdx = static_cast<size_t>(c.Y) * TelemetryVisionSide + static_cast<size_t>(c.X);
							const size_t bit = static_cast<size_t>(py) * TelemetrySightGridSide + static_cast<size_t>(px);
							const uint8_t mask = static_cast<uint8_t>(0x80u >> (bit & 7u));

							const bool inSight = (State.TelemetrySightBits[cellIdx] & vBit) != 0u;
							const bool underGap = (State.TelemetryGapBits[cellIdx] & vBit) != 0u;
							const bool explored = (State.TelemetryExploredBits[cellIdx] & vBit) != 0u;

							if (inSight || (!fogMatch && !underGap && explored))
								State.SightBitScratch[bit >> 3] |= mask;

							if (inSight || (!underGap && explored))
								State.ExploredBitScratch[bit >> 3] |= mask;
						}
					}

					n = std::snprintf(tmp, sizeof(tmp), ",\"viewAs\":{\"house\":%d,\"side\":%d,\"fog\":%s,\"sight\":\"",
						viewHouse, TelemetrySightGridSide, fogMatch ? "true" : "false");

					if (n > 0)
						json.append(tmp, static_cast<size_t>(n));

					AppendBase64(json, State.SightBitScratch.data(), State.SightBitScratch.size());
					json.append("\",\"explored\":\"");
					AppendBase64(json, State.ExploredBitScratch.data(), State.ExploredBitScratch.size());
					json.append("\"}");
				}
			}

			// Emit V2 spatial nodes and active tactical task vectors for the HD radar V2 Orders overlay
			const HouseClass* pGraphHouse = nullptr;

			for (const HouseClass* pH : combatHouses)
			{
				const size_t h = static_cast<size_t>(pH->ArrayIndex);

				if (!State.HouseAssignedToV2[h])
					continue;

				if (viewHouse >= 0 && pH->ArrayIndex == viewHouse)
				{
					pGraphHouse = pH;
					break;
				}

				if (!pGraphHouse || State.HousePolicySlot[h] == 0)
					pGraphHouse = pH;
			}

			json.append(",\"v2Overlay\":{\"nodes\":[");

			if (pGraphHouse)
			{
				const V2SpatialGraph& graph = GetSpatialGraph(pGraphHouse);
				const uint8_t nodeCount = std::min<uint8_t>(graph.NodeCount, static_cast<uint8_t>(MAX_SPATIAL_NODES));

				for (uint8_t ni = 0u; ni < nodeCount; ++ni)
				{
					const NeuralSpatialNodeMeta& meta = graph.NodeMeta[ni];
					const V2NodeRuntimeStats& st = graph.NodeStats[ni];

					if (ni > 0u)
						json.push_back(',');

					json.push_back('[');
					proj.AppendWithCell(json, CellStruct { meta.CellX, meta.CellY });
					const int32_t ownPow = st.OwnGroundPower + st.OwnNavalPower + st.OwnAirPower;
					const int32_t enemyPow = st.EnemyGroundArmyVal + st.EnemyNavalVal + st.EnemyAirVal;
					n = std::snprintf(tmp, sizeof(tmp), ",%u,%u,%d,%d,%d]",
						static_cast<unsigned>(ni),
						static_cast<unsigned>(meta.AnchorFlags),
						ownPow,
						enemyPow,
						st.FogFairOreVal);

					if (n > 0)
						json.append(tmp, static_cast<size_t>(n));
				}
			}

			json.append("],\"tasks\":[");
			bool firstTask = true;

			for (const HouseClass* pH : combatHouses)
			{
				if (!State.HouseAssignedToV2[static_cast<size_t>(pH->ArrayIndex)])
					continue;

				auto const pTaskState = GetHouseTaskStateConst(pH);

				if (!pTaskState)
					continue;

				for (const V2TacticalTask& task : pTaskState->ActiveTasks)
				{
					if (task.State == V2TaskState::Completed || task.State == V2TaskState::Aborted)
						continue;

					const CellStruct targetCell = (task.AnchorCell != CellStruct::Empty)
						? task.AnchorCell
						: GetSpatialNodeCell(pH, task.TargetNodeId);

					if (!firstTask)
						json.push_back(',');

					firstTask = false;
					n = std::snprintf(tmp, sizeof(tmp), "[%d,", pH->ArrayIndex);

					if (n > 0)
						json.append(tmp, static_cast<size_t>(n));

					AppendJsonEscaped(json, PrimitiveShortName(task.Primitive));
					n = std::snprintf(tmp, sizeof(tmp), ",%u,", static_cast<unsigned>(task.TargetNodeId));

					if (n > 0)
						json.append(tmp, static_cast<size_t>(n));

					proj.AppendPair(json, targetCell);
					n = std::snprintf(tmp, sizeof(tmp), ",%u,%u]",
						static_cast<unsigned>(task.MemberUids.size()),
						static_cast<unsigned>(task.Posture));

					if (n > 0)
						json.append(tmp, static_cast<size_t>(n));
				}
			}

			json.append("]}");
			AppendSuperweaponTelemetryJson(json, proj.HasIsoBounds, proj.MapW, proj.LocalX, proj.LocalY,
				proj.LocalW, proj.LocalH, proj.MinMapX, proj.MinMapY, proj.SpanX, proj.SpanY, TelemetryJsonBufBytes);
			json.push_back('}');
		}

		void PublishTelemetryNow(bool finished, V2EndReason endReason, uint8_t winnerPolicySlot,
			uint32_t viewRequest = 0u) noexcept
		{
			if (!IsTelemetryOpen())
				return;

			uint32_t avgUs = 0u;
			uint32_t p99Us = 0u;
			ComputeInferenceLatencyStats(avgUs, p99Us);

			V2TelemetrySnapshot snap {};
			snap.SlotIndex = (V2TrainSlot >= 0) ? static_cast<uint32_t>(V2TrainSlot) : 0u;
			snap.MatchId = State.Control.MatchId;
			snap.Frame = static_cast<uint32_t>(std::max(0, Unsorted::CurrentFrame));
			snap.MaxFrames = State.EffectiveMaxFrames;
			snap.MeasuredFps = State.MeasuredFps;
			snap.AvgInferenceUs = avgUs;
			snap.P99InferenceUs = p99Us;
			snap.RolloutStepsWritten = GetRolloutStepsWritten();
			snap.Finished = finished ? 1u : 0u;
			snap.EndReason = static_cast<uint8_t>(endReason);
			snap.WinnerPolicySlot = winnerPolicySlot;
			snap.ScenarioId = static_cast<uint8_t>(std::min<uint16_t>(State.Control.ScenarioId, 255u));
			snap.BrainRefusalCode[0] = State.BrainRefusalCode[0];
			snap.BrainRefusalCode[1] = State.BrainRefusalCode[1];
			snap.RuntimeErrorCode[0] = State.RuntimeErrorCode[0];
			snap.RuntimeErrorCode[1] = State.RuntimeErrorCode[1];
			snap.BrainFnv1a64[0] = State.BrainSlots[0].Fnv1a64;
			snap.BrainFnv1a64[1] = State.BrainSlots[1].Fnv1a64;

			SerializeTelemetryJson(State.TelemetryJsonScratch, snap, viewRequest);

			const uint32_t publishLen = static_cast<uint32_t>(
				std::min<size_t>(State.TelemetryJsonScratch.size(), TelemetryJsonBufBytes - 1u));
			PublishTelemetry(snap, State.TelemetryJsonScratch.data(), publishLen);
		}

		void EmitTerminalRolloutSteps(int finalFrame) noexcept
		{
			if (!IsRolloutOpen())
				return;

			auto pStep = std::make_unique<V2RolloutStep>();

			for (auto const pHouse : HouseClass::Array)
			{
				if (!pHouse || pHouse->IsNeutral() || NeuralAI::IsSpectatorHouse(pHouse))
					continue;

				if (!ShouldRecordHouseRollout(pHouse))
					continue;

				const size_t h = static_cast<size_t>(pHouse->ArrayIndex);
				const int pSlot = GetHousePolicySlot(pHouse);
				const int bSlot = static_cast<int>(GetTaskHousePolicySlot(pHouse));
				const V2SpatialGraph& graph = GetSpatialGraph(pHouse);

				std::memset(pStep.get(), 0, sizeof(V2RolloutStep));
				pStep->Frame = static_cast<uint32_t>(std::max(0, finalFrame));
				pStep->EpisodeStepIdx = State.HouseCounters[h].EpisodeStepIdx++;
				pStep->ExploreTempQ16 = GetExploreTempQ16(pSlot);
				pStep->BrainGen = (bSlot == 0 || bSlot == 1) ? GetBrainGen(bSlot) : GetBrainGen(pSlot);
				pStep->HouseIdx = static_cast<uint8_t>(pHouse->ArrayIndex);
				pStep->PolicySlot = (pSlot == 0 || pSlot == 1) ? static_cast<uint8_t>(pSlot) : 255u;
				pStep->IsTerminal = 1u;
				pStep->NumSpatialNodes = std::min<uint8_t>(graph.NodeCount, MAX_SPATIAL_NODES);
				pStep->StepFlags = 0u;
				pStep->TargetNodeId = INVALID_NODE;

				for (int q = 0; q < 5; ++q)
				{
					pStep->ProdCandIdx[q] = -1;
					pStep->ProdTypeIdx[q] = -1;
				}

				int32_t dKilled = 0;
				int32_t dLost = 0;
				int32_t dEnemyProd = 0;
				int32_t dOwnProd = 0;
				int32_t dOre = 0;
				ConsumeHouseRewardDeltas(pHouse, dKilled, dLost, dEnemyProd, dOwnProd, dOre);

				pStep->EnemyKilledValueDelta = dKilled;
				pStep->OwnLostValueDelta = dLost;
				pStep->EnemyProdDmgDelta = dEnemyProd;
				pStep->OwnProdLostDelta = dOwnProd;
				pStep->OreHarvestedDelta = dOre;
				pStep->OwnScore = ComputeHouseScore(pHouse);
				pStep->ScenarioObjectiveQ16 = GetScenarioObjectiveForHouse(pHouse->ArrayIndex);

				int32_t bestOppScore = 0;

				for (auto const pOther : HouseClass::Array)
				{
					if (!pOther || pOther == pHouse || pOther->IsNeutral()
						|| NeuralAI::IsSpectatorHouse(pOther) || pHouse->IsAlliedWith(pOther))
					{
						continue;
					}

					bestOppScore = std::max(bestOppScore, ComputeHouseScore(pOther));
				}

				pStep->OppScore = bestOppScore;
				FillPrivilegedCriticTelemetry(pHouse, graph, GetForceSummary(pHouse), *pStep);

				PushRolloutStep(*pStep);
			}
		}

		void FinalizeFatesAndOutcomes(int finalFrame, V2EndReason endReason,
			uint8_t winnerPolicySlot, uint8_t winnerHouseIdx) noexcept
		{
			if (!IsRolloutOpen())
				return;

			// Reconcile surviving produced objects into final FATE states (0=Gone, 1=Destroyed, 2=Alive, 3=AliveOtherOwner)
			std::unordered_map<DWORD, int> aliveOwners;

			for (auto const pTechno : TechnoClass::Array)
			{
				if (pTechno && pTechno->IsAlive && !pTechno->InLimbo && pTechno->Owner)
					aliveOwners[pTechno->UniqueID] = pTechno->Owner->ArrayIndex;
			}

			const uint32_t fateCount = std::min<uint32_t>(static_cast<uint32_t>(State.Fates.size()), MAX_FATE_RECORDS);

			for (uint32_t i = 0u; i < fateCount; ++i)
			{
				V2UnitFateRecord& rec = State.Fates[i];

				if (rec.Fate != 1u)
				{
					auto const it = aliveOwners.find(rec.ObjectUniqueId);

					if (it == aliveOwners.end())
					{
						rec.Fate = 0u;
						rec.EndFrame = static_cast<uint32_t>(std::max(0, finalFrame));
					}
					else if (it->second == static_cast<int>(rec.HouseIdx))
					{
						rec.Fate = 2u;
						rec.EndFrame = static_cast<uint32_t>(std::max(0, finalFrame));
					}
					else
					{
						rec.Fate = 3u;
						rec.EndFrame = static_cast<uint32_t>(std::max(0, finalFrame));
					}
				}

				WriteRolloutFate(i, rec);
			}

			std::array<int32_t, MAX_HOUSES> houseScores {};
			std::array<int32_t, MAX_HOUSES> houseObjectives {};
			const bool scenarioActive = IsScenarioActive();

			for (auto const pH : HouseClass::Array)
			{
				if (!pH || pH->IsNeutral() || NeuralAI::IsSpectatorHouse(pH))
					continue;

				if (pH->ArrayIndex >= 0 && pH->ArrayIndex < static_cast<int>(MAX_HOUSES))
				{
					const size_t hi = static_cast<size_t>(pH->ArrayIndex);
					houseScores[hi] = ComputeHouseScore(pH);

					if (scenarioActive)
						houseObjectives[hi] = GetScenarioObjectiveForHouse(pH->ArrayIndex);
				}
			}

			uint8_t activeSlot = 0u;

			for (auto const pHouse : HouseClass::Array)
			{
				if (activeSlot >= 8u)
					break;

				if (!pHouse || pHouse->IsNeutral() || NeuralAI::IsSpectatorHouse(pHouse))
					continue;

				if (pHouse->ArrayIndex < 0 || pHouse->ArrayIndex >= static_cast<int>(MAX_HOUSES))
					continue;

				const size_t h = static_cast<size_t>(pHouse->ArrayIndex);
				const HouseMatchCounters& cnt = State.HouseCounters[h];
				V2RolloutOutcome out {};
				out.HouseIdx = static_cast<uint8_t>(pHouse->ArrayIndex);
				out.PolicySlot = (State.HousePolicySlot[h] >= 0) ? static_cast<uint8_t>(State.HousePolicySlot[h]) : 255u;
				out.SideKind = static_cast<uint8_t>(State.HouseSideKind[h]);
				out.Defeated = pHouse->Defeated ? 1u : 0u;
				out.Won = (out.HouseIdx == winnerHouseIdx
					|| (winnerPolicySlot <= 1u && out.PolicySlot == winnerPolicySlot)
					|| pHouse->IsWinner) ? 1u : 0u;
				out.TeamId = 0u;
				out.CountryIdx = pHouse->Type ? static_cast<int16_t>(pHouse->Type->ArrayIndex) : -1;
				out.SurvivedFrames = pHouse->Defeated
					? cnt.SurvivedFrames
					: static_cast<uint32_t>(std::max(0, finalFrame));
				out.FinalScore = houseScores[h];
				out.FinalNetWorth = ComputeHouseNetWorth(pHouse);
				out.TotalValueKilled = cnt.TotalValueKilled;
				out.TotalValueLost = cnt.TotalValueLost;
				out.EnemyProdDestroyedVal = cnt.EnemyProdDestroyedVal;
				out.OwnProdLostVal = cnt.OwnProdLostVal;
				out.TotalOreHarvested = cnt.TotalOreHarvested;
				out.ScenarioObjectiveQ16 = GetScenarioObjectiveForHouse(pHouse->ArrayIndex);

				for (int q = 0; q < 5; ++q)
					out.UnitsBuilt[q] = cnt.UnitsBuilt[q];

				out.TacticalSteps = cnt.TacticalSteps;
				out.ProdSteps = cnt.ProdSteps;
				out.StuckUnitTicks = cnt.StuckUnitTicks;
				out.BlackoutTicks = cnt.BlackoutTicks;
				out.ZeroIncomeTicks = cnt.ZeroIncomeTicks;

				int32_t bestOppScore = 0;
				int32_t bestOppObj = 0;

				for (auto const pOther : HouseClass::Array)
				{
					if (!pOther || pOther == pHouse || pOther->IsNeutral()
						|| NeuralAI::IsSpectatorHouse(pOther) || pHouse->IsAlliedWith(pOther))
					{
						continue;
					}

					if (pOther->ArrayIndex >= 0 && pOther->ArrayIndex < static_cast<int>(MAX_HOUSES))
					{
						const size_t oi = static_cast<size_t>(pOther->ArrayIndex);
						bestOppScore = std::max(bestOppScore, houseScores[oi]);

						if (scenarioActive && !pOther->Defeated)
							bestOppObj = std::max(bestOppObj, houseObjectives[oi]);
					}
				}

				// Deterministic integer terminal reward in Q16: Stalemate/true-tie -0.25, FrameLimit margin +/-0.375..0.875, KO +1.00..+1.30 / -1.00
				if (endReason == V2EndReason::Stalemate
					|| (endReason == V2EndReason::FrameLimit && winnerHouseIdx == 255u && winnerPolicySlot == 255u))
				{
					out.TerminalRewardQ16 = -16384;
				}
				else if (endReason == V2EndReason::FrameLimit)
				{
					const int64_t ownS = static_cast<int64_t>(std::max<int32_t>(0, out.FinalScore));
					const int64_t oppS = static_cast<int64_t>(std::max<int32_t>(0, bestOppScore));
					const int64_t denom = std::max<int64_t>(1LL, ownS + oppS);
					const int64_t diffAbs = (ownS >= oppS) ? (ownS - oppS) : (oppS - ownS);
					const int32_t scoreMarginQ16 = static_cast<int32_t>(
						std::clamp<int64_t>((diffAbs * 65536LL) / denom, 0LL, 65536LL));
					int32_t absMarginQ16 = scoreMarginQ16;

					if (scenarioActive)
					{
						const int32_t ownObj = std::clamp<int32_t>(out.ScenarioObjectiveQ16, 0, 65536);
						const int32_t oppObj = std::clamp<int32_t>(bestOppObj, 0, 65536);
						const int32_t objMarginQ16 = (ownObj >= oppObj) ? (ownObj - oppObj) : (oppObj - ownObj);

						if (objMarginQ16 >= 3277)
							absMarginQ16 = std::max(scoreMarginQ16, objMarginQ16);
					}

					const int32_t magQ16 = 24576
						+ static_cast<int32_t>((static_cast<int64_t>(absMarginQ16) * 32768LL) / 65536LL);
					out.TerminalRewardQ16 = (out.Won != 0u) ? magQ16 : -magQ16;
				}
				else if (out.Won != 0u)
				{
					const uint32_t maxF = std::max<uint32_t>(1u, State.EffectiveMaxFrames > 0u ? State.EffectiveMaxFrames : 72000u);
					const uint32_t clampedF = std::min<uint32_t>(out.SurvivedFrames, maxF);
					const int32_t fastBonusQ16 = static_cast<int32_t>((static_cast<uint64_t>(maxF - clampedF) * 19661ULL) / maxF);
					out.TerminalRewardQ16 = 65536 + fastBonusQ16;
				}
				else
				{
					out.TerminalRewardQ16 = -65536;
				}

				WriteRolloutOutcome(activeSlot, out);
				activeSlot++;
			}

			FinalizeRollout(static_cast<uint32_t>(std::max(0, finalFrame)), endReason,
				activeSlot, winnerPolicySlot, winnerHouseIdx, fateCount);
		}

		void LogDesyncTraceTick(int frame) noexcept
		{
			if (!State.TraceDesync)
				return;

			uint64_t hash = 14695981039346656037ULL;
			FeedFnvVal(hash, frame);

			for (auto const pHouse : HouseClass::Array)
			{
				if (!pHouse || pHouse->IsNeutral() || NeuralAI::IsSpectatorHouse(pHouse))
					continue;

				FeedFnvVal(hash, pHouse->ArrayIndex);
				FeedFnvVal(hash, pHouse->Available_Money());
				FeedFnvVal(hash, pHouse->OwnedBuildings);
				FeedFnvVal(hash, pHouse->OwnedUnits);
				FeedFnvVal(hash, pHouse->OwnedInfantry);
				FeedFnvVal(hash, pHouse->OwnedAircraft);
				FeedFnvVal(hash, pHouse->TotalKilledUnits);
				FeedFnvVal(hash, pHouse->TotalKilledBuildings);
			}

			Debug::Log("[NeuralAIv2] DESYNC_TRACE frame=%d hash=%016llX\n", frame, hash);
		}

		void FinishV2MatchAtomic(V2EndReason endReason, uint8_t winnerPolicySlot, uint8_t winnerHouseIdx) noexcept
		{
			if (State.MatchFinalized)
				return;

			State.MatchFinalized = true;
			const int finalFrame = Unsorted::CurrentFrame;

			std::array<int32_t, MAX_HOUSES> houseScores {};
			std::array<int32_t, MAX_HOUSES> houseObjectives {};
			const bool scenarioActive = IsScenarioActive();

			for (auto const pHouse : HouseClass::Array)
			{
				if (!pHouse || pHouse->IsNeutral() || NeuralAI::IsSpectatorHouse(pHouse))
					continue;

				if (pHouse->ArrayIndex >= 0 && pHouse->ArrayIndex < static_cast<int>(MAX_HOUSES))
				{
					const size_t hi = static_cast<size_t>(pHouse->ArrayIndex);
					houseScores[hi] = ComputeHouseScore(pHouse);

					if (scenarioActive)
						houseObjectives[hi] = GetScenarioObjectiveForHouse(pHouse->ArrayIndex);
				}
			}

			// Resolve winner by engine flag, scenario objective lead, or score if not already identified
			if (winnerHouseIdx == 255u)
			{
				int flagWinnerIdx = -1;
				int bestHouseIdx = -1;
				int32_t bestScore = -1;
				bool scoreTieAcrossSides = false;
				int bestObjHouseIdx = -1;
				int32_t bestObj = -1;
				HouseClass* pBestObjHouse = nullptr;

				for (auto const pHouse : HouseClass::Array)
				{
					if (!pHouse || pHouse->IsNeutral() || NeuralAI::IsSpectatorHouse(pHouse))
						continue;

					if (pHouse->ArrayIndex < 0 || pHouse->ArrayIndex >= static_cast<int>(MAX_HOUSES))
						continue;

					if (pHouse->IsWinner)
					{
						flagWinnerIdx = pHouse->ArrayIndex;
						break;
					}

					if (pHouse->Defeated)
						continue;

					const size_t hi = static_cast<size_t>(pHouse->ArrayIndex);
					const int32_t score = houseScores[hi];

					if (score > bestScore)
					{
						bestScore = score;
						bestHouseIdx = pHouse->ArrayIndex;
						scoreTieAcrossSides = false;
					}
					else if (score == bestScore && bestHouseIdx >= 0
						&& State.HousePolicySlot[hi]
							!= State.HousePolicySlot[static_cast<size_t>(bestHouseIdx)])
					{
						scoreTieAcrossSides = true;
					}

					if (scenarioActive)
					{
						const int32_t obj = std::clamp<int32_t>(houseObjectives[hi], 0, 65536);

						if (obj > bestObj)
						{
							bestObj = obj;
							bestObjHouseIdx = pHouse->ArrayIndex;
							pBestObjHouse = pHouse;
						}
					}
				}

				if (flagWinnerIdx >= 0)
				{
					bestHouseIdx = flagWinnerIdx;
				}
				else
				{
					bool resolvedByObjective = false;

					if (endReason == V2EndReason::FrameLimit && scenarioActive && pBestObjHouse && bestObjHouseIdx >= 0)
					{
						int32_t bestOppObj = 0;

						for (auto const pOther : HouseClass::Array)
						{
							if (!pOther || pOther == pBestObjHouse || pOther->Defeated
								|| pOther->IsNeutral() || NeuralAI::IsSpectatorHouse(pOther)
								|| pBestObjHouse->IsAlliedWith(pOther))
							{
								continue;
							}

							if (pOther->ArrayIndex >= 0 && pOther->ArrayIndex < static_cast<int>(MAX_HOUSES))
							{
								const int32_t oObj = std::clamp<int32_t>(
									houseObjectives[static_cast<size_t>(pOther->ArrayIndex)], 0, 65536);
								bestOppObj = std::max(bestOppObj, oObj);
							}
						}

						if ((bestObj - bestOppObj) >= 3277)
						{
							bestHouseIdx = bestObjHouseIdx;
							resolvedByObjective = true;
						}
					}

					if (!resolvedByObjective && scoreTieAcrossSides)
						bestHouseIdx = -1;
				}

				if (bestHouseIdx >= 0 && bestHouseIdx < static_cast<int>(MAX_HOUSES))
				{
					winnerHouseIdx = static_cast<uint8_t>(bestHouseIdx);
					const int8_t pSlot = State.HousePolicySlot[static_cast<size_t>(bestHouseIdx)];
					winnerPolicySlot = (pSlot == 0 || pSlot == 1) ? static_cast<uint8_t>(pSlot) : 255u;
				}
			}
			else if (winnerHouseIdx < MAX_HOUSES && winnerPolicySlot == 255u)
			{
				const int8_t pSlot = State.HousePolicySlot[winnerHouseIdx];
				winnerPolicySlot = (pSlot == 0 || pSlot == 1) ? static_cast<uint8_t>(pSlot) : 255u;
			}

			if (IsHumanRecorderActive())
				StopHumanRecorderWithWinner(winnerHouseIdx == 255u ? -1 : static_cast<int>(winnerHouseIdx));

			FinalizeBackpackOnMatchEnd(finalFrame, winnerHouseIdx, State.HouseAssignedToV2.data(), houseScores.data());
			EmitTerminalRolloutSteps(finalFrame);
			FinalizeFatesAndOutcomes(finalFrame, endReason, winnerPolicySlot, winnerHouseIdx);
			PublishTelemetryNow(true, endReason, winnerPolicySlot,
				(V2TrainSlot >= 0) ? PollViewRequest(V2TrainSlot) : 0u);

			if (State.TraceDesync)
				LogDesyncTraceTick(finalFrame);

			Debug::Log("[NeuralAIv2] Match finalized at frame=%d reason=%u winnerHouse=%u winnerSlot=%u steps=%u.\n",
				finalFrame, static_cast<unsigned>(endReason), static_cast<unsigned>(winnerHouseIdx),
				static_cast<unsigned>(winnerPolicySlot), GetRolloutStepsWritten());

			if (V2HeadlessMode)
				Game::IsActive = false;
		}
	}

	void BootstrapEarlyFromProcess() noexcept
	{
		if (State.EarlyBootstrapped)
			return;

		State.EarlyBootstrapped = true;

		const char* pCmd = GetCommandLineA();
		const bool cmdV2Headless = pCmd && (std::strstr(pCmd, "-TRAIN_V2_HEADLESS") != nullptr
			|| std::strstr(pCmd, "-TrainV2Headless") != nullptr);
		const bool cmdV2Slot = pCmd && (std::strstr(pCmd, "-TrainV2Slot=") != nullptr
			|| std::strstr(pCmd, "-TRAIN_V2_SLOT=") != nullptr);
		const bool envV2Enabled = ReadEnvBoolFlag("PHOBOS_V2_ENABLED");
		const bool envV2Headless = ReadEnvBoolFlag("PHOBOS_V2_HEADLESS");

		char slotBuf[32] {};
		const bool envV2Slot = ReadEnvString("PHOBOS_V2_SLOT", slotBuf, sizeof(slotBuf));

		if ((cmdV2Headless || cmdV2Slot || envV2Headless) && HasV1TrainingFlagsOnCmdOrEnv())
		{
			RejectV1V2Conflict();
			return;
		}

		if (cmdV2Headless || envV2Headless)
		{
			V2HeadlessMode = true;
			EngineHeadless::Enabled = true;
			NeuralAI::V2ExclusiveHeadless = true;
			State.Active = true;
		}

		if (envV2Slot)
		{
			V2TrainSlot = std::clamp(std::atoi(slotBuf), 0, 63);
			State.Active = true;
		}

		if (envV2Enabled)
			State.Active = true;

		if (V2HeadlessMode && V2TrainSlot < 0)
			V2TrainSlot = 1;
	}

	void ParseCommandLineArg(const char* pArg) noexcept
	{
		if (!pArg || State.ConflictRefused)
			return;

		if (_stricmp(pArg, "-TRAIN_V2_HEADLESS") == 0 || _stricmp(pArg, "-TrainV2Headless") == 0)
		{
			if (HasV1TrainingFlagsOnCmdOrEnv())
			{
				RejectV1V2Conflict();
				return;
			}

			V2HeadlessMode = true;
			EngineHeadless::Enabled = true;
			NeuralAI::V2ExclusiveHeadless = true;
			State.Active = true;

			if (V2TrainSlot < 0)
				V2TrainSlot = 1;

			Debug::Log("[NeuralAIv2] Isolated v2 Headless Mode enabled (-TRAIN_V2_HEADLESS, slot=%d).\n", V2TrainSlot);
		}
		else if (_strnicmp(pArg, "-TrainV2Slot=", 13) == 0)
		{
			if (HasV1TrainingFlagsOnCmdOrEnv())
			{
				RejectV1V2Conflict();
				return;
			}

			V2TrainSlot = std::clamp(std::atoi(pArg + 13), 0, 63);
			State.Active = true;
			Debug::Log("[NeuralAIv2] Training slot set to %d.\n", V2TrainSlot);
		}
	}

	void Initialize() noexcept
	{
		if (State.ConflictRefused)
			return;

		if (V2HeadlessMode && V2TrainSlot >= 0)
			OpenOrCreateTelemetryShm(V2TrainSlot);
	}

	void Shutdown() noexcept
	{
		StopHumanRecorder(0u);
		ResetBackpackState();
		ShutdownCommander();
		UnloadAllPolicySlotModels();
		CloseAllIpc();
		State.BrainSlots[0] = V2BrainSlotBuffer {};
		State.BrainSlots[1] = V2BrainSlotBuffer {};
		State.Fates.clear();
		State.FateIndexByUid.clear();
	}

	void OnScenarioStart() noexcept
	{
		ResetTelemetrySwStrikes();

		if (State.ConflictRefused)
			return;

		State.MatchSerial++;
		State.MatchFinalized = false;
		State.LoadedFromSave = false;
		State.ControlLoaded = false;
		State.BrainSlots[0] = V2BrainSlotBuffer {};
		State.BrainSlots[1] = V2BrainSlotBuffer {};
		State.BrainRefusalCode[0] = 0u;
		State.BrainRefusalCode[1] = 0u;
		State.RuntimeErrorCode[0] = 0u;
		State.RuntimeErrorCode[1] = 0u;
		State.HouseAssignedToV2.fill(false);
		State.HousePolicySlot.fill(-1);
		State.HouseSideKind.fill(V2SideKind::StockAI);
		State.HouseCounters.fill(HouseMatchCounters {});
		State.Fates.clear();
		State.FateIndexByUid.clear();
		State.LastCombatFrame = 0;
		State.LastTotalKillsAndCaptures = 0;
		State.LastFpsTick = GetTickCount();
		State.FramesSinceFpsTick = 0u;
		State.MeasuredFps = 0u;
		State.LatencyRing.fill(0u);
		State.LatencyWriteCount = 0u;
		State.OreCacheMatchSerial = -1;
		State.OreCacheFrame = -100000;
		State.CachedOreFields.clear();
		State.TelemetrySightBits.clear();
		State.TelemetryGapBits.clear();
		State.TelemetryExploredBits.clear();
		State.TelemetryViewerHouseIdx.fill(-1);

		ResetScenarioSpawner();
		ResetSpatialStateForMatch();
		ResetForceSummaryForMatch();
		ResetAllEventRings();
		ResetObservationStateForMatch();
		ResetAllTaskStates(State.MatchSerial);
		ResetCommanderForMatch(State.MatchSerial);
		ResetBackpackState();
		UnloadAllPolicySlotModels();
		SetPolicyBrainLoaded(0u, false);
		SetPolicyBrainLoaded(1u, false);

		State.RulesSignature = ComputeV2RulesSignature();
		State.FeatureSchemaHash = GetFeatureSchemaHash();
		ApplyEnvControlDefaults(State.Control);

		if (V2TrainSlot >= 0)
		{
			V2ControlShm shmCtrl {};

			if (OpenControlShm(V2TrainSlot, shmCtrl))
			{
				State.Control = shmCtrl;
				State.ControlLoaded = true;
				State.Active = true;
			}
		}

		State.TraceDesync = (State.Control.TraceDesync != 0u) || ReadEnvBoolFlag("PHOBOS_V2_TRACE_DESYNC");
		State.EffectiveMaxFrames = State.Control.MaxFrames;
		State.EffectiveStalemateFrames = State.Control.NoCombatStalemateFrames;

		if (V2HeadlessMode && State.EffectiveMaxFrames == 0u && State.Control.ScenarioId == 0u)
			State.EffectiveMaxFrames = 72000u;

		// Non-headless INI / CnCNet Client selector: NeuralAI.Version=1 (default v1 legacy),
		// 2 = Neural AI v2 (loads Resources\AIv2\ai_v2_brain.bin with automatic fallback to v1), 0 = Stock AI.
		if (!V2HeadlessMode && !State.ControlLoaded && !State.Active)
		{
			if (ShouldEnableV2FromRulesOrSpawn())
			{
				State.Active = true;
				Debug::Log("[NeuralAIv2] Activated via NeuralAI.Version=2 (fallback to v1 if ai_v2_brain.bin unavailable).\n");
			}
		}

		// Load PHV2BRN brains strictly from v2 SHM or v2 disk directory and validate into SSE2 policy slots
		if (State.Active)
		{
			if (V2TrainSlot >= 0)
				LoadBrainsFromShm(V2TrainSlot, State.BrainSlots);

			TryLoadFallbackDiskBrains();

			const uint64_t expectedSchema = State.ControlLoaded ? State.Control.FeatureSchemaHashExpected : 0ULL;
			const uint64_t expectedRules = State.ControlLoaded ? State.Control.RulesSignatureExpected : 0ULL;

			for (int slot = 0; slot < 2; ++slot)
			{
				if (!State.BrainSlots[slot].Loaded)
					continue;

				uint8_t refusal = 0u;
				const bool loadedOk = LoadPolicySlotModel(
					slot,
					State.BrainSlots[slot].Bytes.data(),
					State.BrainSlots[slot].Bytes.size(),
					refusal,
					expectedSchema,
					expectedRules);
				State.BrainRefusalCode[slot] = refusal;
				SetPolicyBrainLoaded(static_cast<uint8_t>(slot), loadedOk);

				Debug::Log("[NeuralAIv2] Policy slot %d PHV2BRN load: %s (refusal=%u:%s, fnv=%016llX).\n",
					slot, loadedOk ? "OK" : "REFUSED", static_cast<unsigned>(refusal),
					Phv2RefusalName(static_cast<Phv2Refusal>(refusal)), State.BrainSlots[slot].Fnv1a64);
			}

			if (State.BrainSlots[0].Loaded && IsPolicySlotModelLoaded(0))
			{
				LoadBackpackForMatch(
					V2HeadlessMode,
					State.BrainSlots[0].Fnv1a64,
					State.BrainSlots[0].BrainGen,
					State.RulesSignature,
					State.MatchSerial);
			}
		}

		const bool needFrozenV1 = V2HeadlessMode
			&& (static_cast<V2SideKind>(State.Control.SideKind[0]) == V2SideKind::FrozenV1Sparring
				|| static_cast<V2SideKind>(State.Control.SideKind[1]) == V2SideKind::FrozenV1Sparring);

		if (V2HeadlessMode)
			NeuralAI::PrepareForV2HeadlessMatch(needFrozenV1, State.Control.V1FrozenDir);

		// Deterministic per-house PolicySlot and V2Commander assignment (covers V2, FrozenV1Sparring, and StockAI)
		AssignHousesToV2ForMatch();

		// Open v2 Telemetry and Rollout SHM blocks strictly under Local\PhobosAIv2_*
		if (V2HeadlessMode || State.ControlLoaded)
		{
			if (V2TrainSlot >= 0)
				OpenOrCreateTelemetryShm(V2TrainSlot);

			if (State.Control.RecordRollout != 0u && V2TrainSlot >= 0)
			{
				V2RolloutInitParams initParams {};
				initParams.MatchId = State.Control.MatchId;
				initParams.SlotIndex = static_cast<uint32_t>(V2TrainSlot);
				initParams.ScenarioId = State.Control.ScenarioId;
				initParams.RulesSignature = State.RulesSignature;
				initParams.FeatureSchemaHash = State.FeatureSchemaHash;
				initParams.BrainFnv1a64[0] = State.BrainSlots[0].Fnv1a64;
				initParams.BrainFnv1a64[1] = State.BrainSlots[1].Fnv1a64;
				initParams.BrainGen[0] = State.BrainSlots[0].BrainGen;
				initParams.BrainGen[1] = State.BrainSlots[1].BrainGen;
				initParams.MatchSeed = static_cast<uint32_t>(Game::Seed);
				std::memcpy(initParams.MatchToken, State.Control.MatchToken, sizeof(initParams.MatchToken));

				if (ScenarioClass::Instance && ScenarioClass::Instance->FileName[0])
					std::strncpy(initParams.MapName, ScenarioClass::Instance->FileName, sizeof(initParams.MapName) - 1u);

				OpenOrCreateRolloutShm(V2TrainSlot, initParams);
			}
		}

		PopulateTypeTableForMatch();

		if (V2HeadlessMode)
		{
			// Silence audio mixer and keep stealth window minimized in headless mode
			reinterpret_cast<void(__fastcall*)()>(0x407020)();

			if (Game::hWnd && !IsIconic(Game::hWnd))
			{
				ReleaseCapture();
				ShowWindow(Game::hWnd, SW_SHOWMINNOACTIVE);
			}

			PublishTelemetryNow(false, V2EndReason::None, 255u);
			StartHumanRecorder();
		}
		else
		{
			StartHumanRecorder();
		}
	}

	void OnScenarioEnd(bool playerWon) noexcept
	{
		if (SessionClass::IsCampaign() || State.ConflictRefused)
			return;

		if (IsHumanRecorderActive())
			StopHumanRecorder(playerWon ? 1u : 2u);

		if (State.Active && !State.MatchFinalized)
			FinishV2MatchAtomic(V2EndReason::OneSideLeft, 255u, 255u);
	}

	void OnSavedGameRead(bool succeeded) noexcept
	{
		State.SavedGameReadOk = succeeded;
	}

	void OnSavedGameLoaded() noexcept
	{
		const bool readOk = State.SavedGameReadOk;
		State.SavedGameReadOk = false;

		ResetTelemetrySwStrikes();
		State.LoadedFromSave = true;
		State.MatchFinalized = false;
		State.ControlLoaded = false;
		State.BrainRefusalCode[0] = 0u;
		State.BrainRefusalCode[1] = 0u;
		State.RuntimeErrorCode[0] = 0u;
		State.RuntimeErrorCode[1] = 0u;
		State.HouseAssignedToV2.fill(false);
		State.HousePolicySlot.fill(-1);
		State.HouseSideKind.fill(V2SideKind::StockAI);
		State.HouseCounters.fill(HouseMatchCounters {});
		State.Fates.clear();
		State.FateIndexByUid.clear();
		State.OreCacheMatchSerial = -1;
		State.OreCacheFrame = -100000;
		State.CachedOreFields.clear();
		State.TelemetrySightBits.clear();
		State.TelemetryGapBits.clear();
		State.TelemetryExploredBits.clear();
		State.TelemetryViewerHouseIdx.fill(-1);

		OnHumanRecorderSavedGameLoaded();
		State.MatchSerial++;
		ResetScenarioSpawner();
		ResetSpatialStateForMatch();
		ResetForceSummaryForMatch();
		ResetAllEventRings();
		ResetObservationStateForMatch();
		ResetAllTaskStates(State.MatchSerial);
		ResetCommanderForMatch(State.MatchSerial);
		ResetBackpackState();

		if (State.ConflictRefused || !readOk)
		{
			State.Active = false;
			return;
		}

		int initialKillsAndCaptures = 0;

		for (auto const pHouse : HouseClass::Array)
		{
			if (!pHouse || pHouse->IsNeutral() || NeuralAI::IsSpectatorHouse(pHouse))
				continue;

			initialKillsAndCaptures
				+= pHouse->TotalKilledUnits + pHouse->TotalKilledBuildings + pHouse->StolenBuildingsCredits;
		}

		State.LastTotalKillsAndCaptures = initialKillsAndCaptures;
		State.LastCombatFrame = initialKillsAndCaptures > 0 ? Unsorted::CurrentFrame : 0;
		State.RulesSignature = ComputeV2RulesSignature();
		State.FeatureSchemaHash = GetFeatureSchemaHash();
		ApplyEnvControlDefaults(State.Control);

		State.Active = V2HeadlessMode || ReadEnvBoolFlag("PHOBOS_V2_ENABLED");

		if (!V2HeadlessMode && !State.Active && ShouldEnableV2FromRulesOrSpawn())
			State.Active = true;

		if (State.Active)
		{
			TryLoadFallbackDiskBrains();

			for (int slot = 0; slot < 2; ++slot)
			{
				if (!State.BrainSlots[slot].Loaded)
				{
					SetPolicyBrainLoaded(static_cast<uint8_t>(slot), false);
					continue;
				}

				if (IsPolicySlotModelLoaded(slot))
				{
					SetPolicyBrainLoaded(static_cast<uint8_t>(slot), true);
					continue;
				}

				uint8_t refusal = 0u;
				const bool loadedOk = LoadPolicySlotModel(
					slot,
					State.BrainSlots[slot].Bytes.data(),
					State.BrainSlots[slot].Bytes.size(),
					refusal,
					0ULL,
					0ULL);
				State.BrainRefusalCode[slot] = refusal;
				SetPolicyBrainLoaded(static_cast<uint8_t>(slot), loadedOk);
			}

			if (State.BrainSlots[0].Loaded && IsPolicySlotModelLoaded(0))
			{
				LoadBackpackForMatch(
					V2HeadlessMode,
					State.BrainSlots[0].Fnv1a64,
					State.BrainSlots[0].BrainGen,
					State.RulesSignature,
					State.MatchSerial);
			}
		}

		PopulateTypeTableForMatch();
		AssignHousesToV2ForMatch();
	}

	void OnLogicFrameBeforeUpdate() noexcept
	{
		if (!State.Active || State.LoadedFromSave || Unsorted::CurrentFrame < 1)
			return;

		if (State.Control.ScenarioId > 0u || State.Control.NumScenarioOverrides > 0u)
			TrySpawnScenarioAtFrame1(State.Control, State.HousePolicySlot.data());
	}

	void OnLogicFrameTick() noexcept
	{
		if (IsHumanRecorderActive())
			SampleHumanRecorderFrameConst();

		if (!V2HeadlessMode && State.Active && !State.MatchFinalized)
		{
			const int frame = Unsorted::CurrentFrame;

			if (frame > 0 && (frame % 30 == 0))
			{
				if (IsScenarioActive())
				{
					uint8_t scenarioWinSlot = 255u;
					uint8_t scenarioWinHouse = 255u;

					if (EvaluateScenarioStatus(frame, State.HousePolicySlot.data(), scenarioWinSlot, scenarioWinHouse))
						FinishV2MatchAtomic(V2EndReason::ScenarioSuccess, scenarioWinSlot, scenarioWinHouse);
				}

				if (!State.MatchFinalized && IsTelemetryOpen())
				{
					const uint32_t viewReq = (V2TrainSlot >= 0) ? PollViewRequest(V2TrainSlot) : 0u;

					if (viewReq != 0u || (frame % 60 == 0))
						PublishTelemetryNow(false, V2EndReason::None, 255u, viewReq);
				}
			}
		}

		if (State.TraceDesync && Unsorted::CurrentFrame > 0 && (Unsorted::CurrentFrame % 60 == 0))
			LogDesyncTraceTick(Unsorted::CurrentFrame);
	}

	void OnHeadlessFrameTick() noexcept
	{
		if (!V2HeadlessMode || State.MatchFinalized)
			return;

		State.FramesSinceFpsTick++;
		const DWORD nowTick = GetTickCount();

		if ((nowTick - State.LastFpsTick) >= 1000u)
		{
			const DWORD elapsed = std::max<DWORD>(1u, nowTick - State.LastFpsTick);
			State.MeasuredFps = (State.FramesSinceFpsTick * 1000u) / elapsed;
			State.FramesSinceFpsTick = 0u;
			State.LastFpsTick = nowTick;
		}

		const int frame = Unsorted::CurrentFrame;

		if (frame % 30 != 0)
			return;

		int totalKillsAndCaptures = 0;
		int aliveCombatHouses = 0;
		int lastAliveHouseIdx = -1;
		std::vector<HouseClass*> aliveCombatList;

		for (auto const pHouse : HouseClass::Array)
		{
			if (!pHouse || pHouse->IsNeutral() || NeuralAI::IsSpectatorHouse(pHouse))
				continue;

			totalKillsAndCaptures
				+= pHouse->TotalKilledUnits + pHouse->TotalKilledBuildings + pHouse->StolenBuildingsCredits;

			if (!pHouse->Defeated
				&& (pHouse->OwnedBuildings > 0 || pHouse->OwnedUnits > 0 || pHouse->OwnedInfantry > 0 || pHouse->OwnedAircraft > 0))
			{
				aliveCombatHouses++;
				lastAliveHouseIdx = pHouse->ArrayIndex;
				aliveCombatList.push_back(pHouse);

				if (pHouse->ArrayIndex >= 0 && pHouse->ArrayIndex < static_cast<int>(MAX_HOUSES))
					State.HouseCounters[static_cast<size_t>(pHouse->ArrayIndex)].SurvivedFrames = static_cast<uint32_t>(std::max(0, frame));
			}
		}

		bool hasHostilePairAlive = false;

		for (size_t i = 0; i < aliveCombatList.size() && !hasHostilePairAlive; ++i)
		{
			for (size_t j = i + 1; j < aliveCombatList.size(); ++j)
			{
				if (!aliveCombatList[i]->IsAlliedWith(aliveCombatList[j])
					|| !aliveCombatList[j]->IsAlliedWith(aliveCombatList[i]))
				{
					hasHostilePairAlive = true;
					break;
				}
			}
		}

		if (totalKillsAndCaptures > State.LastTotalKillsAndCaptures)
		{
			State.LastTotalKillsAndCaptures = totalKillsAndCaptures;
			State.LastCombatFrame = frame;
		}

		uint8_t scenarioWinSlot = 255u;
		uint8_t scenarioWinHouse = 255u;
		const bool scenarioEarlyWin = IsScenarioActive()
			&& EvaluateScenarioStatus(frame, State.HousePolicySlot.data(), scenarioWinSlot, scenarioWinHouse);

		// Deterministic termination priority per phase2_rl_curriculum.md §3.3
		if (frame > 150 && (aliveCombatHouses <= 1 || !hasHostilePairAlive))
		{
			uint8_t winHouse = (lastAliveHouseIdx >= 0 && lastAliveHouseIdx < static_cast<int>(MAX_HOUSES))
				? static_cast<uint8_t>(lastAliveHouseIdx)
				: 255u;
			uint8_t winSlot = 255u;

			if (winHouse < MAX_HOUSES && State.HousePolicySlot[winHouse] >= 0)
				winSlot = static_cast<uint8_t>(State.HousePolicySlot[winHouse]);

			FinishV2MatchAtomic(V2EndReason::OneSideLeft, winSlot, winHouse);
			return;
		}

		if (scenarioEarlyWin)
		{
			FinishV2MatchAtomic(V2EndReason::ScenarioSuccess, scenarioWinSlot, scenarioWinHouse);
			return;
		}

		if (PollControlStopRequested() != 0u)
		{
			FinishV2MatchAtomic(V2EndReason::Stopped, 255u, 255u);
			return;
		}

		if (State.EffectiveMaxFrames > 0u && frame >= static_cast<int>(State.EffectiveMaxFrames))
		{
			FinishV2MatchAtomic(V2EndReason::FrameLimit, 255u, 255u);
			return;
		}

		if (State.EffectiveStalemateFrames > 0u && frame > 12000
			&& (frame - State.LastCombatFrame) >= static_cast<int>(State.EffectiveStalemateFrames))
		{
			FinishV2MatchAtomic(V2EndReason::Stalemate, 255u, 255u);
			return;
		}

		if (IsTelemetryOpen() && (frame % 30 == 0))
		{
			const uint32_t viewReq = (V2TrainSlot >= 0) ? PollViewRequest(V2TrainSlot) : 0u;

			if (viewReq != 0u || (frame % 60 == 0))
				PublishTelemetryNow(false, V2EndReason::None, 255u, viewReq);
		}
	}

	// ---- Event fan-out entry points declared in V2Bridge.h ----

	void OnTechnoKilled(TechnoClass* pVictim, TechnoClass* pKiller) noexcept
	{
		if (!pVictim || !pKiller)
			return;

		State.LastCombatFrame = Unsorted::CurrentFrame;
		NotifyPrimitivesTechnoKilled(pVictim, pKiller);

		auto const pKillerHouse = pKiller->Owner;
		auto const pVictimHouse = pVictim->Owner;
		auto const pVictimType = pVictim->GetTechnoType();
		const int32_t victimCost = pVictimType ? std::max(0, pVictimType->Cost) : 0;

		// Credit enemy kill deltas strictly for hostile non-neutral targets (anti-reward-hacking)
		if (pKillerHouse && pVictimHouse
			&& !pVictimHouse->IsAlliedWith(pKillerHouse) && !pVictimHouse->IsNeutral()
			&& pKillerHouse->ArrayIndex >= 0 && pKillerHouse->ArrayIndex < static_cast<int>(MAX_HOUSES))
		{
			HouseMatchCounters& kc = State.HouseCounters[static_cast<size_t>(pKillerHouse->ArrayIndex)];
			kc.TotalValueKilled += victimCost;
			kc.DeltaKilled += victimCost;

			if (pVictim->WhatAmI() == AbstractType::Building
				&& IsProductionOrKeyBuilding(static_cast<const BuildingTypeClass*>(pVictimType)))
			{
				kc.EnemyProdDestroyedVal += victimCost;
				kc.DeltaEnemyProd += victimCost;
			}

			auto const it = State.FateIndexByUid.find(pKiller->UniqueID);

			if (it != State.FateIndexByUid.end() && it->second < State.Fates.size())
			{
				V2UnitFateRecord& killerFate = State.Fates[it->second];

				if (killerFate.Kills < 65535u)
					killerFate.Kills++;

				killerFate.ValueDestroyed += victimCost;
			}
		}
	}

	void OnTechnoDestroyed(TechnoClass* pVictim, TechnoClass* pKiller) noexcept
	{
		if (!pVictim)
			return;

		State.LastCombatFrame = Unsorted::CurrentFrame;
		OnEventTechnoDestroyed(pVictim, pKiller);
		OnHumanRecorderTechnoDestroyed(pVictim, pKiller);
		NotifyPrimitivesTechnoDestroyed(pVictim, pKiller);
		NotifyScenarioTechnoDestroyed(pVictim);

		auto const pVictimHouse = pVictim->Owner;
		auto const pVictimType = pVictim->GetTechnoType();
		const int32_t victimCost = pVictimType ? std::max(0, pVictimType->Cost) : 0;

		if (pVictimHouse && pVictimHouse->ArrayIndex >= 0 && pVictimHouse->ArrayIndex < static_cast<int>(MAX_HOUSES))
		{
			HouseMatchCounters& vc = State.HouseCounters[static_cast<size_t>(pVictimHouse->ArrayIndex)];
			vc.TotalValueLost += victimCost;
			vc.DeltaLost += victimCost;

			if (pVictim->WhatAmI() == AbstractType::Building
				&& IsProductionOrKeyBuilding(static_cast<const BuildingTypeClass*>(pVictimType)))
			{
				vc.OwnProdLostVal += victimCost;
				vc.DeltaOwnProd += victimCost;
			}
		}

		auto const it = State.FateIndexByUid.find(pVictim->UniqueID);

		if (it != State.FateIndexByUid.end() && it->second < State.Fates.size())
		{
			V2UnitFateRecord& victimFate = State.Fates[it->second];
			victimFate.Fate = 1u;
			victimFate.EndFrame = static_cast<uint32_t>(std::max(0, Unsorted::CurrentFrame));
			victimFate.KillerHouse = (pKiller && pKiller->Owner && pKiller->Owner->ArrayIndex >= 0
				&& pKiller->Owner->ArrayIndex < static_cast<int>(MAX_HOUSES))
				? static_cast<uint8_t>(pKiller->Owner->ArrayIndex)
				: 255u;
		}
	}

	void OnBuildingDamaged(BuildingClass* pBld, TechnoClass* pAttacker, HouseClass* pAttackerHouse) noexcept
	{
		if (!pBld)
			return;

		State.LastCombatFrame = Unsorted::CurrentFrame;
		OnEventBuildingDamaged(pBld, pAttacker, pAttackerHouse);
		NotifyPrimitivesBuildingDamaged(pBld, pAttacker, pAttackerHouse);
	}

	void OnBuildingCaptured(BuildingClass* pBld, HouseClass* pOldOwner, HouseClass* pNewOwner) noexcept
	{
		if (!pBld)
			return;

		State.LastCombatFrame = Unsorted::CurrentFrame;
		OnEventBuildingCaptured(pBld, pOldOwner, pNewOwner);
		NotifyPrimitivesBuildingCaptured(pBld, pOldOwner, pNewOwner);
	}

	void OnBuildingInfiltrated(TechnoClass* pInfiltrator, BuildingClass* pBld) noexcept
	{
		if (!pInfiltrator || !pBld)
			return;

		State.LastCombatFrame = Unsorted::CurrentFrame;
		OnEventBuildingInfiltrated(pInfiltrator, pBld);
		NotifyPrimitivesBuildingInfiltrated(pInfiltrator, pBld);
	}

	void OnTechnoProduced(HouseClass* pHouse, TechnoClass* pTechno) noexcept
	{
		if (!pHouse || !pTechno)
			return;

		NotifyProductionTechnoProduced(pHouse, pTechno);

		if (pHouse->ArrayIndex < 0 || pHouse->ArrayIndex >= static_cast<int>(MAX_HOUSES))
			return;

		auto const pType = pTechno->GetTechnoType();

		if (!pType)
			return;

		const uint8_t qKind = QueueKindForTechnoType(pType);
		const size_t h = static_cast<size_t>(pHouse->ArrayIndex);
		State.HouseCounters[h].UnitsBuilt[qKind]++;

		if (IsRolloutOpen() && State.Fates.size() < MAX_FATE_RECORDS
			&& State.FateIndexByUid.find(pTechno->UniqueID) == State.FateIndexByUid.end())
		{
			V2UnitFateRecord rec {};
			rec.ObjectUniqueId = pTechno->UniqueID;
			rec.ProducerStepIdx = State.HouseCounters[h].EpisodeStepIdx;
			rec.StartFrame = static_cast<uint32_t>(std::max(0, Unsorted::CurrentFrame));
			rec.EndFrame = rec.StartFrame;
			rec.HouseIdx = static_cast<uint8_t>(pHouse->ArrayIndex);
			rec.QueueKind = qKind;
			rec.TypeTableIdx = FindTypeTableIndex(qKind, pType->GetArrayIndex());
			rec.Fate = 2u;
			rec.KillerHouse = 255u;
			rec.Kills = 0u;
			rec.ValueDestroyed = 0;
			rec.Cost = pType->Cost;

			State.FateIndexByUid[pTechno->UniqueID] = State.Fates.size();
			State.Fates.push_back(rec);
		}
	}

	void OnHarvestIncome(HouseClass* pHouse, TechnoClass* pGatherer, TechnoClass* pDock, int money) noexcept
	{
		if (!pHouse || money <= 0)
			return;

		NoteObservationIncome(pHouse, money);
		OnHumanRecorderHarvestIncome(pHouse, money);
		NotifyProductionHarvestIncome(pHouse, pGatherer, pDock, money);

		if (pHouse->ArrayIndex >= 0 && pHouse->ArrayIndex < static_cast<int>(MAX_HOUSES))
		{
			HouseMatchCounters& cnt = State.HouseCounters[static_cast<size_t>(pHouse->ArrayIndex)];
			cnt.TotalOreHarvested += money;
			cnt.DeltaOre += money;
		}
	}

	void OnMapReshroud(HouseClass* pHouse) noexcept
	{
		NoteSpatialMapReshroud(pHouse);
		OnHumanRecorderMapReshroud(pHouse);
		ClearTelemetryExploredForHouse(pHouse);
	}

	void OnRevealWarhead(HouseClass* pHouse, const CoordStruct& coords, int radius) noexcept
	{
		NoteSpatialRevealWarhead(pHouse, coords, radius);
		OnHumanRecorderRevealWarhead(pHouse, coords, radius);
		RevealTelemetryExploredForHouse(pHouse, coords, radius);
	}

	void OnSuperWeaponLaunched(SuperClass* pSuper, CellStruct cell) noexcept
	{
		if (!pSuper)
			return;

		RecordTelemetrySwStrike(pSuper, cell);
		OnEventSuperWeaponLaunched(pSuper, cell);
		NotifyPrimitivesSuperWeaponLaunched(pSuper, cell);
	}

	void AppendSuperweaponTelemetryJson(std::string& outJson, bool hasIsoBounds, int mapW, int localX, int localY,
		int localW, int localH, int minMapX, int minMapY, int spanX, int spanY, size_t maxBufBytes) noexcept
	{
		// Reserve tail headroom so adding superweapons and swStrikes never truncates or corrupts the JSON payload
		if (maxBufBytes < 512u || (outJson.size() + 128u) >= maxBufBytes)
			return;

		RadarProjection proj {};
		proj.MapW = mapW;
		proj.LocalX = localX;
		proj.LocalY = localY;
		proj.LocalW = localW;
		proj.LocalH = localH;
		proj.HasIsoBounds = hasIsoBounds;
		proj.MinMapX = minMapX;
		proj.MinMapY = minMapY;
		proj.SpanX = std::max(1, spanX);
		proj.SpanY = std::max(1, spanY);

		std::string item;
		item.reserve(256u);
		char numBuf[160] {};

		outJson.append(",\"superweapons\":[");
		bool firstSw = true;
		bool swBudgetFull = false;
		const size_t reserveForStrikesAndClose = std::min<size_t>(2048u, ((maxBufBytes - outJson.size()) / 2u) + 64u);

		for (auto const pHouse : HouseClass::Array)
		{
			if (swBudgetFull)
				break;

			if (!pHouse || pHouse->Defeated || pHouse->IsNeutral() || NeuralAI::IsSpectatorHouse(pHouse))
				continue;

			if (pHouse->ArrayIndex < 0 || pHouse->ArrayIndex >= static_cast<int>(MAX_HOUSES))
				continue;

			for (auto const pSuper : pHouse->Supers)
			{
				if (!pSuper || !pSuper->Type || !pSuper->IsPresent || !pSuper->Type->ID[0])
					continue;

				if (pSuper->Type->PostClick || IsInternalHiddenAutoFireSuperweapon(pSuper->Type))
					continue;

				const int totalFrames = std::max(1, pSuper->GetRechargeTime());
				const bool isCharged = pSuper->Type->UseChargeDrain
					? (pSuper->ChargeDrainState == ChargeDrainState::Ready || pSuper->IsReady)
					: pSuper->IsReady;
				int leftFrames = 0;
				bool ready = false;

				if (isCharged)
				{
					leftFrames = 0;
					ready = true;
				}
				else
				{
					leftFrames = std::clamp(pSuper->RechargeTimer.GetTimeLeft(), 0, totalFrames);
					ready = (leftFrames == 0);
				}

				const int pct = ready
					? 100
					: std::clamp(static_cast<int>((static_cast<int64_t>(totalFrames - leftFrames) * 100LL) / totalFrames), 0, 99);
				const int leftSec = (leftFrames + 14) / 15;
				const int totalSec = (totalFrames + 14) / 15;
				const bool hold = pSuper->IsSuspended;

				char swName[48] {};
				ExtractSuperweaponDisplayName(pSuper->Type, swName, sizeof(swName));

				item.clear();
				int n = std::snprintf(numBuf, sizeof(numBuf), "{\"house\":%d,\"id\":", pHouse->ArrayIndex);

				if (n > 0)
					item.append(numBuf, static_cast<size_t>(n));

				AppendJsonEscaped(item, pSuper->Type->ID);
				item.append(",\"name\":");
				AppendJsonEscaped(item, swName);

				n = std::snprintf(numBuf, sizeof(numBuf),
					",\"pct\":%d,\"leftSec\":%d,\"totalSec\":%d,\"leftFrames\":%d,\"ready\":%s,\"hold\":%s}",
					pct, leftSec, totalSec, leftFrames, ready ? "true" : "false", hold ? "true" : "false");

				if (n > 0)
					item.append(numBuf, static_cast<size_t>(n));

				if ((outJson.size() + item.size() + 1u + reserveForStrikesAndClose) >= maxBufBytes)
				{
					swBudgetFull = true;
					break;
				}

				if (!firstSw)
					outJson.push_back(',');

				firstSw = false;
				outJson.append(item);
			}
		}

		outJson.append("],\"swStrikes\":[");
		bool firstStrike = true;
		const int32_t nowFrame = static_cast<int32_t>(std::max(0, Unsorted::CurrentFrame));
		const uint32_t totalWritten = State.TelemetrySwStrikeWriteSeq;
		const uint32_t count = std::min<uint32_t>(totalWritten, static_cast<uint32_t>(TelemetrySwStrikeRingCapacity));
		const uint32_t startSeq = totalWritten - count + 1u;

		for (uint32_t s = startSeq; s <= totalWritten; ++s)
		{
			const TelemetrySwStrikeEntry& entry = State.TelemetrySwStrikes[
				static_cast<size_t>((s - 1u) % TelemetrySwStrikeRingCapacity)];

			if (entry.Seq == 0u || nowFrame < entry.Frame || (nowFrame - entry.Frame) > TelemetrySwStrikeWindowFrames)
				continue;

			int rx10 = 0;
			int ry10 = 0;
			proj.ProjectTenths(entry.Cell, rx10, ry10);

			item.clear();
			int n = std::snprintf(numBuf, sizeof(numBuf),
				"{\"seq\":%u,\"frame\":%d,\"house\":%d,\"id\":",
				static_cast<unsigned>(entry.Seq), static_cast<int>(entry.Frame), static_cast<int>(entry.HouseIdx));

			if (n > 0)
				item.append(numBuf, static_cast<size_t>(n));

			AppendJsonEscaped(item, entry.Id);
			item.append(",\"name\":");
			AppendJsonEscaped(item, entry.Name);

			n = std::snprintf(numBuf, sizeof(numBuf),
				",\"cx\":%d,\"cy\":%d,\"x\":%d.%d,\"y\":%d.%d}",
				static_cast<int>(entry.Cell.X), static_cast<int>(entry.Cell.Y),
				rx10 / 10, rx10 % 10, ry10 / 10, ry10 % 10);

			if (n > 0)
				item.append(numBuf, static_cast<size_t>(n));

			if ((outJson.size() + item.size() + 32u) >= maxBufBytes)
				break;

			if (!firstStrike)
				outJson.push_back(',');

			firstStrike = false;
			outJson.append(item);
		}

		outJson.push_back(']');
	}

	void OnPathFailure(FootClass* pFoot, CellStruct from, CellStruct to, bool hierarchical) noexcept
	{
		if (!pFoot || !pFoot->Owner)
			return;

		NoteSpatialPathFailure(pFoot->Owner, to, hierarchical);
		OnEventPathBlocked(pFoot->Owner, to);
		NotifyPrimitivesPathFailure(pFoot, from, to, hierarchical);
	}

	// ---- Public query and rollout counter API declared in V2Lifecycle.h ----

	bool IsV2Active() noexcept
	{
		return State.Active && !State.ConflictRefused;
	}

	bool IsHouseAssignedToV2(const HouseClass* pHouse) noexcept
	{
		if (!pHouse || pHouse->ArrayIndex < 0 || pHouse->ArrayIndex >= static_cast<int>(MAX_HOUSES))
			return false;

		return State.HouseAssignedToV2[static_cast<size_t>(pHouse->ArrayIndex)];
	}

	int GetHousePolicySlot(const HouseClass* pHouse) noexcept
	{
		if (!pHouse || pHouse->ArrayIndex < 0 || pHouse->ArrayIndex >= static_cast<int>(MAX_HOUSES))
			return -1;

		return static_cast<int>(State.HousePolicySlot[static_cast<size_t>(pHouse->ArrayIndex)]);
	}

	V2SideKind GetHouseSideKind(const HouseClass* pHouse) noexcept
	{
		if (!pHouse || pHouse->ArrayIndex < 0 || pHouse->ArrayIndex >= static_cast<int>(MAX_HOUSES))
			return V2SideKind::StockAI;

		return State.HouseSideKind[static_cast<size_t>(pHouse->ArrayIndex)];
	}

	bool HasLoadedBrainForSlot(int policySlot) noexcept
	{
		if (policySlot < 0 || policySlot > 1)
			return false;

		return State.BrainSlots[policySlot].Loaded && !State.BrainSlots[policySlot].Bytes.empty();
	}

	const uint8_t* GetBrainBytes(int policySlot, size_t& outSize) noexcept
	{
		outSize = 0u;

		if (!HasLoadedBrainForSlot(policySlot))
			return nullptr;

		outSize = State.BrainSlots[policySlot].Bytes.size();
		return State.BrainSlots[policySlot].Bytes.data();
	}

	uint64_t GetBrainFnv1a64(int policySlot) noexcept
	{
		if (policySlot < 0 || policySlot > 1)
			return 0ULL;

		return State.BrainSlots[policySlot].Fnv1a64;
	}

	uint64_t GetBrainGen(int policySlot) noexcept
	{
		if (policySlot < 0 || policySlot > 1)
			return 0ULL;

		return State.BrainSlots[policySlot].BrainGen;
	}

	namespace
	{
		inline void AddSyncCrcWord(DWORD& crc, uint32_t val) noexcept
		{
			crc = static_cast<DWORD>(val + (static_cast<uint32_t>(crc) >> 31) + (static_cast<uint32_t>(crc) << 1));
		}

		bool ResolveHouseSyncInfo(const HouseClass* pHouse, uint32_t& outVersion, int& outBrainSlot, uint64_t& outBrainFnv) noexcept
		{
			outVersion = 0u;
			outBrainSlot = -1;
			outBrainFnv = 0ULL;

			if (!pHouse || pHouse->IsControlledByHuman() || pHouse->IsNeutral() || NeuralAI::IsSpectatorHouse(pHouse))
				return false;

			if (pHouse->Type && pHouse->Type->MultiplayPassive)
				return false;

			if (UseV2Commander(pHouse))
			{
				outVersion = 2u;
				outBrainSlot = (GetHouseSideKind(pHouse) == V2SideKind::V2PolicySlot1 && HasLoadedBrainForSlot(1)) ? 1 : 0;
				outBrainFnv = GetBrainFnv1a64(outBrainSlot);
			}
			else if (NeuralAI::IsEnabledForHouse(pHouse))
			{
				outVersion = 1u;
			}

			return true;
		}

		void FormatSyncFingerprint(char* pBuf, size_t bufSize) noexcept
		{
			if (!pBuf || bufSize == 0u)
				return;

			size_t pos = 0u;
			pBuf[0] = '\0';

			for (auto const pHouse : HouseClass::Array)
			{
				uint32_t activeVer = 0u;
				int brainSlot = -1;
				uint64_t brainFnv = 0ULL;

				if (!ResolveHouseSyncInfo(pHouse, activeVer, brainSlot, brainFnv))
					continue;

				const int written = std::snprintf(
					pBuf + pos,
					bufSize - pos,
					"%sh%d:v%u:s%d:%016llX",
					pos > 0u ? " " : "",
					pHouse->ArrayIndex,
					activeVer,
					brainSlot,
					static_cast<unsigned long long>(brainFnv));

				if (written <= 0)
					break;

				if (static_cast<size_t>(written) >= bufSize - pos)
				{
					pos = bufSize - 1u;
					break;
				}

				pos += static_cast<size_t>(written);
			}

			if (pos == 0u)
				std::snprintf(pBuf, bufSize, "none");
		}
	}

	void MixSyncCRC(DWORD& crc) noexcept
	{
		for (auto const pHouse : HouseClass::Array)
		{
			uint32_t activeVer = 0u;
			int brainSlot = -1;
			uint64_t brainFnv = 0ULL;

			if (!ResolveHouseSyncInfo(pHouse, activeVer, brainSlot, brainFnv))
				continue;

			const uint32_t houseIdx = static_cast<uint32_t>(std::max(0, pHouse->ArrayIndex));
			AddSyncCrcWord(crc, (houseIdx << 4) | activeVer);
			AddSyncCrcWord(crc, static_cast<uint32_t>(brainFnv & 0xFFFFFFFFULL));
			AddSyncCrcWord(crc, static_cast<uint32_t>(brainFnv >> 32));
		}

		if (State.SyncLoggedMatchSerial != State.MatchSerial)
		{
			State.SyncLoggedMatchSerial = State.MatchSerial;
			char housesBuf[512] {};
			FormatSyncFingerprint(housesBuf, sizeof(housesBuf));
			Debug::Log(
				"[NeuralAIv2] Sync CRC fingerprint (frame=%d, v2_active=%d, slot0_fnv=%016llX, slot1_fnv=%016llX, crc=%08X): %s\n",
				Unsorted::CurrentFrame,
				State.Active ? 1 : 0,
				static_cast<unsigned long long>(State.BrainSlots[0].Fnv1a64),
				static_cast<unsigned long long>(State.BrainSlots[1].Fnv1a64),
				static_cast<unsigned int>(crc),
				housesBuf);
		}
	}

	void LogSyncMismatchDiagnostic() noexcept
	{
		char housesBuf[512] {};
		FormatSyncFingerprint(housesBuf, sizeof(housesBuf));
		Debug::Log(
			"[NeuralAIv2] SYNC MISMATCH at frame %d! Verify identical NeuralAI.Version and ai_v2_brain.bin on all LAN peers (v2_active=%d, slot0_fnv=%016llX, slot1_fnv=%016llX): %s\n",
			Unsorted::CurrentFrame,
			State.Active ? 1 : 0,
			static_cast<unsigned long long>(State.BrainSlots[0].Fnv1a64),
			static_cast<unsigned long long>(State.BrainSlots[1].Fnv1a64),
			housesBuf);
	}

	void SetBrainLoadStatus(int policySlot, uint8_t refusalCode, uint8_t errorCode) noexcept
	{
		if (policySlot < 0 || policySlot > 1)
			return;

		State.BrainRefusalCode[policySlot] = refusalCode;
		State.RuntimeErrorCode[policySlot] = errorCode;
	}

	bool HasControlBlock() noexcept
	{
		return State.ControlLoaded;
	}

	const V2ControlShm& GetControlSnapshot() noexcept
	{
		return State.Control;
	}

	bool ShouldRecordHouseRollout(const HouseClass* pHouse) noexcept
	{
		if (!IsRolloutOpen() || !pHouse || !IsHouseAssignedToV2(pHouse))
			return false;

		const int pSlot = GetHousePolicySlot(pHouse);

		if (pSlot < 0 || pSlot > 1)
			return false;

		return (State.Control.RecordSidesMask & (1u << pSlot)) != 0u;
	}

	int32_t GetExploreTempQ16(int policySlot) noexcept
	{
		if (policySlot < 0 || policySlot > 1)
			return 0;

		return State.Control.ExploreTempQ16[policySlot];
	}

	uint64_t GetExploreSeed(int policySlot) noexcept
	{
		if (policySlot < 0 || policySlot > 1)
			return 0ULL;

		return State.Control.ExploreSeed[policySlot];
	}

	uint32_t GetTacticalTickCadence() noexcept
	{
		return State.Control.TacticalTickCadence > 0u ? State.Control.TacticalTickCadence : DefaultTacticalCadence;
	}

	uint32_t GetProductionTickCadence() noexcept
	{
		return State.Control.ProductionTickCadence > 0u ? State.Control.ProductionTickCadence : DefaultProductionCadence;
	}

	uint64_t GetRulesSignature() noexcept
	{
		return State.RulesSignature;
	}

	bool IsTraceDesyncEnabled() noexcept
	{
		return State.TraceDesync;
	}

	int32_t GetScenarioObjectiveQ16(const HouseClass* pHouse) noexcept
	{
		if (!pHouse)
			return 0;

		return GetScenarioObjectiveForHouse(pHouse->ArrayIndex);
	}

	int16_t FindTypeTableIndex(uint8_t queueKind, int engineTypeIdx) noexcept
	{
		if (queueKind >= 5u || engineTypeIdx < 0)
			return -1;

		const auto& table = State.TypeTableLookup[queueKind];

		if (static_cast<size_t>(engineTypeIdx) >= table.size())
			return -1;

		return table[static_cast<size_t>(engineTypeIdx)];
	}

	uint32_t NextEpisodeStepIdx(const HouseClass* pHouse) noexcept
	{
		if (!pHouse || pHouse->ArrayIndex < 0 || pHouse->ArrayIndex >= static_cast<int>(MAX_HOUSES))
			return 0u;

		return State.HouseCounters[static_cast<size_t>(pHouse->ArrayIndex)].EpisodeStepIdx++;
	}

	void RecordInferenceLatencyUs(uint32_t us) noexcept
	{
		State.LatencyRing[State.LatencyWriteCount & (LatencyRingCapacity - 1u)] = us;
		State.LatencyWriteCount++;
	}

	void RecordHouseStepCounters(const HouseClass* pHouse, bool tacStep, bool prodStep,
		bool blackout, bool zeroIncome, bool stuck) noexcept
	{
		if (!pHouse || pHouse->ArrayIndex < 0 || pHouse->ArrayIndex >= static_cast<int>(MAX_HOUSES))
			return;

		HouseMatchCounters& cnt = State.HouseCounters[static_cast<size_t>(pHouse->ArrayIndex)];

		if (tacStep)
			cnt.TacticalSteps++;

		if (prodStep)
			cnt.ProdSteps++;

		if (blackout)
			cnt.BlackoutTicks++;

		if (zeroIncome)
			cnt.ZeroIncomeTicks++;

		if (stuck)
			cnt.StuckUnitTicks++;
	}

	void ConsumeHouseRewardDeltas(const HouseClass* pHouse, int32_t& outKilled, int32_t& outLost,
		int32_t& outEnemyProd, int32_t& outOwnProd, int32_t& outOre) noexcept
	{
		outKilled = 0;
		outLost = 0;
		outEnemyProd = 0;
		outOwnProd = 0;
		outOre = 0;

		if (!pHouse || pHouse->ArrayIndex < 0 || pHouse->ArrayIndex >= static_cast<int>(MAX_HOUSES))
			return;

		HouseMatchCounters& cnt = State.HouseCounters[static_cast<size_t>(pHouse->ArrayIndex)];
		outKilled = cnt.DeltaKilled;
		outLost = cnt.DeltaLost;
		outEnemyProd = cnt.DeltaEnemyProd;
		outOwnProd = cnt.DeltaOwnProd;
		outOre = cnt.DeltaOre;

		cnt.DeltaKilled = 0;
		cnt.DeltaLost = 0;
		cnt.DeltaEnemyProd = 0;
		cnt.DeltaOwnProd = 0;
		cnt.DeltaOre = 0;
	}

	void NoteProducedObjectStep(DWORD uniqueId, uint32_t producerStepIdx) noexcept
	{
		auto const it = State.FateIndexByUid.find(uniqueId);

		if (it != State.FateIndexByUid.end() && it->second < State.Fates.size())
			State.Fates[it->second].ProducerStepIdx = producerStepIdx;
	}

	bool BuildHumanReplayRadarJson(std::string& outJson) noexcept
	{
		outJson.clear();

		if (HouseClass::Array.Count <= 0 || !ScenarioClass::Instance)
			return false;

		V2TelemetrySnapshot snap {};
		snap.SlotIndex = 64u;
		snap.MatchId = 0u;
		snap.Frame = static_cast<uint32_t>(std::max(0, Unsorted::CurrentFrame));
		snap.MaxFrames = 0u;
		snap.MeasuredFps = 15u;
		snap.ScenarioId = 0u;

		SerializeTelemetryJson(outJson, snap, 0u);
		return !outJson.empty();
	}
}
