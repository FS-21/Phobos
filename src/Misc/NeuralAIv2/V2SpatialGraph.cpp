#include "V2SpatialGraph.h"
#include "V2ForceSummary.h"
#include "V2Observation.h"
#include "../NeuralAI/NeuralAI.h"

#include <AircraftClass.h>
#include <AircraftTypeClass.h>
#include <BuildingClass.h>
#include <BuildingTypeClass.h>
#include <BulletTypeClass.h>
#include <CellClass.h>
#include <FootClass.h>
#include <GameModeOptionsClass.h>
#include <HouseClass.h>
#include <InfantryClass.h>
#include <InfantryTypeClass.h>
#include <MapClass.h>
#include <OverlayTypeClass.h>
#include <ScenarioClass.h>
#include <TerrainClass.h>
#include <TerrainTypeClass.h>
#include <UnitClass.h>
#include <UnitTypeClass.h>
#include <Unsorted.h>
#include <WarheadTypeClass.h>
#include <WeaponTypeClass.h>
#include <Ext/BuildingType/Body.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>
#include <unordered_map>
#include <unordered_set>

namespace NeuralAIv2
{
	namespace
	{
		constexpr int32_t VisionSide = 512;
		constexpr size_t VisionCells = static_cast<size_t>(VisionSide) * static_cast<size_t>(VisionSide);
		constexpr int32_t ScoutBlockShift = 3;
		constexpr int32_t ScoutBlockSide = VisionSide >> ScoutBlockShift;
		constexpr size_t ScoutBlockCount = static_cast<size_t>(ScoutBlockSide) * static_cast<size_t>(ScoutBlockSide);
		constexpr int32_t ScoutStaleFrames = 5400;
		constexpr int32_t EnemySightingMemoryFrames = 2700;
		constexpr int32_t AirThreatMemoryFrames = 2700;
		constexpr int32_t LocalAirNodeThreatFrames = 450;
		constexpr int32_t DangerSightingFrames = 900;
		constexpr int32_t DangerBlockShift = 2;
		constexpr int32_t RouteBucketShift = 2;
		constexpr int32_t RouteBucketsPerRow = VisionSide >> RouteBucketShift;
		constexpr int32_t RouteDecayFrames = 450;
		constexpr int32_t PathDeadGridShift = 3;
		constexpr int32_t PathDeadFrames = 900;
		constexpr int32_t AnchorRebuildFrames = 45;
		constexpr int32_t MaxStartWaypoints = 8;

		int32_t SpatialMatchSerial = 0;

		inline bool IsPhantomLogicBuildingTypeV2(const BuildingTypeClass* pType) noexcept
		{
			if (!pType)
				return true;

			return pType->InvisibleInGame || pType->Wall || pType->FirestormWall || pType->Gate
				|| pType->LaserFence || pType->LaserFencePost
				|| (pType->Insignificant && !pType->Capturable && !pType->CanBeOccupied);
		}

		struct V2MapShroudState
		{
			bool Revealed { false };
			bool ReshroudPending { false };
		};

		struct V2GapCover
		{
			std::vector<int32_t> Gaps;
			std::vector<size_t> Runs;
		};

		struct V2OreBlock
		{
			int32_t BlockKey { -1 };
			CellStruct AnchorCell { CellStruct::Empty };
			int32_t InitialOreVal { 0 };
			int32_t LastSeenOreVal { -1 };
			int32_t LastSeenFrame { -1 };
			uint16_t InitialCells { 0u };
			uint8_t HasSpawnerTree { 0u };
		};

		struct V2HouseOreMemory
		{
			int32_t MatchSerial { -1 };
			uint32_t RefreshCursor { 0u };
			std::vector<V2OreBlock> Blocks;
		};

		struct V2BridgeCatalogEntry
		{
			CellStruct Center { CellStruct::Empty };
			CellStruct HutCell { CellStruct::Empty };
			CellStruct OtherHutCell { CellStruct::Empty };
			CellStruct BankA { CellStruct::Empty };
			CellStruct BankB { CellStruct::Empty };
			bool Low { false };
			bool ChartedFromDeck { false };
		};

		struct V2SeenEnemyBuilding
		{
			const BuildingTypeClass* Type { nullptr };
			CellStruct LastCell { CellStruct::Empty };
			int8_t OwnerIndex { -1 };
			uint8_t OnBridge { 0u };
			int32_t LastSeenFrame { -1 };
		};

		struct V2EnemySighting
		{
			CellStruct LastCoords { CellStruct::Empty };
			int32_t LastSeenFrame { -1 };
			int32_t Value { 0 };
			int8_t OwnerIndex { -1 };
			uint8_t Category { 1u };
			uint8_t AntiAir { 0u };
			uint8_t NearBase { 0u };
			int32_t GroundReach { 0 };
			int32_t AirReach { 0 };
		};

		struct V2RouteBucket
		{
			int32_t Heat { 0 };
			int32_t Frame { 0 };
			CellStruct RepCell { CellStruct::Empty };
		};

		struct V2PathDeadEntry
		{
			int32_t Fails { 0 };
			int32_t WindowStart { 0 };
			int32_t DeadUntil { -1 };
		};

		struct V2HouseMemory
		{
			int32_t MatchSerial { -1 };
			std::map<DWORD, V2SeenEnemyBuilding> SeenEnemyBuildings;
			std::unordered_map<DWORD, V2EnemySighting> EnemySightings;
			std::map<int32_t, V2RouteBucket> RouteBuckets;
			std::map<int32_t, V2PathDeadEntry> PathDead;
			std::vector<int8_t> BridgeKnown;
			uint32_t ScoutedStartMask { 0u };
		};

		std::array<std::vector<uint8_t>, MAX_HOUSES> HouseExploredMaps {};
		std::vector<uint8_t> ActiveVisionMap;
		std::vector<uint8_t> ActiveSightMap;
		int32_t ActiveVisionFrame = -1;
		int32_t ActiveVisionOwner = -1;
		std::array<V2MapShroudState, MAX_HOUSES> MapShroudStates {};
		std::array<V2GapCover, MAX_HOUSES> EnemyGapCovers {};
		std::vector<int32_t> GapScratchList;
		std::vector<uint8_t> GapScratchMap;

		std::array<std::vector<int32_t>, MAX_HOUSES> BlockSeenFrames {};
		std::vector<V2OreBlock> InitialOreBaseline;
		int32_t OreBaselineSerial = -1;
		std::array<V2HouseOreMemory, MAX_HOUSES> HouseOreMemories {};

		std::vector<V2BridgeCatalogEntry> BridgeCatalog;
		int32_t BridgeCatalogSerial = -1;

		std::map<int32_t, int32_t> WaterZoneSizes;
		int32_t LargestWaterZone = 0;
		int32_t TotalPlayableCells = 1;
		int32_t TotalUsefulWaterCells = 0;
		int32_t WaterCatalogSerial = -1;
		int32_t WaterCatalogFrame = -100000;

		std::array<V2HouseMemory, MAX_HOUSES> HouseMemories {};
		std::array<V2SpatialGraph, MAX_HOUSES> SpatialGraphs {};

		struct V2DangerGrid
		{
			int32_t Left { 0 };
			int32_t Top { 0 };
			int32_t Width { 1 };
			int32_t Height { 1 };
			std::vector<int32_t> GroundDanger;
			std::vector<int32_t> AirDanger;
		};

		V2DangerGrid DangerScratch {};

		inline int32_t ClampHouseIdx(const HouseClass* pHouse) noexcept
		{
			if (!pHouse)
				return -1;

			if (pHouse->ArrayIndex < 0 || pHouse->ArrayIndex >= static_cast<int>(MAX_HOUSES))
				return -1;

			return pHouse->ArrayIndex;
		}

		inline bool IsGroundZone(int32_t zone) noexcept
		{
			return zone > 1;
		}

		inline int32_t DistSqCells(CellStruct a, CellStruct b) noexcept
		{
			const int32_t dx = static_cast<int32_t>(a.X) - static_cast<int32_t>(b.X);
			const int32_t dy = static_cast<int32_t>(a.Y) - static_cast<int32_t>(b.Y);
			return dx * dx + dy * dy;
		}

		inline int32_t ChebDistCells(CellStruct a, CellStruct b) noexcept
		{
			const int32_t dx = std::abs(static_cast<int32_t>(a.X) - static_cast<int32_t>(b.X));
			const int32_t dy = std::abs(static_cast<int32_t>(a.Y) - static_cast<int32_t>(b.Y));
			return dx > dy ? dx : dy;
		}

		inline LTRBStruct SafeMapBounds() noexcept
		{
			LTRBStruct bounds = MapClass::Instance.MapCoordBounds;

			if (bounds.Right <= bounds.Left || bounds.Bottom <= bounds.Top)
				bounds = LTRBStruct { 0, 0, 511, 511 };

			if (bounds.Left < 0)
				bounds.Left = 0;

			if (bounds.Top < 0)
				bounds.Top = 0;

			if (bounds.Right >= VisionSide)
				bounds.Right = VisionSide - 1;

			if (bounds.Bottom >= VisionSide)
				bounds.Bottom = VisionSide - 1;

			return bounds;
		}

		inline int32_t MakeOreBlockKey(CellStruct cell, const LTRBStruct& bounds) noexcept
		{
			if (cell.X < bounds.Left || cell.Y < bounds.Top)
				return -1;

			return ((static_cast<int32_t>(cell.X) - bounds.Left) / 12) * 4096
				+ (static_cast<int32_t>(cell.Y) - bounds.Top) / 12;
		}

		inline size_t ScoutBlockIdx(CellStruct cell) noexcept
		{
			const int32_t bx = std::clamp(static_cast<int32_t>(cell.X) >> ScoutBlockShift, 0, ScoutBlockSide - 1);
			const int32_t by = std::clamp(static_cast<int32_t>(cell.Y) >> ScoutBlockShift, 0, ScoutBlockSide - 1);
			return static_cast<size_t>(by) * static_cast<size_t>(ScoutBlockSide) + static_cast<size_t>(bx);
		}

		inline int32_t RouteBucketKey(CellStruct cell) noexcept
		{
			if (cell.X < 0 || cell.Y < 0 || cell.X >= VisionSide || cell.Y >= VisionSide)
				return -1;

			return (static_cast<int32_t>(cell.Y) >> RouteBucketShift) * RouteBucketsPerRow
				+ (static_cast<int32_t>(cell.X) >> RouteBucketShift);
		}

		inline int32_t PathDeadKey(CellStruct cell) noexcept
		{
			const int32_t gx = std::clamp(static_cast<int32_t>(cell.X) >> PathDeadGridShift, 0, 127);
			const int32_t gy = std::clamp(static_cast<int32_t>(cell.Y) >> PathDeadGridShift, 0, 127);
			return (gy << 8) | gx;
		}

		template <typename Func>
		void ForEachRowSpanInt(CellStruct center, int32_t reach, int32_t radiusSq, Func&& func) noexcept
		{
			for (int32_t dy = -reach; dy <= reach; ++dy)
			{
				const int32_t y = static_cast<int32_t>(center.Y) + dy;

				if (y < 0 || y >= VisionSide)
					continue;

				const int32_t restSq = radiusSq - dy * dy;

				if (restSq < 0)
					continue;

				int32_t span = static_cast<int32_t>(ISqrt64(static_cast<uint64_t>(restSq)));

				if (span > reach)
					span = reach;

				const int32_t firstX = std::max<int32_t>(0, static_cast<int32_t>(center.X) - span);
				const int32_t lastX = std::min<int32_t>(VisionSide - 1, static_cast<int32_t>(center.X) + span);

				if (firstX > lastX)
					continue;

				const size_t row = static_cast<size_t>(y) * static_cast<size_t>(VisionSide);
				func(row + static_cast<size_t>(firstX), row + static_cast<size_t>(lastX));
			}
		}

		CellStruct RevealCenterCell(const CoordStruct& coords) noexcept
		{
			const int32_t lift = coords.Z / Unsorted::CellHeight;
			return CellStruct {
				static_cast<short>(coords.X / Unsorted::LeptonsPerCell - lift),
				static_cast<short>(coords.Y / Unsorted::LeptonsPerCell - lift)
			};
		}

		int32_t ActiveGapRadius(const BuildingClass* pBld) noexcept
		{
			if (!pBld || !pBld->Type || !pBld->Type->GapGenerator || pBld->InLimbo || !pBld->IsAlive
				|| !pBld->Owner || !pBld->IsPowerOnline())
			{
				return 0;
			}

			const auto* pType = pBld->Type;
			const auto* pExt = BuildingTypeExt::TryFetch(pType);

			if (pBld->GapSuperCharged)
			{
				const int32_t superRadius = (pExt && pExt->SuperGapRadiusInCells != 0)
					? pExt->SuperGapRadiusInCells.Get()
					: pType->SuperGapRadiusInCells;

				if (superRadius > 0)
					return superRadius;
			}

			return (pExt && pExt->GapRadiusInCells != 0) ? pExt->GapRadiusInCells.Get() : pType->GapRadiusInCells;
		}

		const std::vector<size_t>& GetEnemyGapRunsV2(const HouseClass* pHouse) noexcept
		{
			const int32_t hIdx = ClampHouseIdx(pHouse);
			auto& cover = EnemyGapCovers[static_cast<size_t>(hIdx >= 0 ? hIdx : 0)];
			auto& gaps = GapScratchList;
			gaps.clear();

			for (const auto* pBld : BuildingClass::Array)
			{
				const int32_t radius = ActiveGapRadius(pBld);

				if (radius <= 0 || pBld->Owner == pHouse || pBld->Owner->IsAlliedWith(pHouse))
					continue;

				const CellStruct center = RevealCenterCell(pBld->Location);
				gaps.push_back(center.X);
				gaps.push_back(center.Y);
				gaps.push_back(radius);
			}

			if (gaps == cover.Gaps)
				return cover.Runs;

			cover.Gaps = gaps;
			cover.Runs.clear();

			if (gaps.empty())
				return cover.Runs;

			auto& covered = GapScratchMap;
			covered.assign(VisionCells, 0u);
			int32_t firstRow = VisionSide;
			int32_t lastRow = -1;

			for (size_t i = 0; i + 2 < gaps.size(); i += 3)
			{
				const int32_t radius = gaps[i + 2];
				const CellStruct center { static_cast<short>(gaps[i]), static_cast<short>(gaps[i + 1]) };
				firstRow = std::min(firstRow, std::max<int32_t>(0, gaps[i + 1] - radius));
				lastRow = std::max(lastRow, std::min<int32_t>(VisionSide - 1, gaps[i + 1] + radius));

				ForEachRowSpanInt(center, radius, radius * radius + 2 * radius, [&covered](size_t first, size_t last)
				{
					std::memset(covered.data() + first, 1, last - first + 1);
				});
			}

			for (int32_t y = firstRow; y <= lastRow; ++y)
			{
				const size_t row = static_cast<size_t>(y) * static_cast<size_t>(VisionSide);

				for (int32_t x = 0; x < VisionSide; ++x)
				{
					if (!covered[row + static_cast<size_t>(x)])
						continue;

					const int32_t first = x;

					while (x + 1 < VisionSide && covered[row + static_cast<size_t>(x + 1)])
						++x;

					cover.Runs.push_back(row + static_cast<size_t>(first));
					cover.Runs.push_back(row + static_cast<size_t>(x));
				}
			}

			return cover.Runs;
		}

		int32_t GetV2SightRadius(const TechnoClass* pTechno) noexcept
		{
			if (!pTechno || pTechno->InLimbo || !pTechno->IsAlive || !pTechno->Owner)
				return 0;

			const auto* pType = pTechno->GetTechnoType();

			if (!pType)
				return 0;

			if ((pTechno->CurrentMission == Mission::SpyplaneApproach || pTechno->CurrentMission == Mission::SpyplaneOverfly)
				&& pTechno->Target && pTechno->WhatAmI() == AbstractType::Aircraft)
			{
				const auto& ws = pType->GetWeapon(0, false);

				if (ws.WeaponType && ws.WeaponType->Damage > 0)
					return std::clamp(ws.WeaponType->Damage, 1, 24);
			}

			return std::clamp(static_cast<int32_t>(pType->Sight), 1, 24);
		}

		bool LendsSightToV2(const TechnoClass* pTechno, const HouseClass* pHouse) noexcept
		{
			const auto* pOwner = pTechno->Owner;

			if (!pOwner || !pHouse)
				return false;

			if (pOwner == pHouse || pHouse->IsAlliedWith(pOwner))
				return true;

			return (pTechno->AbstractFlags & AbstractFlags::Foot) != AbstractFlags::None
				&& pOwner->RadarVisibleTo.Contains(pHouse->ArrayIndex);
		}

		std::vector<uint8_t>& EnsureHouseExploredMap(int32_t hIdx) noexcept
		{
			auto& explored = HouseExploredMaps[static_cast<size_t>(hIdx)];

			if (explored.size() != VisionCells)
				explored.assign(VisionCells, 0u);

			return explored;
		}

		std::vector<int32_t>& EnsureBlockSeenFrames(int32_t hIdx) noexcept
		{
			auto& blocks = BlockSeenFrames[static_cast<size_t>(hIdx)];

			if (blocks.size() != ScoutBlockCount)
				blocks.assign(ScoutBlockCount, -1);

			return blocks;
		}

		void RebuildV2VisionMap(const HouseClass* pHouse) noexcept
		{
			const int32_t hIdx = ClampHouseIdx(pHouse);

			if (hIdx < 0)
				return;

			auto& explored = EnsureHouseExploredMap(hIdx);
			auto& seenBlocks = EnsureBlockSeenFrames(hIdx);
			const int32_t now = Unsorted::CurrentFrame;

			ActiveVisionFrame = now;
			ActiveVisionOwner = hIdx;
			ActiveSightMap.assign(VisionCells, 0u);

			auto& shroud = MapShroudStates[static_cast<size_t>(hIdx)];

			if (shroud.ReshroudPending)
			{
				std::memset(explored.data(), 0, explored.size());
				shroud.ReshroudPending = false;
			}

			if (pHouse->MapIsClear && !shroud.Revealed)
				std::memset(explored.data(), 1, explored.size());

			shroud.Revealed = pHouse->MapIsClear;

			const auto& gapRuns = GetEnemyGapRunsV2(pHouse);

			for (size_t i = 0; i + 1 < gapRuns.size(); i += 2)
				std::memset(explored.data() + gapRuns[i], 0, gapRuns[i + 1] - gapRuns[i] + 1);

			for (const auto* pTechno : TechnoClass::Array)
			{
				if (!pTechno || !pTechno->Owner || !LendsSightToV2(pTechno, pHouse))
					continue;

				const int32_t radius = GetV2SightRadius(pTechno);

				if (radius <= 0)
					continue;

				const CellStruct coords = pTechno->GetMapCoords();

				ForEachRowSpanInt(coords, radius, radius * radius, [&explored](size_t first, size_t last)
				{
					std::memset(explored.data() + first, 1, last - first + 1);
					std::memset(ActiveSightMap.data() + first, 1, last - first + 1);
				});

				const int32_t blockRadius = radius + 2;
				const int32_t bx0 = std::clamp((static_cast<int32_t>(coords.X) - blockRadius) >> ScoutBlockShift, 0, ScoutBlockSide - 1);
				const int32_t bx1 = std::clamp((static_cast<int32_t>(coords.X) + blockRadius) >> ScoutBlockShift, 0, ScoutBlockSide - 1);
				const int32_t by0 = std::clamp((static_cast<int32_t>(coords.Y) - blockRadius) >> ScoutBlockShift, 0, ScoutBlockSide - 1);
				const int32_t by1 = std::clamp((static_cast<int32_t>(coords.Y) + blockRadius) >> ScoutBlockShift, 0, ScoutBlockSide - 1);
				const int32_t r2 = blockRadius * blockRadius;

				for (int32_t by = by0; by <= by1; ++by)
				{
					const int32_t dy = (by << ScoutBlockShift) + (1 << (ScoutBlockShift - 1)) - static_cast<int32_t>(coords.Y);

					for (int32_t bx = bx0; bx <= bx1; ++bx)
					{
						const int32_t dx = (bx << ScoutBlockShift) + (1 << (ScoutBlockShift - 1)) - static_cast<int32_t>(coords.X);

						if (dx * dx + dy * dy <= r2)
							seenBlocks[static_cast<size_t>(by) * static_cast<size_t>(ScoutBlockSide) + static_cast<size_t>(bx)] = now;
					}
				}
			}

			ActiveVisionMap = explored;
		}

		void EnsureVisionReady(const HouseClass* pHouse) noexcept
		{
			const int32_t hIdx = ClampHouseIdx(pHouse);

			if (hIdx < 0)
				return;

			if (ActiveVisionFrame != Unsorted::CurrentFrame || ActiveVisionOwner != hIdx)
				RebuildV2VisionMap(pHouse);
		}

		void InitInitialOreBaseline() noexcept
		{
			if (OreBaselineSerial == SpatialMatchSerial)
				return;

			OreBaselineSerial = SpatialMatchSerial;
			InitialOreBaseline.clear();
			const LTRBStruct bounds = SafeMapBounds();

			for (int32_t by = bounds.Top; by <= bounds.Bottom; by += 12)
			{
				for (int32_t bx = bounds.Left; bx <= bounds.Right; bx += 12)
				{
					int32_t oreCells = 0;
					int32_t oreVal = 0;
					int32_t sumX = 0;
					int32_t sumY = 0;
					bool hasTree = false;

					for (int32_t y = by; y < by + 12 && y <= bounds.Bottom; ++y)
					{
						for (int32_t x = bx; x < bx + 12 && x <= bounds.Right; ++x)
						{
							const auto* pCell = MapClass::Instance.TryGetCellAt(CellStruct { static_cast<short>(x), static_cast<short>(y) });

							if (!pCell)
								continue;

							const int32_t tv = pCell->GetContainedTiberiumValue();

							if (tv > 0)
							{
								oreCells++;
								oreVal += tv;
								sumX += x;
								sumY += y;
							}

							if (!hasTree)
							{
								if (const auto* pTerr = pCell->GetTerrain(false))
									hasTree = pTerr->IsAlive && pTerr->Type && pTerr->Type->SpawnsTiberium;
							}
						}
					}

					if (oreCells < 4 && !hasTree)
						continue;

					const CellStruct anchor = oreCells > 0
						? CellStruct { static_cast<short>(sumX / oreCells), static_cast<short>(sumY / oreCells) }
						: CellStruct { static_cast<short>(bx + 6), static_cast<short>(by + 6) };

					V2OreBlock block {};
					block.BlockKey = MakeOreBlockKey(CellStruct { static_cast<short>(bx), static_cast<short>(by) }, bounds);
					block.AnchorCell = anchor;
					block.InitialOreVal = oreVal;
					block.LastSeenOreVal = -1;
					block.LastSeenFrame = -1;
					block.InitialCells = static_cast<uint16_t>(std::min<int32_t>(oreCells, 65535));
					block.HasSpawnerTree = hasTree ? 1u : 0u;
					InitialOreBaseline.push_back(block);
				}
			}

			std::sort(InitialOreBaseline.begin(), InitialOreBaseline.end(),
				[](const V2OreBlock& a, const V2OreBlock& b) { return a.BlockKey < b.BlockKey; });
		}

		V2HouseOreMemory& GetHouseOreMemory(const HouseClass* pHouse) noexcept
		{
			InitInitialOreBaseline();
			const int32_t hIdx = ClampHouseIdx(pHouse);
			auto& mem = HouseOreMemories[static_cast<size_t>(hIdx >= 0 ? hIdx : 0)];

			if (mem.MatchSerial != SpatialMatchSerial)
			{
				mem.MatchSerial = SpatialMatchSerial;
				mem.RefreshCursor = 0u;
				mem.Blocks = InitialOreBaseline;
			}

			return mem;
		}

		void UpdateHouseOreMemoryIncremental(const HouseClass* pHouse) noexcept
		{
			auto& mem = GetHouseOreMemory(pHouse);

			if (mem.Blocks.empty())
				return;

			const LTRBStruct bounds = SafeMapBounds();
			const int32_t now = Unsorted::CurrentFrame;
			const size_t total = mem.Blocks.size();
			const size_t budget = std::min<size_t>(6u, total);

			for (size_t step = 0; step < budget; ++step)
			{
				auto& block = mem.Blocks[mem.RefreshCursor % total];
				mem.RefreshCursor = static_cast<uint32_t>((mem.RefreshCursor + 1u) % total);

				const int32_t bx = bounds.Left + (block.BlockKey / 4096) * 12;
				const int32_t by = bounds.Top + (block.BlockKey % 4096) * 12;

				int32_t knownCount = 0;
				int32_t seenVal = 0;

				for (int32_t y = by; y < by + 12 && y <= bounds.Bottom; y += 2)
				{
					for (int32_t x = bx; x < bx + 12 && x <= bounds.Right; x += 2)
					{
						const CellStruct c { static_cast<short>(x), static_cast<short>(y) };

						if (!IsCellKnownToV2(pHouse, c))
							continue;

						knownCount++;

						if (const auto* pCell = MapClass::Instance.TryGetCellAt(c))
							seenVal += pCell->GetContainedTiberiumValue();
					}
				}

				if (knownCount <= 0)
					continue;

				const int32_t estVal = seenVal * 4;

				if (knownCount >= 36 || block.LastSeenFrame < 0)
				{
					block.LastSeenOreVal = estVal;
				}
				else
				{
					block.LastSeenOreVal = static_cast<int32_t>(
						(static_cast<int64_t>(estVal) * knownCount + static_cast<int64_t>(block.LastSeenOreVal) * (36 - knownCount)) / 36);
				}

				block.LastSeenFrame = now;
			}
		}

		bool IsOreBlockExploredByV2(const HouseClass* pHouse, const V2OreBlock& block) noexcept
		{
			if (block.LastSeenFrame >= 0)
				return true;

			return IsCellExploredByV2(pHouse, block.AnchorCell);
		}

		int32_t GetFogFairOreValue(const HouseClass* pHouse, const V2OreBlock& block) noexcept
		{
			if (block.LastSeenFrame >= 0)
				return block.LastSeenOreVal;

			if (IsCellExploredByV2(pHouse, block.AnchorCell))
				return block.InitialOreVal;

			return 0;
		}

		bool IsLowBridgeOverlayV2(int32_t ovl) noexcept
		{
			return (ovl >= 74 && ovl <= 101) || (ovl >= 205 && ovl <= 232);
		}

		int32_t BridgeCellKeyV2(CellStruct c) noexcept
		{
			return (static_cast<int32_t>(c.Y) << 9) + static_cast<int32_t>(c.X);
		}

		int32_t GetBridgeDeckKindV2(const CellClass* pCell) noexcept
		{
			if (!pCell)
				return 0;

			if (IsLowBridgeOverlayV2(pCell->OverlayTypeIndex))
				return 1;

			if (pCell->ContainsBridgeEx())
				return 2;

			return 0;
		}

		bool IsPassableLandBankCellV2(CellStruct c, const std::unordered_set<int32_t>* pDeckSet = nullptr) noexcept
		{
			if (!MapClass::Instance.CoordinatesLegal(c))
				return false;

			if (pDeckSet && pDeckSet->contains(BridgeCellKeyV2(c)))
				return false;

			const auto* pCell = MapClass::Instance.TryGetCellAt(c);

			if (!pCell || pCell->LandType == LandType::Water || GetBridgeDeckKindV2(pCell) != 0)
				return false;

			return MapClass::Instance.GetMovementZoneType(c, MovementZone::Normal, false) > 1;
		}

		CellStruct ResolveNearestLandBankV2(
			CellStruct origin,
			CellStruct awayFrom,
			const std::unordered_set<int32_t>* pDeckSet,
			int32_t maxRadius = 6) noexcept
		{
			if (origin == CellStruct::Empty)
				return CellStruct::Empty;

			if (IsPassableLandBankCellV2(origin, pDeckSet))
				return origin;

			CellStruct best = CellStruct::Empty;
			int32_t bestScore = INT32_MIN;

			for (int32_t r = 1; r <= maxRadius; ++r)
			{
				for (int32_t dy = -r; dy <= r; ++dy)
				{
					for (int32_t dx = -r; dx <= r; ++dx)
					{
						if (std::abs(dx) != r && std::abs(dy) != r)
							continue;

						const CellStruct c {
							static_cast<short>(origin.X + dx),
							static_cast<short>(origin.Y + dy)
						};

						if (!IsPassableLandBankCellV2(c, pDeckSet))
							continue;

						int32_t score = -(dx * dx + dy * dy) * 16;

						if (awayFrom != CellStruct::Empty)
							score += std::min<int32_t>(4096, DistSqCells(c, awayFrom));

						if (score > bestScore)
						{
							bestScore = score;
							best = c;
						}
					}
				}

				if (best != CellStruct::Empty)
					return best;
			}

			return best;
		}

		CellStruct PickRepresentativeBankCellV2(const std::vector<CellStruct>& cells) noexcept
		{
			if (cells.empty())
				return CellStruct::Empty;

			int64_t sumX = 0;
			int64_t sumY = 0;

			for (const auto& c : cells)
			{
				sumX += c.X;
				sumY += c.Y;
			}

			const CellStruct avg {
				static_cast<short>(sumX / static_cast<int64_t>(cells.size())),
				static_cast<short>(sumY / static_cast<int64_t>(cells.size()))
			};

			CellStruct best = cells[0];
			int32_t bestD2 = DistSqCells(best, avg);

			for (size_t i = 1u; i < cells.size(); ++i)
			{
				const int32_t d2 = DistSqCells(cells[i], avg);

				if (d2 < bestD2)
				{
					bestD2 = d2;
					best = cells[i];
				}
			}

			return best;
		}

		bool TryChartDeckSpanFromHutV2(
			CellStruct hut,
			const std::vector<CellStruct>& allHuts,
			std::vector<uint8_t>* pUsedHuts,
			std::unordered_set<int32_t>* pClaimedDeck,
			V2BridgeCatalogEntry& ioEntry,
			bool& outDuplicate) noexcept
		{
			outDuplicate = false;
			CellStruct anchor = CellStruct::Empty;
			int32_t anchorKind = 0;
			int32_t bestDistSq = INT32_MAX;

			for (int32_t dy = -4; dy <= 4; ++dy)
			{
				for (int32_t dx = -4; dx <= 4; ++dx)
				{
					const CellStruct c { static_cast<short>(hut.X + dx), static_cast<short>(hut.Y + dy) };
					const int32_t kind = GetBridgeDeckKindV2(MapClass::Instance.TryGetCellAt(c));
					const int32_t d2 = dx * dx + dy * dy;

					if (kind != 0 && d2 < bestDistSq)
					{
						bestDistSq = d2;
						anchor = c;
						anchorKind = kind;
					}
				}
			}

			if (anchorKind == 0)
				return false;

			if (pClaimedDeck && pClaimedDeck->contains(BridgeCellKeyV2(anchor)))
			{
				outDuplicate = true;
				return true;
			}

			std::vector<CellStruct> deck;
			deck.reserve(64u);
			std::unordered_set<int32_t> localDeck;
			localDeck.insert(BridgeCellKeyV2(anchor));
			deck.push_back(anchor);
			bool anyLow = (anchorKind == 1);

			static constexpr int32_t StepX[4] = { 1, -1, 0, 0 };
			static constexpr int32_t StepY[4] = { 0, 0, 1, -1 };

			for (size_t i = 0u; i < deck.size() && deck.size() < 160u; ++i)
			{
				const CellStruct cur = deck[i];

				for (int32_t dir = 0; dir < 4; ++dir)
				{
					const CellStruct next {
						static_cast<short>(cur.X + StepX[dir]),
						static_cast<short>(cur.Y + StepY[dir])
					};
					const int32_t nk = BridgeCellKeyV2(next);

					if (localDeck.contains(nk))
						continue;

					const int32_t nextKind = GetBridgeDeckKindV2(MapClass::Instance.TryGetCellAt(next));

					if (nextKind == anchorKind)
					{
						localDeck.insert(nk);
						deck.push_back(next);

						if (nextKind == 1)
							anyLow = true;
					}
				}
			}

			if (pClaimedDeck)
			{
				for (const auto& dc : deck)
					pClaimedDeck->insert(BridgeCellKeyV2(dc));
			}

			CellStruct otherHut = ioEntry.OtherHutCell;

			for (size_t hi = 0u; hi < allHuts.size(); ++hi)
			{
				if (allHuts[hi] == hut)
					continue;

				for (const auto& dc : deck)
				{
					if (ChebDistCells(allHuts[hi], dc) <= 4)
					{
						if (pUsedHuts && hi < pUsedHuts->size())
							(*pUsedHuts)[hi] = 1u;

						if (otherHut == CellStruct::Empty)
							otherHut = allHuts[hi];

						break;
					}
				}
			}

			short minX = SHRT_MAX;
			short maxX = SHRT_MIN;
			short minY = SHRT_MAX;
			short maxY = SHRT_MIN;
			int64_t sumX = 0;
			int64_t sumY = 0;

			for (const auto& dc : deck)
			{
				minX = std::min(minX, dc.X);
				maxX = std::max(maxX, dc.X);
				minY = std::min(minY, dc.Y);
				maxY = std::max(maxY, dc.Y);
				sumX += dc.X;
				sumY += dc.Y;
			}

			const int32_t count = static_cast<int32_t>(deck.size());
			const CellStruct center {
				static_cast<short>(sumX / count),
				static_cast<short>(sumY / count)
			};
			const bool alongX = (maxX - minX) >= (maxY - minY);
			const int32_t alongMin = alongX ? minX : minY;
			const int32_t alongMax = alongX ? maxX : maxY;

			std::vector<CellStruct> bankACells;
			std::vector<CellStruct> bankBCells;
			std::unordered_set<int32_t> inspected;

			for (int32_t pass = 0; pass < 4; ++pass)
			{
				if (pass > 0 && !bankACells.empty() && !bankBCells.empty())
					break;

				const int32_t rad = 1 + pass;

				for (const auto& dc : deck)
				{
					for (int32_t dy = -rad; dy <= rad; ++dy)
					{
						for (int32_t dx = -rad; dx <= rad; ++dx)
						{
							const CellStruct nearCell {
								static_cast<short>(dc.X + dx),
								static_cast<short>(dc.Y + dy)
							};
							const int32_t key = BridgeCellKeyV2(nearCell);

							if (localDeck.contains(key) || !inspected.insert(key).second)
								continue;

							if (!IsPassableLandBankCellV2(nearCell, &localDeck))
								continue;

							const int32_t along = alongX ? nearCell.X : nearCell.Y;

							if (along < alongMin)
								bankACells.push_back(nearCell);
							else if (along > alongMax)
								bankBCells.push_back(nearCell);
						}
					}
				}
			}

			CellStruct bankA = PickRepresentativeBankCellV2(bankACells);
			CellStruct bankB = PickRepresentativeBankCellV2(bankBCells);

			const CellStruct endMin = alongX
				? CellStruct { minX, center.Y }
				: CellStruct { center.X, minY };
			const CellStruct endMax = alongX
				? CellStruct { maxX, center.Y }
				: CellStruct { center.X, maxY };

			if (bankA == CellStruct::Empty)
			{
				for (int32_t step = 1; step <= 8 && bankA == CellStruct::Empty; ++step)
				{
					for (int32_t perp = -2; perp <= 2 && bankA == CellStruct::Empty; ++perp)
					{
						const CellStruct c = alongX
							? CellStruct { static_cast<short>(minX - step), static_cast<short>(center.Y + perp) }
							: CellStruct { static_cast<short>(center.X + perp), static_cast<short>(minY - step) };

						if (IsPassableLandBankCellV2(c, &localDeck))
							bankA = c;
					}
				}
			}

			if (bankB == CellStruct::Empty)
			{
				for (int32_t step = 1; step <= 8 && bankB == CellStruct::Empty; ++step)
				{
					for (int32_t perp = -2; perp <= 2 && bankB == CellStruct::Empty; ++perp)
					{
						const CellStruct c = alongX
							? CellStruct { static_cast<short>(maxX + step), static_cast<short>(center.Y + perp) }
							: CellStruct { static_cast<short>(center.X + perp), static_cast<short>(maxY + step) };

						if (IsPassableLandBankCellV2(c, &localDeck))
							bankB = c;
					}
				}
			}

			if (bankA == CellStruct::Empty)
			{
				const CellStruct seedA = (otherHut != CellStruct::Empty && DistSqCells(otherHut, endMin) < DistSqCells(hut, endMin))
					? otherHut
					: hut;
				bankA = ResolveNearestLandBankV2(seedA, endMax, &localDeck, 6);
			}

			if (bankB == CellStruct::Empty)
			{
				const CellStruct seedB = (otherHut != CellStruct::Empty && DistSqCells(otherHut, endMax) < DistSqCells(hut, endMax))
					? otherHut
					: endMax;
				bankB = ResolveNearestLandBankV2(seedB, endMin, &localDeck, 6);
			}

			ioEntry.Center = center;
			ioEntry.HutCell = hut;
			ioEntry.OtherHutCell = otherHut;

			if (bankA != CellStruct::Empty)
				ioEntry.BankA = bankA;

			if (bankB != CellStruct::Empty)
				ioEntry.BankB = bankB;

			ioEntry.Low = anyLow;
			ioEntry.ChartedFromDeck = true;
			return true;
		}

		void EnsureBridgeCatalog() noexcept
		{
			if (BridgeCatalogSerial == SpatialMatchSerial)
			{
				// Re-chart any bridge that started broken once its deck is repaired
				std::vector<CellStruct> emptyHuts;

				for (auto& span : BridgeCatalog)
				{
					if (span.ChartedFromDeck)
						continue;

					if (MapClass::Instance.IsLinkedBridgeDestroyed(span.HutCell))
						continue;

					bool dup = false;
					TryChartDeckSpanFromHutV2(span.HutCell, emptyHuts, nullptr, nullptr, span, dup);
				}

				return;
			}

			BridgeCatalogSerial = SpatialMatchSerial;
			BridgeCatalog.clear();

			std::vector<CellStruct> allHuts;

			for (const auto* pBld : BuildingClass::Array)
			{
				if (!pBld || pBld->InLimbo || !pBld->IsAlive || !pBld->Type || !pBld->Type->BridgeRepairHut)
					continue;

				allHuts.push_back(pBld->GetMapCoords());
			}

			std::sort(allHuts.begin(), allHuts.end(), [](const CellStruct& a, const CellStruct& b)
			{
				if (a.Y != b.Y)
					return a.Y < b.Y;

				return a.X < b.X;
			});

			std::vector<uint8_t> usedHuts(allHuts.size(), 0u);
			std::unordered_set<int32_t> claimedDeck;

			// First pass: chart all intact bridges by flood-filling up to 160 deck cells
			for (size_t hi = 0u; hi < allHuts.size(); ++hi)
			{
				if (usedHuts[hi] != 0u)
					continue;

				V2BridgeCatalogEntry entry {};
				entry.HutCell = allHuts[hi];
				bool duplicate = false;

				if (TryChartDeckSpanFromHutV2(allHuts[hi], allHuts, &usedHuts, &claimedDeck, entry, duplicate))
				{
					usedHuts[hi] = 1u;

					if (!duplicate)
						BridgeCatalog.push_back(entry);
				}
			}

			// Second pass: resolve pre-broken bridges via ZoneConnections, aligned repair-hut pairs, or gap ray-cast
			for (size_t hi = 0u; hi < allHuts.size(); ++hi)
			{
				if (usedHuts[hi] != 0u)
					continue;

				const CellStruct hut = allHuts[hi];
				usedHuts[hi] = 1u;

				V2BridgeCatalogEntry entry {};
				entry.HutCell = hut;
				entry.Center = hut;
				entry.ChartedFromDeck = false;
				bool resolved = false;

				// Check engine ZoneConnections near this repair hut
				for (int zc = 0; zc < MapClass::Instance.ZoneConnections.Count; ++zc)
				{
					const auto& conn = MapClass::Instance.ZoneConnections.GetItem(zc);
					const bool nearFrom = ChebDistCells(conn.FromMapCoords, hut) <= 6;
					const bool nearTo = ChebDistCells(conn.ToMapCoords, hut) <= 6;

					if (!nearFrom && !nearTo)
						continue;

					const CellStruct epA = nearFrom ? conn.FromMapCoords : conn.ToMapCoords;
					const CellStruct epB = nearFrom ? conn.ToMapCoords : conn.FromMapCoords;
					const int32_t spanD2 = DistSqCells(epA, epB);

					if (spanD2 < 9 || spanD2 > 160 * 160)
						continue;

					for (size_t hj = hi + 1u; hj < allHuts.size(); ++hj)
					{
						if (usedHuts[hj] == 0u && ChebDistCells(allHuts[hj], epB) <= 6)
						{
							usedHuts[hj] = 1u;
							entry.OtherHutCell = allHuts[hj];
							break;
						}
					}

					entry.Center = CellStruct {
						static_cast<short>((epA.X + epB.X) / 2),
						static_cast<short>((epA.Y + epB.Y) / 2)
					};
					entry.BankA = ResolveNearestLandBankV2(epA, epB, nullptr, 6);
					entry.BankB = ResolveNearestLandBankV2(epB, epA, nullptr, 6);
					const auto* pMid = MapClass::Instance.TryGetCellAt(entry.Center);
					const auto* pHutCell = MapClass::Instance.TryGetCellAt(hut);
					entry.Low = pMid && pMid->LandType == LandType::Water
						&& (!pHutCell || std::abs(static_cast<int>(pHutCell->Level) - static_cast<int>(pMid->Level)) <= 1);
					resolved = (entry.BankA != CellStruct::Empty && entry.BankB != CellStruct::Empty);
					break;
				}

				// Check aligned repair-hut pairs spanning water or canyon up to 160 cells
				if (!resolved)
				{
					size_t bestPairIdx = allHuts.size();
					int32_t bestSpanLen = INT32_MAX;
					int32_t bestWaterCount = 0;

					for (size_t hj = hi + 1u; hj < allHuts.size(); ++hj)
					{
						if (usedHuts[hj] != 0u)
							continue;

						const CellStruct other = allHuts[hj];
						const int32_t adx = std::abs(static_cast<int32_t>(other.X) - static_cast<int32_t>(hut.X));
						const int32_t ady = std::abs(static_cast<int32_t>(other.Y) - static_cast<int32_t>(hut.Y));
						const int32_t spanLen = std::max(adx, ady);
						const int32_t perpOff = std::min(adx, ady);

						if (perpOff > 4 || spanLen < 4 || spanLen > 160 || spanLen >= bestSpanLen)
							continue;

						int32_t gapCells = 0;
						int32_t waterCells = 0;
						int32_t maxLandRun = 0;
						int32_t curLandRun = 0;

						for (int32_t t = 1; t < spanLen; ++t)
						{
							const CellStruct seg {
								static_cast<short>(hut.X + (static_cast<int32_t>(other.X) - hut.X) * t / spanLen),
								static_cast<short>(hut.Y + (static_cast<int32_t>(other.Y) - hut.Y) * t / spanLen)
							};
							const auto* pSeg = MapClass::Instance.TryGetCellAt(seg);

							if (!pSeg)
								continue;

							const bool isWater = pSeg->LandType == LandType::Water;
							const bool isDeck = GetBridgeDeckKindV2(pSeg) != 0;
							const bool isLand = !isWater && !isDeck
								&& MapClass::Instance.GetMovementZoneType(seg, MovementZone::Normal, false) > 1;

							if (isWater)
								waterCells++;

							if (!isLand)
							{
								gapCells++;
								curLandRun = 0;
							}
							else
							{
								curLandRun++;
								maxLandRun = std::max(maxLandRun, curLandRun);
							}
						}

						if (gapCells >= 2 && maxLandRun <= 4)
						{
							bestSpanLen = spanLen;
							bestPairIdx = hj;
							bestWaterCount = waterCells;
						}
					}

					if (bestPairIdx < allHuts.size())
					{
						const CellStruct other = allHuts[bestPairIdx];
						usedHuts[bestPairIdx] = 1u;
						entry.OtherHutCell = other;
						entry.Center = CellStruct {
							static_cast<short>((hut.X + other.X) / 2),
							static_cast<short>((hut.Y + other.Y) / 2)
						};
						entry.BankA = ResolveNearestLandBankV2(hut, other, nullptr, 6);
						entry.BankB = ResolveNearestLandBankV2(other, hut, nullptr, 6);
						const auto* pMid = MapClass::Instance.TryGetCellAt(entry.Center);
						const auto* pHutCell = MapClass::Instance.TryGetCellAt(hut);
						entry.Low = bestWaterCount > 0 && pMid && pHutCell
							&& std::abs(static_cast<int>(pHutCell->Level) - static_cast<int>(pMid->Level)) <= 1;
						resolved = (entry.BankA != CellStruct::Empty && entry.BankB != CellStruct::Empty);
					}
				}

				// Fallback for single-hut pre-broken bridge: cast cardinal rays across water/canyon up to 160 cells
				if (!resolved)
				{
					static constexpr int32_t RayDirs[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
					int32_t bestGapLen = INT32_MAX;

					for (const auto& rd : RayDirs)
					{
						int32_t gapStart = -1;
						int32_t waterSeen = 0;

						for (int32_t step = 1; step <= 4; ++step)
						{
							const CellStruct c {
								static_cast<short>(hut.X + rd[0] * step),
								static_cast<short>(hut.Y + rd[1] * step)
							};
							const auto* pC = MapClass::Instance.TryGetCellAt(c);

							if (!pC)
								break;

							if (pC->LandType == LandType::Water || !IsPassableLandBankCellV2(c))
							{
								gapStart = step;

								if (pC->LandType == LandType::Water)
									waterSeen++;

								break;
							}
						}

						if (gapStart < 0)
							continue;

						for (int32_t step = gapStart + 1; step <= 160; ++step)
						{
							const CellStruct c {
								static_cast<short>(hut.X + rd[0] * step),
								static_cast<short>(hut.Y + rd[1] * step)
							};

							if (!MapClass::Instance.CoordinatesLegal(c))
								break;

							const auto* pC = MapClass::Instance.TryGetCellAt(c);

							if (!pC)
								break;

							if (pC->LandType == LandType::Water)
								waterSeen++;

							if (step >= gapStart + 2 && IsPassableLandBankCellV2(c))
							{
								if (step < bestGapLen)
								{
									bestGapLen = step;
									entry.BankB = c;
									entry.BankA = ResolveNearestLandBankV2(hut, c, nullptr, 6);
									entry.Center = CellStruct {
										static_cast<short>((hut.X + c.X) / 2),
										static_cast<short>((hut.Y + c.Y) / 2)
									};
									const auto* pHutCell = MapClass::Instance.TryGetCellAt(hut);
									entry.Low = waterSeen > 0 && pHutCell
										&& std::abs(static_cast<int>(pHutCell->Level) - static_cast<int>(pC->Level)) <= 1;
									resolved = (entry.BankA != CellStruct::Empty);
								}

								break;
							}
						}
					}
				}

				if (entry.BankA == CellStruct::Empty)
					entry.BankA = ResolveNearestLandBankV2(hut, entry.BankB, nullptr, 6);

				if (entry.BankB == CellStruct::Empty)
					entry.BankB = entry.BankA;

				BridgeCatalog.push_back(entry);
			}

			std::sort(BridgeCatalog.begin(), BridgeCatalog.end(), [](const V2BridgeCatalogEntry& a, const V2BridgeCatalogEntry& b)
			{
				if (a.Center.Y != b.Center.Y)
					return a.Center.Y < b.Center.Y;

				return a.Center.X < b.Center.X;
			});
		}

		void EnsureWaterCatalog() noexcept
		{
			const int32_t now = Unsorted::CurrentFrame;

			if (WaterCatalogSerial == SpatialMatchSerial && (now - WaterCatalogFrame) < 900)
				return;

			WaterCatalogSerial = SpatialMatchSerial;
			WaterCatalogFrame = now;
			WaterZoneSizes.clear();
			LargestWaterZone = 0;
			TotalPlayableCells = 0;
			TotalUsefulWaterCells = 0;

			const LTRBStruct bounds = SafeMapBounds();

			for (int32_t y = bounds.Top; y <= bounds.Bottom; y += 2)
			{
				for (int32_t x = bounds.Left; x <= bounds.Right; x += 2)
				{
					const CellStruct c { static_cast<short>(x), static_cast<short>(y) };
					const auto* pCell = MapClass::Instance.TryGetCellAt(c);

					if (!pCell)
						continue;

					TotalPlayableCells += 4;

					if (pCell->LandType != LandType::Water)
						continue;

					const int32_t wz = MapClass::Instance.GetMovementZoneType(c, MovementZone::Water, false);

					if (wz > 1)
						WaterZoneSizes[wz] += 4;
				}
			}

			if (TotalPlayableCells < 1)
				TotalPlayableCells = 1;

			for (const auto& [wz, cells] : WaterZoneSizes)
			{
				if (cells > LargestWaterZone)
					LargestWaterZone = cells;
			}

			for (const auto& [wz, cells] : WaterZoneSizes)
			{
				if (cells >= 150 && cells * 5 >= LargestWaterZone)
					TotalUsefulWaterCells += cells;
			}
		}

		bool IsUsefulWaterZoneV2(int32_t wz) noexcept
		{
			auto const it = WaterZoneSizes.find(wz);

			if (it == WaterZoneSizes.end())
				return false;

			return it->second >= 150 && it->second * 5 >= LargestWaterZone;
		}

		int32_t FindNearestUsefulWaterZone(CellStruct center) noexcept
		{
			// 16 compass rays out to 30 cells so nodes near the center of large islands
			// (e.g. island_exp.map / S22, 30-50 cells wide) reliably detect their surrounding sea.
			static constexpr int32_t Dirs[16][2] = {
				{ 2, 0 }, { -2, 0 }, { 0, 2 }, { 0, -2 },
				{ 2, 2 }, { 2, -2 }, { -2, 2 }, { -2, -2 },
				{ 2, 1 }, { 2, -1 }, { -2, 1 }, { -2, -1 },
				{ 1, 2 }, { -1, 2 }, { 1, -2 }, { -1, -2 }
			};
			static constexpr int32_t Scales[10] = { 1, 2, 3, 4, 5, 7, 9, 11, 13, 15 };

			for (const int32_t sc : Scales)
			{
				for (const auto& d : Dirs)
				{
					const CellStruct c {
						static_cast<short>(center.X + d[0] * sc),
						static_cast<short>(center.Y + d[1] * sc)
					};
					const auto* pCell = MapClass::Instance.TryGetCellAt(c);

					if (!pCell || pCell->LandType != LandType::Water)
						continue;

					const int32_t wz = MapClass::Instance.GetMovementZoneType(c, MovementZone::Water, false);

					if (IsUsefulWaterZoneV2(wz))
						return wz;
				}
			}

			return -1;
		}

		bool IsPassableRouteCell(CellStruct cell) noexcept
		{
			const auto* pCell = MapClass::Instance.TryGetCellAt(cell);

			if (!pCell)
				return false;

			if (pCell->ContainsBridge())
				return true;

			return pCell->LandType != LandType::Water && pCell->LandType != LandType::Rock && pCell->LandType != LandType::Wall;
		}

		int16_t MeasureChokeScoreQ10(CellStruct cell) noexcept
		{
			static constexpr int32_t Dirs[4][2] = { { 1, 0 }, { 0, 1 }, { 1, 1 }, { 1, -1 } };
			int32_t width = 15;

			for (const auto& dir : Dirs)
			{
				int32_t span = 1;

				for (int32_t sign = -1; sign <= 1; sign += 2)
				{
					for (int32_t k = 1; k <= 7; ++k)
					{
						const CellStruct c {
							static_cast<short>(cell.X + dir[0] * k * sign),
							static_cast<short>(cell.Y + dir[1] * k * sign)
						};

						if (!IsPassableRouteCell(c))
							break;

						span++;
					}
				}

				if (span < width)
					width = span;
			}

			bool hasRamp = false;

			if (const auto* pCenter = MapClass::Instance.TryGetCellAt(cell))
				hasRamp = (pCenter->SlopeIndex != 0);

			int32_t score = (15 - width) * ACT_ONE / 14;

			if (hasRamp)
				score += 128;

			return ClampQ10(score);
		}

		int32_t DecayedHeat(const V2RouteBucket& bucket, int32_t now) noexcept
		{
			const int32_t steps = (now - bucket.Frame) / RouteDecayFrames;

			if (steps <= 0)
				return bucket.Heat;

			if (steps >= 48)
				return 0;

			int32_t heat = bucket.Heat;

			for (int32_t i = 0; i < steps && heat > 0; ++i)
				heat = heat * 15 / 16;

			return heat;
		}

		void DepositRouteHeat(V2HouseMemory& mem, CellStruct cell, int32_t weight, int32_t now) noexcept
		{
			const int32_t key = RouteBucketKey(cell);

			if (key < 0 || weight <= 0)
				return;

			auto& bucket = mem.RouteBuckets[key];

			if (bucket.Frame <= 0)
				bucket.Frame = now;
			else
				bucket.Heat = DecayedHeat(bucket, now);

			bucket.Frame = now;
			bucket.Heat = std::min<int32_t>(bucket.Heat + weight, 1 << 18);
			bucket.RepCell = cell;
		}

		V2HouseMemory& GetHouseMemory(const HouseClass* pHouse) noexcept
		{
			const int32_t hIdx = ClampHouseIdx(pHouse);
			auto& mem = HouseMemories[static_cast<size_t>(hIdx >= 0 ? hIdx : 0)];

			if (mem.MatchSerial != SpatialMatchSerial)
			{
				mem.MatchSerial = SpatialMatchSerial;
				mem.SeenEnemyBuildings.clear();
				mem.EnemySightings.clear();
				mem.RouteBuckets.clear();
				mem.PathDead.clear();
				mem.BridgeKnown.clear();
				mem.ScoutedStartMask = 0u;
			}

			return mem;
		}

		void GetWeaponReaches(const TechnoTypeClass* pType, int32_t& outGndReach, int32_t& outAirReach) noexcept
		{
			outGndReach = 0;
			outAirReach = 0;

			if (!pType)
				return;

			for (size_t i = 0; i < 2; ++i)
			{
				const auto& ws = pType->GetWeapon(i, false);
				const auto* pW = ws.WeaponType;

				if (GetEffectiveWeaponDamageV2(pW) <= 0)
					continue;

				const int32_t cells = std::clamp(pW->Range / Unsorted::LeptonsPerCell, 0, 16);

				if (!pW->Projectile || pW->Projectile->AG)
					outGndReach = std::max(outGndReach, cells);

				if (pW->Projectile && pW->Projectile->AA)
					outAirReach = std::max(outAirReach, cells);
			}
		}

		uint8_t ClassifyEnemyCategory(const TechnoClass* pTech) noexcept
		{
			const auto* pType = pTech ? pTech->GetTechnoType() : nullptr;

			if (!pType)
				return 1u;

			if (pTech->WhatAmI() == AbstractType::Aircraft || pType->JumpJet || pType->MovementZone == MovementZone::Fly
				|| pType->ConsideredAircraft)
			{
				return 4u;
			}

			if (pType->Naval)
				return 3u;

			if (pTech->WhatAmI() == AbstractType::Infantry)
				return 0u;

			const auto& ws0 = pType->GetWeapon(0, false);

			if (ws0.WeaponType && ws0.WeaponType->Range >= 8 * Unsorted::LeptonsPerCell
				&& (!ws0.WeaponType->Projectile || ws0.WeaponType->Projectile->AG))
			{
				return 2u;
			}

			return 1u;
		}

		bool HasHouseOrAllySensorV2(const HouseClass* pHouse, const CellClass* pCell, bool disguiseSensor) noexcept
		{
			if (!pHouse || !pCell)
				return false;

			if (pHouse->ArrayIndex >= 0 && pHouse->ArrayIndex < 0x18)
			{
				const unsigned int idx = static_cast<unsigned int>(pHouse->ArrayIndex);

				if (disguiseSensor ? pCell->DisguiseSensors_InclHouse(idx) : pCell->Sensors_InclHouse(idx))
					return true;
			}

			for (const auto* pAlly : HouseClass::Array)
			{
				if (!pAlly || pAlly == pHouse || pAlly->Defeated || pAlly->IsNeutral()
					|| !pHouse->IsAlliedWith(pAlly) || pAlly->ArrayIndex < 0 || pAlly->ArrayIndex >= 0x18)
				{
					continue;
				}

				const unsigned int aIdx = static_cast<unsigned int>(pAlly->ArrayIndex);

				if (disguiseSensor ? pCell->DisguiseSensors_InclHouse(aIdx) : pCell->Sensors_InclHouse(aIdx))
					return true;
			}

			return false;
		}

		bool IsHostileTechnoHiddenV2(const HouseClass* pHouse, const TechnoClass* pTech) noexcept
		{
			if (!pHouse || !pTech)
				return true;

			const CellClass* const pCell = MapClass::Instance.TryGetCellAt(pTech->GetMapCoords());

			if (pTech->CloakState == CloakState::Cloaked && !HasHouseOrAllySensorV2(pHouse, pCell, false))
				return true;

			if (pTech->Disguised && !HasHouseOrAllySensorV2(pHouse, pCell, true))
				return true;

			return false;
		}

		void UpdateHouseIntelAndMemory(const HouseClass* pHouse, V2SpatialGraph& graph, V2HouseMemory& mem) noexcept
		{
			const int32_t now = Unsorted::CurrentFrame;
			EnsureBridgeCatalog();

			if (mem.BridgeKnown.size() != BridgeCatalog.size())
				mem.BridgeKnown.assign(BridgeCatalog.size(), -1);

			int32_t knownBroken = 0;

			for (size_t s = 0; s < BridgeCatalog.size(); ++s)
			{
				const auto& span = BridgeCatalog[s];
				const bool seen = IsCellKnownToV2(pHouse, span.HutCell)
					|| (span.OtherHutCell != CellStruct::Empty && IsCellKnownToV2(pHouse, span.OtherHutCell))
					|| IsCellKnownToV2(pHouse, span.Center);

				if (seen)
				{
					const bool destroyed = MapClass::Instance.IsLinkedBridgeDestroyed(span.HutCell)
						|| (span.OtherHutCell != CellStruct::Empty && MapClass::Instance.IsLinkedBridgeDestroyed(span.OtherHutCell));
					const int8_t nextState = destroyed ? 1 : 0;

					if (mem.BridgeKnown[s] >= 0 && mem.BridgeKnown[s] != nextState)
					{
						NeuralTacticalEvent ev {};
						ev.Frame = static_cast<uint32_t>(now);
						ev.EventKind = static_cast<uint8_t>(NeuralTacticalEventKind::BridgeStateChanged);
						ev.NodeIndex = FindNearestSpatialNode(graph, span.Center);
						ev.TargetOwner = -1;
						ev.PrimaryRole = INVALID_ROLE;
						ev.OutcomeFlags = nextState == 1 ? OutcomeFailed : OutcomeSuccess;
						RecordTacticalEvent(pHouse, ev, span.Center);
					}

					mem.BridgeKnown[s] = nextState;
				}

				if (mem.BridgeKnown[s] == 1)
					knownBroken++;
			}

			// Refresh fog-fair sightings and known buildings in one scan
			std::unordered_set<DWORD> seenNow;
			std::unordered_set<DWORD> seenBldsNow;
			bool anyNavalEnemy = false;
			bool anyAirEnemy = false;
			bool bridgeContested = false;

			for (const auto* pTech : TechnoClass::Array)
			{
				if (!pTech || pTech->InLimbo || !pTech->IsAlive || !pTech->Owner)
					continue;

				const auto* pOwner = pTech->Owner;

				if (pOwner == pHouse || pHouse->IsAlliedWith(pOwner) || pOwner->IsNeutral() || NeuralAI::IsSpectatorHouse(pOwner))
					continue;

				const CellStruct cell = pTech->GetMapCoords();
				const bool cellKnown = IsCellKnownToV2(pHouse, cell);

				if (pTech->WhatAmI() == AbstractType::Building)
				{
					const auto* const pBldTech = static_cast<const BuildingClass*>(pTech);

					if (cellKnown && pBldTech->Type && !IsPhantomLogicBuildingTypeV2(pBldTech->Type)
						&& !IsHostileTechnoHiddenV2(pHouse, pTech))
					{
						seenBldsNow.insert(pTech->UniqueID);
						auto& eb = mem.SeenEnemyBuildings[pTech->UniqueID];
						eb.Type = pBldTech->Type;
						eb.LastCell = cell;
						eb.OwnerIndex = static_cast<int8_t>(std::clamp(pOwner->ArrayIndex, -1, 31));
						eb.OnBridge = pBldTech->OnBridge ? 1u : 0u;
						eb.LastSeenFrame = now;

						if (pOwner->ArrayIndex >= 0 && pOwner->ArrayIndex < 32)
							graph.Intel.ScoutedEnemyMask |= (1u << pOwner->ArrayIndex);
					}

					continue;
				}

				if (!cellKnown || IsHostileTechnoHiddenV2(pHouse, pTech))
					continue;

				seenNow.insert(pTech->UniqueID);

				if (pOwner->ArrayIndex >= 0 && pOwner->ArrayIndex < 32)
					graph.Intel.ScoutedEnemyMask |= (1u << pOwner->ArrayIndex);

				const auto* pType = pTech->GetTechnoType();
				const int32_t combatVal = GetCombatValueV2(pType, false);

				if (combatVal <= 0)
					continue;

				const int32_t distHome = ChebDistCells(cell, graph.HomeAnchor);
				const bool nearBase = distHome <= 20;
				const uint8_t cat = ClassifyEnemyCategory(pTech);

				if (cat == 3u)
					anyNavalEnemy = true;

				if (cat == 4u)
					anyAirEnemy = true;

				if (pTech->OnBridge)
					bridgeContested = true;

				auto& s = mem.EnemySightings[pTech->UniqueID];
				const bool hadPrev = s.LastSeenFrame >= 0 && (now - s.LastSeenFrame) <= 450;
				const int32_t prevDist = hadPrev ? ChebDistCells(s.LastCoords, graph.HomeAnchor) : distHome;

				s.LastCoords = cell;
				s.LastSeenFrame = now;
				s.Value = combatVal;
				s.OwnerIndex = static_cast<int8_t>(std::clamp(pOwner->ArrayIndex, -1, 31));
				s.Category = cat;
				s.AntiAir = GetCombatValueV2(pType, true) > 0 ? 1u : 0u;
				s.NearBase = s.NearBase || nearBase ? 1u : 0u;
				GetWeaponReaches(pType, s.GroundReach, s.AirReach);

				if (cat != 3u && cat != 4u && distHome <= 48 && (!hadPrev || distHome < prevDist))
				{
					const int32_t heatWeight = std::clamp(pType ? pType->Cost / 10 : 10, 5, 250);
					DepositRouteHeat(mem, cell, heatWeight, now);
				}
			}

			// Evict cached enemy buildings ONLY when LastCell is currently visible and the hostile building
			// is gone, when LastCell has been reshrouded, or when the cached owner house is eliminated/allied.
			for (auto it = mem.SeenEnemyBuildings.begin(); it != mem.SeenEnemyBuildings.end();)
			{
				if (seenBldsNow.contains(it->first))
				{
					++it;
					continue;
				}

				const auto& eb = it->second;
				const HouseClass* pCachedOwner = (eb.OwnerIndex >= 0 && eb.OwnerIndex < HouseClass::Array.Count)
					? HouseClass::Array.GetItem(eb.OwnerIndex)
					: nullptr;
				const bool ownerInvalid = !pCachedOwner || pCachedOwner->Defeated
					|| pCachedOwner == pHouse || pHouse->IsAlliedWith(pCachedOwner) || pCachedOwner->IsNeutral();
				const bool verifiedGone = IsCellKnownToV2(pHouse, eb.LastCell);
				const bool reshrouded = !IsCellExploredByV2(pHouse, eb.LastCell);

				if (!eb.Type || ownerInvalid || verifiedGone || reshrouded)
					it = mem.SeenEnemyBuildings.erase(it);
				else
					++it;
			}

			// Retire sightings ONLY by age or when LastCoords is currently known and a non-aircraft unit is absent.
			// Enemy aircraft (Category == 4) exit vision at high speed to reload at airfields and never stay parked
			// on their last visible edge cell, so verifiedGone must not erase them 1 frame after a bombing run.
			for (auto it = mem.EnemySightings.begin(); it != mem.EnemySightings.end();)
			{
				const int32_t age = now - it->second.LastSeenFrame;
				const bool verifiedGone = it->second.Category != 4u
					&& !seenNow.contains(it->first)
					&& IsCellKnownToV2(pHouse, it->second.LastCoords);

				if (age < 0 || age > EnemySightingMemoryFrames || verifiedGone)
					it = mem.EnemySightings.erase(it);
				else
					++it;
			}

			// Prune old route heat buckets and dead-path entries
			for (auto it = mem.RouteBuckets.begin(); it != mem.RouteBuckets.end();)
			{
				if (DecayedHeat(it->second, now) < 4)
					it = mem.RouteBuckets.erase(it);
				else
					++it;
			}

			for (auto it = mem.PathDead.begin(); it != mem.PathDead.end();)
			{
				if (now >= it->second.DeadUntil)
					it = mem.PathDead.erase(it);
				else
					++it;
			}

			// Update scouted start waypoints mask
			if (ScenarioClass::Instance)
			{
				for (int32_t i = 0; i < MaxStartWaypoints; ++i)
				{
					if ((mem.ScoutedStartMask & (1u << i)) != 0u || !ScenarioClass::Instance->IsDefinedWaypoint(i))
						continue;

					const CellStruct st = ScenarioClass::Instance->GetWaypointCoords(i);

					if (st == CellStruct::Empty)
						continue;

					if (DistSqCells(st, graph.HomeAnchor) <= 64 || IsCellKnownToV2(pHouse, st))
						mem.ScoutedStartMask |= (1u << i);
				}
			}

			// Summarize enemy intel
			std::array<int32_t, MAX_HOUSES> houseArmy {};
			int32_t catVals[5] {};
			int32_t totalEnemyVal = 0;
			int32_t airThreat = 0;
			int32_t rushPressure = 0;

			for (const auto& [uid, s] : mem.EnemySightings)
			{
				(void)uid;
				const int32_t age = now - s.LastSeenFrame;
				const int32_t w = s.Value * (EnemySightingMemoryFrames - age) / EnemySightingMemoryFrames;

				if (w <= 0)
					continue;

				if (s.Category < 5u)
					catVals[s.Category] += w;

				totalEnemyVal += w;

				if (s.OwnerIndex >= 0 && s.OwnerIndex < static_cast<int8_t>(MAX_HOUSES))
					houseArmy[static_cast<size_t>(s.OwnerIndex)] += w;

				if (s.Category == 4u && age <= AirThreatMemoryFrames)
					airThreat += s.Value * (AirThreatMemoryFrames - age) / AirThreatMemoryFrames;

				if (s.NearBase && now <= 13500)
					rushPressure += w;
			}

			int32_t knownBlds = 0;
			int32_t knownDefs = 0;
			int32_t knownAADefs = 0;

			for (const auto& [uid, eb] : mem.SeenEnemyBuildings)
			{
				(void)uid;

				if (!eb.Type || IsPhantomLogicBuildingTypeV2(eb.Type))
					continue;

				knownBlds++;

				if (eb.Type->IsBaseDefense)
				{
					knownDefs++;

					if (GetCombatValueV2(eb.Type, true) > 0)
						knownAADefs++;
				}

				if (eb.OwnerIndex >= 0 && eb.OwnerIndex < static_cast<int8_t>(MAX_HOUSES))
					houseArmy[static_cast<size_t>(eb.OwnerIndex)] += 20;
			}

			int32_t bestEnemyVal = 0;
			int32_t primaryEnemy = -1;

			for (int32_t e = 0; e < static_cast<int32_t>(MAX_HOUSES); ++e)
			{
				if (houseArmy[static_cast<size_t>(e)] > bestEnemyVal)
				{
					bestEnemyVal = houseArmy[static_cast<size_t>(e)];
					primaryEnemy = e;
				}
			}

			graph.Intel.StrongestEnemyArmyVal = bestEnemyVal;
			graph.Intel.PrimaryEnemyHouseIndex = primaryEnemy;
			graph.Intel.KnownEnemyBuildings = knownBlds;
			graph.Intel.KnownEnemyDefenses = knownDefs;
			graph.Intel.KnownEnemyAADefenses = knownAADefs;

			for (int32_t c = 0; c < 5; ++c)
				graph.Intel.EnemyCategoryVal[c] = catVals[c];

			graph.Intel.EnemyTotalVal = totalEnemyVal;
			graph.Intel.EnemyAirThreatVal = airThreat;
			graph.Intel.RushPressure = rushPressure;
			graph.Intel.KnownBrokenBridges = knownBroken;
			graph.Intel.TotalBridgeSpans = static_cast<int32_t>(BridgeCatalog.size());
			graph.Intel.BridgeContested = bridgeContested ? 1u : 0u;
			graph.Intel.NavalCombatActive = anyNavalEnemy ? 1u : 0u;
			graph.Intel.AirCombatActive = (anyAirEnemy || airThreat > 0) ? 1u : 0u;
		}

		void BuildDangerGrid(const HouseClass* pHouse, const V2HouseMemory& mem, const LTRBStruct& bounds) noexcept
		{
			auto& grid = DangerScratch;
			grid.Left = bounds.Left;
			grid.Top = bounds.Top;
			grid.Width = std::max<int32_t>(1, ((bounds.Right - bounds.Left) >> DangerBlockShift) + 1);
			grid.Height = std::max<int32_t>(1, ((bounds.Bottom - bounds.Top) >> DangerBlockShift) + 1);
			const size_t n = static_cast<size_t>(grid.Width) * static_cast<size_t>(grid.Height);
			grid.GroundDanger.assign(n, 0);
			grid.AirDanger.assign(n, 0);

			auto splat = [&](CellStruct cell, int32_t reach, int32_t weight, std::vector<int32_t>& dst)
			{
				if (reach <= 0 || weight <= 0)
					return;

				const int32_t span = (reach >> DangerBlockShift) + 1;
				const int32_t cx = (static_cast<int32_t>(cell.X) - grid.Left) >> DangerBlockShift;
				const int32_t cy = (static_cast<int32_t>(cell.Y) - grid.Top) >> DangerBlockShift;

				for (int32_t by = std::max<int32_t>(0, cy - span); by <= std::min<int32_t>(grid.Height - 1, cy + span); ++by)
				{
					const int32_t cellY = grid.Top + (by << DangerBlockShift) + 2;

					for (int32_t bx = std::max<int32_t>(0, cx - span); bx <= std::min<int32_t>(grid.Width - 1, cx + span); ++bx)
					{
						const int32_t cellX = grid.Left + (bx << DangerBlockShift) + 2;
						const int32_t dx = cellX - static_cast<int32_t>(cell.X);
						const int32_t dy = cellY - static_cast<int32_t>(cell.Y);
						const int32_t d = static_cast<int32_t>(ISqrt64(static_cast<uint64_t>(dx * dx + dy * dy)));

						if (d < reach)
							dst[static_cast<size_t>(by) * static_cast<size_t>(grid.Width) + static_cast<size_t>(bx)] += (reach - d) * weight;
					}
				}
			};

			for (const auto& [uid, eb] : mem.SeenEnemyBuildings)
			{
				(void)uid;

				if (!eb.Type || IsPhantomLogicBuildingTypeV2(eb.Type))
					continue;

				int32_t gReach = 0;
				int32_t aReach = 0;
				GetWeaponReaches(eb.Type, gReach, aReach);

				if (gReach > 0)
					splat(eb.LastCell, gReach + 2, 6, grid.GroundDanger);

				if (aReach > 0)
					splat(eb.LastCell, aReach + 2, 6, grid.AirDanger);
			}

			const int32_t now = Unsorted::CurrentFrame;

			for (const auto& [uid, s] : mem.EnemySightings)
			{
				(void)uid;
				const int32_t age = now - s.LastSeenFrame;

				if (age < 0 || age > DangerSightingFrames)
					continue;

				const int32_t w = std::max<int32_t>(1, 3 * (DangerSightingFrames - age) / DangerSightingFrames);

				if (s.GroundReach > 0 && s.Category != 4u)
					splat(s.LastCoords, s.GroundReach + 1, w, grid.GroundDanger);

				if (s.AirReach > 0)
					splat(s.LastCoords, s.AirReach + 1, w, grid.AirDanger);
			}
		}

		int32_t SampleDangerGrid(const std::vector<int32_t>& buf, CellStruct cell) noexcept
		{
			const auto& grid = DangerScratch;

			if (buf.empty())
				return 0;

			const int32_t bx = std::clamp((static_cast<int32_t>(cell.X) - grid.Left) >> DangerBlockShift, 0, grid.Width - 1);
			const int32_t by = std::clamp((static_cast<int32_t>(cell.Y) - grid.Top) >> DangerBlockShift, 0, grid.Height - 1);
			return buf[static_cast<size_t>(by) * static_cast<size_t>(grid.Width) + static_cast<size_t>(bx)];
		}

		bool IsPathDeadNear(const V2HouseMemory& mem, CellStruct cell, int32_t now) noexcept
		{
			for (const auto& [key, entry] : mem.PathDead)
			{
				if (now >= entry.DeadUntil)
					continue;

				const CellStruct c {
					static_cast<short>(((key & 0xFF) << PathDeadGridShift) + 4),
					static_cast<short>(((key >> 8) << PathDeadGridShift) + 4)
				};

				if (DistSqCells(c, cell) <= 64)
					return true;
			}

			return false;
		}

		CellStruct ResolveHomeAnchor(const HouseClass* pHouse, CellStruct prevAnchor, CellStruct mapCenter) noexcept
		{
			if (prevAnchor != CellStruct::Empty)
			{
				for (const auto* pBld : pHouse->Buildings)
				{
					if (pBld && pBld->IsAlive && !pBld->InLimbo && DistSqCells(pBld->GetMapCoords(), prevAnchor) <= 144)
						return prevAnchor;
				}
			}

			CellStruct bestYard = CellStruct::Empty;
			DWORD bestUid = 0xFFFFFFFFu;

			for (const auto* pYard : pHouse->ConYards)
			{
				if (pYard && pYard->IsAlive && !pYard->InLimbo && pYard->UniqueID < bestUid)
				{
					bestUid = pYard->UniqueID;
					bestYard = pYard->GetMapCoords();
				}
			}

			if (bestYard != CellStruct::Empty)
				return bestYard;

			if (pHouse->BaseCenter != CellStruct::Empty)
				return pHouse->BaseCenter;

			if (pHouse->BaseSpawnCell != CellStruct::Empty)
				return pHouse->BaseSpawnCell;

			int64_t sumX = 0;
			int64_t sumY = 0;
			int32_t cnt = 0;

			for (const auto* pBld : pHouse->Buildings)
			{
				if (pBld && pBld->IsAlive && !pBld->InLimbo)
				{
					const CellStruct bc = pBld->GetMapCoords();
					sumX += bc.X;
					sumY += bc.Y;
					cnt++;
				}
			}

			if (cnt > 0)
				return CellStruct { static_cast<short>(sumX / cnt), static_cast<short>(sumY / cnt) };

			return mapCenter;
		}

		void SetupCanonicalFrame(const HouseClass* pHouse, V2SpatialGraph& graph) noexcept
		{
			const LTRBStruct bounds = SafeMapBounds();
			graph.MapLeft = bounds.Left;
			graph.MapTop = bounds.Top;
			graph.MapWidth = std::max<int32_t>(1, bounds.Right - bounds.Left);
			graph.MapHeight = std::max<int32_t>(1, bounds.Bottom - bounds.Top);
			graph.MapDiag = std::max<int32_t>(16, static_cast<int32_t>(ISqrt64(
				static_cast<uint64_t>(graph.MapWidth) * static_cast<uint64_t>(graph.MapWidth)
				+ static_cast<uint64_t>(graph.MapHeight) * static_cast<uint64_t>(graph.MapHeight))));
			graph.MapCenter = CellStruct {
				static_cast<short>((bounds.Left + bounds.Right) / 2),
				static_cast<short>((bounds.Top + bounds.Bottom) / 2)
			};

			graph.HomeAnchor = ResolveHomeAnchor(pHouse, graph.HomeAnchor, graph.MapCenter);
			graph.HomeGroundZone = MapClass::Instance.GetMovementZoneType(graph.HomeAnchor, MovementZone::Normal, false);

			const int32_t vx = static_cast<int32_t>(graph.MapCenter.X) - static_cast<int32_t>(graph.HomeAnchor.X);
			const int32_t vy = static_cast<int32_t>(graph.MapCenter.Y) - static_cast<int32_t>(graph.HomeAnchor.Y);

			if (std::abs(vx) + std::abs(vy) >= 4)
			{
				const int32_t vlen = std::max<int32_t>(1, static_cast<int32_t>(ISqrt64(
					static_cast<uint64_t>(static_cast<int64_t>(vx) * vx + static_cast<int64_t>(vy) * vy))));
				graph.FwdX_Q10 = static_cast<int32_t>(RoundDivide64(static_cast<int64_t>(vx) * ACT_ONE, vlen));
				graph.FwdY_Q10 = static_cast<int32_t>(RoundDivide64(static_cast<int64_t>(vy) * ACT_ONE, vlen));
			}
			else
			{
				graph.FwdX_Q10 = ACT_ONE;
				graph.FwdY_Q10 = 0;
			}

			graph.RightX_Q10 = -graph.FwdY_Q10;
			graph.RightY_Q10 = graph.FwdX_Q10;
		}

		struct RawAnchor
		{
			CellStruct Cell { CellStruct::Empty };
			uint16_t AnchorFlags { 0u };
			uint8_t Tier { 9u };
			int32_t Score { 0 };
			int8_t PrimaryOwner { -1 };
			int16_t BridgeSpanIdx { -1 };
			int32_t OreBlockKey { -1 };
		};

		void RebuildGraphAnchorsAndEdges(const HouseClass* pHouse, V2SpatialGraph& graph, const V2HouseMemory& mem) noexcept
		{
			struct OldNodeCarryover
			{
				CellStruct Cell { CellStruct::Empty };
				int32_t UnderAttackUrgency { 0 };
				int32_t ActiveTaskPower { 0 };
				int32_t ActiveTaskCount { 0 };
			};

			std::array<OldNodeCarryover, MAX_SPATIAL_NODES> prevCarry {};
			const uint8_t prevNodeCount = std::min<uint8_t>(graph.NodeCount, MAX_SPATIAL_NODES);

			for (uint8_t i = 0u; i < prevNodeCount; ++i)
			{
				prevCarry[i].Cell = CellStruct { graph.NodeMeta[i].CellX, graph.NodeMeta[i].CellY };
				prevCarry[i].UnderAttackUrgency = graph.NodeStats[i].OwnUnderAttackUrgency;
				prevCarry[i].ActiveTaskPower = graph.NodeStats[i].ActiveTaskPower;
				prevCarry[i].ActiveTaskCount = graph.NodeStats[i].ActiveTaskCount;
			}

			SetupCanonicalFrame(pHouse, graph);
			EnsureBridgeCatalog();
			EnsureWaterCatalog();

			const int32_t now = Unsorted::CurrentFrame;
			const auto& oreMem = GetHouseOreMemory(pHouse);

			std::vector<RawAnchor> raw;
			raw.reserve(128u);

			// Tier 0: Pinned Own Primary Base (Node 0)
			raw.push_back({ graph.HomeAnchor, AnchorOwnBase, 0u, 1000000,
				static_cast<int8_t>(ClampHouseIdx(pHouse)), -1, -1 });

			// Tier 1: Secondary own outposts beyond 16 cells from HomeAnchor
			for (const auto* pBld : pHouse->Buildings)
			{
				if (!pBld || pBld->InLimbo || !pBld->IsAlive || !pBld->Type
					|| pBld->Type->InvisibleInGame)
				{
					continue;
				}

				if (!pBld->Type->ConstructionYard && !pBld->Type->Refinery && pBld->Type->Factory == AbstractType::None)
					continue;

				const CellStruct bc = pBld->GetMapCoords();

				if (DistSqCells(bc, graph.HomeAnchor) <= 256)
					continue;

				const int32_t sc = 5000 + (pBld->Type->ConstructionYard ? 2000 : 500);
				raw.push_back({ bc, AnchorOwnBase, 1u, sc, static_cast<int8_t>(ClampHouseIdx(pHouse)), -1, -1 });
			}

			// Tier 1 (team BuildOffAlly): expose distant allied build hubs so the neural policy can expand or fortify off allies
			if (GameModeOptionsClass::Instance.BuildOffAlly)
			{
				for (const auto* pBld : BuildingClass::Array)
				{
					if (!pBld || pBld->InLimbo || !pBld->IsAlive || !pBld->Type || !pBld->Owner)
						continue;

					if (pBld->Owner == pHouse || !pHouse->IsAlliedWith(pBld->Owner) || pBld->Owner->IsNeutral())
						continue;

					if (!pBld->Type->EligibileForAllyBuilding)
						continue;

					if (!pBld->Type->ConstructionYard && !pBld->Type->BaseNormal && !BuildingTypeExt::IsAIBaseNormal(pBld->Type))
						continue;

					const CellStruct bc = pBld->GetMapCoords();

					if (DistSqCells(bc, graph.HomeAnchor) <= 256)
						continue;

					const int32_t sc = pBld->Type->ConstructionYard ? 3900 : 3700;
					raw.push_back({ bc, AnchorOwnBase, 1u, sc, static_cast<int8_t>(ClampHouseIdx(pBld->Owner)), -1, -1 });
				}
			}

			// Tier 2: Fog-fair known enemy bases and expansion clusters from cached last-seen intel
			std::array<int64_t, MAX_HOUSES> eSumX {};
			std::array<int64_t, MAX_HOUSES> eSumY {};
			std::array<int32_t, MAX_HOUSES> eCnt {};
			std::vector<const V2SeenEnemyBuilding*> knownEnemyBlds;
			knownEnemyBlds.reserve(mem.SeenEnemyBuildings.size());

			bool anyKnownEnemyOnHomeLand = false;

			for (const auto& [uid, eb] : mem.SeenEnemyBuildings)
			{
				(void)uid;

				if (!eb.Type || IsPhantomLogicBuildingTypeV2(eb.Type))
					continue;

				knownEnemyBlds.push_back(&eb);

				if (graph.HomeGroundZone > 1)
				{
					const int32_t bz = MapClass::Instance.GetMovementZoneType(eb.LastCell, MovementZone::Normal, eb.OnBridge != 0u);

					if (bz == graph.HomeGroundZone)
						anyKnownEnemyOnHomeLand = true;
				}

				if (eb.OwnerIndex >= 0 && eb.OwnerIndex < static_cast<int8_t>(MAX_HOUSES))
				{
					const size_t oi = static_cast<size_t>(eb.OwnerIndex);
					eSumX[oi] += eb.LastCell.X;
					eSumY[oi] += eb.LastCell.Y;
					eCnt[oi]++;
				}
			}

			for (int32_t oi = 0; oi < static_cast<int32_t>(MAX_HOUSES); ++oi)
			{
				if (eCnt[static_cast<size_t>(oi)] <= 0)
					continue;

				const CellStruct centroid {
					static_cast<short>(eSumX[static_cast<size_t>(oi)] / eCnt[static_cast<size_t>(oi)]),
					static_cast<short>(eSumY[static_cast<size_t>(oi)] / eCnt[static_cast<size_t>(oi)])
				};
				const int32_t sc = 4000 + eCnt[static_cast<size_t>(oi)] * 150
					+ (oi == graph.Intel.PrimaryEnemyHouseIndex ? 1000 : 0);
				raw.push_back({ centroid, AnchorEnemyBase, 2u, sc, static_cast<int8_t>(oi), -1, -1 });
			}

			const bool exposeAllKnownEnemyBlds = knownEnemyBlds.size() <= 4u;

			// Sort known enemy buildings deterministically so every separated visible enemy mini-base
			// (even a small non-factory cluster of Power Plants / Defenses / Tech on a corner or island)
			// gets its own dedicated Tier-2 AnchorEnemyBase node instead of disappearing into a distant centroid.
			std::sort(knownEnemyBlds.begin(), knownEnemyBlds.end(), [](const V2SeenEnemyBuilding* a, const V2SeenEnemyBuilding* b)
			{
				const int32_t pa = (a->Type->ConstructionYard ? 4 : 0)
					+ (a->Type->Factory != AbstractType::None ? 3 : 0)
					+ (a->Type->Refinery ? 2 : 0)
					+ (a->Type->Naval ? 1 : 0);
				const int32_t pb = (b->Type->ConstructionYard ? 4 : 0)
					+ (b->Type->Factory != AbstractType::None ? 3 : 0)
					+ (b->Type->Refinery ? 2 : 0)
					+ (b->Type->Naval ? 1 : 0);

				if (pa != pb)
					return pa > pb;

				if (a->LastCell.Y != b->LastCell.Y)
					return a->LastCell.Y < b->LastCell.Y;

				return a->LastCell.X < b->LastCell.X;
			});

			std::vector<CellStruct> emittedEnemyClusters;
			emittedEnemyClusters.reserve(8u);

			for (const auto* pEb : knownEnemyBlds)
			{
				const CellStruct bc = pEb->LastCell;
				auto const pBldCell = MapClass::Instance.TryGetCellAt(bc);
				const bool inWater = pEb->Type->Naval || (pBldCell && pBldCell->LandType == LandType::Water);
				const int32_t bz = MapClass::Instance.GetMovementZoneType(bc, MovementZone::Normal, pEb->OnBridge != 0u);
				const bool offHomeLand = graph.HomeGroundZone > 1 && bz > 1 && bz != graph.HomeGroundZone;
				const bool isKeyBld = pEb->Type->ConstructionYard || pEb->Type->Refinery
					|| pEb->Type->Factory != AbstractType::None;
				bool separatedCluster = true;

				for (const auto& ec : emittedEnemyClusters)
				{
					if (DistSqCells(bc, ec) <= 256)
					{
						separatedCluster = false;
						break;
					}
				}

				if (exposeAllKnownEnemyBlds || inWater || isKeyBld || separatedCluster)
				{
					if (separatedCluster && emittedEnemyClusters.size() < 8u)
						emittedEnemyClusters.push_back(bc);

					const int32_t sc = (exposeAllKnownEnemyBlds ? 4200 : (isKeyBld ? 3900 : 3750))
						+ (pEb->Type->ConstructionYard ? 600 : (inWater ? 400 : (offHomeLand ? 300 : 200)));
					const uint16_t flags = (inWater || offHomeLand)
						? static_cast<uint16_t>(AnchorEnemyBase | AnchorNavalOrIsland)
						: AnchorEnemyBase;
					raw.push_back({ bc, flags, 2u, sc, pEb->OwnerIndex, -1, -1 });
				}
			}

			// Endgame remnant search (100% fog-fair): when ZERO enemy buildings are known — or when the
			// home landmass is completely cleared of known enemies while an undefeated rival remains —
			// inject up to 8 (or 4 when off-home mini-bases are already visible) well-separated hotspots:
			// first unexplored shroud, then the stalest previously-explored sectors currently out of sight
			// so already-explored maps still sweep every hidden corner, island, and shoreline rapidly.
			bool hasUndefeatedHostile = false;

			for (const auto* pOther : HouseClass::Array)
			{
				if (!pOther || pOther == pHouse || pOther->Defeated || pOther->IsNeutral()
					|| pHouse->IsAlliedWith(pOther) || NeuralAI::IsSpectatorHouse(pOther)
					|| pOther->IsObserver() || pOther->IsInitiallyObserver())
				{
					continue;
				}

				hasUndefeatedHostile = true;
				break;
			}

			const bool remnantHuntEligible = (pHouse->TotalKilledBuildings >= 3)
				|| (Unsorted::CurrentFrame >= 7200 && graph.Intel.ExploredPctQ10 >= 410)
				|| (Unsorted::CurrentFrame >= 10800);
			const bool fullRemnantHunt = remnantHuntEligible && knownEnemyBlds.empty() && hasUndefeatedHostile;
			const bool homeClearedSweep = !knownEnemyBlds.empty() && !anyKnownEnemyOnHomeLand && hasUndefeatedHostile
				&& (pHouse->TotalKilledBuildings >= 3 || Unsorted::CurrentFrame >= 5400);

			if (fullRemnantHunt || homeClearedSweep)
			{
				const size_t maxSweepSpots = fullRemnantHunt ? 8u : 4u;

				struct ShroudSpot
				{
					CellStruct Cell;
					int32_t Score;
					bool NearWater;
				};

				std::vector<ShroudSpot> spots;
				std::vector<ShroudSpot> staleSpots;
				const LTRBStruct bounds = SafeMapBounds();
				const int32_t hIdx = ClampHouseIdx(pHouse);
				const auto& seenBlocks = EnsureBlockSeenFrames(hIdx >= 0 ? hIdx : 0);

				for (int32_t y = bounds.Top + 8; y <= bounds.Bottom - 8; y += 16)
				{
					for (int32_t x = bounds.Left + 8; x <= bounds.Right - 8; x += 16)
					{
						const CellStruct center { static_cast<short>(x), static_cast<short>(y) };

						if (!MapClass::Instance.IsWithinUsableArea(center, true))
							continue;

						int32_t shroudedSamples = 0;
						bool nearWater = false;
						bool anyInSight = false;
						CellStruct landRep = CellStruct::Empty;

						for (int32_t dy = -8; dy <= 8; dy += 8)
						{
							for (int32_t dx = -8; dx <= 8; dx += 8)
							{
								const CellStruct scCell { static_cast<short>(x + dx), static_cast<short>(y + dy) };

								if (!MapClass::Instance.IsWithinUsableArea(scCell, true))
									continue;

								auto const pC = MapClass::Instance.TryGetCellAt(scCell);

								if (!pC)
									continue;

								if (pC->LandType == LandType::Water)
									nearWater = true;
								else if (landRep == CellStruct::Empty && pC->LandType != LandType::Rock)
									landRep = scCell;

								if (!IsCellExploredByV2(pHouse, scCell))
									++shroudedSamples;

								if (IsCellInSightOfV2(pHouse, scCell))
									anyInSight = true;
							}
						}

						const CellStruct rep = (landRep != CellStruct::Empty) ? landRep : center;
						const int32_t repZone = MapClass::Instance.GetMovementZoneType(rep, MovementZone::Normal, false);
						const bool offHomeRep = graph.HomeGroundZone > 1 && repZone > 1 && repZone != graph.HomeGroundZone;

						if (shroudedSamples > 0)
						{
							const int32_t score = shroudedSamples * 300 + ((nearWater || offHomeRep) ? 450 : 0)
								+ ChebDistCells(rep, graph.HomeAnchor) * 2;
							spots.push_back({ rep, score, nearWater || offHomeRep });
						}
						else if (!anyInSight && DistSqCells(rep, graph.HomeAnchor) >= 196)
						{
							const int32_t bx = std::clamp<int32_t>(rep.X >> ScoutBlockShift, 0, ScoutBlockSide - 1);
							const int32_t by = std::clamp<int32_t>(rep.Y >> ScoutBlockShift, 0, ScoutBlockSide - 1);
							const int32_t lastSeen = seenBlocks[static_cast<size_t>(by) * ScoutBlockSide + static_cast<size_t>(bx)];
							const int32_t age = (lastSeen < 0) ? 12000 : (now - lastSeen);

							if (age >= 1350)
							{
								const int32_t score = std::min<int32_t>(age / 10, 2400)
									+ ((nearWater || offHomeRep) ? 450 : 0)
									+ ChebDistCells(rep, graph.HomeAnchor) * 2;
								staleSpots.push_back({ rep, score, nearWater || offHomeRep });
							}
						}
					}
				}

				auto spotCmp = [](const ShroudSpot& a, const ShroudSpot& b)
				{
					if (a.Score != b.Score)
						return a.Score > b.Score;

					if (a.Cell.Y != b.Cell.Y)
						return a.Cell.Y < b.Cell.Y;

					return a.Cell.X < b.Cell.X;
				};

				std::sort(spots.begin(), spots.end(), spotCmp);
				std::sort(staleSpots.begin(), staleSpots.end(), spotCmp);

				std::vector<CellStruct> chosenShroud;
				chosenShroud.reserve(maxSweepSpots);

				auto tryEmitSweepSpot = [&](const ShroudSpot& sp, int32_t baseScore)
				{
					if (chosenShroud.size() >= maxSweepSpots)
						return;

					for (const auto& prev : chosenShroud)
					{
						if (DistSqCells(sp.Cell, prev) < 400)
							return;
					}

					for (const auto& ec : emittedEnemyClusters)
					{
						if (DistSqCells(sp.Cell, ec) < 324)
							return;
					}

					chosenShroud.push_back(sp.Cell);
					const uint16_t flags = sp.NearWater
						? static_cast<uint16_t>(AnchorUnscoutedSt | AnchorNavalOrIsland)
						: AnchorUnscoutedSt;
					raw.push_back({ sp.Cell, flags, 2u, baseScore + sp.Score / 10, -1, -1, -1 });
				};

				for (const auto& sp : spots)
					tryEmitSweepSpot(sp, 3700);

				for (const auto& sp : staleSpots)
					tryEmitSweepSpot(sp, 3450);
			}

			// Tier 3: Active frontline anchor from recent sightings closest to our units/base
			CellStruct frontCell = CellStruct::Empty;
			int32_t bestFrontDist = 0x7FFFFFFF;

			for (const auto& [uid, s] : mem.EnemySightings)
			{
				(void)uid;

				if ((now - s.LastSeenFrame) > 450)
					continue;

				const int32_t d2 = DistSqCells(s.LastCoords, graph.HomeAnchor);

				if (d2 > 100 && d2 < bestFrontDist)
				{
					bestFrontDist = d2;
					frontCell = s.LastCoords;
				}
			}

			if (frontCell != CellStruct::Empty)
				raw.push_back({ frontCell, AnchorFrontline, 3u, 3500, -1, -1, -1 });

			// Tier 4: Bridge spans
			for (size_t s = 0; s < BridgeCatalog.size(); ++s)
			{
				const auto& span = BridgeCatalog[s];
				const int32_t zA = MapClass::Instance.GetMovementZoneType(span.BankA, MovementZone::Normal, false);
				const int32_t zB = MapClass::Instance.GetMovementZoneType(span.BankB, MovementZone::Normal, false);
				const bool connectsHome = (zA == graph.HomeGroundZone || zB == graph.HomeGroundZone);
				const bool broken = s < mem.BridgeKnown.size() && mem.BridgeKnown[s] == 1;
				const int32_t sc = 2200 + (connectsHome ? 800 : 0) + (span.Low ? 300 : 0) + (broken ? 400 : 0)
					- ChebDistCells(span.Center, graph.MapCenter) * 4;
				raw.push_back({ span.Center, AnchorBridge, 4u, sc, -1, static_cast<int16_t>(s), -1 });
			}

			// Tier 5: Fog-fair explored ore fields
			int32_t exploredOreFieldCount = 0;

			for (const auto& block : oreMem.Blocks)
			{
				if (!IsOreBlockExploredByV2(pHouse, block))
					continue;

				const int32_t val = GetFogFairOreValue(pHouse, block);

				if (val <= 0 && !block.HasSpawnerTree)
					continue;

				++exploredOreFieldCount;
				const int32_t z = MapClass::Instance.GetMovementZoneType(block.AnchorCell, MovementZone::Normal, false);
				const int32_t dist = ChebDistCells(block.AnchorCell, graph.HomeAnchor);
				const int32_t sc = 1800 + val / 50 + (block.HasSpawnerTree ? 600 : 0)
					+ (z == graph.HomeGroundZone ? 400 : 200) - dist * 5;
				raw.push_back({ block.AnchorCell, AnchorOreField, 5u, sc, -1, -1, block.BlockKey });
			}

			// Tier 5b: Fog-fair local expansion frontier scouting (zero shroud peeking):
			// when fewer than 3 explored ore fields are known (e.g. early Standard, S15, or Oil Control),
			// inject up to 2 well-separated shrouded passable land frontier spots 16..52 cells from home
			// so ScoutZone reveals natural expansion ore fields and Oil Derricks even after spotting the enemy.
			if (exploredOreFieldCount < 3 && graph.HomeAnchor != CellStruct::Empty)
			{
				struct LocalFrontierSpot
				{
					CellStruct Cell;
					int32_t Score;
				};

				std::vector<LocalFrontierSpot> localSpots;
				const LTRBStruct bounds = SafeMapBounds();
				const int32_t minY = std::max<int32_t>(bounds.Top + 8, graph.HomeAnchor.Y - 52);
				const int32_t maxY = std::min<int32_t>(bounds.Bottom - 8, graph.HomeAnchor.Y + 52);
				const int32_t minX = std::max<int32_t>(bounds.Left + 8, graph.HomeAnchor.X - 52);
				const int32_t maxX = std::min<int32_t>(bounds.Right - 8, graph.HomeAnchor.X + 52);

				for (int32_t y = minY; y <= maxY; y += 12)
				{
					for (int32_t x = minX; x <= maxX; x += 12)
					{
						const CellStruct c { static_cast<short>(x), static_cast<short>(y) };

						if (!MapClass::Instance.IsWithinUsableArea(c, true) || IsCellExploredByV2(pHouse, c))
							continue;

						const int32_t d = ChebDistCells(c, graph.HomeAnchor);

						if (d < 16 || d > 52)
							continue;

						const auto* pC = MapClass::Instance.TryGetCellAt(c);

						if (!pC || pC->LandType == LandType::Water || pC->LandType == LandType::Rock)
							continue;

						const int32_t z = MapClass::Instance.GetMovementZoneType(c, MovementZone::Normal, false);

						if (z <= 1)
							continue;

						const int32_t sameLandBonus = (graph.HomeGroundZone > 1 && z == graph.HomeGroundZone) ? 500 : 0;
						localSpots.push_back({ c, 1750 + sameLandBonus - d * 12 });
					}
				}

				std::sort(localSpots.begin(), localSpots.end(), [](const LocalFrontierSpot& a, const LocalFrontierSpot& b)
				{
					if (a.Score != b.Score)
						return a.Score > b.Score;

					if (a.Cell.Y != b.Cell.Y)
						return a.Cell.Y < b.Cell.Y;

					return a.Cell.X < b.Cell.X;
				});

				std::vector<CellStruct> pickedLocal;

				for (const auto& sp : localSpots)
				{
					if (pickedLocal.size() >= 2u)
						break;

					bool tooClose = false;

					for (const auto& prev : pickedLocal)
					{
						if (DistSqCells(sp.Cell, prev) < 324)
						{
							tooClose = true;
							break;
						}
					}

					if (tooClose)
						continue;

					pickedLocal.push_back(sp.Cell);
					raw.push_back({ sp.Cell, AnchorUnscoutedSt, 5u, sp.Score, -1, -1, -1 });
				}
			}

			// Tier 6: Fog-fair explored neutral/own capturable tech structures + cached known enemy tech structures
			auto emitCapturableTechAnchor = [&](const BuildingTypeClass* pBldType, CellStruct bc, bool onBridge, bool isNeutral, int8_t ownerIdx)
			{
				int32_t bz = MapClass::Instance.GetMovementZoneType(bc, MovementZone::Normal, onBridge);

				if (bz <= 1)
				{
					const int w = std::max<int>(1, pBldType->GetFoundationWidth());
					const int h = std::max<int>(1, pBldType->GetFoundationHeight(false));

					for (int dy = -1; dy <= h && bz <= 1; ++dy)
					{
						for (int dx = -1; dx <= w && bz <= 1; ++dx)
						{
							if (dx >= 0 && dx < w && dy >= 0 && dy < h)
								continue;

							const CellStruct around {
								static_cast<short>(bc.X + dx),
								static_cast<short>(bc.Y + dy)
							};

							if (MapClass::Instance.CoordinatesLegal(around))
							{
								const int candZ = MapClass::Instance.GetMovementZoneType(around, MovementZone::Normal, false);

								if (candZ > 1)
									bz = candZ;
							}
						}
					}
				}

				const bool sameLand = graph.HomeGroundZone > 1 && bz == graph.HomeGroundZone;
				const bool isCash = pBldType->ProduceCashAmount > 0 || pBldType->ProduceCashStartup > 0;
				const int32_t sc = 1600 + (isCash ? 800 : 200) + (isNeutral ? 500 : 0)
					+ (sameLand ? 550 : 0) - ChebDistCells(bc, graph.HomeAnchor) * 4;
				raw.push_back({ bc, AnchorTechBuilding, 6u, sc, ownerIdx, -1, -1 });
			};

			for (const auto* pBld : BuildingClass::Array)
			{
				if (!pBld || pBld->InLimbo || !pBld->IsAlive || !pBld->Type || !pBld->Type->Capturable || !pBld->Owner)
					continue;

				if (!pBld->Owner->IsNeutral() && pBld->Owner != pHouse)
					continue;

				const CellStruct bc = pBld->GetMapCoords();

				if (pBld->Owner->IsNeutral() && !IsCellExploredByV2(pHouse, bc))
					continue;

				const int8_t ownerIdx = pBld->Owner->IsNeutral()
					? static_cast<int8_t>(-1)
					: static_cast<int8_t>(ClampHouseIdx(pBld->Owner));
				emitCapturableTechAnchor(pBld->Type, bc, pBld->OnBridge, pBld->Owner->IsNeutral(), ownerIdx);
			}

			for (const auto& [uid, eb] : mem.SeenEnemyBuildings)
			{
				(void)uid;

				if (!eb.Type || !eb.Type->Capturable)
					continue;

				emitCapturableTechAnchor(eb.Type, eb.LastCell, eb.OnBridge != 0u, false, eb.OwnerIndex);
			}

			// Tier 7: RouteHeat defense and ambush chokes
			for (const auto& [bKey, bucket] : mem.RouteBuckets)
			{
				(void)bKey;
				const int32_t heat = DecayedHeat(bucket, now);

				if (heat < 60 || bucket.RepCell == CellStruct::Empty)
					continue;

				const int32_t d = ChebDistCells(bucket.RepCell, graph.HomeAnchor);

				if (d >= 4 && d <= 24)
					raw.push_back({ bucket.RepCell, AnchorRouteDefense, 7u, 1400 + heat, -1, -1, -1 });
				else if (d > 24 && d <= 40)
					raw.push_back({ bucket.RepCell, AnchorRouteAmbush, 7u, 1200 + heat, -1, -1, -1 });
			}

			// Tier 8: Fog-fair explored urban occupiable clusters
			for (const auto* pBld : BuildingClass::Array)
			{
				if (!pBld || pBld->InLimbo || !pBld->IsAlive || !pBld->Type || !pBld->Type->CanBeOccupied)
					continue;

				if (pBld->Type->MaxNumberOccupants < 4)
					continue;

				const CellStruct bc = pBld->GetMapCoords();

				if (!IsCellExploredByV2(pHouse, bc))
					continue;

				const int32_t sc = 1100 + pBld->Type->MaxNumberOccupants * 40 - ChebDistCells(bc, graph.HomeAnchor) * 3;
				raw.push_back({ bc, AnchorUrbanCluster, 8u, sc, -1, -1, -1 });
			}

			// Tier 9: Public unscouted start waypoints
			if (ScenarioClass::Instance)
			{
				for (int32_t i = 0; i < MaxStartWaypoints; ++i)
				{
					if ((mem.ScoutedStartMask & (1u << i)) != 0u || !ScenarioClass::Instance->IsDefinedWaypoint(i))
						continue;

					const CellStruct st = ScenarioClass::Instance->GetWaypointCoords(i);

					if (st == CellStruct::Empty || DistSqCells(st, graph.HomeAnchor) <= 64)
						continue;

					const int32_t sc = 900 - ChebDistCells(st, graph.HomeAnchor) * 3;
					raw.push_back({ st, static_cast<uint16_t>(AnchorUnscoutedSt | AnchorNavalOrIsland), 9u, sc, -1, -1, -1 });
				}
			}

			// Pre-merge deterministic sort
			std::sort(raw.begin(), raw.end(), [](const RawAnchor& a, const RawAnchor& b)
			{
				if (a.Tier != b.Tier)
					return a.Tier < b.Tier;

				if (a.Score != b.Score)
					return a.Score > b.Score;

				if (a.Cell.Y != b.Cell.Y)
					return a.Cell.Y < b.Cell.Y;

				if (a.Cell.X != b.Cell.X)
					return a.Cell.X < b.Cell.X;

				if (a.BridgeSpanIdx != b.BridgeSpanIdx)
					return a.BridgeSpanIdx < b.BridgeSpanIdx;

				return a.OreBlockKey < b.OreBlockKey;
			});

			uint8_t TierQuota[10] = { 1u, 2u, 4u, 1u, 4u, 6u, 5u, 3u, 2u, 24u };

			if (fullRemnantHunt)
				TierQuota[2] = 8u;
			else if (homeClearedSweep || emittedEnemyClusters.size() > 2u)
				TierQuota[2] = 6u;
			uint8_t tierUsed[10] {};
			std::vector<RawAnchor> kept;
			std::vector<RawAnchor> overflow;
			kept.reserve(MAX_SPATIAL_NODES);

			auto tryAbsorb = [&kept](const RawAnchor& cand) -> bool
			{
				for (auto& existing : kept)
				{
					const bool candBridge = (cand.AnchorFlags & AnchorBridge) != 0u;
					const bool existBridge = (existing.AnchorFlags & AnchorBridge) != 0u;
					const int32_t r2 = (candBridge && !existBridge) ? 36 : ((candBridge && existBridge) ? 49 : 100);

					if (DistSqCells(cand.Cell, existing.Cell) <= r2)
					{
						existing.AnchorFlags |= cand.AnchorFlags;

						if (existing.BridgeSpanIdx < 0 && cand.BridgeSpanIdx >= 0)
							existing.BridgeSpanIdx = cand.BridgeSpanIdx;

						if (existing.OreBlockKey < 0 && cand.OreBlockKey >= 0)
							existing.OreBlockKey = cand.OreBlockKey;

						if (existing.PrimaryOwner < 0 && cand.PrimaryOwner >= 0)
							existing.PrimaryOwner = cand.PrimaryOwner;

						if (cand.Score > existing.Score)
							existing.Score = cand.Score;

						return true;
					}
				}

				return false;
			};

			for (const auto& cand : raw)
			{
				if (tryAbsorb(cand))
					continue;

				const uint8_t t = cand.Tier < 10u ? cand.Tier : 9u;

				if (kept.size() < MAX_SPATIAL_NODES && tierUsed[t] < TierQuota[t])
				{
					kept.push_back(cand);
					tierUsed[t]++;
				}
				else
				{
					overflow.push_back(cand);
				}
			}

			for (const auto& cand : overflow)
			{
				if (kept.size() >= MAX_SPATIAL_NODES)
					break;

				if (!tryAbsorb(cand))
					kept.push_back(cand);
			}

			// Project canonical coordinates and sort Nodes[1..N-1] canonically
			graph.NodeCount = static_cast<uint8_t>(std::min<size_t>(kept.size(), MAX_SPATIAL_NODES));
			graph.NodeMeta.fill(NeuralSpatialNodeMeta {});

			for (uint8_t i = 0u; i < graph.NodeCount; ++i)
			{
				auto& m = graph.NodeMeta[i];
				const auto& src = kept[i];
				m.CellX = src.Cell.X;
				m.CellY = src.Cell.Y;
				graph.ProjectCell(src.Cell, m.CanonFwdQ10, m.CanonRightQ10, m.DistHomeQ10);
				m.AnchorFlags = src.AnchorFlags;
				int32_t nodeGz = MapClass::Instance.GetMovementZoneType(src.Cell, MovementZone::Normal, false);

				// Building-centered anchors (e.g. AnchorTechBuilding or coastal Naval Yards) can sit on
				// impassable or water footprint cells (zone <= 1); resolve their surrounding shoreline
				// landmass zone (up to 8 cells for AnchorEnemyBase so ground armies can reach shore firing
				// positions against coastal Shipyards) so SameGroundZone edges are accurate.
				if (nodeGz <= 1)
				{
					const int maxGroundSearchRing = (src.AnchorFlags & AnchorEnemyBase) != 0u ? 8 : 3;

					for (int r = 1; r <= maxGroundSearchRing && nodeGz <= 1; ++r)
					{
						for (int dy = -r; dy <= r && nodeGz <= 1; ++dy)
						{
							for (int dx = -r; dx <= r && nodeGz <= 1; ++dx)
							{
								if (std::abs(dx) != r && std::abs(dy) != r)
									continue;

								const CellStruct around {
									static_cast<short>(src.Cell.X + dx),
									static_cast<short>(src.Cell.Y + dy)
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

				m.GroundZone = static_cast<int16_t>(nodeGz);
				m.WaterZone = static_cast<int16_t>(FindNearestUsefulWaterZone(src.Cell));
				m.PriorityTier = src.Tier;
				m.PrimaryOwner = src.PrimaryOwner;
				m.BridgeSpanIdx = src.BridgeSpanIdx;
				m.OreBlockKey = src.OreBlockKey;
			}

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

			// Remap decaying raid urgency and active task presence onto sorted nodes by cell proximity (<= 8 cells)
			graph.NodeStats.fill(V2NodeRuntimeStats {});

			for (uint8_t oldIdx = 0u; oldIdx < prevNodeCount; ++oldIdx)
			{
				const auto& oldCarry = prevCarry[oldIdx];

				if (oldCarry.Cell == CellStruct::Empty)
					continue;

				if (oldCarry.UnderAttackUrgency <= 0 && oldCarry.ActiveTaskPower <= 0 && oldCarry.ActiveTaskCount <= 0)
					continue;

				const uint8_t newIdx = FindNearestSpatialNode(graph, oldCarry.Cell, 64);

				if (newIdx < graph.NodeCount)
				{
					graph.NodeStats[newIdx].OwnUnderAttackUrgency = std::max(
						graph.NodeStats[newIdx].OwnUnderAttackUrgency, oldCarry.UnderAttackUrgency);
					graph.NodeStats[newIdx].ActiveTaskPower += oldCarry.ActiveTaskPower;
					graph.NodeStats[newIdx].ActiveTaskCount += oldCarry.ActiveTaskCount;
				}
			}

			// Precompute path-dead and choke scores per node
			std::array<bool, MAX_SPATIAL_NODES> nodePathDead {};
			std::array<int32_t, MAX_SPATIAL_NODES> bridgeBankZA {};
			std::array<int32_t, MAX_SPATIAL_NODES> bridgeBankZB {};
			bridgeBankZA.fill(-1);
			bridgeBankZB.fill(-1);

			for (uint8_t i = 0u; i < graph.NodeCount; ++i)
			{
				const CellStruct c { graph.NodeMeta[i].CellX, graph.NodeMeta[i].CellY };
				nodePathDead[i] = IsPathDeadNear(mem, c, now);
				graph.NodeStats[i].ChokeScoreQ10 = MeasureChokeScoreQ10(c);

				if (graph.NodeMeta[i].BridgeSpanIdx >= 0
					&& static_cast<size_t>(graph.NodeMeta[i].BridgeSpanIdx) < BridgeCatalog.size()
					&& (graph.NodeMeta[i].AnchorFlags & (AnchorOwnBase | AnchorEnemyBase)) == 0u)
				{
					const auto& span = BridgeCatalog[static_cast<size_t>(graph.NodeMeta[i].BridgeSpanIdx)];
					bridgeBankZA[i] = MapClass::Instance.GetMovementZoneType(span.BankA, MovementZone::Normal, false);
					bridgeBankZB[i] = MapClass::Instance.GetMovementZoneType(span.BankB, MovementZone::Normal, false);
				}
			}

			// Build [24][24] packed NeuralSpatialEdge adjacency matrix
			static constexpr int32_t DistThresholdsQ10[15] = {
				48, 96, 144, 192, 256, 320, 384, 464, 544, 640, 736, 848, 960, 1120, 1400
			};

			BuildDangerGrid(pHouse, mem, SafeMapBounds());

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
					const int32_t dCells = static_cast<int32_t>(ISqrt64(static_cast<uint64_t>(DistSqCells(ci, cj))));
					const int32_t dNormQ10 = static_cast<int32_t>(RoundDivide64(static_cast<int64_t>(dCells) * ACT_ONE, graph.MapDiag));

					uint16_t distBucket = 1u;

					for (int32_t k = 0; k < 15; ++k)
					{
						if (dNormQ10 >= DistThresholdsQ10[k])
							distBucket = static_cast<uint16_t>(k + 1);
					}

					if (distBucket > 15u)
						distBucket = 15u;

					const int32_t zi = graph.NodeMeta[i].GroundZone;
					const int32_t zj = graph.NodeMeta[j].GroundZone;
					const bool sameGround = (IsGroundZone(zi) && zi == zj)
						|| (IsGroundZone(zi) && (zi == bridgeBankZA[j] || zi == bridgeBankZB[j]))
						|| (IsGroundZone(zj) && (zj == bridgeBankZA[i] || zj == bridgeBankZB[i]));

					bool intactBridge = false;
					bool brokenBridge = false;

					for (size_t s = 0; s < BridgeCatalog.size(); ++s)
					{
						const auto& span = BridgeCatalog[s];
						const int32_t ba = MapClass::Instance.GetMovementZoneType(span.BankA, MovementZone::Normal, false);
						const int32_t bb = MapClass::Instance.GetMovementZoneType(span.BankB, MovementZone::Normal, false);
						const bool validA = IsGroundZone(ba);
						const bool validB = IsGroundZone(bb);
						bool spansAcross = false;

						if (validA && validB)
						{
							if (ba != bb)
							{
								spansAcross = (zi == ba && zj == bb) || (zi == bb && zj == ba);
							}
							else if (zi == ba && zj == bb)
							{
								const int32_t axisX = static_cast<int32_t>(span.BankB.X) - static_cast<int32_t>(span.BankA.X);
								const int32_t axisY = static_cast<int32_t>(span.BankB.Y) - static_cast<int32_t>(span.BankA.Y);
								const int32_t sideI = (static_cast<int32_t>(ci.X) - span.Center.X) * axisX
									+ (static_cast<int32_t>(ci.Y) - span.Center.Y) * axisY;
								const int32_t sideJ = (static_cast<int32_t>(cj.X) - span.Center.X) * axisX
									+ (static_cast<int32_t>(cj.Y) - span.Center.Y) * axisY;
								spansAcross = (sideI < 0 && sideJ > 0) || (sideI > 0 && sideJ < 0);
							}
						}

						const bool linksZones = spansAcross
							|| (graph.NodeMeta[i].BridgeSpanIdx == static_cast<int16_t>(s)
								&& ((validA && zj == ba) || (validB && zj == bb)))
							|| (graph.NodeMeta[j].BridgeSpanIdx == static_cast<int16_t>(s)
								&& ((validA && zi == ba) || (validB && zi == bb)));

						if (!linksZones)
							continue;

						if (s < mem.BridgeKnown.size() && mem.BridgeKnown[s] == 1)
							brokenBridge = true;
						else
							intactBridge = true;
					}

					const bool usefulWater = graph.NodeMeta[i].WaterZone > 1
						&& graph.NodeMeta[i].WaterZone == graph.NodeMeta[j].WaterZone;
					const bool pathDead = nodePathDead[j] || (i == 0u && nodePathDead[j]);
					const CellStruct mid { static_cast<short>((ci.X + cj.X) / 2), static_cast<short>((ci.Y + cj.Y) / 2) };
					const int32_t airDanger = SampleDangerGrid(DangerScratch.AirDanger, mid)
						+ SampleDangerGrid(DangerScratch.AirDanger, cj);
					const bool highAirDanger = airDanger >= 45;

					uint16_t flags = EdgeBit::AirDirect;

					if (sameGround)
						flags |= EdgeBit::SameGroundZone;

					if (intactBridge)
						flags |= EdgeBit::IntactBridge;

					if (brokenBridge)
						flags |= EdgeBit::BrokenBridge;

					if (usefulWater)
						flags |= EdgeBit::UsefulWaterCrossing;

					if (pathDead)
						flags |= EdgeBit::PathDeadBlocked;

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

			// Count distinct ground zones and enemy/frontline distances
			std::array<int32_t, MAX_SPATIAL_NODES> uniqueZones {};
			int32_t zoneCount = 0;
			int32_t nearestEnemyDist = 2048;
			int32_t frontDist = 0;

			for (uint8_t i = 0u; i < graph.NodeCount; ++i)
			{
				const int32_t z = graph.NodeMeta[i].GroundZone;

				if (IsGroundZone(z))
				{
					bool found = false;

					for (int32_t k = 0; k < zoneCount; ++k)
					{
						if (uniqueZones[static_cast<size_t>(k)] == z)
						{
							found = true;
							break;
						}
					}

					if (!found && zoneCount < static_cast<int32_t>(MAX_SPATIAL_NODES))
						uniqueZones[static_cast<size_t>(zoneCount++)] = z;
				}

				if ((graph.NodeMeta[i].AnchorFlags & AnchorEnemyBase) != 0u
					&& static_cast<int32_t>(graph.NodeMeta[i].DistHomeQ10) < nearestEnemyDist)
				{
					nearestEnemyDist = graph.NodeMeta[i].DistHomeQ10;
				}

				if ((graph.NodeMeta[i].AnchorFlags & AnchorFrontline) != 0u)
					frontDist = graph.NodeMeta[i].DistHomeQ10;
			}

			graph.Intel.DistinctMajorZones = std::max<int32_t>(1, zoneCount);
			graph.Intel.UsefulWaterFracQ10 = ScaleLinearQ10(TotalUsefulWaterCells, TotalPlayableCells, ACT_ONE);
			graph.Intel.NearestEnemyBaseDistQ10 = nearestEnemyDist;
			graph.Intel.FrontlineDistQ10 = frontDist;
			graph.LastAnchorRebuildFrame = now;
			graph.LastConYardCount = pHouse->ConYards.Count;
			graph.LastScoutedMask = graph.Intel.ScoutedEnemyMask;

			RemapEventRingNodes(pHouse, graph);
			RemapObservationHistoryNodes(pHouse, graph);
		}

		void RefreshPerNodeDynamicStats(const HouseClass* pHouse, V2SpatialGraph& graph, const V2HouseMemory& mem) noexcept
		{
			const int32_t now = Unsorted::CurrentFrame;
			const auto& oreMem = GetHouseOreMemory(pHouse);
			const int32_t hIdx = ClampHouseIdx(pHouse);
			const auto& seenBlocks = EnsureBlockSeenFrames(hIdx >= 0 ? hIdx : 0);

			// Preserve cached choke scores, active task presence, and decaying real-raid urgency
			for (uint8_t i = 0u; i < graph.NodeCount; ++i)
			{
				const int16_t choke = graph.NodeStats[i].ChokeScoreQ10;
				const int32_t taskPow = graph.NodeStats[i].ActiveTaskPower;
				const int32_t taskCnt = graph.NodeStats[i].ActiveTaskCount;
				const int32_t decayedUrg = std::max<int32_t>(0, graph.NodeStats[i].OwnUnderAttackUrgency - 10);
				graph.NodeStats[i] = V2NodeRuntimeStats {};
				graph.NodeStats[i].ChokeScoreQ10 = choke;
				graph.NodeStats[i].ActiveTaskPower = taskPow;
				graph.NodeStats[i].ActiveTaskCount = taskCnt;
				graph.NodeStats[i].OwnUnderAttackUrgency = decayedUrg;
				graph.NodeStats[i].DistNearestEnemyDefCells = 32;
			}

			BuildDangerGrid(pHouse, mem, SafeMapBounds());

			// Known enemy buildings and neutral/urban buildings
			std::vector<CellStruct> enemyDefCells;
			int32_t neutralHome = 0;
			int32_t neutralIsland = 0;
			int32_t emptyUrban = 0;
			int32_t enemyUrban = 0;

			for (const auto* pBld : BuildingClass::Array)
			{
				if (!pBld || pBld->InLimbo || !pBld->IsAlive || !pBld->Type || !pBld->Owner
					|| IsPhantomLogicBuildingTypeV2(pBld->Type))
				{
					continue;
				}

				const CellStruct bc = pBld->GetMapCoords();

				if (pBld->Type->CanBeOccupied && IsCellExploredByV2(pHouse, bc))
				{
					const uint8_t n = FindNearestSpatialNode(graph, bc, 196);
					const bool known = IsCellKnownToV2(pHouse, bc) || pBld->Owner == pHouse || pHouse->IsAlliedWith(pBld->Owner);

					if (!known || pBld->Occupants.Count == 0)
					{
						emptyUrban++;

						if (n < graph.NodeCount)
							graph.NodeStats[n].UrbanEmptySeats += pBld->Type->MaxNumberOccupants;
					}
					else
					{
						const auto* pOcc = pBld->Occupants.GetItem(0);
						const bool ownOcc = pOcc && pOcc->Owner && (pOcc->Owner == pHouse || pHouse->IsAlliedWith(pOcc->Owner));

						if (ownOcc)
						{
							if (n < graph.NodeCount)
								graph.NodeStats[n].UrbanOwnSeats += pBld->Occupants.Count;
						}
						else
						{
							enemyUrban++;

							if (n < graph.NodeCount)
								graph.NodeStats[n].UrbanEnemySeats += pBld->Occupants.Count;
						}
					}
				}

				if (pBld->Owner->IsNeutral() && pBld->Type->Capturable && IsCellExploredByV2(pHouse, bc))
				{
					const int32_t z = MapClass::Instance.GetMovementZoneType(bc, MovementZone::Normal, false);

					if (z == graph.HomeGroundZone)
						neutralHome++;
					else
						neutralIsland++;

					const uint8_t n = FindNearestSpatialNode(graph, bc, 196);

					if (n < graph.NodeCount)
					{
						const bool isCash = pBld->Type->ProduceCashAmount > 0 || pBld->Type->ProduceCashStartup > 0;
						graph.NodeStats[n].NeutralTechScore += isCash ? 60 : 30;
					}

					continue;
				}
			}

			for (const auto& [uid, eb] : mem.SeenEnemyBuildings)
			{
				(void)uid;

				if (!eb.Type || IsPhantomLogicBuildingTypeV2(eb.Type))
					continue;

				const uint8_t n = FindNearestSpatialNode(graph, eb.LastCell, 256);

				if (eb.Type->IsBaseDefense)
					enemyDefCells.push_back(eb.LastCell);

				if (n < graph.NodeCount)
				{
					auto& st = graph.NodeStats[n];
					const int32_t bldVal = (eb.Type->Immune && !eb.Type->Capturable)
						? 0
						: (eb.Type->Cost > 0
							? eb.Type->Cost
							: (eb.Type->Insignificant
								? 300
								: ((eb.Type->BaseNormal || BuildingTypeExt::IsAIBaseNormal(eb.Type) || eb.Type->ConstructionYard) ? 1000 : 500)));
					st.EnemyBuildingCost += bldVal;

					if (eb.Type->ConstructionYard || eb.Type->Factory != AbstractType::None
						|| eb.Type->TechLevel >= 6 || eb.Type->SuperWeapon != -1)
					{
						st.EnemyKeyBuildingCount++;
					}

					if (eb.Type->Refinery || eb.Type->ResourceDestination || eb.Type->ProduceCashAmount > 0)
						st.EnemyEcoVal += std::max<int32_t>(500, eb.Type->Cost > 0 ? eb.Type->Cost : 1500);

					if (eb.Type->IsBaseDefense)
					{
						st.EnemyGroundDefVal += GetCombatValueV2(eb.Type, false);
						st.EnemyAADefVal += GetCombatValueV2(eb.Type, true);
					}
				}
			}

			graph.Intel.NeutralTechHomeCount = neutralHome;
			graph.Intel.NeutralTechIslandCount = neutralIsland;
			graph.Intel.EmptyUrbanCount = emptyUrban;
			graph.Intel.EnemyUrbanCount = enemyUrban;

			// Remembered fog-fair enemy sightings assigned to nearest node
			for (const auto& [uid, s] : mem.EnemySightings)
			{
				(void)uid;
				const int32_t age = now - s.LastSeenFrame;

				if (age < 0 || age > EnemySightingMemoryFrames)
					continue;

				const int32_t w = s.Value * (EnemySightingMemoryFrames - age) / EnemySightingMemoryFrames;

				if (w <= 0)
					continue;

				const uint8_t n = FindNearestSpatialNode(graph, s.LastCoords, 324);

				if (n >= graph.NodeCount)
					continue;

				auto& st = graph.NodeStats[n];

				if (s.Category == 0u || s.Category == 1u)
					st.EnemyGroundArmyVal += w;
				else if (s.Category == 2u)
					st.EnemyArtyVal += w;
				else if (s.Category == 3u)
					st.EnemyNavalVal += w;
				else if (s.Category == 4u)
				{
					if (age <= LocalAirNodeThreatFrames)
						st.EnemyAirVal += s.Value * (LocalAirNodeThreatFrames - age) / LocalAirNodeThreatFrames;
				}

				if (s.AntiAir)
					st.EnemyAADefVal += w;
			}

			// Fog-fair ore count summary and per-node ore/bridge/danger/route/vision stats
			int32_t freeOreHome = 0;
			int32_t freeOreIsland = 0;

			for (const auto& block : oreMem.Blocks)
			{
				if (!IsOreBlockExploredByV2(pHouse, block))
					continue;

				const int32_t val = GetFogFairOreValue(pHouse, block);

				if (val <= 0 && !block.HasSpawnerTree)
					continue;

				const uint8_t n = FindNearestSpatialNode(graph, block.AnchorCell, 196);

				if (n < graph.NodeCount)
				{
					graph.NodeStats[n].FogFairOreVal += val;

					if (block.LastSeenFrame >= 0)
						graph.NodeStats[n].OreObservedFlag = 1u;

					if (block.HasSpawnerTree)
						graph.NodeStats[n].OreSpawnerFlag = 1u;
				}

				const int32_t z = MapClass::Instance.GetMovementZoneType(block.AnchorCell, MovementZone::Normal, false);

				if (ChebDistCells(block.AnchorCell, graph.HomeAnchor) > 14)
				{
					if (z == graph.HomeGroundZone)
						freeOreHome++;
					else
						freeOreIsland++;
				}
			}

			graph.Intel.FreeOreHomeCount = freeOreHome;
			graph.Intel.FreeOreIslandCount = freeOreIsland;

			for (uint8_t i = 0u; i < graph.NodeCount; ++i)
			{
				const CellStruct nc { graph.NodeMeta[i].CellX, graph.NodeMeta[i].CellY };
				auto& st = graph.NodeStats[i];

				st.OpDangerGround = SampleDangerGrid(DangerScratch.GroundDanger, nc);
				st.OpDangerAir = SampleDangerGrid(DangerScratch.AirDanger, nc);

				const int32_t rKey = RouteBucketKey(nc);

				if (auto const it = mem.RouteBuckets.find(rKey); it != mem.RouteBuckets.end())
					st.RouteHeatVal = DecayedHeat(it->second, now);

				const bool explored = IsCellExploredByV2(pHouse, nc);
				const bool inSight = IsCellInSightOfV2(pHouse, nc);
				st.VisionStateQ10 = static_cast<int16_t>((explored ? 512 : 0) + (inSight ? 512 : 0));

				const int32_t blockSeen = seenBlocks[ScoutBlockIdx(nc)];
				st.IntelStalenessQ10 = blockSeen < 0
					? static_cast<int16_t>(ACT_ONE)
					: static_cast<int16_t>(std::min<int32_t>(ACT_ONE, (now - blockSeen) * ACT_ONE / ScoutStaleFrames));

				if (graph.NodeMeta[i].BridgeSpanIdx >= 0
					&& static_cast<size_t>(graph.NodeMeta[i].BridgeSpanIdx) < BridgeCatalog.size())
				{
					const size_t sIdx = static_cast<size_t>(graph.NodeMeta[i].BridgeSpanIdx);
					const int8_t known = sIdx < mem.BridgeKnown.size() ? mem.BridgeKnown[sIdx] : static_cast<int8_t>(-1);
					st.BridgeStateQ10 = known == 0 ? static_cast<int16_t>(ACT_ONE)
						: (known == 1 ? static_cast<int16_t>(-ACT_ONE) : static_cast<int16_t>(512));
					st.BridgeTacticalQ10 = BridgeCatalog[sIdx].Low ? static_cast<int16_t>(256) : static_cast<int16_t>(0);
				}

				int32_t minDefCells = 32;

				for (const auto& dc : enemyDefCells)
				{
					const int32_t d = ChebDistCells(nc, dc);

					if (d < minDefCells)
						minDefCells = d;
				}

				st.DistNearestEnemyDefCells = minDefCells;
			}

			// Estimate map explored percentage via coarse stride-8 sampling
			const LTRBStruct bounds = SafeMapBounds();
			int32_t sampleTotal = 0;
			int32_t sampleExp = 0;

			for (int32_t y = bounds.Top; y <= bounds.Bottom; y += 8)
			{
				for (int32_t x = bounds.Left; x <= bounds.Right; x += 8)
				{
					sampleTotal++;

					if (IsCellExploredByV2(pHouse, CellStruct { static_cast<short>(x), static_cast<short>(y) }))
						sampleExp++;
				}
			}

			graph.Intel.ExploredPctQ10 = ScaleLinearQ10(sampleExp, std::max<int32_t>(1, sampleTotal), ACT_ONE);
			graph.LastFeatureRefreshFrame = now;
		}
	}

	void V2SpatialGraph::ProjectCell(CellStruct cell, int16_t& outFwdQ10, int16_t& outRightQ10, uint16_t& outDistHomeQ10) const noexcept
	{
		const int32_t dx = static_cast<int32_t>(cell.X) - static_cast<int32_t>(HomeAnchor.X);
		const int32_t dy = static_cast<int32_t>(cell.Y) - static_cast<int32_t>(HomeAnchor.Y);
		const int32_t diag = MapDiag > 0 ? MapDiag : 16;

		const int64_t fwd = RoundDivide64(static_cast<int64_t>(dx) * FwdX_Q10 + static_cast<int64_t>(dy) * FwdY_Q10, diag);
		const int64_t right = RoundDivide64(static_cast<int64_t>(dx) * RightX_Q10 + static_cast<int64_t>(dy) * RightY_Q10, diag);
		const int32_t dCells = static_cast<int32_t>(ISqrt64(static_cast<uint64_t>(static_cast<int64_t>(dx) * dx + static_cast<int64_t>(dy) * dy)));
		const int64_t distQ10 = RoundDivide64(static_cast<int64_t>(dCells) * ACT_ONE, diag);

		outFwdQ10 = static_cast<int16_t>(std::clamp<int64_t>(fwd, -2048, 2048));
		outRightQ10 = static_cast<int16_t>(std::clamp<int64_t>(right, -2048, 2048));
		outDistHomeQ10 = static_cast<uint16_t>(std::clamp<int64_t>(distQ10, 0, 2048));
	}

	void ResetSpatialStateForMatch() noexcept
	{
		SpatialMatchSerial++;
		ActiveVisionFrame = -1;
		ActiveVisionOwner = -1;
		ActiveVisionMap.clear();
		ActiveSightMap.clear();

		for (auto& m : HouseExploredMaps)
			m.clear();

		for (auto& b : BlockSeenFrames)
			b.clear();

		for (auto& g : EnemyGapCovers)
		{
			g.Gaps.clear();
			g.Runs.clear();
		}

		MapShroudStates.fill(V2MapShroudState {});
		InitialOreBaseline.clear();
		OreBaselineSerial = -1;

		for (auto& om : HouseOreMemories)
		{
			om.MatchSerial = -1;
			om.RefreshCursor = 0u;
			om.Blocks.clear();
		}

		BridgeCatalog.clear();
		BridgeCatalogSerial = -1;
		WaterZoneSizes.clear();
		WaterCatalogSerial = -1;
		WaterCatalogFrame = -100000;

		for (auto& hm : HouseMemories)
		{
			hm.MatchSerial = -1;
			hm.SeenEnemyBuildings.clear();
			hm.EnemySightings.clear();
			hm.RouteBuckets.clear();
			hm.PathDead.clear();
			hm.BridgeKnown.clear();
			hm.ScoutedStartMask = 0u;
		}

		for (auto& g : SpatialGraphs)
			g = V2SpatialGraph {};
	}

	bool IsFogOfWarMatchV2() noexcept
	{
		return GameModeOptionsClass::Instance.FogOfWar
			|| (ScenarioClass::Instance && ScenarioClass::Instance->SpecialFlags.FogOfWar);
	}

	bool AreGroundZonesBridgeReachableV2(const HouseClass* pHouse, int32_t zoneA, int32_t zoneB) noexcept
	{
		if (zoneA <= 1 || zoneB <= 1)
			return false;

		if (zoneA == zoneB)
			return true;

		EnsureBridgeCatalog();

		if (BridgeCatalog.empty())
			return false;

		const int hIdx = ClampHouseIdx(pHouse);
		const V2HouseMemory* pMem = (hIdx >= 0) ? &HouseMemories[static_cast<size_t>(hIdx)] : nullptr;

		std::array<int32_t, 16> queue {};
		size_t qHead = 0u;
		size_t qTail = 0u;
		queue[qTail++] = zoneA;

		while (qHead < qTail)
		{
			const int32_t cur = queue[qHead++];

			for (size_t s = 0u; s < BridgeCatalog.size(); ++s)
			{
				const auto& span = BridgeCatalog[s];
				const int8_t knownState = (pMem && s < pMem->BridgeKnown.size())
					? pMem->BridgeKnown[s]
					: static_cast<int8_t>(-1);

				if (knownState == 1)
					continue;

				if (knownState < 0 && !span.ChartedFromDeck)
					continue;

				if (span.BankA == CellStruct::Empty || span.BankB == CellStruct::Empty)
					continue;

				const int32_t ba = MapClass::Instance.GetMovementZoneType(span.BankA, MovementZone::Normal, false);
				const int32_t bb = MapClass::Instance.GetMovementZoneType(span.BankB, MovementZone::Normal, false);

				if (ba <= 1 || bb <= 1 || ba == bb)
					continue;

				int32_t next = -1;

				if (cur == ba)
					next = bb;
				else if (cur == bb)
					next = ba;
				else
					continue;

				if (next == zoneB)
					return true;

				bool seen = false;

				for (size_t k = 0u; k < qTail; ++k)
				{
					if (queue[k] == next)
					{
						seen = true;
						break;
					}
				}

				if (!seen && qTail < queue.size())
					queue[qTail++] = next;
			}
		}

		return false;
	}

	void QueryFogFairOreScarcityV2(const HouseClass* pHouse, int32_t& outKnownOreVal,
		int32_t& outKnownSpawnerTrees, int32_t& outExploredOreBlocks) noexcept
	{
		outKnownOreVal = 0;
		outKnownSpawnerTrees = 0;
		outExploredOreBlocks = 0;

		if (!pHouse || ClampHouseIdx(pHouse) < 0)
			return;

		const auto& mem = GetHouseOreMemory(pHouse);

		for (auto const& block : mem.Blocks)
		{
			if (!IsOreBlockExploredByV2(pHouse, block))
				continue;

			++outExploredOreBlocks;
			outKnownOreVal += GetFogFairOreValue(pHouse, block);

			if (block.HasSpawnerTree != 0u)
				++outKnownSpawnerTrees;
		}
	}

	bool IsCellInSightOfV2(const HouseClass* pHouse, CellStruct cell) noexcept
	{
		if (ClampHouseIdx(pHouse) < 0)
			return false;

		EnsureVisionReady(pHouse);

		if (cell.X < 0 || cell.X >= VisionSide || cell.Y < 0 || cell.Y >= VisionSide)
			return false;

		return ActiveSightMap[static_cast<size_t>(cell.Y) * static_cast<size_t>(VisionSide) + static_cast<size_t>(cell.X)] != 0u;
	}

	bool IsCellExploredByV2(const HouseClass* pHouse, CellStruct cell) noexcept
	{
		if (ClampHouseIdx(pHouse) < 0)
			return false;

		EnsureVisionReady(pHouse);

		if (cell.X < 0 || cell.X >= VisionSide || cell.Y < 0 || cell.Y >= VisionSide)
			return false;

		return ActiveVisionMap[static_cast<size_t>(cell.Y) * static_cast<size_t>(VisionSide) + static_cast<size_t>(cell.X)] != 0u;
	}

	bool IsCellKnownToV2(const HouseClass* pHouse, CellStruct cell) noexcept
	{
		if (ClampHouseIdx(pHouse) < 0)
			return false;

		EnsureVisionReady(pHouse);

		if (cell.X < 0 || cell.X >= VisionSide || cell.Y < 0 || cell.Y >= VisionSide)
			return false;

		const size_t idx = static_cast<size_t>(cell.Y) * static_cast<size_t>(VisionSide) + static_cast<size_t>(cell.X);
		return ActiveSightMap[idx] != 0u || (ActiveVisionMap[idx] != 0u && !IsFogOfWarMatchV2());
	}

	bool IsEnemyBuildingKnownToV2(const HouseClass* pHouse, const BuildingClass* pBld) noexcept
	{
		if (!pHouse || !pBld || ClampHouseIdx(pHouse) < 0)
			return false;

		return GetHouseMemory(pHouse).SeenEnemyBuildings.contains(pBld->UniqueID);
	}

	void NoteSpatialMapReshroud(const HouseClass* pHouse) noexcept
	{
		const int32_t only = ClampHouseIdx(pHouse);

		for (int32_t i = 0; i < static_cast<int32_t>(MAX_HOUSES); ++i)
		{
			if (only >= 0 && i != only)
				continue;

			MapShroudStates[static_cast<size_t>(i)].ReshroudPending = true;
			HouseMemories[static_cast<size_t>(i)].SeenEnemyBuildings.clear();

			for (auto& blk : HouseOreMemories[static_cast<size_t>(i)].Blocks)
				blk.LastSeenFrame = -1;

			if (only >= 0)
				MapShroudStates[static_cast<size_t>(i)].Revealed = false;
		}

		ActiveVisionFrame = -1;
	}

	void NoteSpatialRevealWarhead(const HouseClass* pHouse, const CoordStruct& coords, int radius) noexcept
	{
		if (!pHouse || radius == 0)
			return;

		const CellStruct center = RevealCenterCell(coords);
		const bool wholeMap = radius < 0;
		const int32_t r = wholeMap ? 0 : std::clamp(radius, 1, 128);

		for (const auto* pTarget : HouseClass::Array)
		{
			if (!pTarget)
				continue;

			if (pTarget != pHouse && !pHouse->IsAlliedWith(pTarget))
				continue;

			const int32_t idx = ClampHouseIdx(pTarget);

			if (idx < 0)
				continue;

			auto& explored = EnsureHouseExploredMap(idx);

			if (wholeMap)
			{
				std::memset(explored.data(), 1, explored.size());
			}
			else
			{
				ForEachRowSpanInt(center, r, r * r, [&explored](size_t first, size_t last)
				{
					std::memset(explored.data() + first, 1, last - first + 1);
				});
			}
		}

		ActiveVisionFrame = -1;
	}

	void NoteSpatialPathFailure(const HouseClass* pHouse, CellStruct to, bool hierarchical) noexcept
	{
		if (ClampHouseIdx(pHouse) < 0 || to == CellStruct::Empty)
			return;

		auto& mem = GetHouseMemory(pHouse);
		const int32_t now = Unsorted::CurrentFrame;
		const int32_t key = PathDeadKey(to);
		auto& entry = mem.PathDead[key];

		if (now - entry.WindowStart > 300 || now < entry.WindowStart)
		{
			entry.WindowStart = now;
			entry.Fails = 0;
		}

		entry.Fails += hierarchical ? 3 : 1;

		if (entry.Fails >= 3 && now >= entry.DeadUntil)
		{
			entry.DeadUntil = now + PathDeadFrames;
			OnEventPathBlocked(pHouse, to);
		}
	}

	void NoteSpatialBaseRaided(const HouseClass* pHouse, CellStruct cell, bool isHarvester) noexcept
	{
		const int32_t hIdx = ClampHouseIdx(pHouse);

		if (hIdx < 0)
			return;

		auto& graph = SpatialGraphs[static_cast<size_t>(hIdx)];
		const int32_t now = Unsorted::CurrentFrame;
		graph.Intel.LastBaseRaidedFrame = now;

		if (isHarvester)
			graph.Intel.LastHarvRaidedFrame = now;

		const uint8_t n = FindNearestSpatialNode(graph, cell, 256);

		if (n < graph.NodeCount)
			graph.NodeStats[n].OwnUnderAttackUrgency = std::min<int32_t>(100, graph.NodeStats[n].OwnUnderAttackUrgency + 35);
	}

	void NoteSpatialEnemyAirAttacker(const HouseClass* pVictimHouse, const TechnoClass* pAttacker, CellStruct raidCell) noexcept
	{
		const int32_t hIdx = ClampHouseIdx(pVictimHouse);

		if (hIdx < 0 || !pAttacker)
			return;

		const TechnoClass* pAir = pAttacker;

		if (pAttacker->SpawnOwner
			&& (pAttacker->SpawnOwner->WhatAmI() == AbstractType::Aircraft || pAttacker->SpawnOwner->IsInAir()))
		{
			pAir = pAttacker->SpawnOwner;
		}

		if (!pAir || !pAir->IsAlive || !pAir->Owner
			|| pAir->Owner == pVictimHouse || pVictimHouse->IsAlliedWith(pAir->Owner) || pAir->Owner->IsNeutral())
		{
			return;
		}

		const bool isAirborneAttacker = pAir->WhatAmI() == AbstractType::Aircraft || pAir->IsInAir();

		if (!isAirborneAttacker)
			return;

		const auto* const pType = pAir->GetTechnoType();
		const int32_t combatVal = std::max<int32_t>(400, GetCombatValueV2(pType, false));
		auto& mem = GetHouseMemory(pVictimHouse);
		auto& graph = SpatialGraphs[static_cast<size_t>(hIdx)];
		const int32_t now = Unsorted::CurrentFrame;
		const CellStruct refCell = (raidCell != CellStruct::Empty) ? raidCell : pAir->GetMapCoords();

		auto& s = mem.EnemySightings[pAir->UniqueID];
		s.LastCoords = refCell;
		s.LastSeenFrame = now;
		s.Value = combatVal;
		s.OwnerIndex = static_cast<int8_t>(std::clamp(pAir->Owner->ArrayIndex, -1, 31));
		s.Category = 4u;
		s.AntiAir = GetCombatValueV2(pType, true) > 0 ? 1u : 0u;
		s.NearBase = (ChebDistCells(refCell, graph.HomeAnchor) <= 24) ? 1u : s.NearBase;
		GetWeaponReaches(pType, s.GroundReach, s.AirReach);
	}

	void ClearSpatialActiveTaskPresence(const HouseClass* pHouse) noexcept
	{
		const int32_t hIdx = ClampHouseIdx(pHouse);

		if (hIdx < 0)
			return;

		auto& graph = SpatialGraphs[static_cast<size_t>(hIdx)];

		for (uint8_t i = 0u; i < MAX_SPATIAL_NODES; ++i)
		{
			graph.NodeStats[i].ActiveTaskPower = 0;
			graph.NodeStats[i].ActiveTaskCount = 0;
		}
	}

	void NoteSpatialActiveTaskPresence(const HouseClass* pHouse, uint8_t nodeIdx, int32_t commitPower) noexcept
	{
		const int32_t hIdx = ClampHouseIdx(pHouse);

		if (hIdx < 0 || nodeIdx >= MAX_SPATIAL_NODES)
			return;

		auto& graph = SpatialGraphs[static_cast<size_t>(hIdx)];
		graph.NodeStats[nodeIdx].ActiveTaskPower += std::max<int32_t>(0, commitPower);
		graph.NodeStats[nodeIdx].ActiveTaskCount++;
	}

	void UpdateSpatialGraph(const HouseClass* pHouse) noexcept
	{
		const int32_t hIdx = ClampHouseIdx(pHouse);

		if (hIdx < 0)
			return;

		auto& graph = SpatialGraphs[static_cast<size_t>(hIdx)];
		const int32_t now = Unsorted::CurrentFrame;

		if (graph.MatchSerial != SpatialMatchSerial)
		{
			graph = V2SpatialGraph {};
			graph.MatchSerial = SpatialMatchSerial;
		}

		EnsureVisionReady(pHouse);
		UpdateHouseOreMemoryIncremental(pHouse);

		auto& mem = GetHouseMemory(pHouse);
		UpdateHouseIntelAndMemory(pHouse, graph, mem);

		const bool needsAnchorRebuild = graph.NodeCount == 0u
			|| now < graph.LastAnchorRebuildFrame
			|| (now - graph.LastAnchorRebuildFrame) >= AnchorRebuildFrames
			|| graph.LastConYardCount != pHouse->ConYards.Count
			|| graph.LastScoutedMask != graph.Intel.ScoutedEnemyMask;

		if (needsAnchorRebuild)
			RebuildGraphAnchorsAndEdges(pHouse, graph, mem);

		RefreshPerNodeDynamicStats(pHouse, graph, mem);
	}

	const V2SpatialGraph& GetSpatialGraph(const HouseClass* pHouse) noexcept
	{
		const int32_t hIdx = ClampHouseIdx(pHouse);
		return SpatialGraphs[static_cast<size_t>(hIdx >= 0 ? hIdx : 0)];
	}

	V2SpatialGraph& GetSpatialGraphMutable(const HouseClass* pHouse) noexcept
	{
		const int32_t hIdx = ClampHouseIdx(pHouse);
		return SpatialGraphs[static_cast<size_t>(hIdx >= 0 ? hIdx : 0)];
	}

	uint8_t FindNearestSpatialNode(const V2SpatialGraph& graph, CellStruct cell, int32_t maxDistSq) noexcept
	{
		if (graph.NodeCount == 0u || cell == CellStruct::Empty)
			return INVALID_NODE;

		uint8_t bestIdx = INVALID_NODE;
		int32_t bestD2 = maxDistSq;

		for (uint8_t i = 0u; i < graph.NodeCount; ++i)
		{
			const CellStruct nc { graph.NodeMeta[i].CellX, graph.NodeMeta[i].CellY };
			const int32_t d2 = DistSqCells(nc, cell);

			if (d2 <= bestD2)
			{
				if (bestIdx == INVALID_NODE || d2 < bestD2)
				{
					bestD2 = d2;
					bestIdx = i;
				}
			}
		}

		return bestIdx;
	}

	CellStruct GetSpatialNodeCell(const HouseClass* pHouse, uint8_t nodeIdx) noexcept
	{
		const auto& graph = GetSpatialGraph(pHouse);

		if (nodeIdx >= graph.NodeCount)
			return CellStruct::Empty;

		return CellStruct { graph.NodeMeta[nodeIdx].CellX, graph.NodeMeta[nodeIdx].CellY };
	}
}
