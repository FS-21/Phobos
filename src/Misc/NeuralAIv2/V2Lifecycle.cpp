#include "V2Lifecycle.h"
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
#include <FactoryClass.h>
#include <HouseClass.h>
#include <InfantryClass.h>
#include <InfantryTypeClass.h>
#include <MapClass.h>
#include <RulesClass.h>
#include <ScenarioClass.h>
#include <SessionClass.h>
#include <SideClass.h>
#include <TechnoClass.h>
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
	namespace
	{
		constexpr uint32_t DefaultTacticalCadence = 45u;
		constexpr uint32_t DefaultProductionCadence = 30u;
		constexpr uint32_t DefaultFullStalemateFrames = 9000u;
		constexpr size_t LatencyRingCapacity = 128u;
		constexpr size_t TelemetryJsonBufBytes = 65536u;
		constexpr int TelemetryRadarSide = 128;
		constexpr size_t TelemetryRadarBytes = static_cast<size_t>(TelemetryRadarSide * TelemetryRadarSide);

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
			bool TelemetryTerrainCached { false };
			std::array<uint8_t, TelemetryRadarBytes> TelemetryTerrainRadar {};
			std::array<uint8_t, TelemetryRadarBytes> TelemetryFrameRadar {};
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

			if (ReadEnvU64("PHOBOS_V2_SCENARIO_ID", val) && val <= 14ULL)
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

		int32_t ComputeHouseNetWorth(const HouseClass* pHouse) noexcept
		{
			if (!pHouse)
				return 0;

			int32_t total = std::max<int32_t>(0, static_cast<int32_t>(pHouse->Available_Money()));

			for (auto const pTechno : TechnoClass::Array)
			{
				if (!pTechno || !pTechno->IsAlive || pTechno->InLimbo || pTechno->Owner != pHouse)
					continue;

				auto const pType = pTechno->GetTechnoType();

				if (pType && pType->Cost > 0)
					total += pType->Cost;
			}

			return total;
		}

		int32_t ComputeHouseScore(const HouseClass* pHouse) noexcept
		{
			if (!pHouse)
				return 0;

			return ComputeHouseNetWorth(pHouse)
				+ (pHouse->TotalKilledUnits * 150)
				+ (pHouse->TotalKilledBuildings * 400);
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
					else if (c >= 0x20u && c < 0x7Fu)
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

		void ProjectCellToRadar(CellStruct cell, int mapW, int localX, int localY, int localW, int localH,
			int& outRx, int& outRy) noexcept
		{
			if (mapW > 0 && localW > 0 && localH > 0)
			{
				const int isoX = (static_cast<int>(cell.X) - static_cast<int>(cell.Y) + mapW - 1) - (2 * localX);
				const int isoY = (static_cast<int>(cell.X) + static_cast<int>(cell.Y) - mapW - 1) - (2 * localY);
				outRx = std::clamp(3 + ((isoX * 121) / std::max(1, 2 * localW)), 2, 125);
				outRy = std::clamp(3 + ((isoY * 121) / std::max(1, 2 * localH)), 2, 125);
			}
			else
			{
				outRx = std::clamp(static_cast<int>(cell.X) / 2, 0, TelemetryRadarSide - 1);
				outRy = std::clamp(static_cast<int>(cell.Y) / 2, 0, TelemetryRadarSide - 1);
			}
		}

		void RefreshTelemetryTerrainRadar(int mapW, int localX, int localY, int localW, int localH) noexcept
		{
			const bool hasIsoBounds = (mapW > 0 && localW > 0 && localH > 0);
			int nonVoidPixels = 0;

			for (int py = 0; py < TelemetryRadarSide; ++py)
			{
				for (int px = 0; px < TelemetryRadarSide; ++px)
				{
					CellStruct cell {};

					if (hasIsoBounds)
					{
						const int diff = ((((2 * px + 1) - 6) * (2 * localW)) / 242) + (2 * localX);
						const int sum = ((((2 * py + 1) - 6) * (2 * localH)) / 242) + (2 * localY);
						cell.X = static_cast<short>((diff + sum + 2) / 2);
						cell.Y = static_cast<short>((sum - diff + (2 * mapW)) / 2);
					}
					else
					{
						cell.X = static_cast<short>(px * 2);
						cell.Y = static_cast<short>(py * 2);
					}

					uint8_t code = 0u;

					if (MapClass::Instance.IsWithinUsableArea(cell, true))
					{
						if (auto const pCell = MapClass::Instance.TryGetCellAt(cell))
						{
							if (pCell->ContainsBridge() || pCell->ContainsBridgeEx())
								code = 4u;
							else if (pCell->LandType == LandType::Water)
								code = 2u;
							else if (pCell->GetContainedTiberiumValue() > 0 || pCell->LandType == LandType::Tiberium)
								code = 3u;
							else if (pCell->LandType == LandType::Rock || pCell->LandType == LandType::Road
								|| pCell->LandType == LandType::Railroad)
							{
								code = 4u;
							}
							else
							{
								code = 1u;
							}

							nonVoidPixels++;
						}
					}

					State.TelemetryTerrainRadar[static_cast<size_t>(py * TelemetryRadarSide + px)] = code;
				}
			}

			State.TelemetryTerrainCached = (nonVoidPixels > 0);
		}

		void BuildTelemetryRadarFrame(const std::array<int8_t, MAX_HOUSES>& houseRadarSlot, uint32_t frame) noexcept
		{
			const int mapW = MapClass::Instance.MapRect.Width;
			const int localX = MapClass::Instance.VisibleRect.X;
			const int localY = MapClass::Instance.VisibleRect.Y;
			const int localW = MapClass::Instance.VisibleRect.Width;
			const int localH = MapClass::Instance.VisibleRect.Height;

			if (!State.TelemetryTerrainCached || (frame > 0u && (frame % 300u) == 0u))
				RefreshTelemetryTerrainRadar(mapW, localX, localY, localW, localH);

			State.TelemetryFrameRadar = State.TelemetryTerrainRadar;

			for (auto const pBld : BuildingClass::Array)
			{
				if (!pBld || pBld->InLimbo || !pBld->IsAlive || !pBld->Type || pBld->Type->InvisibleInGame)
					continue;

				const CellStruct cell = pBld->GetMapCoords();

				if (cell.X <= 1 && cell.Y <= 1)
					continue;

				int rx = 0;
				int ry = 0;
				ProjectCellToRadar(cell, mapW, localX, localY, localW, localH, rx, ry);

				if (!pBld->Owner || pBld->Owner->IsNeutral())
				{
					if (pBld->Type->Capturable || pBld->Type->CanBeOccupied)
						State.TelemetryFrameRadar[static_cast<size_t>(ry * TelemetryRadarSide + rx)] = 5u;

					continue;
				}

				const int hIdx = pBld->Owner->ArrayIndex;

				if (hIdx < 0 || hIdx >= static_cast<int>(MAX_HOUSES))
					continue;

				const int8_t rSlot = houseRadarSlot[static_cast<size_t>(hIdx)];

				if (rSlot < 0 || rSlot >= 8)
					continue;

				const uint8_t bldByte = static_cast<uint8_t>(32 + rSlot);

				for (int dy = 0; dy <= 1; ++dy)
				{
					const int py = std::clamp(ry + dy, 0, TelemetryRadarSide - 1);

					for (int dx = 0; dx <= 1; ++dx)
					{
						const int px = std::clamp(rx + dx, 0, TelemetryRadarSide - 1);
						State.TelemetryFrameRadar[static_cast<size_t>(py * TelemetryRadarSide + px)] = bldByte;
					}
				}
			}

			auto paintMobile = [&](const TechnoClass* pTechno)
			{
				if (!pTechno || pTechno->InLimbo || !pTechno->IsAlive || !pTechno->Owner || pTechno->Owner->IsNeutral())
					return;

				const int hIdx = pTechno->Owner->ArrayIndex;

				if (hIdx < 0 || hIdx >= static_cast<int>(MAX_HOUSES))
					return;

				const int8_t rSlot = houseRadarSlot[static_cast<size_t>(hIdx)];

				if (rSlot < 0 || rSlot >= 8)
					return;

				int rx = 0;
				int ry = 0;
				ProjectCellToRadar(pTechno->GetMapCoords(), mapW, localX, localY, localW, localH, rx, ry);
				State.TelemetryFrameRadar[static_cast<size_t>(ry * TelemetryRadarSide + rx)] = static_cast<uint8_t>(16 + rSlot);
			};

			for (auto const pUnit : UnitClass::Array)
				paintMobile(pUnit);

			for (auto const pInf : InfantryClass::Array)
				paintMobile(pInf);

			for (auto const pAir : AircraftClass::Array)
				paintMobile(pAir);
		}

		void PublishTelemetryNow(bool finished, V2EndReason endReason, uint8_t winnerPolicySlot) noexcept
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

			const char* mapName = (ScenarioClass::Instance && ScenarioClass::Instance->FileName[0])
				? ScenarioClass::Instance->FileName
				: "";
			const int mapW = (MapClass::Instance.VisibleRect.Width > 0)
				? MapClass::Instance.VisibleRect.Width
				: MapClass::Instance.MapRect.Width;
			const int mapH = (MapClass::Instance.VisibleRect.Height > 0)
				? MapClass::Instance.VisibleRect.Height
				: MapClass::Instance.MapRect.Height;

			char scenarioCode[16] {};

			if (snap.ScenarioId == 0u)
				std::snprintf(scenarioCode, sizeof(scenarioCode), "FULL");
			else
				std::snprintf(scenarioCode, sizeof(scenarioCode), "S%02u", static_cast<unsigned>(snap.ScenarioId));

			std::string& json = State.TelemetryJsonScratch;

			if (json.capacity() < TelemetryJsonBufBytes)
				json.reserve(TelemetryJsonBufBytes);

			json.clear();

			char tmp[512] {};
			int n = std::snprintf(tmp, sizeof(tmp),
				"{\"slot\":%u,\"matchId\":%u,\"mapName\":",
				snap.SlotIndex, snap.MatchId);

			if (n > 0)
				json.append(tmp, static_cast<size_t>(n));

			AppendJsonEscaped(json, mapName);

			n = std::snprintf(tmp, sizeof(tmp),
				",\"mapW\":%d,\"mapH\":%d,\"scenarioId\":%u,\"scenarioCode\":\"%s\","
				"\"frame\":%u,\"maxFrames\":%u,\"fps\":%u,\"avgInfUs\":%u,\"p99InfUs\":%u,"
				"\"steps\":%u,\"stepsWritten\":%u,\"finished\":%s,\"endReason\":%u,\"winnerSlot\":%u,\"houses\":[",
				mapW, mapH, static_cast<unsigned>(snap.ScenarioId), scenarioCode,
				snap.Frame, snap.MaxFrames, snap.MeasuredFps, snap.AvgInferenceUs, snap.P99InferenceUs,
				snap.RolloutStepsWritten, snap.RolloutStepsWritten,
				finished ? "true" : "false", static_cast<unsigned>(snap.EndReason),
				static_cast<unsigned>(snap.WinnerPolicySlot));

			if (n > 0)
				json.append(tmp, static_cast<size_t>(n));

			std::array<int8_t, MAX_HOUSES> houseRadarSlot {};
			houseRadarSlot.fill(-1);
			int nextRadarSlot = 0;
			bool firstHouse = true;

			for (auto const pHouse : HouseClass::Array)
			{
				if (!pHouse || pHouse->IsNeutral() || NeuralAI::IsSpectatorHouse(pHouse))
					continue;

				if (pHouse->ArrayIndex < 0 || pHouse->ArrayIndex >= static_cast<int>(MAX_HOUSES))
					continue;

				if (nextRadarSlot >= 8)
					break;

				const size_t h = static_cast<size_t>(pHouse->ArrayIndex);
				const int rSlot = nextRadarSlot++;
				houseRadarSlot[h] = static_cast<int8_t>(rSlot);

				const char* houseName = (pHouse->Type && pHouse->Type->ID[0])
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

				if (!firstHouse)
					json.push_back(',');

				firstHouse = false;

				n = std::snprintf(tmp, sizeof(tmp), "{\"radarSlot\":%d,\"index\":%d,\"name\":",
					rSlot, pHouse->ArrayIndex);

				if (n > 0)
					json.append(tmp, static_cast<size_t>(n));

				AppendJsonEscaped(json, houseName);
				json.append(",\"side\":");
				AppendJsonEscaped(json, sideName);

				n = std::snprintf(tmp, sizeof(tmp),
					",\"policySlot\":%d,\"aiKind\":\"%s\",\"color\":[%u,%u,%u],"
					"\"credits\":%ld,\"buildings\":%d,\"units\":%d,\"infantry\":%d,\"aircraft\":%d,"
					"\"killedUnits\":%d,\"killedBuildings\":%d,\"netWorth\":%d,\"objQ16\":%d,\"defeated\":%s,"
					"\"activeTasks\":[",
					static_cast<int>(State.HousePolicySlot[h]),
					aiKind,
					static_cast<unsigned>(pHouse->Color.R),
					static_cast<unsigned>(pHouse->Color.G),
					static_cast<unsigned>(pHouse->Color.B),
					pHouse->Available_Money(),
					pHouse->OwnedBuildings,
					pHouse->OwnedUnits,
					pHouse->OwnedInfantry,
					pHouse->OwnedAircraft,
					pHouse->TotalKilledUnits,
					pHouse->TotalKilledBuildings,
					nw,
					GetScenarioObjectiveForHouse(pHouse->ArrayIndex),
					pHouse->Defeated ? "true" : "false");

				if (n > 0)
					json.append(tmp, static_cast<size_t>(n));

				if (auto const pTaskState = GetHouseTaskStateConst(pHouse))
				{
					int emittedTasks = 0;

					for (const V2TacticalTask& task : pTaskState->ActiveTasks)
					{
						if (task.State == V2TaskState::Completed || task.State == V2TaskState::Aborted)
							continue;

						if (emittedTasks >= 4)
							break;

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

				json.append("],\"producing\":[");

				int emittedProd = 0;

				for (auto const pFac : FactoryClass::Array)
				{
					if (!pFac || pFac->Owner != pHouse || !pFac->Object)
						continue;

					auto const pType = pFac->Object->GetTechnoType();

					if (!pType || !pType->ID[0])
						continue;

					if (emittedProd >= 5)
						break;

					if (emittedProd > 0)
						json.push_back(',');

					AppendJsonEscaped(json, pType->ID);
					emittedProd++;
				}

				json.append("]}");
			}

			BuildTelemetryRadarFrame(houseRadarSlot, snap.Frame);

			n = std::snprintf(tmp, sizeof(tmp), "],\"radarW\":%d,\"radarH\":%d,\"radarB64\":\"",
				TelemetryRadarSide, TelemetryRadarSide);

			if (n > 0)
				json.append(tmp, static_cast<size_t>(n));

			AppendBase64(json, State.TelemetryFrameRadar.data(), State.TelemetryFrameRadar.size());
			json.append("\"}");

			const uint32_t publishLen = static_cast<uint32_t>(std::min<size_t>(json.size(), TelemetryJsonBufBytes - 1u));
			PublishTelemetry(snap, json.data(), publishLen);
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

				std::memset(pStep.get(), 0, sizeof(V2RolloutStep));
				pStep->Frame = static_cast<uint32_t>(std::max(0, finalFrame));
				pStep->EpisodeStepIdx = State.HouseCounters[h].EpisodeStepIdx++;
				pStep->ExploreTempQ16 = GetExploreTempQ16(pSlot);
				pStep->BrainGen = GetBrainGen(pSlot);
				pStep->HouseIdx = static_cast<uint8_t>(pHouse->ArrayIndex);
				pStep->PolicySlot = (pSlot == 0 || pSlot == 1) ? static_cast<uint8_t>(pSlot) : 255u;
				pStep->IsTerminal = 1u;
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

				pStep->OwnNetWorth = ComputeHouseNetWorth(pHouse);
				pStep->EnemyKilledValueDelta = dKilled;
				pStep->OwnLostValueDelta = dLost;
				pStep->EnemyProdDmgDelta = dEnemyProd;
				pStep->OwnProdLostDelta = dOwnProd;
				pStep->OreHarvestedDelta = dOre;
				pStep->OwnScore = ComputeHouseScore(pHouse);
				pStep->ScenarioObjectiveQ16 = GetScenarioObjectiveForHouse(pHouse->ArrayIndex);

				int32_t bestOppNw = 0;
				int32_t bestOppScore = 0;

				for (auto const pOther : HouseClass::Array)
				{
					if (!pOther || pOther == pHouse || pOther->IsNeutral()
						|| NeuralAI::IsSpectatorHouse(pOther) || pHouse->IsAlliedWith(pOther))
					{
						continue;
					}

					bestOppNw = std::max(bestOppNw, ComputeHouseNetWorth(pOther));
					bestOppScore = std::max(bestOppScore, ComputeHouseScore(pOther));
				}

				pStep->OppNetWorth = bestOppNw;
				pStep->OppScore = bestOppScore;
				pStep->OwnCredits = pHouse->Available_Money();
				pStep->OwnConYards = static_cast<uint16_t>(std::max(0, pHouse->NumConYards));
				pStep->OwnFactories = static_cast<uint16_t>(std::max(0,
					pHouse->NumBarracks + pHouse->NumWarFactories + pHouse->NumShipyards + pHouse->NumAirpads));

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
				out.FinalScore = ComputeHouseScore(pHouse);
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

				// Deterministic integer terminal reward in Q16 matching phase2_rl_curriculum.md §4.4
				if (endReason == V2EndReason::Stalemate || endReason == V2EndReason::FrameLimit)
				{
					out.TerminalRewardQ16 = -16384; // -0.25 base stalemate penalty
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

			// Resolve winner by score if not already identified
			if (winnerHouseIdx == 255u)
			{
				int bestHouseIdx = -1;
				int32_t bestScore = -1;

				for (auto const pHouse : HouseClass::Array)
				{
					if (!pHouse || pHouse->IsNeutral() || NeuralAI::IsSpectatorHouse(pHouse))
						continue;

					const int32_t score = ComputeHouseScore(pHouse);

					if (pHouse->IsWinner || (!pHouse->Defeated && score > bestScore))
					{
						bestScore = score;
						bestHouseIdx = pHouse->ArrayIndex;
					}
				}

				if (bestHouseIdx >= 0 && bestHouseIdx < static_cast<int>(MAX_HOUSES))
				{
					winnerHouseIdx = static_cast<uint8_t>(bestHouseIdx);
					const int8_t pSlot = State.HousePolicySlot[static_cast<size_t>(bestHouseIdx)];
					winnerPolicySlot = (pSlot == 0 || pSlot == 1) ? static_cast<uint8_t>(pSlot) : 255u;
				}
			}

			EmitTerminalRolloutSteps(finalFrame);
			FinalizeFatesAndOutcomes(finalFrame, endReason, winnerPolicySlot, winnerHouseIdx);
			PublishTelemetryNow(true, endReason, winnerPolicySlot);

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
		State.TelemetryTerrainCached = false;
		State.TelemetryTerrainRadar.fill(0u);

		ResetScenarioSpawner();
		ResetSpatialStateForMatch();
		ResetForceSummaryForMatch();
		ResetAllEventRings();
		ResetObservationStateForMatch();
		ResetAllTaskStates(State.MatchSerial);
		ResetCommanderForMatch(State.MatchSerial);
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
		}

		const bool needFrozenV1 = V2HeadlessMode
			&& (static_cast<V2SideKind>(State.Control.SideKind[0]) == V2SideKind::FrozenV1Sparring
				|| static_cast<V2SideKind>(State.Control.SideKind[1]) == V2SideKind::FrozenV1Sparring);

		if (V2HeadlessMode)
			NeuralAI::PrepareForV2HeadlessMatch(needFrozenV1, State.Control.V1FrozenDir);

		// Deterministic per-house PolicySlot and V2Commander assignment
		int activeAiCount = 0;
		HouseClass* pFirstAi = nullptr;

		for (auto const pHouse : HouseClass::Array)
		{
			if (!NeuralAI::IsEnabledForHouse(pHouse))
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
					if (!pPrev || pPrev == pHouse || !NeuralAI::IsEnabledForHouse(pPrev))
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

			const bool assignV2 = State.Active && !NeuralAI::IsCampaignRestricted(pHouse)
				&& (kind == V2SideKind::V2PolicySlot0 || kind == V2SideKind::V2PolicySlot1);
			State.HouseAssignedToV2[h] = assignV2;

			const uint8_t brainSlot = (kind == V2SideKind::V2PolicySlot1 && IsPolicySlotModelLoaded(1)) ? 1u : 0u;
			SetHouseCommanderConfig(pHouse->ArrayIndex, assignV2, brainSlot);
		}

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
		State.LoadedFromSave = true;
		OnHumanRecorderSavedGameLoaded();
		State.MatchSerial++;
		ResetScenarioSpawner();
		ResetSpatialStateForMatch();
		ResetForceSummaryForMatch();
		ResetAllEventRings();
		ResetObservationStateForMatch();
		ResetAllTaskStates(State.MatchSerial);
		ResetCommanderForMatch(State.MatchSerial);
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

			if (!pHouse->Defeated && (pHouse->OwnedBuildings > 0 || pHouse->OwnedUnits > 0 || pHouse->OwnedInfantry > 0))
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

		if (frame % 60 == 0)
			PublishTelemetryNow(false, V2EndReason::None, 255u);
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
	}

	void OnRevealWarhead(HouseClass* pHouse, const CoordStruct& coords, int radius) noexcept
	{
		NoteSpatialRevealWarhead(pHouse, coords, radius);
		OnHumanRecorderRevealWarhead(pHouse, coords, radius);
	}

	void OnSuperWeaponLaunched(SuperClass* pSuper, CellStruct cell) noexcept
	{
		if (!pSuper)
			return;

		OnEventSuperWeaponLaunched(pSuper, cell);
		NotifyPrimitivesSuperWeaponLaunched(pSuper, cell);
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
}
