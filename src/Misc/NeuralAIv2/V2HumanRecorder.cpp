#include "V2HumanRecorder.h"
#include "V2IPC.h"
#include "V2Lifecycle.h"
#include "V2Observation.h"
#include "V2ShmAbi.h"

#include <Phobos.version.h>

#include <AircraftClass.h>
#include <AircraftTypeClass.h>
#include <BuildingClass.h>
#include <BuildingTypeClass.h>
#include <BulletTypeClass.h>
#include <CellClass.h>
#include <FactoryClass.h>
#include <FootClass.h>
#include <GameModeOptionsClass.h>
#include <HouseClass.h>
#include <HouseTypeClass.h>
#include <InfantryClass.h>
#include <InfantryTypeClass.h>
#include <MapClass.h>
#include <ObjectClass.h>
#include <OverlayTypeClass.h>
#include <RulesClass.h>
#include <ScenarioClass.h>
#include <SessionClass.h>
#include <SuperClass.h>
#include <SuperWeaponTypeClass.h>
#include <TechnoClass.h>
#include <TechnoTypeClass.h>
#include <UnitClass.h>
#include <UnitTypeClass.h>
#include <Unsorted.h>
#include <WarheadTypeClass.h>
#include <WeaponTypeClass.h>

#include <Ext/BuildingType/Body.h>
#include <Ext/Rules/Body.h>
#include <Ext/TechnoType/Body.h>

#include <windows.h>
#include <process.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace NeuralAIv2
{
	namespace
	{
		constexpr int32_t HumanVisionSide = 512;
		constexpr size_t HumanVisionCells = static_cast<size_t>(HumanVisionSide) * static_cast<size_t>(HumanVisionSide);
		constexpr int32_t HumanScoutShift = 3;
		constexpr int32_t HumanScoutSide = HumanVisionSide >> HumanScoutShift;
		constexpr size_t HumanScoutCount = static_cast<size_t>(HumanScoutSide) * static_cast<size_t>(HumanScoutSide);
		constexpr uint32_t HumanMaxFileBytes = 64u * 1024u * 1024u;
		constexpr uint32_t HumanRadarSoftLimitBytes = 48u * 1024u * 1024u;
		constexpr int32_t HumanRadarSampleIntervalFrames = 75;
		constexpr uint32_t HumanTailReserveBytes = 64u * 1024u;
		constexpr uint32_t HumanStagingBytes = 256u * 1024u;
		constexpr size_t HumanMaxBldTypes = 2048u;

		constexpr uint32_t FourCC(char a, char b, char c, char d) noexcept
		{
			return static_cast<uint32_t>(static_cast<uint8_t>(a))
				| (static_cast<uint32_t>(static_cast<uint8_t>(b)) << 8)
				| (static_cast<uint32_t>(static_cast<uint8_t>(c)) << 16)
				| (static_cast<uint32_t>(static_cast<uint8_t>(d)) << 24);
		}

		constexpr uint32_t KindHEAD = FourCC('H', 'E', 'A', 'D');
		constexpr uint32_t KindTYPE = FourCC('T', 'Y', 'P', 'E');
		constexpr uint32_t KindHPK2 = FourCC('H', 'P', 'K', '2');
		constexpr uint32_t KindHACT = FourCC('H', 'A', 'C', 'T');
		constexpr uint32_t KindVRAD = FourCC('V', 'R', 'A', 'D');
		constexpr uint32_t KindTAIL = FourCC('T', 'A', 'I', 'L');

		constexpr std::array<uint32_t, 256> BuildHumanCrcTable() noexcept
		{
			std::array<uint32_t, 256> table {};

			for (uint32_t i = 0u; i < 256u; ++i)
			{
				uint32_t val = i;

				for (int bit = 0; bit < 8; ++bit)
					val = (val & 1u) ? ((val >> 1) ^ 0xEDB88320u) : (val >> 1);

				table[i] = val;
			}

			return table;
		}

		constexpr std::array<uint32_t, 256> g_HumanCrcTable = BuildHumanCrcTable();

		uint32_t UpdateHumanCrcRaw(uint32_t crc, const void* pData, size_t len) noexcept
		{
			auto const pBytes = static_cast<const uint8_t*>(pData);

			for (size_t i = 0u; i < len; ++i)
				crc = (crc >> 8) ^ g_HumanCrcTable[(crc ^ pBytes[i]) & 0xFFu];

			return crc;
		}

		// PHSHADOW-compatible TYPE table structs for HumanRecHead::TypeTableHash & TYPE chunk
#pragma pack(push, 1)
		struct HumanTypeTableHeader
		{
			uint16_t Version;
			uint16_t Zero1;
			uint32_t Counts[4];
			uint16_t TypeSize;
			uint16_t WeaponSize;
			uint16_t WarheadSize;
			uint16_t Zero2;
			uint32_t Weapons;
			uint32_t Warheads;
		};

		struct HumanTypeRecord
		{
			char ID[24];
			int32_t Cost;
			int32_t Strength;
			int32_t TechLevel;
			int32_t Speed;
			int32_t Sight;
			int32_t Armor;
			int32_t SensorsSight;
			int32_t MovementZone;
			int32_t SpeedType;
			int32_t Passengers;
			int32_t Size;
			int32_t SizeLimit;
			int32_t Storage;
			int32_t WeaponCount;
			int32_t BuildCat;
			int32_t Factory;
			int32_t PowerBonus;
			int32_t PowerDrain;
			int32_t NumberOfDocks;
			int32_t ProduceCashAmount;
			int32_t SuperWeapon;
			uint32_t Flags;
			int16_t Weapon[4];
			int16_t DeploysInto;
			int16_t UndeploysInto;
			int16_t FreeUnit;
			int16_t Zero;
		};

		struct HumanWeaponRecord
		{
			char ID[24];
			int32_t Damage;
			int32_t AmbientDamage;
			int32_t Burst;
			int32_t Rof;
			int32_t Range;
			int32_t MinimumRange;
			int32_t Speed;
			int32_t ProjectileRot;
			uint32_t Flags;
			int16_t Warhead;
			int16_t Zero;
		};

		struct HumanWarheadRecord
		{
			char ID[24];
			float Verses[11];
			float CellSpread;
			float PercentAtMax;
			uint32_t Flags;
		};
#pragma pack(pop)

		static_assert(sizeof(HumanTypeTableHeader) == 36);
		static_assert(sizeof(HumanTypeRecord) == 128);
		static_assert(sizeof(HumanWeaponRecord) == 64);
		static_assert(sizeof(HumanWarheadRecord) == 80);

		template <typename T>
		void AppendBytes(std::vector<uint8_t>& out, const T& val)
		{
			auto const pBytes = reinterpret_cast<const uint8_t*>(&val);
			out.insert(out.end(), pBytes, pBytes + sizeof(T));
		}

#pragma warning(push)
#pragma warning(disable: 4324)
		class HumanRecSpscRing
		{
		public:
			static constexpr uint32_t Capacity = 128u;
			static constexpr uint32_t Mask = Capacity - 1u;

			alignas(64) std::atomic<uint32_t> WriteIdx { 0u };
			alignas(64) std::atomic<uint32_t> ReadIdx { 0u };
			alignas(64) std::atomic<uint32_t> Dropped { 0u };
			alignas(64) std::atomic<uint8_t> StopFlag { 0u };
			alignas(64) std::atomic<uint8_t> Sleeping { 0u };
			HANDLE WakeEvent { nullptr };
			std::unique_ptr<HumanRecSlot[]> Slots;

			bool Init() noexcept
			{
				WriteIdx.store(0u, std::memory_order_relaxed);
				ReadIdx.store(0u, std::memory_order_relaxed);
				Dropped.store(0u, std::memory_order_relaxed);
				StopFlag.store(0u, std::memory_order_relaxed);
				Sleeping.store(0u, std::memory_order_relaxed);

				WakeEvent = CreateEventA(nullptr, FALSE, FALSE, nullptr);

				if (!WakeEvent)
					return false;

				Slots = std::make_unique<HumanRecSlot[]>(Capacity);
				return Slots != nullptr;
			}

			void Destroy() noexcept
			{
				if (WakeEvent)
				{
					CloseHandle(WakeEvent);
					WakeEvent = nullptr;
				}

				Slots.reset();
			}

			// Wait-free, O(1), non-blocking, zero allocation on game thread
			bool TryPush(uint32_t kindFourCC, const void* src, uint32_t bytes) noexcept
			{
				if (!Slots || bytes > HumanRecSlot::MaxPayloadBytes)
				{
					Dropped.fetch_add(1u, std::memory_order_relaxed);
					return false;
				}

				const uint32_t w = WriteIdx.load(std::memory_order_relaxed);
				const uint32_t r = ReadIdx.load(std::memory_order_acquire);

				if ((w - r) >= Capacity)
				{
					Dropped.fetch_add(1u, std::memory_order_relaxed);
					return false;
				}

				HumanRecSlot& slot = Slots[w & Mask];
				slot.ChunkKind = kindFourCC;
				slot.PayloadBytes = bytes;

				if (bytes > 0u && src)
					std::memcpy(slot.Data, src, bytes);

				WriteIdx.store(w + 1u, std::memory_order_release);

				if (Sleeping.load(std::memory_order_acquire) != 0u && WakeEvent)
					SetEvent(WakeEvent);

				return true;
			}
		};

		struct HumanRadarSlot
		{
			static constexpr uint32_t MaxPayloadBytes = 131072u;
			uint32_t PayloadBytes { 0u };
			uint8_t Data[MaxPayloadBytes] {};
		};

		class HumanRadarSpscRing
		{
		public:
			static constexpr uint32_t Capacity = 4u;
			static constexpr uint32_t Mask = Capacity - 1u;

			alignas(64) std::atomic<uint32_t> WriteIdx { 0u };
			alignas(64) std::atomic<uint32_t> ReadIdx { 0u };
			std::unique_ptr<HumanRadarSlot[]> Slots;

			bool Init() noexcept
			{
				WriteIdx.store(0u, std::memory_order_relaxed);
				ReadIdx.store(0u, std::memory_order_relaxed);
				Slots = std::make_unique<HumanRadarSlot[]>(Capacity);
				return Slots != nullptr;
			}

			void Destroy() noexcept
			{
				Slots.reset();
			}

			bool TryPush(const void* src, uint32_t bytes, HANDLE wakeEvent,
				const std::atomic<uint8_t>& sleeping) noexcept
			{
				if (!Slots || !src || bytes == 0u || bytes > HumanRadarSlot::MaxPayloadBytes)
					return false;

				const uint32_t w = WriteIdx.load(std::memory_order_relaxed);
				const uint32_t r = ReadIdx.load(std::memory_order_acquire);

				if ((w - r) >= Capacity)
					return false;

				HumanRadarSlot& slot = Slots[w & Mask];
				slot.PayloadBytes = bytes;
				std::memcpy(slot.Data, src, bytes);
				WriteIdx.store(w + 1u, std::memory_order_release);

				if (sleeping.load(std::memory_order_acquire) != 0u && wakeEvent)
					SetEvent(wakeEvent);

				return true;
			}
		};
#pragma warning(pop)

		struct PrivateOreBlock
		{
			int32_t BlockKey { -1 };
			CellStruct Center { CellStruct::Empty };
			int32_t InitialOreVal { 0 };
			int32_t LastSeenOreVal { 0 };
			int32_t LastSeenFrame { -1 };
			uint8_t HasSpawnerTree { 0u };
		};

		struct PrivateEnemySighting
		{
			DWORD UniqueId { 0u };
			CellStruct Cell { CellStruct::Empty };
			int32_t LastSeenFrame { -100000 };
			int32_t CombatVal { 0 };
			int32_t Cost { 0 };
			uint8_t Category { 0u };
			uint8_t IsArty { 0u };
			uint8_t IsAir { 0u };
			uint8_t IsNaval { 0u };
			uint8_t IsAA { 0u };
			uint8_t IsHarv { 0u };
			int8_t OwnerIdx { -1 };
		};

		struct PrivateIncomeSample
		{
			int32_t Frame { -100000 };
			int32_t Money { 0 };
		};

		struct ConstHouseOwnedSnapshot
		{
			std::array<uint16_t, HumanMaxBldTypes> OwnedBuildingCounts {};
			std::array<uint16_t, HumanMaxBldTypes> InFactoryBuildingCounts {};
			std::array<bool, NUM_PROD_QUEUES> HasFactoryForQueue {};
			bool HasFreeAirDock { false };
			int32_t OwnedDockingAircraft { 0 };
			int32_t TotalAirDocks { 0 };
		};

		struct HumanRecorderRuntime
		{
			bool Active { false };
			bool AbortedForSave { false };
			bool TeacherMode { false };
			bool SkipVrad { false };
			int32_t HumanHouseIndex { -1 };
			int32_t LastSampleFrame { -100000 };
			int32_t LastVisionFrame { -100000 };
			int32_t LastTacticalSampleFrame { -100000 };
			int32_t LastRadarSampleFrame { -100000 };
			uint32_t PickSeqId { 0u };
			uint32_t TotalPicks { 0u };
			std::array<uint32_t, NUM_PROD_QUEUES> TotalPicksByQueue {};
			uint32_t TotalTacticalActions { 0u };
			uint32_t HumanKilledValue { 0u };
			uint32_t HumanLostValue { 0u };
			bool PendingReshroud { false };
			bool MapWasClear { false };

			// Strictly private fog-fair perception state (never touches AI globals!)
			std::vector<uint8_t> PrivateExplored;
			std::vector<uint8_t> PrivateCurrentSight;
			std::array<int32_t, HumanScoutCount> PrivateBlockSeenFrames {};
			std::vector<PrivateOreBlock> PrivateOreBlocks;
			uint32_t OreRefreshCursor { 0u };
			std::unordered_map<DWORD, int32_t> PrivateSeenEnemyBuildings;
			std::unordered_map<DWORD, PrivateEnemySighting> PrivateEnemySightings;

			V2SpatialGraph PrivateGraph {};
			V2OwnForceSummary PrivateForce {};
			NeuralTacticalEventRing PrivateEvents {};
			std::array<V2HistoryPickEntry, MAX_HISTORY_TOKENS> PrivateHistory {};
			uint32_t PrivateHistoryHead { 0u };
			uint8_t PrivateHistoryCount { 0u };
			std::array<PrivateIncomeSample, 64> PrivateIncome {};
			uint32_t PrivateIncomeHead { 0u };
			uint32_t PrivateIncomeCount { 0u };

			std::unordered_set<DWORD> SeenStartedObjectUIDs;
			std::unordered_set<DWORD> SeenPlacedBuildingUIDs;
			std::unordered_map<DWORD, uint32_t> FactoryQueuedDepth;
			std::unordered_map<DWORD, uint8_t> PrevUnitNode;
			std::array<uint8_t, HumanRecSlot::MaxPayloadBytes> ScratchPickPayload {};
			std::string ScratchRadarJson;

			// Writer thread state and immutable startup metadata
			std::string Token;
			std::string OutputDir;
			std::string RecFilePath;
			std::string JsonTmpPath;
			std::string JsonFinalPath;
			HumanRecHead InitialHead {};
			std::vector<uint8_t> InitialTypeTable;

			HumanRecSpscRing Ring {};
			HumanRadarSpscRing RadarRing {};
			HANDLE WriterThread { nullptr };
			std::atomic<uint8_t> WriteError { 0u };
			std::atomic<uint8_t> AbortNoSidecar { 0u };
			uint8_t FinalOutcome { 0u };
		};

		bool g_LoadedFromSaveFlag = false;
		std::unique_ptr<HumanRecorderRuntime> g_HumanRec;

		bool IsLowerHexToken32(const char* pText) noexcept
		{
			if (!pText)
				return false;

			for (size_t i = 0u; i < 32u; ++i)
			{
				const char ch = pText[i];

				if (ch == '\0')
					return false;

				const bool digit = (ch >= '0' && ch <= '9');
				const bool lowerHex = (ch >= 'a' && ch <= 'f');

				if (!digit && !lowerHex)
					return false;
			}

			return pText[32] == '\0';
		}

		bool IsSafeOutputDir(const char* pDir) noexcept
		{
			if (!pDir || pDir[0] == '\0')
				return false;

			const size_t len = std::strlen(pDir);

			if (len >= 200u)
				return false;

			if (std::strstr(pDir, "..") != nullptr)
				return false;

			return true;
		}

		const HouseClass* GetRecordedHumanHouse(const HumanRecorderRuntime& rt) noexcept
		{
			if (rt.HumanHouseIndex < 0 || rt.HumanHouseIndex >= HouseClass::Array.Count)
				return nullptr;

			auto const pHouse = HouseClass::Array.GetItem(rt.HumanHouseIndex);

			if (!pHouse || pHouse->Defeated || (!rt.TeacherMode && !pHouse->IsControlledByHuman()))
				return nullptr;

			return pHouse;
		}

		LTRBStruct SafeHumanMapBounds() noexcept
		{
			LTRBStruct bounds = MapClass::Instance.MapCoordBounds;

			if (bounds.Right <= bounds.Left || bounds.Bottom <= bounds.Top)
				bounds = LTRBStruct { 0, 0, HumanVisionSide - 1, HumanVisionSide - 1 };

			if (bounds.Left < 0)
				bounds.Left = 0;

			if (bounds.Top < 0)
				bounds.Top = 0;

			if (bounds.Right >= HumanVisionSide)
				bounds.Right = HumanVisionSide - 1;

			if (bounds.Bottom >= HumanVisionSide)
				bounds.Bottom = HumanVisionSide - 1;

			return bounds;
		}

		template <typename Fn>
		void ForEachHumanRowSpan(CellStruct center, int32_t radius, Fn&& fn) noexcept
		{
			if (radius <= 0)
				return;

			const int32_t r2 = radius * radius;
			const int32_t y0 = std::max(0, static_cast<int32_t>(center.Y) - radius);
			const int32_t y1 = std::min(HumanVisionSide - 1, static_cast<int32_t>(center.Y) + radius);

			for (int32_t y = y0; y <= y1; ++y)
			{
				const int32_t dy = y - static_cast<int32_t>(center.Y);
				const int32_t rem = r2 - dy * dy;

				if (rem < 0)
					continue;

				const int32_t dx = static_cast<int32_t>(ISqrt64(static_cast<uint64_t>(rem)));
				const int32_t x0 = std::max(0, static_cast<int32_t>(center.X) - dx);
				const int32_t x1 = std::min(HumanVisionSide - 1, static_cast<int32_t>(center.X) + dx);

				if (x0 <= x1)
				{
					const size_t rowBase = static_cast<size_t>(y) * static_cast<size_t>(HumanVisionSide);
					fn(rowBase + static_cast<size_t>(x0), rowBase + static_cast<size_t>(x1));
				}
			}
		}

		bool IsCellInHumanPrivateSight(const HumanRecorderRuntime& rt, CellStruct cell) noexcept
		{
			if (cell.X < 0 || cell.Y < 0 || cell.X >= HumanVisionSide || cell.Y >= HumanVisionSide)
				return false;

			const size_t idx = static_cast<size_t>(cell.Y) * static_cast<size_t>(HumanVisionSide) + static_cast<size_t>(cell.X);
			return idx < rt.PrivateCurrentSight.size() && rt.PrivateCurrentSight[idx] != 0u;
		}

		bool IsCellHumanPrivateExplored(const HumanRecorderRuntime& rt, CellStruct cell) noexcept
		{
			if (cell.X < 0 || cell.Y < 0 || cell.X >= HumanVisionSide || cell.Y >= HumanVisionSide)
				return false;

			const size_t idx = static_cast<size_t>(cell.Y) * static_cast<size_t>(HumanVisionSide) + static_cast<size_t>(cell.X);
			return idx < rt.PrivateExplored.size() && rt.PrivateExplored[idx] != 0u;
		}

		bool IsCellKnownToHumanPrivate(const HumanRecorderRuntime& rt, CellStruct cell) noexcept
		{
			if (IsCellInHumanPrivateSight(rt, cell))
				return true;

			return !IsFogOfWarMatchV2() && IsCellHumanPrivateExplored(rt, cell);
		}

		bool HumanPrivateEnemyBldKnownCallback(const HouseClass*, const BuildingClass* pBld, const void* userData) noexcept
		{
			auto const pRt = static_cast<const HumanRecorderRuntime*>(userData);

			if (!pRt || !pBld)
				return false;

			if (pRt->PrivateSeenEnemyBuildings.find(pBld->UniqueID) != pRt->PrivateSeenEnemyBuildings.end())
				return true;

			return IsCellKnownToHumanPrivate(*pRt, pBld->GetMapCoords());
		}

		bool LendsSightToHumanConst(const TechnoClass* pTechno, const HouseClass* pHuman) noexcept
		{
			if (!pTechno || !pTechno->IsAlive || pTechno->InLimbo || !pTechno->Owner || !pHuman)
				return false;

			if (pTechno->Owner == pHuman || pHuman->IsAlliedWith(pTechno->Owner))
				return true;

			if (pHuman->ArrayIndex >= 0 && pTechno->Owner->RadarVisibleTo.Contains(pHuman->ArrayIndex))
				return pTechno->WhatAmI() != AbstractType::Building;

			return false;
		}

		int32_t GetHumanSightRadiusConst(const TechnoClass* pTechno) noexcept
		{
			if (!pTechno)
				return 0;

			auto const pType = pTechno->GetTechnoType();

			if (!pType)
				return 0;

			int32_t radius = std::max(0, pType->Sight);

			if (pType->Sensors && pType->SensorsSight > radius)
				radius = pType->SensorsSight;

			if (radius > 20)
				radius = 20;

			return radius;
		}

		void InitHumanPrivateOreBaseline(HumanRecorderRuntime& rt) noexcept
		{
			rt.PrivateOreBlocks.clear();
			const LTRBStruct bounds = SafeHumanMapBounds();

			for (int32_t by = bounds.Top; by <= bounds.Bottom; by += 12)
			{
				for (int32_t bx = bounds.Left; bx <= bounds.Right; bx += 12)
				{
					int32_t oreCells = 0;
					int32_t oreSum = 0;
					int64_t sumX = 0;
					int64_t sumY = 0;
					uint8_t hasSpawner = 0u;

					const int32_t yEnd = std::min(bounds.Bottom, by + 11);
					const int32_t xEnd = std::min(bounds.Right, bx + 11);

					for (int32_t y = by; y <= yEnd; y += 2)
					{
						for (int32_t x = bx; x <= xEnd; x += 2)
						{
							CellStruct cell = { static_cast<short>(x), static_cast<short>(y) };
							auto const pCell = MapClass::Instance.TryGetCellAt(cell);

							if (!pCell)
								continue;

							const int32_t val = pCell->GetContainedTiberiumValue();

							if (val > 0)
							{
								oreCells++;
								oreSum += val * 4;
								sumX += x;
								sumY += y;
							}
						}
					}

					if (oreCells >= 2)
					{
						PrivateOreBlock blk {};
						blk.BlockKey = ((bx - bounds.Left) / 12) * 4096 + (by - bounds.Top) / 12;
						blk.Center = CellStruct {
							static_cast<short>(RoundDivide64(sumX, oreCells)),
							static_cast<short>(RoundDivide64(sumY, oreCells))
						};
						blk.InitialOreVal = oreSum;
						blk.LastSeenOreVal = oreSum;
						blk.LastSeenFrame = -1;
						blk.HasSpawnerTree = hasSpawner;
						rt.PrivateOreBlocks.push_back(blk);
					}
				}
			}

			std::sort(rt.PrivateOreBlocks.begin(), rt.PrivateOreBlocks.end(),
				[](const PrivateOreBlock& a, const PrivateOreBlock& b)
			{
				return a.BlockKey < b.BlockKey;
			});
		}

		void UpdateHumanPrivateVisionConst(HumanRecorderRuntime& rt, const HouseClass* pHuman) noexcept
		{
			if (!pHuman)
				return;

			const int32_t now = std::max(0, Unsorted::CurrentFrame);

			if (rt.LastVisionFrame == now)
				return;

			rt.LastVisionFrame = now;
			std::memset(rt.PrivateCurrentSight.data(), 0, rt.PrivateCurrentSight.size());

			if (rt.PendingReshroud)
			{
				std::memset(rt.PrivateExplored.data(), 0, rt.PrivateExplored.size());
				rt.PrivateBlockSeenFrames.fill(-1);
				rt.PendingReshroud = false;
			}

			if (pHuman->MapIsClear && !rt.MapWasClear)
				std::memset(rt.PrivateExplored.data(), 1, rt.PrivateExplored.size());

			rt.MapWasClear = pHuman->MapIsClear;

			// Enemy active Gap Generators clear exploration/sight inside gap radius
			for (auto const pBld : BuildingClass::Array)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || !pBld->Owner)
					continue;

				if (pBld->Owner == pHuman || pHuman->IsAlliedWith(pBld->Owner))
					continue;

				if (!pBld->Type->GapGenerator || !pBld->IsPowerOnline())
					continue;

				auto const pBldType = pBld->Type;
				auto const pBldExt = BuildingTypeExt::TryFetch(pBldType);
				int32_t gapR = 0;

				if (pBld->GapSuperCharged)
				{
					const int32_t superR = (pBldExt && pBldExt->SuperGapRadiusInCells != 0)
						? pBldExt->SuperGapRadiusInCells.Get()
						: pBldType->SuperGapRadiusInCells;

					if (superR > 0)
						gapR = superR;
				}

				if (gapR <= 0)
					gapR = (pBldExt && pBldExt->GapRadiusInCells != 0) ? pBldExt->GapRadiusInCells.Get() : pBldType->GapRadiusInCells;

				if (gapR <= 0)
					continue;

				ForEachHumanRowSpan(pBld->GetMapCoords(), std::clamp(gapR, 1, 24),
					[&rt](size_t first, size_t last)
				{
					std::memset(rt.PrivateExplored.data() + first, 0, last - first + 1u);
				});
			}

			// Own, allied, and radar-infiltrated moving units lend sight
			for (auto const pTechno : TechnoClass::Array)
			{
				if (!LendsSightToHumanConst(pTechno, pHuman))
					continue;

				const int32_t radius = GetHumanSightRadiusConst(pTechno);

				if (radius <= 0)
					continue;

				const CellStruct c = pTechno->GetMapCoords();
				ForEachHumanRowSpan(c, radius, [&rt](size_t first, size_t last)
				{
					std::memset(rt.PrivateExplored.data() + first, 1, last - first + 1u);
					std::memset(rt.PrivateCurrentSight.data() + first, 1, last - first + 1u);
				});

				const int32_t br = radius + 2;
				const int32_t bx0 = std::clamp((static_cast<int32_t>(c.X) - br) >> HumanScoutShift, 0, HumanScoutSide - 1);
				const int32_t bx1 = std::clamp((static_cast<int32_t>(c.X) + br) >> HumanScoutShift, 0, HumanScoutSide - 1);
				const int32_t by0 = std::clamp((static_cast<int32_t>(c.Y) - br) >> HumanScoutShift, 0, HumanScoutSide - 1);
				const int32_t by1 = std::clamp((static_cast<int32_t>(c.Y) + br) >> HumanScoutShift, 0, HumanScoutSide - 1);

				for (int32_t by = by0; by <= by1; ++by)
				{
					for (int32_t bx = bx0; bx <= bx1; ++bx)
						rt.PrivateBlockSeenFrames[static_cast<size_t>(by) * static_cast<size_t>(HumanScoutSide) + static_cast<size_t>(bx)] = now;
				}
			}

			// Incremental fog-fair ore refresh (up to 6 blocks per refresh; NEVER reads shrouded ore)
			const size_t totalBlocks = rt.PrivateOreBlocks.size();
			const size_t steps = std::min<size_t>(6u, totalBlocks);

			for (size_t s = 0u; s < steps; ++s)
			{
				auto& blk = rt.PrivateOreBlocks[rt.OreRefreshCursor % totalBlocks];
				rt.OreRefreshCursor = (rt.OreRefreshCursor + 1u) % static_cast<uint32_t>(totalBlocks);

				int32_t knownSamples = 0;
				int32_t seenVal = 0;

				for (int dy = -5; dy <= 5; dy += 2)
				{
					for (int dx = -5; dx <= 5; dx += 2)
					{
						CellStruct sample = {
							static_cast<short>(blk.Center.X + dx),
							static_cast<short>(blk.Center.Y + dy)
						};

						if (!IsCellKnownToHumanPrivate(rt, sample))
							continue;

						knownSamples++;

						if (auto const pCell = MapClass::Instance.TryGetCellAt(sample))
							seenVal += pCell->GetContainedTiberiumValue();
					}
				}

				if (knownSamples > 0)
				{
					const int32_t estFull = static_cast<int32_t>(RoundDivide64(static_cast<int64_t>(seenVal) * 4 * 36, knownSamples));

					if (knownSamples >= 36 || blk.LastSeenFrame < 0)
						blk.LastSeenOreVal = estFull;
					else
						blk.LastSeenOreVal = static_cast<int32_t>(RoundDivide64(
							static_cast<int64_t>(estFull) * knownSamples
								+ static_cast<int64_t>(blk.LastSeenOreVal) * (36 - knownSamples),
							36));

					blk.LastSeenFrame = now;
				}
			}

			// Update fog-fair enemy sightings & remembered buildings (zero fog-death oracle!)
			std::unordered_set<DWORD> currentlyVisibleBlds;

			for (auto const pTech : TechnoClass::Array)
			{
				if (!pTech || !pTech->IsAlive || pTech->InLimbo || !pTech->Owner)
					continue;

				if (pTech->Owner == pHuman || pHuman->IsAlliedWith(pTech->Owner) || pTech->Owner->IsNeutral())
					continue;

				const CellStruct cell = pTech->GetMapCoords();

				if (!IsCellKnownToHumanPrivate(rt, cell))
					continue;

				if (pTech->WhatAmI() == AbstractType::Building)
				{
					rt.PrivateSeenEnemyBuildings[pTech->UniqueID] = now;
					currentlyVisibleBlds.insert(pTech->UniqueID);
					continue;
				}

				if (pTech->CloakState == CloakState::Cloaked)
					continue;

				auto const pType = pTech->GetTechnoType();

				if (!pType)
					continue;

				const V2RoleId role = GetCachedRoleId(pType);
				PrivateEnemySighting sg {};
				sg.UniqueId = pTech->UniqueID;
				sg.Cell = cell;
				sg.LastSeenFrame = now;
				sg.CombatVal = GetCombatValueV2(pType, false);
				sg.Cost = std::max(0, pType->Cost);
				sg.IsAir = (role == V2RoleId::AirStrike || role == V2RoleId::AirInterceptor) ? 1u : 0u;
				sg.IsNaval = (role == V2RoleId::NavalSurface || role == V2RoleId::NavalSiege || role == V2RoleId::SubASW) ? 1u : 0u;
				sg.IsArty = (role == V2RoleId::ArtillerySiege) ? 1u : 0u;
				sg.IsAA = (GetCombatValueV2(pType, true) > 0) ? 1u : 0u;
				sg.IsHarv = (role == V2RoleId::HarvesterMCV) ? 1u : 0u;
				sg.OwnerIdx = static_cast<int8_t>(std::clamp(pTech->Owner->ArrayIndex, -1, 31));

				if (sg.IsAir)
					sg.Category = 4u;
				else if (sg.IsNaval)
					sg.Category = 3u;
				else if (sg.IsArty)
					sg.Category = 2u;
				else if (pTech->WhatAmI() == AbstractType::Infantry)
					sg.Category = 0u;
				else
					sg.Category = 1u;

				rt.PrivateEnemySightings[pTech->UniqueID] = sg;
			}

			// Expire remembered enemy buildings ONLY when their cell is currently visible and building is gone
			for (auto it = rt.PrivateSeenEnemyBuildings.begin(); it != rt.PrivateSeenEnemyBuildings.end(); )
			{
				if (currentlyVisibleBlds.find(it->first) != currentlyVisibleBlds.end())
				{
					++it;
					continue;
				}

				bool removeNow = false;

				if (now - it->second > 5400)
					removeNow = true;

				if (removeNow)
					it = rt.PrivateSeenEnemyBuildings.erase(it);
				else
					++it;
			}

			// Expire mobile sightings ONLY on age (> 900f) or live sight of empty last cell (zero fog-death oracle)
			for (auto it = rt.PrivateEnemySightings.begin(); it != rt.PrivateEnemySightings.end(); )
			{
				const int32_t age = now - it->second.LastSeenFrame;

				if (age > 900 || (age > 0 && IsCellKnownToHumanPrivate(rt, it->second.Cell)))
					it = rt.PrivateEnemySightings.erase(it);
				else
					++it;
			}
		}

		void RebuildHumanPrivateGraphAndForceConst(HumanRecorderRuntime& rt, const HouseClass* pHuman) noexcept
		{
			if (!pHuman)
				return;

			const int32_t now = std::max(0, Unsorted::CurrentFrame);
			const LTRBStruct bounds = SafeHumanMapBounds();
			auto& graph = rt.PrivateGraph;
			graph = V2SpatialGraph {};
			graph.MapLeft = bounds.Left;
			graph.MapTop = bounds.Top;
			graph.MapWidth = std::max(1, bounds.Right - bounds.Left + 1);
			graph.MapHeight = std::max(1, bounds.Bottom - bounds.Top + 1);
			graph.MapDiag = std::max(1, static_cast<int32_t>(ISqrt64(
				static_cast<uint64_t>(graph.MapWidth) * static_cast<uint64_t>(graph.MapWidth)
				+ static_cast<uint64_t>(graph.MapHeight) * static_cast<uint64_t>(graph.MapHeight))));
			graph.MapCenter = CellStruct {
				static_cast<short>((bounds.Left + bounds.Right) / 2),
				static_cast<short>((bounds.Top + bounds.Bottom) / 2)
			};

			// HomeAnchor from own ConYards or own buildings
			CellStruct homeCell = graph.MapCenter;

			if (pHuman->ConYards.Count > 0 && pHuman->ConYards.GetItem(0))
			{
				homeCell = pHuman->ConYards.GetItem(0)->GetMapCoords();
			}
			else if (pHuman->Buildings.Count > 0 && pHuman->Buildings.GetItem(0))
			{
				homeCell = pHuman->Buildings.GetItem(0)->GetMapCoords();
			}

			graph.HomeAnchor = homeCell;

			const int64_t dxC = static_cast<int64_t>(graph.MapCenter.X) - homeCell.X;
			const int64_t dyC = static_cast<int64_t>(graph.MapCenter.Y) - homeCell.Y;
			const int64_t len = static_cast<int64_t>(ISqrt64(static_cast<uint64_t>(dxC * dxC + dyC * dyC)));

			if (len > 0)
			{
				graph.FwdX_Q10 = static_cast<int32_t>(RoundDivide64(dxC * ACT_ONE, len));
				graph.FwdY_Q10 = static_cast<int32_t>(RoundDivide64(dyC * ACT_ONE, len));
			}
			else
			{
				graph.FwdX_Q10 = ACT_ONE;
				graph.FwdY_Q10 = 0;
			}

			graph.RightX_Q10 = -graph.FwdY_Q10;
			graph.RightY_Q10 = graph.FwdX_Q10;
			graph.HomeGroundZone = static_cast<int32_t>(MapClass::Instance.GetMovementZoneType(homeCell, MovementZone::Normal, false));

			struct RawHumanAnchor
			{
				CellStruct Cell;
				uint16_t Flags;
				uint8_t Tier;
				int32_t Score;
				int8_t PrimaryOwner;
				int32_t OreBlockKey;
			};

			std::vector<RawHumanAnchor> raw;
			raw.reserve(96u);

			raw.push_back(RawHumanAnchor { homeCell, AnchorOwnBase, 0u, 1000000,
				static_cast<int8_t>(std::clamp(pHuman->ArrayIndex, -1, 31)), -1 });

			// Tier 1: own secondary outposts > 16 cells from HomeAnchor
			for (auto const pBld : pHuman->Buildings)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type)
					continue;

				if (!pBld->Type->ConstructionYard && !pBld->Type->Refinery && pBld->Type->Factory == AbstractType::None)
					continue;

				const CellStruct c = pBld->GetMapCoords();
				const int32_t dx = c.X - homeCell.X;
				const int32_t dy = c.Y - homeCell.Y;

				if (dx * dx + dy * dy > 256)
				{
					raw.push_back(RawHumanAnchor { c, AnchorOwnBase, 1u,
						pBld->Type->ConstructionYard ? 7000 : 5200,
						static_cast<int8_t>(std::clamp(pHuman->ArrayIndex, -1, 31)), -1 });
				}
			}

			// Tier 2: fog-fair known enemy buildings
			for (auto const pBld : BuildingClass::Array)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Owner)
					continue;

				if (pBld->Owner == pHuman || pHuman->IsAlliedWith(pBld->Owner) || pBld->Owner->IsNeutral())
					continue;

				if (rt.PrivateSeenEnemyBuildings.find(pBld->UniqueID) == rt.PrivateSeenEnemyBuildings.end())
					continue;

				const int32_t ownerIdx = pBld->Owner->ArrayIndex;

				if (ownerIdx >= 0 && ownerIdx < 32)
					graph.Intel.ScoutedEnemyMask |= (1u << static_cast<uint32_t>(ownerIdx));

				raw.push_back(RawHumanAnchor { pBld->GetMapCoords(), AnchorEnemyBase, 2u,
					pBld->Type && pBld->Type->ConstructionYard ? 5500 : 4200,
					static_cast<int8_t>(std::clamp(ownerIdx, -1, 31)), -1 });
			}

			// Tier 5: fog-fair ore fields
			for (auto const& blk : rt.PrivateOreBlocks)
			{
				const int32_t oreVal = blk.LastSeenFrame >= 0 ? blk.LastSeenOreVal : blk.InitialOreVal;

				if (oreVal <= 0 && !blk.HasSpawnerTree)
					continue;

				raw.push_back(RawHumanAnchor { blk.Center, AnchorOreField, 5u,
					1800 + oreVal / 50, -1, blk.BlockKey });
			}

			// Tier 6: fog-fair explored neutral capturable tech buildings
			for (auto const pBld : BuildingClass::Array)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || !pBld->Type->Capturable)
					continue;

				if (pBld->Owner && !pBld->Owner->IsNeutral())
					continue;

				const CellStruct c = pBld->GetMapCoords();

				if (!IsCellHumanPrivateExplored(rt, c))
					continue;

				raw.push_back(RawHumanAnchor { c, AnchorTechBuilding, 6u,
					1600 + (pBld->Type->ProduceCashAmount > 0 ? 800 : 200), -1, -1 });
			}

			// Tier 9: public unscouted start waypoints (0..7)
			if (ScenarioClass::Instance)
			{
				for (int wp = 0; wp < 8; ++wp)
				{
					const CellStruct wc = ScenarioClass::Instance->GetWaypointCoords(wp);

					if (wc.X <= 0 || wc.Y <= 0 || wc.X >= HumanVisionSide || wc.Y >= HumanVisionSide)
						continue;

					const int32_t dx = wc.X - homeCell.X;
					const int32_t dy = wc.Y - homeCell.Y;

					if (dx * dx + dy * dy <= 256)
						continue;

					if (IsCellHumanPrivateExplored(rt, wc))
						continue;

					raw.push_back(RawHumanAnchor { wc, AnchorUnscoutedSt, 9u, 900, -1, -1 });
				}
			}

			std::sort(raw.begin() + 1, raw.end(), [](const RawHumanAnchor& a, const RawHumanAnchor& b)
			{
				if (a.Tier != b.Tier)
					return a.Tier < b.Tier;

				if (a.Score != b.Score)
					return a.Score > b.Score;

				if (a.Cell.Y != b.Cell.Y)
					return a.Cell.Y < b.Cell.Y;

				return a.Cell.X < b.Cell.X;
			});

			// Greedy 10-cell deduplication up to 24 nodes
			std::vector<RawHumanAnchor> merged;
			merged.reserve(MAX_SPATIAL_NODES);
			merged.push_back(raw[0]);

			for (size_t i = 1u; i < raw.size(); ++i)
			{
				bool absorbed = false;

				for (auto& m : merged)
				{
					const int32_t dx = raw[i].Cell.X - m.Cell.X;
					const int32_t dy = raw[i].Cell.Y - m.Cell.Y;

					if (dx * dx + dy * dy <= 100)
					{
						m.Flags |= raw[i].Flags;

						if (m.OreBlockKey < 0 && raw[i].OreBlockKey >= 0)
							m.OreBlockKey = raw[i].OreBlockKey;

						if (m.PrimaryOwner < 0 && raw[i].PrimaryOwner >= 0)
							m.PrimaryOwner = raw[i].PrimaryOwner;

						absorbed = true;
						break;
					}
				}

				if (!absorbed && merged.size() < MAX_SPATIAL_NODES)
					merged.push_back(raw[i]);
			}

			std::map<int32_t, int32_t> waterZoneSizes;
			int32_t largestWaterZone = 0;

			for (int32_t y = bounds.Top; y <= bounds.Bottom; y += 2)
			{
				for (int32_t x = bounds.Left; x <= bounds.Right; x += 2)
				{
					const CellStruct wc { static_cast<short>(x), static_cast<short>(y) };
					auto const pCell = MapClass::Instance.TryGetCellAt(wc);

					if (!pCell || pCell->LandType != LandType::Water)
						continue;

					const int32_t wz = MapClass::Instance.GetMovementZoneType(wc, MovementZone::Water, false);

					if (wz > 1)
						waterZoneSizes[wz] += 4;
				}
			}

			for (auto const& [wz, cells] : waterZoneSizes)
			{
				if (cells > largestWaterZone)
					largestWaterZone = cells;
			}

			auto isUsefulHumanWaterZone = [&waterZoneSizes, largestWaterZone](int32_t wz) noexcept -> bool
			{
				auto const it = waterZoneSizes.find(wz);

				if (it == waterZoneSizes.end())
					return false;

				return it->second >= 150 && it->second * 5 >= largestWaterZone;
			};

			auto findNearestHumanUsefulWaterZone = [&isUsefulHumanWaterZone](CellStruct center) noexcept -> int32_t
			{
				static constexpr int32_t Dirs[16][2] = {
					{ 2, 0 }, { -2, 0 }, { 0, 2 }, { 0, -2 },
					{ 2, 2 }, { 2, -2 }, { -2, 2 }, { -2, -2 },
					{ 2, 1 }, { 2, -1 }, { -2, 1 }, { -2, -1 },
					{ 1, 2 }, { -1, 2 }, { 1, -2 }, { -1, -2 }
				};
				static constexpr int32_t Scales[10] = { 1, 2, 3, 4, 5, 7, 9, 11, 13, 15 };

				for (const int32_t sc : Scales)
				{
					for (auto const& d : Dirs)
					{
						const CellStruct c {
							static_cast<short>(center.X + d[0] * sc),
							static_cast<short>(center.Y + d[1] * sc)
						};
						auto const pCell = MapClass::Instance.TryGetCellAt(c);

						if (!pCell || pCell->LandType != LandType::Water)
							continue;

						const int32_t wz = MapClass::Instance.GetMovementZoneType(c, MovementZone::Water, false);

						if (isUsefulHumanWaterZone(wz))
							return wz;
					}
				}

				return -1;
			};

			graph.NodeCount = static_cast<uint8_t>(merged.size());

			for (uint8_t i = 0u; i < graph.NodeCount; ++i)
			{
				auto& meta = graph.NodeMeta[i];
				meta.CellX = merged[i].Cell.X;
				meta.CellY = merged[i].Cell.Y;
				graph.ProjectCell(merged[i].Cell, meta.CanonFwdQ10, meta.CanonRightQ10, meta.DistHomeQ10);
				meta.AnchorFlags = merged[i].Flags;
				int32_t nodeGz = MapClass::Instance.GetMovementZoneType(merged[i].Cell, MovementZone::Normal, false);

				if (nodeGz <= 1)
				{
					for (int r = 1; r <= 3 && nodeGz <= 1; ++r)
					{
						for (int dy = -r; dy <= r && nodeGz <= 1; ++dy)
						{
							for (int dx = -r; dx <= r && nodeGz <= 1; ++dx)
							{
								if (std::abs(dx) != r && std::abs(dy) != r)
									continue;

								const CellStruct around {
									static_cast<short>(merged[i].Cell.X + dx),
									static_cast<short>(merged[i].Cell.Y + dy)
								};

								if (MapClass::Instance.CoordinatesLegal(around))
								{
									const int candZ = MapClass::Instance.GetMovementZoneType(around, MovementZone::Normal, false);

									if (candZ > 1)
										nodeGz = candZ;
								}
							}
						}
					}
				}

				meta.GroundZone = static_cast<int16_t>(nodeGz);
				meta.WaterZone = static_cast<int16_t>(findNearestHumanUsefulWaterZone(merged[i].Cell));
				meta.PriorityTier = merged[i].Tier;
				meta.PrimaryOwner = merged[i].PrimaryOwner;
				meta.BridgeSpanIdx = -1;
				meta.OreBlockKey = merged[i].OreBlockKey;
			}

			// Canonical sort for nodes[1..NodeCount-1]
			if (graph.NodeCount > 2u)
			{
				std::sort(graph.NodeMeta.begin() + 1, graph.NodeMeta.begin() + graph.NodeCount,
					[](const NeuralSpatialNodeMeta& a, const NeuralSpatialNodeMeta& b)
				{
					if (a.PriorityTier != b.PriorityTier)
						return a.PriorityTier < b.PriorityTier;

					if (a.DistHomeQ10 != b.DistHomeQ10)
						return a.DistHomeQ10 < b.DistHomeQ10;

					if (a.CanonFwdQ10 != b.CanonFwdQ10)
						return a.CanonFwdQ10 > b.CanonFwdQ10;

					if (a.CanonRightQ10 != b.CanonRightQ10)
						return a.CanonRightQ10 < b.CanonRightQ10;

					if (a.CellY != b.CellY)
						return a.CellY < b.CellY;

					return a.CellX < b.CellX;
				});
			}

			struct HumanBridgeSpan
			{
				CellStruct Center { CellStruct::Empty };
				CellStruct BankA { CellStruct::Empty };
				CellStruct BankB { CellStruct::Empty };
				int32_t ZoneA { -1 };
				int32_t ZoneB { -1 };
				bool KnownBroken { false };
			};

			auto isHumanBridgeDeck = [](const CellClass* pCell) noexcept -> bool
			{
				if (!pCell)
					return false;

				const int32_t ovl = pCell->OverlayTypeIndex;
				const bool low = (ovl >= 74 && ovl <= 101) || (ovl >= 205 && ovl <= 232);
				return low || pCell->ContainsBridgeEx();
			};

			auto isHumanLandBank = [&isHumanBridgeDeck](CellStruct c) noexcept -> bool
			{
				if (!MapClass::Instance.CoordinatesLegal(c))
					return false;

				auto const pC = MapClass::Instance.TryGetCellAt(c);

				if (!pC || pC->LandType == LandType::Water || isHumanBridgeDeck(pC))
					return false;

				return MapClass::Instance.GetMovementZoneType(c, MovementZone::Normal, false) > 1;
			};

			auto findHumanLandNear = [&isHumanLandBank](CellStruct origin, CellStruct away) noexcept -> CellStruct
			{
				if (isHumanLandBank(origin))
					return origin;

				CellStruct best = CellStruct::Empty;
				int32_t bestSc = INT32_MIN;

				for (int r = 1; r <= 6; ++r)
				{
					for (int dy = -r; dy <= r; ++dy)
					{
						for (int dx = -r; dx <= r; ++dx)
						{
							if (std::abs(dx) != r && std::abs(dy) != r)
								continue;

							const CellStruct c {
								static_cast<short>(origin.X + dx),
								static_cast<short>(origin.Y + dy)
							};

							if (!isHumanLandBank(c))
								continue;

							int32_t sc = -(dx * dx + dy * dy) * 16;

							if (away != CellStruct::Empty)
							{
								const int32_t adx = static_cast<int32_t>(c.X) - away.X;
								const int32_t ady = static_cast<int32_t>(c.Y) - away.Y;
								sc += std::min<int32_t>(4096, adx * adx + ady * ady);
							}

							if (sc > bestSc)
							{
								bestSc = sc;
								best = c;
							}
						}
					}

					if (best != CellStruct::Empty)
						return best;
				}

				return best;
			};

			std::vector<CellStruct> humanHuts;

			for (auto const pBld : BuildingClass::Array)
			{
				if (pBld && pBld->IsAlive && !pBld->InLimbo && pBld->Type && pBld->Type->BridgeRepairHut)
					humanHuts.push_back(pBld->GetMapCoords());
			}

			std::vector<uint8_t> usedHumanHuts(humanHuts.size(), 0u);
			std::unordered_set<int32_t> claimedHumanDeck;
			std::vector<HumanBridgeSpan> humanBridges;

			for (size_t hi = 0u; hi < humanHuts.size(); ++hi)
			{
				if (usedHumanHuts[hi] != 0u)
					continue;

				const CellStruct hut = humanHuts[hi];
				CellStruct anchor = CellStruct::Empty;
				int32_t bestD2 = INT32_MAX;

				for (int dy = -4; dy <= 4; ++dy)
				{
					for (int dx = -4; dx <= 4; ++dx)
					{
						const CellStruct c { static_cast<short>(hut.X + dx), static_cast<short>(hut.Y + dy) };
						const int32_t d2 = dx * dx + dy * dy;

						if (d2 < bestD2 && isHumanBridgeDeck(MapClass::Instance.TryGetCellAt(c)))
						{
							bestD2 = d2;
							anchor = c;
						}
					}
				}

				if (anchor != CellStruct::Empty)
				{
					usedHumanHuts[hi] = 1u;
					const int32_t ak = (static_cast<int32_t>(anchor.Y) << 9) + anchor.X;

					if (claimedHumanDeck.find(ak) != claimedHumanDeck.end())
						continue;

					std::vector<CellStruct> deck { anchor };
					std::unordered_set<int32_t> localSet { ak };
					claimedHumanDeck.insert(ak);
					static constexpr int StepX[4] = { 1, -1, 0, 0 };
					static constexpr int StepY[4] = { 0, 0, 1, -1 };

					for (size_t di = 0u; di < deck.size() && deck.size() < 160u; ++di)
					{
						for (int dir = 0; dir < 4; ++dir)
						{
							const CellStruct nxt {
								static_cast<short>(deck[di].X + StepX[dir]),
								static_cast<short>(deck[di].Y + StepY[dir])
							};
							const int32_t nk = (static_cast<int32_t>(nxt.Y) << 9) + nxt.X;

							if (localSet.find(nk) == localSet.end()
								&& isHumanBridgeDeck(MapClass::Instance.TryGetCellAt(nxt)))
							{
								localSet.insert(nk);
								claimedHumanDeck.insert(nk);
								deck.push_back(nxt);
							}
						}
					}

					CellStruct otherHut = CellStruct::Empty;

					for (size_t hj = hi + 1u; hj < humanHuts.size(); ++hj)
					{
						for (auto const& dc : deck)
						{
							if (std::max(std::abs(humanHuts[hj].X - dc.X), std::abs(humanHuts[hj].Y - dc.Y)) <= 4)
							{
								usedHumanHuts[hj] = 1u;

								if (otherHut == CellStruct::Empty)
									otherHut = humanHuts[hj];

								break;
							}
						}
					}

					short minX = SHRT_MAX;
					short maxX = SHRT_MIN;
					short minY = SHRT_MAX;
					short maxY = SHRT_MIN;
					int64_t sx = 0;
					int64_t sy = 0;

					for (auto const& dc : deck)
					{
						minX = std::min(minX, dc.X);
						maxX = std::max(maxX, dc.X);
						minY = std::min(minY, dc.Y);
						maxY = std::max(maxY, dc.Y);
						sx += dc.X;
						sy += dc.Y;
					}

					const CellStruct ctr {
						static_cast<short>(sx / static_cast<int64_t>(deck.size())),
						static_cast<short>(sy / static_cast<int64_t>(deck.size()))
					};
					const bool alongX = (maxX - minX) >= (maxY - minY);
					const CellStruct endA = alongX ? CellStruct { static_cast<short>(minX - 1), ctr.Y } : CellStruct { ctr.X, static_cast<short>(minY - 1) };
					const CellStruct endB = alongX ? CellStruct { static_cast<short>(maxX + 1), ctr.Y } : CellStruct { ctr.X, static_cast<short>(maxY + 1) };

					HumanBridgeSpan sp {};
					sp.Center = ctr;
					sp.BankA = findHumanLandNear(endA, endB);
					sp.BankB = findHumanLandNear(endB, endA);
					sp.ZoneA = sp.BankA != CellStruct::Empty ? MapClass::Instance.GetMovementZoneType(sp.BankA, MovementZone::Normal, false) : -1;
					sp.ZoneB = sp.BankB != CellStruct::Empty ? MapClass::Instance.GetMovementZoneType(sp.BankB, MovementZone::Normal, false) : -1;
					const bool seen = IsCellKnownToHumanPrivate(rt, hut)
						|| (otherHut != CellStruct::Empty && IsCellKnownToHumanPrivate(rt, otherHut))
						|| IsCellKnownToHumanPrivate(rt, ctr);
					sp.KnownBroken = seen && MapClass::Instance.IsLinkedBridgeDestroyed(hut);
					humanBridges.push_back(sp);
				}
			}

			for (size_t hi = 0u; hi < humanHuts.size(); ++hi)
			{
				if (usedHumanHuts[hi] != 0u)
					continue;

				const CellStruct hut = humanHuts[hi];
				usedHumanHuts[hi] = 1u;
				size_t bestHj = humanHuts.size();
				int32_t bestLen = INT32_MAX;

				for (size_t hj = hi + 1u; hj < humanHuts.size(); ++hj)
				{
					if (usedHumanHuts[hj] != 0u)
						continue;

					const int32_t adx = std::abs(static_cast<int32_t>(humanHuts[hj].X) - hut.X);
					const int32_t ady = std::abs(static_cast<int32_t>(humanHuts[hj].Y) - hut.Y);
					const int32_t len = std::max(adx, ady);

					if (std::min(adx, ady) <= 4 && len >= 4 && len <= 160 && len < bestLen)
					{
						bestLen = len;
						bestHj = hj;
					}
				}

				if (bestHj < humanHuts.size())
				{
					const CellStruct other = humanHuts[bestHj];
					usedHumanHuts[bestHj] = 1u;
					HumanBridgeSpan sp {};
					sp.Center = CellStruct {
						static_cast<short>((hut.X + other.X) / 2),
						static_cast<short>((hut.Y + other.Y) / 2)
					};
					sp.BankA = findHumanLandNear(hut, other);
					sp.BankB = findHumanLandNear(other, hut);
					sp.ZoneA = sp.BankA != CellStruct::Empty ? MapClass::Instance.GetMovementZoneType(sp.BankA, MovementZone::Normal, false) : -1;
					sp.ZoneB = sp.BankB != CellStruct::Empty ? MapClass::Instance.GetMovementZoneType(sp.BankB, MovementZone::Normal, false) : -1;
					const bool seen = IsCellKnownToHumanPrivate(rt, hut)
						|| IsCellKnownToHumanPrivate(rt, other)
						|| IsCellKnownToHumanPrivate(rt, sp.Center);
					sp.KnownBroken = seen && MapClass::Instance.IsLinkedBridgeDestroyed(hut);
					humanBridges.push_back(sp);
				}
			}

			struct HumanAirThreatSrc
			{
				CellStruct Cell;
				int32_t Reach;
				int32_t Weight;
			};

			std::vector<HumanAirThreatSrc> airSources;

			for (auto const pBld : BuildingClass::Array)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || !pBld->Owner)
					continue;

				if (pBld->Owner == pHuman || pHuman->IsAlliedWith(pBld->Owner) || pBld->Owner->IsNeutral())
					continue;

				if (rt.PrivateSeenEnemyBuildings.find(pBld->UniqueID) == rt.PrivateSeenEnemyBuildings.end())
					continue;

				int32_t aReach = 0;

				for (size_t wi = 0u; wi < 2u; ++wi)
				{
					auto const* pW = pBld->Type->GetWeapon(wi, false).WeaponType;

					if (pW && pW->Damage > 0 && pW->Projectile && pW->Projectile->AA)
						aReach = std::max(aReach, std::clamp(pW->Range / Unsorted::LeptonsPerCell, 0, 16));
				}

				if (aReach > 0)
					airSources.push_back({ pBld->GetMapCoords(), aReach + 2, 6 });
			}

			for (auto const& [uid, sg] : rt.PrivateEnemySightings)
			{
				(void)uid;
				const int32_t age = now - sg.LastSeenFrame;

				if (age < 0 || age > 900 || !sg.IsAA)
					continue;

				const int32_t w = std::max<int32_t>(1, 3 * (900 - age) / 900);
				airSources.push_back({ sg.Cell, 9, w });
			}

			auto sampleHumanAirDanger = [&airSources](CellStruct sample) noexcept -> int32_t
			{
				int32_t total = 0;

				for (auto const& src : airSources)
				{
					const int32_t dx = static_cast<int32_t>(sample.X) - src.Cell.X;
					const int32_t dy = static_cast<int32_t>(sample.Y) - src.Cell.Y;
					const int32_t d2 = dx * dx + dy * dy;

					if (d2 >= src.Reach * src.Reach)
						continue;

					const int32_t d = static_cast<int32_t>(ISqrt64(static_cast<uint64_t>(d2)));

					if (d < src.Reach)
						total += (src.Reach - d) * src.Weight;
				}

				return total;
			};

			// Build [24][24] EdgeMatrix with identical quantized distance buckets and 64-class edge bitmask
			static constexpr int32_t DistThresholdsQ10[15] = {
				48, 96, 144, 192, 256, 320, 384, 464, 544, 640, 736, 848, 960, 1120, 1400
			};

			for (uint8_t i = 0u; i < MAX_SPATIAL_NODES; ++i)
			{
				for (uint8_t j = 0u; j < MAX_SPATIAL_NODES; ++j)
				{
					if (i >= graph.NodeCount || j >= graph.NodeCount)
					{
						graph.EdgeMatrix[i][j] = 0u;
						continue;
					}

					if (i == j)
					{
						graph.EdgeMatrix[i][j] = static_cast<uint16_t>(EdgeBit::SameGroundZone | (1u << EdgeBit::EdgeClassShift));
						continue;
					}

					const CellStruct ci { graph.NodeMeta[i].CellX, graph.NodeMeta[i].CellY };
					const CellStruct cj { graph.NodeMeta[j].CellX, graph.NodeMeta[j].CellY };
					const int64_t dx = static_cast<int64_t>(ci.X) - cj.X;
					const int64_t dy = static_cast<int64_t>(ci.Y) - cj.Y;
					const int32_t dCells = static_cast<int32_t>(ISqrt64(static_cast<uint64_t>(dx * dx + dy * dy)));
					const int32_t dNormQ10 = static_cast<int32_t>(RoundDivide64(static_cast<int64_t>(dCells) * ACT_ONE, graph.MapDiag));

					uint16_t distBucket = 1u;

					for (int k = 0; k < 15; ++k)
					{
						if (dNormQ10 >= DistThresholdsQ10[k])
							distBucket = static_cast<uint16_t>(k + 1);
					}

					if (distBucket > 15u)
						distBucket = 15u;

					const int32_t zi = graph.NodeMeta[i].GroundZone;
					const int32_t zj = graph.NodeMeta[j].GroundZone;
					const bool sameGround = zi > 1 && zi == zj;

					bool intactBridge = false;
					bool brokenBridge = false;

					for (auto const& sp : humanBridges)
					{
						if (sp.ZoneA <= 1 || sp.ZoneB <= 1)
							continue;

						bool spansAcross = false;

						if (sp.ZoneA != sp.ZoneB)
						{
							spansAcross = (zi == sp.ZoneA && zj == sp.ZoneB) || (zi == sp.ZoneB && zj == sp.ZoneA);
						}
						else if (zi == sp.ZoneA && zj == sp.ZoneB)
						{
							const int32_t ax = static_cast<int32_t>(sp.BankB.X) - sp.BankA.X;
							const int32_t ay = static_cast<int32_t>(sp.BankB.Y) - sp.BankA.Y;
							const int32_t sideI = (static_cast<int32_t>(ci.X) - sp.Center.X) * ax
								+ (static_cast<int32_t>(ci.Y) - sp.Center.Y) * ay;
							const int32_t sideJ = (static_cast<int32_t>(cj.X) - sp.Center.X) * ax
								+ (static_cast<int32_t>(cj.Y) - sp.Center.Y) * ay;
							spansAcross = (sideI < 0 && sideJ > 0) || (sideI > 0 && sideJ < 0);
						}

						if (!spansAcross)
							continue;

						if (sp.KnownBroken)
							brokenBridge = true;
						else
							intactBridge = true;
					}

					const bool usefulWater = graph.NodeMeta[i].WaterZone > 1
						&& graph.NodeMeta[i].WaterZone == graph.NodeMeta[j].WaterZone;
					const bool pathDead = false;
					const CellStruct mid {
						static_cast<short>((ci.X + cj.X) / 2),
						static_cast<short>((ci.Y + cj.Y) / 2)
					};
					const bool highAirDanger = (sampleHumanAirDanger(mid) + sampleHumanAirDanger(cj)) >= 45;

					uint16_t flags = EdgeBit::AirDirect;

					if (sameGround)
						flags |= EdgeBit::SameGroundZone;

					if (intactBridge)
						flags |= EdgeBit::IntactBridge;

					if (brokenBridge)
						flags |= EdgeBit::BrokenBridge;

					if (usefulWater)
						flags |= EdgeBit::UsefulWaterCrossing;

					const uint16_t edgeClass6 = static_cast<uint16_t>(
						(sameGround ? 1u << 0 : 0u)
						| (intactBridge ? 1u << 1 : 0u)
						| (brokenBridge ? 1u << 2 : 0u)
						| (usefulWater ? 1u << 3 : 0u)
						| (pathDead ? 1u << 4 : 0u)
						| (highAirDanger ? 1u << 5 : 0u));

					graph.EdgeMatrix[i][j] = static_cast<uint16_t>(distBucket | flags | (edgeClass6 << EdgeBit::EdgeClassShift));
				}
			}

			// Single-pass const aggregation of Human PrivateForce and per-node runtime stats
			auto& force = rt.PrivateForce;
			force = V2OwnForceSummary {};
			force.LastUpdateFrame = now;
			force.OwnTechTier = 0;

			for (uint8_t i = 0u; i < graph.NodeCount; ++i)
			{
				auto& st = graph.NodeStats[i];
				const CellStruct nc = { graph.NodeMeta[i].CellX, graph.NodeMeta[i].CellY };
				const bool explored = IsCellHumanPrivateExplored(rt, nc);
				const bool liveSight = IsCellInHumanPrivateSight(rt, nc);
				st.VisionStateQ10 = static_cast<int16_t>((explored ? 512 : 0) + (liveSight ? 512 : 0));

				const int32_t bx = std::clamp(static_cast<int32_t>(nc.X) >> HumanScoutShift, 0, HumanScoutSide - 1);
				const int32_t by = std::clamp(static_cast<int32_t>(nc.Y) >> HumanScoutShift, 0, HumanScoutSide - 1);
				const int32_t seenFrame = rt.PrivateBlockSeenFrames[static_cast<size_t>(by) * static_cast<size_t>(HumanScoutSide) + static_cast<size_t>(bx)];
				st.IntelStalenessQ10 = seenFrame < 0
					? ACT_ONE
					: static_cast<int16_t>(std::min<int64_t>(ACT_ONE, RoundDivide64(static_cast<int64_t>(std::max(0, now - seenFrame)) * ACT_ONE, 5400)));

				if (graph.NodeMeta[i].OreBlockKey >= 0)
				{
					for (auto const& blk : rt.PrivateOreBlocks)
					{
						if (blk.BlockKey == graph.NodeMeta[i].OreBlockKey)
						{
							st.FogFairOreVal = blk.LastSeenFrame >= 0 ? blk.LastSeenOreVal : blk.InitialOreVal;
							st.OreObservedFlag = blk.LastSeenFrame >= 0 ? 1u : 0u;
							st.OreSpawnerFlag = blk.HasSpawnerTree;
							break;
						}
					}
				}
			}

			int32_t totalAirDocks = 0;
			int32_t occupiedAirDocks = 0;

			for (auto const pTech : TechnoClass::Array)
			{
				if (!pTech || !pTech->IsAlive || pTech->InLimbo || !pTech->Owner)
					continue;

				auto const pType = pTech->GetTechnoType();

				if (!pType)
					continue;

				const CellStruct cell = pTech->GetMapCoords();
				const uint8_t n = FindNearestSpatialNode(graph, cell, 196);

				if (pTech->Owner == pHuman)
				{
					const int32_t cost = std::max(0, pType->Cost);
					force.TotalNetWorth += cost;

					if (pTech->WhatAmI() == AbstractType::Building)
					{
						auto const pBld = static_cast<const BuildingClass*>(pTech);
						auto const pBldType = pBld->Type;

						if (!pBldType)
							continue;

						if (pBldType->TechLevel >= 7 || pBldType->SpySat)
							force.OwnTechTier = 100;
						else if (pBldType->Radar || pBldType->Factory == AbstractType::AircraftType || pBldType->TechLevel >= 4)
							force.OwnTechTier = std::max<int32_t>(force.OwnTechTier, 55);
						else if (pBldType->Factory != AbstractType::None || pBldType->TechLevel >= 2)
							force.OwnTechTier = std::max<int32_t>(force.OwnTechTier, 25);

						if (pBldType->PowerBonus > pBldType->PowerDrain)
							force.OwnPowerPlants++;

						if (pBldType->NumberOfDocks > 0 && (pBldType->Helipad || pBldType->Factory == AbstractType::AircraftType))
							totalAirDocks += pBldType->NumberOfDocks;

						if (pBld->Health * 100 < std::max(1, pBldType->Strength) * 75)
							force.OwnDamagedBuildings++;

						if (n < graph.NodeCount)
						{
							auto& st = graph.NodeStats[n];
							st.OwnBuildingCost += cost;

							if (pBldType->ConstructionYard)
								st.OwnConYardOrMcvCount++;

							if (pBldType->Refinery || pBldType->ResourceDestination)
								st.OwnRefineryCount++;

							if (pBldType->Factory != AbstractType::None || pBldType->Helipad)
								st.OwnProductionCount++;

							if (pBldType->IsBaseDefense)
							{
								st.OwnGroundDefVal += GetCombatValueV2(pBldType, false);
								st.OwnAADefVal += GetCombatValueV2(pBldType, true);
							}
						}
					}
					else
					{
						const V2RoleId role = GetCachedRoleId(pType);
						const uint8_t rIdx = static_cast<uint8_t>(role);

						if (rIdx >= NUM_FORCE_ROLES)
							continue;

						auto& acc = force.Roles[rIdx];
						const int32_t cVal = GetCombatValueV2(pType, false);
						const int32_t aaVal = GetCombatValueV2(pType, true);
						const int32_t maxHp = std::max(1, pType->Strength);
						const int32_t hpQ10 = static_cast<int32_t>(std::clamp<int64_t>(
							RoundDivide64(static_cast<int64_t>(std::max(0, pTech->Health)) * ACT_ONE, maxHp), 0, ACT_ONE));

						// Pure const commitment state classification (zero TaskLease mutations)
						V2CommitState cState = V2CommitState::Idle;
						auto const pFoot = abstract_cast<const FootClass*>(pTech);

						if (pTech->CurrentMission == Mission::Repair)
							cState = V2CommitState::Repairing;
						else if (pTech->Target != nullptr || pTech->CurrentMission == Mission::Attack)
							cState = V2CommitState::Engaged;
						else if ((pFoot && pFoot->Destination != nullptr)
							|| pTech->CurrentMission == Mission::Move
							|| pTech->CurrentMission == Mission::Enter
							|| pTech->CurrentMission == Mission::Unload
							|| pTech->CurrentMission == Mission::Harvest)
						{
							cState = V2CommitState::InTransit;
						}

						const size_t sIdx = static_cast<size_t>(cState);
						acc.TotalCount++;
						acc.TotalCost += cost;
						acc.TotalCombatVal += cVal;
						acc.SumHealthQ10 += hpQ10;

						if (pTech->Veterancy.IsElite())
						{
							acc.EliteCount++;
							force.OwnEliteUnits++;
						}

						acc.StateCount[sIdx]++;
						acc.StateCost[sIdx] += cost;
						acc.StateHealthQ10[sIdx] += hpQ10;

						int16_t fwdQ10 = 0;
						int16_t rightQ10 = 0;
						uint16_t distQ10 = 0u;
						graph.ProjectCell(cell, fwdQ10, rightQ10, distQ10);

						if (cState == V2CommitState::Idle)
						{
							acc.IdleSumFwdQ10 += fwdQ10;
							acc.IdleSumRightQ10 += rightQ10;
							acc.IdleSumDistQ10 += distQ10;
							acc.IdlePosCount++;
						}
						else
						{
							acc.BusySumFwdQ10 += fwdQ10;
							acc.BusySumRightQ10 += rightQ10;
							acc.BusySumDistQ10 += distQ10;
							acc.BusyPosCount++;
						}

						if (aaVal > 0)
						{
							acc.AACapableCount++;
							force.OwnAACapacity += aaVal;
						}

						if (pType->Passengers > 0)
							force.OwnTransportCapacity += pType->Passengers;

						if (role == V2RoleId::HarvesterMCV)
						{
							if (pType->DeploysInto && pType->DeploysInto->ConstructionYard)
								force.OwnMcvs++;

							if (hpQ10 < 768)
								force.OwnDamagedHarvesters++;
						}
						else
						{
							force.TotalCombatUnits++;
							force.TotalCombatValue += cVal;

							if (hpQ10 < 768 && pTech->WhatAmI() == AbstractType::Unit)
								force.OwnDamagedVehicles++;
						}

						if (pTech->WhatAmI() == AbstractType::Aircraft)
						{
							auto const pAirType = static_cast<const AircraftTypeClass*>(pType);

							if (pAirType->AirportBound || pAirType->Dock.Count > 0)
								occupiedAirDocks++;
						}

						if (n < graph.NodeCount)
						{
							acc.NodeCounts[n]++;
							auto& st = graph.NodeStats[n];

							if (role == V2RoleId::AirStrike || role == V2RoleId::AirInterceptor)
								st.OwnAirPower += cVal;
							else if (role == V2RoleId::NavalSurface || role == V2RoleId::NavalSiege || role == V2RoleId::SubASW)
								st.OwnNavalPower += cVal;
							else if (role == V2RoleId::HarvesterMCV)
								st.OwnHarvesterCount++;
							else
								st.OwnGroundPower += cVal;

							st.OwnAADefVal += aaVal;
						}
					}
				}
				else if (pHuman->IsAlliedWith(pTech->Owner))
				{
					if (n < graph.NodeCount)
						graph.NodeStats[n].AlliedPresenceVal += GetCombatValueV2(pType, false);
				}
				else if (!pTech->Owner->IsNeutral() && pTech->WhatAmI() == AbstractType::Building)
				{
					if (rt.PrivateSeenEnemyBuildings.find(pTech->UniqueID) != rt.PrivateSeenEnemyBuildings.end())
					{
						auto const pBldType = static_cast<const BuildingTypeClass*>(pType);
						graph.Intel.KnownEnemyBuildings++;

						if (pBldType->IsBaseDefense)
						{
							graph.Intel.KnownEnemyDefenses++;

							if (GetCombatValueV2(pBldType, true) > 0)
								graph.Intel.KnownEnemyAADefenses++;
						}

						if (n < graph.NodeCount)
						{
							auto& st = graph.NodeStats[n];
							st.EnemyBuildingCost += std::max(0, pBldType->Cost);

							if (pBldType->ConstructionYard || pBldType->Factory != AbstractType::None || pBldType->HasSuperWeapon())
								st.EnemyKeyBuildingCount++;

							if (pBldType->Refinery || pBldType->ResourceDestination)
								st.EnemyEcoVal += std::max(0, pBldType->Cost);

							if (pBldType->IsBaseDefense)
							{
								st.EnemyGroundDefVal += GetCombatValueV2(pBldType, false);
								st.EnemyAADefVal += GetCombatValueV2(pBldType, true);
							}
						}
					}
				}
			}

			// Aggregate remembered fog-fair enemy sightings into node stats & Intel
			for (auto const& kv : rt.PrivateEnemySightings)
			{
				const auto& sg = kv.second;
				const int32_t age = std::max(0, now - sg.LastSeenFrame);
				const int32_t decay = std::max(256, ACT_ONE - static_cast<int32_t>(RoundDivide64(static_cast<int64_t>(age) * 768, 900)));
				const int32_t val = static_cast<int32_t>(RoundDivide64(static_cast<int64_t>(sg.CombatVal) * decay, ACT_ONE));

				if (sg.Category < 5u)
					graph.Intel.EnemyCategoryVal[sg.Category] += val;

				graph.Intel.EnemyTotalVal += val;

				if (sg.IsAir)
					graph.Intel.EnemyAirThreatVal += val;

				if (sg.OwnerIdx >= 0 && sg.OwnerIdx < 32)
					graph.Intel.ScoutedEnemyMask |= (1u << static_cast<uint32_t>(sg.OwnerIdx));

				const uint8_t n = FindNearestSpatialNode(graph, sg.Cell, 196);

				if (n < graph.NodeCount)
				{
					auto& st = graph.NodeStats[n];

					if (sg.IsAir)
						st.EnemyAirVal += val;
					else if (sg.IsNaval)
						st.EnemyNavalVal += val;
					else if (sg.IsArty)
						st.EnemyArtyVal += val;
					else
						st.EnemyGroundArmyVal += val;

					if (sg.IsHarv)
						st.EnemyEcoVal += sg.Cost;

					if (sg.IsAA)
						st.EnemyAADefVal += val;
				}
			}

			graph.Intel.StrongestEnemyArmyVal = graph.Intel.EnemyTotalVal;
			force.OwnFreeAirDocks = std::max(0, totalAirDocks - occupiedAirDocks);

			// Scan factories const for FactoryBusyMask and InProdCount
			for (auto const pFac : FactoryClass::Array)
			{
				if (!pFac || pFac->Owner != pHuman || !pFac->Object)
					continue;

				auto const pObjType = pFac->Object->GetTechnoType();

				if (!pObjType)
					continue;

				switch (pFac->Object->WhatAmI())
				{
				case AbstractType::Building:
					force.FactoryBusyMask |= (1u << 0);
					break;
				case AbstractType::Infantry:
					force.FactoryBusyMask |= (1u << 1);
					break;
				case AbstractType::Unit:
					force.FactoryBusyMask |= static_cast<const UnitTypeClass*>(pObjType)->Naval ? (1u << 3) : (1u << 2);
					break;
				case AbstractType::Aircraft:
					force.FactoryBusyMask |= (1u << 4);
					break;
				default:
					break;
				}

				const uint8_t rIdx = static_cast<uint8_t>(GetCachedRoleId(pObjType));

				if (rIdx < NUM_FORCE_ROLES)
					force.Roles[rIdx].InProdCount++;
			}

			// Compute explored percentage over map bounds (sampled every 4 cells)
			int32_t sampleTotal = 0;
			int32_t sampleExp = 0;

			for (int32_t y = bounds.Top; y <= bounds.Bottom; y += 4)
			{
				for (int32_t x = bounds.Left; x <= bounds.Right; x += 4)
				{
					sampleTotal++;

					if (IsCellHumanPrivateExplored(rt, CellStruct { static_cast<short>(x), static_cast<short>(y) }))
						sampleExp++;
				}
			}

			graph.Intel.ExploredPctQ10 = sampleTotal > 0
				? static_cast<int32_t>(RoundDivide64(static_cast<int64_t>(sampleExp) * ACT_ONE, sampleTotal))
				: 0;
		}

		// Strictly const prerequisite evaluation mirroring HouseExt::PrerequisitesMet without mutating HouseExt
		void BuildOwnedSnapshotConst(const HouseClass* pHuman, ConstHouseOwnedSnapshot& outSnap) noexcept
		{
			outSnap = ConstHouseOwnedSnapshot {};

			if (!pHuman)
				return;

			const int bldTypesCount = std::min<int>(BuildingTypeClass::Array.Count, static_cast<int>(HumanMaxBldTypes));

			for (int i = 0; i < bldTypesCount; ++i)
			{
				const int cnt = pHuman->ActiveBuildingTypes.GetItemCount(i);

				if (cnt > 0)
					outSnap.OwnedBuildingCounts[static_cast<size_t>(i)] = static_cast<uint16_t>(std::min(cnt, 65535));
			}

			if (pHuman->ConYards.Count > 0)
				outSnap.HasFactoryForQueue[0] = true;

			for (auto const pBld : pHuman->Buildings)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || pBld->Health <= 0 || !pBld->Type)
					continue;

				auto const pBldType = pBld->Type;

				if (pBldType->ConstructionYard)
					outSnap.HasFactoryForQueue[0] = true;
				else if (pBldType->Factory == AbstractType::InfantryType)
					outSnap.HasFactoryForQueue[1] = true;
				else if (pBldType->Factory == AbstractType::UnitType && !pBldType->Naval)
					outSnap.HasFactoryForQueue[2] = true;
				else if (pBldType->Factory == AbstractType::UnitType && pBldType->Naval)
					outSnap.HasFactoryForQueue[3] = true;
				else if (pBldType->Factory == AbstractType::AircraftType || pBldType->Helipad)
					outSnap.HasFactoryForQueue[4] = true;

				if (pBldType->NumberOfDocks > 0 && (pBldType->Helipad || pBldType->Factory == AbstractType::AircraftType))
					outSnap.TotalAirDocks += pBldType->NumberOfDocks;

				// Include attached upgrades as owned prerequisites
				for (auto const pUpg : pBld->Upgrades)
				{
					if (pUpg && pUpg->ArrayIndex >= 0 && pUpg->ArrayIndex < static_cast<int>(HumanMaxBldTypes))
					{
						auto& slot = outSnap.OwnedBuildingCounts[static_cast<size_t>(pUpg->ArrayIndex)];

						if (slot < 65535u)
							slot++;
					}
				}
			}

			for (auto const pAir : AircraftClass::Array)
			{
				if (pAir && pAir->Owner == pHuman && pAir->IsAlive && !pAir->InLimbo && pAir->Type
					&& !pAir->SpawnOwner && (pAir->Type->AirportBound || pAir->Type->Dock.Count > 0))
				{
					outSnap.OwnedDockingAircraft++;
				}
			}

			for (auto const pFac : FactoryClass::Array)
			{
				if (!pFac || pFac->Owner != pHuman || !pFac->Object)
					continue;

				auto const pObjType = pFac->Object->GetTechnoType();

				if (!pObjType)
					continue;

				if (pFac->Object->WhatAmI() == AbstractType::Building)
				{
					const int idx = pObjType->GetArrayIndex();

					if (idx >= 0 && idx < static_cast<int>(HumanMaxBldTypes))
						outSnap.InFactoryBuildingCounts[static_cast<size_t>(idx)]++;
				}
				else if (pFac->Object->WhatAmI() == AbstractType::Aircraft)
				{
					auto const pAT = static_cast<const AircraftTypeClass*>(pObjType);

					if (pAT->AirportBound || pAT->Dock.Count > 0)
						outSnap.OwnedDockingAircraft++;
				}
			}

			outSnap.HasFreeAirDock = outSnap.TotalAirDocks > outSnap.OwnedDockingAircraft;
		}

		bool HasPrerequisiteConst(const HouseClass* pHuman, const ConstHouseOwnedSnapshot& snap,
			int idx, int depth) noexcept
		{
			if (!pHuman || depth > 8)
				return false;

			if (idx >= 0)
			{
				if (idx < static_cast<int>(HumanMaxBldTypes))
					return snap.OwnedBuildingCounts[static_cast<size_t>(idx)] > 0u;

				return pHuman->ActiveBuildingTypes.GetItemCount(idx) > 0;
			}

			const int absIdx = -idx;
			auto const pRulesExt = RulesExt::Global();

			if (!pRulesExt || absIdx >= pRulesExt->GenericPrerequisites.Count)
				return false;

			const auto& genericList = pRulesExt->GenericPrerequisites.GetItem(absIdx);

			for (int subIdx : genericList)
			{
				if (HasPrerequisiteConst(pHuman, snap, subIdx, depth + 1))
					return true;
			}

			if (absIdx < pRulesExt->GenericPrerequisitesAlternates.Count)
			{
				const auto& alts = pRulesExt->GenericPrerequisitesAlternates.GetItem(absIdx);

				for (auto const pAlt : alts)
				{
					if (pAlt && pHuman->CountOwnedNow(pAlt) > 0)
						return true;
				}
			}

			return false;
		}

		bool IsAvailableToHumanConst(const HouseClass* pHuman, const TechnoTypeClass* pItem) noexcept
		{
			if (!pHuman || !pItem || !pHuman->Type)
				return false;

			const int countryIdx = pHuman->Type->ArrayIndex2;

			if (countryIdx < 0 || countryIdx >= 32)
				return false;

			const DWORD bitHouse = 1u << static_cast<unsigned int>(countryIdx);
			bool inOwners = pItem->InOwners(bitHouse);
			bool inRequired = pItem->InRequiredHouses(bitHouse);
			bool inForbidden = pItem->InForbiddenHouses(bitHouse);

			if (!inOwners || !inRequired || inForbidden)
			{
				if (auto const pParent = pHuman->Type->FindParentCountry())
				{
					if (pParent->ArrayIndex2 >= 0 && pParent->ArrayIndex2 < 32)
					{
						const DWORD bitParent = 1u << static_cast<unsigned int>(pParent->ArrayIndex2);

						if (!inOwners && pItem->InOwners(bitParent))
							inOwners = true;

						if (!inRequired && pItem->InRequiredHouses(bitParent))
							inRequired = true;

						if (!inForbidden && pItem->InForbiddenHouses(bitParent))
							inForbidden = true;
					}
				}
			}

			if (!inOwners)
			{
				const AbstractType rtti = pItem->WhatAmI();
				const DWORD itemOwners = pItem->GetOwners();

				for (auto const pBld : pHuman->Buildings)
				{
					if (!pBld || pBld->InLimbo || !pBld->IsAlive || !pBld->Type)
						continue;

					if (pBld->Type->Factory == rtti && pBld->Type->InOwners(itemOwners))
					{
						inOwners = true;
						break;
					}
				}
			}

			return inOwners && inRequired && !inForbidden;
		}

		bool IsHumanCandidateLegalConst(const HouseClass* pHuman, const ConstHouseOwnedSnapshot& snap,
			uint8_t queueId, const TechnoTypeClass* pItem, int16_t chosenTypeIndex) noexcept
		{
			if (!pHuman || !pItem)
				return false;

			// Always allow the actual chosen item if it was legally started by the engine
			if (chosenTypeIndex >= 0 && pItem->GetArrayIndex() == chosenTypeIndex)
				return true;

			if (!snap.HasFactoryForQueue[queueId])
				return false;

			if (queueId == 0u)
			{
				auto const pBld = static_cast<const BuildingTypeClass*>(pItem);

				if (pBld->Insignificant || pBld->InvisibleInGame)
					return false;

				if (pBld->SuperWeapon >= 0 && !GameModeOptionsClass::Instance.SWAllowed)
				{
					if (pBld->SuperWeapon < SuperWeaponTypeClass::Array.Count)
					{
						auto const pSw = SuperWeaponTypeClass::Array.GetItem(pBld->SuperWeapon);

						if (pSw && pSw->DisableableFromShell)
							return false;
					}
				}
			}

			const bool fromSecret = pHuman->HasFromSecretLab(pItem);

			if (!fromSecret && (pItem->TechLevel < 0 || pItem->TechLevel > 10 || pItem->TechLevel > pHuman->TechLevel))
				return false;

			if (!IsAvailableToHumanConst(pHuman, pItem))
				return false;

			if ((pItem->RequiresStolenAlliedTech && !pHuman->Side0TechInfiltrated)
				|| (pItem->RequiresStolenSovietTech && !pHuman->Side1TechInfiltrated)
				|| (pItem->RequiresStolenThirdTech && !pHuman->Side2TechInfiltrated))
			{
				return false;
			}

			auto const pItemExt = TechnoTypeExt::TryFetch(pItem);

			if (pItemExt)
			{
				if (pItemExt->ConsideredSecretLabTech && !fromSecret)
					return false;

				if (ScenarioClass::Instance)
				{
					const int theaterBit = static_cast<int>(ScenarioClass::Instance->Theater);

					if (theaterBit >= 0 && theaterBit < 32
						&& (pItemExt->PrerequisiteTheaters & (1u << static_cast<unsigned int>(theaterBit))) == 0u)
					{
						return false;
					}
				}
			}

			if (pItem->BuildLimit == 0)
				return false;

			if (pItem->BuildLimit > 0)
			{
				int owned = pHuman->CountOwnedNow(pItem);

				if (queueId == 0u && pItem->GetArrayIndex() >= 0 && pItem->GetArrayIndex() < static_cast<int>(HumanMaxBldTypes))
					owned += static_cast<int>(snap.InFactoryBuildingCounts[static_cast<size_t>(pItem->GetArrayIndex())]);

				if (owned >= pItem->BuildLimit)
					return false;
			}
			else if (pItem->BuildLimit < 0)
			{
				if (pHuman->CountOwnedEver(pItem) >= -pItem->BuildLimit)
					return false;
			}

			if (pItemExt)
			{
				for (int negIdx : pItemExt->Prerequisite_Negative)
				{
					if (HasPrerequisiteConst(pHuman, snap, negIdx, 0))
						return false;
				}

				if (!pItemExt->BuiltAt.empty())
				{
					bool hasBuiltAt = false;

					for (auto const pFacType : pItemExt->BuiltAt)
					{
						if (pFacType && HasPrerequisiteConst(pHuman, snap, pFacType->ArrayIndex, 0))
						{
							hasBuiltAt = true;
							break;
						}
					}

					if (!hasBuiltAt)
						return false;
				}
			}

			if (queueId == 0u)
			{
				auto const pBld = static_cast<const BuildingTypeClass*>(pItem);
				auto const pBldExt = BuildingTypeExt::TryFetch(pBld);
				const bool isUpgrade = (pBld->PowersUpBuilding[0] != '\0')
					|| (pBldExt && !pBldExt->PowersUp_Buildings.empty());

				if (isUpgrade)
				{
					bool foundParent = false;

					for (auto const pOwned : pHuman->Buildings)
					{
						if (!pOwned || !pOwned->IsAlive || pOwned->Health <= 0 || pOwned->InLimbo
							|| pOwned->CurrentMission == Mission::Selling || !pOwned->Type)
						{
							continue;
						}

						const int maxSlots = pOwned->Type->Upgrades > 0 ? pOwned->Type->Upgrades : pOwned->Type->PowersUpToLevel;

						if (pOwned->UpgradeLevel >= maxSlots)
							continue;

						bool matches = false;

						if (pBld->PowersUpBuilding[0] != '\0' && _strcmpi(pOwned->Type->ID, pBld->PowersUpBuilding) == 0)
							matches = true;

						if (!matches && pBldExt)
						{
							for (auto const pParentType : pBldExt->PowersUp_Buildings)
							{
								if (pParentType == pOwned->Type)
								{
									matches = true;
									break;
								}
							}
						}

						if (matches)
						{
							foundParent = true;
							break;
						}
					}

					if (!foundParent)
						return false;
				}
			}

			// PrerequisiteOverride (OR logic)
			for (int ovIdx : pItem->PrerequisiteOverride)
			{
				if (HasPrerequisiteConst(pHuman, snap, ovIdx, 0))
					return true;
			}

			bool mainMet = true;

			if (pItemExt && !pItemExt->Prerequisite.empty())
			{
				for (int reqIdx : pItemExt->Prerequisite)
				{
					if (!HasPrerequisiteConst(pHuman, snap, reqIdx, 0))
					{
						mainMet = false;
						break;
					}
				}
			}
			else if (pItem->Prerequisite.Count > 0)
			{
				for (int reqIdx : pItem->Prerequisite)
				{
					if (!HasPrerequisiteConst(pHuman, snap, reqIdx, 0))
					{
						mainMet = false;
						break;
					}
				}
			}

			if (mainMet)
				return true;

			if (pItemExt && pItemExt->Prerequisite_Lists.Get() > 0 && !pItemExt->Prerequisite_ListVector.empty())
			{
				for (auto const& altList : pItemExt->Prerequisite_ListVector)
				{
					bool listOk = true;

					for (int reqIdx : altList)
					{
						if (!HasPrerequisiteConst(pHuman, snap, reqIdx, 0))
						{
							listOk = false;
							break;
						}
					}

					if (listOk)
						return true;
				}
			}

			return false;
		}

		void CollectHumanLegalCandidatesConst(const HouseClass* pHuman, uint8_t queueId,
			int16_t chosenTypeIndex, const std::unordered_set<int16_t>& inProdTypes,
			std::vector<V2CandidateDescriptor>& outCands, int32_t& outTotalOwnedInQueue) noexcept
		{
			outCands.clear();
			outTotalOwnedInQueue = 0;

			if (!pHuman || queueId >= NUM_PROD_QUEUES)
				return;

			ConstHouseOwnedSnapshot snap {};
			BuildOwnedSnapshotConst(pHuman, snap);

			const int rawParent = pHuman->Type ? pHuman->Type->FindParentCountryIndex() : -1;
			const int parentIdx = rawParent >= 0 ? rawParent : (pHuman->Type ? pHuman->Type->ArrayIndex2 : -1);
			const DWORD ownHouseBit = (parentIdx >= 0 && parentIdx < 32) ? (1u << static_cast<unsigned int>(parentIdx)) : 0u;

			auto considerType = [&](const TechnoTypeClass* pType)
			{
				if (!pType)
					return;

				const int owned = std::max(0, pHuman->CountOwnedNow(pType));
				outTotalOwnedInQueue += owned;

				if (!IsHumanCandidateLegalConst(pHuman, snap, queueId, pType, chosenTypeIndex))
					return;

				const int16_t idx = static_cast<int16_t>(pType->GetArrayIndex());
				V2CandidateDescriptor desc {};
				desc.Type = pType;
				desc.TypeIndex = idx;
				desc.InProductionNow = (inProdTypes.find(idx) != inProdTypes.end()) ? 1u : 0u;
				desc.OwnsNativeSide = (ownHouseBit != 0u && pType->InOwners(ownHouseBit)) ? 1u : 0u;
				desc.FreeDockAvailable = (queueId == 4u) ? (snap.HasFreeAirDock ? 1u : 0u) : 1u;
				desc.MatchesDirective = 0u;
				desc.OwnedCount = owned;
				desc.Cost = std::max(1, pType->Cost);
				desc.BuildTimeFrames = std::max(15, desc.Cost / 2);
				outCands.push_back(desc);
			};

			if (queueId == 0u)
			{
				for (auto const pType : BuildingTypeClass::Array)
					considerType(pType);
			}
			else if (queueId == 1u)
			{
				for (auto const pType : InfantryTypeClass::Array)
					considerType(pType);
			}
			else if (queueId == 2u)
			{
				for (auto const pType : UnitTypeClass::Array)
				{
					if (pType && !pType->Naval)
						considerType(pType);
				}
			}
			else if (queueId == 3u)
			{
				for (auto const pType : UnitTypeClass::Array)
				{
					if (pType && pType->Naval)
						considerType(pType);
				}
			}
			else if (queueId == 4u)
			{
				for (auto const pType : AircraftTypeClass::Array)
					considerType(pType);
			}

			TruncateQueueCandidates(queueId, outCands, chosenTypeIndex);
		}

		void BuildHumanObsContextConst(const HumanRecorderRuntime& rt,
			std::array<V2HistoryPickEntry, MAX_HISTORY_TOKENS>& histBuf,
			V2ObservationHouseContext& outCtx) noexcept
		{
			outCtx = V2ObservationHouseContext {};
			outCtx.IsHumanRecorded = true;
			outCtx.IsEnemyBuildingKnownFn = HumanPrivateEnemyBldKnownCallback;
			outCtx.VisionUserData = &rt;

			const int32_t now = std::max(0, Unsorted::CurrentFrame);
			int64_t sumRecent = 0;
			int64_t sumPrev = 0;

			for (uint32_t i = 0u; i < rt.PrivateIncomeCount; ++i)
			{
				const int32_t age = now - rt.PrivateIncome[i].Frame;

				if (age < 0 || age > 2000)
					continue;

				if (age <= 1000)
					sumRecent += rt.PrivateIncome[i].Money;
				else
					sumPrev += rt.PrivateIncome[i].Money;
			}

			outCtx.IncomeRatePer1000 = sumRecent > 1000000000LL ? 1000000000 : static_cast<int32_t>(sumRecent);
			outCtx.IncomeFalling = (sumPrev >= 1000 && sumRecent * 100 < sumPrev * 75) ? 1u : 0u;

			const uint8_t count = std::min<uint8_t>(rt.PrivateHistoryCount, MAX_HISTORY_TOKENS);

			for (uint8_t i = 0u; i < count; ++i)
			{
				const uint32_t ringIdx = (rt.PrivateHistoryHead + MAX_HISTORY_TOKENS - 1u - i) & (MAX_HISTORY_TOKENS - 1u);
				histBuf[i] = rt.PrivateHistory[ringIdx];
			}

			outCtx.HistoryNewestFirst = histBuf.data();
			outCtx.HistoryCount = count;
		}

		void PushHumanPrivateHistory(HumanRecorderRuntime& rt, const HouseClass* pHuman,
			uint8_t queueId, const TechnoTypeClass* pType, int16_t typeIndex) noexcept
		{
			const int32_t now = std::max(0, Unsorted::CurrentFrame);
			uint8_t repeats = 1u;

			for (uint8_t i = 0u; i < rt.PrivateHistoryCount && i < MAX_HISTORY_TOKENS; ++i)
			{
				const uint32_t ringIdx = (rt.PrivateHistoryHead + MAX_HISTORY_TOKENS - 1u - i) & (MAX_HISTORY_TOKENS - 1u);

				if (rt.PrivateHistory[ringIdx].QueueOrAction == queueId
					&& rt.PrivateHistory[ringIdx].TypeIndex == typeIndex)
				{
					if (repeats < 255u)
						repeats++;
				}
			}

			V2HistoryPickEntry entry {};
			entry.Frame = static_cast<uint32_t>(now);
			entry.QueueOrAction = queueId;
			entry.IsWaitSave = 0u;
			entry.UnderAttack = (now - rt.PrivateGraph.Intel.LastBaseRaidedFrame) <= 300 ? 1u : 0u;
			entry.LowPower = pHuman->HasLowPower() ? 1u : 0u;
			entry.TargetNodeIdx = INVALID_NODE;
			entry.RepeatCount = repeats;
			entry.LifecycleFlags = static_cast<uint8_t>(1u << 1);
			entry.TypeIndex = typeIndex;
			entry.MoneyAtPick = std::max(0, static_cast<int32_t>(pHuman->Available_Money()));

			if (pType)
			{
				if (pType->WhatAmI() == AbstractType::BuildingType)
				{
					auto const pBld = static_cast<const BuildingTypeClass*>(pType);

					if (pBld->PowerBonus > pBld->PowerDrain)
						entry.RoleOrCategory = 0u;
					else if (pBld->Refinery || pBld->ResourceDestination || pBld->OrePurifier
						|| pBld->FactoryPlant || pBld->ProduceCashAmount > 0)
						entry.RoleOrCategory = 1u;
					else if (pBld->ConstructionYard || pBld->Factory != AbstractType::None || pBld->Helipad)
						entry.RoleOrCategory = 2u;
					else if (pBld->HasSuperWeapon())
						entry.RoleOrCategory = 5u;
					else if (pBld->IsBaseDefense)
						entry.RoleOrCategory = 4u;
					else
						entry.RoleOrCategory = 3u;
				}
				else
				{
					entry.RoleOrCategory = static_cast<uint8_t>(GetCachedRoleId(pType));
				}

				ComputeCompactHistoryTraitsQ10(pType, entry.CompactTraits);
			}
			else
			{
				entry.RoleOrCategory = INVALID_ROLE;
			}

			rt.PrivateHistory[rt.PrivateHistoryHead] = entry;
			rt.PrivateHistoryHead = (rt.PrivateHistoryHead + 1u) & (MAX_HISTORY_TOKENS - 1u);

			if (rt.PrivateHistoryCount < MAX_HISTORY_TOKENS)
				rt.PrivateHistoryCount++;
		}

		// Builds PHSHADOW-compatible TYPE table once on match start (before writer thread spawns)
		std::vector<uint8_t> BuildHumanTypeTableConst() noexcept
		{
			auto copyId = [](char(&dst)[24], const char* pSrc)
			{
				if (!pSrc)
					return;

				std::memcpy(dst, pSrc, strnlen(pSrc, sizeof(dst)));
			};

			std::unordered_map<const WeaponTypeClass*, int16_t> weapons;
			std::unordered_map<const WarheadTypeClass*, int16_t> warheads;

			for (int i = 0; i < WeaponTypeClass::Array.Count; ++i)
				weapons.emplace(WeaponTypeClass::Array.GetItem(i), static_cast<int16_t>(i));

			for (int i = 0; i < WarheadTypeClass::Array.Count; ++i)
				warheads.emplace(WarheadTypeClass::Array.GetItem(i), static_cast<int16_t>(i));

			auto weaponIdx = [&weapons](const WeaponTypeClass* pW) -> int16_t
			{
				if (!pW)
					return -1;

				auto const it = weapons.find(pW);
				return it != weapons.end() ? it->second : static_cast<int16_t>(-1);
			};

			auto makeCommon = [&](const TechnoTypeClass* pType)
			{
				HumanTypeRecord rec {};
				copyId(rec.ID, pType->ID);
				rec.Cost = pType->Cost;
				rec.Strength = pType->Strength;
				rec.TechLevel = pType->TechLevel;
				rec.Speed = pType->Speed;
				rec.Sight = pType->Sight;
				rec.Armor = static_cast<int32_t>(pType->Armor);
				rec.SensorsSight = pType->SensorsSight;
				rec.MovementZone = static_cast<int32_t>(pType->MovementZone);
				rec.SpeedType = static_cast<int32_t>(pType->SpeedType);
				rec.Passengers = pType->Passengers;
				rec.Size = static_cast<int32_t>(pType->Size * 100.0);
				rec.SizeLimit = static_cast<int32_t>(pType->SizeLimit * 100.0);
				rec.Storage = pType->Storage;
				rec.WeaponCount = pType->WeaponCount;
				rec.BuildCat = -1;
				rec.Factory = -1;
				rec.SuperWeapon = -1;
				rec.Flags = (pType->Naval ? 1u << 0 : 0u)
					| (pType->ResourceGatherer ? 1u << 1 : 0u)
					| (pType->ResourceDestination ? 1u << 2 : 0u)
					| (pType->Crusher ? 1u << 3 : 0u)
					| (pType->OmniCrusher ? 1u << 4 : 0u)
					| (pType->Sensors ? 1u << 5 : 0u)
					| (pType->Cloakable ? 1u << 6 : 0u)
					| (pType->Underwater ? 1u << 7 : 0u)
					| (pType->ConsideredAircraft ? 1u << 8 : 0u)
					| (pType->Organic ? 1u << 9 : 0u)
					| (pType->OpenTopped ? 1u << 10 : 0u)
					| (pType->DeployFire ? 1u << 11 : 0u);

				for (int i = 0; i < 2; ++i)
				{
					rec.Weapon[i] = weaponIdx(pType->Weapon[i].WeaponType);
					rec.Weapon[i + 2] = weaponIdx(pType->EliteWeapon[i].WeaponType);
				}

				rec.DeploysInto = static_cast<int16_t>(pType->DeploysInto ? pType->DeploysInto->ArrayIndex : -1);
				rec.UndeploysInto = static_cast<int16_t>(pType->UndeploysInto ? pType->UndeploysInto->ArrayIndex : -1);
				rec.FreeUnit = -1;
				return rec;
			};

			HumanTypeTableHeader hdr {};
			hdr.Version = 1u;
			hdr.Counts[0] = static_cast<uint32_t>(BuildingTypeClass::Array.Count);
			hdr.Counts[1] = static_cast<uint32_t>(InfantryTypeClass::Array.Count);
			hdr.Counts[2] = static_cast<uint32_t>(UnitTypeClass::Array.Count);
			hdr.Counts[3] = static_cast<uint32_t>(AircraftTypeClass::Array.Count);
			hdr.TypeSize = static_cast<uint16_t>(sizeof(HumanTypeRecord));
			hdr.WeaponSize = static_cast<uint16_t>(sizeof(HumanWeaponRecord));
			hdr.WarheadSize = static_cast<uint16_t>(sizeof(HumanWarheadRecord));
			hdr.Weapons = static_cast<uint32_t>(WeaponTypeClass::Array.Count);
			hdr.Warheads = static_cast<uint32_t>(WarheadTypeClass::Array.Count);

			std::vector<uint8_t> table;
			AppendBytes(table, hdr);

			for (auto const pType : BuildingTypeClass::Array)
			{
				auto rec = makeCommon(pType);
				rec.BuildCat = static_cast<int32_t>(pType->BuildCat);
				rec.Factory = static_cast<int32_t>(pType->Factory);
				rec.PowerBonus = pType->PowerBonus;
				rec.PowerDrain = pType->PowerDrain;
				rec.NumberOfDocks = pType->NumberOfDocks;
				rec.ProduceCashAmount = pType->ProduceCashAmount;
				rec.SuperWeapon = pType->SuperWeapon;
				rec.FreeUnit = static_cast<int16_t>(pType->FreeUnit ? pType->FreeUnit->ArrayIndex : -1);
				rec.Flags |= (pType->Powered ? 1u << 18 : 0u)
					| (pType->Refinery ? 1u << 19 : 0u)
					| (pType->Radar ? 1u << 20 : 0u)
					| (pType->Helipad ? 1u << 21 : 0u)
					| (pType->UnitRepair ? 1u << 22 : 0u)
					| (pType->ConstructionYard ? 1u << 23 : 0u)
					| (pType->IsBaseDefense ? 1u << 24 : 0u)
					| (pType->Capturable ? 1u << 25 : 0u)
					| (pType->CanBeOccupied ? 1u << 26 : 0u);
				AppendBytes(table, rec);
			}

			for (auto const pType : InfantryTypeClass::Array)
			{
				auto rec = makeCommon(pType);
				rec.Flags |= (pType->Engineer ? 1u << 13 : 0u)
					| (pType->Infiltrate ? 1u << 14 : 0u)
					| (pType->Assaulter ? 1u << 15 : 0u)
					| (pType->Occupier ? 1u << 16 : 0u)
					| (pType->C4 ? 1u << 17 : 0u);
				AppendBytes(table, rec);
			}

			for (auto const pType : UnitTypeClass::Array)
			{
				auto rec = makeCommon(pType);
				rec.Flags |= pType->Harvester ? 1u << 12 : 0u;
				AppendBytes(table, rec);
			}

			for (auto const pType : AircraftTypeClass::Array)
				AppendBytes(table, makeCommon(pType));

			for (auto const pW : WeaponTypeClass::Array)
			{
				HumanWeaponRecord rec {};
				copyId(rec.ID, pW->ID);
				rec.Damage = pW->Damage;
				rec.AmbientDamage = pW->AmbientDamage;
				rec.Burst = pW->Burst;
				rec.Rof = pW->ROF;
				rec.Range = pW->Range;
				rec.MinimumRange = pW->MinimumRange;
				rec.Speed = pW->Speed;
				auto const it = warheads.find(pW->Warhead);
				rec.Warhead = (pW->Warhead && it != warheads.end()) ? it->second : static_cast<int16_t>(-1);

				if (auto const pProj = pW->Projectile)
				{
					rec.ProjectileRot = pProj->ROT;
					rec.Flags = (pProj->AA ? 1u << 0 : 0u)
						| (pProj->AG ? 1u << 1 : 0u)
						| (pProj->Inviso ? 1u << 2 : 0u);
				}

				AppendBytes(table, rec);
			}

			for (auto const pWh : WarheadTypeClass::Array)
			{
				HumanWarheadRecord rec {};
				copyId(rec.ID, pWh->ID);

				for (size_t i = 0u; i < std::size(rec.Verses); ++i)
					rec.Verses[i] = static_cast<float>(pWh->Verses[i]);

				rec.CellSpread = pWh->CellSpread;
				rec.PercentAtMax = pWh->PercentAtMax;
				rec.Flags = (pWh->Wall ? 1u << 0 : 0u)
					| (pWh->AffectsAllies ? 1u << 1 : 0u)
					| (pWh->EMEffect ? 1u << 2 : 0u)
					| (pWh->MindControl ? 1u << 3 : 0u);
				AppendBytes(table, rec);
			}

			return table;
		}

		void ObserveHumanTacticalMacroConst(HumanRecorderRuntime& rt, const HouseClass* pHuman) noexcept
		{
			if (!pHuman || rt.PrivateGraph.NodeCount == 0u)
				return;

			const int32_t now = std::max(0, Unsorted::CurrentFrame);

			if (now - rt.LastTacticalSampleFrame < 45)
				return;

			rt.LastTacticalSampleFrame = now;
			UpdateHumanPrivateVisionConst(rt, pHuman);
			RebuildHumanPrivateGraphAndForceConst(rt, pHuman);

			const uint8_t nodeCount = std::min<uint8_t>(rt.PrivateGraph.NodeCount, MAX_SPATIAL_NODES);

			struct NodeShiftGroup
			{
				uint8_t UnitCount { 0u };
				uint16_t RoleMask { 0u };
				int32_t Value { 0 };
				int64_t SumSrcX { 0 };
				int64_t SumSrcY { 0 };
				int64_t SumDstX { 0 };
				int64_t SumDstY { 0 };
				int32_t AttackVotes { 0 };
				int32_t AirVotes { 0 };
				int32_t NavalVotes { 0 };
				int32_t SpecOpsVotes { 0 };
			};

			std::array<NodeShiftGroup, MAX_SPATIAL_NODES> groups {};

			for (auto const pFoot : FootClass::Array)
			{
				if (!pFoot || !pFoot->IsAlive || pFoot->InLimbo || pFoot->Owner != pHuman)
					continue;

				auto const pType = pFoot->GetTechnoType();

				if (!pType)
					continue;

				const V2RoleId role = GetCachedRoleId(pType);
				const uint8_t rIdx = static_cast<uint8_t>(role);

				if (rIdx >= static_cast<uint8_t>(V2RoleId::TransportCarryall))
					continue;

				CellStruct dstCell = CellStruct::Empty;
				bool isAttack = false;

				if (pFoot->Target)
				{
					dstCell = CellClass::Coord2Cell(pFoot->Target->GetCoords());
					isAttack = true;
				}
				else if (pFoot->MegaDestination)
				{
					dstCell = CellClass::Coord2Cell(pFoot->MegaDestination->GetCoords());
					isAttack = true;
				}
				else if (pFoot->Destination)
				{
					dstCell = CellClass::Coord2Cell(pFoot->Destination->GetCoords());
				}
				else
				{
					continue;
				}

				const uint8_t dstNode = FindNearestSpatialNode(rt.PrivateGraph, dstCell, 400);

				if (dstNode >= nodeCount)
					continue;

				auto const prevIt = rt.PrevUnitNode.find(pFoot->UniqueID);
				const uint8_t prevNode = prevIt != rt.PrevUnitNode.end() ? prevIt->second : INVALID_NODE;
				rt.PrevUnitNode[pFoot->UniqueID] = dstNode;

				if (prevNode == dstNode)
					continue;

				auto& g = groups[dstNode];

				if (g.UnitCount < 255u)
					g.UnitCount++;

				g.RoleMask |= static_cast<uint16_t>(1u << rIdx);
				g.Value += std::max(0, pType->Cost);

				const CellStruct srcCell = pFoot->GetMapCoords();
				g.SumSrcX += srcCell.X;
				g.SumSrcY += srcCell.Y;
				g.SumDstX += dstCell.X;
				g.SumDstY += dstCell.Y;

				if (isAttack)
					g.AttackVotes++;

				if (role == V2RoleId::AirStrike || role == V2RoleId::AirInterceptor)
					g.AirVotes++;
				else if (role == V2RoleId::NavalSurface || role == V2RoleId::NavalSiege || role == V2RoleId::SubASW)
					g.NavalVotes++;
				else if (role == V2RoleId::SpecOpsEngSpy)
					g.SpecOpsVotes++;
			}

			// Emit the strongest coherent squad shift (>= 2 combat units) as compact 48-byte HACT
			uint8_t bestNode = INVALID_NODE;
			int32_t bestVal = 0;

			for (uint8_t n = 0u; n < nodeCount; ++n)
			{
				if (groups[n].UnitCount >= 2u && groups[n].Value > bestVal)
				{
					bestVal = groups[n].Value;
					bestNode = n;
				}
			}

			if (bestNode >= nodeCount)
				return;

			const auto& g = groups[bestNode];
			const auto& meta = rt.PrivateGraph.NodeMeta[bestNode];
			const auto& st = rt.PrivateGraph.NodeStats[bestNode];

			V2PrimitiveId prim = V2PrimitiveId::AttackZone;

			if (g.AirVotes * 2 >= static_cast<int32_t>(g.UnitCount))
				prim = V2PrimitiveId::AirStrikeZone;
			else if (g.NavalVotes * 2 >= static_cast<int32_t>(g.UnitCount))
				prim = V2PrimitiveId::NavalStrikeZone;
			else if (g.SpecOpsVotes * 2 >= static_cast<int32_t>(g.UnitCount))
				prim = V2PrimitiveId::SpecOpsZone;
			else if (bestNode == 0u || (meta.AnchorFlags & AnchorOwnBase) != 0u)
				prim = (st.EnemyGroundArmyVal > 0 || st.OwnUnderAttackUrgency > 0)
					? V2PrimitiveId::DefendOrInterceptZone
					: V2PrimitiveId::RetreatAndRegroup;
			else if ((meta.AnchorFlags & AnchorUnscoutedSt) != 0u && st.VisionStateQ10 == 0)
				prim = V2PrimitiveId::ScoutZone;
			else if ((meta.AnchorFlags & AnchorOreField) != 0u && st.EnemyEcoVal > 0)
				prim = V2PrimitiveId::HarassEcoZone;

			const int32_t totalCombat = std::max(1, rt.PrivateForce.TotalCombatUnits);
			const int32_t fracPct = static_cast<int32_t>(RoundDivide64(static_cast<int64_t>(g.UnitCount) * 100, totalCombat));
			uint8_t forceFrac = 0u;

			if (fracPct >= 85)
				forceFrac = 3u;
			else if (fracPct >= 60)
				forceFrac = 2u;
			else if (fracPct >= 35)
				forceFrac = 1u;

			HumanRecTacticalAction act {};
			act.Frame = static_cast<uint32_t>(now);
			act.HouseIndex = static_cast<uint8_t>(std::clamp(pHuman->ArrayIndex, 0, 255));
			act.InferredPrimitiveId = static_cast<uint8_t>(prim);
			act.TargetNodeId = bestNode;
			act.ForceFrac = forceFrac;
			act.RoleMask = g.RoleMask;
			act.Posture = g.AttackVotes * 2 >= static_cast<int32_t>(g.UnitCount)
				? static_cast<uint8_t>(V2Posture::Aggressive)
				: static_cast<uint8_t>(V2Posture::Standard);
			act.UnitCount = g.UnitCount;
			act.CommittedValue = g.Value;
			act.TargetCellX = static_cast<int16_t>(RoundDivide64(g.SumDstX, g.UnitCount));
			act.TargetCellY = static_cast<int16_t>(RoundDivide64(g.SumDstY, g.UnitCount));
			act.SourceCellX = static_cast<int16_t>(RoundDivide64(g.SumSrcX, g.UnitCount));
			act.SourceCellY = static_cast<int16_t>(RoundDivide64(g.SumSrcY, g.UnitCount));

			if (rt.Ring.TryPush(KindHACT, &act, sizeof(act)))
				rt.TotalTacticalActions++;
		}

		// Background disk writer thread (THREAD_PRIORITY_BELOW_NORMAL)
		unsigned __stdcall HumanRecorderWriterThreadProc(void* pParam) noexcept
		{
			auto const pRt = static_cast<HumanRecorderRuntime*>(pParam);

			if (!pRt)
				return 0u;

			HANDLE hFile = CreateFileA(pRt->RecFilePath.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
				nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);

			if (hFile == INVALID_HANDLE_VALUE)
			{
				pRt->WriteError.store(1u, std::memory_order_release);
				return 1u;
			}

			std::vector<uint8_t> stage;
			stage.reserve(HumanStagingBytes);

			uint32_t chunkSeq = 0u;
			uint64_t bytesWrittenTotal = 0ULL;
			bool ioError = false;
			bool tailWritten = false;
			HumanRecTail finalTail {};

			auto flushStage = [&]() -> bool
			{
				if (stage.empty())
					return true;

				DWORD written = 0u;
				const BOOL ok = WriteFile(hFile, stage.data(), static_cast<DWORD>(stage.size()), &written, nullptr);

				if (!ok || written != static_cast<DWORD>(stage.size()))
				{
					ioError = true;
					pRt->WriteError.store(1u, std::memory_order_release);
					return false;
				}

				bytesWrittenTotal += written;
				stage.clear();
				return true;
			};

			auto writeChunk = [&](uint32_t kindFourCC, const void* payload, uint32_t payloadLen, bool isTail) -> bool
			{
				if (ioError)
					return false;

				const uint64_t chunkTotal = static_cast<uint64_t>(sizeof(HumanRecChunkHeader)) + payloadLen;
				const uint64_t projected = bytesWrittenTotal + stage.size() + chunkTotal;

				if (!isTail && projected + HumanTailReserveBytes > HumanMaxFileBytes)
				{
					pRt->Ring.Dropped.fetch_add(1u, std::memory_order_relaxed);
					return true;
				}

				if (isTail && projected > HumanMaxFileBytes)
					return false;

				HumanRecChunkHeader hdr {};
				std::memcpy(hdr.Kind, &kindFourCC, 4u);
				hdr.Length = payloadLen;
				hdr.Sequence = chunkSeq;
				uint32_t crc = UpdateHumanCrcRaw(0xFFFFFFFFu, &hdr, offsetof(HumanRecChunkHeader, Crc32));

				if (payloadLen > 0u && payload)
					crc = UpdateHumanCrcRaw(crc, payload, payloadLen);

				hdr.Crc32 = crc ^ 0xFFFFFFFFu;

				if (stage.size() + chunkTotal > HumanStagingBytes)
				{
					if (!flushStage())
						return false;
				}

				if (chunkTotal > HumanStagingBytes)
				{
					DWORD wHdr = 0u;
					DWORD wPay = 0u;
					const BOOL ok1 = WriteFile(hFile, &hdr, sizeof(hdr), &wHdr, nullptr) && wHdr == sizeof(hdr);
					const BOOL ok2 = (payloadLen == 0u)
						|| (WriteFile(hFile, payload, payloadLen, &wPay, nullptr) && wPay == payloadLen);

					if (!ok1 || !ok2)
					{
						ioError = true;
						pRt->WriteError.store(1u, std::memory_order_release);
						return false;
					}

					bytesWrittenTotal += chunkTotal;
				}
				else
				{
					auto const pHdrBytes = reinterpret_cast<const uint8_t*>(&hdr);
					stage.insert(stage.end(), pHdrBytes, pHdrBytes + sizeof(hdr));

					if (payloadLen > 0u && payload)
					{
						auto const pPayBytes = static_cast<const uint8_t*>(payload);
						stage.insert(stage.end(), pPayBytes, pPayBytes + payloadLen);
					}
				}

				chunkSeq++;
				return true;
			};

			// Write initial HEAD and TYPE chunks immediately before draining SPSC ring
			writeChunk(KindHEAD, &pRt->InitialHead, sizeof(HumanRecHead), false);
			writeChunk(KindTYPE, pRt->InitialTypeTable.data(),
				static_cast<uint32_t>(pRt->InitialTypeTable.size()), false);

			auto drainRadarRing = [&]()
			{
				for (;;)
				{
					const uint32_t rr = pRt->RadarRing.ReadIdx.load(std::memory_order_relaxed);
					const uint32_t rw = pRt->RadarRing.WriteIdx.load(std::memory_order_acquire);

					if (rr == rw)
						break;

					const HumanRadarSlot& rSlot = pRt->RadarRing.Slots[rr & HumanRadarSpscRing::Mask];

					if (bytesWrittenTotal + stage.size() + sizeof(HumanRecChunkHeader) + rSlot.PayloadBytes
						<= HumanRadarSoftLimitBytes)
					{
						writeChunk(KindVRAD, rSlot.Data, rSlot.PayloadBytes, false);
					}

					pRt->RadarRing.ReadIdx.store(rr + 1u, std::memory_order_release);
				}
			};

			for (;;)
			{
				bool drainedAny = false;

				if (pRt->RadarRing.ReadIdx.load(std::memory_order_relaxed)
					!= pRt->RadarRing.WriteIdx.load(std::memory_order_acquire))
				{
					drainedAny = true;
					drainRadarRing();
				}

				for (;;)
				{
					const uint32_t r = pRt->Ring.ReadIdx.load(std::memory_order_relaxed);
					const uint32_t w = pRt->Ring.WriteIdx.load(std::memory_order_acquire);

					if (r == w)
						break;

					drainedAny = true;
					const HumanRecSlot& slot = pRt->Ring.Slots[r & HumanRecSpscRing::Mask];

					if (slot.ChunkKind == KindTAIL && slot.PayloadBytes == sizeof(HumanRecTail))
					{
						drainRadarRing();
						std::memcpy(&finalTail, slot.Data, sizeof(HumanRecTail));
						finalTail.DroppedSlots = pRt->Ring.Dropped.load(std::memory_order_relaxed);
						finalTail.ChunksBefore = chunkSeq;
						finalTail.BytesBefore = bytesWrittenTotal + stage.size();
						finalTail.NothingLost = (finalTail.DroppedSlots == 0u && !ioError) ? 1u : 0u;
						writeChunk(KindTAIL, &finalTail, sizeof(HumanRecTail), true);
						tailWritten = true;
					}
					else
					{
						writeChunk(slot.ChunkKind, slot.Data, slot.PayloadBytes, false);
					}

					pRt->Ring.ReadIdx.store(r + 1u, std::memory_order_release);
				}

				if (pRt->Ring.StopFlag.load(std::memory_order_acquire) != 0u)
				{
					// One final check in case producer pushed right before StopFlag
					if (pRt->Ring.ReadIdx.load(std::memory_order_relaxed)
						== pRt->Ring.WriteIdx.load(std::memory_order_acquire)
						&& pRt->RadarRing.ReadIdx.load(std::memory_order_relaxed)
						== pRt->RadarRing.WriteIdx.load(std::memory_order_acquire))
					{
						break;
					}

					continue;
				}

				if (!drainedAny)
				{
					flushStage();
					pRt->Ring.Sleeping.store(1u, std::memory_order_release);

					// Re-check WriteIdx after setting Sleeping=1 to close lost-wakeup race
					if (pRt->Ring.ReadIdx.load(std::memory_order_relaxed)
						== pRt->Ring.WriteIdx.load(std::memory_order_acquire)
						&& pRt->RadarRing.ReadIdx.load(std::memory_order_relaxed)
						== pRt->RadarRing.WriteIdx.load(std::memory_order_acquire)
						&& pRt->Ring.StopFlag.load(std::memory_order_acquire) == 0u)
					{
						if (pRt->Ring.WakeEvent)
							WaitForSingleObject(pRt->Ring.WakeEvent, 250u);
					}

					pRt->Ring.Sleeping.store(0u, std::memory_order_relaxed);
				}
			}

			flushStage();
			CloseHandle(hFile);

			// Atomically emit sidecar JSON ONLY on clean non-save-loaded completion
			if (tailWritten && !ioError && pRt->AbortNoSidecar.load(std::memory_order_acquire) == 0u)
			{
				char mapNameBuf[65] {};
				std::memcpy(mapNameBuf, pRt->InitialHead.MapName, 64u);
				mapNameBuf[64] = '\0';

				// Sanitize quotes/backslashes inside mapName for valid JSON
				std::string mapJson;
				mapJson.reserve(64u);

				for (char ch : std::string(mapNameBuf))
				{
					if (ch == '\\' || ch == '"')
						mapJson.push_back('_');
					else if (static_cast<unsigned char>(ch) >= 32u)
						mapJson.push_back(ch);
				}

				char jsonBuf[1024] {};
				const int jsonLen = std::snprintf(jsonBuf, sizeof(jsonBuf),
					"{\n"
					"  \"token\": \"%.32s\",\n"
					"  \"outcome\": %u,\n"
					"  \"loaded_from_save\": false,\n"
					"  \"total_picks\": %u,\n"
					"  \"total_tactical_actions\": %u,\n"
					"  \"dropped_slots\": %u,\n"
					"  \"nothing_lost\": %s,\n"
					"  \"end_frame\": %u,\n"
					"  \"map_name\": \"%s\",\n"
					"  \"human_side\": %u,\n"
					"  \"human_country\": %d,\n"
					"  \"rules_signature\": \"%016llx\",\n"
					"  \"feature_schema_hash\": \"%016llx\",\n"
					"  \"type_table_hash\": \"%016llx\",\n"
					"  \"complete\": true\n"
					"}\n",
					pRt->Token.c_str(),
					static_cast<unsigned int>(finalTail.MatchOutcome),
					finalTail.TotalPicks,
					finalTail.TotalTacticalActions,
					finalTail.DroppedSlots,
					finalTail.NothingLost ? "true" : "false",
					finalTail.EndFrame,
					mapJson.c_str(),
					static_cast<unsigned int>(pRt->InitialHead.HumanSideIndex),
					static_cast<int>(pRt->InitialHead.HumanCountryIndex),
					static_cast<unsigned long long>(pRt->InitialHead.RulesSignature),
					static_cast<unsigned long long>(pRt->InitialHead.FeatureSchemaHash),
					static_cast<unsigned long long>(pRt->InitialHead.TypeTableHash));

				if (jsonLen > 0)
				{
					HANDLE hJson = CreateFileA(pRt->JsonTmpPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
						nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);

					if (hJson != INVALID_HANDLE_VALUE)
					{
						DWORD wJson = 0u;
						const BOOL ok = WriteFile(hJson, jsonBuf, static_cast<DWORD>(jsonLen), &wJson, nullptr)
							&& wJson == static_cast<DWORD>(jsonLen);
						CloseHandle(hJson);

						if (ok)
							MoveFileExA(pRt->JsonTmpPath.c_str(), pRt->JsonFinalPath.c_str(), MOVEFILE_REPLACE_EXISTING);
					}
				}
			}

			return 0u;
		}
	}

	void StartHumanRecorder() noexcept
	{
		StopHumanRecorder(0u);

		// Opt-in only: instant exit with zero allocations when env var is absent
		char enableBuf[8] {};
		const DWORD enableLen = GetEnvironmentVariableA("PHOBOS_V2_RECORD_HUMAN", enableBuf, sizeof(enableBuf));

		if (enableLen != 1u || enableBuf[0] != '1')
			return;

		// Optional Teacher V1 distillation mode (strictly opt-in via PHOBOS_V2_RECORD_TEACHER_V1=1)
		char teacherBuf[8] {};
		const DWORD teacherLen = GetEnvironmentVariableA("PHOBOS_V2_RECORD_TEACHER_V1", teacherBuf, sizeof(teacherBuf));
		const bool teacherV1Mode = (teacherLen == 1u && teacherBuf[0] == '1');

		char skipVradBuf[8] {};
		const DWORD skipVradLen = GetEnvironmentVariableA("PHOBOS_V2_SKIP_VRAD", skipVradBuf, sizeof(skipVradBuf));
		const bool skipVrad = (skipVradLen == 1u && skipVradBuf[0] == '1');

		// Hard safety guards: refuse campaign, saved games, and (for human mode) observers / multi-human matches
		if (SessionClass::IsCampaign() || g_LoadedFromSaveFlag || (!teacherV1Mode && Game::ObserverMode))
			return;

		const HouseClass* pHuman = nullptr;

		if (teacherV1Mode)
		{
			for (auto const pHouse : HouseClass::Array)
			{
				if (!pHouse || pHouse->Defeated || pHouse->IsNeutral() || pHouse->IsObserver() || pHouse->IsInitiallyObserver())
					continue;

				if (GetHouseSideKind(pHouse) == V2SideKind::FrozenV1Sparring)
				{
					pHuman = pHouse;
					break;
				}
			}

			if (!pHuman)
				return;
		}
		else
		{
			pHuman = HouseClass::CurrentPlayer;

			if (!pHuman || pHuman->Defeated || pHuman->IsObserver() || pHuman->IsInitiallyObserver()
				|| !pHuman->IsControlledByHuman())
			{
				return;
			}

			int32_t humanCount = 0;

			for (auto const pHouse : HouseClass::Array)
			{
				if (!pHouse || pHouse->IsNeutral() || pHouse->IsObserver() || pHouse->IsInitiallyObserver())
					continue;

				if (pHouse->IsControlledByHuman())
					humanCount++;
			}

			if (humanCount != 1)
				return;
		}

		char tokenBuf[64] {};
		const DWORD tokenLen = GetEnvironmentVariableA("PHOBOS_V2_RECORD_TOKEN", tokenBuf, sizeof(tokenBuf));
		std::string resolvedToken;

		if (teacherV1Mode && tokenLen == 4u && std::strncmp(tokenBuf, "auto", 4u) == 0)
		{
			char autoTok[40] {};
			const uint32_t p1 = static_cast<uint32_t>(GetCurrentProcessId());
			const uint32_t p2 = static_cast<uint32_t>(Game::Seed);
			const uint32_t p3 = static_cast<uint32_t>(GetTickCount());
			const uint32_t p4 = static_cast<uint32_t>((pHuman->ArrayIndex & 0xFF) | (static_cast<int>(GetControlSnapshot().MatchId) << 8));
			std::snprintf(autoTok, sizeof(autoTok), "%08x%08x%08x%08x", p1, p2, p3, p4);
			resolvedToken.assign(autoTok, 32u);
		}
		else if (tokenLen == 32u && IsLowerHexToken32(tokenBuf))
		{
			resolvedToken.assign(tokenBuf, 32u);
		}
		else
		{
			return;
		}

		char dirBuf[260] {};
		const DWORD dirLen = GetEnvironmentVariableA("PHOBOS_V2_RECORD_DIR", dirBuf, sizeof(dirBuf));

		if (dirLen == 0u || dirLen >= sizeof(dirBuf) || !IsSafeOutputDir(dirBuf))
			return;

		CreateDirectoryA(dirBuf, nullptr);

		auto rt = std::make_unique<HumanRecorderRuntime>();
		rt->TeacherMode = teacherV1Mode;
		rt->SkipVrad = skipVrad;
		rt->Token = resolvedToken;
		rt->OutputDir.assign(dirBuf);

		while (!rt->OutputDir.empty() && (rt->OutputDir.back() == '\\' || rt->OutputDir.back() == '/'))
			rt->OutputDir.pop_back();

		rt->RecFilePath = rt->OutputDir + "\\human_v2_" + rt->Token + ".phv2rec";
		rt->JsonTmpPath = rt->OutputDir + "\\human_v2_" + rt->Token + ".json.tmp";
		rt->JsonFinalPath = rt->OutputDir + "\\human_v2_" + rt->Token + ".json";
		rt->HumanHouseIndex = pHuman->ArrayIndex;

		rt->PrivateExplored.assign(HumanVisionCells, 0u);
		rt->PrivateCurrentSight.assign(HumanVisionCells, 0u);
		rt->PrivateBlockSeenFrames.fill(-1);
		InitHumanPrivateOreBaseline(*rt);

		for (auto const pBld : pHuman->Buildings)
		{
			if (pBld)
				rt->SeenPlacedBuildingUIDs.insert(pBld->UniqueID);
		}

		// Build TYPE table and HEAD once before spawning background writer
		rt->InitialTypeTable = BuildHumanTypeTableConst();

		HumanRecHead head {};
		std::memcpy(head.Magic, "PHV2REC\0", 8u);
		head.Version = 1u;
		head.HeadSize = static_cast<uint16_t>(sizeof(HumanRecHead));
		head.ObsPacketSize = static_cast<uint16_t>(sizeof(Phv2ObservationPacket));
		head.PickHeaderSize = static_cast<uint16_t>(sizeof(HumanRecPickHeader));
		head.CandEntrySize = static_cast<uint16_t>(sizeof(HumanRecCandidate));
		head.ActionRecordSize = static_cast<uint16_t>(sizeof(HumanRecTacticalAction));
		head.TailSize = static_cast<uint16_t>(sizeof(HumanRecTail));
		head.MaxCandidates = MAX_CANDIDATES;
		head.FeatureSchemaHash = GetFeatureSchemaHash();
		head.RulesSignature = GetRulesSignature();
		head.TypeTableHash = ComputeFnv1a64(rt->InitialTypeTable.data(), rt->InitialTypeTable.size());
		std::memcpy(head.Token, rt->Token.data(), 32u);

#ifdef STR_GIT_COMMIT
		{
			const char* pCommit = STR_GIT_COMMIT;
			std::memcpy(head.Commit, pCommit, strnlen(pCommit, sizeof(head.Commit)));
		}
#endif
		head.DirtyGit = STR_GIT_DIRTY[0] != '\0' ? 1u : 0u;

		if (ScenarioClass::Instance)
			std::memcpy(head.MapName, ScenarioClass::Instance->FileName, strnlen(ScenarioClass::Instance->FileName, sizeof(head.MapName)));

		head.Seed = static_cast<uint32_t>(Game::Seed);
		head.MatchStartFrame = static_cast<uint32_t>(std::max(0, Unsorted::CurrentFrame));
		head.HumanHouseIndex = static_cast<uint8_t>(std::clamp(pHuman->ArrayIndex, 0, 255));
		head.HumanSideIndex = static_cast<uint8_t>(std::clamp(pHuman->SideIndex, 0, 255));
		head.HumanCountryIndex = static_cast<int16_t>(pHuman->Type ? pHuman->Type->ArrayIndex2 : -1);
		head.HouseCount = static_cast<uint8_t>(std::clamp(HouseClass::Array.Count, 0, 255));
		head.FogOfWar = IsFogOfWarMatchV2() ? 1u : 0u;
		head.GameMode = SessionClass::IsSkirmish() ? 0u : (SessionClass::Instance.GameMode == GameMode::LAN ? 1u : 3u);
		head.LoadedFromSave = 0u;
		rt->InitialHead = head;

		if (!rt->Ring.Init())
			return;

		rt->RadarRing.Init();

		unsigned threadId = 0u;
		const uintptr_t hThread = _beginthreadex(nullptr, 0u, &HumanRecorderWriterThreadProc, rt.get(), 0u, &threadId);

		if (hThread == 0u)
		{
			rt->RadarRing.Destroy();
			rt->Ring.Destroy();
			return;
		}

		rt->WriterThread = reinterpret_cast<HANDLE>(hThread);
		SetThreadPriority(rt->WriterThread, THREAD_PRIORITY_BELOW_NORMAL);
		rt->Active = true;
		g_HumanRec = std::move(rt);
	}

	void StopHumanRecorder(uint8_t matchOutcome) noexcept
	{
		if (!g_HumanRec)
			return;

		auto& rt = *g_HumanRec;
		rt.Active = false;

		if (!rt.AbortedForSave)
		{
			uint32_t humanFinalNet = 0u;
			uint32_t bestEnemyNet = 0u;

			if (auto const pHuman = GetRecordedHumanHouse(rt))
			{
				humanFinalNet = static_cast<uint32_t>(std::max(0, rt.PrivateForce.TotalNetWorth
					+ static_cast<int32_t>(pHuman->Available_Money())));

				for (auto const pOther : HouseClass::Array)
				{
					if (!pOther || pOther == pHuman || pOther->Defeated || pOther->IsNeutral()
						|| pOther->IsObserver() || pHuman->IsAlliedWith(pOther))
					{
						continue;
					}

					int32_t net = std::max(0, static_cast<int32_t>(pOther->Available_Money()));

					for (auto const pBld : pOther->Buildings)
					{
						if (pBld && pBld->IsAlive && !pBld->InLimbo && pBld->Type)
							net += std::max(0, pBld->Type->Cost);
					}

					if (static_cast<uint32_t>(net) > bestEnemyNet)
						bestEnemyNet = static_cast<uint32_t>(net);
				}
			}

			HumanRecTail tail {};
			tail.EndFrame = static_cast<uint32_t>(std::max(0, Unsorted::CurrentFrame));
			tail.MatchOutcome = matchOutcome;
			tail.TotalPicks = rt.TotalPicks;

			for (size_t q = 0u; q < NUM_PROD_QUEUES; ++q)
				tail.TotalPicksByQueue[q] = rt.TotalPicksByQueue[q];

			tail.TotalTacticalActions = rt.TotalTacticalActions;
			tail.HumanKilledValue = rt.HumanKilledValue;
			tail.HumanLostValue = rt.HumanLostValue;
			tail.HumanFinalNetWorth = humanFinalNet;
			tail.BestEnemyFinalNetWorth = bestEnemyNet;

			if (!rt.SkipVrad && BuildHumanReplayRadarJson(rt.ScratchRadarJson)
				&& rt.ScratchRadarJson.size() <= HumanRadarSlot::MaxPayloadBytes)
			{
				rt.RadarRing.TryPush(rt.ScratchRadarJson.data(),
					static_cast<uint32_t>(rt.ScratchRadarJson.size()),
					rt.Ring.WakeEvent, rt.Ring.Sleeping);
			}

			rt.Ring.TryPush(KindTAIL, &tail, sizeof(tail));
		}
		else
		{
			rt.AbortNoSidecar.store(1u, std::memory_order_release);
		}

		rt.Ring.StopFlag.store(1u, std::memory_order_release);

		if (rt.Ring.WakeEvent)
			SetEvent(rt.Ring.WakeEvent);

		if (rt.WriterThread)
		{
			WaitForSingleObject(rt.WriterThread, 1500u);
			CloseHandle(rt.WriterThread);
			rt.WriterThread = nullptr;
		}

		rt.RadarRing.Destroy();
		rt.Ring.Destroy();
		g_HumanRec.reset();
	}

	void StopHumanRecorderWithWinner(int winnerHouseIdx) noexcept
	{
		if (!g_HumanRec)
			return;

		const uint8_t outcome = (winnerHouseIdx < 0)
			? 3u
			: ((winnerHouseIdx == g_HumanRec->HumanHouseIndex) ? 1u : 2u);
		StopHumanRecorder(outcome);
	}

	void OnHumanRecorderSavedGameLoaded() noexcept
	{
		g_LoadedFromSaveFlag = true;

		if (g_HumanRec)
		{
			g_HumanRec->AbortedForSave = true;
			StopHumanRecorder(0u);
		}
	}

	void OnHumanRecorderMapReshroud(const HouseClass* pHouse) noexcept
	{
		if (!g_HumanRec || !g_HumanRec->Active)
			return;

		if (!pHouse || pHouse->ArrayIndex == g_HumanRec->HumanHouseIndex)
			g_HumanRec->PendingReshroud = true;
	}

	void OnHumanRecorderRevealWarhead(const HouseClass* pHouse, const CoordStruct& coords, int radius) noexcept
	{
		if (!g_HumanRec || !g_HumanRec->Active || radius <= 0)
			return;

		if (!pHouse || pHouse->ArrayIndex != g_HumanRec->HumanHouseIndex)
			return;

		const CellStruct cell = CellClass::Coord2Cell(coords);
		const int32_t clampedR = std::clamp(radius, 1, 24);

		ForEachHumanRowSpan(cell, clampedR, [](size_t first, size_t last)
		{
			std::memset(g_HumanRec->PrivateExplored.data() + first, 1, last - first + 1u);
		});
	}

	void OnHumanRecorderHarvestIncome(const HouseClass* pHouse, int money) noexcept
	{
		if (!g_HumanRec || !g_HumanRec->Active || !pHouse || money <= 0)
			return;

		if (pHouse->ArrayIndex != g_HumanRec->HumanHouseIndex)
			return;

		auto& rt = *g_HumanRec;
		rt.PrivateIncome[rt.PrivateIncomeHead] = PrivateIncomeSample { Unsorted::CurrentFrame, money };
		rt.PrivateIncomeHead = (rt.PrivateIncomeHead + 1u) & 63u;

		if (rt.PrivateIncomeCount < 64u)
			rt.PrivateIncomeCount++;
	}

	void OnHumanRecorderTechnoDestroyed(const TechnoClass* pVictim, const TechnoClass* pKiller) noexcept
	{
		if (!g_HumanRec || !g_HumanRec->Active || !pVictim)
			return;

		auto& rt = *g_HumanRec;
		auto const pHuman = GetRecordedHumanHouse(rt);

		if (!pHuman)
			return;

		auto const pType = pVictim->GetTechnoType();
		const int32_t cost = pType ? std::max(0, pType->Cost) : 0;

		if (pVictim->Owner == pHuman)
		{
			rt.HumanLostValue += static_cast<uint32_t>(cost);

			if (pVictim->WhatAmI() == AbstractType::Building)
			{
				rt.PrivateGraph.Intel.LastBaseRaidedFrame = Unsorted::CurrentFrame;
				NeuralTacticalEvent ev {};
				ev.Frame = static_cast<uint32_t>(std::max(0, Unsorted::CurrentFrame));
				ev.EventKind = static_cast<uint8_t>(NeuralTacticalEventKind::BaseRaided);
				ev.NodeIndex = FindNearestSpatialNode(rt.PrivateGraph, pVictim->GetMapCoords(), 400);
				ev.TargetOwner = (pKiller && pKiller->Owner) ? static_cast<int8_t>(std::clamp(pKiller->Owner->ArrayIndex, -1, 31)) : -1;
				ev.PrimaryRole = INVALID_ROLE;
				ev.ValueLost = cost;
				ev.OutcomeFlags = OutcomeEnemyInitiated | OutcomeFailed;

				rt.PrivateEvents.Entries[rt.PrivateEvents.Head] = ev;
				rt.PrivateEvents.EventCells[rt.PrivateEvents.Head] = pVictim->GetMapCoords();
				rt.PrivateEvents.Head = (rt.PrivateEvents.Head + 1u) & (NeuralTacticalEventRing::Capacity - 1u);

				if (rt.PrivateEvents.Count < NeuralTacticalEventRing::Capacity)
					rt.PrivateEvents.Count++;
			}
		}
		else if (pKiller && pKiller->Owner == pHuman && pVictim->Owner && !pHuman->IsAlliedWith(pVictim->Owner))
		{
			rt.HumanKilledValue += static_cast<uint32_t>(cost);
		}
	}

	void SampleHumanRecorderFrameConst() noexcept
	{
		if (!g_HumanRec || !g_HumanRec->Active)
			return;

		auto& rt = *g_HumanRec;
		const int32_t now = std::max(0, Unsorted::CurrentFrame);

		if (now - rt.LastSampleFrame < 3)
			return;

		rt.LastSampleFrame = now;
		auto const pHuman = GetRecordedHumanHouse(rt);

		if (!pHuman)
			return;

		// Track newly placed human buildings to update private placement set
		for (auto const pBld : pHuman->Buildings)
		{
			if (pBld && pBld->IsAlive && !pBld->InLimbo)
				rt.SeenPlacedBuildingUIDs.insert(pBld->UniqueID);
		}

		// Scan parallel factories for newly started production objects
		struct DetectedStart
		{
			const FactoryClass* Factory;
			const TechnoTypeClass* Type;
			DWORD ObjectUID;
			uint8_t QueueId;
			uint8_t BuildCat;
			uint8_t QueuedCount;
		};

		std::vector<DetectedStart> newStarts;
		std::array<std::unordered_set<int16_t>, NUM_PROD_QUEUES> inProdByQueue {};

		for (auto const pFac : FactoryClass::Array)
		{
			if (!pFac || pFac->Owner != pHuman || !pFac->Object)
				continue;

			auto const pObjType = pFac->Object->GetTechnoType();

			if (!pObjType)
				continue;

			uint8_t qId = 0u;
			uint8_t buildCat = 0u;

			switch (pFac->Object->WhatAmI())
			{
			case AbstractType::Building:
				qId = 0u;
				buildCat = static_cast<const BuildingTypeClass*>(pObjType)->BuildCat == BuildCat::Combat ? 1u : 0u;
				break;
			case AbstractType::Infantry:
				qId = 1u;
				break;
			case AbstractType::Unit:
				qId = static_cast<const UnitTypeClass*>(pObjType)->Naval ? 3u : 2u;
				break;
			case AbstractType::Aircraft:
				qId = 4u;
				break;
			default:
				continue;
			}

			const int16_t typeIdx = static_cast<int16_t>(pObjType->GetArrayIndex());
			inProdByQueue[qId].insert(typeIdx);

			const DWORD objUid = pFac->Object->UniqueID;
			const uint32_t qDepth = static_cast<uint32_t>(std::max(0, pFac->QueuedObjects.Count));
			rt.FactoryQueuedDepth[pFac->UniqueID] = qDepth;

			if (rt.SeenStartedObjectUIDs.find(objUid) == rt.SeenStartedObjectUIDs.end())
			{
				rt.SeenStartedObjectUIDs.insert(objUid);
				newStarts.push_back(DetectedStart {
					pFac, pObjType, objUid, qId, buildCat,
					static_cast<uint8_t>(std::min<uint32_t>(qDepth, 255u))
				});
			}
		}

		if (!newStarts.empty())
		{
			UpdateHumanPrivateVisionConst(rt, pHuman);
			RebuildHumanPrivateGraphAndForceConst(rt, pHuman);

			for (auto const& start : newStarts)
			{
				const int16_t chosenTypeIdx = static_cast<int16_t>(start.Type->GetArrayIndex());

				std::array<V2HistoryPickEntry, MAX_HISTORY_TOKENS> histBuf {};
				V2ObservationHouseContext obsCtx {};
				BuildHumanObsContextConst(rt, histBuf, obsCtx);

				Phv2ObservationPacket obsPacket {};
				BuildObservationPacketWithContext(pHuman, rt.PrivateGraph, rt.PrivateForce, rt.PrivateEvents, obsCtx, obsPacket);

				std::vector<V2CandidateDescriptor> realCands;
				int32_t totalOwnedInQueue = 0;
				CollectHumanLegalCandidatesConst(pHuman, start.QueueId, chosenTypeIdx,
					inProdByQueue[start.QueueId], realCands, totalOwnedInQueue);

				const uint16_t maxForQueue = QUEUE_MAX_CANDS[start.QueueId];
				const uint16_t candCount = static_cast<uint16_t>(std::min<size_t>(
					1u + realCands.size(), static_cast<size_t>(maxForQueue)));

				std::array<HumanRecCandidate, MAX_CANDIDATES> packedCands {};

				// Slot 0 = Wait/Save (TypeIndex = -1)
				packedCands[0].TypeIndex = -1;
				packedCands[0].Flags = 0u;
				packedCands[0].OwnedCountClamped = 0u;
				V2CandidateDescriptor waitDesc {};
				FillCandidateDynQ10WithContext(pHuman, rt.PrivateForce, rt.PrivateEvents, obsCtx,
					start.QueueId, waitDesc, totalOwnedInQueue, packedCands[0].CandDyn);

				uint8_t chosenCandIdx = 255u;
				const int32_t availMoney = std::max(0, static_cast<int32_t>(pHuman->Available_Money()));

				for (uint16_t i = 1u; i < candCount; ++i)
				{
					const auto& desc = realCands[i - 1u];
					auto& dst = packedCands[i];
					dst.TypeIndex = desc.TypeIndex;
					dst.OwnedCountClamped = static_cast<uint8_t>(std::clamp(desc.OwnedCount, 0, 255));
					dst.Flags = (desc.InProductionNow ? (1u << 0) : 0u)
						| (availMoney >= desc.Cost ? (1u << 1) : 0u)
						| ((start.QueueId == 0u && desc.Type
							&& static_cast<const BuildingTypeClass*>(desc.Type)->BuildCat == BuildCat::Combat) ? (1u << 2) : 0u)
						| (desc.FreeDockAvailable ? (1u << 3) : 0u);

					FillCandidateDynQ10WithContext(pHuman, rt.PrivateForce, rt.PrivateEvents, obsCtx,
						start.QueueId, desc, totalOwnedInQueue, dst.CandDyn);

					if (desc.TypeIndex == chosenTypeIdx)
						chosenCandIdx = static_cast<uint8_t>(i);
				}

				HumanRecPickHeader hdr {};
				hdr.PickSeqId = ++rt.PickSeqId;
				hdr.Frame = static_cast<uint32_t>(now);
				hdr.StartedObjectUID = start.ObjectUID;
				hdr.HouseIndex = static_cast<uint8_t>(std::clamp(pHuman->ArrayIndex, 0, 255));
				hdr.QueueId = start.QueueId;
				hdr.BuildCat = start.BuildCat;
				hdr.ChosenCandIdx = chosenCandIdx;
				hdr.ChosenTypeIndex = chosenTypeIdx;
				hdr.CandCount = candCount;
				hdr.AvailableMoney = availMoney;
				hdr.FactoryUID = start.Factory->UniqueID;
				hdr.QueuedCountInFactory = start.QueuedCount;
				hdr.PickFlags = start.QueuedCount > 0u ? (1u << 0) : 0u;
				hdr.PlacementCellX = -1;
				hdr.PlacementCellY = -1;
				hdr.PlacementNodeIdx = INVALID_NODE;

				const uint32_t candBytes = static_cast<uint32_t>(candCount) * static_cast<uint32_t>(sizeof(HumanRecCandidate));
				const uint32_t totalBytes = static_cast<uint32_t>(sizeof(HumanRecPickHeader) + sizeof(Phv2ObservationPacket)) + candBytes;

				if (totalBytes <= HumanRecSlot::MaxPayloadBytes)
				{
					uint8_t* pDst = rt.ScratchPickPayload.data();
					std::memcpy(pDst, &hdr, sizeof(hdr));
					pDst += sizeof(hdr);
					std::memcpy(pDst, &obsPacket, sizeof(obsPacket));
					pDst += sizeof(obsPacket);
					std::memcpy(pDst, packedCands.data(), candBytes);

					if (rt.Ring.TryPush(KindHPK2, rt.ScratchPickPayload.data(), totalBytes))
					{
						rt.TotalPicks++;
						rt.TotalPicksByQueue[start.QueueId]++;
					}
				}

				PushHumanPrivateHistory(rt, pHuman, start.QueueId, start.Type, chosenTypeIdx);
			}
		}

		ObserveHumanTacticalMacroConst(rt, pHuman);

		if (!rt.SkipVrad && now - rt.LastRadarSampleFrame >= HumanRadarSampleIntervalFrames)
		{
			rt.LastRadarSampleFrame = now;

			if (BuildHumanReplayRadarJson(rt.ScratchRadarJson)
				&& rt.ScratchRadarJson.size() <= HumanRadarSlot::MaxPayloadBytes)
			{
				rt.RadarRing.TryPush(rt.ScratchRadarJson.data(),
					static_cast<uint32_t>(rt.ScratchRadarJson.size()),
					rt.Ring.WakeEvent, rt.Ring.Sleeping);
			}
		}
	}

	bool IsHumanRecorderActive() noexcept
	{
		return g_HumanRec && g_HumanRec->Active;
	}
}
