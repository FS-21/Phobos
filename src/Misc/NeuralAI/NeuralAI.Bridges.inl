// NeuralAI.Bridges.inl: Bridge planner: map catalog of bridges linked to repair huts, what each
// house has seen of them, and which bridge to destroy or repair (sea lanes, fleet blocks, ground
// routes, moats and ambushes).
// Part of NeuralAI.cpp (included in order; one translation unit).

namespace
{
	// Low bridge overlays: the same ranges the game uses to link a repair hut to its bridge.
	bool IsLowBridgeOverlay(int overlayIndex)
	{
		return (overlayIndex >= 74 && overlayIndex <= 101) || (overlayIndex >= 205 && overlayIndex <= 232);
	}

	enum class NeuralBridgeDeck : int
	{
		None = 0,
		Low = 1, // ships cannot pass while it stands
		High = 2
	};

	NeuralBridgeDeck GetBridgeDeck(const CellClass* pCell)
	{
		if (!pCell)
			return NeuralBridgeDeck::None;

		if (IsLowBridgeOverlay(pCell->OverlayTypeIndex))
			return NeuralBridgeDeck::Low;

		return pCell->ContainsBridgeEx() ? NeuralBridgeDeck::High : NeuralBridgeDeck::None;
	}

	// A bridge linked to a repair hut, charted from the map while it stands. Cells are kept, not
	// zone numbers: the game renumbers the movement zones whenever a bridge falls or is repaired.
	struct NeuralBridgeSpan
	{
		CellStruct HutCell { CellStruct::Empty };
		std::vector<CellStruct> OtherHutCells {}; // huts of the same bridge on the other bank
		CellStruct Center { CellStruct::Empty };
		std::vector<CellStruct> Deck {};
		std::vector<CellStruct> WaterSideA {};
		std::vector<CellStruct> WaterSideB {};
		std::vector<CellStruct> BankA {};
		std::vector<CellStruct> BankB {};
		CellStruct WaterCenterA { CellStruct::Empty };
		CellStruct WaterCenterB { CellStruct::Empty };
		CellStruct BankCenterA { CellStruct::Empty };
		CellStruct BankCenterB { CellStruct::Empty };
		bool Low { false };
		bool Charted { false }; // false while the bridge has never been seen standing
		int Broken { -1 }; // map state at the last check, to log when it changes
		int ChangeFrame { -1 }; // when it last changed, to log the zones once they settle
		bool Duplicate { false }; // a second hut of an already charted bridge
	};

	enum class NeuralBridgeAction : int
	{
		None = 0,
		Destroy = 1,
		Repair = 2
	};

	// What one house knows about one bridge: only what its own and allied units have seen.
	struct NeuralBridgeKnowledge
	{
		int Known { -1 }; // -1 never seen, 0 standing, 1 broken
		int SeenFrame { -1 };
		NeuralBridgeAction LastAction { NeuralBridgeAction::None };
		int LastActionFrame { -100000 };
		DWORD WorkerID { 0 }; // engineer sent to the hut
		int WorkerFrame { -100000 };
		int BlockedUntilFrame { -1 }; // the hut could not be reached
	};

	struct NeuralBridgeHouseState
	{
		std::vector<NeuralBridgeKnowledge> Spans {};
		int SeaLaneSpan { -1 }; // standing low bridge between our fleet and its targets
		int SeaLaneFleetZone { -1 };
		int FleetBlockSpan { -1 }; // broken low bridge an enemy fleet is about to cross
		int RouteSpan { -1 }; // broken bridge whose repair links our base to known enemies
		int MoatSpan { -1 }; // standing bridge a stronger enemy force is about to cross
		int AmbushSpan { -1 }; // standing bridge with enemies on its deck
		CellStruct AmbushCell { CellStruct::Empty };
		int AmbushCount { 0 };
		int KnownBroken { 0 };
	};

	// Opposite actions on the same bridge wait this long, so the AI never flips a bridge back
	// and forth.
	constexpr int BridgeActionCooldownFrames = 2700;

	std::vector<NeuralBridgeSpan> BridgeSpans;
	std::unordered_map<int, int> BridgeDeckOwner; // deck cell index -> span index
	int BridgeCatalogFrame = -1;
	int BridgeChartRetryFrame = 0;
	std::array<NeuralBridgeHouseState, 32> BridgeStates {};

	int BridgeCellIndex(const CellStruct& cell)
	{
		return (static_cast<int>(cell.Y) << 9) + cell.X;
	}

	// Passage mouths: open ground within PassageMouthSteps steps (8 directions, over open ground
	// only) of the land at either end of a charted bridge, or of a tunnel tube's entry or exit cell.
	// Buildings stay off it and idle units are moved out of it, so the traffic of a base never has
	// to squeeze past them to reach the passage (match #8920: a house walled in the mouth of its own
	// bridge and held 15 to 27 units there for the rest of the match). Map state only, the same for
	// every house.
	constexpr int PassageMouthSteps = 5;
	constexpr int PassageGridSide = 512;
	std::vector<uint8_t> PassageMouthGrid;
	int PassageMouthSpans = -1; // charted bridges the grid was drawn for

	// Ground a vehicle can stand on once whatever is on it moves away: not water, and either under
	// a building (buildable ground) or clear for a tracked vehicle.
	bool IsOpenGroundCell(CellClass* pCell)
	{
		return pCell && pCell->LandType != LandType::Water
			&& (pCell->GetBuilding() || pCell->IsClearToMove(SpeedType::Track, true, true, -1, MovementZone::Normal, -1, false));
	}

	// The same per cell, remembered OpenGroundCacheFrames (0 not asked yet, 1 open, 2 closed): the
	// ground does not change, and building placement asks it for every candidate cell.
	constexpr int OpenGroundCacheFrames = 4500;
	std::vector<uint8_t> OpenGroundGrid;
	int OpenGroundFrame = -1;

	bool IsOpenGroundAt(const CellStruct& cell)
	{
		if (cell.X < 0 || cell.Y < 0 || cell.X >= PassageGridSide || cell.Y >= PassageGridSide)
			return false;

		const int now = Unsorted::CurrentFrame;

		if (OpenGroundGrid.empty() || now < OpenGroundFrame || now - OpenGroundFrame >= OpenGroundCacheFrames)
		{
			OpenGroundGrid.assign(PassageGridSide * PassageGridSide, 0);
			OpenGroundFrame = now;
		}

		uint8_t& known = OpenGroundGrid[(static_cast<int>(cell.Y) << 9) + cell.X];

		if (known == 0)
			known = (MapClass::Instance.CoordinatesLegal(cell) && IsOpenGroundCell(MapClass::Instance.TryGetCellAt(cell))) ? 1 : 2;

		return known == 1;
	}

	bool IsPassageMouthCell(const CellStruct& cell)
	{
		return !PassageMouthGrid.empty() && cell.X >= 0 && cell.Y >= 0 && cell.X < PassageGridSide && cell.Y < PassageGridSide
			&& PassageMouthGrid[BridgeCellIndex(cell)] != 0;
	}

	// The door row of a war factory (user approved, 2026-11-21, «las 4 letras x favor»): from its door to
	// its exit cell and one past it, the row where Phobos links an idle vehicle of the owner back to the
	// factory after each unload (BuildingExt::KickOutStuckUnits) and unloads it again, so the next
	// production waits (matches #13624..#13641).
	void GetFactoryDoorCells(const BuildingClass* pBld, std::vector<CellStruct>& cells)
	{
		cells.clear();

		if (!pBld || !pBld->Type || !pBld->Type->WeaponsFactory || pBld->Type->Naval)
			return;

		CoordStruct exit = CoordStruct::Empty;
		pBld->GetExitCoords(&exit, 0);
		const CellStruct exitCell = CellClass::Coord2Cell(exit);
		const short door = static_cast<short>(pBld->Location.X / Unsorted::LeptonsPerCell + pBld->Type->GetFoundationWidth() - 2);
		const short from = std::min(door, exitCell.X);
		const short to = static_cast<short>(std::max(door, exitCell.X) + 1);

		for (short x = from; x <= to; ++x)
			cells.push_back(CellStruct { x, exitCell.Y });
	}

	// Whether a cell is in the door row of a war factory standing on the map (GetFactoryDoorCells), from
	// one list per frame.
	bool IsFactoryDoorCell(const CellStruct& cell)
	{
		static std::vector<CellStruct> doorCells;
		static int doorFrame = -1;
		static int doorSerial = -1;

		if (doorFrame != Unsorted::CurrentFrame || doorSerial != NeuralMatchSerial)
		{
			doorFrame = Unsorted::CurrentFrame;
			doorSerial = NeuralMatchSerial;
			doorCells.clear();
			std::vector<CellStruct> row;

			for (auto const pBld : BuildingClass::Array)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || !pBld->Type->WeaponsFactory || pBld->Type->Naval)
					continue;

				GetFactoryDoorCells(pBld, row);
				doorCells.insert(doorCells.end(), row.begin(), row.end());
			}
		}

		return std::find(doorCells.begin(), doorCells.end(), cell) != doorCells.end();
	}

	bool IsFootprintOnPassageMouth(const CellStruct& topLeft, int width, int height)
	{
		if (PassageMouthGrid.empty())
			return false;

		for (int fy = 0; fy < height; ++fy)
		{
			for (int fx = 0; fx < width; ++fx)
			{
				if (IsPassageMouthCell(CellStruct { static_cast<short>(topLeft.X + fx), static_cast<short>(topLeft.Y + fy) }))
					return true;
			}
		}

		return false;
	}

	bool IsBridgeOrTubeCell(const CellClass* pCell);

	// Does a building on this footprint leave a lane of one cell on a passage mouth? A mouth cell
	// beside the footprint (in one of the 4 directions) that units pass, whose next cell the same way
	// is closed (a building, or ground no unit passes): what comes off the bridge or out of the tube
	// has one cell to pass the building there, and traffic both ways holds it (match #36055, Skull
	// Islands: a slave miner deployed next to the end of a bridge left its way out one cell wide, and
	// 11 to 30 units stood there for 14000 frames). A gap of two cells is left alone. Map state only.
	bool FootprintLeavesLaneOnPassageMouth(const CellStruct& topLeft, int width, int height)
	{
		if (PassageMouthGrid.empty())
			return false;

		auto const passes = [](const CellStruct& cell)
		{
			auto const pCell = MapClass::Instance.CoordinatesLegal(cell) ? MapClass::Instance.TryGetCellAt(cell) : nullptr;

			return pCell && !pCell->GetBuilding() && (IsBridgeOrTubeCell(pCell) || IsOpenGroundCell(pCell));
		};

		constexpr int DirX[4] = { 1, -1, 0, 0 };
		constexpr int DirY[4] = { 0, 0, 1, -1 };

		for (int j = 0; j < height; ++j)
		{
			for (int i = 0; i < width; ++i)
			{
				for (int d = 0; d < 4; ++d)
				{
					const int gapI = i + DirX[d];
					const int gapJ = j + DirY[d];

					if (gapI >= 0 && gapI < width && gapJ >= 0 && gapJ < height)
						continue;

					const CellStruct gap { static_cast<short>(topLeft.X + gapI), static_cast<short>(topLeft.Y + gapJ) };

					if (!IsPassageMouthCell(gap))
						continue;

					const CellStruct beyond { static_cast<short>(gap.X + DirX[d]), static_cast<short>(gap.Y + DirY[d]) };

					if (passes(gap) && !passes(beyond))
						return true;
				}
			}
		}

		return false;
	}

	// A footprint that stands on a passage mouth or leaves a lane of one cell on one.
	bool FootprintBlocksPassageMouth(const CellStruct& topLeft, int width, int height)
	{
		return IsFootprintOnPassageMouth(topLeft, width, height) || FootprintLeavesLaneOnPassageMouth(topLeft, width, height);
	}

	// Does a building on this footprint cut the ground around it? The box LandWayCheckCells around
	// the footprint is walked twice: with the footprint open (its open ground) and with it closed.
	// Other buildings, closed ground and steps no unit climbs (more than one level, or one level
	// with no slope on the lower cell) close the way in both walks. It cuts the ground when two open
	// cells on the edge of the box meet in the first walk and not in the second: what passes there
	// would have to find a way around beyond the box. Works for a planned building (its cells free
	// now) and for a standing one (its cells under it are open ground). With twoWay a way only counts
	// through cells of a walkable 2x2 square, where two units pass side by side: the building must
	// not leave what passes there a lane of one cell (user: roads with traffic both ways).
	bool FootprintCutsLandWay(const CellStruct& topLeft, int width, int height, bool twoWay)
	{
		const int margin = LandWayCheckCells;
		const int boxW = width + 2 * margin;
		const int boxH = height + 2 * margin;

		if (width <= 0 || height <= 0 || boxW > LandWayBoxMaxCells || boxH > LandWayBoxMaxCells)
			return false;

		constexpr int BoxCells = LandWayBoxMaxCells * LandWayBoxMaxCells;
		// 0 closed, 1 open, 2 open ground of the footprint.
		std::array<uint8_t, BoxCells> ground {};
		std::array<char, BoxCells> level {};
		std::array<bool, BoxCells> slope {};

		for (int j = 0; j < boxH; ++j)
		{
			for (int i = 0; i < boxW; ++i)
			{
				const int idx = j * boxW + i;
				const CellStruct cell { static_cast<short>(topLeft.X - margin + i), static_cast<short>(topLeft.Y - margin + j) };
				auto const pCell = MapClass::Instance.CoordinatesLegal(cell) ? MapClass::Instance.TryGetCellAt(cell) : nullptr;
				const bool inFootprint = i >= margin && i < margin + width && j >= margin && j < margin + height;

				if (!pCell || !IsOpenGroundAt(cell) || (!inFootprint && pCell->GetBuilding()))
					continue;

				ground[idx] = inFootprint ? 2 : 1;
				level[idx] = pCell->Level;
				slope[idx] = pCell->SlopeIndex != 0;
			}
		}

		// Can a unit step between two cells of the box (both walkable in this walk)?
		auto const canStep = [&](int a, int b)
		{
			const int diff = std::abs(level[a] - level[b]);

			return diff == 0 || (diff == 1 && slope[level[a] < level[b] ? a : b]);
		};

		constexpr int DirX[8] = { 1, 0, -1, 0, 1, -1, -1, 1 };
		constexpr int DirY[8] = { 0, 1, 0, -1, 1, 1, -1, -1 };
		std::array<int16_t, BoxCells> before {};
		std::array<int16_t, BoxCells> after {};
		std::array<int16_t, BoxCells> queue {};

		// Labels every cell a unit passes with its piece of ground; -1 for the others.
		auto const label = [&](std::array<int16_t, BoxCells>& labels, bool footprintOpen)
		{
			auto const open = [&](int idx) { return ground[idx] == 1 || (footprintOpen && ground[idx] == 2); };
			std::array<bool, BoxCells> passes {};

			for (int idx = 0; idx < boxW * boxH; ++idx)
				passes[idx] = !twoWay && open(idx);

			if (twoWay)
			{
				for (int j = 0; j + 1 < boxH; ++j)
				{
					for (int i = 0; i + 1 < boxW; ++i)
					{
						const int a = j * boxW + i;
						const int b = a + 1;
						const int c = a + boxW;
						const int d = c + 1;

						if (open(a) && open(b) && open(c) && open(d) && canStep(a, b) && canStep(a, c) && canStep(b, d) && canStep(c, d))
							passes[a] = passes[b] = passes[c] = passes[d] = true;
					}
				}
			}

			auto const walkable = [&](int idx) { return passes[idx]; };
			labels.fill(-1);
			int16_t pieces = 0;

			for (int start = 0; start < boxW * boxH; ++start)
			{
				if (labels[start] >= 0 || !walkable(start))
					continue;

				int head = 0;
				int tail = 0;
				queue[tail++] = static_cast<int16_t>(start);
				labels[start] = pieces;

				while (head < tail)
				{
					const int idx = queue[head++];
					const int x = idx % boxW;
					const int y = idx / boxW;

					for (int d = 0; d < 8; ++d)
					{
						const int nx = x + DirX[d];
						const int ny = y + DirY[d];

						if (nx < 0 || ny < 0 || nx >= boxW || ny >= boxH)
							continue;

						const int next = ny * boxW + nx;

						if (labels[next] >= 0 || !walkable(next) || !canStep(idx, next))
							continue;

						// A diagonal step needs both side cells open and level with its ends.
						if (d >= 4)
						{
							const int sideA = y * boxW + nx;
							const int sideB = ny * boxW + x;

							if (!walkable(sideA) || !walkable(sideB) || !canStep(idx, sideA) || !canStep(sideA, next)
								|| !canStep(idx, sideB) || !canStep(sideB, next))
							{
								continue;
							}
						}

						labels[next] = pieces;
						queue[tail++] = static_cast<int16_t>(next);
					}
				}

				++pieces;
			}

			return pieces;
		};

		const int piecesBefore = label(before, true);
		label(after, false);

		// The piece each piece of the open walk fell into on the edge of the box, in the closed walk.
		std::array<int16_t, BoxCells> edgePiece {};
		std::fill(edgePiece.begin(), edgePiece.begin() + piecesBefore, static_cast<int16_t>(-1));

		for (int j = 0; j < boxH; ++j)
		{
			for (int i = 0; i < boxW; ++i)
			{
				if (i != 0 && j != 0 && i != boxW - 1 && j != boxH - 1)
					continue;

				const int idx = j * boxW + i;

				// The edge stays out of reach of the footprint and of its 2x2 squares: a cell that passes
				// in the open walk passes in the closed one too.
				if (ground[idx] != 1 || before[idx] < 0 || after[idx] < 0)
					continue;

				int16_t& seen = edgePiece[before[idx]];

				if (seen < 0)
					seen = after[idx];
				else if (seen != after[idx])
					return true;
			}
		}

		return false;
	}

	int CellDistanceSq(const CellStruct& a, const CellStruct& b)
	{
		const int dx = a.X - b.X;
		const int dy = a.Y - b.Y;

		return dx * dx + dy * dy;
	}

	CellStruct AverageCell(const std::vector<CellStruct>& cells)
	{
		if (cells.empty())
			return CellStruct::Empty;

		int sumX = 0;
		int sumY = 0;

		for (auto const& cell : cells)
		{
			sumX += cell.X;
			sumY += cell.Y;
		}

		const int count = static_cast<int>(cells.size());

		return CellStruct { static_cast<short>(sumX / count), static_cast<short>(sumY / count) };
	}

	// First valid zone among a list of cells (zones 0 and 1 are not places a unit can stand on).
	int FirstZoneOf(const std::vector<CellStruct>& cells, MovementZone movementZone)
	{
		for (auto const& cell : cells)
		{
			const int zone = MapClass::Instance.GetMovementZoneType(cell, movementZone, false);

			if (zone > 1)
				return zone;
		}

		return -1;
	}

	bool AreBridgesDestroyable()
	{
		if (RulesClass::Instance && RulesClass::Instance->BridgeStrength >= 1000000)
			return false;

		if (SessionClass::Instance.GameMode == GameMode::Campaign)
			return ScenarioClass::Instance && ScenarioClass::Instance->SpecialFlags.DestroyableBridges;

		return GameModeOptionsClass::Instance.BridgeDestruction;
	}

	BuildingClass* GetBridgeHutAt(const CellStruct& cell)
	{
		auto const pCell = MapClass::Instance.TryGetCellAt(cell);
		auto const pBld = pCell ? pCell->GetBuilding() : nullptr;

		if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || !pBld->Type->BridgeRepairHut)
			return nullptr;

		return pBld;
	}

	// The bridge's hut on the given ground zone if it has one there, else its first hut.
	BuildingClass* GetBridgeHut(const NeuralBridgeSpan& span, int preferredZone = -1)
	{
		if (preferredZone > 1)
		{
			for (auto const& cell : span.OtherHutCells)
			{
				if (MapClass::Instance.GetMovementZoneType(cell, MovementZone::Normal, false) == preferredZone)
				{
					if (auto const pHut = GetBridgeHutAt(cell))
						return pHut;
				}
			}
		}

		if (auto const pHut = GetBridgeHutAt(span.HutCell))
			return pHut;

		for (auto const& cell : span.OtherHutCells)
		{
			if (auto const pHut = GetBridgeHutAt(cell))
				return pHut;
		}

		return nullptr;
	}

	// Index of the span whose deck covers this cell, or -1.
	int BridgeSpanAt(const CellStruct& cell)
	{
		auto const it = BridgeDeckOwner.find(BridgeCellIndex(cell));

		return it != BridgeDeckOwner.end() ? it->second : -1;
	}

	// Follows the deck from the cell nearest to the hut and records the water on both sides (low
	// bridges) and the land at both ends. Bridges run along one map axis, so the sides are the
	// cells on either side of the deck line and the banks the cells beyond its two ends.
	void ChartBridgeSpan(NeuralBridgeSpan& span, int spanIndex)
	{
		CellStruct anchor = CellStruct::Empty;
		NeuralBridgeDeck deck = NeuralBridgeDeck::None;
		int bestDist = INT_MAX;

		for (int dy = -3; dy <= 3; ++dy)
		{
			for (int dx = -3; dx <= 3; ++dx)
			{
				const CellStruct cell { static_cast<short>(span.HutCell.X + dx), static_cast<short>(span.HutCell.Y + dy) };
				const NeuralBridgeDeck kind = GetBridgeDeck(MapClass::Instance.TryGetCellAt(cell));
				const int dist = dx * dx + dy * dy;

				if (kind != NeuralBridgeDeck::None && dist < bestDist)
				{
					bestDist = dist;
					anchor = cell;
					deck = kind;
				}
			}
		}

		if (deck == NeuralBridgeDeck::None)
			return;

		const int owner = BridgeSpanAt(anchor);

		if (owner >= 0 && owner != spanIndex)
		{
			span.Duplicate = true;
			span.Charted = true;
			BridgeSpans[owner].OtherHutCells.push_back(span.HutCell);

			return;
		}

		span.Deck.clear();
		std::unordered_set<int> visited { BridgeCellIndex(anchor) };
		span.Deck.push_back(anchor);

		constexpr int StepX[4] = { 1, -1, 0, 0 };
		constexpr int StepY[4] = { 0, 0, 1, -1 };

		for (size_t i = 0; i < span.Deck.size() && span.Deck.size() < 160; ++i)
		{
			const CellStruct current = span.Deck[i];

			for (int dir = 0; dir < 4; ++dir)
			{
				const CellStruct next { static_cast<short>(current.X + StepX[dir]), static_cast<short>(current.Y + StepY[dir]) };

				if (!visited.insert(BridgeCellIndex(next)).second)
					continue;

				if (GetBridgeDeck(MapClass::Instance.TryGetCellAt(next)) == deck)
					span.Deck.push_back(next);
			}
		}

		short minX = SHRT_MAX;
		short maxX = SHRT_MIN;
		short minY = SHRT_MAX;
		short maxY = SHRT_MIN;
		int sumX = 0;
		int sumY = 0;

		for (auto const& cell : span.Deck)
		{
			minX = std::min(minX, cell.X);
			maxX = std::max(maxX, cell.X);
			minY = std::min(minY, cell.Y);
			maxY = std::max(maxY, cell.Y);
			sumX += cell.X;
			sumY += cell.Y;
		}

		const int count = static_cast<int>(span.Deck.size());
		const bool alongX = (maxX - minX) >= (maxY - minY);

		std::unordered_set<int> deckCells;

		for (auto const& cell : span.Deck)
			deckCells.insert(BridgeCellIndex(cell));

		std::unordered_set<int> sorted;

		span.Low = deck == NeuralBridgeDeck::Low;

		for (int pass = 0; pass < 3; ++pass)
		{
			// Pass 0 looks next to the deck; the next passes look further out along the axis
			// when the ramps leave no land right at the ends.
			if (pass > 0 && !span.BankA.empty() && !span.BankB.empty())
				break;

			for (auto const& cell : span.Deck)
			{
				for (int dy = -1 - pass; dy <= 1 + pass; ++dy)
				{
					for (int dx = -1 - pass; dx <= 1 + pass; ++dx)
					{
						const CellStruct nearCell { static_cast<short>(cell.X + dx), static_cast<short>(cell.Y + dy) };
						const int idx = BridgeCellIndex(nearCell);

						if (deckCells.count(idx) || !sorted.insert(idx).second)
							continue;

						auto const pNear = MapClass::Instance.TryGetCellAt(nearCell);

						if (!pNear)
							continue;

						const int along = alongX ? nearCell.X : nearCell.Y;
						const int alongMin = alongX ? minX : minY;
						const int alongMax = alongX ? maxX : maxY;

						if (pNear->LandType == LandType::Water)
						{
							if (pass > 0 || !span.Low || along < alongMin || along > alongMax)
								continue;

							// Which side of the deck line: compared against the mean in integers.
							const int perpTimesCount = (alongX ? nearCell.Y : nearCell.X) * count;
							const int perpSum = alongX ? sumY : sumX;

							if (perpTimesCount < perpSum)
								span.WaterSideA.push_back(nearCell);
							else if (perpTimesCount > perpSum)
								span.WaterSideB.push_back(nearCell);
						}
						else if (along < alongMin)
						{
							span.BankA.push_back(nearCell);
						}
						else if (along > alongMax)
						{
							span.BankB.push_back(nearCell);
						}
					}
				}
			}
		}

		span.Center = CellStruct { static_cast<short>(sumX / count), static_cast<short>(sumY / count) };
		span.WaterCenterA = AverageCell(span.WaterSideA);
		span.WaterCenterB = AverageCell(span.WaterSideB);
		span.BankCenterA = AverageCell(span.BankA);
		span.BankCenterB = AverageCell(span.BankB);
		span.Charted = true;

		for (auto const& cell : span.Deck)
			BridgeDeckOwner.try_emplace(BridgeCellIndex(cell), spanIndex);

		Debug::Log("[NeuralAI] Bridge %d charted: hut (%d,%d) %s, %d deck cells, water sides %d/%d, banks %d/%d.\n",
			spanIndex, span.HutCell.X, span.HutCell.Y, span.Low ? "low" : "high", count,
			static_cast<int>(span.WaterSideA.size()), static_cast<int>(span.WaterSideB.size()),
			static_cast<int>(span.BankA.size()), static_cast<int>(span.BankB.size()));
	}

	// Draws the passage mouths again when the number of charted bridges changed (a bridge broken at
	// the start of the match is charted the first time it stands).
	void UpdatePassageMouths()
	{
		int charted = 0;

		for (auto const& span : BridgeSpans)
		{
			if (span.Charted && !span.Duplicate)
				++charted;
		}

		if (charted == PassageMouthSpans)
			return;

		PassageMouthSpans = charted;
		PassageMouthGrid.assign(PassageGridSide * PassageGridSide, 0);
		std::vector<CellStruct> frontier;

		auto const reach = [&frontier](const CellStruct& cell)
		{
			if (cell.X < 0 || cell.Y < 0 || cell.X >= PassageGridSide || cell.Y >= PassageGridSide)
				return;

			uint8_t& mark = PassageMouthGrid[BridgeCellIndex(cell)];

			if (mark != 0)
				return;

			auto const pCell = MapClass::Instance.TryGetCellAt(cell);

			if (!IsOpenGroundCell(pCell) || GetBridgeDeck(pCell) != NeuralBridgeDeck::None)
				return;

			mark = 1;
			frontier.push_back(cell);
		};

		for (auto const& span : BridgeSpans)
		{
			if (!span.Charted || span.Duplicate)
				continue;

			for (auto const& cell : span.BankA)
				reach(cell);

			for (auto const& cell : span.BankB)
				reach(cell);
		}

		for (auto const pTube : TubeClass::Array)
		{
			if (pTube)
			{
				reach(pTube->EnterCell);
				reach(pTube->ExitCell);
			}
		}

		int cells = static_cast<int>(frontier.size());

		for (int step = 0; step < PassageMouthSteps && !frontier.empty(); ++step)
		{
			std::vector<CellStruct> reached;
			reached.swap(frontier);

			for (auto const& cell : reached)
			{
				for (int dy = -1; dy <= 1; ++dy)
				{
					for (int dx = -1; dx <= 1; ++dx)
						reach(CellStruct { static_cast<short>(cell.X + dx), static_cast<short>(cell.Y + dy) });
				}
			}

			cells += static_cast<int>(frontier.size());
		}

		Debug::Log("[NeuralAI] Passage mouths drawn for %d bridges and %d tunnel tubes: %d cells kept clear.\n", charted,
			TubeClass::Array.Count, cells);
	}

	// Map catalog shared by every house (map state only, so deterministic). A bridge broken at
	// the start of the match is charted the first time it stands.
	void UpdateBridgeCatalog()
	{
		const int now = Unsorted::CurrentFrame;

		if (BridgeCatalogFrame < 0)
		{
			BridgeCatalogFrame = now;

			for (auto const pBld : BuildingClass::Array)
			{
				if (pBld && pBld->IsAlive && !pBld->InLimbo && pBld->Type && pBld->Type->BridgeRepairHut)
				{
					NeuralBridgeSpan span;
					span.HutCell = pBld->GetMapCoords();
					BridgeSpans.push_back(std::move(span));
				}
			}
		}

		const bool chart = now >= BridgeChartRetryFrame;

		if (chart)
			BridgeChartRetryFrame = now + 900;

		for (size_t i = 0; i < BridgeSpans.size(); ++i)
		{
			auto& span = BridgeSpans[i];
			const int broken = MapClass::Instance.IsLinkedBridgeDestroyed(span.HutCell) ? 1 : 0;

			if (chart && !span.Charted && !broken)
				ChartBridgeSpan(span, static_cast<int>(i));

			if (span.Charted && !span.Duplicate && broken != span.Broken)
			{
				if (span.Broken >= 0)
				{
					Debug::Log("[NeuralAI] Bridge %d %s at frame %d: water zones %d/%d, bank zones %d/%d.\n",
						static_cast<int>(i), broken ? "fell" : "was repaired", now,
						FirstZoneOf(span.WaterSideA, MovementZone::Water), FirstZoneOf(span.WaterSideB, MovementZone::Water),
						FirstZoneOf(span.BankA, MovementZone::Normal), FirstZoneOf(span.BankB, MovementZone::Normal));
				}

				span.ChangeFrame = span.Broken >= 0 ? now : -1;
				span.Broken = broken;
			}
			else if (span.ChangeFrame >= 0 && now - span.ChangeFrame >= 450)
			{
				Debug::Log("[NeuralAI] Bridge %d settled at frame %d: water zones %d/%d, bank zones %d/%d.\n",
					static_cast<int>(i), now,
					FirstZoneOf(span.WaterSideA, MovementZone::Water), FirstZoneOf(span.WaterSideB, MovementZone::Water),
					FirstZoneOf(span.BankA, MovementZone::Normal), FirstZoneOf(span.BankB, MovementZone::Normal));

				span.ChangeFrame = -1;
			}
		}

		UpdatePassageMouths();
	}

	// Defined in NeuralAI.Tactics.inl: is a square the house's units find no path to this near?
	bool IsPathDeadGoalWithin(const HouseClass* pHouse, const CellStruct& cell, double cells);

	void ResetBridgePlanner()
	{
		OpenGroundGrid.clear();
		OpenGroundFrame = -1;
		PassageMouthGrid.clear();
		PassageMouthSpans = -1;
		BridgeSpans.clear();
		BridgeDeckOwner.clear();
		BridgeCatalogFrame = -1;
		BridgeChartRetryFrame = 0;

		for (auto& state : BridgeStates)
			state = NeuralBridgeHouseState {};
	}

	NeuralBridgeHouseState& GetBridgeState(const HouseClass* pHouse)
	{
		return BridgeStates[std::clamp(pHouse ? pHouse->ArrayIndex : 0, 0, 31)];
	}

	bool IsBridgeActionAllowed(const NeuralBridgeKnowledge& knowledge, NeuralBridgeAction action)
	{
		return knowledge.LastAction == NeuralBridgeAction::None || knowledge.LastAction == action
			|| Unsorted::CurrentFrame - knowledge.LastActionFrame >= BridgeActionCooldownFrames;
	}

	void NoteBridgeAction(HouseClass* pHouse, int spanIndex, NeuralBridgeAction action)
	{
		auto& state = GetBridgeState(pHouse);

		if (spanIndex < 0 || spanIndex >= static_cast<int>(state.Spans.size()))
			return;

		auto& knowledge = state.Spans[spanIndex];

		if (knowledge.LastAction != action || Unsorted::CurrentFrame - knowledge.LastActionFrame >= 1800)
		{
			const char* reason = "route";
			NeuralDecision decision = NeuralDecision::BridgeRoute;

			if (action == NeuralBridgeAction::Destroy)
			{
				if (spanIndex == state.AmbushSpan)
				{
					reason = "ambush";
					decision = NeuralDecision::BridgeAmbush;
				}
				else if (spanIndex == state.SeaLaneSpan)
				{
					reason = "sea lane";
					decision = NeuralDecision::BridgeSeaLane;
				}
				else
				{
					reason = "moat";
					decision = NeuralDecision::BridgeMoat;
				}
			}
			else if (spanIndex == state.FleetBlockSpan)
			{
				reason = "fleet block";
				decision = NeuralDecision::BridgeFleetBlock;
			}

			CountDecision(decision, pHouse->ArrayIndex);

			Debug::Log("[NeuralAI] House %d %s bridge %d (%s) at frame %d.\n", pHouse->ArrayIndex,
				action == NeuralBridgeAction::Destroy ? "destroys" : "repairs", spanIndex, reason, Unsorted::CurrentFrame);
		}

		knowledge.LastAction = action;
		knowledge.LastActionFrame = Unsorted::CurrentFrame;
	}

	// Best damage a unit can deal to a bridge deck: high bridges only take damage from Wall=
	// warheads, low bridges from any ground-hitting weapon.
	int BridgeDemolitionDamage(TechnoClass* pTechno, bool lowBridge)
	{
		int best = 0;

		for (int i = 0; i < 2; ++i)
		{
			auto const pSlot = pTechno->GetWeapon(i);
			auto const pWeapon = pSlot ? pSlot->WeaponType : nullptr;

			if (!pWeapon || !pWeapon->Warhead || !pWeapon->Projectile || !pWeapon->Projectile->AG || pWeapon->Damage <= 0)
				continue;

			if (!lowBridge && !pWeapon->Warhead->Wall)
				continue;

			best = std::max(best, pWeapon->Damage);
		}

		return best;
	}

	// Units and infantry with a warhead that repairs or destroys a bridge from its hut in one hit
	// (FakeEngineer.CanRepairBridges / FakeEngineer.CanDestroyBridges).
	bool CanWorkBridgeFromHut(TechnoClass* pTechno, BuildingClass* pHut)
	{
		return TechnoExt::CanBeAffectedByFakeEngineer(pTechno, pHut, true);
	}

	struct NeuralBridgeUnitDot
	{
		CellStruct Cell;
		int Zone;
		int Value;
	};

	// Decides, from what this house has seen, which bridge it would destroy or repair and why.
	// Runs before the features so the brain sees the opportunities it is choosing between.
	void UpdateBridgePlanner(HouseClass* pHouse)
	{
		auto& state = GetBridgeState(pHouse);
		state.SeaLaneSpan = -1;
		state.SeaLaneFleetZone = -1;
		state.FleetBlockSpan = -1;
		state.RouteSpan = -1;
		state.MoatSpan = -1;
		state.AmbushSpan = -1;
		state.AmbushCell = CellStruct::Empty;
		state.AmbushCount = 0;
		state.KnownBroken = 0;

		if (!pHouse)
			return;

		UpdateBridgeCatalog();

		if (BridgeSpans.empty())
			return;

		if (state.Spans.size() != BridgeSpans.size())
			state.Spans.resize(BridgeSpans.size());

		const int now = Unsorted::CurrentFrame;
		const int spanCount = static_cast<int>(BridgeSpans.size());

		for (int i = 0; i < spanCount; ++i)
		{
			auto const& span = BridgeSpans[i];
			auto& knowledge = state.Spans[i];

			if (span.Duplicate)
				continue;

			bool seen = IsCellKnownToAI(pHouse, span.HutCell);

			if (!seen && span.Charted)
			{
				seen = IsCellKnownToAI(pHouse, span.Center) || IsCellKnownToAI(pHouse, span.Deck.front())
					|| IsCellKnownToAI(pHouse, span.Deck.back());
			}

			if (seen)
			{
				knowledge.Known = MapClass::Instance.IsLinkedBridgeDestroyed(span.HutCell) ? 1 : 0;
				knowledge.SeenFrame = now;
			}

			if (knowledge.Known == 1)
				state.KnownBroken++;
		}

		std::vector<NeuralBridgeUnitDot> ownShips;
		std::vector<NeuralBridgeUnitDot> enemyShips;
		std::vector<NeuralBridgeUnitDot> ownGround;
		std::vector<NeuralBridgeUnitDot> enemyGround;
		std::vector<uint8_t> ownOnDeck(BridgeSpans.size(), 0); // never bring a bridge down on our or allied units
		std::vector<int> deckEnemyCount(BridgeSpans.size(), 0);
		std::vector<int> deckEnemyValue(BridgeSpans.size(), 0);
		std::vector<CellStruct> deckEnemyCell(BridgeSpans.size(), CellStruct::Empty);

		auto addFoot = [&](FootClass* pFoot, TechnoTypeClass* pType)
		{
			if (!pFoot || !pType || !pFoot->IsAlive || pFoot->InLimbo || !pFoot->Owner || pFoot->IsInAir())
				return;

			const bool own = pFoot->Owner == pHouse;
			const CellStruct cell = pFoot->GetMapCoords();

			if (own || pHouse->IsAlliedWith(pFoot->Owner))
			{
				const int onSpan = BridgeSpanAt(cell);

				if (onSpan >= 0)
					ownOnDeck[onSpan] = 1;
			}

			auto const pSlot = pFoot->GetWeapon(0);

			if (!pSlot || !pSlot->WeaponType)
				return;

			if (!own && (pHouse->IsAlliedWith(pFoot->Owner) || pFoot->Owner->IsNeutral() || !IsCellKnownToAI(pHouse, cell)))
				return;

			const bool naval = pType->Naval || pType->SpeedType == SpeedType::Float;
			const int value = std::max(100, pType->Cost);

			if (naval)
				(own ? ownShips : enemyShips).push_back({ cell, ObjectZone(pFoot, MovementZone::Water), value });
			else
				(own ? ownGround : enemyGround).push_back({ cell, -1, value });

			if (!own && !naval)
			{
				const int onSpan = BridgeSpanAt(cell);

				if (onSpan >= 0)
				{
					deckEnemyCount[onSpan]++;
					deckEnemyValue[onSpan] += value;

					if (deckEnemyCell[onSpan] == CellStruct::Empty)
						deckEnemyCell[onSpan] = cell;
				}
			}
		};

		for (auto const pUnit : UnitClass::Array)
			addFoot(pUnit, pUnit ? pUnit->Type : nullptr);

		for (auto const pInf : InfantryClass::Array)
			addFoot(pInf, pInf ? pInf->Type : nullptr);

		// Ambush: worth a bridge only for a column (two or more armed enemies, or 1500 credits of
		// them) on the deck of a standing bridge with none of ours on it.
		int bestAmbushValue = 0;

		for (int i = 0; i < spanCount; ++i)
		{
			if (state.Spans[i].Known != 0 || ownOnDeck[i] || (deckEnemyCount[i] < 2 && deckEnemyValue[i] < 1500))
				continue;

			if (deckEnemyValue[i] > bestAmbushValue)
			{
				bestAmbushValue = deckEnemyValue[i];
				state.AmbushSpan = i;
				state.AmbushCell = deckEnemyCell[i];
				state.AmbushCount = deckEnemyCount[i];
			}
		}

		const CellStruct home = GetHouseHomeCell(pHouse);
		const int homeZone = (home != CellStruct::Empty)
			? MapClass::Instance.GetMovementZoneType(home, MovementZone::Normal, false)
			: -1;

		// Zones (water next to them, and ground under them) of the enemy buildings this house knows.
		std::vector<int> enemyWaterZones;
		std::vector<int> enemyGroundZones;
		const bool isV2Bridge = NeuralAIv2::UseV2Commander(pHouse);
		int v2WideWaterScans = 0;

		for (auto const pBld : BuildingClass::Array)
		{
			if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || !pBld->Owner || pBld->Owner == pHouse
				|| pHouse->IsAlliedWith(pBld->Owner) || pBld->Owner->IsNeutral() || pBld->Type->InvisibleInGame
				|| !IsEnemyBuildingKnown(pHouse, pBld))
			{
				continue;
			}

			const CellStruct cell = pBld->GetMapCoords();
			const int groundZone = MapClass::Instance.GetMovementZoneType(cell, MovementZone::Normal, false);

			if (groundZone > 1 && std::find(enemyGroundZones.begin(), enemyGroundZones.end(), groundZone) == enemyGroundZones.end())
				enemyGroundZones.push_back(groundZone);

			const bool wideScan = isV2Bridge && v2WideWaterScans < 32 && !pBld->Type->Wall && !pBld->Type->Insignificant;
			const int scanR = wideScan ? 18 : 4;
			const int scanStep = wideScan ? 3 : 2;

			if (wideScan)
				++v2WideWaterScans;

			for (int dy = -scanR; dy <= scanR; dy += scanStep)
			{
				for (int dx = -scanR; dx <= scanR; dx += scanStep)
				{
					if (wideScan && dx * dx + dy * dy > scanR * scanR)
						continue;

					const CellStruct nearCell { static_cast<short>(cell.X + dx), static_cast<short>(cell.Y + dy) };
					auto const pNear = MapClass::Instance.TryGetCellAt(nearCell);

					if (!pNear || pNear->LandType != LandType::Water)
						continue;

					const int waterZone = MapClass::Instance.GetMovementZoneType(nearCell, MovementZone::Water, false);

					if (waterZone > 1 && std::find(enemyWaterZones.begin(), enemyWaterZones.end(), waterZone) == enemyWaterZones.end())
						enemyWaterZones.push_back(waterZone);
				}
			}
		}

		auto hasZone = [](const std::vector<int>& zones, int zone)
		{
			return zone > 1 && std::find(zones.begin(), zones.end(), zone) != zones.end();
		};

		auto valueNear = [](const std::vector<NeuralBridgeUnitDot>& dots, const CellStruct& center, int radius)
		{
			int value = 0;

			for (auto const& dot : dots)
			{
				if (CellDistanceSq(dot.Cell, center) <= radius * radius)
					value += dot.Value;
			}

			return value;
		};

		const bool destroyable = AreBridgesDestroyable();
		bool homeHasIntactExitBridge = false;

		if (homeZone > 1)
		{
			for (int i = 0; i < spanCount; ++i)
			{
				auto const& span = BridgeSpans[i];

				if (span.Duplicate || !span.Charted || state.Spans[i].Known != 0)
					continue;

				const int zA = FirstZoneOf(span.BankA, MovementZone::Normal);
				const int zB = FirstZoneOf(span.BankB, MovementZone::Normal);

				if (zA > 1 && zB > 1 && zA != zB && (zA == homeZone || zB == homeZone))
				{
					homeHasIntactExitBridge = true;
					break;
				}
			}
		}

		const bool homeIsolatedFromEnemies = homeZone > 1 && !homeHasIntactExitBridge
			&& !hasZone(enemyGroundZones, homeZone) && (!enemyGroundZones.empty() || now >= 1800);

		int bestSeaLaneFleet = 0;
		int bestFleetThreat = 0;
		int bestRouteTier = INT_MAX;
		int bestRouteDist = INT_MAX;
		int bestMoatThreat = 0;

		for (int i = 0; i < spanCount; ++i)
		{
			auto const& span = BridgeSpans[i];
			auto const& knowledge = state.Spans[i];

			if (span.Duplicate || knowledge.Known < 0)
				continue;

			if (knowledge.Known == 0)
			{
				if (!destroyable || !span.Charted || ownOnDeck[i] || !IsBridgeActionAllowed(knowledge, NeuralBridgeAction::Destroy))
					continue;

				// Sea lane: our fleet waits on one side of a low bridge, its targets lie on the other.
				if (span.Low)
				{
					const int zoneA = FirstZoneOf(span.WaterSideA, MovementZone::Water);
					const int zoneB = FirstZoneOf(span.WaterSideB, MovementZone::Water);

					if (zoneA > 1 && zoneB > 1 && zoneA != zoneB)
					{
						int shipsA = 0;
						int shipsB = 0;

						for (auto const& ship : ownShips)
						{
							if (ship.Zone == zoneA)
								shipsA++;
							else if (ship.Zone == zoneB)
								shipsB++;
						}

						const bool fleetOnA = shipsA >= 2 && shipsA >= shipsB;
						const int fleetZone = fleetOnA ? zoneA : zoneB;
						const int targetZone = fleetOnA ? zoneB : zoneA;
						const int fleet = fleetOnA ? shipsA : shipsB;
						bool targetValue = hasZone(enemyWaterZones, targetZone);

						for (auto const& ship : enemyShips)
						{
							if (ship.Zone == targetZone)
								targetValue = true;
						}

						if (fleet >= 2 && targetValue && fleet > bestSeaLaneFleet)
						{
							bestSeaLaneFleet = fleet;
							state.SeaLaneSpan = i;
							state.SeaLaneFleetZone = fleetZone;
						}
					}
				}

				// Moat: a stronger enemy force gathers on the far bank of a bridge nearCell our base.
				if (home != CellStruct::Empty && span.BankCenterA != CellStruct::Empty && span.BankCenterB != CellStruct::Empty)
				{
					const bool nearIsA = CellDistanceSq(home, span.BankCenterA) <= CellDistanceSq(home, span.BankCenterB);
					const CellStruct nearBank = nearIsA ? span.BankCenterA : span.BankCenterB;
					const CellStruct farBank = nearIsA ? span.BankCenterB : span.BankCenterA;

					if (CellDistanceSq(home, nearBank) <= 45 * 45)
					{
						const int threat = valueNear(enemyGround, farBank, 12);
						const int defence = valueNear(ownGround, nearBank, 12);

						if (threat >= 2000 && threat * 2 > defence * 3 && threat > bestMoatThreat)
						{
							bestMoatThreat = threat;
							state.MoatSpan = i;
						}
					}
				}

				continue;
			}

			if (!IsBridgeActionAllowed(knowledge, NeuralBridgeAction::Repair) || now < knowledge.BlockedUntilFrame)
				continue;

			// Fleet block: an enemy fleet is about to sail through the gap of a broken low bridge
			// toward our side, and our own ships there could not stop it.
			if (span.Low && span.Charted && span.WaterCenterA != CellStruct::Empty && span.WaterCenterB != CellStruct::Empty)
			{
				int threatA = 0;
				int threatB = 0;

				for (auto const& ship : enemyShips)
				{
					const int distA = CellDistanceSq(ship.Cell, span.WaterCenterA);
					const int distB = CellDistanceSq(ship.Cell, span.WaterCenterB);

					if (std::min(distA, distB) > 22 * 22)
						continue;

					(distA < distB ? threatA : threatB) += ship.Value;
				}

				const bool enemyOnA = threatA >= threatB;
				const int threat = enemyOnA ? threatA : threatB;
				const CellStruct ownSide = enemyOnA ? span.WaterCenterB : span.WaterCenterA;
				bool ownAssets = false;

				if (threat > bestFleetThreat && threat * 4 > valueNear(ownShips, ownSide, 22) * 5)
				{
					for (auto const pBld : pHouse->Buildings)
					{
						if (pBld && pBld->IsAlive && !pBld->InLimbo && CellDistanceSq(pBld->GetMapCoords(), ownSide) <= 25 * 25)
						{
							ownAssets = true;

							break;
						}
					}
				}

				if (ownAssets)
				{
					bestFleetThreat = threat;
					state.FleetBlockSpan = i;
				}
			}

			// Ground route: the repair joins our home zone to a zone with known enemy buildings.
			// Not while our ships are using the gap of a low bridge.
			if (span.Low && valueNear(ownShips, span.Center, 15) > 0)
				continue;

			BuildingClass* const pHut = GetBridgeHut(span, homeZone);
			int routeTier = 0;

			if (span.Charted)
			{
				const int zoneA = FirstZoneOf(span.BankA, MovementZone::Normal);
				const int zoneB = FirstZoneOf(span.BankB, MovementZone::Normal);

				// A fallen bridge by a place our units find no path to is repaired whatever the zone map
				// says of its banks (user's match #10790: bridge 24 down, both banks of zone 3, and 9420
				// failed path searches to the base beyond it).
				if (!IsPathDeadGoalWithin(pHouse, span.Center, BridgeDeadGoalCells))
				{
					if (zoneA <= 1 || zoneB <= 1 || zoneA == zoneB || (homeZone != zoneA && homeZone != zoneB))
						continue;

					const int otherZone = (homeZone == zoneA) ? zoneB : zoneA;

					if (!hasZone(enemyGroundZones, otherZone))
					{
						const int hutZone = pHut
							? MapClass::Instance.GetMovementZoneType(pHut->GetMapCoords(), MovementZone::Normal, false)
							: -1;

						if (!homeIsolatedFromEnemies || !pHut || (hutZone > 1 && hutZone != homeZone))
							continue;

						routeTier = 1;
					}
				}
			}
			else
			{
				// Never seen standing: only a hut on our side, with every known enemy elsewhere
				// (or after early shroud when our island has no intact exit bridge).
				if (homeZone <= 1 || MapClass::Instance.GetMovementZoneType(span.HutCell, MovementZone::Normal, false) != homeZone
					|| hasZone(enemyGroundZones, homeZone))
				{
					continue;
				}

				if (enemyGroundZones.empty())
				{
					if (!homeIsolatedFromEnemies || !pHut)
						continue;

					routeTier = 1;
				}
			}

			const CellStruct routeCell = pHut ? pHut->GetMapCoords() : span.HutCell;
			const int dist = (home != CellStruct::Empty) ? CellDistanceSq(home, routeCell) : 0;

			if (routeTier < bestRouteTier || (routeTier == bestRouteTier && dist < bestRouteDist))
			{
				bestRouteTier = routeTier;
				bestRouteDist = dist;
				state.RouteSpan = i;
			}
		}
	}

	// Engineer (or hut-working unit) still on its way to this bridge's hut?
	bool IsBridgeWorkerBusy(const NeuralBridgeKnowledge& knowledge, BuildingClass* pHut)
	{
		if (!knowledge.WorkerID || Unsorted::CurrentFrame - knowledge.WorkerFrame >= 3600)
			return false;

		for (auto const pFoot : FootClass::Array)
		{
			if (!pFoot || pFoot->UniqueID != knowledge.WorkerID)
				continue;

			if (!pFoot->IsAlive)
				return false;

			if (pFoot->InLimbo)
				return true; // inside a transport on its way

			return pFoot->Destination == pHut || pFoot->Target == pHut
				|| pFoot->CurrentMission == Mission::Enter || pFoot->QueuedMission == Mission::Enter;
		}

		return false;
	}

	// The hut to send an engineer to this tick, if any: blocking an enemy fleet comes first,
	// then reopening a ground route.
	BuildingClass* PickBridgeToRepair(HouseClass* pHouse, int& outSpan)
	{
		outSpan = -1;
		auto& state = GetBridgeState(pHouse);
		const int span = state.FleetBlockSpan >= 0 ? state.FleetBlockSpan : state.RouteSpan;

		if (span < 0)
			return nullptr;

		const CellStruct home = GetHouseHomeCell(pHouse);
		const int homeZone = (home != CellStruct::Empty)
			? MapClass::Instance.GetMovementZoneType(home, MovementZone::Normal, false)
			: -1;
		auto const pHut = GetBridgeHut(BridgeSpans[span], homeZone);

		if (!pHut || IsBridgeWorkerBusy(state.Spans[span], pHut))
			return nullptr;

		outSpan = span;

		return pHut;
	}

	void NoteBridgeWorker(HouseClass* pHouse, int spanIndex, TechnoClass* pWorker, bool dispatched)
	{
		auto& state = GetBridgeState(pHouse);

		if (spanIndex < 0 || spanIndex >= static_cast<int>(state.Spans.size()))
			return;

		auto& knowledge = state.Spans[spanIndex];

		if (!dispatched)
		{
			knowledge.BlockedUntilFrame = Unsorted::CurrentFrame + 1800;

			return;
		}

		knowledge.WorkerID = pWorker ? pWorker->UniqueID : 0;
		knowledge.WorkerFrame = Unsorted::CurrentFrame;
		NoteBridgeAction(pHouse, spanIndex, NeuralBridgeAction::Repair);
	}

	struct NeuralBridgeDemolition
	{
		int Span { -1 };
		CellStruct Cell { CellStruct::Empty }; // deck cell to fire at
		int FleetZone { -1 }; // ships of this water zone may join (sea lane)
	};

	// The bridge to bring down this tick: an ambush on a crowded deck first, then a sea lane for
	// our fleet, then a moat against a stronger force.
	NeuralBridgeDemolition PickBridgeToDestroy(HouseClass* pHouse)
	{
		NeuralBridgeDemolition order;
		auto const& state = GetBridgeState(pHouse);

		if (state.AmbushSpan >= 0)
		{
			order.Span = state.AmbushSpan;
			order.Cell = state.AmbushCell;

			return order;
		}

		order.Span = state.SeaLaneSpan >= 0 ? state.SeaLaneSpan : state.MoatSpan;

		if (order.Span < 0)
			return order;

		auto const& span = BridgeSpans[order.Span];
		order.FleetZone = state.SeaLaneSpan >= 0 ? state.SeaLaneFleetZone : -1;

		// The deck cell nearest to the middle that this house knows (it cannot aim into the shroud or the fog).
		int bestDist = INT_MAX;

		for (auto const& cell : span.Deck)
		{
			const int dist = CellDistanceSq(cell, span.Center);

			if (dist < bestDist && IsCellKnownToAI(pHouse, cell))
			{
				bestDist = dist;
				order.Cell = cell;
			}
		}

		if (order.Cell == CellStruct::Empty)
			order.Span = -1;

		return order;
	}
} // namespace
