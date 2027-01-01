// NeuralAI.Placement.inl: Building placement, base crawl and placement completion.
// Part of NeuralAI.cpp (included in order; one translation unit).

namespace NeuralAIv2
{
	bool QueryActiveNavalYardDirectiveForPlacement(HouseClass* pHouse,
		CellStruct& outAnchor, int& outGroundZone) noexcept;
}

namespace
{
	// Compact per-frame snapshot of every live building footprint. Deploy-site and placement
	// searches test thousands of candidate cells per call; reading the snapshot avoids the
	// virtual GetMapCoords/foundation calls on every building for every candidate (the
	// mid/late-game stutters). Rebuilt on the first query of each frame, from synced game
	// state only, so every client sees the same data.
	struct BuildingFootprint
	{
		HouseClass* Owner;
		BuildingTypeClass* Type;
		short X;
		short Y;
		short W;
		short H;
		bool IsDefense;
	};

	// Every live building footprint now, in BuildingClass::Array order.
	void FillBuildingFootprints(std::vector<BuildingFootprint>& footprints)
	{
		footprints.clear();

		for (auto const pBld : BuildingClass::Array)
		{
			if (!pBld || pBld->InLimbo || !pBld->IsAlive || !pBld->Type || pBld->Type->InvisibleInGame)
				continue;

			const CellStruct bc = pBld->GetMapCoords();
			footprints.push_back({ pBld->Owner, pBld->Type, bc.X, bc.Y,
				static_cast<short>(pBld->Type->GetFoundationWidth()),
				static_cast<short>(pBld->Type->GetFoundationHeight(false)), pBld->Type->IsBaseDefense });
		}
	}

	// A grid of 8x8-cell squares over a footprint list: each square lists the footprints whose cells, or
	// the row and column just past them, touch it. ForEachNear hands out each footprint that touches a
	// rectangle once, so a placement check reads the buildings around a candidate instead of every
	// building of the map. The loops that use it ask the same questions of every footprint they are
	// given and their answers do not depend on the order (any match, or a count), so the answers are
	// those of the whole list.
	struct FootprintIndex
	{
		static constexpr int BucketShift = 3;

		int MinX { 0 };
		int MinY { 0 };
		int Columns { 0 };
		int Rows { 0 };
		std::vector<int> Start {};
		std::vector<int> Items {};
		std::vector<uint32_t> Seen {};
		uint32_t Stamp { 0 };

		void Build(const std::vector<BuildingFootprint>& footprints)
		{
			Columns = 0;
			Rows = 0;
			Start.clear();
			Items.clear();
			Seen.assign(footprints.size(), 0);
			Stamp = 0;

			if (footprints.empty())
				return;

			int maxX = footprints.front().X;
			int maxY = footprints.front().Y;
			MinX = maxX;
			MinY = maxY;

			for (auto const& fp : footprints)
			{
				MinX = std::min(MinX, static_cast<int>(fp.X));
				MinY = std::min(MinY, static_cast<int>(fp.Y));
				maxX = std::max(maxX, fp.X + std::max(0, static_cast<int>(fp.W)));
				maxY = std::max(maxY, fp.Y + std::max(0, static_cast<int>(fp.H)));
			}

			Columns = ((maxX - MinX) >> BucketShift) + 1;
			Rows = ((maxY - MinY) >> BucketShift) + 1;
			Start.assign(static_cast<size_t>(Columns * Rows + 1), 0);

			auto const forBuckets = [this](const BuildingFootprint& fp, auto&& use)
			{
				const int bx0 = (fp.X - MinX) >> BucketShift;
				const int by0 = (fp.Y - MinY) >> BucketShift;
				const int bx1 = (fp.X + std::max(0, static_cast<int>(fp.W)) - MinX) >> BucketShift;
				const int by1 = (fp.Y + std::max(0, static_cast<int>(fp.H)) - MinY) >> BucketShift;

				for (int by = by0; by <= by1; ++by)
				{
					for (int bx = bx0; bx <= bx1; ++bx)
						use(by * Columns + bx);
				}
			};

			for (auto const& fp : footprints)
				forBuckets(fp, [this](int bucket) { ++Start[static_cast<size_t>(bucket + 1)]; });

			for (size_t i = 1; i < Start.size(); ++i)
				Start[i] += Start[i - 1];

			Items.assign(static_cast<size_t>(Start.back()), 0);
			std::vector<int> next(Start.begin(), Start.end() - 1);

			for (int i = 0; i < static_cast<int>(footprints.size()); ++i)
			{
				forBuckets(footprints[static_cast<size_t>(i)],
					[&next, this, i](int bucket) { Items[static_cast<size_t>(next[static_cast<size_t>(bucket)]++)] = i; });
			}
		}

		// Calls visit(index) once for every footprint whose cells, or the row and column just past them,
		// touch the inclusive rectangle (x0,y0)-(x1,y1), and maybe for some others near it; stops when
		// visit returns false.
		template <typename Visit>
		void ForEachNear(int x0, int y0, int x1, int y1, Visit&& visit)
		{
			if (Columns <= 0 || Rows <= 0)
				return;

			x0 = std::max(x0, MinX);
			y0 = std::max(y0, MinY);
			x1 = std::min(x1, MinX + (Columns << BucketShift) - 1);
			y1 = std::min(y1, MinY + (Rows << BucketShift) - 1);

			if (x0 > x1 || y0 > y1)
				return;

			if (++Stamp == 0)
			{
				std::fill(Seen.begin(), Seen.end(), 0);
				Stamp = 1;
			}

			const int bx0 = (x0 - MinX) >> BucketShift;
			const int by0 = (y0 - MinY) >> BucketShift;
			const int bx1 = (x1 - MinX) >> BucketShift;
			const int by1 = (y1 - MinY) >> BucketShift;

			for (int by = by0; by <= by1; ++by)
			{
				for (int bx = bx0; bx <= bx1; ++bx)
				{
					const int bucket = by * Columns + bx;

					for (int k = Start[static_cast<size_t>(bucket)]; k < Start[static_cast<size_t>(bucket + 1)]; ++k)
					{
						const int i = Items[static_cast<size_t>(k)];

						if (Seen[static_cast<size_t>(i)] == Stamp)
							continue;

						Seen[static_cast<size_t>(i)] = Stamp;

						if (!visit(i))
							return;
					}
				}
			}
		}
	};

	std::vector<BuildingFootprint> FootprintCache;
	FootprintIndex FootprintCacheIndex;
	int FootprintCacheFrame = -1;
	int FootprintCacheCount = -1;

	const std::vector<BuildingFootprint>& GetBuildingFootprints()
	{
		if (FootprintCacheFrame != Unsorted::CurrentFrame || FootprintCacheCount != BuildingClass::Array.Count)
		{
			FillBuildingFootprints(FootprintCache);
			FootprintCacheIndex.Build(FootprintCache);
			FootprintCacheFrame = Unsorted::CurrentFrame;
			FootprintCacheCount = BuildingClass::Array.Count;
		}

		return FootprintCache;
	}

	// How far around a candidate's footprint the footprint checks of placement read: the 4-cell spacing
	// of base defenses is the widest of their rules.
	constexpr int FootprintCheckMarginCells = 4;

	// The live buildings' footprints and their index, for the relaxed pass of one placement search
	// (FindSpatialTetrisBuildCell), which reads the buildings as they are rather than the frame's
	// snapshot. Built on the pass's first need; LiveFootprintsSearch names the search it was built for.
	std::vector<BuildingFootprint> LiveFootprints;
	FootprintIndex LiveFootprintIndex;
	int LiveFootprintsSearch = -1;
	int PlacementSearchSerial = 0;

	// The answers of the one-cell street margin check (IsCellClearedOfExitCorridors) of a placement, per
	// house, building type and cell. The strict pass of a search asks it of every candidate that gets
	// that far, the relaxed pass asks the same cells again when the strict pass found nothing, and the
	// fallback searches of PlaceCompletedBuilding (ally site, Island Hold, capture barracks) ask again
	// the cells the search before them asked. Nothing the check reads changes between those asks (the
	// buildings, the map, the frame's footprint snapshot, alliances): an answer is kept while the
	// outermost MarginMemoScope lives, for the frame and building count it was opened at only, and is
	// the answer the check would give again.
	std::unordered_map<uint64_t, bool> MarginMemo;
	int MarginMemoDepth = 0;
	int MarginMemoFrame = -1;
	int MarginMemoCount = -1;

	struct MarginMemoScope
	{
		bool Open { true };

		MarginMemoScope()
		{
			if (MarginMemoDepth++ == 0)
			{
				MarginMemo.clear();
				MarginMemoFrame = Unsorted::CurrentFrame;
				MarginMemoCount = BuildingClass::Array.Count;
			}
		}

		void End()
		{
			if (!Open)
				return;

			Open = false;

			if (--MarginMemoDepth == 0)
				MarginMemo.clear();
		}

		~MarginMemoScope()
		{
			End();
		}

		MarginMemoScope(const MarginMemoScope&) = delete;
		MarginMemoScope& operator=(const MarginMemoScope&) = delete;
	};

	// ---- Expert 1 (Spatial Base Architect) helpers ----

	// Inclusive cell rectangle.
	struct ArchitectRect
	{
		short X0;
		short Y0;
		short X1;
		short Y1;

		bool Overlaps(int x, int y, int w, int h) const
		{
			return x <= this->X1 && x + w - 1 >= this->X0 && y <= this->Y1 && y + h - 1 >= this->Y0;
		}
	};

	// Exit lane of a ground factory: the cells its units walk out through, 3 wide and 3 long from
	// the foundation edge. Weapons factories push their units east out of the door (see
	// BuildingExt::KickOutStuckUnits); other factories use the side nearest to their ExitCoord
	// (leptons from the top-left corner). Aircraft pads, naval yards and ConYards need no lane.
	bool GetFactoryExitLane(const BuildingTypeClass* pType, const CellStruct& topLeft, ArchitectRect& lane)
	{
		if (!pType || pType->Naval || pType->ConstructionYard)
			return false;

		if (!pType->WeaponsFactory && pType->Factory != AbstractType::UnitType && pType->Factory != AbstractType::InfantryType)
			return false;

		const int x = topLeft.X;
		const int y = topLeft.Y;
		const int w = pType->GetFoundationWidth();
		const int h = pType->GetFoundationHeight(false);
		const bool hasExit = pType->ExitCoord.X != 0 || pType->ExitCoord.Y != 0;
		const int exitX = hasExit ? x + pType->ExitCoord.X / Unsorted::LeptonsPerCell : x + w / 2;
		const int exitY = hasExit ? y + pType->ExitCoord.Y / Unsorted::LeptonsPerCell : y + h / 2;
		const int rowY = std::clamp(exitY, y, y + h - 1);
		const int colX = std::clamp(exitX, x, x + w - 1);

		auto make = [](int x0, int y0, int x1, int y1)
		{
			return ArchitectRect { static_cast<short>(x0), static_cast<short>(y0), static_cast<short>(x1), static_cast<short>(y1) };
		};

		if (pType->WeaponsFactory || exitX >= x + w)
			lane = make(x + w, rowY - 1, x + w + 2, rowY + 1);
		else if (exitX < x)
			lane = make(x - 3, rowY - 1, x - 1, rowY + 1);
		else if (exitY < y)
			lane = make(colX - 1, y - 3, colX + 1, y - 1);
		else
			lane = make(colX - 1, y + h, colX + 1, y + h + 2);

		return true;
	}

	// ---- Roads out of the war factories ----

	// A war factory of ours, its exit lane and its road out: Open when the walk from the lane got
	// beyond the base, with the cells it went through (index (Y << 9) + X, the last one first
	// reached beyond the base).
	struct NeuralFactoryRoad
	{
		const BuildingClass* Factory { nullptr };
		ArchitectRect Lane {};
		bool Open { false };
		std::vector<int> Cells {};
	};

	// Marks of the road walk by cell: the serial of the walk that found it two-way ground, or its
	// negative for one that found it is not.
	std::vector<int> RoadWalkMark;
	int RoadWalkSerial = 0;
	int RoadWalkFrame = -1;
	int RoadWalksThisFrame = 0;
	// The base of the house the roads were last asked for: 1 on every cell within
	// FactoryRoadClearCells of one of its buildings.
	std::vector<uint8_t> RoadBaseMask;

	bool IsWarFactoryType(const BuildingTypeClass* pType)
	{
		return pType && !pType->Naval && !pType->ConstructionYard && (pType->WeaponsFactory || pType->Factory == AbstractType::UnitType);
	}

	// Does two-way ground lead from an exit lane to open ground beyond the base? Two-way ground is
	// the cells of walkable 2x2 squares (open ground, no building, steps a vehicle climbs), where
	// two vehicles pass side by side; a one-cell street between buildings is no part of it. Beyond
	// the base is a cell more than FactoryRoadClearCells from every building of the house
	// (RoadBaseMask) and from `pBuilt`, a footprint taken as built. A walk that has not got there
	// in FactoryRoadWalkCells cells counts as closed in. `pCells` receives the cells of the walk;
	// `pGone` is a standing building taken as sold.
	bool WalkFactoryRoad(const ArchitectRect& lane, const ArchitectRect* pBuilt, std::vector<int>* pCells,
		const BuildingClass* pGone = nullptr)
	{
		if (RoadWalkMark.empty())
			RoadWalkMark.assign(PassageGridSide * PassageGridSide, 0);

		if (RoadWalkSerial >= INT_MAX - 1)
		{
			std::fill(RoadWalkMark.begin(), RoadWalkMark.end(), 0);
			RoadWalkSerial = 0;
		}

		const int serial = ++RoadWalkSerial;

		auto const cellAt = [](int x, int y)
		{
			return MapClass::Instance.TryGetCellAt(CellStruct { static_cast<short>(x), static_cast<short>(y) });
		};

		auto const open = [&](int x, int y)
		{
			if (x < 0 || y < 0 || x >= PassageGridSide || y >= PassageGridSide || (pBuilt && pBuilt->Overlaps(x, y, 1, 1))
				|| !IsOpenGroundAt(CellStruct { static_cast<short>(x), static_cast<short>(y) }))
			{
				return false;
			}

			auto const pCell = cellAt(x, y);

			if (!pCell)
				return false;

			auto const pStanding = pCell->GetBuilding();

			return !pStanding || pStanding == pGone;
		};

		// A step between two open cells next to each other: level ground, or one level over a slope.
		auto const steps = [&](int ax, int ay, int bx, int by)
		{
			auto const pA = cellAt(ax, ay);
			auto const pB = cellAt(bx, by);
			const int diff = std::abs(pA->Level - pB->Level);

			return diff == 0 || (diff == 1 && (pA->Level < pB->Level ? pA : pB)->SlopeIndex != 0);
		};

		auto const square = [&](int x, int y)
		{
			return open(x, y) && open(x + 1, y) && open(x, y + 1) && open(x + 1, y + 1) && steps(x, y, x + 1, y)
				&& steps(x, y, x, y + 1) && steps(x + 1, y, x + 1, y + 1) && steps(x, y + 1, x + 1, y + 1);
		};

		auto const beyondBase = [&](int x, int y)
		{
			const int clear = FactoryRoadClearCells;

			return !RoadBaseMask.empty() && RoadBaseMask[(y << 9) + x] == 0
				&& !(pBuilt && pBuilt->Overlaps(x - clear, y - clear, 2 * clear + 1, 2 * clear + 1));
		};

		std::vector<int> queue;
		queue.reserve(FactoryRoadWalkCells + 16);
		bool reached = false;

		// Takes a cell into the walk when it is two-way ground not seen yet.
		auto const take = [&](int x, int y)
		{
			if (reached || x < 1 || y < 1 || x >= PassageGridSide - 1 || y >= PassageGridSide - 1)
				return;

			int& mark = RoadWalkMark[(y << 9) + x];

			if (mark == serial || mark == -serial)
				return;

			if (!(square(x - 1, y - 1) || square(x, y - 1) || square(x - 1, y) || square(x, y)))
			{
				mark = -serial;

				return;
			}

			mark = serial;
			queue.push_back((y << 9) + x);
			reached = beyondBase(x, y);
		};

		for (int y = lane.Y0; y <= lane.Y1; ++y)
		{
			for (int x = lane.X0; x <= lane.X1; ++x)
				take(x, y);
		}

		constexpr int StepX[4] = { 1, 0, -1, 0 };
		constexpr int StepY[4] = { 0, 1, 0, -1 };

		for (size_t head = 0; head < queue.size() && !reached && static_cast<int>(queue.size()) < FactoryRoadWalkCells; ++head)
		{
			const int x = queue[head] & (PassageGridSide - 1);
			const int y = queue[head] >> 9;

			for (int d = 0; d < 4; ++d)
			{
				const int nx = x + StepX[d];
				const int ny = y + StepY[d];

				// A neighbour refused for its step may still come another way.
				if (nx < 1 || ny < 1 || nx >= PassageGridSide - 1 || ny >= PassageGridSide - 1 || !open(nx, ny) || !steps(x, y, nx, ny))
					continue;

				take(nx, ny);
			}
		}

		if (pCells)
			*pCells = std::move(queue);

		return reached;
	}

	// The war factories of a house with their roads, kept FactoryRoadCacheFrames while the
	// buildings on the map stay the same.
	constexpr int FactoryRoadCacheFrames = 300;

	struct NeuralFactoryRoadCache
	{
		int Frame { -1 };
		int Buildings { -1 };
		int Serial { -1 };
		std::vector<NeuralFactoryRoad> Roads {};
	};

	std::array<NeuralFactoryRoadCache, 32> FactoryRoadCaches {};
	// Whose base RoadBaseMask holds, and of which state of the map.
	int RoadBaseMaskHouse = -1;
	int RoadBaseMaskFrame = -1;
	int RoadBaseMaskBuildings = -1;
	int RoadBaseMaskSerial = -1;

	// Marks the base of the house on RoadBaseMask (the walks of this house read it).
	void MarkRoadBase(HouseClass* pHouse)
	{
		const int now = Unsorted::CurrentFrame;

		if (RoadBaseMaskHouse == pHouse->ArrayIndex && RoadBaseMaskSerial == NeuralMatchSerial
			&& RoadBaseMaskBuildings == BuildingClass::Array.Count && now >= RoadBaseMaskFrame
			&& now - RoadBaseMaskFrame < FactoryRoadCacheFrames)
		{
			return;
		}

		RoadBaseMaskHouse = pHouse->ArrayIndex;
		RoadBaseMaskSerial = NeuralMatchSerial;
		RoadBaseMaskBuildings = BuildingClass::Array.Count;
		RoadBaseMaskFrame = now;
		RoadBaseMask.assign(PassageGridSide * PassageGridSide, 0);

		for (auto const pOwnBld : pHouse->Buildings)
		{
			if (!pOwnBld || !pOwnBld->IsAlive || pOwnBld->InLimbo || !pOwnBld->Type || pOwnBld->Type->InvisibleInGame)
				continue;

			const CellStruct at = pOwnBld->GetMapCoords();
			const int x0 = std::max(0, at.X - FactoryRoadClearCells);
			const int y0 = std::max(0, at.Y - FactoryRoadClearCells);
			const int x1 = std::min(PassageGridSide - 1, at.X + pOwnBld->Type->GetFoundationWidth() - 1 + FactoryRoadClearCells);
			const int y1 = std::min(PassageGridSide - 1, at.Y + pOwnBld->Type->GetFoundationHeight(false) - 1 + FactoryRoadClearCells);

			for (int y = y0; y <= y1; ++y)
				std::fill(RoadBaseMask.begin() + ((y << 9) + x0), RoadBaseMask.begin() + ((y << 9) + x1 + 1), static_cast<uint8_t>(1));
		}
	}

	const std::vector<NeuralFactoryRoad>& GetFactoryRoads(HouseClass* pHouse)
	{
		auto& cache = FactoryRoadCaches[std::clamp(pHouse->ArrayIndex, 0, 31)];
		const int now = Unsorted::CurrentFrame;

		if (cache.Serial == NeuralMatchSerial && cache.Buildings == BuildingClass::Array.Count && now >= cache.Frame
			&& now - cache.Frame < FactoryRoadCacheFrames)
		{
			return cache.Roads;
		}

		cache.Serial = NeuralMatchSerial;
		cache.Buildings = BuildingClass::Array.Count;
		cache.Frame = now;
		cache.Roads.clear();
		MarkRoadBase(pHouse);

		for (auto const pOwnBld : pHouse->Buildings)
		{
			NeuralFactoryRoad road {};

			if (!pOwnBld || !pOwnBld->IsAlive || pOwnBld->InLimbo || !IsWarFactoryType(pOwnBld->Type)
				|| !GetFactoryExitLane(pOwnBld->Type, pOwnBld->GetMapCoords(), road.Lane))
			{
				continue;
			}

			road.Factory = pOwnBld;
			road.Open = WalkFactoryRoad(road.Lane, nullptr, &road.Cells);
			cache.Roads.push_back(std::move(road));
		}

		return cache.Roads;
	}

	// Would a building of this type on this cell take the road out of a war factory of ours that
	// has one, or be a war factory with none? It walks the ground only for a footprint that
	// touches a road or stands near its end, at most FactoryRoadWalksPerFrame times per frame;
	// past that it answers no.
	bool ClosesFactoryRoad(HouseClass* pHouse, const BuildingTypeClass* pType, const CellStruct& topLeft)
	{
		if (!pHouse || !pType || pType->Naval || pType->Gate)
			return false;

		if (RoadWalkFrame != Unsorted::CurrentFrame)
		{
			RoadWalkFrame = Unsorted::CurrentFrame;
			RoadWalksThisFrame = 0;
		}

		const int w = pType->GetFoundationWidth();
		const int h = pType->GetFoundationHeight(false);
		const ArchitectRect built { topLeft.X, topLeft.Y, static_cast<short>(topLeft.X + w - 1), static_cast<short>(topLeft.Y + h - 1) };
		const int clear = FactoryRoadClearCells;
		auto const& roads = GetFactoryRoads(pHouse);

		// The walks below read the base of this house.
		MarkRoadBase(pHouse);

		for (auto const& road : roads)
		{
			if (!road.Open || road.Cells.empty())
				continue;

			// A footprint on the road or next to it changes its 2x2 squares; one near its end makes
			// that end part of the base.
			const int endX = road.Cells.back() & (PassageGridSide - 1);
			const int endY = road.Cells.back() >> 9;
			const bool touches = built.Overlaps(endX - clear, endY - clear, 2 * clear + 1, 2 * clear + 1)
				|| std::any_of(road.Cells.begin(), road.Cells.end(), [&](const int idx)
					{ return built.Overlaps((idx & (PassageGridSide - 1)) - 1, (idx >> 9) - 1, 3, 3); });

			if (!touches)
				continue;

			if (RoadWalksThisFrame >= FactoryRoadWalksPerFrame)
				return false;

			++RoadWalksThisFrame;

			if (!WalkFactoryRoad(road.Lane, &built, nullptr))
				return true;
		}

		ArchitectRect ownLane {};

		if (IsWarFactoryType(pType) && GetFactoryExitLane(pType, topLeft, ownLane) && RoadWalksThisFrame < FactoryRoadWalksPerFrame)
		{
			++RoadWalksThisFrame;

			return !WalkFactoryRoad(ownLane, &built, nullptr);
		}

		return false;
	}

	// Does this war factory of the house keep a two-way road out of the base? One the roads do not
	// list yet (just built) counts as having it.
	bool HasFactoryRoadOut(HouseClass* pHouse, const BuildingClass* pFactory)
	{
		if (!pHouse || !pFactory)
			return true;

		for (auto const& road : GetFactoryRoads(pHouse))
		{
			if (road.Factory == pFactory)
				return road.Open;
		}

		return true;
	}

	// A building the house can do without for a road: a tower, an empty silo, or one of a type it
	// owns twice (a power plant only when its loss leaves the power covered). Never what it builds, earns,
	// researches or fires with (ConYard, factories, refineries and miners, radar, spy satellite,
	// superweapons, repair depot), nor one with soldiers or a tank inside, a tunnel or a gate.
	bool IsSpareBuildingForRoad(HouseClass* pHouse, BuildingClass* pBld)
	{
		auto const pType = pBld ? pBld->Type : nullptr;

		if (!pType || !pBld->IsAlive || pBld->InLimbo || pType->Unsellable || pType->ConstructionYard || pType->Naval || pType->Gate
			|| pType->InvisibleInGame || pBld->CurrentMission == Mission::Selling || pBld->QueuedMission == Mission::Selling
			|| pBld->CurrentMission == Mission::Construction)
		{
			return false;
		}

		if (pType->Factory != AbstractType::None || pType->Refinery || pType->ResourceGatherer || pType->ResourceDestination
			|| pType->Radar || pType->SpySat || pType->HasSuperWeapon() || pType->UnitRepair || pType->UndeploysInto
			|| IsTunnelNetworkBuilding(pType) || pBld->Occupants.Count > 0 || pBld->BunkerLinkedItem != nullptr)
		{
			return false;
		}

		// A silo only while the house stores nothing.
		if (pType->IsBaseDefense || (pType->Storage > 0 && pHouse->OwnedTiberium.GetTotalAmount() <= 0))
			return true;

		if (pHouse->CountOwnedNow(pType) < 2)
			return false;

		return pType->PowerBonus <= pType->PowerDrain || pHouse->PowerOutput - pType->PowerBonus >= pHouse->PowerDrain;
	}

	// The cure for a base that closed in every war factory it has (the tight pass of placement, a
	// captured or allied base, buildings older than the road rule): while vehicles stand jammed at
	// home (HeldAtHomeSince), the cheapest spare building (IsSpareBuildingForRoad) whose sale alone
	// opens the road of one of them is sold, at most one per FactoryRoadSellFrames. With one
	// factory on a road nothing is sold: it is the primary one and every vehicle leaves by it.
	void SellFactoryRoadBlock(HouseClass* pHouse)
	{
		auto& macro = GetMacroState(pHouse);
		const int now = Unsorted::CurrentFrame;

		if (macro.HeldAtHomeSince < 0 || now - macro.HeldAtHomeSince < FactoryRoadSellHeldFrames
			|| (now >= macro.LastFactoryRoadCheckFrame && now - macro.LastFactoryRoadCheckFrame < FactoryRoadSellCheckFrames)
			|| (now >= macro.LastFactoryRoadSellFrame && now - macro.LastFactoryRoadSellFrame < FactoryRoadSellFrames))
		{
			return;
		}

		macro.LastFactoryRoadCheckFrame = now;
		auto const& roads = GetFactoryRoads(pHouse);

		if (roads.empty() || std::any_of(roads.begin(), roads.end(), [](auto const& road) { return road.Open; }))
			return;

		// The walks below read the base of this house.
		MarkRoadBase(pHouse);

		// Spare buildings on the pocket of a closed-in factory or next to it, cheapest first.
		struct Candidate
		{
			BuildingClass* Building;
			const NeuralFactoryRoad* Road;
		};

		std::vector<Candidate> candidates;

		for (auto const pBld : pHouse->Buildings)
		{
			if (!IsSpareBuildingForRoad(pHouse, pBld))
				continue;

			const CellStruct at = pBld->GetMapCoords();
			const ArchitectRect around { static_cast<short>(at.X - 1), static_cast<short>(at.Y - 1),
				static_cast<short>(at.X + pBld->Type->GetFoundationWidth()), static_cast<short>(at.Y + pBld->Type->GetFoundationHeight(false)) };

			for (auto const& road : roads)
			{
				const bool onPocket = around.Overlaps(road.Lane.X0, road.Lane.Y0, road.Lane.X1 - road.Lane.X0 + 1, road.Lane.Y1 - road.Lane.Y0 + 1)
					|| std::any_of(road.Cells.begin(), road.Cells.end(), [&](const int idx)
						{ return around.Overlaps(idx & (PassageGridSide - 1), idx >> 9, 1, 1); });

				if (onPocket)
					candidates.push_back({ pBld, &road });
			}
		}

		std::stable_sort(candidates.begin(), candidates.end(), [](auto const& a, auto const& b)
			{ return a.Building->Type->Cost < b.Building->Type->Cost; });

		for (size_t i = 0; i < candidates.size() && i < FactoryRoadSellTests; ++i)
		{
			auto const& [pBld, pRoad] = candidates[i];

			if (!WalkFactoryRoad(pRoad->Lane, nullptr, nullptr, pBld))
				continue;

			const CellStruct at = pBld->GetMapCoords();
			Debug::Log("[NeuralAI] Frame %d | House #%d sells %s at (%d,%d): it closes in a war factory, none of %d has a road out and "
				"vehicles have stood jammed at home for %d frames\n", now, pHouse->ArrayIndex, pBld->Type->ID, at.X, at.Y,
				static_cast<int>(roads.size()), now - macro.HeldAtHomeSince);
			macro.LastFactoryRoadSellFrame = now;
			pBld->Sell(1);

			return;
		}
	}

	// The cells a unit of this type reaches from a cell without crossing a building, a cliff or
	// water, PocketMaxCells + 1 at most (more means the place is open). pOpened counts as gone. A
	// diagonal step needs both cells beside it free: nothing squeezes between two corners.
	size_t FloodPocket(const CellStruct& from, TechnoTypeClass* pType, const BuildingClass* pOpened, std::vector<CellStruct>& cells)
	{
		cells.clear();
		std::unordered_set<int> seen;

		auto const keyOf = [](const CellStruct& cell) { return (static_cast<int>(cell.Y) << 16) | static_cast<unsigned short>(cell.X); };

		auto const passable = [&](const CellStruct& cell)
		{
			auto const pCell = MapClass::Instance.TryGetCellAt(cell);

			if (!pCell)
				return false;

			if (auto const pBld = pCell->GetBuilding())
				return pBld == pOpened && pCell->LandType != LandType::Water;

			return pCell->IsClearToMove(pType->SpeedType, true, true, -1, pType->MovementZone, -1, false);
		};

		cells.push_back(from);
		seen.insert(keyOf(from));

		for (size_t i = 0; i < cells.size() && cells.size() <= PocketMaxCells; ++i)
		{
			const CellStruct at = cells[i];

			for (int dy = -1; dy <= 1; ++dy)
			{
				for (int dx = -1; dx <= 1; ++dx)
				{
					const CellStruct next { static_cast<short>(at.X + dx), static_cast<short>(at.Y + dy) };

					if ((dx == 0 && dy == 0) || seen.contains(keyOf(next)) || !passable(next))
						continue;

					if (dx != 0 && dy != 0 && (!passable({ static_cast<short>(at.X + dx), at.Y }) || !passable({ at.X, static_cast<short>(at.Y + dy) })))
						continue;

					seen.insert(keyOf(next));
					cells.push_back(next);
				}
			}
		}

		return cells.size();
	}

	// The cure for units shut in a pocket closed by our own buildings (user; soldiers a barracks
	// let out between cliffs and buildings stood there 14000 frames, match #10776, and the engine
	// failed 30000 path searches from their cells): see PocketShutFrames.
	void SellPocketBlock(HouseClass* pHouse)
	{
		auto& macro = GetMacroState(pHouse);
		const int now = Unsorted::CurrentFrame;

		if (PathBackoffSerial != NeuralMatchSerial || PocketFails.empty()
			|| (now >= macro.LastPocketCheckFrame && now - macro.LastPocketCheckFrame < PocketCheckFrames)
			|| (now >= macro.LastPocketSellFrame && now - macro.LastPocketSellFrame < PocketSellFrames))
		{
			return;
		}

		macro.LastPocketCheckFrame = now;

		// Ground units of ours whose path searches keep failing from where they stand.
		std::vector<FootClass*> shut;

		auto const consider = [&](FootClass* pFoot)
		{
			if (!pFoot || pFoot->Owner != pHouse || !pFoot->IsAlive || pFoot->InLimbo || pFoot->IsInAir() || pFoot->OnBridge
				|| pFoot->GetTechnoType()->Naval)
			{
				return;
			}

			auto const it = PocketFails.find(pFoot->UniqueID);

			if (it == PocketFails.end())
				return;

			auto const& fails = it->second;

			if (fails.TwoGoals && fails.Fails >= PocketShutFails && now >= fails.LastFrame && now - fails.LastFrame <= PocketFailGapFrames
				&& now - fails.FirstFrame >= PocketShutFrames && fails.Cell.DistanceFrom(pFoot->GetMapCoords()) <= PocketStepCells)
			{
				shut.push_back(pFoot);
			}
		};

		for (auto const pInf : InfantryClass::Array)
			consider(pInf);

		for (auto const pUnit : UnitClass::Array)
			consider(pUnit);

		if (shut.size() < PocketShutUnits)
			return;

		auto const keyOf = [](const CellStruct& cell) { return (static_cast<int>(cell.Y) << 16) | static_cast<unsigned short>(cell.X); };
		std::vector<CellStruct> pocket;
		std::unordered_set<int> pocketCells;
		FootClass* pSeed = nullptr;
		size_t inside = 0;
		std::unordered_set<const FootClass*> tried;

		// The first pocket that holds enough of them.
		for (auto const pFoot : shut)
		{
			if (tried.contains(pFoot))
				continue;

			if (FloodPocket(pFoot->GetMapCoords(), pFoot->GetTechnoType(), nullptr, pocket) > PocketMaxCells)
			{
				tried.insert(pFoot);
				continue;
			}

			pocketCells.clear();

			for (auto const& cell : pocket)
				pocketCells.insert(keyOf(cell));

			inside = 0;

			for (auto const pOther : shut)
			{
				if (pocketCells.contains(keyOf(pOther->GetMapCoords())))
				{
					tried.insert(pOther);
					++inside;
				}
			}

			if (inside >= PocketShutUnits)
			{
				pSeed = pFoot;
				break;
			}
		}

		if (!pSeed)
			return;

		// Our buildings on the edge of the pocket that the house can do without, cheapest first.
		std::vector<BuildingClass*> edge;
		std::vector<BuildingClass*> candidates;

		for (auto const& cell : pocket)
		{
			for (int dy = -1; dy <= 1; ++dy)
			{
				for (int dx = -1; dx <= 1; ++dx)
				{
					auto const pCell = MapClass::Instance.TryGetCellAt(CellStruct { static_cast<short>(cell.X + dx), static_cast<short>(cell.Y + dy) });
					auto const pBld = pCell ? pCell->GetBuilding() : nullptr;

					if (pBld && pBld->Owner == pHouse && std::find(edge.begin(), edge.end(), pBld) == edge.end())
						edge.push_back(pBld);
				}
			}
		}

		for (auto const pBld : edge)
		{
			auto const pType = pBld->Type;
			const int category = FactoryCapCategory(pType);
			const bool spareFactory = (category == 0 || category == 1) && pHouse->CountOwnedNow(pType) >= 2 && !pType->Unsellable
				&& pBld->IsAlive && !pBld->InLimbo && pBld->CurrentMission != Mission::Selling && pBld->QueuedMission != Mission::Selling
				&& pBld->CurrentMission != Mission::Construction;

			if (spareFactory || IsSpareBuildingForRoad(pHouse, pBld))
				candidates.push_back(pBld);
		}

		std::stable_sort(candidates.begin(), candidates.end(), [](const BuildingClass* a, const BuildingClass* b)
			{ return a->Type->Cost != b->Type->Cost ? a->Type->Cost < b->Type->Cost : a->UniqueID < b->UniqueID; });

		const CellStruct seedCell = pSeed->GetMapCoords();
		std::vector<CellStruct> opened;

		for (size_t i = 0; i < candidates.size() && i < PocketSellTests; ++i)
		{
			auto const pBld = candidates[i];

			if (FloodPocket(seedCell, pSeed->GetTechnoType(), pBld, opened) <= PocketMaxCells)
				continue;

			const CellStruct at = pBld->GetMapCoords();
			Debug::Log("[NeuralAI] Frame %d | House #%d sells %s at (%d,%d): it closes a pocket of %d cells around (%d,%d) where %d units "
				"of ours are shut in\n", now, pHouse->ArrayIndex, pBld->Type->ID, at.X, at.Y, static_cast<int>(pocket.size()), seedCell.X,
				seedCell.Y, static_cast<int>(inside));
			macro.LastPocketSellFrame = now;
			macro.PocketClearFrom = at;
			macro.PocketClearTo = { static_cast<short>(at.X + pBld->Type->GetFoundationWidth() - 1),
				static_cast<short>(at.Y + pBld->Type->GetFoundationHeight(false) - 1) };
			macro.PocketClearUntil = now + PocketClearFrames;
			pBld->Sell(1);

			return;
		}

		// TEMP diagnostic: shut in, and no single building the house can spare opens the pocket.
		if (now - macro.LastPocketLogFrame >= PocketLogFrames || now < macro.LastPocketLogFrame)
		{
			macro.LastPocketLogFrame = now;
			Debug::Log("[NeuralAI] House %d pocket DIAG: %d units shut in a pocket of %d cells around (%d,%d), %d buildings of ours on "
				"its edge, %d to spare, none opens it by itself, frame %d.\n", pHouse->ArrayIndex, static_cast<int>(inside),
				static_cast<int>(pocket.size()), seedCell.X, seedCell.Y, static_cast<int>(edge.size()), static_cast<int>(candidates.size()), now);
		}
	}

	// The launch ring of the ring-limited superweapons (SW.RangeMaximum > 0, e.g. an EMP cannon) a
	// building type fires: listed in their EMPulse.Cannons, else EMPulseCannon=yes for an EMPulse type,
	// else granting the superweapon itself. The largest maximum (cells) and its minimum; 0 when none.
	double GetLaunchRingOf(const BuildingTypeClass* pType, double& outMin)
	{
		outMin = 0.0;
		double best = 0.0;

		if (!pType)
			return best;

		auto const pBldExt = BuildingTypeExt::ExtMap.Find(const_cast<BuildingTypeClass*>(pType));

		for (auto const pSWType : SuperWeaponTypeClass::Array)
		{
			if (!pSWType)
				continue;

			auto const& aim = GetSWTargeting(pSWType);

			if (aim.RangeMax <= 0.0 || aim.RangeMax <= best)
				continue;

			bool fires = false;

			if (!aim.Cannons.empty())
			{
				fires = std::any_of(aim.Cannons.begin(), aim.Cannons.end(),
					[pType](const std::string& id) { return _stricmp(id.c_str(), pType->ID) == 0; });
			}
			else if (aim.IsEMPulse)
			{
				fires = pType->EMPulseCannon;
			}
			else if (pBldExt)
			{
				for (int i = 0; i < pBldExt->GetSuperWeaponCount() && !fires; ++i)
					fires = pBldExt->GetSuperWeaponIndex(i) == pSWType->ArrayIndex;
			}

			if (fires)
			{
				best = aim.RangeMax;
				outMin = std::max(0.0, aim.RangeMin);
			}
		}

		return best;
	}

	// Radius in cells of the area a superweapon type destroys, read from its own data (Phobos
	// Detonate weapon / warhead, its WeaponType, the rules' nuke, lightning storm and dominator
	// settings). 0 for superweapons that hit no area (Iron Curtain, Chronosphere, paradrops, spy
	// plane, force shield, reveal), so they never spread a base for nothing.
	int GetSuperWeaponStrikeRadius(SuperWeaponTypeClass* pSW)
	{
		if (!pSW)
			return 0;

		double spread = 0.0;

		auto addWarhead = [&spread](const WarheadTypeClass* pWH)
		{
			if (pWH)
				spread = std::max(spread, static_cast<double>(pWH->CellSpread));
		};

		auto addWeapon = [&addWarhead](const WeaponTypeClass* pW)
		{
			if (pW && pW->Damage > 0)
				addWarhead(pW->Warhead);
		};

		if (auto const pSWExt = SWTypeExt::TryFetch(pSW))
		{
			addWeapon(pSWExt->Detonate_Weapon.Get());
			addWarhead(pSWExt->Detonate_Warhead.Get());
		}

		addWeapon(pSW->WeaponType);

		if (auto const pRules = RulesClass::Instance)
		{
			switch (pSW->Type)
			{
			case SuperWeaponType::Nuke:
				addWarhead(pRules->NukeWarhead);
				break;
			case SuperWeaponType::LightningStorm:
				spread = std::max(spread, static_cast<double>(pRules->LightningCellSpread));
				break;
			case SuperWeaponType::PsychicDominator:
				spread = std::max(spread, static_cast<double>(pRules->DominatorCaptureRange));
				break;
			default:
				break;
			}
		}

		return static_cast<int>(std::ceil(spread));
	}

	// Key buildings a house had at its last placement search and the ones it lost since, so
	// Expert 1 rebuilds a destroyed factory, refinery or power plant where it stood. Plain
	// bookkeeping for every house (synced state only); tied to NeuralMatchSerial.
	struct ArchitectSite
	{
		DWORD ID;
		int TypeIndex;
		CellStruct Cell;
		bool Selling;
	};

	struct ArchitectLostSite
	{
		int TypeIndex;
		CellStruct Cell;
		int LostFrame;
	};

	struct ArchitectHouseMemory
	{
		int MatchSerial { -1 };
		std::vector<ArchitectSite> Alive {};
		std::vector<ArchitectLostSite> Lost {};
	};

	std::vector<ArchitectHouseMemory> ArchitectMemory;

	// A lost site is worth remembering for 10 game minutes.
	constexpr int ArchitectLostSiteFrames = 9000;

	bool IsArchitectKeyType(const BuildingTypeClass* pType)
	{
		if (!pType || pType->ConstructionYard || pType->IsBaseDefense || pType->Insignificant || pType->InvisibleInGame
			|| pType->UndeploysInto || pType->PowersUpBuilding[0])
		{
			return false;
		}

		return pType->Factory != AbstractType::None || pType->WeaponsFactory || pType->Refinery || pType->ResourceDestination
			|| pType->PowerBonus > pType->PowerDrain || pType->Radar || pType->HasSuperWeapon() || pType->UnitRepair
			|| pType->Cost >= 1000;
	}

	ArchitectHouseMemory& UpdateArchitectMemory(HouseClass* pHouse)
	{
		const size_t idx = static_cast<size_t>(std::max(0, pHouse->ArrayIndex));

		if (ArchitectMemory.size() <= idx)
			ArchitectMemory.resize(idx + 1);

		auto& mem = ArchitectMemory[idx];

		if (mem.MatchSerial != NeuralMatchSerial)
		{
			mem = ArchitectHouseMemory {};
			mem.MatchSerial = NeuralMatchSerial;
		}

		std::vector<ArchitectSite> now;
		now.reserve(mem.Alive.size() + 8);

		for (auto const pBld : pHouse->Buildings)
		{
			if (pBld && pBld->IsAlive && !pBld->InLimbo && IsArchitectKeyType(pBld->Type))
			{
				now.push_back({ pBld->UniqueID, pBld->Type->ArrayIndex, pBld->GetMapCoords(),
					pBld->CurrentMission == Mission::Selling || pBld->QueuedMission == Mission::Selling });
			}
		}

		std::sort(now.begin(), now.end(), [](const ArchitectSite& a, const ArchitectSite& b) { return a.ID < b.ID; });

		// Gone since the last search and not being sold then: destroyed or captured.
		for (auto const& old : mem.Alive)
		{
			const bool stillThere = std::binary_search(now.begin(), now.end(), old,
				[](const ArchitectSite& a, const ArchitectSite& b) { return a.ID < b.ID; });

			if (!stillThere && !old.Selling)
			{
				if (mem.Lost.size() >= 12)
					mem.Lost.erase(mem.Lost.begin());

				mem.Lost.push_back({ old.TypeIndex, old.Cell, Unsorted::CurrentFrame });
			}
		}

		// Forget sites that are too old or rebuilt (a key building of ours stands there again).
		mem.Lost.erase(std::remove_if(mem.Lost.begin(), mem.Lost.end(), [&now](const ArchitectLostSite& site)
			{
				return Unsorted::CurrentFrame - site.LostFrame > ArchitectLostSiteFrames
					|| std::any_of(now.begin(), now.end(), [&site](const ArchitectSite& s) { return s.Cell == site.Cell; });
			}), mem.Lost.end());

		mem.Alive = std::move(now);

		return mem;
	}

	// A land passage needs LandPassageLaneCells clear cells beside a building on one of every two
	// opposite sides.
	constexpr int LandPassageLaneCells = 2;

	// A land building that closes a passage: one whose footprint stands on a passage mouth (bridge
	// end, tunnel tube) or leaves a lane of one cell on one (FootprintLeavesLaneOnPassageMouth), or
	// one bigger than a cell with closed ground (water, cliff, map edge; other
	// buildings do not count, a base keeps its one-cell streets) within LandPassageLaneCells on both
	// opposite sides of its footprint, so what passes there is left a lane of one cell or none.
	// Placement skips such cells while it has any other and takes them last when it has not.
	bool ClosesLandPassage(BuildingTypeClass* pType, const CellStruct& topLeft)
	{
		if (!pType || pType->Naval)
			return false;

		const int w = pType->GetFoundationWidth();
		const int h = pType->GetFoundationHeight(false);

		if (FootprintBlocksPassageMouth(topLeft, w, h))
			return true;

		if (w * h <= 1)
			return false;

		// A side is closed when less than three quarters of the strip beside it is open ground.
		auto const sideClosed = [](int x0, int y0, int x1, int y1)
		{
			int open = 0;
			int total = 0;

			for (int y = y0; y <= y1; ++y)
			{
				for (int x = x0; x <= x1; ++x)
				{
					const CellStruct c { static_cast<short>(x), static_cast<short>(y) };
					++total;

					if (IsOpenGroundAt(c))
						++open;
				}
			}

			return open * 4 < total * 3;
		};

		const int x0 = topLeft.X;
		const int y0 = topLeft.Y;
		const int x1 = topLeft.X + w - 1;
		const int y1 = topLeft.Y + h - 1;
		const int lane = LandPassageLaneCells;

		return (sideClosed(x0 - lane, y0, x0 - 1, y1) && sideClosed(x1 + 1, y0, x1 + lane, y1))
			|| (sideClosed(x0, y0 - lane, x1, y0 - 1) && sideClosed(x0, y1 + 1, x1, y1 + lane));
	}

	// The sector of home a defense with nothing else to answer goes to (DefenseSector*): the most
	// threat per defense of its kind already standing there; -1 with no threat known.
	int PickDefenseSector(HouseClass* pHouse, bool antiAir)
	{
		const CellStruct home = GetHouseHomeCell(pHouse);

		if (home == CellStruct::Empty)
			return -1;

		auto const& macro = GetMacroState(pHouse);
		std::array<int, 8> weights = antiAir ? macro.AirAttackSectorWeight : macro.AttackSectorWeight;
		const std::array<int, 8> airValues = antiAir ? EnemyAirValueByOwner(pHouse) : std::array<int, 8> {};
		std::array<int, 32> nearestDist {};
		std::array<CellStruct, 32> nearestCell {};
		std::array<bool, 32> nearestIsAirBase {};
		nearestDist.fill(-1);

		for (auto const& info : GetKnownEnemyBuildingCache(pHouse).Entries)
		{
			const int owner = info.Building->Owner->ArrayIndex;

			if (owner < 0 || owner >= 32)
				continue;

			const bool isAirBase = info.Building->Type->Factory == AbstractType::AircraftType || info.Building->Type->Helipad;

			// Guns that shoot up answer an enemy with air bases, or one whose aircraft were seen.
			if (antiAir && !isAirBase && (owner >= 8 || airValues[static_cast<size_t>(owner)] <= 0))
				continue;

			const int dist = static_cast<int>(home.DistanceFrom(info.Coords));
			const size_t i = static_cast<size_t>(owner);

			// An air base comes before any other building of the same enemy.
			if (nearestDist[i] < 0 || (antiAir && isAirBase && !nearestIsAirBase[i])
				|| ((!antiAir || isAirBase == nearestIsAirBase[i]) && dist < nearestDist[i]))
			{
				nearestDist[i] = dist;
				nearestCell[i] = info.Coords;
				nearestIsAirBase[i] = isAirBase;
			}
		}

		for (size_t i = 0; i < nearestDist.size(); ++i)
		{
			if (nearestDist[i] < 0)
				continue;

			const int sector = AttackSectorOf(home, nearestCell[i]);

			if (sector >= 0)
				weights[static_cast<size_t>(sector)] += DefenseSectorProximityValue * DefenseSectorNearCells / std::max(DefenseSectorNearCells, nearestDist[i]);
		}

		std::array<int, 8> defenses {};

		for (auto const pOwnBld : pHouse->Buildings)
		{
			if (!pOwnBld || pOwnBld->InLimbo || !pOwnBld->IsAlive || !pOwnBld->Type || !pOwnBld->Type->IsBaseDefense
				|| IsTunnelNetworkBuilding(pOwnBld->Type))
			{
				continue;
			}

			bool antiInf = false;
			bool antiArmor = false;
			bool shootsUp = false;
			bool pureAA = false;
			bool unarmedBunker = false;
			GetDefenseCapabilities(pOwnBld->Type, antiInf, antiArmor, shootsUp, pureAA, unarmedBunker);

			if (antiAir ? !shootsUp : (pureAA || unarmedBunker))
				continue;

			const CellStruct dc = pOwnBld->GetMapCoords();

			if (home.DistanceFrom(dc) > DefenseSectorTowerCells)
				continue;

			const int sector = AttackSectorOf(home, dc);

			if (sector >= 0)
				defenses[static_cast<size_t>(sector)]++;
		}

		int best = -1;
		int bestNeed = 0;

		for (int s = 0; s < 8; ++s)
		{
			const int need = weights[static_cast<size_t>(s)] * 10 / (defenses[static_cast<size_t>(s)] + 1);

			if (weights[static_cast<size_t>(s)] > 0 && need > bestNeed)
			{
				bestNeed = need;
				best = s;
			}
		}

		return best;
	}
}

bool NeuralAI::IsCellClearedOfExitCorridors(HouseClass* pHouse, BuildingTypeClass* pType, CellStruct candidateCell)
{
	return CellClearedOfExitCorridors(pHouse, pType, candidateCell);
}

// A slave miner deploys where the engine finds room nearest to the cell it heads for, its ore
// (SlaveManagerClass::Where_To_Deploy, with MapClass::NearByLocation), and no placement rule of
// ours sees that spot (match #36055, Skull Islands: a miner deployed two cells from the end of a
// bridge left the way out one cell wide). When the engine's spot stands on a passage mouth or
// leaves a lane of one cell on one (FootprintBlocksPassageMouth), the nearest spot to `around`
// that does neither is taken, asked of NearByLocation the way the engine asks it and within two
// thirds of the slaves' reach of `around`, so they still mine that ore. Only candidates off the
// mouths are asked, so the asks are not spent where no spot can be taken. With none, a spot that
// stands on a mouth but leaves no lane of one cell is taken when the engine's spot leaves one, and
// otherwise the engine's spot stays: a field is never left without its miner. Map state only.
bool NeuralAI::MoveSlaveMinerDeploySpot(TechnoClass* pMiner, CellStruct around, CellStruct& topLeft)
{
	if (!pMiner || !pMiner->Owner || !MapClass::Instance.CoordinatesLegal(topLeft) || !MapClass::Instance.CoordinatesLegal(around))
		return false;

	BuildingTypeClass* pType = nullptr;

	if (auto const pBld = abstract_cast<BuildingClass*>(pMiner))
		pType = pBld->Type;
	else if (auto const pUnit = abstract_cast<UnitClass*>(pMiner))
		pType = pUnit->Type ? pUnit->Type->DeploysInto : nullptr;

	if (!pType || pType->Naval)
		return false;

	const int w = pType->GetFoundationWidth();
	const int h = pType->GetFoundationHeight(false);

	if (!FootprintBlocksPassageMouth(topLeft, w, h))
		return false;

	const int scan = RulesClass::Instance ? RulesClass::Instance->SlaveMinerSlaveScan / Unsorted::LeptonsPerCell : 14;
	const int maxDist = std::clamp(scan * 2 / 3, 3, 12);
	const int zone = MapClass::Instance.GetMovementZoneType(CellClass::Coord2Cell(pMiner->GetCoords()), MovementZone::Normal, false);
	auto const cheb = [](const CellStruct& a, const CellStruct& b) { return std::max(std::abs(a.X - b.X), std::abs(a.Y - b.Y)); };

	// A spot on a mouth that leaves room is worth taking only in place of one that leaves a lane.
	const bool engineLeavesLane = FootprintLeavesLaneOnPassageMouth(topLeft, w, h);
	std::vector<CellStruct> tried { topLeft };
	CellStruct best = CellStruct::Empty;
	CellStruct roomy = CellStruct::Empty;
	int bestDist = INT_MAX;
	int roomyDist = INT_MAX;
	int asked = 0;
	constexpr int MostAsked = 200;

	auto const keepNearest = [](CellStruct& keep, int& keepDist, const CellStruct& spot, int dist)
	{
		if (dist < keepDist || (dist == keepDist && (spot.Y < keep.Y || (spot.Y == keep.Y && spot.X < keep.X))))
		{
			keepDist = dist;
			keep = spot;
		}
	};

	for (int r = 1; r <= maxDist && best == CellStruct::Empty && asked < MostAsked; ++r)
	{
		for (int dy = -r; dy <= r && asked < MostAsked; ++dy)
		{
			for (int dx = -r; dx <= r && asked < MostAsked; ++dx)
			{
				if (std::abs(dx) != r && std::abs(dy) != r)
					continue;

				const CellStruct from { static_cast<short>(around.X + dx), static_cast<short>(around.Y + dy) };

				if (!MapClass::Instance.CoordinatesLegal(from) || FootprintLeavesLaneOnPassageMouth(from, w, h)
					|| (IsFootprintOnPassageMouth(from, w, h) && (!engineLeavesLane || roomy != CellStruct::Empty)))
				{
					continue;
				}

				++asked;
				const CellStruct spot = MapClass::Instance.NearByLocation(from, SpeedType::Track, zone, MovementZone::Normal, false, w, h,
					true, false, false, false, around, false, true);

				if (!MapClass::Instance.CoordinatesLegal(spot) || cheb(spot, around) > maxDist
					|| std::find(tried.begin(), tried.end(), spot) != tried.end())
				{
					continue;
				}

				tried.push_back(spot);

				if (FootprintLeavesLaneOnPassageMouth(spot, w, h))
					continue;

				const int dist = cheb(spot, around) * 1024 + static_cast<int>(CellDistanceSq(spot, around));

				if (!IsFootprintOnPassageMouth(spot, w, h))
					keepNearest(best, bestDist, spot, dist);
				else if (engineLeavesLane)
					keepNearest(roomy, roomyDist, spot, dist);
			}
		}
	}

	const bool usesRoomy = best == CellStruct::Empty && roomy != CellStruct::Empty;

	if (usesRoomy)
		best = roomy;

	// TEMP diagnostic: each slave miner spot moved off a passage mouth, or kept for want of another.
	Debug::Log("[NeuralAI] House %d slave miner %s %u: deploy spot (%d,%d) %s a passage mouth, %s (%d,%d) around (%d,%d), "
		"%d asked within %d cells, frame %d.\n", pMiner->Owner->ArrayIndex, pType->ID, pMiner->UniqueID, topLeft.X, topLeft.Y,
		engineLeavesLane ? "leaves a lane of one cell on" : "stands on",
		best == CellStruct::Empty ? "kept, no other spot" : usesRoomy ? "moved, still on a mouth but with room, to" : "moved to",
		best.X, best.Y, around.X, around.Y, asked, maxDist, Unsorted::CurrentFrame);

	if (best == CellStruct::Empty)
		return false;

	topLeft = best;

	return true;
}

// The deploy site searches of the base deployers (NeuralAI.MobileFactory.inl) ask it outside the class.
static bool CellClearedOfExitCorridors(HouseClass* pHouse, BuildingTypeClass* pType, CellStruct candidateCell)
{
	const int candW = pType->GetFoundationWidth();
	const int candH = pType->GetFoundationHeight(false);
	const bool isCandDefense = pType->IsBaseDefense;

	if (ClosesLandPassage(pType, candidateCell))
		return false;

	// Only the footprints near the candidate (FootprintCacheIndex): every rule below returns false on a
	// footprint within the quick reject's reach, whatever the order they are read in.
	auto const& footprints = GetBuildingFootprints();
	bool cleared = true;
	constexpr int Reach = FootprintCheckMarginCells;

	FootprintCacheIndex.ForEachNear(candidateCell.X - Reach, candidateCell.Y - Reach, candidateCell.X + candW + Reach,
		candidateCell.Y + candH + Reach, [&](int index)
	{
		auto const& fp = footprints[static_cast<size_t>(index)];

		// Quick reject: nothing farther than the footprints plus the 4-cell turret spacing matters.
		if (fp.X > candidateCell.X + candW + 4 || fp.X + fp.W + 4 < candidateCell.X || fp.Y > candidateCell.Y + candH + 4
			|| fp.Y + fp.H + 4 < candidateCell.Y)
		{
			return true;
		}

		auto const pExType = fp.Type;
		const CellStruct exCell { fp.X, fp.Y };
		const int exW = fp.W;
		const int exH = fp.H;
		auto const pExOwner = fp.Owner;

		// Strictly prevent overlapping any existing building footprint on the map
		if ((candidateCell.X < exCell.X + exW) && (candidateCell.X + candW > exCell.X)
			&& (candidateCell.Y < exCell.Y + exH) && (candidateCell.Y + candH > exCell.Y))
		{
			cleared = false;
			return false;
		}

		if (pExOwner != pHouse && (!pExOwner || !pHouse->IsAlliedWith(pExOwner)))
			return true;

		// Enforce minimum 4-cell spacing between Base Defense turrets so the AI
		// spreads defenses along the perimeter instead of clumping
		if (isCandDefense && pExType->IsBaseDefense)
		{
			const int turretDist = std::abs(candidateCell.X - exCell.X) + std::abs(candidateCell.Y - exCell.Y);

			if (turretDist < 4)
			{
				cleared = false;
				return false;
			}
		}

		// Enforce a 1-cell street margin between non-defense structures when
		// Adjacent >= 2 (from AdvAI). Note: A 1-cell gap equals Chebyshev
		// foundation distance 2, which fits inside standard Adjacent=2 while
		// keeping a passable 1-cell road around all 4 sides of every Factory,
		// Refinery, and ConYard!
		const int basePad = (!isCandDefense && !pExType->IsBaseDefense && pType->Adjacent >= 2) ? 1 : 0;
		if (basePad > 0)
		{
			const int exMinX = exCell.X - basePad;
			const int exMaxX = exCell.X + exW + basePad;
			const int exMinY = exCell.Y - basePad;
			const int exMaxY = exCell.Y + exH + basePad;
			const bool overlapX = (candidateCell.X < exMaxX) && (candidateCell.X + candW > exMinX);
			const bool overlapY = (candidateCell.Y < exMaxY) && (candidateCell.Y + candH > exMinY);
			if (overlapX && overlapY)
			{
				cleared = false;
				return false;
			}
		}

		return true;
	});

	if (!cleared)
		return false;

	// Last, as it walks the ground around the footprint: never where the building cuts it or leaves
	// it a one-cell lane (a gate lets our units through).
	if (!pType->Naval && !pType->Gate && FootprintCutsLandWay(candidateCell, candW, candH, true))
		return false;

	return true;
}

// CellClearedOfExitCorridors with the answers of this placement kept (MarginMemo): the same answer the
// check gives, read back when a later pass or fallback search of the placement asks the same cell.
static bool CellClearedOfExitCorridorsRemembered(HouseClass* pHouse, BuildingTypeClass* pType, CellStruct candidateCell)
{
	if (MarginMemoDepth <= 0 || MarginMemoFrame != Unsorted::CurrentFrame || MarginMemoCount != BuildingClass::Array.Count)
		return CellClearedOfExitCorridors(pHouse, pType, candidateCell);

	const uint64_t key = (static_cast<uint64_t>(static_cast<uint32_t>(pHouse->ArrayIndex) & 0xFFFFu) << 48)
		| (static_cast<uint64_t>(static_cast<uint32_t>(pType->ArrayIndex) & 0xFFFFu) << 32)
		| (static_cast<uint64_t>(static_cast<uint16_t>(candidateCell.X)) << 16) | static_cast<uint64_t>(static_cast<uint16_t>(candidateCell.Y));

	if (auto const it = MarginMemo.find(key); it != MarginMemo.end())
		return it->second;

	const bool cleared = CellClearedOfExitCorridors(pHouse, pType, candidateCell);
	MarginMemo.emplace(key, cleared);

	return cleared;
}

CellStruct NeuralAI::FindSpatialTetrisBuildCell(HouseClass* pHouse, BuildingTypeClass* pBuildingType)
{
	if (!pHouse || !pBuildingType || pBuildingType->PowersUpBuilding[0])
		return CellStruct::Empty;

	const NeuralSectionTimer placementTimer { pHouse->ArrayIndex, NeuralSection::Placement };

	// Placement cost (NeuralAI.Placement.inl, FootprintIndex and MarginMemo): the margin checks of the
	// strict pass are read back by the relaxed pass, and the live footprints of the relaxed pass are
	// this search's own.
	const MarginMemoScope marginMemo;
	const int searchSerial = ++PlacementSearchSerial;

	// Lost key buildings are tracked for every house (bookkeeping only); Expert 1 uses them.
	auto const& architectMemory = UpdateArchitectMemory(pHouse);

	CellStruct center = pHouse->BaseCenter != CellStruct::Empty ? pHouse->BaseCenter : pHouse->BaseSpawnCell;

	const bool isRefineryOrSlaveMiner
		= pBuildingType->Refinery || pBuildingType->ResourceGatherer || pBuildingType->ResourceDestination;

	if (pHouse->ConYards.Count > 0)
	{
		// If we own an expansion or nomadic ConYard, prioritize planting structures
		// around the newest ConYard (especially when it has < 2 nearby structures
		// so a Nomadic MCV can drop its outpost and hop on!)
		const bool canBuildAtOutpostYard = isRefineryOrSlaveMiner || pBuildingType->IsBaseDefense
			|| pBuildingType->Factory == AbstractType::UnitType || pBuildingType->Factory == AbstractType::InfantryType
			|| pBuildingType->PowerBonus > 0 || pBuildingType->BaseNormal;
		int yardIdx = (pHouse->ConYards.Count > 1 && canBuildAtOutpostYard) ? (pHouse->ConYards.Count - 1) : 0;
		if (pHouse->ConYards.Count > 1)
		{
			for (int yi = pHouse->ConYards.Count - 1; yi >= 1; --yi)
			{
				auto const pCY = pHouse->ConYards.GetItem(yi);
				if (!pCY || pCY->InLimbo || !pCY->IsAlive)
					continue;

				const CellStruct cyc = pCY->GetMapCoords();
				int nearCount = 0;
				for (auto const pB : pHouse->Buildings)
				{
					if (!pB || pB == pCY || pB->InLimbo || !pB->IsAlive || !pB->Type)
						continue;

					if (pB->Type->ConstructionYard)
						continue;

					const CellStruct bc = pB->GetMapCoords();
					if (std::max(std::abs(cyc.X - bc.X), std::abs(cyc.Y - bc.Y)) <= 12)
						nearCount++;
				}

				if (nearCount < 4)
				{
					yardIdx = yi;
					break;
				}
			}
		}

		center = pHouse->ConYards.GetItem(yardIdx)->GetMapCoords();
	}
	else if (pHouse->Buildings.Count > 0)
	{
		// When all ConYards are lost (ConYards.Count == 0), anchor around our
		// safest surviving War Factory, Refinery, or Power Plant that is not under
		// enemy fire!
		for (auto const pOwnBld : pHouse->Buildings)
		{
			if (!pOwnBld || pOwnBld->InLimbo || !pOwnBld->IsAlive || !pOwnBld->Type)
				continue;

			if (pOwnBld->Type->Factory == AbstractType::UnitType || pOwnBld->Type->Refinery || pOwnBld->Type->BaseNormal
				|| pOwnBld->Type->PowerBonus > 0)
			{
				center = pOwnBld->GetMapCoords();

				if (!pOwnBld->HasBeenAttacked)
					break;
			}
		}
	}

	// Support universal Mobile Outpost / Expansion Hub structures, newly
	// colonized archipelago islands, and forward siege outposts: Always
	// prioritize the least-developed expansion island or forward outpost (< 8
	// local structures) so newly colonized islands and forward ConYards
	// immediately receive their Refinery, War Factory, Barracks, and Base
	// Defenses!
	const CellStruct homeSpawnRef = (pHouse->BaseSpawnCell != CellStruct::Empty)
		? pHouse->BaseSpawnCell
		: ((pHouse->ConYards.Count > 0 && pHouse->ConYards.GetItem(0)) ? pHouse->ConYards.GetItem(0)->GetMapCoords()
																	: center);
	const int homeSpawnZone = (homeSpawnRef != CellStruct::Empty)
		? MapClass::Instance.GetMovementZoneType(homeSpawnRef, MovementZone::Normal, false)
		: -1;
	int targetExpansionZone = -1;
	int bestHubPriorityScore = -9999;
	// The chosen hub lacks this very factory or barracks: it is built there, never moved on by
	// the crawl (a remote ConYard kept asking for a barracks the crawl always placed elsewhere).
	bool anchoredAtMissingFactoryHub = false;
	// Ally site plans: a building one of them ordered goes next to the ally's base (below).
	const bool useV2Placement = NeuralAIv2::UseV2Commander(pHouse);
	auto const& allySiteMacro = GetMacroState(pHouse);
	const bool placingAtAllySite = !useV2Placement && GameModeOptionsClass::Instance.BuildOffAlly
		&& allySiteMacro.AllySiteUntilFrame > Unsorted::CurrentFrame && allySiteMacro.AllySiteBuildType == pBuildingType->ArrayIndex
		&& allySiteMacro.AllySiteCell != CellStruct::Empty && allySiteMacro.AllySiteYardCell != CellStruct::Empty;
	// The chosen hub is a remote yard without a refinery (the one production asked it for): the
	// refinery goes to that yard's own field (user, 2026-11-18). The crawl used to take it to the free
	// field nearest any building of ours, and the yard kept asking. Two failed placements in a row
	// (RefineryReachFailures) let it go anywhere again.
	bool anchoredAtMissingRefineryHub = false;
	CellStruct refineryHubCell = CellStruct::Empty;
	const bool refineryHubAllowed = pBuildingType->Refinery && !pBuildingType->ResourceGatherer && !placingAtAllySite
		&& allySiteMacro.RefineryReachFailures < 2;
	const bool placingWarFactory = (pBuildingType->Factory == AbstractType::UnitType && !pBuildingType->Naval);
	const bool placingBarracks = (pBuildingType->Factory == AbstractType::InfantryType);
	const bool placingShipyard = (pBuildingType->Factory == AbstractType::UnitType && pBuildingType->Naval);

	// Factory dispersal: same-kind factories at the main base (within 16 cells of the spawn).
	// Once it has two, further ones prefer the outpost with the fewest, so a superweapon or a
	// blitz on the main base cannot take all the production at once.
	int homeSameKindFactories = 0;

	if ((placingWarFactory || placingBarracks) && homeSpawnRef != CellStruct::Empty)
	{
		for (auto const pOwnB : pHouse->Buildings)
		{
			if (pOwnB && pOwnB->IsAlive && !pOwnB->InLimbo && pOwnB->Type && pOwnB->Type->Factory == pBuildingType->Factory
				&& pOwnB->Type->Naval == pBuildingType->Naval && pOwnB->GetMapCoords().DistanceFrom(homeSpawnRef) <= 16.0)
			{
				homeSameKindFactories++;
			}
		}
	}

	// Superweapons and the other expensive buildings that produce nothing (tech labs, radars, any
	// structure of 1500+ credits that is no factory, refinery, power plant or defense) stay where the
	// base is strong: an outpost hub draws them only when it has a ConYard and 3+ defenses and no known
	// enemy on its land. Before, every building went to the least developed hub, and a captured oil
	// derrick alone on an islet got the Puppet Master and the Genetic Mutator with no protection.
	// A ring-limited launcher (EMP cannon: SW.RangeMinimum..SW.RangeMaximum around it) goes to the
	// strong base, contested or not, whose ring holds the most known enemy value when that beats the
	// main base's by half again: a forward base the crawl made strong becomes its harassment platform.
	double launchRingMin = 0.0;
	const double launchRing = GetLaunchRingOf(pBuildingType, launchRingMin);
	const bool keepAtStrongBase = launchRing > 0.0
		|| (!pBuildingType->IsBaseDefense && !pBuildingType->ConstructionYard && pBuildingType->Factory == AbstractType::None
			&& !pBuildingType->Refinery && !pBuildingType->ResourceGatherer && pBuildingType->PowerBonus <= pBuildingType->PowerDrain
			&& (pBuildingType->HasSuperWeapon() || pBuildingType->Radar || pBuildingType->GetActualCost(pHouse) >= 1500));

	auto const enemyValueInRing = [&](const CellStruct& site) -> int
	{
		int value = 0;

		for (auto const pEB : BuildingClass::Array)
		{
			if (!pEB || pEB->InLimbo || !pEB->IsAlive || !pEB->Owner || !pEB->Type || pEB->Owner == pHouse
				|| pHouse->IsAlliedWith(pEB->Owner) || pEB->Owner->IsNeutral() || !IsEnemyBuildingKnown(pHouse, pEB))
			{
				continue;
			}

			const double d = site.DistanceFrom(pEB->GetMapCoords());

			if (d >= launchRingMin + 2.0 && d <= launchRing - 2.0)
				value += pEB->Type->Cost;
		}

		return value;
	};

	const int homeRingValue = (launchRing > 0.0 && homeSpawnRef != CellStruct::Empty) ? enemyValueInRing(homeSpawnRef) : 0;

	// Under attack, a copy of a war factory or a barracks goes to an outpost on our land only when it
	// is strong (a ConYard and 3+ defenses) and no armed enemy is known within FactoryCopySafeCells;
	// otherwise it stays at the main base (match #12322: the copies went to the newest outposts toward
	// the enemy and Nod fell from 7 war factories to 3 in 4500 frames while its main base held).
	constexpr int FactoryCopySafeCells = 20;
	const bool keepFactoryCopySafe = (placingWarFactory || placingBarracks)
		&& (placingWarFactory ? pHouse->NumWarFactories : pHouse->NumBarracks) >= 1
		&& ((pHouse->LATime > 0 && Unsorted::CurrentFrame - pHouse->LATime < 1350)
			|| !GetMacroState(pHouse).AttackedBuildingsLIFO.empty());

	for (auto const pOwnBld : pHouse->Buildings)
	{
		if (!pOwnBld || pOwnBld->InLimbo || !pOwnBld->IsAlive || !pOwnBld->Type || pOwnBld->Type->Insignificant
			|| pOwnBld->Type->InvisibleInGame)
		{
			continue;
		}

		const bool isStandardHubAnchor = pOwnBld->Type->ConstructionYard
			|| (pOwnBld->Type->BaseNormal && !pOwnBld->Type->Refinery
				&& pOwnBld->Type->PowerBonus <= pOwnBld->Type->PowerDrain);
		const bool isCapturedBuildHub = !isStandardHubAnchor && BuildingTypeExt::IsAIBaseNormal(pOwnBld->Type);

		if (!isStandardHubAnchor && !isCapturedBuildHub)
			continue;

		const CellStruct bc = pOwnBld->GetMapCoords();
		const int bz = MapClass::Instance.GetMovementZoneType(bc, MovementZone::Normal, pOwnBld->OnBridge);
		const bool isOtherIsland = (bz >= 0 && homeSpawnZone >= 0 && bz != homeSpawnZone);
		const bool isRemoteHubOnSameLand = (homeSpawnRef != CellStruct::Empty
			&& std::max(std::abs(bc.X - homeSpawnRef.X), std::abs(bc.Y - homeSpawnRef.Y)) > 16);

		if (isOtherIsland || isRemoteHubOnSameLand)
		{
			bool capturedHubHasOre = false;

			if (isCapturedBuildHub && !isOtherIsland)
			{
				for (int ody = -24; ody <= 24 && !capturedHubHasOre; ody += 3)
				{
					for (int odx = -24; odx <= 24; odx += 3)
					{
						const CellStruct oc { static_cast<short>(bc.X + odx), static_cast<short>(bc.Y + ody) };

						if (!MapClass::Instance.CoordinatesLegal(oc))
							continue;

						auto const pOCell = MapClass::Instance.TryGetCellAt(oc);

						if (pOCell && pOCell->GetContainedTiberiumValue() > 0
							&& MapClass::Instance.GetMovementZoneType(oc, MovementZone::Normal, false) == bz)
						{
							capturedHubHasOre = true;
							break;
						}
					}
				}
			}
			int localHubBlds = 0;
			int localRefs = 0;
			int localDefs = 0;
			int localYards = 0;
			int localSameKindFactories = 0;
			CellStruct localYardCell = CellStruct::Empty;
			bool hasLocalWarFac = false;
			bool hasLocalBarracks = false;
			for (auto const pCheckB : pHouse->Buildings)
			{
				if (!pCheckB || pCheckB == pOwnBld || pCheckB->InLimbo || !pCheckB->IsAlive || !pCheckB->Type
					|| pCheckB->Type->Insignificant || pCheckB->Type->InvisibleInGame)
				{
					continue;
				}

				const CellStruct cbc = pCheckB->GetMapCoords();
				const bool isLocal = MapClass::Instance.GetMovementZoneType(cbc, MovementZone::Normal, pCheckB->OnBridge) == bz
					&& std::max(std::abs(bc.X - cbc.X), std::abs(bc.Y - cbc.Y)) <= 18;

				if (pCheckB->Type->ConstructionYard)
				{
					if (isLocal)
					{
						if (localYards == 0)
							localYardCell = cbc;

						localYards++;
					}

					continue;
				}

				if (isLocal)
				{
					localHubBlds++;

					if ((placingWarFactory || placingBarracks) && pCheckB->Type->Factory == pBuildingType->Factory
						&& pCheckB->Type->Naval == pBuildingType->Naval)
					{
						localSameKindFactories++;
					}

					if (pCheckB->Type->Factory == AbstractType::UnitType && !pCheckB->Type->Naval)
					{
						hasLocalWarFac = true;
					}
					else if (pCheckB->Type->Factory == AbstractType::InfantryType)
					{
						hasLocalBarracks = true;
					}
					else if (pCheckB->Type->Refinery || pCheckB->Type->ResourceGatherer
						|| pCheckB->Type->ResourceDestination)
					{
						localRefs++;
					}
					else if (pCheckB->Type->IsBaseDefense && !IsTunnelNetworkBuilding(pCheckB->Type))
					{
						localDefs++;
					}
				}
			}

			const bool hasLocalRef = (localRefs >= 1);
			bool enemyInHubZone = false;
			for (auto const pEB : BuildingClass::Array)
			{
				if (!pEB || pEB->InLimbo || !pEB->IsAlive || !pEB->Owner || !pEB->Type || pEB->Owner == pHouse
					|| pHouse->IsAlliedWith(pEB->Owner) || !IsEnemyBuildingKnown(pHouse, pEB) || pEB->Owner->IsNeutral())
				{
					continue;
				}

				const CellStruct ec = pEB->GetMapCoords();
				if ((bz >= 0 && MapClass::Instance.GetMovementZoneType(ec, MovementZone::Normal, pEB->OnBridge) == bz)
					|| std::max(std::abs(bc.X - ec.X), std::abs(bc.Y - ec.Y)) <= 36)
				{
					enemyInHubZone = true;
					break;
				}
			}

			// A conquered island without a shipyard of ours within 22 cells (shipyards stand on water,
			// so the land zone filter above never counts them).
			const bool islandLacksShipyard = placingShipyard && isOtherIsland
				&& std::none_of(pHouse->Buildings.begin(), pHouse->Buildings.end(), [&bc](BuildingClass* pB)
					{
						return pB && pB->IsAlive && !pB->InLimbo && pB->Type && pB->Type->Factory == AbstractType::UnitType
							&& pB->Type->Naval && pB->GetMapCoords().DistanceFrom(bc) <= 22.0;
					});
			const bool missingThisCoreBld = (placingWarFactory && !hasLocalWarFac)
				|| (placingBarracks && !hasLocalBarracks) || islandLacksShipyard
				|| (isRefineryOrSlaveMiner && (!hasLocalRef || (localRefs == 1 && hasLocalWarFac)))
				|| (pBuildingType->IsBaseDefense && localDefs < 2);
			const bool disperseFactoryHere = homeSameKindFactories >= 2 && localSameKindFactories < homeSameKindFactories;
			const bool strongHub = (pOwnBld->Type->ConstructionYard || localYards > 0) && localDefs >= 3;

			if (keepAtStrongBase && (!strongHub || (enemyInHubZone && launchRing <= 0.0)))
				continue;

			if (keepFactoryCopySafe && !isOtherIsland
				&& (!strongHub || VisibleEnemyThreatNear(pHouse, bc, FactoryCopySafeCells) > 0))
			{
				continue;
			}

			int ringBonus = 0;

			if (launchRing > 0.0)
			{
				const int ringValue = enemyValueInRing(bc);

				if (ringValue <= 0 || ringValue * 2 <= homeRingValue * 3)
					continue; // The main base reaches as much: the launcher stays home.

				ringBonus = 1000 + std::min(2000, ringValue / 10);
			}

			if (isCapturedBuildHub && !isOtherIsland)
			{
				const bool isCheapCrawlPlant = pBuildingType->BaseNormal
					&& pBuildingType->PowerBonus > pBuildingType->PowerDrain
					&& !pBuildingType->IsBaseDefense && !pBuildingType->Explodes
					&& pBuildingType->DeathWeapon == nullptr && pHouse->PowerOutput >= 150;
				const bool usefulCapturedHubBld = (isRefineryOrSlaveMiner && capturedHubHasOre)
					|| pBuildingType->IsBaseDefense
					|| (isCheapCrawlPlant && (capturedHubHasOre || enemyInHubZone))
					|| (placingWarFactory && pHouse->NumWarFactories >= 1 && (enemyInHubZone || capturedHubHasOre))
					|| (placingBarracks && pHouse->NumBarracks >= 1 && (enemyInHubZone || capturedHubHasOre));

				if (!usefulCapturedHubBld)
					continue;
			}

			if (localHubBlds < 18 || missingThisCoreBld || disperseFactoryHere || ringBonus > 0)
			{
				const int capturedOreBonus = (isCapturedBuildHub && !isOtherIsland && capturedHubHasOre) ? 260 : 0;
				int hubScore = (18 - std::min(18, localHubBlds)) * 10 + (pOwnBld->Type->ConstructionYard ? 50 : 0)
					+ (enemyInHubZone ? 250 : 0) + (missingThisCoreBld ? 500 : 0) + ringBonus + capturedOreBonus
					+ (disperseFactoryHere ? 300 + (homeSameKindFactories - localSameKindFactories) * 100 : 0);
				if (hubScore > bestHubPriorityScore)
				{
					bestHubPriorityScore = hubScore;
					anchoredAtMissingFactoryHub = missingThisCoreBld && (placingWarFactory || placingBarracks);
					anchoredAtMissingRefineryHub = missingThisCoreBld && refineryHubAllowed
						&& (pOwnBld->Type->ConstructionYard || localYards > 0
							|| (isCapturedBuildHub && capturedHubHasOre));
					refineryHubCell = (pOwnBld->Type->ConstructionYard || (isCapturedBuildHub && capturedHubHasOre))
						? bc
						: localYardCell;
					center = bc;
					targetExpansionZone = bz;
				}
			}
		}
	}

	// Allied Base-Sharing (BuildOffAlly=yes): with no ConYard of our own we build around an
	// ally's base. Defenses for an ally under attack now are anchored later (AllyDefenseCell).
	if (GameModeOptionsClass::Instance.BuildOffAlly && pHouse->ConYards.Count == 0)
	{
		for (auto const pAllyBld : BuildingClass::Array)
		{
			if (!pAllyBld || pAllyBld->InLimbo || !pAllyBld->IsAlive || !pAllyBld->Owner || !pAllyBld->Type)
				continue;

			if (pAllyBld->Owner != pHouse && pHouse->IsAlliedWith(pAllyBld->Owner) && !pAllyBld->Owner->IsNeutral()
				&& pAllyBld->Type->EligibileForAllyBuilding)
			{
				center = pAllyBld->GetMapCoords();

				break;
			}
		}
	}

	// The refinery of a new field slot (production, NewFieldSlotCell: a real field 9 cells or less
	// from a building of ours) is aimed at that field (user, 2026-11-18): the search starts at our
	// building nearest it on its land, its target ore is the field and only cells within
	// RefineryMissedFieldCells of it count. Placement used to pick a field of its own and the refinery
	// stood far away on thin ore (Naval Pass: slot field (42,97), refinery at (116,189) on 1 ore cell).
	// Not after a yard hub took it (a slot for a yard has the yard's reach), for an ally site, nor
	// after 2 failed refinery placements in a row (refineryHubAllowed).
	CellStruct refinerySlotCell = CellStruct::Empty;

	if (refineryHubAllowed && !anchoredAtMissingRefineryHub && allySiteMacro.NewFieldSlotCell != CellStruct::Empty
		&& allySiteMacro.NewFieldSlotReach == RefineryMissedFieldCells && Unsorted::CurrentFrame >= allySiteMacro.NewFieldSlotFrame
		&& Unsorted::CurrentFrame - allySiteMacro.NewFieldSlotFrame <= RefinerySlotAimFrames)
	{
		const CellStruct slotCell = allySiteMacro.NewFieldSlotCell;
		const int slotZone = MapClass::Instance.GetMovementZoneType(slotCell, MovementZone::Normal, false);
		CellStruct slotAnchor = CellStruct::Empty;
		int slotAnchorDist = INT_MAX;

		for (auto const pOwnBld : pHouse->Buildings)
		{
			if (!pOwnBld || pOwnBld->InLimbo || !pOwnBld->IsAlive || !pOwnBld->Type || pOwnBld->Type->Insignificant
				|| pOwnBld->Type->InvisibleInGame
				|| (!pOwnBld->Type->BaseNormal && !pOwnBld->Type->ConstructionYard && !BuildingTypeExt::IsAIBaseNormal(pOwnBld->Type)))
			{
				continue;
			}

			const CellStruct bc = pOwnBld->GetMapCoords();

			if (MapClass::Instance.GetMovementZoneType(bc, MovementZone::Normal, pOwnBld->OnBridge) != slotZone)
				continue;

			const int d = std::max(std::abs(bc.X - slotCell.X), std::abs(bc.Y - slotCell.Y));

			if (d < slotAnchorDist)
			{
				slotAnchorDist = d;
				slotAnchor = bc;
			}
		}

		if (slotZone >= 0 && slotAnchor != CellStruct::Empty && slotAnchorDist <= RefineryMissedFieldCells)
		{
			center = slotAnchor;
			refinerySlotCell = slotCell;
		}
	}

	if (pBuildingType->Refinery && !pBuildingType->ResourceGatherer)
	{
		auto& aimMacro = GetMacroState(pHouse);
		aimMacro.RefinerySlotAimed = refinerySlotCell != CellStruct::Empty;
		// TEMP diagnostic: why it was not aimed, in the order of the checks above.
		NeuralSlotAimWhy why = NeuralSlotAimWhy::Aimed;

		if (refinerySlotCell == CellStruct::Empty)
		{
			const int seen = Unsorted::CurrentFrame - aimMacro.NewFieldSlotFrame;

			if (aimMacro.NewFieldSlotCell == CellStruct::Empty)
				why = NeuralSlotAimWhy::NoSlot;
			else if (placingAtAllySite)
				why = NeuralSlotAimWhy::AllySite;
			else if (aimMacro.RefineryReachFailures >= 2)
				why = NeuralSlotAimWhy::ReachFailures;
			else if (anchoredAtMissingRefineryHub)
				why = NeuralSlotAimWhy::YardHub;
			else if (aimMacro.NewFieldSlotReach != RefineryMissedFieldCells)
				why = NeuralSlotAimWhy::YardSlot;
			else if (seen < 0 || seen > RefinerySlotAimFrames)
				why = NeuralSlotAimWhy::Stale;
			else
				why = NeuralSlotAimWhy::NoAnchor;
		}

		aimMacro.RefinerySlotAimWhy = static_cast<int>(why);
	}

	if (center == CellStruct::Empty)
		return CellStruct::Empty;

	const int w = pBuildingType->GetFoundationWidth();
	const int h = pBuildingType->GetFoundationHeight(false);
	auto const pExt = HouseExt::Fetch(pHouse);

	const int crawlBias = (pExt && pExt->NeuralAI_ActiveExpert == 6) ? 220 : 0;

	// Expert 1 (Spatial Base Architect) leads: the base is laid out like a careful player's (see the
	// architect block before the candidate list).
	const bool architectActive = pExt && pExt->NeuralAI_ActiveExpert == 1;

	// Expert 7 puts towers where the enemy really came (FindDefenseNeed), never creeping them toward
	// the enemy base on its own.
	const bool expert7Defense = pExt && pExt->NeuralAI_ActiveExpert == 7;
	constexpr int turretCreepBias = 0;

	// Discover nearest uncolonized Ore/Tiberium patch across an 84-cell radius
	// (for Expert 6, Slot 34 & AdvAI Stepping-Stone Base-Crawling). Measure
	// distance from our closest BaseNormal/ConYard anchor and prefer uncolonized
	// Ore patches >= 14 cells from any existing Refinery, outside the ore blocks we
	// already hold (GetHeldOreBlocks).
	const int centerZone = MapClass::Instance.GetMovementZoneType(center, MovementZone::Normal, false);
	CellStruct nearestOreCell = CellStruct::Empty;
	CellStruct fallbackOreCell = CellStruct::Empty;
	int bestOreDist = 9999;
	int bestOreMetric = INT_MAX;
	int bestFallbackOreMetric = INT_MAX;

	// Ore fields are judged as fields, not single tiles: a lone or depleted ore
	// cell must never pull a Refinery into the middle of nowhere, and a field hugging
	// an enemy base is only a last resort.
	std::vector<CellStruct> enemyBaseCells;

	for (auto const pEnemyBld : BuildingClass::Array)
	{
		if (pEnemyBld && !pEnemyBld->InLimbo && pEnemyBld->IsAlive && pEnemyBld->Owner && pEnemyBld->Type
			&& !pEnemyBld->Type->Insignificant && !pEnemyBld->Type->InvisibleInGame && pEnemyBld->Owner != pHouse
			&& !pHouse->IsAlliedWith(pEnemyBld->Owner) && !pEnemyBld->Owner->IsNeutral()
			&& IsEnemyBuildingKnown(pHouse, pEnemyBld))
		{
			enemyBaseCells.push_back(pEnemyBld->GetMapCoords());
		}
	}

	// Ore cells in the 7x7 around a cell, and whether a resource-spawning tree (renewable field)
	// stands within 4 cells of it.
	auto measureOreField = [](const CellStruct& oreCell, bool& hasSpawnerTree) -> int
	{
		int fieldCells = 0;
		hasSpawnerTree = false;

		for (int fy = -4; fy <= 4; ++fy)
		{
			for (int fx = -4; fx <= 4; ++fx)
			{
				const CellStruct fc { static_cast<short>(oreCell.X + fx), static_cast<short>(oreCell.Y + fy) };

				if (auto const pFieldCell = MapClass::Instance.TryGetCellAt(fc))
				{
					if (std::abs(fx) <= 3 && std::abs(fy) <= 3 && pFieldCell->GetContainedTiberiumValue() > 0)
						fieldCells++;

					if (!hasSpawnerTree)
					{
						if (auto const pTerrain = pFieldCell->GetTerrain(false))
						{
							if (pTerrain->IsAlive && pTerrain->Type && pTerrain->Type->SpawnsTiberium)
								hasSpawnerTree = true;
						}
					}
				}
			}
		}

		return fieldCells;
	};

	// Our refineries and building anchors on this landmass, gathered once (the ore scan used to
	// walk every building for every ore cell, which also kept its radius short).
	std::vector<CellStruct> ownRefineryCells;
	std::vector<CellStruct> ownAnchorCells;

	for (auto const pOwnBld : pHouse->Buildings)
	{
		if (!pOwnBld || pOwnBld->InLimbo || !pOwnBld->IsAlive || !pOwnBld->Type || pOwnBld->Type->Insignificant
			|| pOwnBld->Type->InvisibleInGame)
		{
			continue;
		}

		const CellStruct bc = pOwnBld->GetMapCoords();

		if (centerZone >= 0
			&& MapClass::Instance.GetMovementZoneType(bc, MovementZone::Normal, pOwnBld->OnBridge) != centerZone)
		{
			continue;
		}

		if (pOwnBld->Type->Refinery || pOwnBld->Type->ResourceGatherer || pOwnBld->Type->ResourceDestination)
			ownRefineryCells.push_back(bc);

		if (pOwnBld->Type->BaseNormal || pOwnBld->Type->ConstructionYard || BuildingTypeExt::IsAIBaseNormal(pOwnBld->Type))
			ownAnchorCells.push_back(bc);
	}

	// Scattered ore (maps without spawner trees, small patches spread on the ground): a free
	// patch of 2..4 cells is a second tier, still taken before any already colonized ore.
	CellStruct smallPatchCell = CellStruct::Empty;
	int bestSmallPatchMetric = INT_MAX;
	int smallPatchDist = 9999;
	const std::vector<int> heldOreBlocks = GetHeldOreBlocks(pHouse);
	std::vector<CellStruct> nearbyOreCells;

	// Resource claim (UpdateResourceClaim): its field pulls the crawl and the refineries, hard for
	// the resource hoarder (Expert 6), lightly for everyone else.
	const CellStruct claimCell = GetMacroState(pHouse).ResourceClaimCell;
	const int refineryReachFailures = GetMacroState(pHouse).RefineryReachFailures;
	const int refineryReach = refineryReachFailures >= 3 ? INT_MAX : 10 + 4 * refineryReachFailures;
	const int claimPull = (pExt && pExt->NeuralAI_ActiveExpert == 6) ? 25 : 10;

	for (int dy = -120; dy <= 120; dy += (std::abs(dy) <= 44 ? 2 : (std::abs(dy) <= 84 ? 3 : 4)))
	{
		for (int dx = -120; dx <= 120; dx += (std::abs(dx) <= 44 ? 2 : (std::abs(dx) <= 84 ? 3 : 4)))
		{
			const int dCenter = std::abs(dx) + std::abs(dy);
			if (dCenter < 3)
				continue;

			const CellStruct tc { static_cast<short>(center.X + dx), static_cast<short>(center.Y + dy) };
			auto const pCell = MapClass::Instance.TryGetCellAt(tc);
			if (!pCell || pCell->GetContainedTiberiumValue() <= 0)
				continue;

			const int oreZone = MapClass::Instance.GetMovementZoneType(tc, MovementZone::Normal, false);

			// Ore near the base (sampled by this scan): a refinery may stand next to any of it.
			if (std::abs(dx) <= 44 && std::abs(dy) <= 44 && (centerZone < 0 || oreZone == centerZone))
				nearbyOreCells.push_back(tc);

			if (centerZone >= 0 && oreZone != centerZone)
			{
				continue; // Never try to Adjacent=2 base-crawl across water to a
						// different island!
			}

			bool nearExistingRef = IsOreCellInHeldField(heldOreBlocks, tc);
			int minAnchorManhattan = dCenter;

			for (size_t r = 0; !nearExistingRef && r < ownRefineryCells.size(); ++r)
			{
				auto const& rc = ownRefineryCells[r];

				// 14 cells between refineries, as AdvAI spaced them on scattered ore.
				if (std::max(std::abs(tc.X - rc.X), std::abs(tc.Y - rc.Y)) < 14)
					nearExistingRef = true;
			}

			for (auto const& ac : ownAnchorCells)
			{
				const int dAnc = std::abs(tc.X - ac.X) + std::abs(tc.Y - ac.Y);

				if (dAnc < minAnchorManhattan)
					minAnchorManhattan = dAnc;
			}

			// Field size (ore cells in 7x7, max 49) shortens the effective distance, a spawner
			// tree (renewable field) by 10 more cells; tiny patches (< 5 cells) are a second tier
			// and fields within 12 cells of an enemy base are only used when nothing better exists.
			bool hasSpawnerTree = false;
			const int fieldCells = measureOreField(tc, hasSpawnerTree);
			bool nearEnemyBase = false;

			for (auto const& ebc : enemyBaseCells)
			{
				if (std::max(std::abs(tc.X - ebc.X), std::abs(tc.Y - ebc.Y)) <= 12)
				{
					nearEnemyBase = true;
					break;
				}
			}

			const bool isWorthyField = fieldCells >= 5 && !nearEnemyBase;
			const bool inClaimedField = claimCell != CellStruct::Empty
				&& std::max(std::abs(tc.X - claimCell.X), std::abs(tc.Y - claimCell.Y)) <= 8;
			const int oreMetric = minAnchorManhattan - fieldCells / 2 - (hasSpawnerTree ? 10 : 0) + (isWorthyField ? 0 : 1000)
				- ((inClaimedField && isWorthyField) ? claimPull : 0);

			if (oreMetric < bestFallbackOreMetric)
			{
				bestFallbackOreMetric = oreMetric;
				fallbackOreCell = tc;
			}

			if (!isWorthyField)
			{
				const int smallMetric = minAnchorManhattan - fieldCells - (hasSpawnerTree ? 10 : 0);

				if (fieldCells >= 2 && !nearEnemyBase && !nearExistingRef && smallMetric < bestSmallPatchMetric)
				{
					bestSmallPatchMetric = smallMetric;
					smallPatchCell = tc;
					smallPatchDist = minAnchorManhattan;
				}

				continue;
			}

			if ((pHouse->CountResourceDestinations == 0 || !nearExistingRef) && oreMetric < bestOreMetric)
			{
				bestOreMetric = oreMetric;
				bestOreDist = minAnchorManhattan;
				nearestOreCell = tc;
			}
		}
	}

	// A free scattered patch in reach beats a worthy field far away (12 cells of handicap): on
	// maps with ore spread thin every refinery used to march toward a field 60+ cells away,
	// each one placed 5 cells past the last like a stepping stone.
	if (smallPatchCell != CellStruct::Empty
		&& (nearestOreCell == CellStruct::Empty || bestSmallPatchMetric + 12 < bestOreMetric))
	{
		nearestOreCell = smallPatchCell;
		bestOreDist = smallPatchDist;
	}

	const bool hasUncolonizedOre = (nearestOreCell != CellStruct::Empty);

	if (hasUncolonizedOre)
	{
		auto& fieldMacro = GetMacroState(pHouse);
		fieldMacro.FreeFieldAnchorDist = bestOreDist;
		fieldMacro.FreeFieldFrame = Unsorted::CurrentFrame;
	}

	if (nearestOreCell == CellStruct::Empty)
		nearestOreCell = fallbackOreCell;

	// A refinery for the ore we can reach: when the nearest free field is far from every building of
	// ours (the crawl or an MCV goes there), the refinery serves the nearest ore instead, our own
	// field included. Pulled toward a field 50 cells away, every candidate around the base failed the
	// reach check and the ConYard kept building refineries it could not place.
	if (pBuildingType->Refinery && hasUncolonizedOre && bestOreDist > 20 && fallbackOreCell != CellStruct::Empty)
		nearestOreCell = fallbackOreCell;

	// A remote yard without a refinery (anchoredAtMissingRefineryHub): the refinery serves the yard's
	// own field, the best real field of its land within RefineryHubOreCells of it (the field production
	// saw there: RefineryNewFieldOreCells ore cells in the 7x7, not within 12 cells of an enemy base),
	// and stands within RefineryHubFieldCells of it; none there and the search is the usual one. Any
	// ore cell did: the refinery stood on the few cells left by the yard and was recycled as exhausted.
	CellStruct refineryHubOreCell = CellStruct::Empty;

	if (anchoredAtMissingRefineryHub && refineryHubCell != CellStruct::Empty && centerZone >= 0
		&& MapClass::Instance.GetMovementZoneType(refineryHubCell, MovementZone::Normal, false) == centerZone)
	{
		CellStruct hubOreCell = CellStruct::Empty;
		int bestHubOreMetric = INT_MAX;

		for (int dy = -RefineryHubOreCells; dy <= RefineryHubOreCells; ++dy)
		{
			for (int dx = -RefineryHubOreCells; dx <= RefineryHubOreCells; ++dx)
			{
				const CellStruct tc { static_cast<short>(refineryHubCell.X + dx), static_cast<short>(refineryHubCell.Y + dy) };
				auto const pCell = MapClass::Instance.TryGetCellAt(tc);

				if (!pCell || pCell->GetContainedTiberiumValue() <= 0
					|| MapClass::Instance.GetMovementZoneType(tc, MovementZone::Normal, false) != centerZone)
				{
					continue;
				}

				bool hasSpawnerTree = false;
				const int fieldCells = measureOreField(tc, hasSpawnerTree);

				if (fieldCells < RefineryNewFieldOreCells
					|| std::any_of(enemyBaseCells.begin(), enemyBaseCells.end(), [&tc](const CellStruct& ebc)
						{ return std::max(std::abs(tc.X - ebc.X), std::abs(tc.Y - ebc.Y)) <= 12; }))
				{
					continue;
				}

				const bool nearOurRefinery = std::any_of(ownRefineryCells.begin(), ownRefineryCells.end(), [&tc](const CellStruct& rc)
					{ return std::max(std::abs(tc.X - rc.X), std::abs(tc.Y - rc.Y)) < 14; });
				const int metric = std::max(std::abs(dx), std::abs(dy)) - fieldCells / 2 - (hasSpawnerTree ? 10 : 0)
					+ (nearOurRefinery ? 500 : 0);

				if (metric < bestHubOreMetric)
				{
					bestHubOreMetric = metric;
					hubOreCell = tc;
				}
			}
		}

		if (hubOreCell != CellStruct::Empty)
		{
			nearestOreCell = hubOreCell;
			refineryHubOreCell = hubOreCell;
		}
		else
		{
			anchoredAtMissingRefineryHub = false;
		}
	}
	else
	{
		anchoredAtMissingRefineryHub = false;
	}

	if (pBuildingType->Refinery && !pBuildingType->ResourceGatherer)
		GetMacroState(pHouse).RefineryHubCell = anchoredAtMissingRefineryHub ? refineryHubCell : CellStruct::Empty;

	// A new field slot's refinery (refinerySlotCell): its target ore is that field.
	if (refinerySlotCell != CellStruct::Empty)
		nearestOreCell = refinerySlotCell;

	// Spawner tree of the target field (within 6 cells of its ore cell): a refinery goes next to the
	// tree, the renewable heart of the field, not at whatever edge the crawl reached first.
	CellStruct oreTreeCell = CellStruct::Empty;

	if (nearestOreCell != CellStruct::Empty && pBuildingType->Refinery)
	{
		int bestTreeDist = INT_MAX;

		for (int ty = -6; ty <= 6; ++ty)
		{
			for (int tx = -6; tx <= 6; ++tx)
			{
				const CellStruct treeCell { static_cast<short>(nearestOreCell.X + tx), static_cast<short>(nearestOreCell.Y + ty) };

				if (auto const pTreeCell = MapClass::Instance.TryGetCellAt(treeCell))
				{
					if (auto const pTerrain = pTreeCell->GetTerrain(false); pTerrain && pTerrain->IsAlive && pTerrain->Type
						&& pTerrain->Type->SpawnsTiberium && std::abs(tx) + std::abs(ty) < bestTreeDist)
					{
						bestTreeDist = std::abs(tx) + std::abs(ty);
						oreTreeCell = treeCell;
					}
				}
			}
		}
	}

	// Discover primary Enemy Threat Vector (for Expert 7 & Slot 38: Forward
	// Defense Crawling & Rear Tech Shielding)
	CellStruct enemyTargetCell = CellStruct::Empty;

	// Fog-fair enemy direction: centroid of the enemy buildings this house has seen
	// (preferring its main enemy); BaseCenter / ConYards would x-ray the fog.
	{
		int sumX = 0;
		int sumY = 0;
		int knownCount = 0;
		int sumAnyX = 0;
		int sumAnyY = 0;
		int knownAnyCount = 0;

		for (auto const pEnemyBld : BuildingClass::Array)
		{
			if (!pEnemyBld || pEnemyBld->InLimbo || !pEnemyBld->IsAlive || !pEnemyBld->Owner
				|| pEnemyBld->Owner == pHouse || pHouse->IsAlliedWith(pEnemyBld->Owner) || pEnemyBld->Owner->IsNeutral()
				|| !IsEnemyBuildingKnown(pHouse, pEnemyBld))
			{
				continue;
			}

			const CellStruct ebc = pEnemyBld->GetMapCoords();
			sumAnyX += ebc.X;
			sumAnyY += ebc.Y;
			knownAnyCount++;

			if (pEnemyBld->Owner->ArrayIndex == pHouse->EnemyHouseIndex)
			{
				sumX += ebc.X;
				sumY += ebc.Y;
				knownCount++;
			}
		}

		if (knownCount > 0)
			enemyTargetCell = CellStruct { static_cast<short>(sumX / knownCount), static_cast<short>(sumY / knownCount) };
		else if (knownAnyCount > 0)
			enemyTargetCell = CellStruct { static_cast<short>(sumAnyX / knownAnyCount), static_cast<short>(sumAnyY / knownAnyCount) };
	}

	// Nothing seen yet: lean toward the nearest unchecked start waypoint (public map
	// knowledge), never the enemy's live BaseCenter or its actual spawn.
	if (enemyTargetCell == CellStruct::Empty)
		enemyTargetCell = FindNextStartLocationToScout(pHouse, center);

	const bool isResourceBld = isRefineryOrSlaveMiner || pBuildingType->Storage > 0 || pBuildingType->OrePurifier;
	const bool isCombatDefense = pBuildingType->IsBaseDefense;
	const auto pWpnStruct = pBuildingType->GetWeapon(0);
	const auto pWpn = pWpnStruct ? pWpnStruct->WeaponType : nullptr;
	const bool isPureAA = isCombatDefense && pWpn && pWpn->Projectile && pWpn->Projectile->AA && !pWpn->Projectile->AG;
	const bool isGroundDefense = isCombatDefense && !isPureAA;
	const bool isTunnelBld = IsTunnelNetworkBuilding(pBuildingType);

	std::vector<CellStruct> existingTunnelCells;

	CellStruct homeFactoryCell = CellStruct::Empty;

	if (isTunnelBld)
	{
		for (auto const pOwnBld : pHouse->Buildings)
		{
			if (!pOwnBld || pOwnBld->InLimbo || !pOwnBld->IsAlive || !pOwnBld->Type)
				continue;

			if (IsTunnelNetworkBuilding(pOwnBld->Type))
			{
				existingTunnelCells.push_back(pOwnBld->GetMapCoords());
			}
			else if (homeFactoryCell == CellStruct::Empty
				&& (pOwnBld->Type->Factory == AbstractType::InfantryType
					|| pOwnBld->Type->Factory == AbstractType::UnitType))
			{
				homeFactoryCell = pOwnBld->GetMapCoords();
			}
		}
	}

	const bool isForwardTunnelMouth = (isTunnelBld && !existingTunnelCells.empty());
	const bool isNavalBld = pBuildingType->Naval || (pBuildingType->SpeedType == SpeedType::Float);

	const bool isFactoryOrBarracks = !isNavalBld
		&& ((pBuildingType->Factory != AbstractType::None) || pBuildingType->WeaponsFactory
			|| pBuildingType->UnitRepair);

	// Capture barracks (UpdateCaptureBarracks): a barracks while a capture site waits goes on the land of
	// the site's tech, as near the tech as the ground allows, and never crawls or steps forward. A
	// building an ally site plan ordered keeps its site.
	auto const& captureSpecOps = GetSpecOpsState(pHouse);
	const bool placingCaptureBarracks = CaptureBarracksWants(pHouse, pBuildingType)
		&& (useV2Placement
			|| GetMacroState(pHouse).AllySiteUntilFrame <= Unsorted::CurrentFrame
			|| GetMacroState(pHouse).AllySiteBuildType != pBuildingType->ArrayIndex);
	const CellStruct captureSiteCell = placingCaptureBarracks ? captureSpecOps.CaptureSiteCell : CellStruct::Empty;
	const int captureSiteZone = placingCaptureBarracks ? captureSpecOps.CaptureSiteZone : -1;

	const int supportRadius = GetSupportRadius(pBuildingType);

	const bool isSupportRadiusBld
		= (supportRadius > 0) && !isCombatDefense && !isResourceBld && !isFactoryOrBarracks && !isNavalBld;

	const bool isPowerPlantBld = (pBuildingType->PowerBonus > pBuildingType->PowerDrain) && !isCombatDefense;
	// Stepping-Stone BaseNormal Expander (from AdvAI): After our 1st Power Plant,
	// BaseNormal Power Plants (and Outposts) step outward toward uncolonized Ore
	// fields or the frontline instead of crowding into the rear corner behind the
	// ConYard!
	// Precious or explosive structures (expensive, or blowing up on death like a nuclear reactor)
	// never act as crawl stones and keep away from known enemy structures: a stone is the
	// cheapest power plant we can build (within 1.5x of it), never a reactor at the enemy's door.
	const bool isExplosiveBld = pBuildingType->Explodes || pBuildingType->DeathWeapon != nullptr;
	// A power plant that will give >= 25% of the house's output is a critical power source: losing
	// it at the front could black the base out, so it stays at the rear like a precious structure.
	const bool isCriticalPowerSource = isPowerPlantBld && pBuildingType->PowerBonus > 0
		&& pBuildingType->PowerBonus * 4 >= pHouse->PowerOutput + pBuildingType->PowerBonus;
	const bool isPreciousBld = !isCombatDefense && !isFactoryOrBarracks && !isResourceBld && !isNavalBld
		&& (isExplosiveBld || pBuildingType->GetActualCost(pHouse) >= 1500 || isCriticalPowerSource);
	int cheapestPowerPlantCost = INT_MAX;
	int cheapestPowerPlantArea = INT_MAX;

	if (isPowerPlantBld && pBuildingType->BaseNormal)
	{
		for (auto const pBT : BuildingTypeClass::Array)
		{
			if (pBT && pBT->BaseNormal && pBT->PowerBonus > pBT->PowerDrain && !pBT->IsBaseDefense && pBT->Cost > 0
				&& CanBuildUnderHumanRules(pHouse, pBT))
			{
				const int btCost = pBT->GetActualCost(pHouse);

				if (btCost < cheapestPowerPlantCost)
				{
					cheapestPowerPlantCost = btCost;
					cheapestPowerPlantArea = pBT->GetFoundationWidth() * pBT->GetFoundationHeight(false);
				}
			}
		}
	}

	// A stone is expendable: cheap (<= 1.5x the cheapest plant), no bigger than the cheapest plant's
	// footprint, not explosive, and the house already has a power surplus without it (it is never
	// the plant that fixes a shortage, so losing it never blacks the base out).
	const bool isCheapStone = !isExplosiveBld && !isCriticalPowerSource
		&& pHouse->PowerOutput >= pHouse->PowerDrain + 50
		&& (cheapestPowerPlantCost == INT_MAX
			|| (pBuildingType->GetActualCost(pHouse) * 2 <= cheapestPowerPlantCost * 3
				&& pBuildingType->GetFoundationWidth() * pBuildingType->GetFoundationHeight(false) <= cheapestPowerPlantArea));
	// Under Expert 1 a stone only carries the crawl to free ore: with every field in reach taken it is
	// a plain power plant grouped behind the core, never a plant marching to the enemy's door.
	const bool offensiveBank = HasOffensiveBank(pHouse);
	const bool isSteppingStoneExpander = pBuildingType->BaseNormal && isPowerPlantBld && isCheapStone && (pHouse->PowerOutput >= 150)
		&& (nearestOreCell != CellStruct::Empty || crawlBias > 0 || offensiveBank) && (!architectActive || hasUncolonizedOre);
	const bool isRearProtected = !isNavalBld && !isResourceBld && !isCombatDefense && !isFactoryOrBarracks
		&& !isTunnelBld && !isSupportRadiusBld && !isSteppingStoneExpander;

	// Offensive base crawl (asphyxiation, AdvAI's combat crawling target): once every worthy ore
	// field in reach is ours, stepping stones march toward the enemy base instead of clumping
	// around colonized ore; while free fields remain, one stone in four still goes toward the
	// enemy (two in four with a strong learned creep preference: slot 38 Forward Turret Creep +
	// half of slot 81 Nomadic Siege Creep) so the front moves too; with an offensive bank
	// (HasOffensiveBank) every stone does. Defenses then anchor at the most forward structure
	// (turret creep). Stones stay out of reach of known enemy structures.
	constexpr int offensiveCrawlBias = 0;
	const int stoneIndex = isSteppingStoneExpander ? pHouse->CountOwnedNow(pBuildingType) : 0;
	const bool stoneTowardEnemy = isSteppingStoneExpander && enemyTargetCell != CellStruct::Empty && !architectActive
		&& (!hasUncolonizedOre || offensiveBank || (stoneIndex % 4) == 3);
	// Several enemies (free-for-all): the offensive crawl heads for the nearest known enemy base,
	// rotating stone by stone between every enemy within 1.5x of that distance, so it can choke
	// several neighbours instead of only the main enemy.
	CellStruct crawlEnemyGoal = enemyTargetCell;

	if (stoneTowardEnemy)
	{
		std::array<int, 32> sumX {};
		std::array<int, 32> sumY {};
		std::array<int, 32> known {};

		for (auto const pEnemyBld : BuildingClass::Array)
		{
			if (!pEnemyBld || pEnemyBld->InLimbo || !pEnemyBld->IsAlive || !pEnemyBld->Owner || pEnemyBld->Owner == pHouse
				|| pHouse->IsAlliedWith(pEnemyBld->Owner) || pEnemyBld->Owner->IsNeutral() || !IsEnemyBuildingKnown(pHouse, pEnemyBld))
			{
				continue;
			}

			const int idx = pEnemyBld->Owner->ArrayIndex;

			if (idx < 0 || idx >= 32)
				continue;

			const CellStruct ebc = pEnemyBld->GetMapCoords();

			if (centerZone >= 0 && MapClass::Instance.GetMovementZoneType(ebc, MovementZone::Normal, pEnemyBld->OnBridge) != centerZone)
				continue;

			sumX[idx] += ebc.X;
			sumY[idx] += ebc.Y;
			known[idx]++;
		}

		std::vector<std::pair<double, CellStruct>> enemyBases;

		for (int idx = 0; idx < 32; ++idx)
		{
			if (known[idx] == 0)
				continue;

			const CellStruct c { static_cast<short>(sumX[idx] / known[idx]), static_cast<short>(sumY[idx] / known[idx]) };
			enemyBases.emplace_back(c.DistanceFrom(center), c);
		}

		if (!enemyBases.empty())
		{
			std::sort(enemyBases.begin(), enemyBases.end(), [](auto const& a, auto const& b)
				{ return a.first != b.first ? a.first < b.first : (a.second.X != b.second.X ? a.second.X < b.second.X : a.second.Y < b.second.Y); });

			size_t eligible = 1;

			while (eligible < enemyBases.size() && enemyBases[eligible].first <= enemyBases.front().first * 1.5)
				eligible++;

			crawlEnemyGoal = enemyBases[static_cast<size_t>(stoneIndex) % eligible].second;
		}
	}

	const CellStruct stoneGoal = stoneTowardEnemy ? crawlEnemyGoal : nearestOreCell;
	std::vector<std::pair<CellStruct, int>> enemyStructureReach;

	if (stoneTowardEnemy)
	{
		for (auto const pEB : BuildingClass::Array)
		{
			if (!pEB || pEB->InLimbo || !pEB->IsAlive || !pEB->Owner || !pEB->Type || pEB->Type->Insignificant
				|| pEB->Type->InvisibleInGame || pEB->Owner == pHouse || pHouse->IsAlliedWith(pEB->Owner)
				|| pEB->Owner->IsNeutral() || !IsEnemyBuildingKnown(pHouse, pEB))
			{
				continue;
			}

			int reach = 10;

			if (auto const pWS = pEB->GetWeapon(0); pWS && pWS->WeaponType)
				reach = std::max(reach, pWS->WeaponType->Range / 256 + 3);

			enemyStructureReach.emplace_back(pEB->GetMapCoords(), reach);
		}
	}

	// Forward factories: once the offensive crawl holds a front (forward stones alive), extra War
	// Factories / Barracks (never the first one) and repair depots go next to it, behind our
	// towers and off the crawl lane, so reinforcements reach the fight sooner.
	const bool frontFactory = isFactoryOrBarracks && !placingCaptureBarracks && enemyTargetCell != CellStruct::Empty
		&& !GetMacroState(pHouse).OffensiveStones.empty()
		&& ((pBuildingType->Factory == AbstractType::UnitType && pHouse->NumWarFactories >= 1)
			|| (pBuildingType->Factory == AbstractType::InfantryType && pHouse->NumBarracks >= 1)
			|| pBuildingType->UnitRepair);

	if (frontFactory && enemyStructureReach.empty())
	{
		for (auto const pEB : BuildingClass::Array)
		{
			if (!pEB || pEB->InLimbo || !pEB->IsAlive || !pEB->Owner || !pEB->Type || pEB->Type->Insignificant
				|| pEB->Type->InvisibleInGame || pEB->Owner == pHouse || pHouse->IsAlliedWith(pEB->Owner)
				|| pEB->Owner->IsNeutral() || !IsEnemyBuildingKnown(pHouse, pEB))
			{
				continue;
			}

			int reach = 10;

			if (auto const pWS = pEB->GetWeapon(0); pWS && pWS->WeaponType)
				reach = std::max(reach, pWS->WeaponType->Range / 256 + 3);

			enemyStructureReach.emplace_back(pEB->GetMapCoords(), reach);
		}
	}

	// Our ground defenses: a stone covered by two or more of them may step inside enemy reach
	// (the crawl cycle: stone, towers, next stone under their cover, toward the enemy's heart).
	std::vector<CellStruct> ownCoverDefenses;

	if (stoneTowardEnemy || frontFactory)
	{
		for (auto const pOwnB : pHouse->Buildings)
		{
			if (!pOwnB || pOwnB->InLimbo || !pOwnB->IsAlive || !pOwnB->Type || !pOwnB->Type->IsBaseDefense
				|| IsTunnelNetworkBuilding(pOwnB->Type))
			{
				continue;
			}

			auto const pWS = pOwnB->GetWeapon(0);

			if (pWS && pWS->WeaponType && pWS->WeaponType->Projectile && pWS->WeaponType->Projectile->AG)
				ownCoverDefenses.push_back(pOwnB->GetMapCoords());
		}
	}

	// Turret creep front (set below when defenses anchor at the most forward structure toward
	// the enemy): towers consolidate beside the crawl lane, never on it.
	CellStruct creepFrontGoal = CellStruct::Empty;

	// Support radius coverage and separation (gap and cloak generators, inhibitors, radar jammers,
	// sensors): the buildings of the same network (IsSameSupportNetwork) and the key buildings none
	// of them covers yet (IsSupportKeyBuilding).
	std::vector<CellStruct> existingSameSupportCells;
	std::vector<CellStruct> uncoveredKeyBldCells;

	const int targetSupportSeparation = SupportSeparationCells(pBuildingType);
	const double supportCoverage = static_cast<double>(SupportCoverageCells(pBuildingType));

	if (isSupportRadiusBld)
		GatherSupportCoverage(pHouse, pBuildingType, existingSameSupportCells, uncoveredKeyBldCells);

	// A coverage support building (AdvAI BuildSupport) goes within its coverage of a key building no
	// other building of its network covers, the one nearest the construction yard first, and never
	// within the separation of another of its network. The first of a network may fall back to the
	// other cells; a further one exists only to cover, so with no such cell it is not placed.
	const bool coverSupport = isSupportRadiusBld && IsCoverageSupport(pBuildingType) && !uncoveredKeyBldCells.empty();
	const bool coverSupportStrict = coverSupport && !existingSameSupportCells.empty();
	std::vector<double> uncoveredKeyCoreDistance;

	if (coverSupport)
	{
		const CellStruct coreCell = (pHouse->ConYards.Count > 0 && pHouse->ConYards[0])
			? pHouse->ConYards[0]->GetMapCoords()
			: pHouse->GetBaseCenter();

		for (const CellStruct& keyCell : uncoveredKeyBldCells)
			uncoveredKeyCoreDistance.push_back(keyCell.DistanceFrom(coreCell));
	}

	// Gather Directional Attack Vector (from FrontlineThreat & AttackedBuildingsLIFO) and
	// Undefended Key Assets / Vulnerable Power Plant Clusters (3+ plants grouped)
	CellStruct directionalAttackedBld = CellStruct::Empty;
	CellStruct directionalAttacker = CellStruct::Empty;
	// What set the attack vector (TEMP placement diagnostic).
	const char* directionalSource = "none";
	CellStruct undefendedKeyAssetCell = CellStruct::Empty;
	bool undefendedKeyAssetIsNaval = false;
	int totalOwnedDefensesCount = 0;
	std::vector<CellStruct> ownMatchingDefCells;

	auto& macroState = GetMacroState(pHouse);
	macroState.UnsafePlacementZones.erase(
		std::remove_if(macroState.UnsafePlacementZones.begin(), macroState.UnsafePlacementZones.end(),
			[](const NeuralUnsafeZone& z) { return Unsorted::CurrentFrame > z.ExpirationFrame; }),
		macroState.UnsafePlacementZones.end());

	if (isCombatDefense)
	{
		bool defAntiInf = false;
		bool defAntiArmor = false;
		bool defAntiAir = false;
		bool defPureAA = false;
		bool defUnarmedBunker = false;
		GetDefenseCapabilities(pBuildingType, defAntiInf, defAntiArmor, defAntiAir, defPureAA, defUnarmedBunker);

		// Priority 1 (AdvAI FrontlineThreat): If a recently placed building detected an
		// enemy threat within 8 cells, place this ground defense directly between our
		// building and that enemy threat!
		if (!isPureAA && macroState.FrontlineThreatNeedsDefenses > 0
			&& Unsorted::CurrentFrame <= macroState.FrontlineThreatActiveFrames
			&& macroState.FrontlineThreatBuildingCoords != CellStruct::Empty
			&& macroState.FrontlineThreatCoords != CellStruct::Empty)
		{
			directionalAttackedBld = macroState.FrontlineThreatBuildingCoords;
			directionalAttacker = macroState.FrontlineThreatCoords;
			directionalSource = "frontline";
		}
		else if (!macroState.AttackedBuildingsLIFO.empty())
		{
			PruneAttackedBuildingsLIFO(pHouse);

			int chosenIdx = -1;

			for (int i = static_cast<int>(macroState.AttackedBuildingsLIFO.size()) - 1; i >= 0; --i)
			{
				const auto& rec = macroState.AttackedBuildingsLIFO[i];

				if ((rec.Threat == NeuralThreatCategory::Air && defAntiAir)
					|| (rec.Threat == NeuralThreatCategory::Vehicle && defAntiArmor)
					|| (rec.Threat == NeuralThreatCategory::Infantry && defAntiInf))
				{
					chosenIdx = i;

					break;
				}
			}

			if (chosenIdx < 0 && !macroState.AttackedBuildingsLIFO.empty())
			{
				for (int i = static_cast<int>(macroState.AttackedBuildingsLIFO.size()) - 1; i >= 0; --i)
				{
					const auto& rec = macroState.AttackedBuildingsLIFO[i];
					if ((rec.Threat == NeuralThreatCategory::Air && isPureAA)
						|| (rec.Threat != NeuralThreatCategory::Air && isGroundDefense))
					{
						chosenIdx = i;
						break;
					}
				}
			}

			if (chosenIdx >= 0)
			{
				directionalAttackedBld = macroState.AttackedBuildingsLIFO[chosenIdx].BuildingCoords;

				directionalAttacker = macroState.AttackedBuildingsLIFO[chosenIdx].AttackerCoords;
				directionalSource = "attacked";
			}
		}

		// Expert 7: our structure most in need from what really came at us (sightings and hits),
		// ahead of a forward building that merely stands near the enemy.
		if (expert7Defense)
		{
			CellStruct needAsset = CellStruct::Empty;
			CellStruct needThreat = CellStruct::Empty;

			if (FindDefenseNeed(pHouse, isPureAA, GroundRangeOf(pBuildingType) / Unsorted::LeptonsPerCell, needAsset, needThreat))
			{
				directionalAttackedBld = needAsset;
				directionalAttacker = needThreat;
				directionalSource = "expert7";
				Debug::Log("[NeuralAI] House %d Expert 7: %s guards (%d,%d) against (%d,%d)\n", pHouse->ArrayIndex,
					pBuildingType->ID, needAsset.X, needAsset.Y, needThreat.X, needThreat.Y);
			}
		}

		std::vector<CellStruct> powerPlantCells;

		std::vector<CellStruct> priorityAssetCells;
		// The reach within which the defenses of each of them count (GroundCoverCellsFor; 10 for guns that shoot up).
		std::vector<int> priorityAssetReach;
		std::vector<uint8_t> priorityAssetNaval;
		auto const& offensiveStones = GetMacroState(pHouse).OffensiveStones;

		for (auto const pOwnBld : pHouse->Buildings)
		{
			if (!pOwnBld || pOwnBld->InLimbo || !pOwnBld->IsAlive || !pOwnBld->Type)
				continue;

			auto const pOT = pOwnBld->Type;
			const CellStruct bc = pOwnBld->GetMapCoords();

			if (pOT->IsBaseDefense && !IsTunnelNetworkBuilding(pOT))
			{
				totalOwnedDefensesCount++;

				const auto pWS = pOT->GetWeapon(0);
				const auto pW = pWS ? pWS->WeaponType : nullptr;
				const bool otherPureAA = pW && pW->Projectile && pW->Projectile->AA && !pW->Projectile->AG;

				if (otherPureAA == isPureAA)
					ownMatchingDefCells.push_back(bc);
			}
			else if (pOT->PowerBonus > pOT->PowerDrain)
			{
				powerPlantCells.push_back(bc);
			}

			const bool isNavalYardAsset = (pOT->Factory == AbstractType::UnitType && pOT->Naval);
			const int assetCoverReach = isNavalYardAsset
				? std::max(14, isPureAA ? CoverageDefenseCells : GroundCoverCellsFor(pOT))
				: (isPureAA ? CoverageDefenseCells : GroundCoverCellsFor(pOT));
			const bool isCapturedTechOrCash = (pOT->ProduceCashAmount > 0 || pOT->ProduceCashStartup > 0
				|| pOT->ToProtect || (pOT->Capturable && pOT->NeedsEngineer));
			const bool isRemoteAsset = (std::max(std::abs(bc.X - center.X), std::abs(bc.Y - center.Y)) > 15);
			if (isCapturedTechOrCash
				|| (useV2Placement && isNavalYardAsset)
				|| (isRemoteAsset && (pOT->Refinery || pOT->ConstructionYard || pOT->Factory != AbstractType::None)))
			{
				priorityAssetCells.insert(priorityAssetCells.begin(),
					bc); // Highest priority: defend remote Oil Derricks, Tech Outposts,
						// Naval Yard beachheads & Expansion Refineries!
				priorityAssetReach.insert(priorityAssetReach.begin(), assetCoverReach);
				priorityAssetNaval.insert(priorityAssetNaval.begin(), isNavalYardAsset ? 1u : 0u);
			}
			else if (pOT->ConstructionYard || pOT->Factory == AbstractType::UnitType || pOT->SuperWeapon != -1
				|| pOT->Refinery || std::find(offensiveStones.begin(), offensiveStones.end(), pOwnBld->UniqueID) != offensiveStones.end()
				|| (isPureAA && IsAirCoverAssetType(pOT)))
			{
				// A stone of the offensive crawl is a key asset too (user): the front it holds. A gun
				// that shoots up covers every building a raid goes for (IsAirCoverAssetType).
				priorityAssetCells.push_back(bc);
				priorityAssetReach.push_back(assetCoverReach);
				priorityAssetNaval.push_back(isNavalYardAsset ? 1u : 0u);
			}
		}

		// Detect Vulnerable Power Plant Clusters (3+ Power Plants within 8 cells)
		for (const CellStruct& ppc : powerPlantCells)
		{
			int nearbyPlants = 0;

			for (const CellStruct& otherPpc : powerPlantCells)
			{
				if (std::max(std::abs(ppc.X - otherPpc.X), std::abs(ppc.Y - otherPpc.Y)) <= 8)
					nearbyPlants++;
			}

			if (nearbyPlants >= 3)
			{
				priorityAssetCells.push_back(ppc);
				priorityAssetReach.push_back(CoverageDefenseCells);
				priorityAssetNaval.push_back(0u);
			}
		}

		// Find the first priority asset or power cluster that lacks a nearby
		// defense (or has < 2 ground defenses when we already have >= 3 total defenses)
		// An asset with no defense at all comes before a second one next to an asset already
		// covered: production asks for cover while any asset has none (a house stood 54 ground
		// towers as placement kept doubling the first assets, match #10523). A gun that shoots up
		// counts AirCoverGunsPerAsset per asset and a ground tower GroundCoverTowersPerAsset against
		// the enemy forces that came at us (at least 2 once 3 stand), as production asks for them.
		const int baseMinDefsPerKeyAsset = isPureAA
			? AirCoverGunsPerAsset(CalculateEnemyAircraftValue(pHouse))
			: std::max(ownMatchingDefCells.size() >= 3 ? 2 : 1, GroundCoverTowersPerAsset(EnemyGroundThreatValue(pHouse)));
		const int minDefsPerKeyAsset = (useV2Placement && pHouse->NumShipyards > 0)
			? std::max(2, baseMinDefsPerKeyAsset)
			: baseMinDefsPerKeyAsset;

		for (int wantedDefs = 1; wantedDefs <= minDefsPerKeyAsset && undefendedKeyAssetCell == CellStruct::Empty; ++wantedDefs)
		{
			for (size_t ai = 0; ai < priorityAssetCells.size(); ++ai)
			{
				const bool assetIsNaval = ai < priorityAssetNaval.size() && priorityAssetNaval[ai] != 0u;

				if (!assetIsNaval && wantedDefs > baseMinDefsPerKeyAsset)
					continue;

				const CellStruct& ac = priorityAssetCells[ai];
				const int reach = priorityAssetReach[ai];
				int localDefsNearAsset = 0;

				for (const CellStruct& dc : ownMatchingDefCells)
				{
					if (std::max(std::abs(ac.X - dc.X), std::abs(ac.Y - dc.Y)) <= reach)
						localDefsNearAsset++;
				}

				if (localDefsNearAsset < wantedDefs)
				{
					undefendedKeyAssetCell = ac;
					undefendedKeyAssetIsNaval = assetIsNaval;

					break;
				}
			}
		}

		// If no directionalAttackedBld is set yet for a ground defense, check if any of our
		// buildings is within 26 cells of an enemy building/unit OR contesting an Ore patch
		// with fewer than 4 local ground defenses (Base-Crawling Siege & Resource Choke Harassment!).
		// Not under Expert 7: a building near enemy structures is no sign of where they attack.
		if (!isPureAA && directionalAttackedBld == CellStruct::Empty && !expert7Defense)
		{
			int bestChokeScore = -999999;
			for (auto const pOwnBld : pHouse->Buildings)
			{
				if (!pOwnBld || pOwnBld->InLimbo || !pOwnBld->IsAlive || !pOwnBld->Type || pOwnBld->Type->Insignificant
					|| pOwnBld->Type->InvisibleInGame)
				{
					continue;
				}

				const CellStruct bc = pOwnBld->GetMapCoords();
				int localDefsHere = 0;
				for (const CellStruct& dc : ownMatchingDefCells)
				{
					if (std::max(std::abs(bc.X - dc.X), std::abs(bc.Y - dc.Y)) <= 10)
						localDefsHere++;
				}

				if (localDefsHere >= 4)
					continue;

				CellStruct closestThreat = CellStruct::Empty;
				int minThreatDist = 9999;
				for (auto const pEB : BuildingClass::Array)
				{
					if (!pEB || pEB->InLimbo || !pEB->IsAlive || !pEB->Owner || !pEB->Type || pEB->Type->Insignificant
						|| pEB->Type->InvisibleInGame || pEB->Owner == pHouse || pHouse->IsAlliedWith(pEB->Owner) || !IsEnemyBuildingKnown(pHouse, pEB)
						|| pEB->Owner->IsNeutral() || NeuralAI::IsSpectatorHouse(pEB->Owner) || pEB->Owner->Defeated)
					{
						continue;
					}

					const CellStruct ec = pEB->GetMapCoords();
					const int dCheb = std::max(std::abs(bc.X - ec.X), std::abs(bc.Y - ec.Y));
					if (dCheb <= 28 && dCheb < minThreatDist)
					{
						minThreatDist = dCheb;
						closestThreat = ec;
					}
				}

				for (auto const pEU : UnitClass::Array)
				{
					if (!pEU || pEU->InLimbo || !pEU->IsAlive || !pEU->Owner || !pEU->Type || pEU->Owner == pHouse
						|| pHouse->IsAlliedWith(pEU->Owner) || !IsCellVisibleToAI(pHouse, pEU->GetCell()) || pEU->Owner->IsNeutral() || NeuralAI::IsSpectatorHouse(pEU->Owner)
						|| pEU->Owner->Defeated)
					{
						continue;
					}

					const CellStruct euc = pEU->GetMapCoords();
					const int dCheb = std::max(std::abs(bc.X - euc.X), std::abs(bc.Y - euc.Y));
					if (dCheb <= 20 && dCheb < minThreatDist)
					{
						minThreatDist = dCheb;
						closestThreat = euc;
					}
				}

				if (closestThreat != CellStruct::Empty)
				{
					const int sc = (32 - minThreatDist) * 40 - localDefsHere * 90;
					if (sc > bestChokeScore)
					{
						bestChokeScore = sc;
						directionalAttackedBld = bc;
						directionalAttacker = closestThreat;
						directionalSource = "proximity";
					}
				}
			}
		}
	}

	// True C&C Base-Crawling Chain & Forward Turret Creep: Instead of always
	// anchoring at ConYards[0] (which forms a static circle around spawn), anchor
	// at our most forward owned structure toward the Ore field or Enemy base so
	// buildings chain across the map! Forward Tunnel Mouths (2nd+ mouth built
	// from Construction Yard) ALWAYS anchor at our most forward
	// outpost/base-crawl structure!
	const bool enableBaseCrawl = isForwardTunnelMouth || isSteppingStoneExpander
		|| ((isResourceBld || (isFactoryOrBarracks && !anchoredAtMissingFactoryHub && !placingCaptureBarracks))
			&& (crawlBias > -20 || bestOreDist > 10 || pHouse->CountResourceDestinations >= 1))
		|| (isCombatDefense && !isPureAA && (turretCreepBias > -20 || crawlBias > 0 || totalOwnedDefensesCount >= 1)
			&& directionalAttackedBld == CellStruct::Empty && !expert7Defense);

	// Team games: the crawl starts from an ally building closer to the ore (below).
	bool crawlFromAllyAnchor = false;

	if (isCombatDefense && directionalAttackedBld != CellStruct::Empty)
	{
		center = directionalAttackedBld;
	}
	else if (useV2Placement && isCombatDefense && undefendedKeyAssetIsNaval && undefendedKeyAssetCell != CellStruct::Empty)
	{
		center = undefendedKeyAssetCell;
	}
	else if (enableBaseCrawl && isCombatDefense && (totalOwnedDefensesCount >= 2 || turretCreepBias > 40))
	{
		// Forward Turret Creep & Resource Choke Denial: anchor at our most forward
		// BaseNormal / ConYard structure toward the enemy base or contested Ore field!
		const CellStruct crawlGoal = (enemyTargetCell != CellStruct::Empty) ? enemyTargetCell : nearestOreCell;
		if (crawlGoal != CellStruct::Empty)
		{
			if (crawlGoal == enemyTargetCell)
				creepFrontGoal = crawlGoal;

			int bestAnchorDist = std::abs(center.X - crawlGoal.X) + std::abs(center.Y - crawlGoal.Y);
			for (auto const pOwnBld : pHouse->Buildings)
			{
				if (!pOwnBld || pOwnBld->InLimbo || !pOwnBld->IsAlive || !pOwnBld->Type || pOwnBld->Type->Insignificant
					|| pOwnBld->Type->InvisibleInGame)
				{
					continue;
				}

				if (!pOwnBld->Type->BaseNormal && !pOwnBld->Type->ConstructionYard
					&& !BuildingTypeExt::IsAIBaseNormal(pOwnBld->Type))
				{
					continue;
				}

				const CellStruct bc = pOwnBld->GetMapCoords();
				if (centerZone >= 0
					&& MapClass::Instance.GetMovementZoneType(bc, MovementZone::Normal, pOwnBld->OnBridge) != centerZone)
				{
					continue;
				}

				const int dGoal = std::abs(bc.X - crawlGoal.X) + std::abs(bc.Y - crawlGoal.Y);
				if (dGoal < bestAnchorDist)
				{
					bestAnchorDist = dGoal;
					center = bc;
				}
			}
		}
	}
	else if (isCombatDefense && undefendedKeyAssetCell != CellStruct::Empty)
	{
		center = undefendedKeyAssetCell;
	}
	else if (enableBaseCrawl)
	{
		const bool crawlTowardOre = isResourceBld || isSteppingStoneExpander
			|| (isFactoryOrBarracks && !frontFactory && nearestOreCell != CellStruct::Empty && bestOreDist > 10
				&& pHouse->CountResourceDestinations < 3);
		const CellStruct crawlGoal = (isSteppingStoneExpander && stoneGoal != CellStruct::Empty)
			? stoneGoal
			: frontFactory ? enemyTargetCell
			: (crawlTowardOre ? (nearestOreCell != CellStruct::Empty ? nearestOreCell : enemyTargetCell)
							  : (enemyTargetCell != CellStruct::Empty ? enemyTargetCell : nearestOreCell));

		if (crawlGoal != CellStruct::Empty)
		{
			int bestAnchorDist = std::abs(center.X - crawlGoal.X) + std::abs(center.Y - crawlGoal.Y);

			for (auto const pOwnBld : pHouse->Buildings)
			{
				if (!pOwnBld || pOwnBld->InLimbo || !pOwnBld->IsAlive || !pOwnBld->Type || pOwnBld->Type->Insignificant
					|| pOwnBld->Type->InvisibleInGame)
				{
					continue;
				}

				if (!pOwnBld->Type->BaseNormal && !pOwnBld->Type->ConstructionYard
					&& !BuildingTypeExt::IsAIBaseNormal(pOwnBld->Type))
				{
					continue;
				}

				// A refinery never anchors the next one, nor does a building within 8 cells of one
				// once two stand (AdvAI): chained refineries stood 5 cells apart on the way to the ore.
				// Stepping stones carry the crawl, the refinery comes once one of them reaches the field.
				if (pBuildingType->Refinery
					&& (pOwnBld->Type->Refinery || pOwnBld->Type->ResourceDestination
						|| (ownRefineryCells.size() >= 2
							&& std::any_of(ownRefineryCells.begin(), ownRefineryCells.end(), [pOwnBld](const CellStruct& rc)
								{ return std::max(std::abs(pOwnBld->GetMapCoords().X - rc.X), std::abs(pOwnBld->GetMapCoords().Y - rc.Y)) <= 8; }))))
				{
					continue;
				}

				const CellStruct bc = pOwnBld->GetMapCoords();
				if (centerZone >= 0
					&& MapClass::Instance.GetMovementZoneType(bc, MovementZone::Normal, pOwnBld->OnBridge) != centerZone)
				{
					continue;
				}

				const int dGoal = std::abs(bc.X - crawlGoal.X) + std::abs(bc.Y - crawlGoal.Y);

				if (dGoal < bestAnchorDist)
				{
					bestAnchorDist = dGoal;

					center = bc;
				}
			}

			// Team games (BuildOffAlly): an ally building 6+ cells closer to the ore carries the
			// crawl while the ally keeps room there; candidates then keep a free cell from its
			// buildings and 4 from its ConYard (allySiteKeepClear). Its refineries never anchor, nor
			// does a building within 20 cells of a ConYard of ours: when the starts are next to each
			// other only the ally's expansions are worth crawling from.
			if (crawlTowardOre && GameModeOptionsClass::Instance.BuildOffAlly && !anchoredAtMissingRefineryHub
				&& refinerySlotCell == CellStruct::Empty)
			{
				BuildingClass* pAllyAnchor = nullptr;
				int bestAllyDist = bestAnchorDist - 6;

				for (auto const pAllyBld : BuildingClass::Array)
				{
					if (!pAllyBld || !pAllyBld->IsAlive || pAllyBld->InLimbo || !pAllyBld->Type || !pAllyBld->Owner
						|| pAllyBld->Owner == pHouse || !pHouse->IsAlliedWith(pAllyBld->Owner) || pAllyBld->Owner->IsNeutral()
						|| !pAllyBld->Type->EligibileForAllyBuilding || !pAllyBld->Type->BaseNormal || pAllyBld->Type->Refinery
						|| pAllyBld->Type->ResourceDestination)
					{
						continue;
					}

					const CellStruct bc = pAllyBld->GetMapCoords();

					if (std::any_of(pHouse->ConYards.begin(), pHouse->ConYards.end(),
							[&bc](BuildingClass* pYard) { return pYard && pYard->GetMapCoords().DistanceFrom(bc) < 20.0; }))
					{
						continue;
					}

					if (centerZone >= 0
						&& MapClass::Instance.GetMovementZoneType(bc, MovementZone::Normal, pAllyBld->OnBridge) != centerZone)
					{
						continue;
					}

					const int dGoal = std::abs(bc.X - crawlGoal.X) + std::abs(bc.Y - crawlGoal.Y);

					if (dGoal < bestAllyDist || (dGoal == bestAllyDist && pAllyAnchor && pAllyBld->UniqueID < pAllyAnchor->UniqueID))
					{
						bestAllyDist = dGoal;
						pAllyAnchor = pAllyBld;
					}
				}

				if (pAllyAnchor && AllyKeepsRoomAround(pAllyAnchor->GetMapCoords(), pAllyAnchor->Owner, pBuildingType))
				{
					center = pAllyAnchor->GetMapCoords();
					crawlFromAllyAnchor = true;
				}
			}

			// TEMP diagnostic (crawl DIAG): this search crawls toward free ore; PlaceCompletedBuilding logs
			// how much closer the building it places stands.
			if (crawlTowardOre && nearestOreCell != CellStruct::Empty && crawlGoal == nearestOreCell)
			{
				auto& crawlMacro = GetMacroState(pHouse);
				crawlMacro.CrawlSearchType = pBuildingType->ArrayIndex;
				crawlMacro.CrawlSearchFrame = Unsorted::CurrentFrame;
				crawlMacro.CrawlGoalCell = crawlGoal;
				crawlMacro.CrawlAnchorCell = center;
				crawlMacro.CrawlFromAlly = crawlFromAllyAnchor;
				crawlMacro.CrawlKind = isSteppingStoneExpander ? 1 : (isResourceBld ? 2 : (isFactoryOrBarracks ? 3 : 0));
			}
		}
	}

	// Route heat spot this ground tower is anchored to cover (Empty: none).
	CellStruct routeDefenseSpot = CellStruct::Empty;
	// The point of the defense sector (PickDefenseSector) a defense with nothing else to answer faces.
	CellStruct defenseSectorCell = CellStruct::Empty;
	// The side enemy aircraft come from, for a gun that shoots up next to a key asset too.
	CellStruct airSectorCell = CellStruct::Empty;

	if (isCombatDefense && isPureAA)
	{
		const CellStruct airHome = GetHouseHomeCell(pHouse);
		const int airSector = airHome != CellStruct::Empty ? PickDefenseSector(pHouse, true) : -1;

		if (airSector >= 0)
		{
			const int reach = (AttackSectorDX[airSector] != 0 && AttackSectorDY[airSector] != 0) ? 10 : 14;
			airSectorCell = CellStruct { static_cast<short>(airHome.X + AttackSectorDX[airSector] * reach),
				static_cast<short>(airHome.Y + AttackSectorDY[airSector] * reach) };
		}
	}

	// Island Hold (UpdateStrategicPlans): a defense the island yard still lacks goes next to it, on
	// a cell the plan counts (its radius, its landmass), whatever else asks for a tower. An attack
	// remembered somewhere else does not take it: a house is hardly ever without one, and the towers
	// built during the plan end at the main base (match #8875: five towers in 5400 frames, none at
	// the yard; match #8864: towers 32 and 36 cells from it). A building an ally site plan ordered
	// keeps its site.
	CellStruct v2DirectiveAnchor = CellStruct::Empty;
	int v2DirectiveZone = -1;
	uint8_t v2DirectiveKind = 0u;
	bool hasV2Directive = useV2Placement
		&& NeuralAIv2::QueryZoneBuildDirective(pHouse, pBuildingType, v2DirectiveAnchor, v2DirectiveZone, v2DirectiveKind)
		&& v2DirectiveAnchor != CellStruct::Empty;
	bool v2CoastalCrawlActive = false;

	// Off-home colony ConYard bootstrap: develop newly landed island/off-home ConYards (< 5 local structures)
	// with Refineries, Power, Barracks, War Factories, and initial local defense even after any tactical directive expires
	if (useV2Placement && !hasV2Directive && !isNavalBld && !pBuildingType->ConstructionYard)
	{
		const bool isColonyEcoOrProdBld = isRefineryOrSlaveMiner
			|| (pBuildingType->PowerBonus > pBuildingType->PowerDrain && !pBuildingType->IsBaseDefense)
			|| pBuildingType->Factory == AbstractType::InfantryType
			|| (pBuildingType->Factory == AbstractType::UnitType && !pBuildingType->Naval)
			|| pBuildingType->WeaponsFactory
			|| pBuildingType->IsBaseDefense;

		if (isColonyEcoOrProdBld && pHouse->ConYards.Count > 0)
		{
			CellStruct homeRef = homeSpawnRef;
			int homeZone = homeSpawnZone;

			if (homeZone <= 1 && pHouse->ConYards.GetItem(0) && pHouse->ConYards.GetItem(0)->IsAlive
				&& !pHouse->ConYards.GetItem(0)->InLimbo)
			{
				homeRef = pHouse->ConYards.GetItem(0)->GetMapCoords();
				homeZone = MapClass::Instance.GetMovementZoneType(homeRef, MovementZone::Normal, pHouse->ConYards.GetItem(0)->OnBridge);
			}

			if (homeZone > 1)
			{
				int homeRefs = 0;
				int homePower = 0;
				int homeDefs = 0;

				for (auto const pHB : pHouse->Buildings)
				{
					if (!pHB || pHB->InLimbo || !pHB->IsAlive || !pHB->Type
						|| pHB->Type->Insignificant || pHB->Type->InvisibleInGame
						|| pHB->CurrentMission == Mission::Selling || pHB->QueuedMission == Mission::Selling)
					{
						continue;
					}

					const CellStruct hbc = pHB->GetMapCoords();

					if (MapClass::Instance.GetMovementZoneType(hbc, MovementZone::Normal, pHB->OnBridge) != homeZone)
						continue;

					if (pHB->Type->Refinery || pHB->Type->ResourceDestination || pHB->Type->ResourceGatherer)
						homeRefs++;

					if (pHB->Type->PowerBonus > pHB->Type->PowerDrain && !pHB->Type->IsBaseDefense)
						homePower++;

					if (pHB->Type->IsBaseDefense && !IsTunnelNetworkBuilding(pHB->Type))
						homeDefs++;
				}

				const bool homeUnderAttack = directionalAttackedBld != CellStruct::Empty
					&& MapClass::Instance.GetMovementZoneType(directionalAttackedBld, MovementZone::Normal, false) == homeZone;
				const bool homeAcuteNoDef = homeUnderAttack && homeDefs == 0;

				if (homeRefs >= 1 && homePower >= 1 && !(pBuildingType->IsBaseDefense && homeAcuteNoDef))
				{
					CellStruct bestColonyCell = CellStruct::Empty;
					int bestColonyZone = -1;
					int bestColonyStructCount = 5;

					for (int yi = 0; yi < pHouse->ConYards.Count; ++yi)
					{
						auto const pCY = pHouse->ConYards.GetItem(yi);

						if (!pCY || pCY->InLimbo || !pCY->IsAlive || !pCY->Type
							|| pCY->CurrentMission == Mission::Selling || pCY->QueuedMission == Mission::Selling)
						{
							continue;
						}

						const CellStruct cyCell = pCY->GetMapCoords();
						const int cyZone = MapClass::Instance.GetMovementZoneType(cyCell, MovementZone::Normal, pCY->OnBridge);

						if (cyZone <= 1 || cyZone == homeZone)
							continue;

						int cyNonCyBlds = 0;
						int cyRefs = 0;
						int cyDefs = 0;

						for (auto const pCB : pHouse->Buildings)
						{
							if (!pCB || pCB == pCY || pCB->InLimbo || !pCB->IsAlive || !pCB->Type
								|| pCB->Type->Insignificant || pCB->Type->InvisibleInGame || pCB->Type->Wall
								|| pCB->CurrentMission == Mission::Selling || pCB->QueuedMission == Mission::Selling)
							{
								continue;
							}

							const CellStruct cbc = pCB->GetMapCoords();

							if (MapClass::Instance.GetMovementZoneType(cbc, MovementZone::Normal, pCB->OnBridge) != cyZone)
								continue;

							if (!pCB->Type->ConstructionYard)
								cyNonCyBlds++;

							if (pCB->Type->Refinery || pCB->Type->ResourceDestination || pCB->Type->ResourceGatherer)
								cyRefs++;

							if (pCB->Type->IsBaseDefense && !IsTunnelNetworkBuilding(pCB->Type))
								cyDefs++;
						}

						if (cyNonCyBlds >= bestColonyStructCount)
							continue;

						if (pBuildingType->IsBaseDefense && cyDefs > 0 && (homeUnderAttack || cyDefs >= 2))
							continue;

						if (pBuildingType->Refinery && cyRefs >= 1)
						{
							bool hasLocalOre = false;

							for (int dy = -24; dy <= 24 && !hasLocalOre; dy += 2)
							{
								for (int dx = -24; dx <= 24; dx += 2)
								{
									if (dx * dx + dy * dy > 24 * 24)
										continue;

									const CellStruct oc { static_cast<short>(cyCell.X + dx), static_cast<short>(cyCell.Y + dy) };
									auto const pOC = MapClass::Instance.TryGetCellAt(oc);

									if (!pOC)
										continue;

									if (MapClass::Instance.GetMovementZoneType(oc, MovementZone::Normal, false) != cyZone)
										continue;

									const auto* const pTerr = pOC->GetTerrain(false);
									const bool hasTree = pTerr && pTerr->IsAlive && pTerr->Type && pTerr->Type->SpawnsTiberium;

									if (pOC->GetContainedTiberiumValue() > 0 || hasTree)
									{
										hasLocalOre = true;
										break;
									}
								}
							}

							if (!hasLocalOre)
								continue;
						}

						bestColonyStructCount = cyNonCyBlds;
						bestColonyCell = cyCell;
						bestColonyZone = cyZone;
					}

					if (bestColonyCell != CellStruct::Empty && bestColonyZone > 1)
					{
						v2DirectiveAnchor = bestColonyCell;
						v2DirectiveZone = bestColonyZone;
						hasV2Directive = true;
					}
				}
			}
		}
	}

	static bool checkingCoastalShipyardFit = false;

	if (!checkingCoastalShipyardFit && useV2Placement && !hasV2Directive && !isNavalBld && !pBuildingType->ConstructionYard
		&& (pBuildingType->BaseNormal || pBuildingType->IsBaseDefense || BuildingTypeExt::IsAIBaseNormal(pBuildingType)))
	{
		CellStruct coastalAnchor = CellStruct::Empty;
		int coastalZone = -1;

		if (NeuralAIv2::QueryActiveNavalYardDirectiveForPlacement(pHouse, coastalAnchor, coastalZone)
			&& coastalAnchor != CellStruct::Empty)
		{
			bool allowCrawlForAnchor = pHouse->NumShipyards == 0;

			if (!allowCrawlForAnchor)
			{
				allowCrawlForAnchor = true;

				for (auto const pOwnB : pHouse->Buildings)
				{
					if (!pOwnB || pOwnB->InLimbo || !pOwnB->IsAlive || !pOwnB->Type
						|| pOwnB->Type->Factory != AbstractType::UnitType || !pOwnB->Type->Naval)
					{
						continue;
					}

					if (pOwnB->GetMapCoords().DistanceFrom(coastalAnchor) <= 16.0)
					{
						allowCrawlForAnchor = false;
						break;
					}
				}
			}

			if (allowCrawlForAnchor)
			{
				bool waterWithinShipyardAdj = false;
				checkingCoastalShipyardFit = true;

				for (auto const pBT : BuildingTypeClass::Array)
				{
					if (!pBT || !pBT->Selectable || pBT->Factory != AbstractType::UnitType || !pBT->Naval)
						continue;

					if (HouseExt::IsDisabledFromShell(pHouse, pBT)
						|| NeuralAI::PracticeRefusesFactoryType(pHouse, pBT)
						|| !CanBuildUnderHumanRules(pHouse, pBT))
					{
						continue;
					}

					const CellStruct fitCell = NeuralAI::FindSpatialTetrisBuildCell(pHouse, pBT);

					if (fitCell != CellStruct::Empty
						&& (pHouse->NumShipyards == 0 || fitCell.DistanceFrom(coastalAnchor) <= 18.0))
					{
						waterWithinShipyardAdj = true;
						break;
					}
				}

				checkingCoastalShipyardFit = false;

				if (!waterWithinShipyardAdj)
				{
					hasV2Directive = true;
					v2CoastalCrawlActive = true;
					v2DirectiveAnchor = coastalAnchor;
					v2DirectiveZone = coastalZone;
				}
			}
		}
	}
	const bool holdingIsland = !useV2Placement && isCombatDefense && IslandHoldWants(pHouse, pBuildingType)
		&& (macroState.AllySiteUntilFrame <= Unsorted::CurrentFrame || macroState.AllySiteBuildType != pBuildingType->ArrayIndex);
	const CellStruct islandHoldYardCell = holdingIsland ? macroState.IslandHoldCell : CellStruct::Empty;
	const int islandHoldZone = holdingIsland
		? MapClass::Instance.GetMovementZoneType(islandHoldYardCell, MovementZone::Normal, false)
		: -1;

	bool v2PlacingAtAllyHub = false;
	CellStruct v2CrawlGoal = CellStruct::Empty;

	// Strategic plan anchors (UpdateStrategicPlans): defenses of a new island ConYard go next to
	// it (Island Hold), a second repair station next to our structure closest to the front
	// (Forward Repair). Elsewhere a defense needed where we are being attacked keeps priority.
	{
		auto const& planMacro = GetMacroState(pHouse);

		// With no attack and no key asset to answer, the defense sector: the side with the most
		// threat (enemy nearby, attacks remembered) per defense of this kind (DefenseSector*); with a
		// key asset to cover, the side we are mostly attacked from, as before.
		const bool picksDefenseSector = isCombatDefense && directionalAttackedBld == CellStruct::Empty
			&& undefendedKeyAssetCell == CellStruct::Empty;
		const int anchorSector = picksDefenseSector
			? PickDefenseSector(pHouse, isPureAA)
			: (isCombatDefense ? GetMainAttackSector(pHouse) : -1);

		// Route heat: the hottest approach our towers do not cover yet (chokepoints first) is a
		// better target than the side we were attacked from. Only spots this tower can reach from
		// a cell next to our structures (its range plus its Adjacent distance).
		const int routeReachCells = GroundRangeOf(pBuildingType) / Unsorted::LeptonsPerCell
			+ std::max(1, static_cast<int>(pBuildingType->Adjacent)) + 1;
		auto const pRouteSpot = (isCombatDefense && !isPureAA && directionalAttackedBld == CellStruct::Empty)
			? BestRouteDefenseSpot(pHouse, routeReachCells)
			: nullptr;

		if (hasV2Directive)
		{
			targetExpansionZone = (v2DirectiveZone >= 0) ? v2DirectiveZone : -1;
			creepFrontGoal = CellStruct::Empty;

			if (GameModeOptionsClass::Instance.BuildOffAlly)
			{
				for (auto const pAllyBld : BuildingClass::Array)
				{
					if (!pAllyBld || pAllyBld->InLimbo || !pAllyBld->IsAlive || !pAllyBld->Owner || !pAllyBld->Type
						|| pAllyBld->Owner == pHouse || !pHouse->IsAlliedWith(pAllyBld->Owner) || pAllyBld->Owner->IsNeutral()
						|| !pAllyBld->Type->EligibileForAllyBuilding)
					{
						continue;
					}

					if (!pAllyBld->Type->BaseNormal && !pAllyBld->Type->ConstructionYard
						&& !BuildingTypeExt::IsAIBaseNormal(pAllyBld->Type))
					{
						continue;
					}

					const CellStruct abc = pAllyBld->GetMapCoords();

					if (std::max(std::abs(abc.X - v2DirectiveAnchor.X), std::abs(abc.Y - v2DirectiveAnchor.Y)) > 16)
						continue;

					if (v2DirectiveZone > 1
						&& MapClass::Instance.GetMovementZoneType(abc, MovementZone::Normal, pAllyBld->OnBridge) != v2DirectiveZone)
					{
						continue;
					}

					v2PlacingAtAllyHub = true;
					break;
				}
			}

			CellStruct bestV2OwnAnchor = CellStruct::Empty;
			int bestV2OwnDist = INT_MAX;

			if (!v2PlacingAtAllyHub && !isNavalBld)
			{
				for (auto const pOwnBld : pHouse->Buildings)
				{
					if (!pOwnBld || pOwnBld->InLimbo || !pOwnBld->IsAlive || !pOwnBld->Type
						|| pOwnBld->Type->Insignificant || pOwnBld->Type->InvisibleInGame
						|| pOwnBld->CurrentMission == Mission::Selling || pOwnBld->QueuedMission == Mission::Selling)
					{
						continue;
					}

					if (!pOwnBld->Type->BaseNormal && !pOwnBld->Type->ConstructionYard
						&& !BuildingTypeExt::IsAIBaseNormal(pOwnBld->Type))
					{
						continue;
					}

					const CellStruct bc = pOwnBld->GetMapCoords();

					if (v2DirectiveZone > 1
						&& MapClass::Instance.GetMovementZoneType(bc, MovementZone::Normal, pOwnBld->OnBridge) != v2DirectiveZone)
					{
						continue;
					}

					const int d = std::abs(bc.X - v2DirectiveAnchor.X) + std::abs(bc.Y - v2DirectiveAnchor.Y);

					if (d < bestV2OwnDist)
					{
						bestV2OwnDist = d;
						bestV2OwnAnchor = bc;
					}
				}
			}

			// Remote same-landmass ExpandFortify target (> 14 cells from nearest own BaseNormal building):
			// anchor stepping stones (Power Plants, Factories, Defenses) at our most forward owned structure
			// toward v2DirectiveAnchor and base-crawl step-by-step. Refineries wait for the crawl to reach
			// <= 14 cells so they place on reachable ore without killing the directive mid-crawl.
			if (!v2PlacingAtAllyHub && !isNavalBld && bestV2OwnAnchor != CellStruct::Empty
				&& (bestV2OwnDist > 14 || (v2CoastalCrawlActive && bestV2OwnDist > 6)))
			{
				if (!pBuildingType->Refinery)
				{
					center = bestV2OwnAnchor;
					v2CrawlGoal = v2DirectiveAnchor;
				}
			}
			else
			{
				if (!pBuildingType->Refinery || !v2CoastalCrawlActive)
					center = v2DirectiveAnchor;

				if (v2CoastalCrawlActive && !pBuildingType->Refinery)
					v2CrawlGoal = v2DirectiveAnchor;
			}

			if (directionalAttackedBld != CellStruct::Empty && directionalAttackedBld.DistanceFrom(center) > 16.0)
			{
				directionalAttackedBld = CellStruct::Empty;
				directionalAttacker = CellStruct::Empty;
			}

			if (undefendedKeyAssetCell != CellStruct::Empty && undefendedKeyAssetCell.DistanceFrom(center) > 16.0)
				undefendedKeyAssetCell = CellStruct::Empty;

			if (!isNavalBld && v2DirectiveZone > 1 && v2DirectiveZone != centerZone)
			{
				anchoredAtMissingRefineryHub = false;
				refinerySlotCell = CellStruct::Empty;

				if (pBuildingType->Refinery)
				{
					ownRefineryCells.clear();
					nearbyOreCells.clear();
					nearestOreCell = CellStruct::Empty;
					oreTreeCell = CellStruct::Empty;

					for (auto const pOwnB : pHouse->Buildings)
					{
						if (!pOwnB || pOwnB->InLimbo || !pOwnB->IsAlive || !pOwnB->Type
							|| pOwnB->Type->Insignificant || pOwnB->Type->InvisibleInGame)
						{
							continue;
						}

						if (!pOwnB->Type->Refinery && !pOwnB->Type->ResourceGatherer && !pOwnB->Type->ResourceDestination)
							continue;

						const CellStruct rbc = pOwnB->GetMapCoords();

						if (MapClass::Instance.GetMovementZoneType(rbc, MovementZone::Normal, pOwnB->OnBridge) == v2DirectiveZone)
							ownRefineryCells.push_back(rbc);
					}

					int bestColonyOreDist = INT_MAX;

					for (int dy = -44; dy <= 44; dy += 2)
					{
						for (int dx = -44; dx <= 44; dx += 2)
						{
							const CellStruct tc { static_cast<short>(center.X + dx), static_cast<short>(center.Y + dy) };
							auto const pTC = MapClass::Instance.TryGetCellAt(tc);

							if (!pTC || pTC->GetContainedTiberiumValue() <= 0)
								continue;

							if (MapClass::Instance.GetMovementZoneType(tc, MovementZone::Normal, false) != v2DirectiveZone)
								continue;

							nearbyOreCells.push_back(tc);

							bool tooCloseToIslandRef = false;

							for (size_t ri = 0; ri < ownRefineryCells.size(); ++ri)
							{
								const CellStruct rc = ownRefineryCells[ri];

								if (std::max(std::abs(tc.X - rc.X), std::abs(tc.Y - rc.Y)) < 12)
								{
									tooCloseToIslandRef = true;
									break;
								}
							}

							const int dMan = std::abs(dx) + std::abs(dy) + (tooCloseToIslandRef ? 200 : 0);

							if (dMan < bestColonyOreDist)
							{
								bestColonyOreDist = dMan;
								nearestOreCell = tc;
							}
						}
					}

					if (nearestOreCell != CellStruct::Empty)
					{
						int bestTreeDist = INT_MAX;

						for (int ty = -6; ty <= 6; ++ty)
						{
							for (int tx = -6; tx <= 6; ++tx)
							{
								const CellStruct treeCell {
									static_cast<short>(nearestOreCell.X + tx),
									static_cast<short>(nearestOreCell.Y + ty)
								};
								auto const pTreeCell = MapClass::Instance.TryGetCellAt(treeCell);

								if (!pTreeCell)
									continue;

								auto const pTerr = pTreeCell->GetTerrain(false);

								if (pTerr && pTerr->IsAlive && pTerr->Type && pTerr->Type->SpawnsTiberium
									&& std::abs(tx) + std::abs(ty) < bestTreeDist)
								{
									bestTreeDist = std::abs(tx) + std::abs(ty);
									oreTreeCell = treeCell;
								}
							}
						}
					}
				}
			}
		}
		else if (holdingIsland)
		{
			center = islandHoldYardCell;
			targetExpansionZone = -1;
			creepFrontGoal = CellStruct::Empty;

			// Only an attack on the island itself or an asset there steers where the tower faces.
			if (directionalAttackedBld != CellStruct::Empty && directionalAttackedBld.DistanceFrom(center) > IslandHoldDefenseRadius)
			{
				directionalAttackedBld = CellStruct::Empty;
				directionalAttacker = CellStruct::Empty;
			}

			if (undefendedKeyAssetCell != CellStruct::Empty && undefendedKeyAssetCell.DistanceFrom(center) > IslandHoldDefenseRadius)
				undefendedKeyAssetCell = CellStruct::Empty;
		}
		else if (placingCaptureBarracks)
		{
			center = captureSiteCell;
			targetExpansionZone = -1;
		}
		else if ((pRouteSpot || anchorSector >= 0) && directionalAttackedBld == CellStruct::Empty
			&& center.DistanceFrom(GetHouseHomeCell(pHouse)) <= 24.0) // Forward turret creep keeps its own anchor.
		{
			// Attack route memory: fortify the route the enemy really takes (else the side we have
			// really been attacked from), anchored at our structure closest to it.
			const CellStruct home = GetHouseHomeCell(pHouse);
			CellStruct routePoint = CellStruct::Empty;

			if (pRouteSpot)
			{
				routePoint = pRouteSpot->Cell;
				routeDefenseSpot = routePoint;
			}
			else
			{
				const int reach = (AttackSectorDX[anchorSector] != 0 && AttackSectorDY[anchorSector] != 0) ? 10 : 14;
				routePoint = CellStruct { static_cast<short>(home.X + AttackSectorDX[anchorSector] * reach),
					static_cast<short>(home.Y + AttackSectorDY[anchorSector] * reach) };

				if (picksDefenseSector)
					defenseSectorCell = routePoint;
			}

			const int homeZoneForRoute = MapClass::Instance.GetMovementZoneType(home, MovementZone::Normal, false);
			double bestAnchorDist = center.DistanceFrom(routePoint);
			bool moved = false;

			for (auto const pOwnBld : pHouse->Buildings)
			{
				if (!pOwnBld || pOwnBld->InLimbo || !pOwnBld->IsAlive || !pOwnBld->Type || pOwnBld->Type->Insignificant
					|| pOwnBld->Type->InvisibleInGame
					|| (!pOwnBld->Type->BaseNormal && !pOwnBld->Type->ConstructionYard && !BuildingTypeExt::IsAIBaseNormal(pOwnBld->Type)))
				{
					continue;
				}

				const CellStruct bc = pOwnBld->GetMapCoords();

				if ((bc.DistanceFrom(home) > 24.0 && (!pRouteSpot || bc.DistanceFrom(routePoint) > 16.0))
					|| MapClass::Instance.GetMovementZoneType(bc, MovementZone::Normal, pOwnBld->OnBridge) != homeZoneForRoute)
				{
					continue;
				}

				const double d = bc.DistanceFrom(routePoint);

				if (d < bestAnchorDist)
				{
					bestAnchorDist = d;
					center = bc;
					moved = true;
				}
			}

			if (moved)
				CountDecision(NeuralDecision::AttackRouteDefense, pHouse->ArrayIndex);
		}
		else if (!useV2Placement && pBuildingType->UnitRepair && !pBuildingType->Naval && planMacro.ForwardRepairUntilFrame > Unsorted::CurrentFrame
			&& planMacro.ForwardRepairCell != CellStruct::Empty)
		{
			const int homeZoneForRepair = MapClass::Instance.GetMovementZoneType(center, MovementZone::Normal, false);
			double bestAnchorDist = center.DistanceFrom(planMacro.ForwardRepairCell);

			for (auto const pOwnBld : pHouse->Buildings)
			{
				if (!pOwnBld || pOwnBld->InLimbo || !pOwnBld->IsAlive || !pOwnBld->Type
					|| (!pOwnBld->Type->BaseNormal && !pOwnBld->Type->ConstructionYard && !BuildingTypeExt::IsAIBaseNormal(pOwnBld->Type)))
				{
					continue;
				}

				const CellStruct bc = pOwnBld->GetMapCoords();

				if (MapClass::Instance.GetMovementZoneType(bc, MovementZone::Normal, pOwnBld->OnBridge) != homeZoneForRepair)
					continue;

				const double d = bc.DistanceFrom(planMacro.ForwardRepairCell);

				if (d < bestAnchorDist)
				{
					bestAnchorDist = d;
					center = bc;
				}
			}
		}
	}

	// Ally buildings we keep clear of. Near the site, the ally crawl anchor or an ally defense spot:
	// a free cell from each of its buildings (its lanes and the room it builds into) and 4 from its
	// ConYard.
	std::vector<ArchitectRect> allySiteKeepClear;

	// Ally site plans: this building goes next to the ally's base, from the cell the plan chose (its
	// side of that base); expansion zones and old sites of lost buildings do not apply there.
	if (placingAtAllySite)
	{
		center = allySiteMacro.AllySiteCell;
		targetExpansionZone = -1;
	}

	// An ally building attacked lately (production, AllyDefenseCell): our armed defense goes there,
	// after every other anchor so none of them moves it home. Once the enemy is no longer in sight
	// there, a hot spot of ours (a building of ours attacked, an active front, a key asset without
	// cover, chosen above) wins; with none the ally spot is still reinforced.
	const bool ownHotSpot = directionalAttackedBld != CellStruct::Empty || undefendedKeyAssetCell != CellStruct::Empty
		|| (allySiteMacro.FrontlineThreatNeedsDefenses > 0 && Unsorted::CurrentFrame <= allySiteMacro.FrontlineThreatActiveFrames);
	const bool defendingAlly = !placingAtAllySite && !holdingIsland && pBuildingType->IsBaseDefense && GroundRangeOf(pBuildingType) > 0
		&& GameModeOptionsClass::Instance.BuildOffAlly && allySiteMacro.AllyDefenseUntilFrame > Unsorted::CurrentFrame
		&& allySiteMacro.AllyDefenseCell != CellStruct::Empty
		&& (!ownHotSpot || VisibleEnemyThreatNear(pHouse, allySiteMacro.AllyDefenseCell, 10) > 0);

	if (defendingAlly)
	{
		center = allySiteMacro.AllyDefenseCell;
		targetExpansionZone = -1;
	}

	// The role goal of this search (NeuralPlacementGoal): where the building is wanted, which the yard
	// reaches through the adjacency rules below and a deployer of it reaches straight (FindDeployerSite).
	// The same precedence as the anchors above: the island a plan holds, the building attacked, the key
	// asset without cover, the hot approach, the threatened sector, the front, the air sector; the free
	// field of a resource building; the hub that lacks this factory. None: the cell found is the goal.
	{
		NeuralPlacementGoal goal {};
		goal.Anchor = center;
		goal.Frame = Unsorted::CurrentFrame;

		auto const setGoal = [&goal](const CellStruct& cell, NeuralPlacementGoalKind kind)
		{
			if (goal.Kind == NeuralPlacementGoalKind::None && cell != CellStruct::Empty)
			{
				goal.Cell = cell;
				goal.Kind = kind;
			}
		};

		if (placingAtAllySite || defendingAlly)
		{
			setGoal(center, NeuralPlacementGoalKind::Hub);
		}
		else if (isCombatDefense)
		{
			setGoal(islandHoldYardCell, NeuralPlacementGoalKind::IslandHold);
			setGoal(directionalAttackedBld, NeuralPlacementGoalKind::AttackedBuilding);
			setGoal(undefendedKeyAssetCell, NeuralPlacementGoalKind::KeyAsset);
			setGoal(routeDefenseSpot, NeuralPlacementGoalKind::RouteSpot);
			setGoal(defenseSectorCell, NeuralPlacementGoalKind::DefenseSector);
			setGoal(creepFrontGoal, NeuralPlacementGoalKind::Front);
			setGoal(airSectorCell, NeuralPlacementGoalKind::AirSector);
		}
		else if (isResourceBld)
		{
			setGoal(nearestOreCell, NeuralPlacementGoalKind::OreField);
		}
		else if (anchoredAtMissingFactoryHub)
		{
			setGoal(center, NeuralPlacementGoalKind::Hub);
		}

		GetMacroState(pHouse).PlacementGoals[pBuildingType->ArrayIndex] = goal;
	}

	// Whatever we place never touches an ally's factory, refinery, repair station or ConYard (their
	// exits and docks stay open): a free cell from each, in both passes.
	for (auto const& fp : GetBuildingFootprints())
	{
		if (!fp.Owner || fp.Owner == pHouse || !pHouse->IsAlliedWith(fp.Owner) || fp.Owner->IsNeutral()
			|| std::max(std::abs(fp.X - center.X), std::abs(fp.Y - center.Y)) > 40)
		{
			continue;
		}

		if (fp.Type->Factory != AbstractType::None || fp.Type->Refinery || fp.Type->ResourceDestination
			|| fp.Type->ConstructionYard || fp.Type->UnitRepair)
		{
			allySiteKeepClear.push_back({ static_cast<short>(fp.X - 1), static_cast<short>(fp.Y - 1),
				static_cast<short>(fp.X + fp.W), static_cast<short>(fp.Y + fp.H) });
		}
	}

	if (placingAtAllySite || crawlFromAllyAnchor || defendingAlly || v2PlacingAtAllyHub)
	{
		for (auto const pAllyBld : BuildingClass::Array)
		{
			if (!pAllyBld || !pAllyBld->IsAlive || pAllyBld->InLimbo || !pAllyBld->Type || !pAllyBld->Owner
				|| pAllyBld->Owner == pHouse || !pHouse->IsAlliedWith(pAllyBld->Owner)
				|| pAllyBld->GetMapCoords().DistanceFrom(center) > 40.0)
			{
				continue;
			}

			const CellStruct bc = pAllyBld->GetMapCoords();
			const short margin = pAllyBld->Type->ConstructionYard ? 4 : 1;
			allySiteKeepClear.push_back({ static_cast<short>(bc.X - margin), static_cast<short>(bc.Y - margin),
				static_cast<short>(bc.X + pAllyBld->Type->GetFoundationWidth() - 1 + margin),
				static_cast<short>(bc.Y + pAllyBld->Type->GetFoundationHeight(false) - 1 + margin) });
		}
	}

	// The ground of a building sold to open a pocket (SellPocketBlock) stays free for a while.
	if (auto const& pocketMacro = GetMacroState(pHouse); Unsorted::CurrentFrame < pocketMacro.PocketClearUntil)
	{
		allySiteKeepClear.push_back({ pocketMacro.PocketClearFrom.X, pocketMacro.PocketClearFrom.Y, pocketMacro.PocketClearTo.X,
			pocketMacro.PocketClearTo.Y });
	}

	const bool hasPendingClearanceForOther =

		(GetMacroState(pHouse).PendingClearanceType != nullptr
			&& GetMacroState(pHouse).PendingClearanceType != pBuildingType
			&& GetMacroState(pHouse).PendingClearanceCell != CellStruct::Empty);

	// Collect all valid BaseNormal / ConstructionYard adjacency anchor structures
	// (from AdvAI)
	std::vector<BuildingClass*> adjacencyAnchors;

	if (!pBuildingType->ConstructionYard)
	{
		for (auto const pOwnBld : pHouse->Buildings)
		{
			if (!pOwnBld || pOwnBld->InLimbo || !pOwnBld->IsAlive || !pOwnBld->Type || pOwnBld->Type->InvisibleInGame)
				continue;

			if (pOwnBld->CurrentMission == Mission::Selling || pOwnBld->QueuedMission == Mission::Selling)
				continue;

			if (pOwnBld->Type->BaseNormal || pOwnBld->Type->ConstructionYard
				|| BuildingTypeExt::IsAIBaseNormal(pOwnBld->Type) || (isNavalBld && pOwnBld->Type->Naval))
			{
				adjacencyAnchors.push_back(pOwnBld);
			}
		}

		// A refinery leans on ally buildings only when the crawl to its ore starts from one (or v2 explicitly targets an ally hub).
		if (GameModeOptionsClass::Instance.BuildOffAlly && (!isRefineryOrSlaveMiner || crawlFromAllyAnchor || v2PlacingAtAllyHub))
		{
			for (auto const pAllyBld : BuildingClass::Array)
			{
				if (!pAllyBld || pAllyBld->InLimbo || !pAllyBld->IsAlive || !pAllyBld->Owner || !pAllyBld->Type
					|| pAllyBld->Type->InvisibleInGame)
				{
					continue;
				}

				if (pAllyBld->Owner != pHouse && pHouse->IsAlliedWith(pAllyBld->Owner) && !pAllyBld->Owner->IsNeutral()
					&& pAllyBld->Type->EligibileForAllyBuilding
					&& (pAllyBld->Type->BaseNormal || pAllyBld->Type->ConstructionYard || BuildingTypeExt::IsAIBaseNormal(pAllyBld->Type)))
				{
					adjacencyAnchors.push_back(pAllyBld);
				}
			}
		}

		if (adjacencyAnchors.empty())
			return CellStruct::Empty;
	}

	// Helper that enforces real C&C / YR building adjacency
	// (pBuildingType->Adjacent / AINavalYardAdjacency)
	// against our BaseNormal anchor structures using both fast bounding box and
	// exact GetFoundationData(true) cells
	auto passesBaseAdjacency = [&](const CellStruct& cell) -> bool
	{
		if (pBuildingType->ConstructionYard)
			return true;

		for (auto const pAnchor : adjacencyAnchors)
		{
			int adjacency = std::max(1, pBuildingType->Adjacent);

			if (isNavalBld && pAnchor->Type->ConstructionYard && RulesClass::Instance)
				adjacency = std::max(adjacency, RulesClass::Instance->AINavalYardAdjacency);

			const int otherW = pAnchor->Type->GetFoundationWidth();
			const int otherH = pAnchor->Type->GetFoundationHeight(false);
			const CellStruct origin = pAnchor->GetMapCoords();

			const int gapX = (cell.X > origin.X + otherW - 1)
				? (cell.X - (origin.X + otherW - 1))
				: ((cell.X + w - 1 < origin.X) ? (origin.X - (cell.X + w - 1)) : 0);

			if (gapX > adjacency)
				continue;

			const int gapY = (cell.Y > origin.Y + otherH - 1)
				? (cell.Y - (origin.Y + otherH - 1))
				: ((cell.Y + h - 1 < origin.Y) ? (origin.Y - (cell.Y + h - 1)) : 0);

			if (gapY > adjacency)
				continue;

			CellStruct const* occupy = pAnchor->GetFoundationData(true);

			while (occupy && (occupy->X != 0x7FFF || occupy->Y != 0x7FFF))
			{
				const CellStruct sum = origin + *occupy;
				CellStruct const* newOccupy = pBuildingType->GetFoundationData(true);

				while (newOccupy && (newOccupy->X != 0x7FFF || newOccupy->Y != 0x7FFF))
				{
					const CellStruct newSum = cell + *newOccupy;

					if (std::abs(newSum.X - sum.X) <= adjacency && std::abs(newSum.Y - sum.Y) <= adjacency)
						return true;

					++newOccupy;
				}

				++occupy;
			}
		}

		return false;
	};

	CellStruct bestCandidate = CellStruct::Empty;
	int bestSpatialScore = -999999;

	// Defense spots that do not pay (DefenseSpotShift): inside the reach of a known enemy tower
	// that outranges this one, or where one of our towers died without a kill. The tower's ground
	// reach also scores how much of a hot enemy route it covers (route heat).
	std::vector<std::pair<CellStruct, int>> enemyDefenseReach;
	const int ownTowerRangeCells = isCombatDefense ? GroundRangeOf(pBuildingType) / Unsorted::LeptonsPerCell : 0;

	if (isCombatDefense)
		CollectEnemyDefenseReach(pHouse, enemyDefenseReach);

	// A long-range gun with a dead zone (IsDeadZoneTower) wants one of our point-blank ground
	// towers within its dead zone and DeadZoneCoverMarginCells more: that one fires at what gets
	// next to the gun.
	const bool isDeadZoneTower = isCombatDefense && IsDeadZoneTower(pBuildingType);
	const int deadZoneCoverCells = GroundDeadZoneOf(pBuildingType) / Unsorted::LeptonsPerCell + DeadZoneCoverMarginCells;
	std::vector<CellStruct> pointBlankTowerCells;

	if (isDeadZoneTower)
	{
		for (auto const pOwnB : pHouse->Buildings)
		{
			if (pOwnB && pOwnB->IsAlive && !pOwnB->InLimbo && pOwnB->Type && pOwnB->Type->IsBaseDefense
				&& GroundRangeOf(pOwnB->Type) > 0 && GroundDeadZoneOf(pOwnB->Type) < Unsorted::LeptonsPerCell)
			{
				pointBlankTowerCells.push_back(pOwnB->GetMapCoords());
			}
		}
	}

	// Base spread against superweapons (point 43): while an enemy owns a superweapon with a
	// public countdown (ShowTimer=yes, visible to every player), our expensive non-defense
	// structures keep at least 6 cells apart so one strike cannot take several of them.
	std::vector<CellStruct> swSpreadAnchors;

	if (!pBuildingType->IsBaseDefense && pBuildingType->GetActualCost(pHouse) >= 1000)
	{
		bool enemyHasTimedSuper = false;

		for (auto const pEnemy : HouseClass::Array)
		{
			if (!pEnemy || pEnemy == pHouse || pHouse->IsAlliedWith(pEnemy) || pEnemy->IsNeutral() || pEnemy->Defeated)
				continue;

			for (auto const pSuper : pEnemy->Supers)
			{
				if (pSuper && pSuper->Type && pSuper->IsPresent && pSuper->Type->ShowTimer)
				{
					enemyHasTimedSuper = true;
					break;
				}
			}

			if (enemyHasTimedSuper)
				break;
		}

		if (enemyHasTimedSuper)
		{
			for (auto const pOwnB : pHouse->Buildings)
			{
				if (pOwnB && pOwnB->IsAlive && !pOwnB->InLimbo && pOwnB->Type && !pOwnB->Type->IsBaseDefense && pOwnB->Type->Cost >= 1000)
					swSpreadAnchors.push_back(pOwnB->GetMapCoords());
			}
		}
	}

	// Expert 1 (Spatial Base Architect): while it leads, the base is laid out like a careful
	// player's. Everything below is gated on it, so other experts place exactly as before.
	// - factory exit lanes stay free and new buildings line up on 1-cell streets;
	// - power plants group behind the core, away from the threat side (stones only crawl to free ore);
	// - defenses sit on the threat side of the refineries / ConYard / factories they cover,
	//   spaced wider than the splash of the enemy weapons this house has seen;
	// - with a known enemy superweapon, high-value buildings keep its strike radius apart;
	// - a lost key building is rebuilt where it stood while that spot is safe.
	// Refineries and silos stand where the ore is: never pushed apart for a superweapon.
	const bool isHighValueBld = !isCombatDefense && !isNavalBld && !isTunnelBld && !isResourceBld
		&& (pBuildingType->ConstructionYard || isFactoryOrBarracks || pBuildingType->Radar || pBuildingType->HasSuperWeapon()
			|| pBuildingType->GetActualCost(pHouse) >= 1000);
	std::vector<ArchitectRect> architectExitLanes;
	std::vector<CellStruct> architectPowerCells;
	std::vector<CellStruct> architectCoverAssets;
	std::vector<CellStruct> architectHighValueCells;
	CellStruct architectThreatCell = CellStruct::Empty;
	CellStruct architectRebuildCell = CellStruct::Empty;
	int architectSplashSpacing = 3;
	int architectSwRadius = 0;

	auto footprintCenter = [](const CellStruct& topLeft, const BuildingTypeClass* pType)
	{
		return CellStruct { static_cast<short>(topLeft.X + pType->GetFoundationWidth() / 2),
			static_cast<short>(topLeft.Y + pType->GetFoundationHeight(false) / 2) };
	};

	if (architectActive)
	{
		// Threat side: the side we have really been attacked from (attack route memory), else
		// the known enemy buildings (or the next unchecked start); an active attack on a defended
		// building wins for defenses. All fog-fair.
		architectThreatCell = enemyTargetCell;
		const int architectSector = GetMainAttackSector(pHouse);

		if (architectSector >= 0 && center.DistanceFrom(GetHouseHomeCell(pHouse)) <= 24.0)
		{
			architectThreatCell = CellStruct { static_cast<short>(center.X + AttackSectorDX[architectSector] * 14),
				static_cast<short>(center.Y + AttackSectorDY[architectSector] * 14) };
		}

		if (isCombatDefense && directionalAttacker != CellStruct::Empty)
			architectThreatCell = directionalAttacker;

		for (auto const pOwnB : pHouse->Buildings)
		{
			if (!pOwnB || pOwnB->InLimbo || !pOwnB->IsAlive || !pOwnB->Type || pOwnB->Type->InvisibleInGame)
				continue;

			auto const pOT = pOwnB->Type;
			const CellStruct bc = pOwnB->GetMapCoords();
			ArchitectRect lane {};

			if (GetFactoryExitLane(pOT, bc, lane))
				architectExitLanes.push_back(lane);

			if (pOT->IsBaseDefense)
				continue;

			const CellStruct mid = footprintCenter(bc, pOT);

			if (pOT->PowerBonus > pOT->PowerDrain
				&& (centerZone < 0 || MapClass::Instance.GetMovementZoneType(bc, MovementZone::Normal, pOwnB->OnBridge) == centerZone))
			{
				architectPowerCells.push_back(mid);
			}

			if (pOT->Refinery || pOT->ResourceDestination || pOT->ConstructionYard
				|| (pOT->Factory == AbstractType::UnitType || (pOT->Factory == AbstractType::InfantryType && !pOT->Naval)))
			{
				architectCoverAssets.push_back(mid);
			}

			if (isHighValueBld && !pOT->Naval && !pOT->Refinery && !pOT->ResourceDestination && !pOT->ResourceGatherer
				&& pOT->Storage <= 0 && !pOT->OrePurifier
				&& (pOT->ConstructionYard || pOT->Factory != AbstractType::None || pOT->WeaponsFactory || pOT->Radar
					|| pOT->HasSuperWeapon() || pOT->GetActualCost(pHouse) >= 1000))
			{
				architectHighValueCells.push_back(mid);
			}
		}

		// Splash of the enemy weapons this house has seen (remembered sightings and known
		// defenses): two of our defenses closer than twice that radius die to one shot.
		if (isCombatDefense)
		{
			double maxSpread = 0.0;

			auto addWeapon = [&maxSpread](const WeaponTypeClass* pW)
			{
				if (pW && pW->Warhead && pW->Damage > 0 && (!pW->Projectile || pW->Projectile->AG))
					maxSpread = std::max(maxSpread, static_cast<double>(pW->Warhead->CellSpread));
			};

			for (auto const& [id, sighting] : macroState.EnemySightings)
			{
				if (sighting.Type)
				{
					addWeapon(sighting.Type->GetWeapon(0, false).WeaponType);
					addWeapon(sighting.Type->GetWeapon(1, false).WeaponType);
				}
			}

			for (auto const pEB : BuildingClass::Array)
			{
				if (pEB && pEB->IsAlive && !pEB->InLimbo && pEB->Owner && pEB->Type && pEB->Type->IsBaseDefense
					&& pEB->Owner != pHouse && !pHouse->IsAlliedWith(pEB->Owner) && IsEnemyBuildingKnown(pHouse, pEB))
				{
					if (auto const pWS = pEB->GetWeapon(0))
						addWeapon(pWS->WeaponType);
				}
			}

			architectSplashSpacing = std::clamp(2 * static_cast<int>(std::ceil(maxSpread)) + 1, 3, 7);
		}

		// Strike radius of the enemy superweapons this house knows of: a superweapon building it
		// has seen, or one with a public countdown (ShowTimer, shown to every player).
		if (isHighValueBld)
		{
			auto addSuper = [&architectSwRadius](int swIndex)
			{
				if (swIndex >= 0 && swIndex < SuperWeaponTypeClass::Array.Count)
					architectSwRadius = std::max(architectSwRadius, GetSuperWeaponStrikeRadius(SuperWeaponTypeClass::Array.GetItem(swIndex)));
			};

			for (auto const pEB : BuildingClass::Array)
			{
				if (pEB && pEB->IsAlive && !pEB->InLimbo && pEB->Owner && pEB->Type && pEB->Type->HasSuperWeapon()
					&& pEB->Owner != pHouse && !pHouse->IsAlliedWith(pEB->Owner) && !pEB->Owner->IsNeutral()
					&& IsEnemyBuildingKnown(pHouse, pEB))
				{
					addSuper(pEB->Type->SuperWeapon);
					addSuper(pEB->Type->SuperWeapon2);
				}
			}

			for (auto const pEnemy : HouseClass::Array)
			{
				if (!pEnemy || pEnemy == pHouse || pHouse->IsAlliedWith(pEnemy) || pEnemy->IsNeutral() || pEnemy->Defeated)
					continue;

				for (auto const pSuper : pEnemy->Supers)
				{
					if (pSuper && pSuper->Type && pSuper->IsPresent && pSuper->Type->ShowTimer)
						architectSwRadius = std::max(architectSwRadius, GetSuperWeaponStrikeRadius(pSuper->Type));
				}
			}

			// Wider than 12 cells would push buildings out of any reachable spot around the base.
			architectSwRadius = architectSwRadius > 0 ? std::clamp(architectSwRadius, 3, 12) : 0;
		}

		// Rebuild where it stood: the most recent lost site of this type (or the same role and
		// foundation), when no known enemy structure reaches it and no visible armed enemy stands
		// within 10 cells.
		if (!pBuildingType->ConstructionYard)
		{
			auto sameRole = [pBuildingType](const BuildingTypeClass* pT)
			{
				return pT == pBuildingType
					|| (pT->GetFoundationWidth() == pBuildingType->GetFoundationWidth()
						&& pT->GetFoundationHeight(false) == pBuildingType->GetFoundationHeight(false)
						&& pT->Factory == pBuildingType->Factory && pT->WeaponsFactory == pBuildingType->WeaponsFactory
						&& pT->Naval == pBuildingType->Naval && pT->Refinery == pBuildingType->Refinery
						&& (pT->PowerBonus > pT->PowerDrain) == (pBuildingType->PowerBonus > pBuildingType->PowerDrain)
						&& pT->Radar == pBuildingType->Radar && pT->HasSuperWeapon() == pBuildingType->HasSuperWeapon());
			};

			auto isSiteSafe = [pHouse](const CellStruct& site)
			{
				for (auto const pEB : BuildingClass::Array)
				{
					if (!pEB || !pEB->IsAlive || pEB->InLimbo || !pEB->Owner || !pEB->Type || pEB->Owner == pHouse
						|| pHouse->IsAlliedWith(pEB->Owner) || pEB->Owner->IsNeutral() || !IsEnemyBuildingKnown(pHouse, pEB))
					{
						continue;
					}

					int reach = 10;

					if (auto const pWS = pEB->GetWeapon(0); pWS && pWS->WeaponType)
						reach = std::max(reach, pWS->WeaponType->Range / Unsorted::LeptonsPerCell + 2);

					const CellStruct ec = pEB->GetMapCoords();

					if (std::max(std::abs(site.X - ec.X), std::abs(site.Y - ec.Y)) <= reach)
						return false;
				}

				for (auto const pTechno : TechnoClass::Array)
				{
					if (!pTechno || !pTechno->IsAlive || pTechno->InLimbo || !pTechno->Owner || pTechno->Owner == pHouse
						|| pTechno->WhatAmI() == AbstractType::Building || pHouse->IsAlliedWith(pTechno->Owner)
						|| pTechno->Owner->IsNeutral())
					{
						continue;
					}

					const CellStruct tc = pTechno->GetMapCoords();

					if (std::max(std::abs(site.X - tc.X), std::abs(site.Y - tc.Y)) > 10 || !IsCellVisibleToAI(pHouse, pTechno->GetCell()))
						continue;

					if (auto const pWS = pTechno->GetWeapon(0); pWS && pWS->WeaponType && pWS->WeaponType->Damage > 0)
						return false;
				}

				return true;
			};

			for (auto it = architectMemory.Lost.rbegin(); it != architectMemory.Lost.rend(); ++it)
			{
				if (it->TypeIndex < 0 || it->TypeIndex >= BuildingTypeClass::Array.Count)
					continue;

				auto const pLostType = BuildingTypeClass::Array.GetItem(it->TypeIndex);

				if (pLostType && sameRole(pLostType) && isSiteSafe(it->Cell))
				{
					architectRebuildCell = it->Cell;
					break;
				}
			}
		}
	}

	int validCandidatesChecked = 0;

	std::vector<CellStruct> candidateList;
	candidateList.reserve(1024);

	// Gather exact Adjacent= ring around EVERY BaseNormal / ConstructionYard
	// anchor (from AdvAI) so we never miss a valid placement slot even when
	// ConYard[0] is surrounded or an expansion is far away!
	if (!pBuildingType->ConstructionYard && !isNavalBld && !adjacencyAnchors.empty())
	{
		const int adjRange = std::max(1, pBuildingType->Adjacent);
		for (auto const pAnchor : adjacencyAnchors)
		{
			const CellStruct ac = pAnchor->GetMapCoords();
			const int aW = pAnchor->Type->GetFoundationWidth();
			const int aH = pAnchor->Type->GetFoundationHeight(false);
			const int xMin = ac.X - adjRange - w + 1;
			const int xMax = ac.X + aW + adjRange - 1;
			const int yMin = ac.Y - adjRange - h + 1;
			const int yMax = ac.Y + aH + adjRange - 1;
			for (int cy = yMin; cy <= yMax; ++cy)
			{
				for (int cx = xMin; cx <= xMax; ++cx)
				{
					// Skip cells directly inside the anchor's own footprint
					if (cx + w > ac.X && cx < ac.X + aW && cy + h > ac.Y && cy < ac.Y + aH)
						continue;

					candidateList.push_back(CellStruct { static_cast<short>(cx), static_cast<short>(cy) });
				}
			}
		}
	}
	else if (isNavalBld)
	{
		// AdvAI Naval Yard candidate scan: scan INNER-TO-OUTER (r = 1 .. maxRadius)
		// around coastal BaseNormal/Naval anchors first and around every ConYard,
		// so shoreline water cells next to the allied base are always evaluated
		// first!
		const int baseAdjRange = std::max(1, pBuildingType->Adjacent);
		for (auto const pAnchor : adjacencyAnchors)
		{
			if (pAnchor->Type->ConstructionYard)
				continue;

			const CellStruct ac = pAnchor->GetMapCoords();
			const int anchorScanRange = baseAdjRange + w + 3;
			for (int r = 1; r <= anchorScanRange; ++r)
			{
				for (int dy = -r; dy <= r; ++dy)
				{
					for (int dx = -r; dx <= r; ++dx)
					{
						if (std::max(std::abs(dx), std::abs(dy)) != r)
							continue;

						const CellStruct cand { static_cast<short>(ac.X + dx), static_cast<short>(ac.Y + dy) };
						if (auto const pC = MapClass::Instance.TryGetCellAt(cand))
						{
							if (pC->LandType == LandType::Water)
								candidateList.push_back(cand);
						}
					}
				}
			}
		}

		const int navalMaxAdj = std::max(std::max(1, pBuildingType->Adjacent),
			RulesClass::Instance ? RulesClass::Instance->AINavalYardAdjacency : 36);
		const int maxRadius = std::clamp(navalMaxAdj + w + 2, 24, 48);
		for (int r = 1; r <= maxRadius; ++r)
		{
			for (int dy = -r; dy <= r; ++dy)
			{
				for (int dx = -r; dx <= r; ++dx)
				{
					if (std::max(std::abs(dx), std::abs(dy)) != r)
						continue;

					const CellStruct cand { static_cast<short>(center.X + dx), static_cast<short>(center.Y + dy) };
					if (auto const pC = MapClass::Instance.TryGetCellAt(cand))
					{
						if (pC->LandType == LandType::Water)
							candidateList.push_back(cand);
					}
				}
			}
		}

		for (auto const pAnchor : adjacencyAnchors)
		{
			if (!pAnchor->Type->ConstructionYard)
				continue;

			const CellStruct ac = pAnchor->GetMapCoords();
			if (std::max(std::abs(ac.X - center.X), std::abs(ac.Y - center.Y)) <= 4)
				continue;

			for (int r = 1; r <= maxRadius; ++r)
			{
				for (int dy = -r; dy <= r; ++dy)
				{
					for (int dx = -r; dx <= r; ++dx)
					{
						if (std::max(std::abs(dx), std::abs(dy)) != r)
							continue;

						const CellStruct cand { static_cast<short>(ac.X + dx), static_cast<short>(ac.Y + dy) };
						if (auto const pC = MapClass::Instance.TryGetCellAt(cand))
						{
							if (pC->LandType == LandType::Water)
								candidateList.push_back(cand);
						}
					}
				}
			}
		}
	}
	else
	{
		const int startRadius = 1;
		const int maxRadius = 28;
		for (int r = startRadius; r <= maxRadius; ++r)
		{
			for (int dy = -r; dy <= r; ++dy)
			{
				for (int dx = -r; dx <= r; ++dx)
				{
					if (std::max(std::abs(dx), std::abs(dy)) != r)
						continue;

					candidateList.push_back(
						CellStruct { static_cast<short>(center.X + dx), static_cast<short>(center.Y + dy) });
				}
			}
		}
	}

	// Evaluate the anchor rings nearest the chosen anchor first, each cell once, so the
	// 900-candidate budget is spent around the anchor (the crawl front) rather than on the
	// oldest buildings of a big base.
	if (!pBuildingType->ConstructionYard && !isNavalBld && candidateList.size() > 1)
	{
		auto ringDistance = [&center](const CellStruct& c)
		{
			return std::max(std::abs(c.X - center.X), std::abs(c.Y - center.Y));
		};

		std::sort(candidateList.begin(), candidateList.end(), [&ringDistance](const CellStruct& a, const CellStruct& b)
		{
			const int da = ringDistance(a);
			const int db = ringDistance(b);

			if (da != db)
				return da < db;

			return a.Y != b.Y ? a.Y < b.Y : a.X < b.X;
		});

		candidateList.erase(std::unique(candidateList.begin(), candidateList.end()), candidateList.end());
	}

	// Expert 1: the old site of a lost key building is always evaluated, even past the budget.
	if (architectRebuildCell != CellStruct::Empty && !placingAtAllySite && !defendingAlly)
		candidateList.insert(candidateList.begin(), architectRebuildCell);

	// Ally site: the cell found before production is tried first and kept while still valid.
	const bool hasAllySiteReservation = placingAtAllySite && allySiteMacro.AllySiteReservedType == pBuildingType->ArrayIndex
		&& allySiteMacro.AllySiteReservedCell != CellStruct::Empty;

	if (hasAllySiteReservation)
		candidateList.insert(candidateList.begin(), allySiteMacro.AllySiteReservedCell);

	const int maxCandidatesToEvaluate = isNavalBld ? 2400 : 900;

	// Crawl lane from the anchor (center) toward a goal, integer geometry (MP safe): 0 = ahead of
	// the anchor within ~2.5 cells of the axis (kept free for the next stone), 1 = flank 3..7
	// cells off the axis, 2 = elsewhere.
	auto laneSide = [&center](const CellStruct& cell, const CellStruct& goal) -> int
	{
		const int ax = goal.X - center.X;
		const int ay = goal.Y - center.Y;
		const long long len2 = static_cast<long long>(ax) * ax + static_cast<long long>(ay) * ay;

		if (len2 < 16)
			return 2;

		const int cx = cell.X - center.X;
		const int cy = cell.Y - center.Y;
		const long long dot = static_cast<long long>(cx) * ax + static_cast<long long>(cy) * ay;
		const long long cross = static_cast<long long>(cx) * ay - static_cast<long long>(cy) * ax;
		const long long cross2 = cross * cross;

		if (dot > 0 && 4 * cross2 < 25 * len2)
			return 0;

		return (cross2 >= 9 * len2 && cross2 <= 49 * len2) ? 1 : 2;
	};

	// A stone toward the enemy: remember its cell (UpdateOffensiveStones confirms the placement).
	auto rememberOffensiveStone = [&](const CellStruct& chosen) -> CellStruct
	{
		if (stoneTowardEnemy && chosen != CellStruct::Empty)
		{
			auto& pending = GetMacroState(pHouse).OffensiveStoneCells;

			if (std::none_of(pending.begin(), pending.end(), [&chosen](auto const& entry) { return entry.first == chosen; }))
			{
				if (pending.size() >= 8)
					pending.erase(pending.begin());

				pending.emplace_back(chosen, Unsorted::CurrentFrame);
			}
		}

		if (architectRebuildCell != CellStruct::Empty && chosen == architectRebuildCell)
		{
			Debug::Log("[NeuralAI] House %d Architect: %s goes back to its lost site (%d,%d).\n",
				pHouse->ArrayIndex, pBuildingType->ID, chosen.X, chosen.Y);
		}

		// TEMP diagnostic: what chose the cell of a defense and where it stands against home, the
		// nearest known enemy building and the newest attack remembered.
		if (isCombatDefense && chosen != CellStruct::Empty)
		{
			const char* mode = directionalAttackedBld != CellStruct::Empty ? directionalSource
				: undefendedKeyAssetCell != CellStruct::Empty ? "key asset"
				: routeDefenseSpot != CellStruct::Empty ? "route"
				: defenseSectorCell != CellStruct::Empty ? "sector"
				: holdingIsland ? "island"
				: isPureAA ? "ring" : "enemy side";
			const CellStruct home = GetHouseHomeCell(pHouse);
			int nearestEnemyCells = -1;

			for (auto const& info : GetKnownEnemyBuildingCache(pHouse).Entries)
			{
				const int d = static_cast<int>(chosen.DistanceFrom(info.Coords));

				if (nearestEnemyCells < 0 || d < nearestEnemyCells)
					nearestEnemyCells = d;
			}

			auto const& attacks = GetMacroState(pHouse).AttackedBuildingsLIFO;
			const int lastAttackCells = attacks.empty() ? -1 : static_cast<int>(chosen.DistanceFrom(attacks.back().AttackerCoords));

			Debug::Log("[NeuralAI] House %d defense placement DIAG: %s at (%d,%d) by %s, sector %d, %d cells from home, nearest known enemy building %d, newest attack %d, frame %d.\n",
				pHouse->ArrayIndex, pBuildingType->ID, chosen.X, chosen.Y, mode,
				home != CellStruct::Empty ? AttackSectorOf(home, chosen) : -1, home != CellStruct::Empty ? static_cast<int>(chosen.DistanceFrom(home)) : -1,
				nearestEnemyCells, lastAttackCells, Unsorted::CurrentFrame);
		}

		return chosen;
	};
	std::vector<int> strategicWaterZones;
	std::vector<int> ownShipyardWaterZones;
	if (isNavalBld)
	{
		const bool isV2NavalPlace = NeuralAIv2::UseV2Commander(pHouse);
		int scannedLandEnemyBlds = 0;

		for (auto const pOwnB : pHouse->Buildings)
		{
			if (!pOwnB || pOwnB->InLimbo || !pOwnB->IsAlive || !pOwnB->Type
				|| pOwnB->Type->Factory != AbstractType::UnitType || !pOwnB->Type->Naval)
			{
				continue;
			}

			int owz = ObjectZone(pOwnB, MovementZone::Water);

			if (owz <= 1)
			{
				const CellStruct obc = pOwnB->GetMapCoords();

				for (int dy = -2; dy <= 2 && owz <= 1; ++dy)
				{
					for (int dx = -2; dx <= 2; ++dx)
					{
						const CellStruct wc { static_cast<short>(obc.X + dx), static_cast<short>(obc.Y + dy) };

						if (!MapClass::Instance.CoordinatesLegal(wc))
							continue;

						const int z = MapClass::Instance.GetMovementZoneType(wc, MovementZone::Water, false);

						if (z > 1)
						{
							owz = z;
							break;
						}
					}
				}
			}

			if (owz >= 0)
			{
				bool alreadyInOwn = false;

				for (size_t wi = 0; wi < ownShipyardWaterZones.size(); ++wi)
				{
					if (ownShipyardWaterZones[wi] == owz)
					{
						alreadyInOwn = true;
						break;
					}
				}

				if (!alreadyInOwn)
					ownShipyardWaterZones.push_back(owz);
			}
		}

		if (isV2NavalPlace && hasV2Directive && v2DirectiveAnchor != CellStruct::Empty)
		{
			for (int dy = -3; dy <= 3; ++dy)
			{
				for (int dx = -3; dx <= 3; ++dx)
				{
					const CellStruct wc { static_cast<short>(v2DirectiveAnchor.X + dx), static_cast<short>(v2DirectiveAnchor.Y + dy) };

					if (!MapClass::Instance.CoordinatesLegal(wc))
						continue;

					const int dwz = MapClass::Instance.GetMovementZoneType(wc, MovementZone::Water, false);
					auto const pWC = MapClass::Instance.TryGetCellAt(wc);

					if (dwz > 1 && pWC && pWC->LandType == LandType::Water && !pWC->ContainsBridge())
					{
						bool alreadyInStrat = false;

						for (size_t si = 0; si < strategicWaterZones.size(); ++si)
						{
							if (strategicWaterZones[si] == dwz)
							{
								alreadyInStrat = true;
								break;
							}
						}

						if (!alreadyInStrat)
							strategicWaterZones.push_back(dwz);
					}
				}
			}
		}

		for (auto const pEB : BuildingClass::Array)
		{
			if (!pEB || pEB->InLimbo || !pEB->IsAlive || !pEB->Owner || !pEB->Type
				|| pEB->Owner == pHouse || pHouse->IsAlliedWith(pEB->Owner) || !IsEnemyBuildingKnown(pHouse, pEB) || pEB->Owner->IsNeutral())
			{
				continue;
			}

			if (pEB->Type->Naval)
			{
				const int ewz = ObjectZone(pEB, MovementZone::Water);

				if (ewz >= 0
					&& std::find(strategicWaterZones.begin(), strategicWaterZones.end(), ewz) == strategicWaterZones.end())
				{
					strategicWaterZones.push_back(ewz);
				}
			}
			else if (isV2NavalPlace && scannedLandEnemyBlds < 32 && !pEB->Type->Wall && !pEB->Type->Insignificant)
			{
				++scannedLandEnemyBlds;
				const CellStruct bc = pEB->GetMapCoords();

				for (int dy = -24; dy <= 24; dy += 3)
				{
					for (int dx = -24; dx <= 24; dx += 3)
					{
						if (dx * dx + dy * dy > 24 * 24)
							continue;

						const CellStruct wc { static_cast<short>(bc.X + dx), static_cast<short>(bc.Y + dy) };

						if (!MapClass::Instance.CoordinatesLegal(wc))
							continue;

						const int wz = MapClass::Instance.GetMovementZoneType(wc, MovementZone::Water, false);

						if (wz > 1 && IsUsefulWaterCell(wc)
							&& std::find(strategicWaterZones.begin(), strategicWaterZones.end(), wz) == strategicWaterZones.end())
						{
							strategicWaterZones.push_back(wz);
						}
					}
				}
			}
		}

		for (auto const pEU : UnitClass::Array)
		{
			if (!pEU || pEU->InLimbo || !pEU->IsAlive || !pEU->Owner || !pEU->Type || !pEU->Type->Naval
				|| pEU->Owner == pHouse || pHouse->IsAlliedWith(pEU->Owner) || !IsCellVisibleToAI(pHouse, pEU->GetCell()) || pEU->Owner->IsNeutral())
			{
				continue;
			}

			const int uwz = ObjectZone(pEU, MovementZone::Water);
			if (uwz >= 0
				&& std::find(strategicWaterZones.begin(), strategicWaterZones.end(), uwz) == strategicWaterZones.end())
			{
				strategicWaterZones.push_back(uwz);
			}
		}
	}
	// Two-pass evaluation: Pass 0 strictly requires the 1-cell street margin
	// (IsCellClearedOfExitCorridors); Pass 1 only runs if Pass 0 found 0 valid
	// cells (e.g. tight cliff/island corner), allowing 0-cell touching with a
	// heavy score penalty (like AdvAI).
	for (int relaxMarginPass = 0; relaxMarginPass < 2 && bestCandidate == CellStruct::Empty; ++relaxMarginPass)
	{
		{
			for (const CellStruct& candidate : candidateList)
			{
				const int radius
					= std::max(1, std::max(std::abs(candidate.X - center.X), std::abs(candidate.Y - center.Y)));

				if (!MapClass::Instance.CoordinatesLegal(candidate))
					continue;

				// Coverage support: within reach of an uncovered key building and apart from its network.
				if (coverSupportStrict || (coverSupport && relaxMarginPass == 0))
				{
					const bool coversKey = std::any_of(uncoveredKeyBldCells.begin(), uncoveredKeyBldCells.end(),
						[&candidate, supportCoverage](const CellStruct& keyCell) { return candidate.DistanceFrom(keyCell) <= supportCoverage; });
					const bool apart = std::none_of(existingSameSupportCells.begin(), existingSameSupportCells.end(),
						[&candidate, targetSupportSeparation](const CellStruct& supportCell)
						{
							return candidate.DistanceFrom(supportCell) < static_cast<double>(targetSupportSeparation);
						});

					if (!coversKey || !apart)
						continue;
				}

				// Neural AI v2 zone directive: stay on the directive's land movement zone when set.
				if (!isNavalBld && hasV2Directive && v2DirectiveZone > 1
					&& MapClass::Instance.GetMovementZoneType(candidate, MovementZone::Normal, false) != v2DirectiveZone)
				{
					continue;
				}

				// Island Hold: only cells the plan counts for its yard.
				if (holdingIsland && (candidate.DistanceFrom(islandHoldYardCell) > IslandHoldDefenseRadius
					|| MapClass::Instance.GetMovementZoneType(candidate, MovementZone::Normal, false) != islandHoldZone))
				{
					continue;
				}

				// Capture barracks: only cells of the tech's land.
				if (placingCaptureBarracks && MapClass::Instance.GetMovementZoneType(candidate, MovementZone::Normal, false) != captureSiteZone)
					continue;

				// Naval structures only on useful water (no enclosed ponds), unless a strategic
				// enemy naval basin sits in this water zone.
				if (isNavalBld && !IsUsefulWaterCell(candidate))
				{
					const int candWz = MapClass::Instance.GetMovementZoneType(candidate, MovementZone::Water, false);
					bool inStrategicZone = false;

					for (size_t si = 0; si < strategicWaterZones.size(); ++si)
					{
						if (strategicWaterZones[si] == candWz)
						{
							inStrategicZone = true;
							break;
						}
					}

					if (!inStrategicZone)
						continue;
				}

				// Never across a channel: both opposite sides of the footprint closed (less than half
				// open water in the 2-cell strip beside it) means it would cut the waterway (match
				// #7061: a naval yard built across a 4-cell channel held 15 ships for minutes). A yard
				// on a coast has land on one side only.
				if (isNavalBld)
				{
					auto const sideOpen = [](int x0, int y0, int x1, int y1)
					{
						int water = 0;
						int total = 0;

						for (int y = y0; y <= y1; ++y)
						{
							for (int x = x0; x <= x1; ++x)
							{
								const CellStruct c { static_cast<short>(x), static_cast<short>(y) };
								auto const pCell = MapClass::Instance.CoordinatesLegal(c) ? MapClass::Instance.TryGetCellAt(c) : nullptr;
								++total;

								if (pCell && pCell->LandType == LandType::Water && !pCell->GetBuilding())
									++water;
							}
						}

						return water * 2 >= total;
					};

					const int x0 = candidate.X;
					const int y0 = candidate.Y;
					const int x1 = candidate.X + w - 1;
					const int y1 = candidate.Y + h - 1;
					const bool westOpen = sideOpen(x0 - 2, y0, x0 - 1, y1);
					const bool eastOpen = sideOpen(x1 + 1, y0, x1 + 2, y1);
					const bool northOpen = sideOpen(x0, y0 - 2, x1, y0 - 1);
					const bool southOpen = sideOpen(x0, y1 + 1, x1, y1 + 2);

					if ((!westOpen && !eastOpen) || (!northOpen && !southOpen))
						continue;
				}

				// Strictly enforce BaseNormal Adjacency (Adjacent= /
				// AINavalYardAdjacency)
				if (!passesBaseAdjacency(candidate))
					continue;

				// Do not place on a cell reserved by PendingClearanceCell for another
				// building
				if (hasPendingClearanceForOther)
				{
					const int rX = GetMacroState(pHouse).PendingClearanceCell.X;
					const int rY = GetMacroState(pHouse).PendingClearanceCell.Y;
					const int rW = GetMacroState(pHouse).PendingClearanceFoundationWidth;
					const int rH = GetMacroState(pHouse).PendingClearanceFoundationHeight;

					if ((candidate.X < rX + rW) && (candidate.X + w > rX) && (candidate.Y < rY + rH)
						&& (candidate.Y + h > rY))
					{
						continue;
					}
				}

				// Never crush or block Ore/Tiberium Spawner Trees or place on Bridges
				if (OverlapsTiberiumTreeZone(candidate, pBuildingType) || OverlapsBridge(candidate, pBuildingType))
					continue;

				bool foundationValid = true;

				for (int fy = 0; fy < h && foundationValid; ++fy)
				{
					for (int fx = 0; fx < w; ++fx)
					{
						const CellStruct fc { static_cast<short>(candidate.X + fx),
							static_cast<short>(candidate.Y + fy) };

						auto const pCell = MapClass::Instance.TryGetCellAt(fc);

						if (!pCell || !pCell->CanThisExistHere(pBuildingType->SpeedType, pBuildingType, pHouse))
						{
							foundationValid = false;

							break;
						}
					}
				}

				if (!foundationValid)
					continue;

				// Ally site: within 20 cells of the ally's ConYard. Never inside an ally keep-clear
				// rectangle (allySiteKeepClear), in both passes: a cramped ally base is not squeezed
				// further.
				if (placingAtAllySite && candidate.DistanceFrom(allySiteMacro.AllySiteYardCell) > 20.0)
					continue;

				if (!allySiteKeepClear.empty())
				{
					bool touchesAlly = false;

					for (auto const& rect : allySiteKeepClear)
					{
						if (rect.Overlaps(candidate.X, candidate.Y, w, h))
						{
							touchesAlly = true;
							break;
						}
					}

					if (touchesAlly)
						continue;
				}

				// Expert 1: never stand in a factory's exit lane, and a new factory needs its own lane
				// open (its door cell free, most of the lane walkable). The strict pass skips such
				// cells, the relaxed pass only penalizes them.
				int architectLanePenalty = 0;

				if (architectActive && !isNavalBld)
				{
					for (auto const& lane : architectExitLanes)
					{
						if (lane.Overlaps(candidate.X, candidate.Y, w, h))
							architectLanePenalty += 2500;
					}

					ArchitectRect ownLane {};

					if (GetFactoryExitLane(pBuildingType, candidate, ownLane))
					{
						const bool laneEast = ownLane.X0 == candidate.X + w;
						const bool laneWest = ownLane.X1 == candidate.X - 1;
						const bool laneNorth = !laneEast && !laneWest && ownLane.Y1 == candidate.Y - 1;
						const short midX = static_cast<short>((ownLane.X0 + ownLane.X1) / 2);
						const short midY = static_cast<short>((ownLane.Y0 + ownLane.Y1) / 2);
						const CellStruct door = laneEast ? CellStruct { ownLane.X0, midY }
							: laneWest ? CellStruct { ownLane.X1, midY }
							: laneNorth ? CellStruct { midX, ownLane.Y1 }
							: CellStruct { midX, ownLane.Y0 };
						int blocked = 0;
						bool doorBlocked = false;

						for (short ly = ownLane.Y0; ly <= ownLane.Y1; ++ly)
						{
							for (short lx = ownLane.X0; lx <= ownLane.X1; ++lx)
							{
								const CellStruct lc { lx, ly };
								auto const pLaneCell = MapClass::Instance.CoordinatesLegal(lc) ? MapClass::Instance.TryGetCellAt(lc) : nullptr;
								const bool isBlocked = !pLaneCell || pLaneCell->GetBuilding() != nullptr
									|| pLaneCell->LandType == LandType::Water || pLaneCell->LandType == LandType::Rock;

								if (isBlocked)
								{
									blocked++;

									if (lc == door)
										doorBlocked = true;
								}
							}
						}

						architectLanePenalty += blocked * 400 + ((doorBlocked || blocked >= 4) ? 2500 : 0);
					}

					if (architectLanePenalty >= 2500 && relaxMarginPass == 0)
						continue;
				}

				const bool hasOneCellMargin = CellClearedOfExitCorridorsRemembered(pHouse, pBuildingType, candidate);
				if (!hasOneCellMargin)
				{
					if (relaxMarginPass == 0)
						continue;

					// Even in relaxed pass, never overlap an existing building footprint
					// or clump turrets < 4 cells. The live buildings near the candidate
					// (LiveFootprintIndex, built from BuildingClass::Array for this search):
					// both rules need a footprint that touches the candidate's reach.
					if (LiveFootprintsSearch != searchSerial)
					{
						FillBuildingFootprints(LiveFootprints);
						LiveFootprintIndex.Build(LiveFootprints);
						LiveFootprintsSearch = searchSerial;
					}

					bool overlapsFootprint = false;
					constexpr int Reach = FootprintCheckMarginCells;

					LiveFootprintIndex.ForEachNear(candidate.X - Reach, candidate.Y - Reach, candidate.X + w + Reach,
						candidate.Y + h + Reach, [&](int index)
					{
						auto const& ex = LiveFootprints[static_cast<size_t>(index)];

						if ((candidate.X < ex.X + ex.W) && (candidate.X + w > ex.X) && (candidate.Y < ex.Y + ex.H)
							&& (candidate.Y + h > ex.Y))
						{
							overlapsFootprint = true;
							return false;
						}

						if (isCombatDefense && ex.IsDefense
							&& (std::abs(candidate.X - ex.X) + std::abs(candidate.Y - ex.Y)) < 2)
						{
							overlapsFootprint = true;
							return false;
						}

						return true;
					});

					if (overlapsFootprint)
						continue;
				}

				// When placing/deploying a Construction Yard, never pick a cell within
				// 14 cells of an enemy building or combat unit!
				if (pBuildingType->ConstructionYard)
				{
					bool enemyThreatNearCandidate = false;

					for (auto const pEB : BuildingClass::Array)
					{
						if (!pEB || pEB->InLimbo || !pEB->IsAlive || !pEB->Owner || !pEB->Type || pEB->Type->Immune
							|| pEB->Type->Insignificant || pEB->Type->InvisibleInGame)
						{
							continue;
						}

						if (pEB->Owner == pHouse || pHouse->IsAlliedWith(pEB->Owner) || !IsEnemyBuildingKnown(pHouse, pEB) || pEB->Owner->IsNeutral())
							continue;

						const CellStruct ec = pEB->GetMapCoords();

						if (std::max(std::abs(candidate.X - ec.X), std::abs(candidate.Y - ec.Y)) <= 14)
						{
							enemyThreatNearCandidate = true;

							break;
						}
					}

					if (!enemyThreatNearCandidate)
					{
						for (auto const pEU : UnitClass::Array)
						{
							if (!pEU || pEU->InLimbo || !pEU->IsAlive || !pEU->Owner || !pEU->Type
								|| pEU->Type->Harvester || pEU->Type->ResourceGatherer
								|| IsAmphibiousOrAirTransport(pEU->Type))
							{
								continue;
							}

							if (pEU->Owner == pHouse || pHouse->IsAlliedWith(pEU->Owner) || !IsCellVisibleToAI(pHouse, pEU->GetCell()) || pEU->Owner->IsNeutral())
								continue;

							auto const pEWpn = pEU->GetWeapon(0) ? pEU->GetWeapon(0)->WeaponType : nullptr;
							if (!pEWpn
								|| (pEU->Type->Naval
									&& (pEWpn->Range <= 2048 || (pEWpn->Projectile && !pEWpn->Projectile->AG))))
							{
								continue;
							}

							const CellStruct euc = pEU->GetMapCoords();
							if (std::max(std::abs(candidate.X - euc.X), std::abs(candidate.Y - euc.Y)) <= 12)
							{
								enemyThreatNearCandidate = true;
								break;
							}
						}
					}

					if (enemyThreatNearCandidate && relaxMarginPass == 0)
						continue;
				}

				const int candZone = MapClass::Instance.GetMovementZoneType(candidate, MovementZone::Normal, false);
				const int expansionZoneBonus
					= (!isNavalBld && targetExpansionZone >= 0 && candZone == targetExpansionZone) ? 650 : 0;
				int spatialScore = (enableBaseCrawl ? (-radius * 5) : (-radius * 10)) - (hasOneCellMargin ? 0 : 4000)
					+ expansionZoneBonus;

				// With no cell left but tight ones, one that closes a passage or cuts the ground is the
				// last to be taken.
				if (!hasOneCellMargin && (ClosesLandPassage(pBuildingType, candidate)
					|| (!isNavalBld && !pBuildingType->Gate && FootprintCutsLandWay(candidate, w, h, false))))
				{
					spatialScore -= 6000;
				}

				if (hasAllySiteReservation && candidate == allySiteMacro.AllySiteReservedCell)
					spatialScore += 100000;

				if (!isCombatDefense)
				{
					int oreUnderFoundation = 0;

					for (int fy = 0; fy < h; ++fy)
					{
						for (int fx = 0; fx < w; ++fx)
						{
							auto const pFC = MapClass::Instance.TryGetCellAt(
								CellStruct { static_cast<short>(candidate.X + fx), static_cast<short>(candidate.Y + fy) });

							if (pFC && pFC->GetContainedTiberiumValue() > 0)
								oreUnderFoundation++;
						}
					}

					spatialScore -= oreUnderFoundation * 250;
				}

				// AdvAI UnsafePlacementZones Graduated Soft-Avoidance (Never a hard block!):
				// Apply a distance-graduated penalty within 6 cells of a recently destroyed/critically
				// damaged building so the AI prefers building on the safer opposite side of its base,
				// while NEVER self-blocking if the whole buildable area is small or under attack!
				if (!isCombatDefense && !isNavalBld && relaxMarginPass == 0 && !macroState.UnsafePlacementZones.empty())
				{
					for (const auto& uz : macroState.UnsafePlacementZones)
					{
						const int dChebU
							= std::max(std::abs(candidate.X - uz.Coords.X), std::abs(candidate.Y - uz.Coords.Y));
						if (dChebU <= 6)
						{
							spatialScore -= (7 - dChebU) * 280;
							break;
						}
					}
				}

				if (isCombatDefense)
					spatialScore += DefenseSpotShift(pHouse, candidate, ownTowerRangeCells, enemyDefenseReach);

				if (isNavalBld)
				{
					// Exact AdvAI NavalYard_Placement_Cell_Value +
					// Modify_Rating_By_Terrain_Passability + minNavalDist spacing: AdvAI
					// minimizes: (conyardDist * + (closestDist * 100), keeping Naval
					// Yards hugged right next to our closest shoreline structures and
					// ConYard while maintaining >= 5.0 cells between multiple Naval
					// Yards.
					const CellStruct candCenter { static_cast<short>(candidate.X + w / 2),
						static_cast<short>(candidate.Y + h / 2) };
					double closestDistSq = 1e12;
					double conyardDistSq = 1e12;
					int navalProximityPenalty = 0;

					for (auto const pOwnB : pHouse->Buildings)
					{
						if (!pOwnB || pOwnB->InLimbo || !pOwnB->IsAlive || !pOwnB->Type || pOwnB->Type->InvisibleInGame)
							continue;

						const CellStruct nbc = pOwnB->GetMapCoords();
						const int oW = pOwnB->Type->GetFoundationWidth();
						const int oH = pOwnB->Type->GetFoundationHeight(false);
						const CellStruct otherCenter { static_cast<short>(nbc.X + oW / 2),
							static_cast<short>(nbc.Y + oH / 2) };
						const double dxB = static_cast<double>(candCenter.X - otherCenter.X);
						const double dyB = static_cast<double>(candCenter.Y - otherCenter.Y);
						const double dSq = dxB * dxB + dyB * dyB;

						if (dSq < closestDistSq)
							closestDistSq = dSq;

						if (pOwnB->Type->ConstructionYard)
						{
							const double dxCY = static_cast<double>(candidate.X - otherCenter.X);
							const double dyCY = static_cast<double>(candidate.Y - otherCenter.Y);
							const double cySq = dxCY * dxCY + dyCY * dyCY;
							if (cySq < conyardDistSq)
								conyardDistSq = cySq;
						}

						if (pOwnB->Type->Naval || (pOwnB->Type->SpeedType == SpeedType::Float))
						{
							// AdvAI NavalMode minNavalDist = 5.0 cells between Naval Yards
							// (dSq < 25.0)
							if (dSq < 25.0)
								navalProximityPenalty = 50000;
						}
					}

					if (conyardDistSq >= 1e11)
					{
						const double dxC = static_cast<double>(candidate.X - center.X);
						const double dyC = static_cast<double>(candidate.Y - center.Y);
						conyardDistSq = dxC * dxC + dyC * dyC;
					}

					if (closestDistSq >= 1e11)
						closestDistSq = conyardDistSq;

					const double closestDist = std::sqrt(closestDistSq);
					const double conyardDist = std::sqrt(conyardDistSq);
					int advAiCost
						= std::max(1, static_cast<int>(conyardDist * 10.0) + static_cast<int>(closestDist * 100.0));

					// AdvAI Modify_Rating_By_Terrain_Passability (4 diagonal water
					// corners around foundation):
					auto isCornerFloatPassable = [&](short cx, short cy) -> bool
					{
						const CellStruct cc { cx, cy };
						if (!MapClass::Instance.CoordinatesLegal(cc))
							return true;

						if (auto const pCorner = MapClass::Instance.TryGetCellAt(cc))
						{
							return pCorner->IsClearToMove(
								SpeedType::Float, true, true, 0, MovementZone::Normal, 0, false);
						}

						return true;
					};

					const bool passableAbove = isCornerFloatPassable(
						static_cast<short>(candidate.X - 1), static_cast<short>(candidate.Y - 1));
					const bool passableBelow = isCornerFloatPassable(
						static_cast<short>(candidate.X + w), static_cast<short>(candidate.Y + h));
					const bool passableEast = isCornerFloatPassable(
						static_cast<short>(candidate.X + w), static_cast<short>(candidate.Y - 1));
					const bool passableWest = isCornerFloatPassable(
						static_cast<short>(candidate.X - 1), static_cast<short>(candidate.Y + h));

					if (!passableAbove && !passableBelow)
						advAiCost *= 3;

					if (!passableEast && !passableWest)
						advAiCost *= 3;

					if (!passableAbove)
						advAiCost = (advAiCost * 4) / 3;

					if (!passableBelow)
						advAiCost = (advAiCost * 4) / 3;

					if (!passableEast)
						advAiCost = (advAiCost * 4) / 3;

					if (!passableWest)
						advAiCost = (advAiCost * 4) / 3;

					spatialScore = 50000 - advAiCost - navalProximityPenalty - (hasOneCellMargin ? 0 : 4000);

					// Expert 4 (Naval) -> Expert 1 (BaseBuild) Strategic Water-Body Signaling:
					// Prefer placing Naval Yards in water bodies (MovementZone::Water) that contain
					// enemy Naval Yards / warships or border enemy/resource islands, strongly favoring
					// uncovered strategic basins over basins where we already have a Naval Yard.
					if (!strategicWaterZones.empty())
					{
						const int candWaterZone
							= MapClass::Instance.GetMovementZoneType(candidate, MovementZone::Water, false);
						if (candWaterZone >= 0)
						{
							const bool isStrategicSea
								= std::find(strategicWaterZones.begin(), strategicWaterZones.end(), candWaterZone)
								!= strategicWaterZones.end();

							if (isStrategicSea)
							{
								bool alreadyCoveredByOwnYard = false;

								for (size_t wi = 0; wi < ownShipyardWaterZones.size(); ++wi)
								{
									if (ownShipyardWaterZones[wi] == candWaterZone)
									{
										alreadyCoveredByOwnYard = true;
										break;
									}
								}

								spatialScore += alreadyCoveredByOwnYard ? 3500 : 7500;
							}
							else
							{
								spatialScore -= 6000;
							}
						}
					}
				}

				// Bonus when South/East exit of a Factory or Refinery has 2+ clear
				// cells in front of it
				if (isFactoryOrBarracks || isRefineryOrSlaveMiner)
				{
					const CellStruct southExit { static_cast<short>(candidate.X + w / 2),
						static_cast<short>(candidate.Y + h + 1) };
					const CellStruct eastExit { static_cast<short>(candidate.X + w + 1),
						static_cast<short>(candidate.Y + h / 2) };
					if (auto const pSE = MapClass::Instance.TryGetCellAt(southExit))
					{
						if (pSE->GetBuilding() == nullptr && pSE->LandType != LandType::Water
							&& pSE->LandType != LandType::Rock)
						{
							spatialScore += 220;
						}
					}

					if (auto const pEE = MapClass::Instance.TryGetCellAt(eastExit))
					{
						if (pEE->GetBuilding() == nullptr && pEE->LandType != LandType::Water
							&& pEE->LandType != LandType::Rock)
						{
							spatialScore += 220;
						}
					}
				}

				const CellStruct pullGoal = (v2CrawlGoal != CellStruct::Empty && !pBuildingType->Refinery)
					? v2CrawlGoal
					: ((isSteppingStoneExpander && !isResourceBld && stoneGoal != CellStruct::Empty)
						? stoneGoal
						: (oreTreeCell != CellStruct::Empty ? oreTreeCell : nearestOreCell));

				// The refinery of a remote yard without one stands where that yard counts it: within
				// RefineryHubCells of it, on its land, and within RefineryHubFieldCells of its field.
				if (anchoredAtMissingRefineryHub
					&& (std::max(std::abs(candidate.X - refineryHubCell.X), std::abs(candidate.Y - refineryHubCell.Y)) > RefineryHubCells
						|| std::max(std::abs(candidate.X + w / 2 - refineryHubOreCell.X), std::abs(candidate.Y + h / 2 - refineryHubOreCell.Y))
							> RefineryHubFieldCells
						|| MapClass::Instance.GetMovementZoneType(candidate, MovementZone::Normal, false) != centerZone))
				{
					continue;
				}

				// The refinery of a new field slot stands where that field counts it: within
				// RefineryMissedFieldCells of it, on its land.
				if (refinerySlotCell != CellStruct::Empty
					&& (std::max(std::abs(candidate.X - refinerySlotCell.X), std::abs(candidate.Y - refinerySlotCell.Y)) > RefineryMissedFieldCells
						|| MapClass::Instance.GetMovementZoneType(candidate, MovementZone::Normal, false) != centerZone))
				{
					continue;
				}

				// A refinery is never a stepping stone: one placed halfway to a far field stands on
				// bare ground. Past the first one it goes within 10 cells of its field or waits
				// (cooldown) while power plants and barracks crawl there; each failed placement in a
				// row widens that by 4 cells and after 3 any cell will do (rugged maps).
				if (pBuildingType->Refinery && !ownRefineryCells.empty() && pullGoal != CellStruct::Empty
					&& refineryReach != INT_MAX)
				{
					const CellStruct refCenter { static_cast<short>(candidate.X + w / 2), static_cast<short>(candidate.Y + h / 2) };
					const bool nearGoal = std::max(std::abs(refCenter.X - pullGoal.X), std::abs(refCenter.Y - pullGoal.Y)) <= refineryReach;

					// Any ore of this landmass within 8 cells will do too: a field whose heart is walled
					// by cliffs is still mined from its open edge.
					const bool nearAnyOre = nearGoal || std::any_of(nearbyOreCells.begin(), nearbyOreCells.end(),
						[&refCenter](const CellStruct& ore) { return std::max(std::abs(refCenter.X - ore.X), std::abs(refCenter.Y - ore.Y)) <= 8; });

					if (!nearAnyOre)
						continue;
				}

				if ((isResourceBld || isSteppingStoneExpander) && pullGoal != CellStruct::Empty)
				{
					// Expert 6, Slot 34 & AdvAI Stepping-Stone Crawler:
					// Chain Refineries, Silos, Ore Purifiers AND BaseNormal
					// stepping-stone Power Plants directly toward the nearest uncolonized
					// Ore/Gem patch (or toward the enemy base: offensive crawl).
					const int distToOre
						= std::abs(candidate.X - pullGoal.X) + std::abs(candidate.Y - pullGoal.Y);
					int orePull = std::clamp(52 + (crawlBias / 8), 32, 95);

					if (v2CrawlGoal != CellStruct::Empty && pullGoal == v2CrawlGoal)
						orePull = std::max(orePull, 85);

					spatialScore -= distToOre * orePull;

					// Next to its tree, never hugging it: the cells around a tree are where it grows
					// new ore.
					if (pullGoal == oreTreeCell && oreTreeCell != CellStruct::Empty
						&& std::max(std::abs(candidate.X - oreTreeCell.X), std::abs(candidate.Y - oreTreeCell.Y)) < 3)
					{
						spatialScore -= 600;
					}

					// Once two refineries stand, the next keeps 10 cells from the others (AdvAI
					// spacing on scattered ore): next to another one it only shares its ore.
					if (pBuildingType->Refinery && ownRefineryCells.size() >= 2)
					{
						int nearestRefinery = INT_MAX;

						for (auto const& rc : ownRefineryCells)
							nearestRefinery = std::min(nearestRefinery, static_cast<int>(std::max(std::abs(candidate.X - rc.X), std::abs(candidate.Y - rc.Y))));

						if (nearestRefinery < 10)
							spatialScore -= (10 - nearestRefinery) * 300;
					}

					int cover = 0;

					for (auto const& dc : ownCoverDefenses)
					{
						if (std::max(std::abs(candidate.X - dc.X), std::abs(candidate.Y - dc.Y)) <= 6)
							cover++;
					}

					for (auto const& [enemyCell, reach] : enemyStructureReach)
					{
						const int dE = std::max(std::abs(candidate.X - enemyCell.X), std::abs(candidate.Y - enemyCell.Y));

						if (cover >= 2)
						{
							// Under our towers: advance, only never hug an enemy structure.
							if (dE <= 5)
								spatialScore -= 2500;
							else if (dE <= reach)
								spatialScore -= 300;
						}
						else if (dE <= reach)
						{
							spatialScore -= 2500 + (reach - dE) * 150;
						}
					}

					if (v2CoastalCrawlActive && pBuildingType->Refinery && v2DirectiveAnchor != CellStruct::Empty)
						spatialScore -= (std::abs(candidate.X - v2DirectiveAnchor.X) + std::abs(candidate.Y - v2DirectiveAnchor.Y)) * 18;

					if (enableBaseCrawl && radius >= 2 && radius <= 12)
						spatialScore += 220 + std::clamp(crawlBias / 3, 0, 180);
				}
				else if (isCombatDefense)
				{
					// Tactical Battery Spacing: keep >= 3 cells between turrets to avoid single-shot
					// splash overlap while allowing tight 3..5 cell interlocking defense batteries at
					// frontlines, base entrances, and resource chokes!
					for (const CellStruct& dc : ownMatchingDefCells)
					{
						const int dCheb = std::max(std::abs(candidate.X - dc.X), std::abs(candidate.Y - dc.Y));
						if (dCheb < 3)
							spatialScore -= (3 - dCheb) * 320;
						else if (dCheb >= 3 && dCheb <= 6 && directionalAttackedBld != CellStruct::Empty)
							spatialScore += 140; // Interlocking crossfire battery bonus!
					}

					if (v2CrawlGoal != CellStruct::Empty)
					{
						const int distToV2Crawl = std::abs(candidate.X - v2CrawlGoal.X) + std::abs(candidate.Y - v2CrawlGoal.Y);
						spatialScore -= distToV2Crawl * 75;

						if (radius >= 2 && radius <= 12)
							spatialScore += 220;
					}
					else if (hasV2Directive && v2DirectiveAnchor != CellStruct::Empty)
					{
						const int distToDir = std::abs(candidate.X - v2DirectiveAnchor.X) + std::abs(candidate.Y - v2DirectiveAnchor.Y);
						spatialScore -= distToDir * 45;

						if (distToDir >= 2 && distToDir <= 14)
							spatialScore += 300;
					}
					// Priority 1: Directional Defense Placement along active attack
					// vector (B -> A)
					else if (directionalAttackedBld != CellStruct::Empty && directionalAttacker != CellStruct::Empty)
					{
						const double dxA = static_cast<double>(directionalAttacker.X - directionalAttackedBld.X);
						const double dyA = static_cast<double>(directionalAttacker.Y - directionalAttackedBld.Y);
						const double L2 = dxA * dxA + dyA * dyA;

						const int distToAttacked = std::abs(candidate.X - directionalAttackedBld.X)
							+ std::abs(candidate.Y - directionalAttackedBld.Y);

						if (L2 >= 9.0)
						{
							const double cx = static_cast<double>(candidate.X - directionalAttackedBld.X);
							const double cy = static_cast<double>(candidate.Y - directionalAttackedBld.Y);
							const double distPerp = std::abs(cx * dyA - cy * dxA) / std::sqrt(L2);
							const double dot = cx * dxA + cy * dyA;

							spatialScore -= static_cast<int>(distPerp * 45.0) + distToAttacked * 35;

							if (dot < 0.0)
								spatialScore -= 1200; // Behind the attacked building instead of

							// facing attacker
							else
								spatialScore += 350;
						}
						else
						{
							spatialScore -= distToAttacked * 45;
						}
					}
					else if (undefendedKeyAssetCell != CellStruct::Empty)
					{
						// Priority 2: Shield undefended ConYard, War Factory, Superweapon,
						// exposed Refinery, or Power Plant Cluster (3+ plants grouped)!
						const int distToAsset = std::abs(candidate.X - undefendedKeyAssetCell.X)
							+ std::abs(candidate.Y - undefendedKeyAssetCell.Y);

						spatialScore -= distToAsset * 42;

						if (distToAsset >= 3 && distToAsset <= (undefendedKeyAssetIsNaval ? 14 : 9))
							spatialScore += 280;

						// A gun that shoots up leans toward the side the enemy aircraft come from.
						const CellStruct leanCell = isPureAA && airSectorCell != CellStruct::Empty ? airSectorCell : enemyTargetCell;

						if (leanCell != CellStruct::Empty)
						{
							const int distToEnemy
								= std::abs(candidate.X - leanCell.X) + std::abs(candidate.Y - leanCell.Y);

							spatialScore -= distToEnemy * 16;
						}
					}
					else if (isGroundDefense && enemyTargetCell != CellStruct::Empty && routeDefenseSpot == CellStruct::Empty)
					{
						// Priority 3: Frontline perimeter facing the enemy, or the defense sector
						// (PickDefenseSector) when one was picked: every enemy and every side we were
						// hit from gets its share of towers, not only the main enemy's side.
						const CellStruct faceCell = defenseSectorCell != CellStruct::Empty ? defenseSectorCell : enemyTargetCell;
						const int distToEnemy
							= std::abs(candidate.X - faceCell.X) + std::abs(candidate.Y - faceCell.Y);

						const int enemyPull = std::clamp(38 + (turretCreepBias / 10), 20, 80);

						spatialScore -= distToEnemy * enemyPull;

						if (radius >= 6 && radius <= 15)
							spatialScore += 220 + std::clamp(turretCreepBias / 2, 0, 220);
					}
					else if (isPureAA)
					{
						// Spread AA defenses around mid-ring (radius 5..11) to cover both
						// ConYard/Tech/Power clusters and frontline, toward the side the enemy
						// aircraft come from (PickDefenseSector) when one is known.
						if (radius >= 5 && radius <= 11)
							spatialScore += 180;

						if (defenseSectorCell != CellStruct::Empty)
							spatialScore -= (std::abs(candidate.X - defenseSectorCell.X) + std::abs(candidate.Y - defenseSectorCell.Y)) * DefenseSectorAirPullPerCell;
					}

					// Route heat: cover the approaches the enemy really takes, above all the chosen spot.
					if (isGroundDefense && ownTowerRangeCells > 0)
						spatialScore += RouteDefenseCellShift(pHouse, candidate, ownTowerRangeCells, routeDefenseSpot);

					// A gun with a dead zone goes where a point-blank tower of ours covers it.
					if (isDeadZoneTower)
					{
						const bool covered = std::any_of(pointBlankTowerCells.begin(), pointBlankTowerCells.end(), [&](const CellStruct& tc)
							{ return std::max(std::abs(candidate.X - tc.X), std::abs(candidate.Y - tc.Y)) <= deadZoneCoverCells; });

						spatialScore += covered ? DeadZoneCoveredBonus : -DeadZoneAlonePenalty;
					}
				}
				else if (isSupportRadiusBld)
				{
					// Area-Support Dispersion (Gap Generator, Cloak Generator, Sensor
					// Array): Cover uncovered base buildings while keeping optimal
					// distance from existing support structures of the same network!
					for (const CellStruct& sc : existingSameSupportCells)
					{
						const int dSame = std::abs(candidate.X - sc.X) + std::abs(candidate.Y - sc.Y);

						if (dSame < targetSupportSeparation)
							spatialScore -= 4500;
					}

					if (coverSupport)
					{
						// AdvAI BuildSupport order: the uncovered key building nearest the construction
						// yard first, then the cell that covers the most uncovered key buildings, then the
						// cell nearest that building.
						double nearestCoreCovered = -1.0;
						double pivotDistance = 0.0;
						int coveredKeys = 0;
						int minDistUncovered = 9999;

						for (size_t i = 0; i < uncoveredKeyBldCells.size(); ++i)
						{
							const double distance = candidate.DistanceFrom(uncoveredKeyBldCells[i]);
							minDistUncovered = std::min(minDistUncovered, static_cast<int>(distance));

							if (distance > supportCoverage)
								continue;

							++coveredKeys;

							if (nearestCoreCovered < 0.0 || uncoveredKeyCoreDistance[i] < nearestCoreCovered)
							{
								nearestCoreCovered = uncoveredKeyCoreDistance[i];
								pivotDistance = distance;
							}
						}

						if (coveredKeys > 0)
							spatialScore += 3000 - static_cast<int>(nearestCoreCovered * 60) + coveredKeys * 250 - static_cast<int>(pivotDistance * 15);
						else
							spatialScore -= minDistUncovered * 40;
					}
					else if (!uncoveredKeyBldCells.empty())
					{
						int minDistUncovered = 9999;

						for (const CellStruct& uc : uncoveredKeyBldCells)
						{
							const int dU = std::abs(candidate.X - uc.X) + std::abs(candidate.Y - uc.Y);

							if (dU < minDistUncovered)
								minDistUncovered = dU;
						}

						spatialScore -= minDistUncovered * 40;
					}
				}
				else if (isRearProtected && (v2CrawlGoal == CellStruct::Empty || isPreciousBld) && enemyTargetCell != CellStruct::Empty)
				{
					// Expert 1: Tuck Power Plants, Tech Centers & Superweapons safely
					// into the rear perimeter away from enemy attacks
					const int distToEnemy
						= std::abs(candidate.X - enemyTargetCell.X) + std::abs(candidate.Y - enemyTargetCell.Y);

					spatialScore += distToEnemy * 18;
				}
				else if (isTunnelBld)
				{
					if (!isForwardTunnelMouth)
					{
						// 1st Tunnel Mouth (Home Entrance): Place near our home
						// Barracks/War Factory so newly produced infantry & vehicles
						// immediately enter the portal!
						if (homeFactoryCell != CellStruct::Empty)
						{
							const int distToFac
								= std::abs(candidate.X - homeFactoryCell.X) + std::abs(candidate.Y - homeFactoryCell.Y);

							spatialScore -= distToFac * 35;

							if (distToFac >= 4 && distToFac <= 9)
								spatialScore += 260;
						}
					}
					else
					{
						// 2nd+ Tunnel Mouth built directly from Construction Yard (Forward
						// Exit): Maximize separation from existing Tunnel Mouths and push
						// toward the enemy flank/outpost!
						int minDistToExistingTunnel = 9999;

						for (const CellStruct& tc : existingTunnelCells)
						{
							const int dT = std::abs(candidate.X - tc.X) + std::abs(candidate.Y - tc.Y);

							if (dT < minDistToExistingTunnel)
								minDistToExistingTunnel = dT;
						}

						if (minDistToExistingTunnel < 10)
							spatialScore -= 5000;
						else
							spatialScore += std::min(minDistToExistingTunnel, 45) * 45;

						if (enemyTargetCell != CellStruct::Empty)
						{
							const int distToEnemy
								= std::abs(candidate.X - enemyTargetCell.X) + std::abs(candidate.Y - enemyTargetCell.Y);

							spatialScore -= distToEnemy * 40;
						}
					}
				}
				else if (isFactoryOrBarracks && !placingCaptureBarracks
					&& (enemyTargetCell != CellStruct::Empty || nearestOreCell != CellStruct::Empty))
				{
					// Place War Factories & Barracks forward along the crawl chain
					// (stepping toward uncolonized Ore when expanding economy, or toward
					// Enemy frontline!)
					const bool stepFactoryToOre = !frontFactory && (nearestOreCell != CellStruct::Empty && bestOreDist > 10
						&& (pHouse->CountResourceDestinations < 3 || Unsorted::CurrentFrame > 2400));
					const CellStruct facGoal = (v2CrawlGoal != CellStruct::Empty)
						? v2CrawlGoal
						: (stepFactoryToOre
							? nearestOreCell
							: (enemyTargetCell != CellStruct::Empty ? enemyTargetCell : nearestOreCell));
					const int distToGoal = std::abs(candidate.X - facGoal.X) + std::abs(candidate.Y - facGoal.Y);
					int fwdPull = stepFactoryToOre ? std::clamp(38 + (crawlBias / 10), 24, 75)
												: std::clamp(22 + (crawlBias / 12), 12, 55);

					if (v2CrawlGoal != CellStruct::Empty)
						fwdPull = std::max(fwdPull, 75);

					spatialScore -= distToGoal * fwdPull;

					if ((enableBaseCrawl || v2CrawlGoal != CellStruct::Empty) && radius >= 2 && radius <= 12)
						spatialScore += 180;
				}
				else if (v2CrawlGoal != CellStruct::Empty && !pBuildingType->Refinery)
				{
					const int distToV2Crawl = std::abs(candidate.X - v2CrawlGoal.X) + std::abs(candidate.Y - v2CrawlGoal.Y);
					spatialScore -= distToV2Crawl * 80;

					if (radius >= 2 && radius <= 12)
						spatialScore += 240;
				}

				if (creepFrontGoal != CellStruct::Empty && isGroundDefense)
				{
					// Lane from the forward anchor to the enemy's heart (integer geometry, MP safe):
					// cells ahead of the anchor within ~2.5 cells of that axis stay free for the next
					// stone; flanks 3..7 cells off the axis are preferred, forward is better, and a
					// tower that already reaches enemy structures is worth more.
					const int side = laneSide(candidate, creepFrontGoal);

					if (side == 0)
						spatialScore -= 1800;
					else if (side == 1)
						spatialScore += 250;

					spatialScore -= (std::abs(candidate.X - creepFrontGoal.X) + std::abs(candidate.Y - creepFrontGoal.Y)) * 15;

					const int towerRange = (pWpn && pWpn->Range > 0) ? (pWpn->Range / 256) : 0;

					if (towerRange > 0)
					{
						int inRange = 0;

						for (auto const& ec : enemyBaseCells)
						{
							if (std::max(std::abs(candidate.X - ec.X), std::abs(candidate.Y - ec.Y)) <= towerRange)
								inRange++;
						}

						spatialScore += std::min(3, inRange) * 350;
					}
				}

				if (frontFactory)
				{
					int cover = 0;

					for (auto const& dc : ownCoverDefenses)
					{
						if (std::max(std::abs(candidate.X - dc.X), std::abs(candidate.Y - dc.Y)) <= 7)
							cover++;
					}

					spatialScore += std::min(3, cover) * 200;

					for (auto const& [enemyCell, reach] : enemyStructureReach)
					{
						const int dE = std::max(std::abs(candidate.X - enemyCell.X), std::abs(candidate.Y - enemyCell.Y));

						if (dE <= reach)
							spatialScore -= (cover >= 3 ? 600 : 2500) + (reach - dE) * 100;
					}

					if (laneSide(candidate, enemyTargetCell) == 0)
						spatialScore -= 1800;
				}

				if (isPreciousBld && !enemyBaseCells.empty())
				{
					int nearestEnemy = INT_MAX;

					for (auto const& ec : enemyBaseCells)
						nearestEnemy = std::min(nearestEnemy, std::max(std::abs(candidate.X - ec.X), std::abs(candidate.Y - ec.Y)));

					if (nearestEnemy < 22)
						spatialScore -= (22 - nearestEnemy) * 120;
				}

				for (auto const& anchor : swSpreadAnchors)
				{
					const int dCheb = std::max(std::abs(candidate.X - anchor.X), std::abs(candidate.Y - anchor.Y));

					if (dCheb < 6)
						spatialScore -= (6 - dCheb) * 350;
				}

				if (architectActive)
				{
					const CellStruct candMid { static_cast<short>(candidate.X + w / 2), static_cast<short>(candidate.Y + h / 2) };
					spatialScore -= architectLanePenalty;

					// Street grid: a block that lines up with its neighbours across a 1-cell street
					// (same edge line) keeps the roads straight instead of a maze of dead ends.
					if (!isCombatDefense && !isNavalBld)
					{
						int aligned = 0;

						// Only the footprints near the candidate (FootprintCacheIndex): a block across a
						// 1-cell street touches its reach, and the count stops at 4 in any order.
						auto const& footprints = GetBuildingFootprints();
						constexpr int Reach = FootprintCheckMarginCells;

						FootprintCacheIndex.ForEachNear(candidate.X - Reach, candidate.Y - Reach, candidate.X + w + Reach,
							candidate.Y + h + Reach, [&](int index)
						{
							auto const& fp = footprints[static_cast<size_t>(index)];

							if (aligned >= 4)
								return false;

							if (fp.IsDefense || (fp.Owner != pHouse && (!fp.Owner || !pHouse->IsAlliedWith(fp.Owner))))
								return true;

							const int gapX = std::max(fp.X - (candidate.X + w), candidate.X - (fp.X + fp.W));
							const int gapY = std::max(fp.Y - (candidate.Y + h), candidate.Y - (fp.Y + fp.H));

							if ((gapY == 1 && gapX < 0 && (fp.X == candidate.X || fp.X + fp.W == candidate.X + w))
								|| (gapX == 1 && gapY < 0 && (fp.Y == candidate.Y || fp.Y + fp.H == candidate.Y + h)))
							{
								aligned++;
							}

							return true;
						});

						spatialScore += aligned * 70;
					}

					// Power plants grouped behind the core, in its shadow from the threat side, and
					// never trailing far out of the base (a raid there blacks the base out).
					if (isPowerPlantBld && !isSteppingStoneExpander && (v2CrawlGoal == CellStruct::Empty || isPreciousBld) && !isCombatDefense)
					{
						if (architectThreatCell != CellStruct::Empty)
						{
							const int tx = architectThreatCell.X - center.X;
							const int ty = architectThreatCell.Y - center.Y;
							const int len2 = tx * tx + ty * ty;

							if (len2 >= 16)
							{
								const double len = std::sqrt(static_cast<double>(len2));
								const int vx = candMid.X - center.X;
								const int vy = candMid.Y - center.Y;
								const int behind = static_cast<int>(-(vx * tx + vy * ty) / len);
								const int lateral = static_cast<int>(std::abs(vx * ty - vy * tx) / len);

								spatialScore += std::clamp(behind, -8, 10) * 60 - std::max(0, lateral - 6) * 35;
							}
						}

						if (radius > 10)
							spatialScore -= (radius - 10) * 60;

						int nearestPlant = INT_MAX;

						for (auto const& pc : architectPowerCells)
							nearestPlant = std::min(nearestPlant, static_cast<int>(std::max(std::abs(candMid.X - pc.X), std::abs(candMid.Y - pc.Y))));

						if (nearestPlant != INT_MAX)
							spatialScore += nearestPlant <= 6 ? 250 : -std::min(nearestPlant - 6, 14) * 20;
					}

					// Defense ring: spaced beyond the enemy splash, covering refineries / ConYard /
					// factories, on the side of them that faces the threat.
					if (isCombatDefense)
					{
						for (auto const& dc : ownMatchingDefCells)
						{
							const int dCheb = std::max(std::abs(candidate.X - dc.X), std::abs(candidate.Y - dc.Y));

							if (dCheb < architectSplashSpacing)
								spatialScore -= (architectSplashSpacing - dCheb) * 380;
						}

						const int towerRange = (pWpn && pWpn->Range > 0) ? std::max(4, pWpn->Range / Unsorted::LeptonsPerCell) : 5;
						int covered = 0;
						int nearestAssetDist = INT_MAX;
						CellStruct nearestAsset = CellStruct::Empty;

						for (auto const& ac : architectCoverAssets)
						{
							const int dA = std::max(std::abs(candMid.X - ac.X), std::abs(candMid.Y - ac.Y));

							if (dA <= towerRange)
								covered++;

							if (dA < nearestAssetDist)
							{
								nearestAssetDist = dA;
								nearestAsset = ac;
							}
						}

						spatialScore += std::min(3, covered) * (isPureAA ? 150 : 220);

						if (!isPureAA && directionalAttackedBld == CellStruct::Empty && architectThreatCell != CellStruct::Empty
							&& nearestAsset != CellStruct::Empty)
						{
							const int dot = (candMid.X - nearestAsset.X) * (architectThreatCell.X - nearestAsset.X)
								+ (candMid.Y - nearestAsset.Y) * (architectThreatCell.Y - nearestAsset.Y);

							spatialScore += dot > 0 ? 300 : -350;
						}
					}

					// Superweapon dispersal: no two high-value buildings inside one strike.
					if (architectSwRadius > 0 && isHighValueBld)
					{
						const int keepApart = architectSwRadius + 1;

						for (auto const& hc : architectHighValueCells)
						{
							const int dx = candMid.X - hc.X;
							const int dy = candMid.Y - hc.Y;
							const int d2 = dx * dx + dy * dy;

							if (d2 < keepApart * keepApart)
								spatialScore -= (keepApart - static_cast<int>(std::sqrt(static_cast<double>(d2)))) * 450;
						}
					}

					if (architectRebuildCell != CellStruct::Empty && candidate == architectRebuildCell)
						spatialScore += 4000;
				}

				// Capture barracks: the nearer the tech, the shorter the engineer's walk.
				if (placingCaptureBarracks)
				{
					const CellStruct candMid { static_cast<short>(candidate.X + w / 2), static_cast<short>(candidate.Y + h / 2) };
					spatialScore -= static_cast<int>(candMid.DistanceFrom(captureSiteCell)) * CaptureBarracksPullPerCell;
				}

				// A war factory keeps its road out, and a new one needs its own (ClosesFactoryRoad): such a
				// cell is passed over, and taken last when the tight pass has no other. Asked only of a
				// cell about to become the best one, since the answer walks the ground.
				if (spatialScore > bestSpatialScore && !isNavalBld && ClosesFactoryRoad(pHouse, pBuildingType, candidate))
					spatialScore = relaxMarginPass == 0 ? bestSpatialScore : spatialScore - FactoryRoadClosedPenalty;

				if (spatialScore > bestSpatialScore)
				{
					bestSpatialScore = spatialScore;

					bestCandidate = candidate;
				}

				if (++validCandidatesChecked >= maxCandidatesToEvaluate)
					return rememberOffensiveStone(bestCandidate);
			}
		}
	}

	return rememberOffensiveStone(bestCandidate);
}

int NeuralAI::PlaceCompletedBuilding(BuildingClass* pFactory, BuildingClass* pBuilding, CellStruct& outCell)
{
	outCell = CellStruct::Empty;

	auto const pHouse = pFactory ? pFactory->Owner : (pBuilding ? pBuilding->Owner : nullptr);

	if (!pHouse || !pBuilding || !pBuilding->Type)
		return 0;

	auto const pBuildingType = pBuilding->Type;
	auto const pExt = HouseExt::Fetch(pHouse);
	const int w = pBuildingType->GetFoundationWidth();
	const int h = pBuildingType->GetFoundationHeight(false);

	// Step 1: Check active PendingClearanceCell reservation (waiting for sold
	// structure or scattered units to clear the footprint)
	if (GetMacroState(pHouse).PendingClearanceType != nullptr)
	{
		const bool coordsValid = GetMacroState(pHouse).PendingClearanceCell != CellStruct::Empty
			&& MapClass::Instance.CoordinatesLegal(GetMacroState(pHouse).PendingClearanceCell);

		const bool foundationMatches = (GetMacroState(pHouse).PendingClearanceType == pBuildingType)
			|| (GetMacroState(pHouse).PendingClearanceFoundationWidth == w
				&& GetMacroState(pHouse).PendingClearanceFoundationHeight == h
				&& GetMacroState(pHouse).PendingClearanceFoundation == pBuildingType->Foundation);

		if (!coordsValid || !foundationMatches)
		{
			GetMacroState(pHouse).ClearClearanceReservation();
		}
		else
		{
			GetMacroState(pHouse).PendingClearanceType = pBuildingType;

			if (Unsorted::CurrentFrame < GetMacroState(pHouse).NextClearanceCheckFrame)
				return 1; // Keep building waiting in Construction Yard!

			bool stillObstructed = false;

			for (int fy = 0; fy < h; ++fy)
			{
				for (int fx = 0; fx < w; ++fx)
				{
					const CellStruct fc { static_cast<short>(GetMacroState(pHouse).PendingClearanceCell.X + fx),
						static_cast<short>(GetMacroState(pHouse).PendingClearanceCell.Y + fy) };

					if (auto const pCell = MapClass::Instance.TryGetCellAt(fc))
					{
						if (pCell->GetBuilding() != nullptr)
							stillObstructed = true;

						if (pCell->GetUnit(false) || pCell->GetInfantry(false))
						{
							if (pCell->OverlayTypeIndex >= 0 && pCell->WallOwnerIndex == pHouse->ArrayIndex)
							{
								if (auto const pOv = OverlayTypeClass::Array.GetItem(pCell->OverlayTypeIndex))
								{
									if (pOv->Wall)
									{
										CellStruct wallCell = fc;
										pHouse->SellWall(wallCell, true);
									}
								}
							}

							pCell->ScatterContent(CellClass::Cell2Coord(fc), true, true, false);

							stillObstructed = true;
						}
					}
				}
			}

			if (!stillObstructed)
			{
				bool canExistNow = true;

				for (int fy = 0; fy < h && canExistNow; ++fy)
				{
					for (int fx = 0; fx < w; ++fx)
					{
						const CellStruct fc { static_cast<short>(GetMacroState(pHouse).PendingClearanceCell.X + fx),
							static_cast<short>(GetMacroState(pHouse).PendingClearanceCell.Y + fy) };

						auto const pCell = MapClass::Instance.TryGetCellAt(fc);

						if (!pCell || !pCell->CanThisExistHere(pBuildingType->SpeedType, pBuildingType, pHouse))
						{
							canExistNow = false;

							break;
						}
					}
				}

				if (canExistNow)
				{
					outCell = GetMacroState(pHouse).PendingClearanceCell;

					Debug::Log("[NeuralAI] House %d placed %s at cleared reservation "
							"cell (%d,%d).\n",
						pHouse->ArrayIndex, pBuildingType->ID, outCell.X, outCell.Y);

					GetMacroState(pHouse).ClearClearanceReservation();
					// TEMP diagnostic (NeuralAI.BeachheadLog.inl).
					LogBeachheadPlacement(pHouse, pBuildingType, outCell);

					return 2;
				}
			}

			GetMacroState(pHouse).ClearanceAttempts++;

			if (GetMacroState(pHouse).ClearanceAttempts < 6)
			{
				GetMacroState(pHouse).NextClearanceCheckFrame = Unsorted::CurrentFrame + 45;

				return 1; // Keep waiting in Construction Yard!
			}

			GetMacroState(pHouse).ClearClearanceReservation();

			GetMacroState(pHouse).LastClearanceFailedFrame = Unsorted::CurrentFrame;
		}
	}

	// AdvAI Harvester Recovery via Refinery Sell-and-Replace (Variant A) or
	// Temporary Placement (Variant B): Selling an existing static Refinery
	// (especially one on an island that lost its Harvester, or a damaged/idle
	// Refinery) and placing the newly built Refinery in its exact footprint
	// spawns a FreeUnit Harvester immediately while recovering 50% cash and
	// keeping the War Factory vehicle queue 100% dedicated to combat units!
	const bool isStaticRefineryWithFreeHarv = (pBuildingType->Refinery || pBuildingType->ResourceDestination)
		&& !pBuildingType->ResourceGatherer && pBuildingType->Enslaves == nullptr
		&& pBuildingType->UndeploysInto == nullptr && pBuildingType->FreeUnit != nullptr
		&& (pBuildingType->FreeUnit->Harvester || pBuildingType->FreeUnit->ResourceGatherer);

	auto tryReplaceExistingRefineryForHarvester = [&]() -> bool
	{
		if (!isStaticRefineryWithFreeHarv)
			return false;

		const int adj = std::max(1, pBuildingType->Adjacent);
		const int targetZone = GetMacroState(pHouse).TargetRecoveryRefineryZone;
		std::vector<BuildingClass*> zeroHarvZoneCandidates;
		std::vector<BuildingClass*> damagedIdleCandidates;
		std::vector<BuildingClass*> idleCandidates;
		std::vector<BuildingClass*> fallbackCandidates;

		for (auto const pOldRef : pHouse->Buildings)
		{
			if (!pOldRef || !pOldRef->IsAlive || pOldRef->InLimbo || pOldRef == pBuilding || !pOldRef->Type)
				continue;

			if ((!pOldRef->Type->Refinery && !pOldRef->Type->ResourceDestination) || pOldRef->Type->ResourceGatherer
				|| pOldRef->Type->Enslaves != nullptr || pOldRef->Type->UndeploysInto != nullptr)
			{
				continue;
			}

			if (pOldRef->CurrentMission == Mission::Construction || pOldRef->QueuedMission == Mission::Construction
				|| pOldRef->CurrentMission == Mission::Selling || pOldRef->QueuedMission == Mission::Selling)
			{
				continue;
			}

			if (pOldRef->Type->GetFoundationWidth() != w || pOldRef->Type->GetFoundationHeight(false) != h
				|| pOldRef->Type->Foundation != pBuildingType->Foundation)
			{
				continue;
			}

			const CellStruct oldCell = pOldRef->GetMapCoords();
			bool hasAdjacentAnchor = false;
			for (auto const pOther : pHouse->Buildings)
			{
				if (!pOther || !pOther->IsAlive || pOther->InLimbo || pOther == pOldRef || pOther == pBuilding
					|| !pOther->Type)
				{
					continue;
				}

				if ((!pOther->Type->BaseNormal && !pOther->Type->ConstructionYard
						&& !BuildingTypeExt::IsAIBaseNormal(pOther->Type))
					|| pOther->CurrentMission == Mission::Selling || pOther->QueuedMission == Mission::Selling)
				{
					continue;
				}

				const CellStruct otherCell = pOther->GetMapCoords();
				const int otherW = pOther->Type->GetFoundationWidth();
				const int otherH = pOther->Type->GetFoundationHeight(false);
				const int gapX = std::max(0,
					std::max(static_cast<int>(oldCell.X) - (static_cast<int>(otherCell.X) + otherW - 1),
						static_cast<int>(otherCell.X) - (static_cast<int>(oldCell.X) + w - 1)));
				const int gapY = std::max(0,
					std::max(static_cast<int>(oldCell.Y) - (static_cast<int>(otherCell.Y) + otherH - 1),
						static_cast<int>(otherCell.Y) - (static_cast<int>(oldCell.Y) + h - 1)));
				if (std::max(gapX, gapY) <= adj)
				{
					hasAdjacentAnchor = true;
					break;
				}
			}

			if (!hasAdjacentAnchor)
				continue;

			const int oldZone = MapClass::Instance.GetMovementZoneType(oldCell, MovementZone::Normal, pOldRef->OnBridge);
			int harvsInOldZone = 0;
			if (oldZone >= 0)
			{
				for (auto const pHU : UnitClass::Array)
				{
					if (pHU && pHU->Owner == pHouse && !pHU->InLimbo && pHU->IsAlive && pHU->Type
						&& (pHU->Type->Harvester || pHU->Type->ResourceGatherer)
						&& ObjectZone(pHU, MovementZone::Normal)
							== oldZone)
					{
						harvsInOldZone++;
					}
				}
			}

			if ((targetZone >= 0 && oldZone == targetZone) || (oldZone >= 0 && harvsInOldZone == 0))
				zeroHarvZoneCandidates.push_back(pOldRef);

			fallbackCandidates.push_back(pOldRef);
			if (!pOldRef->HasAnyLink())
			{
				idleCandidates.push_back(pOldRef);
				if (pOldRef->Health < pOldRef->Type->Strength)
					damagedIdleCandidates.push_back(pOldRef);
			}
		}

		const auto& pool = !zeroHarvZoneCandidates.empty()
			? zeroHarvZoneCandidates
			: (!damagedIdleCandidates.empty() ? damagedIdleCandidates
											: (!idleCandidates.empty() ? idleCandidates : fallbackCandidates));
		if (pool.empty())
			return false;

		const int randIdx = ScenarioClass::Instance->Random.RandomRanged(0, static_cast<int>(pool.size()) - 1);
		BuildingClass* pChosenOldRef = pool[randIdx];
		const CellStruct replaceCell = pChosenOldRef->GetMapCoords();

		Debug::Log("[NeuralAI] HarvesterRecovery: House %d selling existing refinery %s "
				"at (%d,%d) to place new refinery %s in its exact spot.\n",
			pHouse->ArrayIndex, pChosenOldRef->Type->ID, replaceCell.X, replaceCell.Y, pBuildingType->ID);

		pChosenOldRef->Sell(1);
		for (int fy = 0; fy < h; ++fy)
		{
			for (int fx = 0; fx < w; ++fx)
			{
				const CellStruct fc { static_cast<short>(replaceCell.X + fx), static_cast<short>(replaceCell.Y + fy) };
				if (auto const pCell = MapClass::Instance.TryGetCellAt(fc))
				{
					if (pCell->OverlayTypeIndex >= 0 && pCell->WallOwnerIndex == pHouse->ArrayIndex)
					{
						if (auto const pOv = OverlayTypeClass::Array.GetItem(pCell->OverlayTypeIndex))
						{
							if (pOv->Wall)
							{
								CellStruct wallCell = fc;
								pHouse->SellWall(wallCell, true);
							}
						}
					}

					pCell->ScatterContent(CellClass::Cell2Coord(fc), true, true, false);
				}
			}
		}

		auto& st = GetMacroState(pHouse);
		st.PendingClearanceCell = replaceCell;
		st.PendingClearanceType = pBuildingType;
		st.PendingClearanceFoundationWidth = w;
		st.PendingClearanceFoundationHeight = h;
		st.PendingClearanceFoundation = pBuildingType->Foundation;
		st.ClearanceAttempts = 0;
		st.NextClearanceCheckFrame = Unsorted::CurrentFrame + 60;
		st.IsBuildingRecoveryRefinery = false;
		st.TargetRecoveryRefineryZone = -1;
		st.NextHarvesterRecoveryFrame = Unsorted::CurrentFrame + 1800;
		st.LastHarvesterRecoveryFrame = Unsorted::CurrentFrame;
		return true;
	};

	if (GetMacroState(pHouse).IsBuildingRecoveryRefinery && isStaticRefineryWithFreeHarv
		&& (GetMacroState(pHouse).TargetRecoveryRefineryZone >= 0
			|| ScenarioClass::Instance->Random.RandomRanged(0, 99) < 65))
	{
		if (tryReplaceExistingRefineryForHarvester())
		{
			return 1; // Keep building waiting in ConYard while old refinery finishes
					// selling!
		}
	}

	// Step 2: Normal Spatial Tetris placement search. The fallback searches below read back the margin
	// checks of the searches before them (MarginMemo): nothing between them moves a building or
	// changes the map.
	MarginMemoScope marginMemo;
	const bool useV2Place = NeuralAIv2::UseV2Commander(pHouse);
	CellStruct v2DirAnchor = CellStruct::Empty;
	int v2DirZone = -1;
	uint8_t v2DirKind = 0u;
	const bool wantedByV2Directive = useV2Place
		&& NeuralAIv2::QueryZoneBuildDirective(pHouse, pBuildingType, v2DirAnchor, v2DirZone, v2DirKind);
	const bool wantedByIslandHold = !useV2Place && IslandHoldWants(pHouse, pBuildingType);
	const bool wantedByCaptureSite = CaptureBarracksWants(pHouse, pBuildingType)
		&& (useV2Place
			|| GetMacroState(pHouse).AllySiteUntilFrame <= Unsorted::CurrentFrame
			|| GetMacroState(pHouse).AllySiteBuildType != pBuildingType->ArrayIndex);
	CellStruct bestCell = NeuralAI::FindSpatialTetrisBuildCell(pHouse, pBuildingType);

	if (wantedByV2Directive)
	{
		if (bestCell == CellStruct::Empty)
		{
			NeuralAIv2::NoteZoneBuildDirectiveNoRoom(pHouse, pBuildingType);
			bestCell = NeuralAI::FindSpatialTetrisBuildCell(pHouse, pBuildingType);
		}
		else
		{
			NeuralAIv2::NoteZoneBuildDirectivePlaced(pHouse, pBuildingType, bestCell);
		}
	}

	// A building an ally site plan wanted found no room there: it goes home (the failure code below
	// would count it against the home crawl and may sell buildings to clear space) and the plan
	// ends (AllySiteFailedFrame).
	if (!useV2Place)
	{
		auto& siteSt = GetMacroState(pHouse);
		const bool wantedAtSite = siteSt.AllySiteUntilFrame > Unsorted::CurrentFrame
			&& siteSt.AllySiteBuildType == pBuildingType->ArrayIndex;

		if (wantedAtSite && bestCell == CellStruct::Empty)
		{
			siteSt.AllySiteFailedFrame = Unsorted::CurrentFrame;
			siteSt.AllySiteUntilFrame = -1;
			bestCell = NeuralAI::FindSpatialTetrisBuildCell(pHouse, pBuildingType);
		}
		else if (wantedAtSite)
		{
			CountDecision(NeuralDecision::AllySiteBuilding, pHouse->ArrayIndex);
		}
	}

	// A defense the Island Hold yard lacks found no cell the plan counts: it goes where any other
	// tower would (the failure code below may sell buildings to clear space) and the plan asks for
	// nothing until IslandHoldNoRoomUntilFrame, so the house does not keep making towers for a yard
	// that cannot take them.
	if (wantedByIslandHold)
	{
		auto& holdSt = GetMacroState(pHouse);

		if (bestCell == CellStruct::Empty)
		{
			holdSt.IslandHoldNoRoomUntilFrame = Unsorted::CurrentFrame + IslandHoldNoRoomFrames;
			bestCell = NeuralAI::FindSpatialTetrisBuildCell(pHouse, pBuildingType);
		}
	}

	// A barracks a capture site wanted: the site learns where it went. With no cell on the site's land
	// it goes where any other barracks would, and that land asks for none for a while
	// (CaptureBarracksNoRoomFrames).
	if (wantedByCaptureSite)
	{
		NoteCaptureBarracksPlacement(pHouse, pBuildingType, bestCell);

		if (bestCell == CellStruct::Empty)
			bestCell = NeuralAI::FindSpatialTetrisBuildCell(pHouse, pBuildingType);
	}

	marginMemo.End();

	// Placed next to an ally building: a defense for an ally under attack, or our crawl using ally
	// space for our expansion.
	if (bestCell != CellStruct::Empty && pBuildingType->IsBaseDefense
		&& GetMacroState(pHouse).AllyDefenseUntilFrame > Unsorted::CurrentFrame
		&& bestCell.DistanceFrom(GetMacroState(pHouse).AllyDefenseCell) <= 14.0)
	{
		CountDecision(NeuralDecision::AllyDefense, pHouse->ArrayIndex);
	}
	else if (bestCell != CellStruct::Empty && GameModeOptionsClass::Instance.BuildOffAlly)
	{
		const int bw = pBuildingType->GetFoundationWidth();
		const int bh = pBuildingType->GetFoundationHeight(false);

		for (auto const pAllyBld : BuildingClass::Array)
		{
			if (pAllyBld && pAllyBld->IsAlive && !pAllyBld->InLimbo && pAllyBld->Type && pAllyBld->Owner
				&& pAllyBld->Owner != pHouse && pHouse->IsAlliedWith(pAllyBld->Owner)
				&& pAllyBld->GetMapCoords().DistanceFrom(bestCell) <= static_cast<double>(std::max(bw, bh) + 4)
				&& GetMacroState(pHouse).AllySiteBuildType != pBuildingType->ArrayIndex)
			{
				CountDecision(NeuralDecision::AllyCrawlAnchor, pHouse->ArrayIndex);
				break;
			}
		}
	}

	if (bestCell != CellStruct::Empty)
	{
		auto& st = GetMacroState(pHouse);
		st.ConsecutivePlacementFailures = 0;
		st.BuildingPlacementCooldownUntilFrame.erase(pBuildingType->ArrayIndex);

		// The frame of the last refinery placed (the new field refinery slot, RefineryNewFieldFrames)
		// and, TEMP diagnostic (expansion refineries, 2026-11-18, user: maybe it does not know where
		// to put and spread them), where it went: its land against the home spawn's, the nearest yard
		// of ours, and the ore around it.
		if (pBuildingType->Refinery && !pBuildingType->ResourceGatherer)
		{
			st.LastRefineryPlacedFrame = Unsorted::CurrentFrame;

			// The field the new field slot was opened for: a refinery placed away from it leaves it a
			// missed field, which opens no slot again for a while (production, MissedNewFields). Only
			// while that slot is open (seen within RefinerySlotAimFrames): a cell left over from a slot
			// that closed is no field this refinery was built for.
			const CellStruct slotCell = st.NewFieldSlotCell;
			const int slotReach = st.NewFieldSlotReach;
			const int slotSeen = Unsorted::CurrentFrame - st.NewFieldSlotFrame;
			const bool slotOpen = slotCell != CellStruct::Empty && slotSeen >= 0 && slotSeen <= RefinerySlotAimFrames;
			bool slotMissed = false;

			if (slotCell != CellStruct::Empty)
			{
				slotMissed = slotOpen && std::max(std::abs(bestCell.X - slotCell.X), std::abs(bestCell.Y - slotCell.Y)) > st.NewFieldSlotReach;

				if (slotMissed)
				{
					if (st.MissedNewFields.size() >= 8)
						st.MissedNewFields.erase(st.MissedNewFields.begin());

					st.MissedNewFields.emplace_back(slotCell, Unsorted::CurrentFrame);
				}

				st.NewFieldSlotCell = CellStruct::Empty;
				st.NewFieldSlotReach = 0;
			}

			const int cellZone = MapClass::Instance.GetMovementZoneType(bestCell, MovementZone::Normal, false);
			const int homeZone = pHouse->BaseSpawnCell != CellStruct::Empty
				? MapClass::Instance.GetMovementZoneType(pHouse->BaseSpawnCell, MovementZone::Normal, false) : -1;
			CellStruct yardCell = CellStruct::Empty;

			for (auto const pYard : pHouse->ConYards)
			{
				if (pYard && pYard->IsAlive && !pYard->InLimbo
					&& (yardCell == CellStruct::Empty || pYard->GetMapCoords().DistanceFrom(bestCell) < yardCell.DistanceFrom(bestCell)))
				{
					yardCell = pYard->GetMapCoords();
				}
			}

			int oreCells = 0;

			for (int dy = -8; dy <= 8; ++dy)
			{
				for (int dx = -8; dx <= 8; ++dx)
				{
					auto const pOreCell = MapClass::Instance.TryGetCellAt(CellStruct { static_cast<short>(bestCell.X + dx), static_cast<short>(bestCell.Y + dy) });

					if (pOreCell && pOreCell->GetContainedTiberiumValue() > 0)
						oreCells++;
				}
			}

			int refineries = 0;

			for (auto const pOwnB : pHouse->Buildings)
			{
				if (pOwnB && pOwnB->IsAlive && !pOwnB->InLimbo && pOwnB->Type && pOwnB->Type->Refinery && !pOwnB->Type->ResourceGatherer)
					refineries++;
			}

			const CellStruct hubCell = st.RefineryHubCell;

			Debug::Log("[NeuralAI] House %d refinery DIAG: %s placed at (%d,%d) zone %d (home zone %d), nearest yard (%d,%d) %d cells away, "
				"%d ore cells within 8, %d refineries before, for yard hub (%d,%d) %d cells away, slot field (%d,%d) missed %d aimed %d, frame %d.\n",
				pHouse->ArrayIndex, pBuildingType->ID, bestCell.X, bestCell.Y, cellZone, homeZone, yardCell.X, yardCell.Y,
				yardCell != CellStruct::Empty ? static_cast<int>(yardCell.DistanceFrom(bestCell)) : -1, oreCells, refineries, hubCell.X,
				hubCell.Y, hubCell != CellStruct::Empty ? static_cast<int>(hubCell.DistanceFrom(bestCell)) : -1, slotCell.X, slotCell.Y,
				slotMissed ? 1 : 0, st.RefinerySlotAimed ? 1 : 0, Unsorted::CurrentFrame);

			// TEMP diagnostic (user approved, 2026-11-19): the slot this refinery was judged against or
			// not, and why its search was or was not aimed at the slot field (the crawl DIAG below covers
			// every building).
			if (slotCell != CellStruct::Empty)
			{
				const int why = std::clamp(st.RefinerySlotAimWhy, 0, static_cast<int>(sizeof(NeuralSlotAimWhyNames) / sizeof(NeuralSlotAimWhyNames[0])) - 1);
				Debug::Log("[NeuralAI] House %d refinery slot DIAG: slot field (%d,%d) reach %d seen %d frames ago, open %d, judged missed %d, "
					"%d cells from it, aim: %s, reach failures %d, frame %d.\n",
					pHouse->ArrayIndex, slotCell.X, slotCell.Y, slotReach, slotSeen, slotOpen ? 1 : 0, slotMissed ? 1 : 0,
					std::max(std::abs(bestCell.X - slotCell.X), std::abs(bestCell.Y - slotCell.Y)), NeuralSlotAimWhyNames[why],
					st.RefineryReachFailures, Unsorted::CurrentFrame);
			}
		}

		// TEMP diagnostic (crawl DIAG, user approved 2026-11-19: why the base crawl does not close the
		// gap to free ore 10 to 20 cells away): a building whose search crawled toward free ore, the
		// anchor it started from and how much closer to the field it stands.
		if (st.CrawlSearchType == pBuildingType->ArrayIndex && st.CrawlSearchFrame == Unsorted::CurrentFrame
			&& st.CrawlGoalCell != CellStruct::Empty)
		{
			static constexpr const char* crawlKindNames[] = { "other", "stone", "refinery", "factory" };
			const CellStruct goal = st.CrawlGoalCell;
			const int before = st.CrawlAnchorCell != CellStruct::Empty
				? std::max(std::abs(st.CrawlAnchorCell.X - goal.X), std::abs(st.CrawlAnchorCell.Y - goal.Y))
				: -1;
			const int after = std::max(std::abs(bestCell.X - goal.X), std::abs(bestCell.Y - goal.Y));
			Debug::Log("[NeuralAI] House %d crawl DIAG (placement): %s placed at (%d,%d) as %s toward free ore (%d,%d): from anchor (%d,%d)%s "
				"%d cells away to %d, frame %d.\n",
				pHouse->ArrayIndex, pBuildingType->ID, bestCell.X, bestCell.Y, crawlKindNames[std::clamp(st.CrawlKind, 0, 3)], goal.X, goal.Y,
				st.CrawlAnchorCell.X, st.CrawlAnchorCell.Y, st.CrawlFromAlly ? " of an ally" : "", before, after, Unsorted::CurrentFrame);
			st.LastCrawlFrame = Unsorted::CurrentFrame;
			st.LastCrawlType = pBuildingType->ArrayIndex;
			st.LastCrawlBefore = before;
			st.LastCrawlAfter = after;
			st.CrawlSearchType = -1;
		}

		// Island Hold: the pick stored while this building was under construction is not the
		// yard's (its defense never displaces a building in progress), and the yard would start it
		// before the next evaluation. It waits for that evaluation, which counts what the island
		// yard lacks with this building in place.
		if (st.IslandHoldUntilFrame > Unsorted::CurrentFrame)
			pExt->NeuralAI_NextBuildingTarget = -1;

		// Never carry a stale building pick across placement if placing pBuildingType just invalidated
		// it (e.g. Prerequisite.Negative mutual exclusion such as TSNATECH vs TSNATECHLAB, or BuildLimit).
		if (pExt->NeuralAI_NextBuildingTarget >= 0
			&& pExt->NeuralAI_NextBuildingTarget < BuildingTypeClass::Array.Count)
		{
			auto const pQueuedNext = BuildingTypeClass::Array.GetItem(pExt->NeuralAI_NextBuildingTarget);

			if (!pQueuedNext || !CanBuildUnderHumanRules(pHouse, pQueuedNext))
			{
				pExt->NeuralAI_NextBuildingTarget = -1;
				pHouse->ProducingBuildingTypeIndex = -1;
			}
		}

		if (pBuildingType->Refinery)
		{
			if (st.RefineryReachFailures > 0)
				st.RelaxedReachRefineries.push_back(pBuilding->UniqueID);

			st.RefineryReachFailures = std::max(0, st.RefineryReachFailures - 1);
		}

		if (pBuildingType->IsBaseDefense)
		{
			RecordDefensePlaced(pHouse, pBuildingType);

			bool defAntiInf = false;
			bool defAntiArmor = false;
			bool defAntiAir = false;
			bool defPureAA = false;
			bool defUnarmedBunker = false;
			GetDefenseCapabilities(pBuildingType, defAntiInf, defAntiArmor, defAntiAir, defPureAA, defUnarmedBunker);

			// A ground tower in range of a hot enemy approach (route heat telemetry).
			if (const int routeRange = GroundRangeOf(pBuildingType) / Unsorted::LeptonsPerCell; routeRange > 0)
			{
				CellStruct coveredSpot = CellStruct::Empty;

				if (FindRouteSpotCovered(pHouse, bestCell, routeRange, coveredSpot))
				{
					CountDecision(NeuralDecision::RouteTowerPlaced, pHouse->ArrayIndex);
					RecordRouteTowerPlaced(pHouse, bestCell, coveredSpot);
					Debug::Log("[NeuralAI] House %d route tower: %s at (%d,%d) covers (%d,%d)\n", pHouse->ArrayIndex, pBuildingType->ID,
						bestCell.X, bestCell.Y, coveredSpot.X, coveredSpot.Y);
				}
			}

			if (!defPureAA && st.FrontlineThreatNeedsDefenses > 0
				&& Unsorted::CurrentFrame <= st.FrontlineThreatActiveFrames)
			{
				st.FrontlineThreatNeedsDefenses--;
				if (st.FrontlineThreatNeedsDefenses <= 0)
				{
					st.FrontlineThreatNeedsDefenses = 0;
					st.FrontlineThreatCoords = CellStruct::Empty;
					st.FrontlineThreatBuildingCoords = CellStruct::Empty;
				}
			}
			else if (!st.AttackedBuildingsLIFO.empty())
			{
				bool poppedMatched = false;
				for (int i = static_cast<int>(st.AttackedBuildingsLIFO.size()) - 1; i >= 0; --i)
				{
					const auto& rec = st.AttackedBuildingsLIFO[i];
					if ((rec.Threat == NeuralThreatCategory::Air && defAntiAir)
						|| (rec.Threat == NeuralThreatCategory::Vehicle && defAntiArmor)
						|| (rec.Threat == NeuralThreatCategory::Infantry && defAntiInf))
					{
						st.AttackedBuildingsLIFO.erase(st.AttackedBuildingsLIFO.begin() + i);
						poppedMatched = true;
						break;
					}
				}

				if (!poppedMatched)
					st.AttackedBuildingsLIFO.pop_back();
			}
		}
		else
		{
			// AdvAI Local Frontline Threat Detection on Building Placement (Building_Body_AdvAI.cpp:525-605):
			// If we just placed a non-defense building within 8.0 cells of an armed enemy building or unit,
			// immediately flag FrontlineThreatNeedsDefenses = 2 so the ConYard builds defenses facing it!
			double nearestThreatDistSq = 324.0; // Within 18.0 cells of ANY enemy building or unit!
			CellStruct nearestThreatCoords = CellStruct::Empty;

			for (auto const pEB : BuildingClass::Array)
			{
				if (!pEB || pEB->InLimbo || !pEB->IsAlive || !pEB->Owner || !pEB->Type || pEB->Type->Insignificant
					|| pEB->Type->InvisibleInGame || pEB->Owner == pHouse || pHouse->IsAlliedWith(pEB->Owner) || !IsEnemyBuildingKnown(pHouse, pEB)
					|| pEB->Owner->IsNeutral())
				{
					continue;
				}

				const CellStruct ec = pEB->GetMapCoords();
				const double dx = static_cast<double>(bestCell.X - ec.X);
				const double dy = static_cast<double>(bestCell.Y - ec.Y);
				const double dSq = dx * dx + dy * dy;
				if (dSq <= nearestThreatDistSq)
				{
					nearestThreatDistSq = dSq;
					nearestThreatCoords = ec;
				}
			}

			for (auto const pTechno : TechnoClass::Array)
			{
				if (!pTechno || pTechno->InLimbo || !pTechno->IsAlive || !pTechno->Owner || pTechno->Owner == pHouse
					|| pHouse->IsAlliedWith(pTechno->Owner) || !IsCellVisibleToAI(pHouse, pTechno->GetCell()) || pTechno->Owner->IsNeutral()
					|| pTechno->WhatAmI() == AbstractType::Building)
				{
					continue;
				}

				// Flying units ask for anti-air, not for the ground towers this flag builds.
				if (pTechno->WhatAmI() == AbstractType::Aircraft || pTechno->GetTechnoType()->JumpJet || pTechno->IsInAir())
					continue;

				const CellStruct tc = pTechno->GetMapCoords();
				const double dx = static_cast<double>(bestCell.X - tc.X);
				const double dy = static_cast<double>(bestCell.Y - tc.Y);
				const double dSq = dx * dx + dy * dy;
				if (dSq <= nearestThreatDistSq)
				{
					nearestThreatDistSq = dSq;
					nearestThreatCoords = tc;
				}
			}

			if (nearestThreatCoords != CellStruct::Empty)
			{
				st.FrontlineThreatCoords = nearestThreatCoords;
				st.FrontlineThreatBuildingCoords = bestCell;
				st.FrontlineThreatActiveFrames = Unsorted::CurrentFrame + 1800;
				st.FrontlineThreatNeedsDefenses = 3;
			}

			// AdvAI Cluster Congestion Avoidance: if >= 3 owned buildings touch this newly placed
			// footprint within 1 cell, record a short-term UnsafePlacementZone so subsequent buildings
			// spread out along streets instead of creating a deadlocked cluster!
			int touchingOwnedCount = 0;
			for (auto const pOwnB : pHouse->Buildings)
			{
				if (!pOwnB || pOwnB->InLimbo || !pOwnB->IsAlive || pOwnB == pBuilding || !pOwnB->Type)
					continue;

				const CellStruct oc = pOwnB->GetMapCoords();
				const int oW = pOwnB->Type->GetFoundationWidth();
				const int oH = pOwnB->Type->GetFoundationHeight(false);
				const int gapX = std::max(0,
					std::max(static_cast<int>(bestCell.X) - (static_cast<int>(oc.X) + oW - 1),
						static_cast<int>(oc.X) - (static_cast<int>(bestCell.X) + w - 1)));
				const int gapY = std::max(0,
					std::max(static_cast<int>(bestCell.Y) - (static_cast<int>(oc.Y) + oH - 1),
						static_cast<int>(oc.Y) - (static_cast<int>(bestCell.Y) + h - 1)));
				if (std::max(gapX, gapY) <= 1)
					touchingOwnedCount++;
			}

			if (touchingOwnedCount >= 3)
				RecordUnsafePlacementZone(pHouse, bestCell, 900);
		}

		if (st.IsBuildingRecoveryRefinery && isStaticRefineryWithFreeHarv)
		{
			st.TemporaryRecoveryRefineryPlacedFrame[pBuilding->UniqueID] = Unsorted::CurrentFrame;
			st.TemporaryRecoveryRefineryGatherers[pBuilding->UniqueID] = CountOwnGatherers(pHouse);
			st.IsBuildingRecoveryRefinery = false;
			st.TargetRecoveryRefineryZone = -1;
			st.NextHarvesterRecoveryFrame = Unsorted::CurrentFrame + 1800;
			st.LastHarvesterRecoveryFrame = Unsorted::CurrentFrame;
			Debug::Log("[NeuralAI] HarvesterRecovery: House %d placed temporary recovery "
					"refinery %s at (%d,%d). Will sell once FreeUnit harvester spawns.\n",
				pHouse->ArrayIndex, pBuildingType->ID, bestCell.X, bestCell.Y);
		}

		outCell = bestCell;
		// TEMP diagnostic (NeuralAI.BeachheadLog.inl).
		LogBeachheadPlacement(pHouse, pBuildingType, outCell);

		return 2;
	}

	// No cell for a refinery: count it for the widening reach (FindSpatialTetrisBuildCell) before
	// anything else, or a map too rugged for the 10-cell reach never widens it.
	if (pBuildingType->Refinery)
		GetMacroState(pHouse).RefineryReachFailures++;

	// Harvester recovery with no free cell: sell an existing refinery and place the new one in its
	// exact spot. Only for a real recovery: as a fallback for any refinery that found no cell it
	// sold and rebuilt the same refinery forever (one free harvester per round, the ConYard never
	// free for anything else: Polar Oblong).
	if (isStaticRefineryWithFreeHarv && GetMacroState(pHouse).IsBuildingRecoveryRefinery
		&& tryReplaceExistingRefineryForHarvester())
	{
		return 1;
	}

	// Step 3: Surgical Space Clearance & Obsolete Structure Replacement when the
	// base is congested and no free cell exists!
	// A further coverage support building exists only to cover a key building (FindSpatialTetrisBuildCell
	// gives it no other cell): with none in reach it is not placed and nothing is sold for it.
	bool supportCopyFoundNoCover = false;

	if (IsCoverageSupport(pBuildingType))
	{
		std::vector<CellStruct> networkCells;
		std::vector<CellStruct> uncoveredKeyCells;
		GatherSupportCoverage(pHouse, pBuildingType, networkCells, uncoveredKeyCells);
		supportCopyFoundNoCover = !networkCells.empty();
	}

	auto recordPlacementFailure = [&]() -> int
	{
		auto& st = GetMacroState(pHouse);

		// A refinery with no cell near its ore waits longer (1800 frames per failure, up to 5400) and
		// does not count as a general placement failure: those switch off the stepping-stone crawl,
		// the very thing that brings buildable cells next to the ore. The ConYard is free meanwhile.
		// A support building with no key building left in reach waits SupportNoCoverFrames, not a
		// general failure either.
		if (pBuildingType->Refinery)
		{
			st.BuildingPlacementCooldownUntilFrame[pBuildingType->ArrayIndex]
				= Unsorted::CurrentFrame + std::min(5400, 1800 * std::max(1, st.RefineryReachFailures));
		}
		else if (supportCopyFoundNoCover)
		{
			st.BuildingPlacementCooldownUntilFrame[pBuildingType->ArrayIndex] = Unsorted::CurrentFrame + SupportNoCoverFrames;
		}
		else
		{
			st.ConsecutivePlacementFailures++;
		}

		const int cdUntil = Unsorted::CurrentFrame + std::min(3600, 300 * std::max(1, st.ConsecutivePlacementFailures));

		if (!pBuildingType->Refinery && !supportCopyFoundNoCover)
			st.BuildingPlacementCooldownUntilFrame[pBuildingType->ArrayIndex] = cdUntil;

		if (pBuildingType->PowerBonus > pBuildingType->PowerDrain && !pBuildingType->IsBaseDefense
			&& !pHouse->HasLowPower())
		{
			for (auto const pOtherBld : BuildingTypeClass::Array)
			{
				if (pOtherBld && pOtherBld->PowerBonus > pOtherBld->PowerDrain && !pOtherBld->IsBaseDefense)
					st.BuildingPlacementCooldownUntilFrame[pOtherBld->ArrayIndex] = cdUntil;
			}
		}
		else if (!pBuildingType->Refinery && !supportCopyFoundNoCover && pBuildingType->IsBaseDefense
			&& !IsTunnelNetworkBuilding(pBuildingType) && !pHouse->HasLowPower())
		{
			const int failedW = pBuildingType->GetFoundationWidth();
			const int failedH = pBuildingType->GetFoundationHeight(false);

			for (auto const pOtherBld : BuildingTypeClass::Array)
			{
				if (pOtherBld && pOtherBld->IsBaseDefense && !IsTunnelNetworkBuilding(pOtherBld)
					&& pOtherBld->GetFoundationWidth() >= failedW
					&& pOtherBld->GetFoundationHeight(false) >= failedH)
				{
					st.BuildingPlacementCooldownUntilFrame[pOtherBld->ArrayIndex] = cdUntil;
				}
			}
		}

		NoteBuildingCancel(pHouse->ArrayIndex, pBuildingType);

		return 0;
	};

	if (supportCopyFoundNoCover || Unsorted::CurrentFrame < GetMacroState(pHouse).LastClearanceFailedFrame + 150)
		return recordPlacementFailure();

	const int money = pHouse->Available_Money();
	const bool isCombatDef = pBuildingType->IsBaseDefense;

	const bool isLateGameHighTierDefense
		= isCombatDef && pBuildingType->TechLevel >= 6 && pBuildingType->Cost >= 1000 && money > 4000;

	if (isCombatDef && !isLateGameHighTierDefense)
	{
		return recordPlacementFailure(); // Only sacrifice structures for key
										// non-defense buildings or
	}

	// late-game high-tier defense upgrades
	bool hasUnpowered = false;
	int poweredDefAndSWCount = 0;
	int maxSinglePlantBonus = 0;
	bool hasAdvancedPowerPlants = false;

	const int realDrain = GetRealPowerDrainAndGridMetrics(
		pHouse, hasUnpowered, poweredDefAndSWCount, maxSinglePlantBonus, hasAdvancedPowerPlants);

	const int realSurplus = pHouse->PowerOutput - realDrain;

	const int requiredCushion
		= (poweredDefAndSWCount > 0) ? std::max(300, std::min(550, 220 + poweredDefAndSWCount * 45)) : 150;

	// Strict Silo Rule: NEVER sell Ore Silos if the house has any stored
	// Tiberium/Ore (because selling a Silo with ore destroys the stored credits!)
	const bool canSacrificeEmptySilos = (pHouse->OwnedTiberium.GetTotalAmount() <= 0);
	int ownedRefineries = 0;

	for (auto const pOwnBld : pHouse->Buildings)
	{
		if (pOwnBld && pOwnBld->IsAlive && !pOwnBld->InLimbo && pOwnBld->Type
			&& (pOwnBld->Type->Refinery || pOwnBld->Type->ResourceDestination))
		{
			ownedRefineries++;
		}
	}

	const CellStruct baseCenter = (pHouse->ConYards.Count > 0 && pHouse->ConYards.GetItem(0))
		? pHouse->ConYards.GetItem(0)->GetMapCoords()
		: (pHouse->BaseCenter != CellStruct::Empty ? pHouse->BaseCenter : pHouse->BaseSpawnCell);

	if (baseCenter == CellStruct::Empty)
		return 0;

	const int adjRange = std::max(1, pBuildingType->Adjacent + 1);
	CellStruct bestClearanceCell = CellStruct::Empty;

	std::vector<BuildingClass*> bestToSell;

	int bestSacrificeCost = 999999;

	for (int dy = -20; dy <= 20; ++dy)
	{
		for (int dx = -20; dx <= 20; ++dx)
		{
			const CellStruct cand { static_cast<short>(baseCenter.X + dx), static_cast<short>(baseCenter.Y + dy) };

			if (!MapClass::Instance.CoordinatesLegal(cand))
				continue;

			if (OverlapsTiberiumTreeZone(cand, pBuildingType) || OverlapsBridge(cand, pBuildingType))
				continue;

			bool terrainAndUnitsValid = true;

			std::vector<BuildingClass*> obstructingBlds;

			int sacrificeScore = 0;
			int lostPowerBonus = 0;

			for (int fy = 0; fy < h && terrainAndUnitsValid; ++fy)
			{
				for (int fx = 0; fx < w; ++fx)
				{
					const CellStruct fc { static_cast<short>(cand.X + fx), static_cast<short>(cand.Y + fy) };
					auto const pCell = MapClass::Instance.TryGetCellAt(fc);

					if (!pCell || pCell->GetUnit(false) || pCell->GetInfantry(false))
					{
						terrainAndUnitsValid = false;

						break;
					}

					if (pBuildingType->Naval)
					{
						if (pCell->LandType != LandType::Water)
						{
							terrainAndUnitsValid = false;

							break;
						}
					}
					else if (pCell->LandType == LandType::Water || pCell->LandType == LandType::Beach
						|| pCell->LandType == LandType::Rock || pCell->ContainsBridge())
					{
						terrainAndUnitsValid = false;

						break;
					}

					if (pCell->OverlayTypeIndex >= 0)
					{
						if (auto const pOv = OverlayTypeClass::Array.GetItem(pCell->OverlayTypeIndex))
						{
							if (pOv->Wall && pCell->WallOwnerIndex != pHouse->ArrayIndex)
							{
								terrainAndUnitsValid = false;

								break;
							}
						}
					}

					if (auto const pOcc = pCell->GetBuilding())
					{
						if (pOcc->Owner != pHouse || !pOcc->IsAlive || pOcc->InLimbo || !pOcc->Type
							|| pOcc->Type->ToProtect || pOcc->Type->ConstructionYard
							|| pOcc->CurrentMission == Mission::Construction
							|| pOcc->CurrentMission == Mission::Selling)
						{
							terrainAndUnitsValid = false;

							break;
						}

						if (std::find(obstructingBlds.begin(), obstructingBlds.end(), pOcc) == obstructingBlds.end())
						{
							auto const pOT = pOcc->Type;
							int itemCost = -1;

							// Priority 0: Obstructing AI-owned Wall / LaserFence / FirestormWall
							if (pOT->Wall || pOT->FirestormWall || pOT->LaserFence || pOT->LaserFencePost)
							{
								itemCost = 10;
							}

							// Priority 1: Exhausted or redundant idle Refinery
							else if ((pOT->Refinery || pOT->ResourceDestination) && !pOT->ResourceGatherer
								&& !pOT->UndeploysInto && !pOcc->HasAnyLink()
								&& (IsRefineryExhausted(pOcc, baseCenter)
									|| (ownedRefineries > 2 && pBuildingType->Refinery)))
							{
								itemCost = 100;
							}

							// Priority 2: Empty Ore Silo (STRICTLY ONLY when stored Tiberium
							// == 0!)
							else if (pOT->Storage > 0 && !pOT->Refinery && !pOT->ResourceGatherer
								&& canSacrificeEmptySilos)
							{
								itemCost = 250;
							}

							// Priority 3: Redundant Basic Power Plant when Advanced Reactors
							// exist and power cushion stays safe
							else if (pOT->PowerBonus > pOT->PowerDrain && pOT->PowerBonus <= 200 && !pOT->IsBaseDefense
								&& hasAdvancedPowerPlants
								&& (realSurplus - (lostPowerBonus + pOT->PowerBonus) - pBuildingType->PowerDrain)
									>= requiredCushion)
							{
								itemCost = 400;

								lostPowerBonus += pOT->PowerBonus;
							}

							// Priority 4: Obstructing Tier-1 Defense (for non-defense
							// infrastructure or late-game Tier-2/3 defense upgrade)
							else if (pOT->IsBaseDefense && !IsTunnelNetworkBuilding(pOT)
								&& (!isCombatDef
									|| (isLateGameHighTierDefense && pBuildingType->Cost >= pOT->Cost + 450)))
							{
								itemCost = 600 + (pOT->Cost / 4);
							}

							if (itemCost < 0)
							{
								terrainAndUnitsValid = false;

								break;
							}

							obstructingBlds.push_back(pOcc);

							sacrificeScore += itemCost;
						}
					}
					else if (!pCell->CanThisExistHere(pBuildingType->SpeedType, pBuildingType, pHouse))
					{
						terrainAndUnitsValid = false;

						break;
					}
				}
			}

			if (!terrainAndUnitsValid || obstructingBlds.empty() || obstructingBlds.size() > 2)
				continue;

			// Verify that after selling obstructingBlds, cand still has at least one
			// surviving BaseNormal / ConstructionYard anchor within adjRange!
			bool hasSurvivingAnchor = false;

			for (auto const pOwnBld : pHouse->Buildings)
			{
				if (!pOwnBld || !pOwnBld->IsAlive || pOwnBld->InLimbo || !pOwnBld->Type)
					continue;

				if (std::find(obstructingBlds.begin(), obstructingBlds.end(), pOwnBld) != obstructingBlds.end())
					continue;

				if (!pOwnBld->Type->BaseNormal && !pOwnBld->Type->ConstructionYard
					&& !BuildingTypeExt::IsAIBaseNormal(pOwnBld->Type))
				{
					continue;
				}

				const CellStruct ac = pOwnBld->GetMapCoords();
				const int aW = pOwnBld->Type->GetFoundationWidth();
				const int aH = pOwnBld->Type->GetFoundationHeight(false);

				const int gapX = std::max(0,
					std::max(static_cast<int>(cand.X) - (static_cast<int>(ac.X) + aW - 1),
						static_cast<int>(ac.X) - (static_cast<int>(cand.X) + w - 1)));

				const int gapY = std::max(0,
					std::max(static_cast<int>(cand.Y) - (static_cast<int>(ac.Y) + aH - 1),
						static_cast<int>(ac.Y) - (static_cast<int>(cand.Y) + h - 1)));

				if (std::max(gapX, gapY) <= adjRange)
				{
					hasSurvivingAnchor = true;

					break;
				}
			}

			if (!hasSurvivingAnchor)
				continue;

			const int totalScore = sacrificeScore + static_cast<int>(obstructingBlds.size()) * 500
				+ (std::abs(cand.X - baseCenter.X) + std::abs(cand.Y - baseCenter.Y)) * 4;

			if (totalScore < bestSacrificeCost)
			{
				bestSacrificeCost = totalScore;

				bestClearanceCell = cand;

				bestToSell = std::move(obstructingBlds);
			}
		}
	}

	if (bestClearanceCell != CellStruct::Empty && !bestToSell.empty())
	{
		for (auto const pObs : bestToSell)
		{
			if (pObs && pObs->IsAlive && !pObs->InLimbo)
			{
				Debug::Log("[NeuralAI] House %d selling obstructing %s at (%d,%d) to "
						"clear space for %s at (%d,%d).\n",
					pHouse->ArrayIndex, pObs->Type->ID, pObs->GetMapCoords().X, pObs->GetMapCoords().Y,
					pBuildingType->ID, bestClearanceCell.X, bestClearanceCell.Y);

				pObs->Sell(1);
			}
		}

		for (int fy = 0; fy < h; ++fy)
		{
			for (int fx = 0; fx < w; ++fx)
			{
				const CellStruct fc { static_cast<short>(bestClearanceCell.X + fx),
					static_cast<short>(bestClearanceCell.Y + fy) };

				if (auto const pCell = MapClass::Instance.TryGetCellAt(fc))
				{
					if (pCell->OverlayTypeIndex >= 0 && pCell->WallOwnerIndex == pHouse->ArrayIndex)
					{
						if (auto const pOv = OverlayTypeClass::Array.GetItem(pCell->OverlayTypeIndex))
						{
							if (pOv->Wall)
							{
								CellStruct wallCell = fc;
								pHouse->SellWall(wallCell, true);
							}
						}
					}

					pCell->ScatterContent(CellClass::Cell2Coord(fc), true, true, false);
				}
			}
		}

		GetMacroState(pHouse).PendingClearanceCell = bestClearanceCell;

		GetMacroState(pHouse).PendingClearanceType = pBuildingType;

		GetMacroState(pHouse).PendingClearanceFoundationWidth = w;

		GetMacroState(pHouse).PendingClearanceFoundationHeight = h;

		GetMacroState(pHouse).PendingClearanceFoundation = pBuildingType->Foundation;

		GetMacroState(pHouse).ClearanceAttempts = 0;

		GetMacroState(pHouse).NextClearanceCheckFrame = Unsorted::CurrentFrame + 65;

		return 1; // Keep building waiting in Construction Yard while obstructing

		// structure sells!
	}

	GetMacroState(pHouse).LastClearanceFailedFrame = Unsorted::CurrentFrame;

	return recordPlacementFailure();
}

namespace
{
	// Match starts and saved game loads (NeuralAI::ResetMatchMemory): the caches that only a frame, a house or a pointer keep
	// apart, emptied here because the first query of the next match in the same process, or of a load, may fall on the
	// frame of the last query before it, with other objects and types. In a new process they are still empty here.
	void ResetFrameCaches()
	{
		FootprintCache.clear();
		FootprintCacheIndex = FootprintIndex {};
		FootprintCacheFrame = -1;
		FootprintCacheCount = -1;
		LiveFootprints.clear();
		LiveFootprintIndex = FootprintIndex {};
		LiveFootprintsSearch = -1;
		KnownEnemyBuildingCaches.fill(KnownEnemyBuildingCache {});
		DisguiseDetectorCaches.fill(NeuralDisguiseDetectorCache {});
		TechnoSpatialIndex = NeuralSpatialIndex {};

		// The vision maps are rebuilt on their next use.
		VisionMapFrame = -1;
		VisionMapOwner = -1;
	}

	// Saved game loads only (NeuralAI::OnSavedGameLoaded): what a match start sets up elsewhere and a load has to start again.
	void ResetLoadOnlyMemory()
	{
		// What each house explored starts again, as in a new match (GetHouseExploredMap sizes the maps again on use). The
		// reveals and reshrouds of the map are counted from here on.
		for (auto& explored : HouseExploredMaps)
			explored.clear();

		LastExploredResetFrame = Unsorted::CurrentFrame;
		MapShroudStates.fill(NeuralMapShroudState {});

		NeuralAI::MatchEndWinnerHouse = -1;
		NeuralAI::MatchEndStalemate = false;
	}
} // namespace

namespace NeuralAIv1Muscles
{
	void SyncV2IntelToSharedMemory(HouseClass* pHouse) noexcept
	{
		if (!pHouse || pHouse->Defeated)
			return;

		auto const pExt = HouseExt::Fetch(pHouse);
		auto& macro = ::GetMacroState(pHouse);
		const int now = Unsorted::CurrentFrame;

		for (auto const pTechno : TechnoClass::Array)
		{
			if (!pTechno || pTechno->InLimbo || !pTechno->IsAlive || !pTechno->Owner)
				continue;

			auto const pOwner = pTechno->Owner;

			if (pOwner == pHouse || pHouse->IsAlliedWith(pOwner) || pOwner->IsNeutral()
				|| NeuralAI::IsSpectatorHouse(pOwner))
			{
				continue;
			}

			const CellStruct cellCoords = pTechno->GetMapCoords();

			if (!MapClass::Instance.CoordinatesLegal(cellCoords))
				continue;

			const bool isBuilding = (pTechno->WhatAmI() == AbstractType::Building);
			const bool cellKnown = ::IsCellKnownToAI(pHouse, cellCoords);
			const bool visibleNow = isBuilding
				? (cellKnown || macro.SeenEnemyBuildings.count(pTechno->UniqueID) > 0)
				: (cellKnown && pTechno->CloakState != CloakState::Cloaked);

			if (!visibleNow)
				continue;

			if (pExt && pOwner->ArrayIndex >= 0 && pOwner->ArrayIndex < 32)
				pExt->NeuralAI_ScoutedEnemyMask |= static_cast<int>(1u << pOwner->ArrayIndex);

			if (cellKnown && pTechno->CloakState != CloakState::Cloaked)
				macro.LastEnemySeenFrame = now;

			::RecordEnemySighting(pHouse, pTechno);

			if (::IsAirborneThreatTechno(pTechno) || ::AircraftSpawnOf(pTechno->GetTechnoType()))
				::RecordAirThreatSighting(pHouse, pTechno);

			if (isBuilding && cellKnown)
				macro.SeenEnemyBuildings.insert(pTechno->UniqueID);
		}

		::RefreshAirThreatSummary(pHouse);
		::RefreshOpponentModel(pHouse);
	}

	void RefreshV2MemoryCaches(HouseClass* pHouse) noexcept
	{
		if (!pHouse || pHouse->Defeated)
			return;

		SyncV2IntelToSharedMemory(pHouse);
		::UpdateAirLossMemory(pHouse);
		::UpdatePurposefulScouting(pHouse);
		::UpdateResourceClaim(pHouse);
		::UpdateSpecOps(pHouse);
		::UpdateUrban(pHouse);
		::UpdateBridgePlanner(pHouse);
		::UpdateAirWings(pHouse);
		::UpdateTacitCoalition(pHouse);
		::UpdateCounterComposition(pHouse, true);
	}

	void RunSurvivalMicroAndWatchdogs(HouseClass* pHouse) noexcept
	{
		if (!pHouse || pHouse->Defeated)
			return;

		::UpdateRepairTrips(pHouse);
		::UpdatePassengerFill(pHouse);
		::NotePathReachedSquares(pHouse);
		// Enable verified unit-level combat/survival micro reflexes (respecting V2LeaseMode via MayApplyLocalCombatReflex)
		// while keeping macro/strategic slots (0..56, 75, 81) at 0 so the v2 neural policy owns strategy.
		std::array<int16_t, NeuralAI::OutputVectorSize> v2MicroScores {};
		constexpr int16_t V2MicroReflexScore = 160;
		constexpr size_t V2SafeMicroSlots[] = {
			57u, 58u, 59u, 60u, 61u, 62u, 63u, 64u, 65u, 66u,
			67u, 68u, 69u, 70u, 71u, 72u, 73u, 74u, 76u, 77u,
			78u, 79u, 80u, 82u, 83u
		};

		for (const size_t slotIdx : V2SafeMicroSlots)
		{
			if (slotIdx < v2MicroScores.size())
				v2MicroScores[slotIdx] = V2MicroReflexScore;
		}

		const bool campaignRestricted = NeuralAI::IsCampaignRestricted(pHouse);

		if (::V2MicroThunk)
			::V2MicroThunk(pHouse, v2MicroScores);
		::UpdateSneakStrikes(pHouse);
		::UpdateStuckUnits(pHouse);
		::FreeSoldiersShutInBuildings(pHouse);
		::UpdateIdleHarvesters(pHouse);
		::UpdateStrandedSlaveMiners(pHouse);

		if (!campaignRestricted)
		{
			::SellFactoryRoadBlock(pHouse);
			::SellPocketBlock(pHouse);
		}

		::UpdateSubmarineStealth(pHouse);
		::UpdateMapObstacles(pHouse);
		::UpdateStuckUnloads(pHouse);

		if (!campaignRestricted)
			::UpdateOffensiveStones(pHouse);

		if (Unsorted::CurrentFrame > 1800
			&& (Unsorted::CurrentFrame + pHouse->ArrayIndex * 17) % 150 == 0)
		{
			const int now = Unsorted::CurrentFrame;
			auto& macro = ::GetMacroState(pHouse);
			static const std::vector<DWORD> emptyRelaxed {};

			if (!campaignRestricted)
				::RecycleObsoleteRefineries(pHouse, false, emptyRelaxed);

			std::vector<BuildingClass*> refineries;
			std::vector<UnitClass*> harvesters;
			int ownedRefs = 0;
			int ownedEcoUnits = 0;
			int cashBuildings = 0;
			int refsDepleted = 0;

			for (auto const pBld : pHouse->Buildings)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type
					|| pBld->CurrentMission == Mission::Selling || pBld->QueuedMission == Mission::Selling)
				{
					continue;
				}

				if (pBld->Type->ProduceCashAmount > 0)
					cashBuildings++;

				if (pBld->Type->ResourceGatherer || pBld->Type->Enslaves != nullptr)
					ownedEcoUnits++;

				if (pBld->Type->Refinery || pBld->Type->ResourceDestination)
				{
					ownedRefs++;

					if (!pBld->Type->ResourceGatherer)
					{
						refineries.push_back(pBld);

						if (::IsRefineryExhausted(pBld, CellStruct::Empty, false))
							refsDepleted++;
					}
				}
			}

			for (auto const pUnit : UnitClass::Array)
			{
				if (pUnit && pUnit->Owner == pHouse && pUnit->IsAlive && !pUnit->InLimbo && pUnit->Type
					&& (pUnit->Type->Harvester || pUnit->Type->ResourceGatherer || pUnit->Type->Weeder
						|| pUnit->Type->Enslaves != nullptr))
				{
					ownedEcoUnits++;
					harvesters.push_back(pUnit);
				}
			}

			// Harvester survival retreat under fire (v1 parity): pull damaged harvesters back to a safe refinery.
			{
				std::unordered_map<DWORD, int> keptRetreats;

				for (auto const pHarv : harvesters)
				{
					if (!pHarv->Type->Harvester || pHarv->Type->DeploysInto || pHarv->IsInAir()
						|| pHarv->Type->Teleporter)
					{
						continue;
					}

					const CellStruct hc = pHarv->GetMapCoords();

					if (::VisibleEnemyThreatNear(pHouse, hc, 7) <= 0)
						continue;

					auto const lastIt = macro.HarvesterRetreatFrames.find(pHarv->UniqueID);
					const bool recentOrder = lastIt != macro.HarvesterRetreatFrames.end() && now - lastIt->second < 600;

					if (recentOrder)
						keptRetreats.emplace(pHarv->UniqueID, lastIt->second);

					if (recentOrder || pHarv->Type->Strength <= 0
						|| static_cast<int64_t>(pHarv->Health) * 10LL >= static_cast<int64_t>(pHarv->Type->Strength) * 9LL
						|| pHarv->CurrentMission == Mission::Enter || pHarv->CurrentMission == Mission::Unload
						|| pHarv->QueuedMission == Mission::Enter || pHarv->HasAnyLink())
					{
						continue;
					}

					const int harvZone = ::ObjectZone(pHarv, pHarv->Type->MovementZone);
					BuildingClass* pSafeRef = nullptr;
					int bestCost = INT_MAX;

					for (auto const pRef : refineries)
					{
						if (!pRef->Type->Refinery || !::IsBuildingEnterableFromZone(pRef, harvZone))
							continue;

						const int dist = static_cast<int>(pRef->GetMapCoords().DistanceFrom(hc));

						if (dist < 6 || dist > 60 || ::VisibleEnemyThreatNear(pHouse, pRef->GetMapCoords(), 8) > 0)
							continue;

						const int cost = dist + ::RouteHeatAlong(pHouse, hc, pRef->GetMapCoords()) / 40;

						if (cost < bestCost)
						{
							bestCost = cost;
							pSafeRef = pRef;
						}
					}

					if (pSafeRef)
					{
						::OrderFootToEnter(pHarv, pSafeRef);
						keptRetreats[pHarv->UniqueID] = now;
						::CountDecision(::NeuralDecision::HarvesterRetreat, pHouse->ArrayIndex);
					}
				}

				macro.HarvesterRetreatFrames = std::move(keptRetreats);
			}

			const int money = pHouse->Available_Money();

			if (!campaignRestricted && pHouse->ConYards.Count > 0 && money < 1000)
				::RaiseEmergencyMoneyForRefinery(pHouse, ownedRefs, ownedEcoUnits, money);

			// Dry economy sale (v1 parity): when ore fields are depleted and no harvest income arrived for 3600f,
			// sell one redundant non-essential building every 300f to keep funding the army.
			const bool fieldsDepleted = !refineries.empty()
				&& refsDepleted * 2 >= static_cast<int>(refineries.size());
			const bool dryEconomy = !campaignRestricted && ownedEcoUnits > 0 && ownedRefs > 0
				&& cashBuildings == 0 && money < 1500
				&& now > 9000 && fieldsDepleted
				&& (macro.LastHarvestIncomeFrame < 0 || now - macro.LastHarvestIncomeFrame > 3600);
			macro.DryEconomyActive = dryEconomy;

			if (dryEconomy && now - macro.LastDrySaleFrame >= 300)
			{
				if (::SellForDryEconomy(pHouse))
					macro.LastDrySaleFrame = now;
			}
		}

		if (!campaignRestricted)
			::UpdateLastResort(pHouse);
	}

	void RunTransportOperationsForV2(HouseClass* pHouse) noexcept
	{
		if (!pHouse || pHouse->Defeated)
			return;

		::UpdateTransportOperations(pHouse);
	}

	void UpdatePrimaryFactoriesForV2(HouseClass* pHouse, CellStruct frontTarget, CellStruct engCaptureGoal) noexcept
	{
		if (!pHouse || pHouse->Defeated || frontTarget == CellStruct::Empty)
			return;

		::UpdatePrimaryFactories(pHouse, frontTarget, engCaptureGoal);
	}

	bool IssueMoveOrder(FootClass* pFoot, AbstractClass* pDest, double keepWithinCells) noexcept
	{
		const ::NeuralOrderPriorityScope orderPriority { ::NeuralOrderPriority::Operation };
		return ::IssueMoveOrder(pFoot, pDest, keepWithinCells);
	}

	void OrderFootToAttackMove(FootClass* pFoot, AbstractClass* pDest) noexcept
	{
		const ::NeuralOrderPriorityScope orderPriority { ::NeuralOrderPriority::Operation };
		::OrderFootToAttackMove(pFoot, pDest);
	}

	void OrderFootAttack(FootClass* pFoot, AbstractClass* pTarget) noexcept
	{
		const ::NeuralOrderPriorityScope orderPriority { ::NeuralOrderPriority::Operation };
		::OrderFootAttack(pFoot, pTarget);
	}

	bool OrderFootToEnter(FootClass* pFoot, TechnoClass* pEnterTarget) noexcept
	{
		const ::NeuralOrderPriorityScope orderPriority { ::NeuralOrderPriority::Operation };
		return ::OrderFootToEnter(pFoot, pEnterTarget);
	}

	bool OrderInfantryGarrisonCaptureForV2(HouseClass* pHouse, InfantryClass* pInf, BuildingClass* pBld) noexcept
	{
		if (!pHouse || !pInf || !pBld || !pInf->IsAlive || pInf->InLimbo || !pBld->IsAlive || pBld->InLimbo
			|| !pInf->Type || !pInf->Type->Occupier || !pBld->Type || !pBld->Type->CanBeOccupied)
		{
			return false;
		}

		const int maxOcc = std::max(1, pBld->Type->MaxNumberOccupants);

		if (pBld->Occupants.Count >= maxOcc)
			return false;

		if (pBld->Owner && !pBld->Owner->IsNeutral() && pBld->Owner != pHouse)
			return false;

		if ((pInf->CurrentMission == Mission::Capture || pInf->QueuedMission == Mission::Capture)
			&& pInf->Destination == pBld)
		{
			return true;
		}

		const ::NeuralOrderPriorityScope orderPriority { ::NeuralOrderPriority::Operation };
		const MovementZone soldierMoveZone = pInf->Type->MovementZone;
		const int soldierZone = ::ObjectZone(pInf, soldierMoveZone);

		if (soldierZone >= 0 && ::IsBuildingEnterableFromZone(pBld, soldierZone, soldierMoveZone))
		{
			if (pInf->DistanceFrom(pBld) > 12 * Unsorted::LeptonsPerCell)
			{
				const CellStruct bldCell = pBld->GetMapCoords();
				const int bw = pBld->Type->GetFoundationWidth();
				const int bh = pBld->Type->GetFoundationHeight(false);
				const CellStruct soldierCell = pInf->GetMapCoords();
				CellClass* topCells[4] {};
				double topDists[4] { 1e9, 1e9, 1e9, 1e9 };
				int topCount = 0;

				for (int dy = -1; dy <= bh; ++dy)
				{
					for (int dx = -1; dx <= bw; ++dx)
					{
						if (dx >= 0 && dx < bw && dy >= 0 && dy < bh)
							continue;

						const CellStruct c { static_cast<short>(bldCell.X + dx), static_cast<short>(bldCell.Y + dy) };
						auto const pCell = MapClass::Instance.CoordinatesLegal(c) ? MapClass::Instance.TryGetCellAt(c) : nullptr;

						if (!pCell || pCell->GetBuilding()
							|| MapClass::Instance.GetMovementZoneType(c, soldierMoveZone, false) != soldierZone)
						{
							continue;
						}

						const double d = soldierCell.DistanceFrom(c) + (::IsPassageMouthCell(c) ? 1000.0 : 0.0);

						for (int slot = 0; slot < 4; ++slot)
						{
							if (d < topDists[slot])
							{
								for (int shift = 3; shift > slot; --shift)
								{
									topDists[shift] = topDists[shift - 1];
									topCells[shift] = topCells[shift - 1];
								}

								topDists[slot] = d;
								topCells[slot] = pCell;

								if (topCount < 4)
									++topCount;

								break;
							}
						}
					}
				}

				CellClass* const pApproach = topCount > 0
					? topCells[static_cast<size_t>(pInf->UniqueID) % static_cast<size_t>(topCount)]
					: nullptr;

				if (!pApproach)
					return false;

				pInf->ClearMegaMissionData();
				pInf->SetTarget(nullptr);
				pInf->SetDestination(pApproach, true);
				pInf->QueueMission(Mission::Move, false);
				pInf->NextMission();
				return true;
			}

			// YR drops Mission::Enter on occupied/owned garrisons; Mission::Capture enters and stacks up to MaxNumberOccupants.
			pInf->ClearMegaMissionData();
			pInf->SetTarget(nullptr);
			pInf->SetDestination(pBld, true);
			pInf->QueueMission(Mission::Capture, false);
			pInf->NextMission();
			return true;
		}

		return false;
	}

	bool IsInfantryInActiveUrbanGarrisonForV2(HouseClass* pHouse, const InfantryClass* pInf) noexcept
	{
		return ::HasActiveUrbanGarrisonApproach(pHouse, pInf);
	}

	void OrderAircraftAttack(AircraftClass* pAir, AbstractClass* pTarget) noexcept
	{
		const ::NeuralOrderPriorityScope orderPriority { ::NeuralOrderPriority::Operation };
		::OrderAircraftAttack(pAir, pTarget);
	}

	bool PlanSafeGroundRoute(HouseClass* pHouse, FootClass* pLead, CellStruct goal,
		std::vector<CellStruct>& outWaypoints, int& outDanger, int& outStraightDanger) noexcept
	{
		return ::PlanSafeGroundRoute(pHouse, pLead, goal, outWaypoints, outDanger, outStraightDanger);
	}

	CellClass* GetGroundRouteHopForV2(FootClass* pFoot, CellStruct goal, int hopSteps) noexcept
	{
		if (!pFoot || goal == CellStruct::Empty || hopSteps <= 0)
			return nullptr;

		return ::GroundRouteHop(pFoot, goal, hopSteps);
	}

	bool IsFootHeldStillForV2(const HouseClass* pHouse, const FootClass* pFoot, int minFrames) noexcept
	{
		if (!pHouse || !pFoot || minFrames <= 0)
			return false;

		return ::IsFootHeldStill(pHouse, pFoot, minFrames);
	}

	bool RequestCommanderTransport(HouseClass* pHouse, FootClass* pFoot, CellStruct target,
		uint16_t taskId, uint8_t targetNode, uint8_t posture, DWORD targetUid) noexcept
	{
		return ::RequestTransportOperationEx(pHouse, ::NeuralOpClient::CommanderTask, pFoot, target,
			taskId, targetNode, posture, targetUid);
	}

	bool RequestCommanderStrikeTransport(HouseClass* pHouse, FootClass* pFoot, CellStruct landing, CellStruct target,
		uint16_t taskId, uint8_t targetNode, uint8_t posture, DWORD targetUid) noexcept
	{
		return ::RequestStrikeTransportEx(pHouse, pFoot, landing, target, ::NeuralOpClient::CommanderTask,
			taskId, targetNode, posture, targetUid);
	}

	CellStruct FindSafeLandingCell(HouseClass* pHouse, CellStruct nearCell, int targetZone, bool airborne) noexcept
	{
		if (CellClass* const pCell = ::FindSafeIslandLandingCell(pHouse, nearCell, targetZone, false))
			return pCell->MapCoords;

		if (airborne)
		{
			auto isValidAirDropCell = [&](CellStruct cand) -> bool
			{
				if (!MapClass::Instance.IsWithinUsableArea(cand, true))
					return false;

				auto const pCand = MapClass::Instance.TryGetCellAt(cand);

				if (!pCand || pCand->LandType == LandType::Water || pCand->LandType == LandType::Rock
					|| pCand->SlopeIndex != 0 || pCand->GetBuilding() != nullptr)
				{
					return false;
				}

				for (auto pObj = pCand->FirstObject; pObj; pObj = pObj->NextObject)
				{
					if (pObj->WhatAmI() == AbstractType::Building || pObj->WhatAmI() == AbstractType::Terrain)
						return false;
				}

				const int candZone = MapClass::Instance.GetMovementZoneType(cand, MovementZone::Normal, false);

				if (!::IsGroundZone(candZone))
					return false;

				return targetZone <= 1 || candZone == targetZone;
			};

			for (int r = 0; r <= 5; ++r)
			{
				for (int dy = -r; dy <= r; ++dy)
				{
					for (int dx = -r; dx <= r; ++dx)
					{
						if (r > 0 && std::abs(dx) != r && std::abs(dy) != r)
							continue;

						const CellStruct cand {
							static_cast<short>(nearCell.X + dx),
							static_cast<short>(nearCell.Y + dy)
						};

						if (isValidAirDropCell(cand))
							return cand;
					}
				}
			}
		}

		return CellStruct::Empty;
	}

	bool CanHouseCarryNow(HouseClass* pHouse, const TechnoTypeClass* pType, CellStruct from, CellStruct to) noexcept
	{
		return ::CanHouseCarryNow(pHouse, pType, from, to);
	}

	bool CanHouseCarryWithOwnedTransport(HouseClass* pHouse, const TechnoTypeClass* pType, CellStruct from, CellStruct to) noexcept
	{
		return ::CanHouseCarryWithOwnedTransport(pHouse, pType, from, to);
	}

	bool CanHouseReachGroundByTransportForV2(HouseClass* pHouse, CellStruct from, CellStruct to) noexcept
	{
		return pHouse && ::CanHouseReachGroundByTransport(pHouse, from, to);
	}

	bool IsWaterOrAirPassengerTransportTypeForV2(const TechnoTypeClass* pType) noexcept
	{
		if (!pType || pType->OpenTopped || pType->Passengers < 3
			|| ::HasNoManualUnload(pType) || ::HasNoManualEnter(pType))
		{
			return false;
		}

		if (pType->WhatAmI() == AbstractType::AircraftType)
			return !static_cast<const AircraftTypeClass*>(pType)->Carryall;

		return pType->SpeedType == SpeedType::Hover
			|| pType->SpeedType == SpeedType::Amphibious
			|| pType->SpeedType == SpeedType::Float
			|| pType->SpeedType == SpeedType::FloatBeach
			|| pType->SpeedType == SpeedType::Winged
			|| pType->MovementZone == MovementZone::Amphibious
			|| pType->MovementZone == MovementZone::AmphibiousDestroyer
			|| pType->MovementZone == MovementZone::AmphibiousCrusher
			|| pType->MovementZone == MovementZone::Water
			|| pType->MovementZone == MovementZone::WaterBeach
			|| pType->MovementZone == MovementZone::Fly
			|| pType->MovementZone == MovementZone::Subterrannean
			|| pType->JumpJet
			|| pType->ConsideredAircraft
			|| pType->Naval;
	}

	void NoteCommanderCrossingNeed(HouseClass* pHouse, CellStruct from, CellStruct to, int passSize) noexcept
	{
		::NoteCrossingNeed(pHouse, from, to, passSize);
	}

	void NoteCommanderWaterDemandForV2(HouseClass* pHouse, CellStruct from, CellStruct to, int passSize, int addWaitingSize) noexcept
	{
		if (!pHouse)
			return;

		const int clampedSize = std::clamp(passSize, 1, 15);
		::NoteCrossingNeed(pHouse, from, to, clampedSize);

		auto& macro = ::GetMacroState(pHouse);
		const int now = Unsorted::CurrentFrame;

		if (macro.FerryDemandFrame != now)
		{
			macro.FerryDemandSizeBySize.fill(0);
			macro.FerryDemandFrame = now;
		}

		const int curVal = macro.FerryDemandSizeBySize[clampedSize];
		const int nextVal = curVal + std::max(1, addWaitingSize);
		macro.FerryDemandSizeBySize[clampedSize] = std::min(240, nextVal);
	}

	void QueryWaterCrossingDemandForV2(HouseClass* pHouse, int& outWaitingTotalSize, int& outMaxWaitingUnitSize,
		int& outSurfaceDanger, int& outAirDanger, std::vector<const TechnoTypeClass*>& outNeedTypes,
		std::vector<int>& outMissingPrereqBldIndices) noexcept
	{
		outWaitingTotalSize = 0;
		outMaxWaitingUnitSize = 0;
		outSurfaceDanger = 0;
		outAirDanger = 0;
		outNeedTypes.clear();
		outMissingPrereqBldIndices.clear();

		if (!pHouse)
			return;

		auto const& macro = ::GetMacroState(pHouse);
		const int now = Unsorted::CurrentFrame;
		const bool opWaitFresh = macro.OpWaitingFrame >= 0 && now >= macro.OpWaitingFrame && (now - macro.OpWaitingFrame) <= 600;
		const bool ferryFresh = macro.FerryDemandFrame >= 0 && now >= macro.FerryDemandFrame && (now - macro.FerryDemandFrame) <= 600;

		for (int s = 1; s <= 15; ++s)
		{
			const int opVal = opWaitFresh ? macro.OpWaitingSizeBySize[s] : 0;
			const int ferryVal = ferryFresh ? macro.FerryDemandSizeBySize[s] : 0;
			const int merged = std::max(opVal, ferryVal);

			if (merged > 0)
			{
				outWaitingTotalSize += merged;
				outMaxWaitingUnitSize = s;
			}
		}

		if (macro.OpKindDangerFrame >= 0 && now >= macro.OpKindDangerFrame && (now - macro.OpKindDangerFrame) <= 4 * ::OpKindDangerFrames)
		{
			outSurfaceDanger = macro.OpKindDanger[0];
			outAirDanger = macro.OpKindDanger[1];
		}

		if (macro.CrossingNeedFrame >= 0 && now >= macro.CrossingNeedFrame && (now - macro.CrossingNeedFrame) <= ::CrossingNeedFrames)
		{
			outNeedTypes = macro.CrossingNeedTypes;
			bool crossingBuildable = false;
			size_t fewestMissing = SIZE_MAX;

			for (size_t ti = 0; ti < macro.CrossingNeedTypes.size(); ++ti)
			{
				auto const pType = const_cast<TechnoTypeClass*>(macro.CrossingNeedTypes[ti]);

				if (!pType)
					continue;

				if (::CanBuildUnderHumanRules(pHouse, pType))
				{
					crossingBuildable = true;
					break;
				}

				if (!::CanEverMeetPrerequisites(pHouse, pType))
					continue;

				std::vector<int> missing = ::MissingTypePrerequisites(pHouse, pType);
				const size_t direct = missing.size();

				for (size_t mi = 0; mi < direct; ++mi)
				{
					const int mIdx = missing[mi];
					auto const pMissing = (mIdx >= 0 && mIdx < BuildingTypeClass::Array.Count)
						? BuildingTypeClass::Array.GetItem(mIdx)
						: nullptr;

					if (pMissing && !::CanBuildUnderHumanRules(pHouse, pMissing))
					{
						const std::vector<int> deeper = ::MissingTypePrerequisites(pHouse, pMissing);
						missing.insert(missing.end(), deeper.begin(), deeper.end());
					}
				}

				if (!missing.empty() && missing.size() < fewestMissing)
				{
					fewestMissing = missing.size();
					outMissingPrereqBldIndices = std::move(missing);
				}
			}

			if (crossingBuildable)
				outMissingPrereqBldIndices.clear();
		}
	}

	int GetOpCrossingDangerPenaltyForV2(HouseClass* pHouse, const TechnoTypeClass* pType) noexcept
	{
		return (pHouse && pType) ? ::OpCrossingDangerPenalty(pHouse, pType) : 0;
	}

	bool TryBookCommanderLandTaxi(HouseClass* pHouse, InfantryClass* pInf, CellStruct goalCell, int landZone, bool specialistEnter) noexcept
	{
		const ::NeuralOrderPriorityScope orderPriority { ::NeuralOrderPriority::Operation };
		return ::TryBookLandTaxi(pHouse, pInf, goalCell, landZone, specialistEnter);
	}

	bool IsFootInLandTaxi(const HouseClass* pHouse, DWORD uid) noexcept
	{
		return ::IsInLandTaxi(pHouse, uid);
	}

	bool IsFootInTransportOp(const HouseClass* pHouse, DWORD uid) noexcept
	{
		return pHouse && ::IsInTransportOp(pHouse, uid);
	}

	void CollectActiveEngineerTargetClaimsForV2(const HouseClass* pHouse,
		std::vector<DWORD>& outBuildingUids, std::vector<CellStruct>& outDropCells) noexcept
	{
		if (!pHouse)
			return;

		auto const& taxiState = ::GetLandTaxiState(pHouse);

		for (auto const& job : taxiState.Jobs)
		{
			if (!job.SpecialistDrop || job.DropCell == CellStruct::Empty)
				continue;

			bool hasEngineer = false;

			for (const DWORD pid : job.PassengerIDs)
			{
				for (auto const pInf : InfantryClass::Array)
				{
					if (pInf && pInf->UniqueID == pid && pInf->Owner == pHouse && pInf->IsAlive
						&& pInf->Type && pInf->Type->Engineer)
					{
						hasEngineer = true;
						break;
					}
				}

				if (hasEngineer)
					break;
			}

			if (hasEngineer)
				outDropCells.push_back(job.DropCell);
		}

		auto const& macro = ::GetMacroState(pHouse);

		for (auto const& op : macro.TransportOps)
		{
			if (op.Over)
				continue;

			for (auto const& member : op.Members)
			{
				bool isEng = false;

				for (auto const pInf : InfantryClass::Array)
				{
					if (pInf && pInf->UniqueID == member.UniqueID && pInf->Owner == pHouse && pInf->IsAlive
						&& pInf->Type && pInf->Type->Engineer)
					{
						isEng = true;
						break;
					}
				}

				if (!isEng)
					continue;

				if (member.V2TargetUid != 0u)
					outBuildingUids.push_back(member.V2TargetUid);
				else if (member.Target != CellStruct::Empty)
					outDropCells.push_back(member.Target);
			}
		}
	}

	int CountPendingCarryallDemand(HouseClass* pHouse) noexcept
	{
		if (!pHouse || pHouse->Defeated)
			return 0;

		auto const& macro = ::GetMacroState(pHouse);
		std::unordered_set<DWORD> unservedOpUids;

		for (auto const& op : macro.TransportOps)
		{
			if (op.Over)
				continue;

			for (auto const& member : op.Members)
			{
				if (!member.Aboard && member.Transport == 0u)
					unservedOpUids.insert(member.UniqueID);
			}
		}

		const bool hasRepairStation = pHouse->UnitRepairStations.Count > 0;

		if (unservedOpUids.empty() && !hasRepairStation)
			return 0;

		int demand = 0;

		for (auto const pUnit : UnitClass::Array)
		{
			if (!pUnit || pUnit->Owner != pHouse || !pUnit->IsAlive || pUnit->InLimbo || !pUnit->Type)
				continue;

			auto const pType = pUnit->Type;

			if (pType->Naval || pType->Organic || pType->NonVehicle)
				continue;

			auto const pTypeExt = TechnoTypeExt::TryFetch(pType);

			if (pTypeExt && !pTypeExt->Carryall_Allowed.Get())
				continue;

			if (!::CarryallRideAccepted(pUnit) || ::IsAirliftRefused(pUnit))
				continue;

			if (unservedOpUids.contains(pUnit->UniqueID))
			{
				demand++;
				continue;
			}

			if (hasRepairStation && !pType->Harvester && !pType->ResourceGatherer && !pType->Weeder
				&& pType->Enslaves == nullptr
				&& (pType->Cost >= 1000 || pUnit->Veterancy.IsVeteran() || pUnit->Veterancy.IsElite())
				&& pUnit->Health > 0 && pType->Strength > 0
				&& static_cast<int64_t>(pUnit->Health) * 2LL < static_cast<int64_t>(pType->Strength)
				&& !::IsInTransportOp(pHouse, pUnit->UniqueID)
				&& !::IsOnRepairTrip(pHouse, pUnit->UniqueID))
			{
				demand++;
			}
		}

		return demand;
	}

	bool HasNoManualTransportTags(const TechnoTypeClass* pType) noexcept
	{
		return ::HasNoManualUnload(pType) || ::HasNoManualEnter(pType);
	}

	BuildingClass* PickBridgeRepairHut(HouseClass* pHouse, int& outSpan) noexcept
	{
		outSpan = -1;

		if (!pHouse)
			return nullptr;

		return ::PickBridgeToRepair(pHouse, outSpan);
	}

	BuildingClass* PickShortcutBridgeRepairHutForV2(HouseClass* pHouse, CellStruct engCell, int engZone, int& outSpan) noexcept
	{
		outSpan = -1;

		if (!pHouse || engCell == CellStruct::Empty || ::BridgeSpans.empty())
			return nullptr;

		auto const& state = ::GetBridgeState(pHouse);
		const int now = Unsorted::CurrentFrame;
		const int spanCount = std::min(static_cast<int>(::BridgeSpans.size()), static_cast<int>(state.Spans.size()));
		auto const& knownBlds = ::GetKnownEnemyBuildingCache(pHouse).Entries;

		if (knownBlds.empty())
			return nullptr;

		BuildingClass* pBestHut = nullptr;
		int bestSpan = -1;
		int bestDist = INT_MAX;

		for (int i = 0; i < spanCount; ++i)
		{
			auto const& span = ::BridgeSpans[static_cast<size_t>(i)];

			if (span.Duplicate || !span.Charted
				|| span.BankCenterA == CellStruct::Empty || span.BankCenterB == CellStruct::Empty)
			{
				continue;
			}

			auto const& knowledge = state.Spans[static_cast<size_t>(i)];

			if (knowledge.Known != 1
				|| !::IsBridgeActionAllowed(knowledge, ::NeuralBridgeAction::Repair)
				|| now < knowledge.BlockedUntilFrame)
			{
				continue;
			}

			// Do not close a low bridge while our own ships are actively using its water channel.
			if (span.Low)
			{
				bool ownShipUsingGap = false;

				for (auto const pUnit : UnitClass::Array)
				{
					if (!pUnit || pUnit->Owner != pHouse || !pUnit->IsAlive || pUnit->InLimbo || !pUnit->Type || !pUnit->Type->Naval)
						continue;

					const CellStruct uc = pUnit->GetMapCoords();
					const int dx = static_cast<int>(uc.X) - static_cast<int>(span.Center.X);
					const int dy = static_cast<int>(uc.Y) - static_cast<int>(span.Center.Y);

					if (dx * dx + dy * dy <= 15 * 15)
					{
						ownShipUsingGap = true;
						break;
					}
				}

				if (ownShipUsingGap)
					continue;
			}

			// Pick the closest reachable living hut of this span on the engineer's ground zone.
			BuildingClass* pNearHut = nullptr;
			int nearHutDist = INT_MAX;
			const int hutCandidates = 1 + static_cast<int>(span.OtherHutCells.size());

			for (int hi = 0; hi < hutCandidates; ++hi)
			{
				const CellStruct hc = (hi == 0) ? span.HutCell : span.OtherHutCells[static_cast<size_t>(hi - 1)];

				if (hc == CellStruct::Empty)
					continue;

				BuildingClass* const pCandHut = ::GetBridgeHutAt(hc);

				if (!pCandHut)
					continue;

				const CellStruct pcc = pCandHut->GetMapCoords();
				const int hz = MapClass::Instance.GetMovementZoneType(pcc, MovementZone::Normal, false);

				if (engZone > 1 && hz > 1 && hz != engZone)
					continue;

				const int hd = std::abs(static_cast<int>(engCell.X) - static_cast<int>(pcc.X))
					+ std::abs(static_cast<int>(engCell.Y) - static_cast<int>(pcc.Y));

				if (hd <= 48 && hd < nearHutDist)
				{
					nearHutDist = hd;
					pNearHut = pCandHut;
				}
			}

			if (!pNearHut || ::IsBridgeWorkerBusy(knowledge, pNearHut))
				continue;

			// Determine far bank relative to our chosen hut and require known hostile buildings near far bank.
			const CellStruct hutPos = pNearHut->GetMapCoords();
			const int dA = ::CellDistanceSq(hutPos, span.BankCenterA);
			const int dB = ::CellDistanceSq(hutPos, span.BankCenterB);
			const CellStruct farBank = (dA <= dB) ? span.BankCenterB : span.BankCenterA;
			bool enemyNearFarBank = false;

			for (auto const& info : knownBlds)
			{
				if (!info.Building || !info.Building->IsAlive || info.Building->InLimbo || !info.Building->Owner
					|| ::IsTacitTrucePartner(pHouse, info.Building->Owner->ArrayIndex))
				{
					continue;
				}

				const int dFar = ::CellDistanceSq(info.Coords, farBank);
				const int dNear = ::CellDistanceSq(info.Coords, (dA <= dB) ? span.BankCenterA : span.BankCenterB);

				if (dFar <= 42 * 42 && dFar < dNear)
				{
					enemyNearFarBank = true;
					break;
				}
			}

			if (!enemyNearFarBank)
				continue;

			if (nearHutDist < bestDist || (nearHutDist == bestDist && (pBestHut == nullptr || i < bestSpan)))
			{
				bestDist = nearHutDist;
				bestSpan = i;
				pBestHut = pNearHut;
			}
		}

		outSpan = bestSpan;
		return pBestHut;
	}

	void NoteBridgeRepairWorker(HouseClass* pHouse, int spanIndex, TechnoClass* pWorker, bool dispatched) noexcept
	{
		if (!pHouse || spanIndex < 0)
			return;

		::NoteBridgeWorker(pHouse, spanIndex, pWorker, dispatched);
	}

	bool IsPassageMouthCellForV2(CellStruct cell) noexcept
	{
		return ::IsPassageMouthCell(cell);
	}

	CellStruct PickBridgeDemolitionCell(HouseClass* pHouse, CellStruct nearCell, int maxDistCells) noexcept
	{
		if (!pHouse || nearCell == CellStruct::Empty)
			return CellStruct::Empty;

		const auto demo = ::PickBridgeToDestroy(pHouse);

		if (demo.Span < 0 || demo.Cell == CellStruct::Empty)
			return CellStruct::Empty;

		const int dist = std::abs(static_cast<int>(demo.Cell.X) - static_cast<int>(nearCell.X))
			+ std::abs(static_cast<int>(demo.Cell.Y) - static_cast<int>(nearCell.Y));
		return dist <= maxDistCells ? demo.Cell : CellStruct::Empty;
	}

	bool PickBridgeDemolitionForUnitV2(HouseClass* pHouse, TechnoClass* pUnit, CellStruct& outCell, bool& outIsSeaLane) noexcept
	{
		outCell = CellStruct::Empty;
		outIsSeaLane = false;

		if (!pHouse || !pUnit || !pUnit->IsAlive || pUnit->InLimbo)
			return false;

		const auto demo = ::PickBridgeToDestroy(pHouse);

		if (demo.Span < 0 || demo.Span >= static_cast<int>(::BridgeSpans.size()) || demo.Cell == CellStruct::Empty)
			return false;

		auto const& span = ::BridgeSpans[static_cast<size_t>(demo.Span)];

		if (::BridgeDemolitionDamage(pUnit, span.Low) <= 0)
			return false;

		const bool isSeaLane = (demo.FleetZone > 1);
		outIsSeaLane = isSeaLane;

		const auto* const pType = pUnit->GetTechnoType();

		if (!pType)
			return false;

		const CellStruct uc = pUnit->GetMapCoords();
		const int dist = std::abs(static_cast<int>(demo.Cell.X) - static_cast<int>(uc.X))
			+ std::abs(static_cast<int>(demo.Cell.Y) - static_cast<int>(uc.Y));

		if (isSeaLane)
		{
			if (pType->Naval)
			{
				const int uz = ::ObjectZone(pUnit, MovementZone::Water);

				if (uz != demo.FleetZone)
					return false;

				outCell = demo.Cell;
				::NoteBridgeAction(pHouse, demo.Span, ::NeuralBridgeAction::Destroy);
				return true;
			}

			if (dist <= 28)
			{
				outCell = demo.Cell;
				::NoteBridgeAction(pHouse, demo.Span, ::NeuralBridgeAction::Destroy);
				return true;
			}

			return false;
		}

		// AmbushSpan or MoatSpan: allow nearby ground/air units (or coastal ships in range) to drop the bridge
		if (dist <= 24)
		{
			outCell = demo.Cell;
			::NoteBridgeAction(pHouse, demo.Span, ::NeuralBridgeAction::Destroy);
			return true;
		}

		return false;
	}

	bool QueryBridgeDemolitionTargetV2(HouseClass* pHouse, CellStruct& outDeckCell, BuildingClass*& outHut,
		bool& outIsLowBridge, bool& outIsSeaLane, bool& outIsAmbushOrMoat, int& outSpan) noexcept
	{
		outDeckCell = CellStruct::Empty;
		outHut = nullptr;
		outIsLowBridge = false;
		outIsSeaLane = false;
		outIsAmbushOrMoat = false;
		outSpan = -1;

		if (!pHouse || !::AreBridgesDestroyable())
			return false;

		const auto demo = ::PickBridgeToDestroy(pHouse);

		if (demo.Span < 0 || demo.Span >= static_cast<int>(::BridgeSpans.size()) || demo.Cell == CellStruct::Empty)
			return false;

		auto const& span = ::BridgeSpans[static_cast<size_t>(demo.Span)];
		const CellStruct home = ::GetHouseHomeCell(pHouse);
		const int homeZone = (home != CellStruct::Empty)
			? MapClass::Instance.GetMovementZoneType(home, MovementZone::Normal, false)
			: -1;

		outDeckCell = demo.Cell;
		outHut = ::GetBridgeHut(span, homeZone);

		if (!outHut)
			outHut = ::GetBridgeHut(span);

		outIsLowBridge = span.Low;
		outIsSeaLane = (demo.FleetZone > 1);
		outIsAmbushOrMoat = !outIsSeaLane;
		outSpan = demo.Span;
		return true;
	}

	bool CanUnitDemolishBridgeV2(TechnoClass* pUnit, BuildingClass* pHut, bool isLowBridge,
		bool& outUseHutC4, bool& outUseFakeEngHut) noexcept
	{
		outUseHutC4 = false;
		outUseFakeEngHut = false;

		if (!pUnit || !pUnit->IsAlive || pUnit->InLimbo)
			return false;

		if (pHut && pHut->IsAlive && !pHut->InLimbo && ::CanWorkBridgeFromHut(pUnit, pHut))
		{
			outUseFakeEngHut = true;
			return true;
		}

		if (pHut && pHut->IsAlive && !pHut->InLimbo && pHut->Type && pHut->Type->CanC4
			&& pUnit->WhatAmI() == AbstractType::Infantry)
		{
			auto const pInf = static_cast<InfantryClass*>(pUnit);

			if (pInf->Type && (pInf->Type->C4 || pInf->HasAbility(Ability::C4)))
			{
				outUseHutC4 = true;
				return true;
			}
		}

		return ::BridgeDemolitionDamage(pUnit, isLowBridge) > 0;
	}

	int GetBridgeDemolitionFleetZoneV2(HouseClass* pHouse) noexcept
	{
		if (!pHouse || !::AreBridgesDestroyable())
			return -1;

		const auto demo = ::PickBridgeToDestroy(pHouse);

		if (demo.Span < 0 || demo.Cell == CellStruct::Empty)
			return -1;

		return demo.FleetZone;
	}

	void NoteBridgeDemolitionOrderedV2(HouseClass* pHouse, int spanIndex) noexcept
	{
		if (!pHouse || spanIndex < 0 || spanIndex >= static_cast<int>(::BridgeSpans.size()))
			return;

		::NoteBridgeAction(pHouse, spanIndex, ::NeuralBridgeAction::Destroy);
	}

	void ExpandDestroyableLowBridgeZonesForV2(HouseClass* pHouse,
		std::vector<int>& inOutEnemyNavalZones, std::vector<std::pair<int, int>>& inOutMinBldDistByZone) noexcept
	{
		if (!pHouse || !::AreBridgesDestroyable() || ::BridgeSpans.empty())
			return;

		std::vector<std::pair<int, int>> lowLinks;

		for (auto const& span : ::BridgeSpans)
		{
			if (span.Duplicate || !span.Charted || !span.Low)
				continue;

			const int zA = ::FirstZoneOf(span.WaterSideA, MovementZone::Water);
			const int zB = ::FirstZoneOf(span.WaterSideB, MovementZone::Water);

			if (zA > 1 && zB > 1 && zA != zB)
				lowLinks.emplace_back(zA, zB);
		}

		if (lowLinks.empty())
			return;

		bool changed = true;

		for (int iter = 0; iter < 6 && changed; ++iter)
		{
			changed = false;

			for (auto const& link : lowLinks)
			{
				const int a = link.first;
				const int b = link.second;
				const bool hasA = std::find(inOutEnemyNavalZones.begin(), inOutEnemyNavalZones.end(), a) != inOutEnemyNavalZones.end();
				const bool hasB = std::find(inOutEnemyNavalZones.begin(), inOutEnemyNavalZones.end(), b) != inOutEnemyNavalZones.end();

				if (hasA && !hasB)
				{
					inOutEnemyNavalZones.push_back(b);
					changed = true;
				}
				else if (hasB && !hasA)
				{
					inOutEnemyNavalZones.push_back(a);
					changed = true;
				}

				int dA = INT32_MAX;
				int dB = INT32_MAX;
				int idxA = -1;
				int idxB = -1;

				for (int ki = 0; ki < static_cast<int>(inOutMinBldDistByZone.size()); ++ki)
				{
					if (inOutMinBldDistByZone[static_cast<size_t>(ki)].first == a)
					{
						dA = inOutMinBldDistByZone[static_cast<size_t>(ki)].second;
						idxA = ki;
					}
					else if (inOutMinBldDistByZone[static_cast<size_t>(ki)].first == b)
					{
						dB = inOutMinBldDistByZone[static_cast<size_t>(ki)].second;
						idxB = ki;
					}
				}

				if (dA < dB)
				{
					if (idxB >= 0)
						inOutMinBldDistByZone[static_cast<size_t>(idxB)].second = dA;
					else
						inOutMinBldDistByZone.emplace_back(b, dA);

					changed = true;
				}
				else if (dB < dA)
				{
					if (idxA >= 0)
						inOutMinBldDistByZone[static_cast<size_t>(idxA)].second = dB;
					else
						inOutMinBldDistByZone.emplace_back(a, dB);

					changed = true;
				}
			}
		}
	}

	int AirSortieDamageVs(AircraftClass* pAir, TechnoClass* pTarget) noexcept
	{
		return ::AirSortieDamageVs(pAir, pTarget);
	}

	int AirStrikeRiskAt(HouseClass* pHouse, CellStruct cell) noexcept
	{
		return ::AirStrikeRiskAt(pHouse, cell);
	}

	bool FlyAircraftHomeSafely(HouseClass* pHouse, AircraftClass* pAir) noexcept
	{
		return ::FlyAircraftHomeSafely(pHouse, pAir);
	}

	void WaitOnAirPad(HouseClass* pHouse, AircraftClass* pAir) noexcept
	{
		::WaitOnAirPad(pHouse, pAir);
	}

	bool AssignAirPatrolAround(HouseClass* pHouse, AircraftClass* pAir, CellStruct center) noexcept
	{
		if (!pHouse || !pAir || !::CanFlyAirPatrol(pAir))
			return false;

		if (!::HasEndlessAirLoad(pAir->Type) && pAir->Ammo < pAir->Type->Ammo)
			return false;

		CellClass* const pCell = MapClass::Instance.TryGetCellAt(center);

		if (!pCell)
			return false;

		pAir->SetTarget(nullptr);
		pAir->SetArchiveTarget(pCell);
		pAir->SetDestination(pCell, true);
		pAir->QueueMission(Mission::Area_Guard, false);
		return true;
	}

	CellClass* NearestReachableNavalCell(FootClass* pFoot, CellStruct target) noexcept
	{
		return ::NearestReachableNavalCell(pFoot, target);
	}

	bool IsOutOfNavalReach(FootClass* pFoot, CellStruct target, int rangeLeptons) noexcept
	{
		return ::IsOutOfNavalReach(pFoot, target, rangeLeptons);
	}

	bool IsBuildingInWaterForV2(const BuildingClass* pBld) noexcept
	{
		return ::IsBuildingInWater(pBld);
	}

	bool HasShoreFiringCellForV2(FootClass* pFoot, BuildingClass* pBld) noexcept
	{
		return ::ShoreFiringCell(pFoot, pBld) != nullptr;
	}

	bool OrderShoreFireForV2(FootClass* pFoot, BuildingClass* pBld) noexcept
	{
		const ::NeuralOrderPriorityScope orderPriority { ::NeuralOrderPriority::Operation };
		return ::OrderShoreFire(pFoot, pBld);
	}

	void NoteRemnantLeadsForV2(HouseClass* pHouse) noexcept
	{
		if (pHouse)
			::NoteRemnantLeads(pHouse);
	}

	std::vector<CellStruct> FindRemnantSearchCellsForV2(HouseClass* pHouse, size_t maxCells) noexcept
	{
		if (!pHouse || maxCells == 0u)
			return {};

		return ::FindRemnantSearchCells(pHouse, maxCells);
	}

	void NoteRemnantSearcherForV2(HouseClass* pHouse, const FootClass* pFoot, CellStruct place) noexcept
	{
		if (pHouse && pFoot && place != CellStruct::Empty)
			::NoteRemnantSearcher(pHouse, pFoot, place);
	}

	bool OrderWallBreach(FootClass* pFoot, CellStruct wallCell) noexcept
	{
		const ::NeuralOrderPriorityScope orderPriority { ::NeuralOrderPriority::Operation };
		return ::OrderWallBreach(pFoot, wallCell);
	}

	bool TryBreachWallAroundBuildingForV2(HouseClass* pHouse, const BuildingClass* pTarget, CellStruct& outWallCell) noexcept
	{
		outWallCell = CellStruct::Empty;

		if (!pHouse || !pTarget || !pTarget->IsAlive || pTarget->InLimbo)
			return false;

		CellStruct wall = CellStruct::Empty;
		CellStruct approach = CellStruct::Empty;
		int zone = -1;
		const int wallState = ::GetEnemyWallForPlan(pHouse, pTarget, wall, approach, zone, true);

		if (wallState != 1 || wall == CellStruct::Empty)
			return false;

		outWallCell = wall;
		std::vector<FootClass*> breakers;
		::CollectWallBreakersForPlan(pHouse, wall, zone, 4, breakers);
		int ordered = 0;

		for (auto const pBreaker : breakers)
		{
			if (!pBreaker || !NeuralAIv2::MayApplyLocalCombatReflex(pHouse, pBreaker))
				continue;

			const ::NeuralOrderPriorityScope orderPriority { ::NeuralOrderPriority::Operation };

			if (::OrderWallBreach(pBreaker, wall))
			{
				if (++ordered >= 2)
					break;
			}
		}

		return ordered > 0;
	}

	bool AdvanceSpyInfiltration(HouseClass* pHouse, InfantryClass* pSpy, BuildingClass* pTarget) noexcept
	{
		const ::NeuralOrderPriorityScope orderPriority { ::NeuralOrderPriority::Operation };
		return ::AdvancePlanSpyInfiltration(pHouse, pSpy, pTarget);
	}

	bool IsTacitTrucePartnerForV2(HouseClass* pHouse, const HouseClass* pOther) noexcept
	{
		if (!pHouse || !pOther || pOther == pHouse || pOther->IsNeutral() || pOther->ArrayIndex < 0)
			return false;

		return ::IsTacitTrucePartner(pHouse, pOther->ArrayIndex);
	}

	int GetCoalitionTargetHouseForV2(HouseClass* pHouse) noexcept
	{
		return pHouse ? ::CoalitionTargetOf(pHouse) : -1;
	}

	void NoteCoalitionWaveForV2(HouseClass* pHouse, int targetHouseIdx) noexcept
	{
		if (!pHouse || targetHouseIdx < 0 || pHouse->ArrayIndex < 0 || pHouse->ArrayIndex >= 8)
			return;

		auto& coal = ::GetMacroState(pHouse).Coalition;

		if (coal.Target >= 0 && coal.Target == targetHouseIdx)
			coal.TargetWaves++;
	}

	void FormatDiplomacyTelemetryForV2(const HouseClass* pHouse, char* coalitionBuf, size_t coalitionCap,
		char* truceBuf, size_t truceCap) noexcept
	{
		if (coalitionBuf && coalitionCap > 0u)
			std::snprintf(coalitionBuf, coalitionCap, "0,-1,-1,0,0");

		if (truceBuf && truceCap > 0u)
			truceBuf[0] = '\0';

		if (!pHouse || pHouse->ArrayIndex < 0 || pHouse->ArrayIndex >= 8)
			return;

		auto const& coal = ::GetMacroState(const_cast<HouseClass*>(pHouse)).Coalition;

		if (coalitionBuf && coalitionCap > 0u)
		{
			std::snprintf(coalitionBuf, coalitionCap, "%d,%d,%d,%d,%d",
				coal.ActiveFrames, coal.Target, coal.LastTarget, coal.Joined, coal.Declined);
		}

		if (truceBuf && truceCap > 0u)
		{
			size_t truceLen = 0u;

			for (int p = 0; p < 8 && truceLen + 24u < truceCap; ++p)
			{
				if (::IsTacitTrucePartner(const_cast<HouseClass*>(pHouse), p))
				{
					const int written = std::snprintf(truceBuf + truceLen, truceCap - truceLen, "%s[%d,%d]",
						truceLen ? "," : "", p, coal.TruceSinceFrame[p]);

					if (written > 0)
						truceLen += static_cast<size_t>(written);
				}
			}
		}
	}

	bool MaySuperweaponHitForV2(HouseClass* pHouse, CellStruct cell) noexcept
	{
		return !pHouse || ::MaySuperweaponHit(pHouse, cell);
	}

	void PublishTeamExpansionSiteForV2(HouseClass* pHouse, CellStruct site) noexcept
	{
		if (!pHouse || site == CellStruct::Empty || pHouse->ArrayIndex < 0 || pHouse->ArrayIndex >= 32)
			return;

		if (::CountBits(::TeamMaskOf(pHouse)) < 2)
			return;

		auto& report = ::TeamReports[pHouse->ArrayIndex];
		report.ExpansionSite = site;
		report.ExpansionFrame = Unsorted::CurrentFrame;
	}

	void SyncTeamBoardForV2(HouseClass* pHouse, CellStruct& outAllyHelpCell, CellStruct& outTeamTargetCell) noexcept
	{
		outAllyHelpCell = CellStruct::Empty;
		outTeamTargetCell = CellStruct::Empty;

		if (!pHouse || pHouse->Defeated || pHouse->ArrayIndex < 0 || pHouse->ArrayIndex >= 32)
			return;

		auto* const pBoard = ::GetTeamBoard(pHouse);

		if (!pBoard)
			return;

		auto& board = *pBoard;
		const int self = pHouse->ArrayIndex;
		const int now = Unsorted::CurrentFrame;
		auto& report = ::TeamReports[self];

		int idleVeh = 0;
		int idleInf = 0;
		int idleVal = 0;
		int sumX = 0;
		int sumY = 0;

		for (auto const pUnit : UnitClass::Array)
		{
			if (!pUnit || pUnit->Owner != pHouse || !pUnit->IsAlive || pUnit->InLimbo || !pUnit->Type
				|| pUnit->Type->Naval || pUnit->Type->Harvester || pUnit->Type->ResourceGatherer
				|| pUnit->Type->DeploysInto || !NeuralAIv2::MayApplyLocalCombatReflex(pHouse, pUnit))
			{
				continue;
			}

			const int val = ::GetCombatValueOfType(pUnit->Type, false);

			if (val <= 0)
				continue;

			idleVeh++;
			idleVal += val;
			const CellStruct uc = pUnit->GetMapCoords();
			sumX += uc.X;
			sumY += uc.Y;
		}

		for (auto const pInf : InfantryClass::Array)
		{
			if (!pInf || pInf->Owner != pHouse || !pInf->IsAlive || pInf->InLimbo || !pInf->Type
				|| pInf->Type->Engineer || pInf->Type->Infiltrate || pInf->Type->VehicleThief
				|| !NeuralAIv2::MayApplyLocalCombatReflex(pHouse, pInf))
			{
				continue;
			}

			const int val = ::GetCombatValueOfType(pInf->Type, false);

			if (val <= 0)
				continue;

			idleInf++;
			idleVal += val / 2;
		}

		const CellStruct homeCell = ::GetHouseHomeCell(pHouse);
		report.Frame = now;
		report.IdleUnits = idleVeh;
		report.IdleInfantry = idleInf;
		report.MinWave = 4;
		report.IdleValue = idleVal;
		report.ArmyCell = idleVeh > 0
			? CellStruct { static_cast<short>(sumX / idleVeh), static_cast<short>(sumY / idleVeh) }
			: homeCell;

		::RefreshHelpRequest(pHouse, pHouse);
		::AdvanceTeamBoard(pHouse, board, now);

		const int requester = board.HelpAnswer[self];

		if (requester >= 0 && ::IsHelpActive(requester, now))
			outAllyHelpCell = ::TeamReports[requester].HelpCell;

		if (auto const pTarget = ::ResolveTeamTarget(pHouse, board.MemberTargetID[self] ? board.MemberTargetID[self] : board.TargetID))
			outTeamTargetCell = pTarget->GetMapCoords();
	}

	CellStruct ScoutStandoffCell(HouseClass* pHouse, CellStruct target, CellStruct home) noexcept
	{
		return ::ScoutStandoffCell(pHouse, target, home);
	}

	void SendScoutHome(HouseClass* pHouse, FootClass* pFoot) noexcept
	{
		const ::NeuralOrderPriorityScope orderPriority { ::NeuralOrderPriority::Operation };
		::SendScoutHome(pHouse, pFoot);
	}

	bool CanBuildUnderHumanRules(HouseClass* pHouse, TechnoTypeClass* pType) noexcept
	{
		return ::CanBuildUnderHumanRules(pHouse, pType);
	}

	bool HasBuildableWaterNearBase(HouseClass* pHouse) noexcept
	{
		if (!pHouse)
			return false;

		if (pHouse->NumShipyards > 0)
			return true;

		std::vector<CellStruct> anchors;
		anchors.reserve(24);

		for (auto const pCy : pHouse->ConYards)
		{
			if (!pCy || !pCy->IsAlive || pCy->InLimbo)
				continue;

			const CellStruct bc = pCy->GetMapCoords();
			bool tooClose = false;

			for (size_t i = 0; i < anchors.size(); ++i)
			{
				if (std::abs(anchors[i].X - bc.X) + std::abs(anchors[i].Y - bc.Y) < 8)
				{
					tooClose = true;
					break;
				}
			}

			if (!tooClose)
				anchors.push_back(bc);
		}

		for (size_t ai = 0; ai < anchors.size(); ++ai)
		{
			const CellStruct anchor = anchors[ai];

			for (int dy = -22; dy <= 22; dy += 2)
			{
				for (int dx = -22; dx <= 22; dx += 2)
				{
					if (dx * dx + dy * dy > 22 * 22)
						continue;

					const CellStruct wc { static_cast<short>(anchor.X + dx), static_cast<short>(anchor.Y + dy) };
					auto const pCell = MapClass::Instance.TryGetCellAt(wc);

					if (pCell && pCell->LandType == LandType::Water && ::IsUsefulWaterCell(wc))
						return true;
				}
			}
		}

		const size_t firstExtraIdx = anchors.size();

		for (auto const pBld : pHouse->Buildings)
		{
			if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type
				|| pBld->Type->Insignificant || pBld->Type->InvisibleInGame)
			{
				continue;
			}

			if (!pBld->Type->BaseNormal && !pBld->Type->ConstructionYard
				&& !BuildingTypeExt::IsAIBaseNormal(pBld->Type))
			{
				continue;
			}

			const CellStruct bc = pBld->GetMapCoords();
			bool tooClose = false;

			for (size_t i = 0; i < anchors.size(); ++i)
			{
				if (std::abs(anchors[i].X - bc.X) + std::abs(anchors[i].Y - bc.Y) < 8)
				{
					tooClose = true;
					break;
				}
			}

			if (!tooClose)
				anchors.push_back(bc);
		}

		if (anchors.empty())
		{
			const CellStruct fallback = pHouse->GetBaseCenter();

			if (fallback != CellStruct::Empty)
				anchors.push_back(fallback);
		}

		for (size_t ai = firstExtraIdx; ai < anchors.size(); ++ai)
		{
			const CellStruct anchor = anchors[ai];

			for (int dy = -22; dy <= 22; dy += 2)
			{
				for (int dx = -22; dx <= 22; dx += 2)
				{
					if (dx * dx + dy * dy > 22 * 22)
						continue;

					const CellStruct wc { static_cast<short>(anchor.X + dx), static_cast<short>(anchor.Y + dy) };
					auto const pCell = MapClass::Instance.TryGetCellAt(wc);

					if (pCell && pCell->LandType == LandType::Water && ::IsUsefulWaterCell(wc))
						return true;
				}
			}
		}

		return false;
	}

	CellStruct FindNearestCoastalBeachheadAnchorForV2(HouseClass* pHouse) noexcept
	{
		if (!pHouse)
			return CellStruct::Empty;

		CellStruct primaryOrigin = CellStruct::Empty;
		int primaryZone = -1;

		for (auto const pCy : pHouse->ConYards)
		{
			if (!pCy || !pCy->IsAlive || pCy->InLimbo)
				continue;

			const CellStruct cyc = pCy->GetMapCoords();
			const int z = MapClass::Instance.GetMovementZoneType(cyc, MovementZone::Normal, pCy->OnBridge);

			if (z > 1)
			{
				primaryOrigin = cyc;
				primaryZone = z;
				break;
			}
		}

		if (primaryZone <= 1)
		{
			const CellStruct baseCenter = pHouse->GetBaseCenter();

			if (baseCenter != CellStruct::Empty && MapClass::Instance.CoordinatesLegal(baseCenter))
			{
				const int z = MapClass::Instance.GetMovementZoneType(baseCenter, MovementZone::Normal, false);

				if (z > 1)
				{
					primaryOrigin = baseCenter;
					primaryZone = z;
				}
			}
		}

		if (primaryZone <= 1)
		{
			for (auto const pBld : pHouse->Buildings)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type
					|| pBld->Type->Insignificant || pBld->Type->InvisibleInGame)
				{
					continue;
				}

				if (!pBld->Type->BaseNormal && !pBld->Type->ConstructionYard
					&& !BuildingTypeExt::IsAIBaseNormal(pBld->Type))
				{
					continue;
				}

				const CellStruct bc = pBld->GetMapCoords();
				const int z = MapClass::Instance.GetMovementZoneType(bc, MovementZone::Normal, pBld->OnBridge);

				if (z > 1)
				{
					primaryOrigin = bc;
					primaryZone = z;
					break;
				}
			}
		}

		if (primaryOrigin == CellStruct::Empty || primaryZone <= 1)
			return CellStruct::Empty;

		std::vector<CellStruct> ownAnchors;
		ownAnchors.reserve(32);
		ownAnchors.push_back(primaryOrigin);
		int minX = primaryOrigin.X;
		int maxX = primaryOrigin.X;
		int minY = primaryOrigin.Y;
		int maxY = primaryOrigin.Y;

		for (auto const pBld : pHouse->Buildings)
		{
			if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type
				|| pBld->Type->Insignificant || pBld->Type->InvisibleInGame)
			{
				continue;
			}

			if (!pBld->Type->BaseNormal && !pBld->Type->ConstructionYard
				&& !BuildingTypeExt::IsAIBaseNormal(pBld->Type))
			{
				continue;
			}

			const CellStruct bc = pBld->GetMapCoords();

			if (MapClass::Instance.GetMovementZoneType(bc, MovementZone::Normal, pBld->OnBridge) != primaryZone)
				continue;

			bool tooClose = false;

			for (size_t i = 0; i < ownAnchors.size(); ++i)
			{
				if (std::abs(ownAnchors[i].X - bc.X) + std::abs(ownAnchors[i].Y - bc.Y) < 6)
				{
					tooClose = true;
					break;
				}
			}

			if (!tooClose)
			{
				ownAnchors.push_back(bc);

				if (bc.X < minX)
					minX = bc.X;

				if (bc.X > maxX)
					maxX = bc.X;

				if (bc.Y < minY)
					minY = bc.Y;

				if (bc.Y > maxY)
					maxY = bc.Y;
			}
		}

		constexpr int ScanMargin = 112;
		const int yStart = std::max(2, minY - ScanMargin);
		const int yEnd = maxY + ScanMargin;
		const int xStart = std::max(2, minX - ScanMargin);
		const int xEnd = maxX + ScanMargin;

		CellStruct bestCell = CellStruct::Empty;
		int bestCost = INT_MAX;

		for (int cy = yStart; cy <= yEnd; cy += 2)
		{
			for (int cx = xStart; cx <= xEnd; cx += 2)
			{
				const CellStruct cand { static_cast<short>(cx), static_cast<short>(cy) };

				if (!MapClass::Instance.CoordinatesLegal(cand))
					continue;

				auto const pCell = MapClass::Instance.TryGetCellAt(cand);

				if (!pCell || pCell->GetBuilding() != nullptr || pCell->GetTerrain(false) != nullptr
					|| pCell->LandType == LandType::Water || pCell->LandType == LandType::Beach
					|| pCell->LandType == LandType::Rock || pCell->LandType == LandType::Wall
					|| pCell->ContainsBridge())
				{
					continue;
				}

				if (MapClass::Instance.GetMovementZoneType(cand, MovementZone::Normal, false) != primaryZone)
					continue;

				if (!pCell->IsClearToMove(SpeedType::Track, true, true, -1, MovementZone::Normal, -1, false))
					continue;

				int minOwnDist = INT_MAX;

				for (size_t i = 0; i < ownAnchors.size(); ++i)
				{
					const int d = std::abs(cx - ownAnchors[i].X) + std::abs(cy - ownAnchors[i].Y);

					if (d < minOwnDist)
						minOwnDist = d;
				}

				bool clear2x2 = true;

				for (int fy = 0; fy <= 1 && clear2x2; ++fy)
				{
					for (int fx = 0; fx <= 1; ++fx)
					{
						if (fx == 0 && fy == 0)
							continue;

						const CellStruct fc { static_cast<short>(cx + fx), static_cast<short>(cy + fy) };

						if (!MapClass::Instance.CoordinatesLegal(fc))
						{
							clear2x2 = false;
							break;
						}

						auto const pFC = MapClass::Instance.TryGetCellAt(fc);

						if (!pFC || pFC->GetBuilding() != nullptr || pFC->GetTerrain(false) != nullptr
							|| pFC->LandType == LandType::Water || pFC->LandType == LandType::Beach
							|| pFC->LandType == LandType::Rock || pFC->LandType == LandType::Wall
							|| pFC->ContainsBridge()
							|| MapClass::Instance.GetMovementZoneType(fc, MovementZone::Normal, false) != primaryZone)
						{
							clear2x2 = false;
							break;
						}
					}
				}

				const int baseCost = minOwnDist * 12 + (clear2x2 ? 0 : 120);

				if (baseCost >= bestCost)
					continue;

				bool hasNearbyUsefulWater = false;

				for (int dy = -6; dy <= 6 && !hasNearbyUsefulWater; ++dy)
				{
					for (int dx = -6; dx <= 6; ++dx)
					{
						if (dx * dx + dy * dy > 36)
							continue;

						const CellStruct wc { static_cast<short>(cx + dx), static_cast<short>(cy + dy) };
						auto const pWC = MapClass::Instance.TryGetCellAt(wc);

						if (pWC && pWC->LandType == LandType::Water && ::IsUsefulWaterCell(wc))
						{
							hasNearbyUsefulWater = true;
							break;
						}
					}
				}

				if (!hasNearbyUsefulWater)
					continue;

				const int threat = std::max(0, ::VisibleEnemyThreatNear(pHouse, cand, 10));
				const int totalCost = baseCost + threat;

				if (totalCost < bestCost
					|| (totalCost == bestCost && (cand.Y < bestCell.Y || (cand.Y == bestCell.Y && cand.X < bestCell.X))))
				{
					bestCost = totalCost;
					bestCell = cand;
				}
			}
		}

		return bestCell;
	}

	bool IsUsefulWaterCellForV2(CellStruct cell) noexcept
	{
		return ::IsUsefulWaterCell(cell);
	}

	bool CanPlaceNavalBuildingNow(HouseClass* pHouse, BuildingTypeClass* pBld) noexcept
	{
		if (!pHouse || !pBld)
			return false;

		return ::CachedTetrisBuildCell(pHouse, pBld) != CellStruct::Empty;
	}

	CellStruct GetPlannedNavalBuildCellForV2(HouseClass* pHouse, BuildingTypeClass* pBld) noexcept
	{
		if (!pHouse || !pBld)
			return CellStruct::Empty;

		return ::CachedTetrisBuildCell(pHouse, pBld);
	}

	bool IsCaptureSiteWaitingForV2(HouseClass* pHouse) noexcept
	{
		return pHouse && ::IsCaptureSiteWaiting(pHouse);
	}

	bool IsProductionBanned(HouseClass* pHouse, int banQueue, int typeIdx) noexcept
	{
		return ::IsProductionBanned(pHouse, banQueue, typeIdx);
	}

	void BanProductionType(HouseClass* pHouse, int banQueue, TechnoTypeClass* pType, int banFrames, const char* reason) noexcept
	{
		if (pHouse && pType)
			::BanProductionPick(pHouse, pType, banQueue, banFrames, reason);
	}

	void WatchUndeliveredPick(HouseClass* pHouse, TechnoTypeClass* pType, int factories) noexcept
	{
		::WatchUndeliveredPick(pHouse, pType, factories);
	}

	int GetFactoryCategoryCap(HouseClass* pHouse, int category) noexcept
	{
		return ::GetFactoryCategoryCap(pHouse, category);
	}

	bool SellFactoriesOverDifficultyCap(HouseClass* pHouse) noexcept
	{
		std::vector<DWORD> noStones;
		return ::SellFactoriesOverDifficultyCap(pHouse, CellStruct::Empty, noStones);
	}

	void UpdateUnitTierCapForV2(HouseClass* pHouse) noexcept
	{
		if (pHouse)
			::UpdateUnitTierCap(pHouse);
	}

	bool IsUnitTierAllowedForV2(HouseClass* pHouse, TechnoTypeClass* pType) noexcept
	{
		return pHouse && pType && ::IsUnitTierAllowed(pHouse, pType);
	}

	int GetCounterBonusForV2(HouseClass* pHouse, const TechnoTypeClass* pType, bool& outUnderAttack) noexcept
	{
		outUnderAttack = false;

		if (!pHouse || !pType || !HouseExt::Fetch(pHouse))
			return 0;

		auto const& macro = ::GetMacroState(pHouse);
		outUnderAttack = macro.CounterUnderAttack;
		auto const it = macro.CounterBonus.find(pType);
		return it != macro.CounterBonus.end() ? it->second : 0;
	}

	bool IsCellWatchedByKnownCloakDetectorForV2(HouseClass* pHouse, CellStruct cell, int marginCells) noexcept
	{
		if (!pHouse || cell == CellStruct::Empty)
			return false;

		for (auto const& detector : ::GetKnownDisguiseDetectors(pHouse))
		{
			if (detector.CloakReach > 0
				&& detector.Cell.DistanceFrom(cell) <= static_cast<double>(detector.CloakReach + marginCells))
			{
				return true;
			}
		}

		return false;
	}

	int CountKnownCloakDetectorsNearForV2(HouseClass* pHouse, CellStruct cell, int radiusCells) noexcept
	{
		if (!pHouse || cell == CellStruct::Empty)
			return 0;

		int count = 0;

		for (auto const& detector : ::GetKnownDisguiseDetectors(pHouse))
		{
			if (detector.CloakReach > 0
				&& detector.Cell.DistanceFrom(cell) <= static_cast<double>(detector.CloakReach + radiusCells))
			{
				++count;
			}
		}

		return count;
	}
} // namespace NeuralAIv1Muscles

namespace NeuralAIv2
{
	bool IsBuildingPlacementOnCooldownForV2(const HouseClass* pHouse, int bldTypeIdx) noexcept
	{
		if (!pHouse || bldTypeIdx < 0)
			return false;

		auto const& cooldownMap = ::GetMacroState(const_cast<HouseClass*>(pHouse)).BuildingPlacementCooldownUntilFrame;
		auto const it = cooldownMap.find(bldTypeIdx);
		return it != cooldownMap.end() && Unsorted::CurrentFrame < it->second;
	}
} // namespace NeuralAIv2
