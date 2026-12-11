// NeuralAI.Expansion.inl: Map-wide ore fields, useful water bodies and naval need.
// Part of NeuralAI.cpp (included in order; one translation unit).

namespace
{
	// Map-wide ore fields (shared by every house, map state only, so deterministic): 12x12
	// blocks with >= 4 ore cells, stored as the ore cell nearest the block's ore centroid and
	// refreshed every 900 frames, so expansion can target fields beyond the local scan radius.
	struct NeuralOreField
	{
		CellStruct Cell { CellStruct::Empty };
		int OreCells { 0 };
		bool SpawnerTree { false };
		int BlockKey { -1 };
	};

	// Team blackboard (NeuralAI.Team.inl): a teammate already holds this field.
	bool IsOreFieldTakenByTeam(HouseClass* pHouse, const NeuralOreField& field);

	std::vector<NeuralOreField> OreFieldCache;
	int OreFieldCacheFrame { -100000 };

	// Key of the 12x12 ore block a cell falls in (the grid GetOreFields scans), -1 off the grid.
	int OreBlockKey(const CellStruct& cell)
	{
		LTRBStruct bounds = MapClass::Instance.MapCoordBounds;

		if (bounds.Right <= bounds.Left || bounds.Bottom <= bounds.Top)
			bounds = LTRBStruct { 0, 0, 511, 511 };

		const int left = std::max(0, bounds.Left);
		const int top = std::max(0, bounds.Top);

		if (cell.X < left || cell.Y < top)
			return -1;

		return ((cell.X - left) / 12) * 4096 + (cell.Y - top) / 12;
	}

	// The scan of one row of 12x12 blocks, appended to `out`.
	void ScanOreFieldBlockRow(int by, const LTRBStruct& bounds, std::vector<NeuralOreField>& out)
	{
		for (int bx = std::max(0, bounds.Left); bx <= bounds.Right; bx += 12)
		{
			int cells = 0;
			int sumX = 0;
			int sumY = 0;
			bool tree = false;

			for (int y = by; y < by + 12; ++y)
			{
				for (int x = bx; x < bx + 12; ++x)
				{
					auto const pCell = MapClass::Instance.TryGetCellAt(CellStruct { static_cast<short>(x), static_cast<short>(y) });

					if (!pCell)
						continue;

					if (pCell->GetContainedTiberiumValue() > 0)
					{
						cells++;
						sumX += x;
						sumY += y;
					}

					if (!tree)
					{
						if (auto const pTerrain = pCell->GetTerrain(false))
							tree = pTerrain->IsAlive && pTerrain->Type && pTerrain->Type->SpawnsTiberium;
					}
				}
			}

			if (cells < 4)
				continue;

			const int cx = sumX / cells;
			const int cy = sumY / cells;
			CellStruct best = CellStruct::Empty;
			int bestDist = INT_MAX;

			for (int y = by; y < by + 12; ++y)
			{
				for (int x = bx; x < bx + 12; ++x)
				{
					auto const pCell = MapClass::Instance.TryGetCellAt(CellStruct { static_cast<short>(x), static_cast<short>(y) });

					if (pCell && pCell->GetContainedTiberiumValue() > 0)
					{
						const int d = std::abs(x - cx) + std::abs(y - cy);

						if (d < bestDist)
						{
							bestDist = d;
							best = CellStruct { static_cast<short>(x), static_cast<short>(y) };
						}
					}
				}
			}

			out.push_back({ best, cells, tree, OreBlockKey(CellStruct { static_cast<short>(bx), static_cast<short>(by) }) });
		}
	}

	// Refresh in progress: the next block row to scan, the fields found so far, the last frame a
	// slice ran and the match the cache belongs to.
	std::vector<NeuralOreField> OreFieldBuild;
	int OreFieldBuildRow { -1 };
	int OreFieldBuildSliceFrame { -100000 };
	int OreFieldCacheSerial { -1 };

	const std::vector<NeuralOreField>& GetOreFields()
	{
		LTRBStruct bounds = MapClass::Instance.MapCoordBounds;

		if (bounds.Right <= bounds.Left || bounds.Bottom <= bounds.Top)
			bounds = LTRBStruct { 0, 0, 511, 511 };

		const int now = Unsorted::CurrentFrame;
		const int top = std::max(0, bounds.Top);

		// New match: one full scan, so nothing reads the previous map's fields.
		if (OreFieldCacheSerial != NeuralMatchSerial || now < OreFieldCacheFrame)
		{
			OreFieldCacheSerial = NeuralMatchSerial;
			OreFieldCacheFrame = now;
			OreFieldBuildRow = -1;
			OreFieldBuild.clear();
			OreFieldCache.clear();

			for (int by = top; by <= bounds.Bottom; by += 12)
				ScanOreFieldBlockRow(by, bounds, OreFieldCache);

			return OreFieldCache;
		}

		// Every 900 frames the map is scanned again, 4 block rows per frame so no single AI tick pays
		// for the whole map; the previous fields serve until the new scan is complete.
		if (OreFieldBuildRow < 0)
		{
			if (now - OreFieldCacheFrame < 900)
				return OreFieldCache;

			OreFieldBuildRow = top;
			OreFieldBuild.clear();
		}

		if (OreFieldBuildSliceFrame == now)
			return OreFieldCache;

		OreFieldBuildSliceFrame = now;

		for (int rows = 0; rows < 4 && OreFieldBuildRow <= bounds.Bottom; ++rows, OreFieldBuildRow += 12)
			ScanOreFieldBlockRow(OreFieldBuildRow, bounds, OreFieldBuild);

		if (OreFieldBuildRow > bounds.Bottom)
		{
			OreFieldCache.swap(OreFieldBuild);
			OreFieldBuild.clear();
			OreFieldCacheFrame = now;
			OreFieldBuildRow = -1;
		}

		return OreFieldCache;
	}

	// Nearest free ore field anywhere on the map for this house: same movement zone as `from`
	// (when zone >= 0), at least minDist cells away, no own refinery / resource destination /
	// ConYard within 14 cells (unless ownHubsOk: harvesters may use our own fields) and no
	// known enemy structure within 12. Spawner trees count the field as 10 cells closer, bigger
	// fields up to 4 cells closer.
	CellClass* FindFreeOreFieldCell(HouseClass* pHouse, const CellStruct& from, int zone, int minDist, bool ownHubsOk = false)
	{
		if (!pHouse || from == CellStruct::Empty)
			return nullptr;

		std::vector<CellStruct> ownHubs;
		std::vector<CellStruct> enemyStructures;

		for (auto const pBld : BuildingClass::Array)
		{
			if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || !pBld->Owner)
				continue;

			if (pBld->Owner == pHouse)
			{
				if (!ownHubsOk && (pBld->Type->Refinery || pBld->Type->ResourceDestination || pBld->Type->ConstructionYard))
					ownHubs.push_back(pBld->GetMapCoords());
			}
			else if (!pHouse->IsAlliedWith(pBld->Owner) && !pBld->Owner->IsNeutral() && IsEnemyBuildingKnown(pHouse, pBld))
			{
				enemyStructures.push_back(pBld->GetMapCoords());
			}
		}

		CellClass* pBest = nullptr;
		int bestMetric = INT_MAX;

		for (auto const& field : GetOreFields())
		{
			const int dist = std::max(std::abs(field.Cell.X - from.X), std::abs(field.Cell.Y - from.Y));

			if (dist < minDist)
				continue;

			const int metric = dist - (field.SpawnerTree ? 10 : 0) - std::min(4, field.OreCells / 10);

			if (metric >= bestMetric)
				continue;

			if (zone >= 0 && MapClass::Instance.GetMovementZoneType(field.Cell, MovementZone::Normal, false) != zone)
				continue;

			bool taken = false;

			for (auto const& hub : ownHubs)
			{
				if (std::max(std::abs(hub.X - field.Cell.X), std::abs(hub.Y - field.Cell.Y)) <= 14)
				{
					taken = true;
					break;
				}
			}

			for (size_t e = 0; !taken && e < enemyStructures.size(); ++e)
			{
				if (std::max(std::abs(enemyStructures[e].X - field.Cell.X), std::abs(enemyStructures[e].Y - field.Cell.Y)) <= 12)
					taken = true;
			}

			// Expansion use: not a field a teammate already holds (harvesters may share it).
			if (taken || (!ownHubsOk && IsOreFieldTakenByTeam(pHouse, field)))
				continue;

			if (auto const pCell = MapClass::Instance.TryGetCellAt(field.Cell))
			{
				bestMetric = metric;
				pBest = pCell;
			}
		}

		return pBest;
	}

	// Ore blocks this house already mines: fields (GetOreFields) with one of its refineries or
	// resource destinations within 14 cells. Sorted keys for IsOreCellInHeldField. Without it the
	// edge of a field we already mine (10+ cells from its refinery) looked like a new field, so
	// the base never went for real new ones. A ConYard alone does not hold its field: an
	// expansion yard still needs its refinery there.
	std::vector<int> GetHeldOreBlocks(HouseClass* pHouse)
	{
		std::vector<int> held;

		if (!pHouse)
			return held;

		std::vector<CellStruct> hubs;

		for (auto const pBld : pHouse->Buildings)
		{
			if (pBld && pBld->IsAlive && !pBld->InLimbo && pBld->Type
				&& (pBld->Type->Refinery || pBld->Type->ResourceDestination))
			{
				hubs.push_back(pBld->GetMapCoords());
			}
		}

		for (auto const& field : GetOreFields())
		{
			const bool isHeld = std::any_of(hubs.begin(), hubs.end(), [&field](const CellStruct& hub)
				{ return std::max(std::abs(hub.X - field.Cell.X), std::abs(hub.Y - field.Cell.Y)) <= 14; });

			if (isHeld)
				held.push_back(field.BlockKey);
		}

		// The block a refinery stands in is held too, even when it was placed at the edge of the
		// block far from the field's centre (more refineries kept piling up there).
		for (auto const& hub : hubs)
			held.push_back(OreBlockKey(hub));

		std::sort(held.begin(), held.end());
		held.erase(std::unique(held.begin(), held.end()), held.end());

		return held;
	}

	bool IsOreCellInHeldField(const std::vector<int>& heldBlocks, const CellStruct& cell)
	{
		return std::binary_search(heldBlocks.begin(), heldBlocks.end(), OreBlockKey(cell));
	}

	// Water bodies (map state, counted again when the water is numbered anew, GetZoneNumbering): cells
	// per water movement zone. Useful water = >= 150 cells and >= 1/5 of the largest body: the open
	// sea or a big lake, never an enclosed pond where a shipyard only traps its ships.
	std::map<int, int> WaterZoneCells;
	int LargestWaterZoneCells { -1 };
	ZoneNumberingMark WaterZoneMark {};

	bool IsUsefulWaterZone(int waterZone)
	{
		const ZoneNumberingMark oldMark = WaterZoneMark; // TEMP diagnostic

		if (WaterZoneMark.Renew(MovementZone::Water) || LargestWaterZoneCells < 0)
		{
			// TEMP diagnostic (zone numbers, 2026-11-30): the count before the change, and the time of the new one.
			const std::map<int, int> oldZoneCells = WaterZoneCells;
			const int oldLargest = LargestWaterZoneCells;
			LARGE_INTEGER countStart {};
			QueryPerformanceCounter(&countStart);
			WaterZoneCells.clear();
			LargestWaterZoneCells = 0;
			LTRBStruct bounds = MapClass::Instance.MapCoordBounds;

			if (bounds.Right <= bounds.Left || bounds.Bottom <= bounds.Top)
				bounds = LTRBStruct { 0, 0, 511, 511 };

			for (int y = std::max(0, bounds.Top); y <= bounds.Bottom; ++y)
			{
				for (int x = std::max(0, bounds.Left); x <= bounds.Right; ++x)
				{
					const CellStruct c { static_cast<short>(x), static_cast<short>(y) };
					auto const pCell = MapClass::Instance.TryGetCellAt(c);

					if (!pCell || pCell->LandType != LandType::Water)
						continue;

					const int zone = MapClass::Instance.GetMovementZoneType(c, MovementZone::Water, false);

					if (zone > 1)
						WaterZoneCells[zone]++;
				}
			}

			for (auto const& [zone, cells] : WaterZoneCells)
				LargestWaterZoneCells = std::max(LargestWaterZoneCells, cells);

			// TEMP diagnostic (zone numbers, 2026-11-30): the bodies of water the old count judges wrong now.
			if (oldLargest >= 0 && AreZonesRenumbered(oldMark, WaterZoneMark))
			{
				int wrongZones = 0;
				int firstZone = -1;

				for (auto const& [zone, cells] : WaterZoneCells)
				{
					auto const itOld = oldZoneCells.find(zone);
					const int oldCells = itOld != oldZoneCells.end() ? itOld->second : 0;
					const bool usefulBefore = oldCells >= 150 && oldCells * 5 >= oldLargest;
					const bool usefulNow = cells >= 150 && cells * 5 >= LargestWaterZoneCells;

					if (usefulBefore != usefulNow && ++wrongZones == 1)
						firstZone = zone;
				}

				Debug::Log("[NeuralAI] TEMP water sizes: %s (drop %d of that kind), %d bodies before, %d now, %d judged wrong by the "
					"old count, first zone %d, counted in %.3f ms, frame %d.\n", ZoneDropKindName(oldMark, WaterZoneMark),
					CountZoneDrop(1, oldMark, WaterZoneMark), static_cast<int>(oldZoneCells.size()), static_cast<int>(WaterZoneCells.size()),
					wrongZones, firstZone, ElapsedMs(countStart), Unsorted::CurrentFrame);
			}
		}

		auto const it = WaterZoneCells.find(waterZone);

		if (it == WaterZoneCells.end())
			return false;

		return it->second >= 150 && it->second * 5 >= LargestWaterZoneCells;
	}

	bool IsUsefulWaterCell(const CellStruct& cell)
	{
		return IsUsefulWaterZone(MapClass::Instance.GetMovementZoneType(cell, MovementZone::Water, false));
	}

	int CountFreeOreFields(HouseClass* pHouse, const CellStruct& from, int zone)
	{
		if (!pHouse || from == CellStruct::Empty)
			return 0;

		std::vector<CellStruct> ownHubs;

		for (auto const pBld : pHouse->Buildings)
		{
			if (pBld && pBld->IsAlive && !pBld->InLimbo && pBld->Type
				&& (pBld->Type->Refinery || pBld->Type->ResourceDestination || pBld->Type->ConstructionYard))
			{
				ownHubs.push_back(pBld->GetMapCoords());
			}
		}

		int count = 0;

		for (auto const& field : GetOreFields())
		{
			if (zone >= 0 && MapClass::Instance.GetMovementZoneType(field.Cell, MovementZone::Normal, false) != zone)
				continue;

			const bool taken = std::any_of(ownHubs.begin(), ownHubs.end(), [&field](const CellStruct& hub)
				{ return std::max(std::abs(hub.X - field.Cell.X), std::abs(hub.Y - field.Cell.Y)) <= 14; });

			if (!taken)
				count++;
		}

		return count;
	}

	// A navy is a need, not a habit: a known enemy across water (or, with no enemy known yet, starting
	// bases not linked by land), an enemy warship seen on useful water, or free ore fields only
	// reachable across water. Cached every 900 frames.
	bool HouseNeedsNaval(HouseClass* pHouse)
	{
		if (!pHouse)
			return false;

		auto& macro = GetMacroState(pHouse);

		if (macro.NavalRemnantUntil > Unsorted::CurrentFrame || macro.SubThreatUntil > Unsorted::CurrentFrame)
			return true;

		if (Unsorted::CurrentFrame - macro.NavalNeedFrame < 900 && macro.NavalNeedFrame <= Unsorted::CurrentFrame)
			return macro.NavalNeed;

		macro.NavalNeedFrame = Unsorted::CurrentFrame;
		CellStruct home = pHouse->BaseSpawnCell;

		if (pHouse->ConYards.Count > 0 && pHouse->ConYards.GetItem(0))
			home = pHouse->ConYards.GetItem(0)->GetMapCoords();

		const int homeZone = home != CellStruct::Empty ? MapClass::Instance.GetMovementZoneType(home, MovementZone::Normal, false) : -1;
		bool need = false;
		bool knowsEnemy = false;

		for (auto const pBld : BuildingClass::Array)
		{
			if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Owner || pBld->Owner == pHouse || pHouse->IsAlliedWith(pBld->Owner)
				|| pBld->Owner->IsNeutral() || !IsEnemyBuildingKnown(pHouse, pBld))
			{
				continue;
			}

			knowsEnemy = true;

			if (homeZone > 1 && MapClass::Instance.GetMovementZoneType(pBld->GetMapCoords(), MovementZone::Normal, pBld->OnBridge) != homeZone)
			{
				need = true;
				break;
			}
		}

		if (!need && !knowsEnemy && MapInfo.Computed)
			need = !MapInfo.LandLinked;

		for (size_t u = 0; !need && u < static_cast<size_t>(UnitClass::Array.Count); ++u)
		{
			auto const pUnit = UnitClass::Array.GetItem(static_cast<int>(u));

			if (pUnit && pUnit->IsAlive && !pUnit->InLimbo && pUnit->Type && pUnit->Type->Naval && pUnit->Owner
				&& pUnit->Owner != pHouse && !pHouse->IsAlliedWith(pUnit->Owner) && !pUnit->Owner->IsNeutral()
				&& IsCellVisibleToAI(pHouse, pUnit->GetCell()) && IsUsefulWaterCell(pUnit->GetMapCoords()))
			{
				need = true;
			}
		}

		if (!need && homeZone > 1 && CountFreeOreFields(pHouse, home, homeZone) == 0 && CountFreeOreFields(pHouse, home, -1) > 0)
			need = true;

		macro.NavalNeed = need;
		return need;
	}

	// TEMP diagnostic (NeuralAI.BeachheadLog.inl).
	std::vector<int> FindBeachheadLogOreZones(HouseClass* pHouse, const std::vector<int>& hubZones);
	void LogBeachheadOre(HouseClass* pHouse, int homeOre, int beachOre, bool hasField, bool rich, int runway, bool urgent);

	// Island ore outlook, every 900 frames: how long the ore of the landmasses we hold (a ConYard or
	// a refinery there) lasts, and the nearest free ore field on another landmass. On a map of small
	// islands the income is spent as it comes in, and once the island's ore is gone there is no money
	// left for the MCV and the transport that would reach the next one (matches #7051 and #7053,
	// Heisenberg: most houses at $1-$15 on a bare island, the other islands' fields untouched; a
	// repro had 2500-4400 credits per 1000 frames for 20000 frames, then a flat 400). The expansion
	// is urgent while that ore lasts less than 20 minutes at the pace it is drained, or holds less
	// than 25000 credits (a small island: planned from the start). Map state, our own objects and the
	// enemy buildings we know, walked in a fixed order: every machine computes the same.
	void UpdateIslandOreOutlook(HouseClass* pHouse)
	{
		if (!pHouse)
			return;

		auto& macro = GetMacroState(pHouse);
		const int now = Unsorted::CurrentFrame;

		if (now - macro.IslandOutlookFrame < 900 && macro.IslandOutlookFrame <= now)
			return;

		const bool wasUrgent = macro.IslandExpansionUrgent;
		macro.IslandOutlookFrame = now;
		macro.IslandExpansionUrgent = false;
		macro.IslandExpansionField = CellStruct::Empty;

		std::vector<int> hubZones;
		std::vector<CellStruct> hubCells;
		CellStruct home = CellStruct::Empty;

		for (auto const pBld : pHouse->Buildings)
		{
			if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type
				|| !(pBld->Type->ConstructionYard || pBld->Type->Refinery || pBld->Type->ResourceDestination))
			{
				continue;
			}

			hubCells.push_back(pBld->GetMapCoords());
			const int zone = MapClass::Instance.GetMovementZoneType(pBld->GetMapCoords(), MovementZone::Normal, pBld->OnBridge);

			if (zone >= 0)
				hubZones.push_back(zone);

			if (home == CellStruct::Empty && pBld->Type->ConstructionYard)
				home = pBld->GetMapCoords();
		}

		std::sort(hubZones.begin(), hubZones.end());
		hubZones.erase(std::unique(hubZones.begin(), hubZones.end()), hubZones.end());

		if (home == CellStruct::Empty || hubZones.empty())
		{
			macro.IslandHomeOre = 0;
			macro.IslandOreDrain = -1;
			macro.IslandOreRunway = -1;
			macro.IslandHubZoneKey = 0;
			macro.HeldOre = 0;
			macro.HeldOreDrain = -1;
			macro.HeldOreRunway = -1;
			macro.HeldOreKey = 0;
			return;
		}

		auto const isHubZone = [&hubZones](int zone)
		{
			return std::binary_search(hubZones.begin(), hubZones.end(), zone);
		};

		// An outpost refinery or yard of ours within 14 cells makes a field held land.
		auto const nearOwnHub = [&hubCells](const CellStruct& cell)
		{
			return std::any_of(hubCells.begin(), hubCells.end(), [&cell](const CellStruct& hub)
				{ return std::max(std::abs(hub.X - cell.X), std::abs(hub.Y - cell.Y)) <= 14; });
		};

		// Known enemy structures: a field within 12 cells of one is theirs, neither ours to mine nor free.
		std::vector<CellStruct> enemyStructures;

		for (auto const pBld : BuildingClass::Array)
		{
			if (pBld && pBld->IsAlive && !pBld->InLimbo && pBld->Type && pBld->Owner && pBld->Owner != pHouse
				&& !pHouse->IsAlliedWith(pBld->Owner) && !pBld->Owner->IsNeutral() && IsEnemyBuildingKnown(pHouse, pBld))
			{
				enemyStructures.push_back(pBld->GetMapCoords());
			}
		}

		auto const nearEnemy = [&enemyStructures](const CellStruct& cell)
		{
			return std::any_of(enemyStructures.begin(), enemyStructures.end(), [&cell](const CellStruct& e)
				{ return std::max(std::abs(e.X - cell.X), std::abs(e.Y - cell.Y)) <= 12; });
		};

		// Ore left on those landmasses: every field block there, the ones we mine and the free ones a
		// land expansion would take (a field counts by its 12x12 block, so one patch is often two or
		// three blocks and a free block next to our refinery is no new field), but not the enemy's.
		// Meanwhile the nearest free field on any other landmass, the island expansion target (same
		// rules as FindFreeOreFieldCell: no own hub within 14 cells, not a teammate's).
		LTRBStruct bounds = MapClass::Instance.MapCoordBounds;

		if (bounds.Right <= bounds.Left || bounds.Bottom <= bounds.Top)
			bounds = LTRBStruct { 0, 0, 511, 511 };

		const int left = std::max(0, bounds.Left);
		const int top = std::max(0, bounds.Top);
		int homeOre = 0;
		int homeFields = 0;
		unsigned int countedKey = 2166136261u;
		const NeuralOreField* pIslandField = nullptr;
		int islandFieldZone = -1;
		int islandFieldMetric = INT_MAX;
		// The ore of the fields we hold (a refinery or yard of ours within 14 cells): the land outlook
		// counts the free fields of our landmass too, so on one continent it lasts the whole map; the
		// held fields are what our harvesters drain now (user, 2026-11-18: foresee the falling income).
		const std::vector<int> heldBlocks = GetHeldOreBlocks(pHouse);
		int heldOre = 0;
		unsigned int heldKey = 2166136261u;
		// TEMP diagnostic (LogBeachheadOre), read by the log only: the part of homeOre on those lands.
		const std::vector<int> beachLogZones = FindBeachheadLogOreZones(pHouse, hubZones);
		int beachLogOre = 0;

		for (auto const& field : GetOreFields())
		{
			if (field.BlockKey < 0 || nearEnemy(field.Cell))
				continue;

			const int fieldZone = MapClass::Instance.GetMovementZoneType(field.Cell, MovementZone::Normal, false);

			// A field on a cell with no zone lies on no landmass at all (matches #10314 and #10325: the
			// free field across water was at zone 65535 from the first frame).
			if (fieldZone < 0 || fieldZone == NoZoneId)
				continue;

			if (!isHubZone(fieldZone))
			{
				// A field whose cell is on no ground (zone 1: a shore, a cliff foot) is no landmass to
				// settle, and one next to a hub of ours is held land. Either one, being the nearest,
				// used to be the only candidate and left the house with no field to go for (match
				// #9885: "free field across water at (0,0) zone 1" from frame 107000 to the end).
				if (fieldZone <= 1 || nearOwnHub(field.Cell))
					continue;

				const int dist = std::max(std::abs(field.Cell.X - home.X), std::abs(field.Cell.Y - home.Y));
				const int metric = dist - (field.SpawnerTree ? 10 : 0) - std::min(4, field.OreCells / 10);

				if (metric < islandFieldMetric && !IsOreFieldTakenByTeam(pHouse, field))
				{
					islandFieldMetric = metric;
					pIslandField = &field;
					islandFieldZone = fieldZone;
				}

				continue;
			}

			homeFields++;
			countedKey = (countedKey ^ static_cast<unsigned int>(field.BlockKey)) * 16777619u;
			const int bx = left + (field.BlockKey / 4096) * 12;
			const int by = top + (field.BlockKey % 4096) * 12;
			int blockOre = 0;

			for (int y = by; y < by + 12; ++y)
			{
				for (int x = bx; x < bx + 12; ++x)
				{
					const CellStruct c { static_cast<short>(x), static_cast<short>(y) };
					auto const pCell = MapClass::Instance.TryGetCellAt(c);

					if (!pCell)
						continue;

					const int value = pCell->GetContainedTiberiumValue();

					if (value > 0 && isHubZone(MapClass::Instance.GetMovementZoneType(c, MovementZone::Normal, false)))
						blockOre += value;
				}
			}

			homeOre += blockOre;

			if (std::binary_search(beachLogZones.begin(), beachLogZones.end(), fieldZone))
				beachLogOre += blockOre;

			if (std::binary_search(heldBlocks.begin(), heldBlocks.end(), field.BlockKey))
			{
				heldOre += blockOre;
				heldKey = (heldKey ^ static_cast<unsigned int>(field.BlockKey)) * 16777619u;
			}
		}

		// Drain per 900 frames from the previous sample of the same field blocks (a new refinery or
		// yard elsewhere, or an enemy base found next to a field, changes what is counted, so that
		// sample is skipped). It is net of what spawner trees grow back and counts what a neighbour
		// on the same island mines too.
		unsigned int zoneKey = countedKey;

		for (const int zone : hubZones)
			zoneKey = (zoneKey ^ static_cast<unsigned int>(zone)) * 16777619u;

		if (macro.IslandHubZoneKey == zoneKey && now >= 1800)
		{
			const int sample = std::max(0, macro.IslandHomeOre - homeOre);
			macro.IslandOreDrain = macro.IslandOreDrain < 0 ? sample : (macro.IslandOreDrain + sample) / 2;
		}

		macro.IslandHubZoneKey = zoneKey;
		macro.IslandHomeOre = homeOre;

		// The held fields' drain from the previous sample of the same held blocks (a refinery placed or
		// lost changes the set and that sample is skipped), net of what spawner trees grow back.
		if (macro.HeldOreKey == heldKey && now >= 1800)
		{
			const int sample = std::max(0, macro.HeldOre - heldOre);
			macro.HeldOreDrain = macro.HeldOreDrain < 0 ? sample : (macro.HeldOreDrain + sample) / 2;
		}

		macro.HeldOreKey = heldKey;
		macro.HeldOre = heldOre;
		macro.HeldOreRunway = macro.HeldOreDrain > 0
			? static_cast<int>(std::min<int64_t>(INT_MAX, static_cast<int64_t>(heldOre) * 900 / macro.HeldOreDrain))
			: -1;
		macro.IslandOreRunway = macro.IslandOreDrain > 0
			? static_cast<int>(std::min<int64_t>(INT_MAX, static_cast<int64_t>(homeOre) * 900 / macro.IslandOreDrain))
			: -1;

		// Urgent while the ore of our land lasts less than 20 minutes at the pace it is drained, or
		// holds less than 25000 credits: such a small island is spent long before its ore runs out (the
		// houses of the Heisenberg repro held 14000-18000 and had no credits left by frame 9000), so
		// its expansion is planned from the start, while the starting credits pay the MCV's
		// prerequisites, the MCV and its ride.
		// A house with IslandExpansionRichCredits in hand takes the free island too, whatever its own
		// ore: the money is there and the field is income and ground of its own (match #9885: a house
		// with 60000 to 190000 credits and its ore growing from 54000 to 108000 stayed on its three
		// landmasses for three hours).
		const bool rich = pHouse->Available_Money() >= IslandExpansionRichCredits;
		const bool runningOut = pIslandField
			&& (homeOre < 25000 || (macro.IslandOreRunway >= 0 && macro.IslandOreRunway < 18000) || rich);
		macro.IslandExpansionUrgent = runningOut;
		macro.IslandExpansionField = pIslandField ? pIslandField->Cell : CellStruct::Empty;
		LogBeachheadOre(pHouse, homeOre, beachLogOre, pIslandField != nullptr, rich, macro.IslandOreRunway, runningOut);

		if (runningOut != wasUrgent || now - macro.IslandExpansionLogFrame >= (runningOut ? 4500 : 9000))
		{
			macro.IslandExpansionLogFrame = now;
			Debug::Log("[NeuralAI] House %d IslandExpansion: %s, home ore %d in %d fields (drain %d per 900 frames, runway %d frames), "
				"%d landmasses held, free field across water at (%d,%d) zone %d, %d credits, frame %d.\n",
				pHouse->ArrayIndex, runningOut ? (rich ? "urgent (rich)" : "urgent") : "not urgent", homeOre, homeFields, macro.IslandOreDrain, macro.IslandOreRunway,
				static_cast<int>(hubZones.size()), macro.IslandExpansionField.X, macro.IslandExpansionField.Y, islandFieldZone,
				pHouse->Available_Money(), now);
		}
	}

	// Multiplayer start locations are waypoints 0..7 (public map knowledge). While no
	// enemy building is known yet, the AI scouts them nearest-first, exactly like a human
	// checking spawn points: it never learns which one an enemy really took until it
	// sees it. A start counts as checked when it belongs to us or an ally, or once it is
	// in sight with no known enemy building around it.
	constexpr int MaxStartWaypoints = 8;

	// The MCV danger rule (McvDanger*, NeuralAI.State.inl), one for the turn home and for the expansion
	// goals: the known enemy buildings that turn a packed MCV back, each with its reach.
	void CollectMcvDangerBuildings(HouseClass* pHouse, std::vector<std::pair<CellStruct, int>>& out)
	{
		out.clear();

		for (auto const pEB : BuildingClass::Array)
		{
			if (!pEB || pEB->InLimbo || !pEB->IsAlive || !pEB->Owner || !pEB->Type || pEB->Type->Immune
				|| pEB->Type->Insignificant || pEB->Type->InvisibleInGame)
			{
				continue;
			}

			if (pEB->Owner == pHouse || pHouse->IsAlliedWith(pEB->Owner) || !IsEnemyBuildingKnown(pHouse, pEB) || pEB->Owner->IsNeutral())
				continue;

			out.emplace_back(pEB->GetMapCoords(), pEB->Type->IsBaseDefense ? McvDangerDefenseCells : McvDangerBuildingCells);
		}
	}

	// A cell within the reach of one of those buildings plus extraCells.
	bool IsInMcvDanger(const std::vector<std::pair<CellStruct, int>>& dangers, const CellStruct& cell, int extraCells)
	{
		return std::any_of(dangers.begin(), dangers.end(), [&](const auto& danger)
		{
			return std::max(std::abs(cell.X - danger.first.X), std::abs(cell.Y - danger.first.Y)) <= danger.second + extraCells;
		});
	}

	// A goal where a packed MCV of the house found no room for its yard lately (McvNoRoomSites).
	bool IsMcvNoRoomSite(HouseClass* pHouse, const CellStruct& cell, int radius = McvNoRoomSiteCells)
	{
		const int now = Unsorted::CurrentFrame;
		auto const& noRoom = GetMacroState(pHouse).McvNoRoomSites;

		return std::any_of(noRoom.begin(), noRoom.end(), [&](const auto& site)
		{
			return site.second > now && std::max(std::abs(cell.X - site.first.X), std::abs(cell.Y - site.first.Y)) <= radius;
		});
	}

	// An expansion goal a packed MCV can reach without turning home: off those reaches by
	// McvSiteDangerMarginCells, off the goals MCVs of the house turned back from lately, and off those
	// where one found no room for its yard (IsMcvNoRoomSite).
	bool IsMcvSiteSafe(HouseClass* pHouse, const std::vector<std::pair<CellStruct, int>>& dangers, const CellStruct& cell)
	{
		if (IsInMcvDanger(dangers, cell, McvSiteDangerMarginCells) || IsMcvNoRoomSite(pHouse, cell))
			return false;

		const int now = Unsorted::CurrentFrame;

		return std::none_of(GetMacroState(pHouse).McvFledSites.begin(), GetMacroState(pHouse).McvFledSites.end(), [&](const auto& fled)
		{
			return fled.second > now && std::max(std::abs(cell.X - fled.first.X), std::abs(cell.Y - fled.first.Y)) <= McvFledSiteCells;
		});
	}

	// A packed MCV cannot unfold at its expansion goal and no free stand near it keeps the distance from our hubs
	// the unfold needs: the goal is kept from the expansion goals of the house for McvNoRoomSiteFrames.
	void NoteMcvNoRoomSite(HouseClass* pHouse, UnitClass* pMcv, const CellStruct& at, int hubDist, const char* why,
		const CellStruct& stand, int standHubDist, int neededHubDist)
	{
		auto& noRoom = GetMacroState(pHouse).McvNoRoomSites;
		const int now = Unsorted::CurrentFrame;
		std::erase_if(noRoom, [now](const auto& site) { return site.second <= now; });
		noRoom.emplace_back(at, now + McvNoRoomSiteFrames);

		// TEMP diagnostic (user, 2026-12-11, «Fix + log»): each goal an MCV found no room on.
		static int noRoomLogSerial = -1;
		static int noRoomLogCount = 0;

		if (noRoomLogSerial != NeuralMatchSerial)
		{
			noRoomLogSerial = NeuralMatchSerial;
			noRoomLogCount = 0;
		}

		if (noRoomLogCount++ < McvNoRoomLogLines)
		{
			const CellStruct goal = pMcv->Destination ? CellClass::Coord2Cell(pMcv->Destination->GetCoords()) : CellStruct::Empty;
			Debug::Log("[NeuralAI] House %d MCV no room (TEMP): %s %u at (%d,%d), %d cells from our nearest hub, goal (%d,%d), cannot unfold "
				"(%s); nearest free stand (%d,%d) %d cells from a hub (needs %d); kept from expansion goals until frame %d, frame %d.\n",
				pHouse->ArrayIndex, pMcv->Type->ID, pMcv->UniqueID, at.X, at.Y, hubDist, goal.X, goal.Y, why ? why : "?", stand.X, stand.Y,
				standHubDist, neededHubDist, now + McvNoRoomSiteFrames, now);
		}
	}

	// A packed MCV turns home for an enemy near it: the goal it drove to (16+ cells from home) is
	// kept from the expansion goals of the house for McvFledSiteFrames.
	void NoteMcvFledSite(HouseClass* pHouse, UnitClass* pMcv, const CellStruct& homeCell)
	{
		if (pMcv->CurrentMission != Mission::Move || !pMcv->Destination)
			return;

		const CellStruct goal = CellClass::Coord2Cell(pMcv->Destination->GetCoords());

		if (homeCell != CellStruct::Empty && goal.DistanceFrom(homeCell) <= 16.0)
			return;

		auto& fledSites = GetMacroState(pHouse).McvFledSites;
		const int now = Unsorted::CurrentFrame;
		std::erase_if(fledSites, [now](const auto& fled) { return fled.second <= now; });

		for (auto const& fled : fledSites)
		{
			if (std::max(std::abs(goal.X - fled.first.X), std::abs(goal.Y - fled.first.Y)) <= McvFledSiteCells)
				return;
		}

		fledSites.emplace_back(goal, now + McvFledSiteFrames);

		// TEMP diagnostic (MCV danger rule): each goal an MCV turned back from.
		static int fledLogSerial = -1;
		static int fledLogCount = 0;

		if (fledLogSerial != NeuralMatchSerial)
		{
			fledLogSerial = NeuralMatchSerial;
			fledLogCount = 0;
		}

		if (fledLogCount++ < McvFledLogLines)
		{
			const CellStruct at = pMcv->GetMapCoords();
			Debug::Log("[NeuralAI] House %d MCV fled site: %s %u at (%d,%d) turns home from its goal (%d,%d), kept from expansion goals until frame %d.\n",
				pHouse->ArrayIndex, pMcv->Type->ID, pMcv->UniqueID, at.X, at.Y, goal.X, goal.Y, now + McvFledSiteFrames);
		}
	}

} // namespace
