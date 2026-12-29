// NeuralAI.Tactics.inl: Watchdogs (air losses, stuck units, idle harvesters, offensive stones) and match tactics.
// Part of NeuralAI.cpp (included in order; one translation unit).

namespace NeuralAIv2
{
	void OnUnitStuckReleased(HouseClass* pHouse, DWORD uid, CellStruct failedDest) noexcept;
}

namespace
{
	// Air danger memory: every AI tick, our flying units in the air are remembered; one that
	// vanished since the last tick (not alive any more, not just loaded or landed) away from our
	// base was shot down, so its last cell is an anti-air danger spot for 8100 frames. Air lanes
	// (FindSafeFerryWaypoint) avoid those spots even when the shooter is no longer visible.
	void UpdateAirLossMemory(HouseClass* pHouse)
	{
		if (!pHouse)
			return;

		auto& macro = GetMacroState(pHouse);
		std::unordered_set<DWORD> alive;
		std::vector<NeuralAirLossTrack> next;

		for (auto const pTech : TechnoClass::Array)
		{
			if (!pTech || pTech->Owner != pHouse || !pTech->IsAlive)
				continue;

			auto const pFoot = abstract_cast<FootClass*>(pTech);

			if (!pFoot)
				continue;

			alive.insert(pFoot->UniqueID);

			if (pFoot->InLimbo || !pFoot->IsInAir())
				continue;

			bool isCarrier = false;

			if (auto const pAir = abstract_cast<AircraftClass*>(pFoot))
			{
				if (!pAir->Type || pAir->Type->Spawned)
					continue;

				isCarrier = pAir->Type->Carryall || pAir->Type->Passengers > 0;
			}
			else if (auto const pUnit = abstract_cast<UnitClass*>(pFoot))
			{
				auto const pTypeExt = pUnit->Type ? TechnoTypeExt::Fetch(pUnit->Type) : nullptr;
				isCarrier = (pTypeExt && pTypeExt->Carryall) || (pUnit->Type && IsAmphibiousOrAirTransport(pUnit->Type));
			}

			next.push_back({ pFoot->UniqueID, pFoot->GetMapCoords(), isCarrier });
		}

		for (auto const& track : macro.AirLossTracks)
		{
			if (alive.contains(track.ID) || track.LastCoords == CellStruct::Empty)
				continue;

			bool nearHome = false;

			for (auto const pBld : pHouse->Buildings)
			{
				if (pBld && pBld->IsAlive && !pBld->InLimbo && pBld->GetMapCoords().DistanceFrom(track.LastCoords) <= 10.0)
				{
					nearHome = true;
					break;
				}
			}

			if (nearHome)
				continue;

			macro.AirDangerSpots.emplace_back(track.LastCoords, Unsorted::CurrentFrame);

			if (track.IsCarrier)
				CountDecision(NeuralDecision::AirCarrierLost, pHouse->ArrayIndex);
		}

		std::erase_if(macro.AirDangerSpots, [](const auto& spot)
			{ return spot.second > Unsorted::CurrentFrame || Unsorted::CurrentFrame - spot.second >= 8100; });

		if (macro.AirDangerSpots.size() > 24)
		{
			macro.AirDangerSpots.erase(macro.AirDangerSpots.begin(),
				macro.AirDangerSpots.begin() + static_cast<std::ptrdiff_t>(macro.AirDangerSpots.size() - 24));
		}

		macro.AirLossTracks = std::move(next);
	}

	// A unit of ours held on one cell with an order pending, where it stands and where it wants to go.
	struct NeuralHeldOrder
	{
		FootClass* Foot { nullptr };
		CellStruct Cell { CellStruct::Empty };
		CellStruct Dest { CellStruct::Empty };
	};

	// A unit of ours that has stood on one cell for `frames` (UpdateStuckUnits keeps the record for
	// every ground unit) without firing in the last 300 frames and without a target within reach:
	// whatever its order says it is doing nothing, so the "busy" filters (attacking, at the front) let
	// other jobs take it. Before, a unit with a live target out of reach, or anywhere within 18.5 cells
	// of an enemy building (bases next to each other), was busy for good.
	bool IsFootHeldStill(const HouseClass* pHouse, const FootClass* pFoot, int frames)
	{
		if (!pHouse || !pFoot || pFoot->IsFiring)
			return false;

		const int now = Unsorted::CurrentFrame;

		if (pFoot->LastFireBulletFrame > 0 && now >= pFoot->LastFireBulletFrame && now - pFoot->LastFireBulletFrame < 300)
			return false;

		auto const pClock = GetClock(GetMacroState(pHouse), pFoot->UniqueID, NeuralClock::Still);

		if (!pClock || now < pClock->Since || now - pClock->Since < frames)
			return false;

		return !(pFoot->Target && pFoot->IsCloseEnoughToAttack(pFoot->Target));
	}

	bool IsBridgeOrTubeCell(const CellClass* pCell)
	{
		return pCell && (pCell->ContainsBridge() || pCell->ContainsBridgeEx() || pCell->TubeIndex >= 0);
	}

	// A narrow passage: a bridge deck, bridge head or tunnel tube within 1 cell, or fewer than 25 of
	// the 7x7 cells around free ground (no building, water or cliff).
	bool IsNarrowPassage(const CellStruct& center)
	{
		int freeCells = 0;

		for (int dy = -3; dy <= 3; ++dy)
		{
			for (int dx = -3; dx <= 3; ++dx)
			{
				auto const pCell = MapClass::Instance.TryGetCellAt(
					CellStruct { static_cast<short>(center.X + dx), static_cast<short>(center.Y + dy) });

				if (!pCell)
					continue;

				if (std::abs(dx) <= 1 && std::abs(dy) <= 1 && IsBridgeOrTubeCell(pCell))
					return true;

				if (!pCell->GetBuilding() && pCell->LandType != LandType::Water
					&& pCell->IsClearToMove(SpeedType::Track, true, true, -1, MovementZone::Normal, -1, false))
				{
					++freeCells;
				}
			}
		}

		return freeCells < 25;
	}

	// A narrow water passage (user approved, 2026-11-19): a cell of a sea where a line across its water, in one of four
	// directions, is NavalPassageWidthCells wide at most, with other ground or the map's edge on both sides. IsNarrowPassage
	// counts free ground, which water is not, so every cell at sea is one for it.
	bool IsNarrowWaterPassage(const CellStruct& center, MovementZone movementZone, int zone)
	{
		constexpr int AxisX[4] = { 1, 0, 1, 1 };
		constexpr int AxisY[4] = { 0, 1, 1, -1 };

		if (zone < 0 || MapClass::Instance.GetMovementZoneType(center, movementZone, false) != zone)
			return false;

		for (int axis = 0; axis < 4; ++axis)
		{
			int width = 1;
			bool closed = true;

			for (int side = -1; side <= 1 && closed; side += 2)
			{
				bool shore = false;

				for (int step = 1; width <= NavalPassageWidthCells; ++step)
				{
					const CellStruct c { static_cast<short>(center.X + side * AxisX[axis] * step),
						static_cast<short>(center.Y + side * AxisY[axis] * step) };

					if (!MapClass::Instance.CoordinatesLegal(c) || MapClass::Instance.GetMovementZoneType(c, movementZone, false) != zone)
					{
						shore = true;
						break;
					}

					++width;
				}

				closed = shore;
			}

			if (closed && width <= NavalPassageWidthCells)
				return true;
		}

		return false;
	}

	// A unit that fights and carries nobody: a weapon that does damage or launches aircraft, and no seats. An unarmed
	// unit or a transport goes around a jam on a plain move.
	bool IsArmedNonTransport(TechnoTypeClass* pType)
	{
		if (!pType || pType->Passengers > 0)
			return false;

		if (pType->Spawns)
			return true;

		for (int i = 0; i < 2; ++i)
		{
			auto const pSlot = pType->GetWeapon(i);
			auto const pWeapon = pSlot ? pSlot->WeaponType : nullptr;

			if (pWeapon && (pWeapon->Damage > 0 || pWeapon->Spawner))
				return true;
		}

		return false;
	}

	// A hop of the way around a jam as an attack-move (user approved, 2026-11-19): on a plain move the units that were
	// fighting their way and the ships went past the enemy without firing (23 destroyers held in a channel 4 cells wide,
	// match #11499). The hop goes as it is (a free cell next to it when another unit of ours holds it), with no route
	// legs of its own; the unit's owner logic sends it on from there.
	bool IssueAttackMoveHop(FootClass* pFoot, CellClass* pHop)
	{
		if (!pFoot || !pHop || pFoot->InLimbo || !pFoot->IsAlive || IsHeldByTransportOp(pFoot) || IsWaitingAtNavalPassage(pFoot))
			return false;

		auto const pCell = SpreadDestination(pFoot, pHop);
		SetUpAttackMove(pFoot, pCell, nullptr, pCell);
		CountDecision(NeuralDecision::MoveOrderIssued, pFoot->Owner ? pFoot->Owner->ArrayIndex : -1);
		NoteOrderCaller(pFoot, "attackMoveHop");

		return true;
	}

	// Idle for the jam breaker and the mouth clearing: a ground unit of ours on Guard / Area Guard /
	// Sleep with no target, not firing, not a gatherer, not deployed, not in a plan.
	bool IsIdleBlocker(HouseClass* pHouse, FootClass* pFoot)
	{
		if (!pFoot || pFoot->Owner != pHouse || !pFoot->IsAlive || pFoot->InLimbo || pFoot->IsInAir() || pFoot->Transporter
			|| pFoot->Target || pFoot->IsFiring)
		{
			return false;
		}

		// A unit of a transport operation waits for its seat on purpose, and the operation places it:
		// moved off as a blocker, it was called back at the next tick (150 such moves in 8 matches).
		if (IsInTransportOp(pHouse, pFoot->UniqueID))
			return false;

		auto const pType = pFoot->GetTechnoType();
		auto const pUnit = abstract_cast<UnitClass*>(pFoot);

		if (!pType || pType->JumpJet || pType->MovementZone == MovementZone::Fly || pType->ResourceGatherer
			|| (pUnit && (pUnit->Deployed || (pUnit->Type && pUnit->Type->Harvester))))
		{
			return false;
		}

		if (pFoot->CurrentMission != Mission::Guard && pFoot->CurrentMission != Mission::Area_Guard
			&& pFoot->CurrentMission != Mission::Sleep)
		{
			return false;
		}

		return !GetMacroState(pHouse).PlanMembers.contains(pFoot->UniqueID);
	}

	// Free ground for a unit moved out of the way: a cell of its zone on the rings minRing..maxRing
	// (step 2) around `center`, not a bridge or tube cell, scored by the units already near it, cells
	// already handed out and, when (prefX, prefY) is set, going that way (cost up to 200). With
	// offMouths, never a passage mouth cell either (a unit moved out of the way does not park in the
	// next mouth), and with offNarrow never a narrow passage (IsNarrowPassage). FindWaitCellNear,
	// the lowest score, the first one on a tie.
	CellClass* FindClearingCell(FootClass* pFoot, const CellStruct& center, int minRing, int maxRing, double prefX, double prefY,
		const std::vector<CellStruct>& occupied, const std::vector<CellStruct>& taken, bool offMouths = false, bool offNarrow = false)
	{
		auto const pType = pFoot ? pFoot->GetTechnoType() : nullptr;

		if (!pType)
			return nullptr;

		const int zone = ObjectZone(pFoot, pType->MovementZone);
		// Ships make room on water (they never found a cell: water was always skipped, so a two-way
		// jam of submarines in a strait was never broken, match repro on Fludded Recources).
		const bool naval = pType->Naval || pType->MovementZone == MovementZone::Water
			|| pType->MovementZone == MovementZone::WaterBeach;
		NeuralWaitAsker asker {};
		asker.Speed = pType->SpeedType;
		asker.Movement = pType->MovementZone;
		asker.Zone = zone;
		asker.Naval = naval;
		NeuralWaitSearch search {};
		search.MinRing = minRing;
		search.MaxRing = maxRing;
		search.Step = 2;
		search.Pick = NeuralWaitPick::LowestScore;

		return FindWaitCellNear(center, search, asker,
			WaitInMap | WaitNoBuilding | WaitSurfaceOfAsker | WaitOffDeck | WaitZone | WaitClearIgnoringUnits
				| (offMouths ? WaitOffMouth : 0u) | (offNarrow ? WaitOffNarrow : 0u),
			[](const CellStruct&, const CellClass*) { return false; },
			[&](const CellStruct& c, const CellClass*, int r, int dx, int dy)
			{
				int crowd = 0;

				for (auto const& o : occupied)
				{
					if (std::abs(o.X - c.X) <= 2 && std::abs(o.Y - c.Y) <= 2)
						++crowd;
				}

				for (auto const& tk : taken)
				{
					if (std::abs(tk.X - c.X) <= 1 && std::abs(tk.Y - c.Y) <= 1)
						crowd += 4;
				}

				const double dot = (dx * prefX + dy * prefY) / std::max(1.0, std::sqrt(static_cast<double>(dx * dx + dy * dy)));
				return crowd * 30 + static_cast<int>(std::max(0.0, dot) * 200.0) + r * 5;
			});
	}

	// A held unit whose order ends within this many cells of its block's centre wants to stand in it.
	constexpr double JamInsideCells = 6.0;

	CellClass* JamRerouteHop(FootClass* pFoot, const CellStruct& goal, bool forceFromJam = false);

	// A block in a narrow passage that one of our buildings may hold shut. Only when the ground route
	// of one of its units to where it wants to go is gone too (GroundRouteHop: buildings close the
	// way, other units do not), so a passage that is merely crowded keeps its buildings. The cheapest
	// of our buildings within JamSealSearchCells of the block, on the side its units want to go,
	// whose footprint cuts the ground there (FootprintCutsLandWay) is sold; factories and refineries
	// only when nothing cheaper holds it. True when one was sold.
	bool SellJamSeal(HouseClass* pHouse, FootClass* pProbe, const CellStruct& probeDest, const CellStruct& center, double wantX,
		double wantY, int blockedFor)
	{
		GroundRouteHop(pProbe, probeDest, 4);

		if (LastGroundRouteAnswer != NeuralRouteAnswer::NoRoute)
			return false;

		BuildingClass* pBest = nullptr;
		int bestScore = INT_MAX;

		for (auto const pBld : pHouse->Buildings)
		{
			auto const pType = pBld ? pBld->Type : nullptr;

			if (!pType || !pBld->IsAlive || pBld->InLimbo || pType->ConstructionYard || pType->Unsellable || pType->Naval || pType->Gate
				|| pBld->CurrentMission == Mission::Selling || pBld->QueuedMission == Mission::Selling
				|| pBld->CurrentMission == Mission::Construction)
			{
				continue;
			}

			const CellStruct topLeft = pBld->GetMapCoords();
			const int width = pType->GetFoundationWidth();
			const int height = pType->GetFoundationHeight(false);
			const double offX = topLeft.X + (width - 1) / 2.0 - center.X;
			const double offY = topLeft.Y + (height - 1) / 2.0 - center.Y;

			if (std::sqrt(offX * offX + offY * offY) > JamSealSearchCells || offX * wantX + offY * wantY < 0.0)
				continue;

			const bool key = pType->Factory != AbstractType::None || pType->Refinery || pType->ResourceDestination;
			const int score = pType->Cost + (key ? 5000 : 0);

			if (score >= bestScore || !FootprintCutsLandWay(topLeft, width, height, false))
				continue;

			bestScore = score;
			pBest = pBld;
		}

		if (!pBest)
			return false;

		const CellStruct at = pBest->GetMapCoords();
		Debug::Log("[NeuralAI] Frame %d | House #%d sells %s at (%d,%d): it holds the passage at (%d,%d) shut, blocked for %d frames "
			"with no ground route past it\n", Unsorted::CurrentFrame, pHouse->ArrayIndex, pBest->Type->ID, at.X, at.Y, center.X, center.Y,
			blockedFor);
		pBest->Sell(1);

		return true;
	}

	// Does a building on this footprint leave a lane of one cell next to it? A cell beside the footprint
	// (in one of the 4 directions) that units pass, open ground or a bridge or tube cell, whose next
	// cell the same way is closed (a building, or ground no unit passes): the building and that
	// obstacle leave one cell between them. FootprintCutsLandWay does not see it at a bridge end: it
	// takes a high bridge's deck for water, and the gate for a dead end.
	bool FootprintLeavesOneCellLane(const CellStruct& topLeft, int width, int height)
	{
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
					const CellStruct beyond { static_cast<short>(gap.X + DirX[d]), static_cast<short>(gap.Y + DirY[d]) };

					if (passes(gap) && !passes(beyond))
						return true;
				}
			}
		}

		return false;
	}

	// A neutral building of no worth that leaves a one-cell lane where a block of our units is held
	// (JamBreachFrames): the nearest to the block's centre among those within JamBreachReachCells of a
	// held unit is shot down by up to JamBreachShootersMost held units whose weapon hurts it and reaches
	// it, the nearest first. Their orders are dropped; the AI gives them new work once it falls. Returns
	// how many shoot.
	int BreachJamBarrier(HouseClass* pHouse, const std::vector<FootClass*>& heldUnits, const CellStruct& center, int blockedFor,
		std::unordered_set<FootClass*>& left)
	{
		if (heldUnits.empty())
			return 0;

		BuildingClass* pBest = nullptr;
		double bestDistance = 1.0e9;

		for (auto const pBld : BuildingClass::Array)
		{
			auto const pType = pBld ? pBld->Type : nullptr;

			if (!pType || !pBld->IsAlive || pBld->InLimbo || !pBld->Owner || !pBld->Owner->IsNeutral() || !pType->Insignificant
				|| pType->Capturable || pType->CanBeOccupied || pType->BridgeRepairHut || !pType->LegalTarget || pType->Immune
				|| pType->InvisibleInGame)
			{
				continue;
			}

			const CellStruct topLeft = pBld->GetMapCoords();
			const int width = pType->GetFoundationWidth();
			const int height = pType->GetFoundationHeight(false);
			const double offX = topLeft.X + (width - 1) / 2.0 - center.X;
			const double offY = topLeft.Y + (height - 1) / 2.0 - center.Y;
			const double distance = std::sqrt(offX * offX + offY * offY);

			if (distance >= bestDistance)
				continue;

			bool beside = false;

			for (auto const pFoot : heldUnits)
			{
				const CellStruct at = pFoot->GetMapCoords();
				const int gapX = std::max({ topLeft.X - at.X, at.X - (topLeft.X + width - 1), 0 });
				const int gapY = std::max({ topLeft.Y - at.Y, at.Y - (topLeft.Y + height - 1), 0 });

				if (std::max(gapX, gapY) <= JamBreachReachCells)
				{
					beside = true;
					break;
				}
			}

			if (!beside || !FootprintLeavesOneCellLane(topLeft, width, height))
				continue;

			bestDistance = distance;
			pBest = pBld;
		}

		if (!pBest)
			return 0;

		std::vector<std::pair<int, FootClass*>> shooters;

		for (auto const pFoot : heldUnits)
		{
			if (left.contains(pFoot) || pFoot->SlaveOwner || !pFoot->IsCloseEnoughToAttack(pBest))
				continue;

			auto const pSlot = pFoot->GetWeapon(pFoot->SelectWeapon(pBest));
			auto const pWeapon = pSlot ? pSlot->WeaponType : nullptr;

			if (!pWeapon || !pWeapon->Warhead || pWeapon->Damage <= 0 || !CanWarheadDamageEnemy(pWeapon->Warhead)
				|| GeneralUtils::GetWarheadVersusArmor(pWeapon->Warhead, pBest, pBest->Type) <= 0.0)
			{
				continue;
			}

			shooters.push_back({ pFoot->DistanceFrom(pBest), pFoot });
		}

		std::stable_sort(shooters.begin(), shooters.end(), [](auto const& a, auto const& b) { return a.first < b.first; });
		int count = 0;

		for (auto const& [distance, pFoot] : shooters)
		{
			if (count >= JamBreachShootersMost)
				break;

			pFoot->ClearMegaMissionData();
			pFoot->SetDestination(nullptr, true);
			pFoot->SetTarget(pBest);
			pFoot->QueueMission(Mission::Attack, true);
			left.insert(pFoot);
			++count;
		}

		if (count == 0)
		{
			// TEMP diagnostic: a barrier found that none of the held units can shoot (the first ones of each match).
			static int noShooterSerial = -1;
			static int noShooterCount = 0;

			if (noShooterSerial != NeuralMatchSerial)
			{
				noShooterSerial = NeuralMatchSerial;
				noShooterCount = 0;
			}

			if (noShooterCount++ < 20)
			{
				const CellStruct at = pBest->GetMapCoords();
				Debug::Log("[NeuralAI] Frame %d | House #%d finds %s at (%d,%d) leaving a one-cell lane where %d of our units are held at (%d,%d), "
					"but none of them can shoot it\n", Unsorted::CurrentFrame, pHouse->ArrayIndex, pBest->Type->ID, at.X, at.Y,
					static_cast<int>(heldUnits.size()), center.X, center.Y);
			}
		}
		else
		{
			CountDecision(NeuralDecision::JamBarrierBreach, pHouse->ArrayIndex);
			const CellStruct at = pBest->GetMapCoords();
			Debug::Log("[NeuralAI] Frame %d | House #%d shoots %s at (%d,%d) with %d units: it leaves a one-cell lane where %d of our units "
				"are held at (%d,%d), blocked for %d frames, health %d\n", Unsorted::CurrentFrame, pHouse->ArrayIndex, pBest->Type->ID, at.X,
				at.Y, count, static_cast<int>(heldUnits.size()), center.X, center.Y, blockedFor, pBest->Health);
		}

		return count;
	}

	// Jam breaker: our units held 450+ frames with an order pending, 8+ within 4 cells of each other in
	// open ground or 5+ in a narrow passage (bridge, tunnel tube, a corridor with fewer than 25 free
	// cells in 7x7), are a block (a rally point in a gap, two-way traffic at a choke). Looked for every
	// 60 frames, cleared at most once per 300:
	// - our idle ground units within 6 cells of it are moved out to free ground 8..14 cells away,
	//   preferably not toward where the held units want to go (up to 16);
	// - held units outside a plan whose move ends inside the block leave it the same way;
	// - in a narrow passage with traffic both ways, the smaller side backs off (orders dropped, 8..14
	//   cells away on its own side; the AI gives it a new job) so the other side gets through;
	// - a narrow passage blocked for JamBreachFrames: a neutral building of no worth that leaves a
	//   one-cell lane there is shot down by held units in range (BreachJamBarrier);
	// - a narrow passage where blocks are still found JamRerouteFrames after the first one is gone
	//   around: half of the units whose way leads past it, then all of them (JamRerouteHop).
	void UpdateJamBreaker(HouseClass* pHouse, const std::vector<NeuralHeldOrder>& held)
	{
		auto& macro = GetMacroState(pHouse);
		const int now = Unsorted::CurrentFrame;

		if (held.size() < 5 || (macro.LastJamBreakFrame >= 0 && now >= macro.LastJamBreakFrame && now - macro.LastJamBreakFrame < 300)
			|| (macro.LastJamCheckFrame >= 0 && now >= macro.LastJamCheckFrame && now - macro.LastJamCheckFrame < 60))
		{
			return;
		}

		macro.LastJamCheckFrame = now;

		auto const inBlock = [](const CellStruct& a, const CellStruct& b)
		{ return std::abs(a.X - b.X) <= 4 && std::abs(a.Y - b.Y) <= 4; };

		// The block with the most held units over what it takes there.
		size_t bestIdx = held.size();
		double bestRatio = 0.0;
		bool narrow = false;

		for (size_t i = 0; i < held.size(); ++i)
		{
			int count = 0;

			for (auto const& other : held)
			{
				if (inBlock(other.Cell, held[i].Cell))
					++count;
			}

			if (count < 5)
				continue;

			const bool isNarrow = IsNarrowPassage(held[i].Cell);
			const int need = isNarrow ? 5 : 8;
			const double ratio = static_cast<double>(count) / need;

			if (count >= need && ratio > bestRatio)
			{
				bestRatio = ratio;
				bestIdx = i;
				narrow = isNarrow;
			}
		}

		if (bestIdx >= held.size())
			return;

		const CellStruct seed = held[bestIdx].Cell;
		std::vector<std::pair<const NeuralHeldOrder*, std::pair<double, double>>> block;
		int sumX = 0, sumY = 0;
		double wantX = 0.0, wantY = 0.0;

		for (auto const& h : held)
		{
			if (!inBlock(h.Cell, seed))
				continue;

			const double len = std::max(1.0, h.Cell.DistanceFrom(h.Dest));
			const double wx = (h.Dest.X - h.Cell.X) / len;
			const double wy = (h.Dest.Y - h.Cell.Y) / len;
			block.push_back({ &h, { wx, wy } });
			sumX += h.Cell.X;
			sumY += h.Cell.Y;
			wantX += wx;
			wantY += wy;
		}

		const int n = static_cast<int>(block.size());
		const CellStruct center { static_cast<short>(sumX / n), static_cast<short>(sumY / n) };
		const double wantLen = std::sqrt(wantX * wantX + wantY * wantY);
		const double avgX = wantLen > 0.0 ? wantX / wantLen : 0.0;
		const double avgY = wantLen > 0.0 ? wantY / wantLen : 0.0;

		// The same narrow passage blocked again: since when, and from JamRerouteFrames on the way
		// around it opens (half of the units, then all of them) and stays open JamRerouteHoldFrames.
		int blockedFor = -1;

		if (narrow)
		{
			if (macro.JamSpot == CellStruct::Empty || macro.JamSpot.DistanceFrom(center) > JamSpotCells || now < macro.JamSpotSeenFrame
				|| now - macro.JamSpotSeenFrame > JamSpotGapFrames)
			{
				macro.JamSpot = center;
				macro.JamSpotSince = now;
			}

			macro.JamSpotSeenFrame = now;
			blockedFor = now - macro.JamSpotSince;

			if (blockedFor >= JamRerouteFrames)
			{
				const bool all = blockedFor >= JamRerouteAllFrames;

				if (now >= macro.JamRerouteUntil || macro.JamRerouteSpot != macro.JamSpot || all != macro.JamRerouteAll)
				{
					Debug::Log("[NeuralAI] Frame %d | House #%d passage at (%d,%d) blocked for %d frames: %s of the units take another way\n",
						now, pHouse->ArrayIndex, macro.JamSpot.X, macro.JamSpot.Y, blockedFor, all ? "all" : "half");
				}

				macro.JamRerouteSpot = macro.JamSpot;
				macro.JamRerouteUntil = now + JamRerouteHoldFrames;
				macro.JamRerouteAll = all;
			}

			// Blocked for long with no way around it: one of our buildings may hold it shut.
			if (blockedFor >= JamRerouteAllFrames && now >= macro.JamRerouteNoWayFrame && now - macro.JamRerouteNoWayFrame <= JamRerouteRetryFrames
				&& (now < macro.LastJamSealSellFrame || now - macro.LastJamSealSellFrame >= JamSealSellFrames))
			{
				for (auto const& [pHeld, want] : block)
				{
					FootClass* const pProbe = pHeld ? pHeld->Foot : nullptr;

					if (!pProbe || !pProbe->IsAlive || pProbe->InLimbo || pProbe->IsInAir() || pHeld->Dest.DistanceFrom(center) <= JamAvoidCells)
						continue;

					if (SellJamSeal(pHouse, pProbe, pHeld->Dest, center, avgX, avgY, blockedFor))
						macro.LastJamSealSellFrame = now;

					break;
				}
			}
		}

		std::vector<FootClass*> idle;
		std::vector<CellStruct> occupied;
		// Our units within 6 cells that are not idle, by what keeps them there (diagnostics).
		std::map<std::string, int> around;

		auto const consider = [&](FootClass* pFoot)
		{
			if (!pFoot || !pFoot->IsAlive || pFoot->InLimbo || pFoot->IsInAir())
				return;

			const CellStruct here = pFoot->GetMapCoords();

			if (here.DistanceFrom(center) > 14.0)
				return;

			occupied.push_back(here);

			if (here.DistanceFrom(center) > 6.0 || pFoot->Owner != pHouse)
				return;

			// Never a slave of a slave miner: it works in a crowd around its miner by design.
			if (pFoot->SlaveOwner)
			{
				around["slave"]++;
			}
			else if (IsIdleBlocker(pHouse, pFoot))
			{
				idle.push_back(pFoot);
			}
			else
			{
				auto const pAroundType = pFoot->GetTechnoType();
				auto const pAroundUnit = abstract_cast<UnitClass*>(pFoot);

				if (macro.PlanMembers.contains(pFoot->UniqueID))
					around["plan"]++;
				else if ((pAroundType && pAroundType->ResourceGatherer) || (pAroundUnit && pAroundUnit->Type && pAroundUnit->Type->Harvester))
					around["gatherer"]++;
				else if (pFoot->Target)
					around["target"]++;
				else
					around["m" + std::to_string(static_cast<int>(pFoot->CurrentMission))]++;
			}
		};

		for (auto const pUnit : UnitClass::Array)
			consider(pUnit);

		for (auto const pInf : InfantryClass::Array)
			consider(pInf);

		std::vector<CellStruct> taken;
		int moved = 0;

		// Free ground 8..14 cells away, off the passage mouths when there is any.
		auto const findWayOut = [&](FootClass* pFoot)
		{
			auto pCell = FindClearingCell(pFoot, center, 8, 14, avgX, avgY, occupied, taken, true);

			return pCell ? pCell : FindClearingCell(pFoot, center, 8, 14, avgX, avgY, occupied, taken);
		};

		// Where a held unit that backs off goes: off the passage mouths and the narrow passages while
		// there is such a cell, else off the mouths only, else any free ground; 8..14 cells first,
		// then past a long bridge's end (16..26; match #7080, 20-25 units held for minutes on a
		// bridge in two-way traffic, 0-3 backed off per break). Match #11562 (Fort Urban Square):
		// the side that backed off parked in the mouth at the far end of its bridge, the very cells
		// the other side had to cross, and the jam held 10500 frames.
		auto const findBackOff = [&](FootClass* pFoot, double prefX, double prefY) -> CellClass*
		{
			for (int strict = 2; strict >= 0; --strict)
			{
				const bool offMouths = strict >= 1;
				const bool offNarrow = strict >= 2;

				if (auto const pCell = FindClearingCell(pFoot, center, 8, 14, prefX, prefY, occupied, taken, offMouths, offNarrow))
					return pCell;

				if (auto const pCell = FindClearingCell(pFoot, center, 16, 26, prefX, prefY, occupied, taken, offMouths, offNarrow))
					return pCell;
			}

			return nullptr;
		};

		for (auto const pFoot : idle)
		{
			if (moved >= 16)
				break;

			if (auto const pCell = findWayOut(pFoot))
			{
				taken.push_back(pCell->MapCoords);

				// A ship that waits at a narrow passage makes room too (DropNavalPassageWait).
				DropNavalPassageWait(pFoot);

				if (IssueMoveOrder(pFoot, pCell, 0.0))
					++moved;
			}
		}

		// A held unit whose move ends inside the block itself is not passing through: it wants to
		// stand where the crowd is (a post, a rally spot, a cell another job handed out there). Outside
		// a plan it gives the spot up and leaves like the idle ones; its owner logic gives it new work.
		int gaveUp = 0;
		std::unordered_set<FootClass*> left;

		for (auto const& [pHeld, want] : block)
		{
			FootClass* const pFoot = pHeld ? pHeld->Foot : nullptr;

			if (moved + gaveUp >= 16)
				break;

			if (!pFoot || !pFoot->IsAlive || pFoot->InLimbo || pFoot->SlaveOwner || pHeld->Dest.DistanceFrom(center) > JamInsideCells
				|| (pFoot->CurrentMission != Mission::Move && pFoot->CurrentMission != Mission::AttackMove)
				|| macro.PlanMembers.contains(pFoot->UniqueID))
			{
				continue;
			}

			if (auto const pCell = findWayOut(pFoot))
			{
				taken.push_back(pCell->MapCoords);
				pFoot->ClearMegaMissionData();
				pFoot->SetTarget(nullptr);
				pFoot->SetDestination(nullptr, true);

				if (IssueMoveOrder(pFoot, pCell, 0.0))
				{
					++gaveUp;
					left.insert(pFoot);
				}
			}
		}

		// The passage stayed blocked for JamBreachFrames: a neutral building that leaves a one-cell lane
		// there is shot down by held units in range (BreachJamBarrier), before the others are sent around.
		int breaching = 0;

		if (narrow && blockedFor >= JamBreachFrames)
		{
			std::vector<FootClass*> heldUnits;

			for (auto const& [pHeld, want] : block)
			{
				if (pHeld && pHeld->Foot && pHeld->Foot->IsAlive && !pHeld->Foot->InLimbo && !pHeld->Foot->IsInAir())
					heldUnits.push_back(pHeld->Foot);
			}

			breaching = BreachJamBarrier(pHouse, heldUnits, center, blockedFor, left);
		}

		// The passage stayed blocked: held units of the block take the way around it at once
		// (JamRerouteHop says which ones); the others get it with their next order.
		int rerouted = 0;
		const int maxReroute = block.size() >= 20 ? 24 : 12;

		if (now < macro.JamRerouteUntil)
		{
			for (auto const& [pHeld, want] : block)
			{
				FootClass* const pFoot = pHeld ? pHeld->Foot : nullptr;

				if (rerouted >= maxReroute || !pFoot || !pFoot->IsAlive || pFoot->InLimbo || left.contains(pFoot))
					continue;

				if (auto const pHop = JamRerouteHop(pFoot, pHeld->Dest, true))
				{
					// An armed ship that carries nobody, or a unit that was on an attack-move, goes on fighting
					// (IssueAttackMoveHop).
					const bool attackMove = pFoot->MegaMission == Mission::AttackMove || pFoot->CurrentMission == Mission::AttackMove
						|| (IsWaterBound(pFoot->GetTechnoType()) && IsArmedNonTransport(pFoot->GetTechnoType()));
					pFoot->ClearMegaMissionData();
					pFoot->SetTarget(nullptr);

					if (attackMove ? IssueAttackMoveHop(pFoot, pHop) : IssueMoveOrder(pFoot, pHop, 1.5))
					{
						++rerouted;
						left.insert(pFoot);
					}
				}
			}
		}

		// Two-way traffic in a narrow passage: the smaller side backs off.
		// One-way mega-clog against a cliff/edge choke when no alternate route existed: decompress
		// the rear of the column so front units can turn around or clear the ramp.
		int yielded = 0;

		if (narrow)
		{
			const bool clearAxis = wantLen >= 0.3 * n;
			const double axisX = clearAxis ? avgX : block.front().second.first;
			const double axisY = clearAxis ? avgY : block.front().second.second;
			std::vector<std::pair<FootClass*, std::pair<double, double>>> forward, backward;

			for (auto const& [pHeld, want] : block)
			{
				const double dot = want.first * axisX + want.second * axisY;

				if (dot > 0.3)
					forward.push_back({ pHeld->Foot, want });
				else if (dot < -0.3)
					backward.push_back({ pHeld->Foot, want });
			}

			if (!forward.empty() && !backward.empty())
			{
				auto& yielders = backward.size() <= forward.size() ? backward : forward;

				for (auto const& [pFoot, want] : yielders)
				{
					if (yielded >= 12 || !pFoot || !pFoot->IsAlive || pFoot->InLimbo || left.contains(pFoot))
						continue;

					if (auto const pCell = findBackOff(pFoot, want.first, want.second))
					{
						taken.push_back(pCell->MapCoords);
						pFoot->ClearMegaMissionData();
						pFoot->SetTarget(nullptr);
						pFoot->SetDestination(nullptr, true);

						if (IssueMoveOrder(pFoot, pCell, 0.0))
							++yielded;
					}
				}
			}
			else if (rerouted == 0 && blockedFor >= JamRerouteFrames && forward.size() >= 10)
			{
				for (auto const& [pFoot, want] : forward)
				{
					if (yielded >= 10 || !pFoot || !pFoot->IsAlive || pFoot->InLimbo || left.contains(pFoot))
						continue;

					if (auto const pCell = findBackOff(pFoot, want.first, want.second))
					{
						taken.push_back(pCell->MapCoords);
						pFoot->ClearMegaMissionData();
						pFoot->SetTarget(nullptr);
						pFoot->SetDestination(nullptr, true);

						if (IssueMoveOrder(pFoot, pCell, 0.0))
						{
							++yielded;
							left.insert(pFoot);
						}
					}
				}
			}
		}

		// Two-way traffic with an allied house in a narrow passage (user, match #10077, Army of the
		// Potomac: an ally's soldiers going east to garrison a building and our tanks going west held
		// each other on a bridge for minutes, each house making only its own units give way). Allied
		// units within JamAlliedFlowCells heading against the block are the other side: when they
		// outnumber it (on a tie the house with the higher index), the block backs off like the smaller
		// side of our own two-way traffic. The ally's AI takes the mirror decision for its units.
		int alliedYielded = 0;

		if (narrow && wantLen >= 0.3 * n)
		{
			int alliedAgainst = 0;
			int lowestAlliedIndex = INT_MAX;

			auto const countAllied = [&](FootClass* pOther)
			{
				if (!pOther || !pOther->IsAlive || pOther->InLimbo || pOther->IsInAir() || !pOther->Owner || pOther->Owner == pHouse
					|| !pHouse->IsAlliedWith(pOther->Owner))
				{
					return;
				}

				const CellStruct otherCell = pOther->GetMapCoords();
				AbstractClass* const pOtherDest = pOther->Destination ? pOther->Destination : pOther->MegaDestination;

				if (!pOtherDest || otherCell.DistanceFrom(center) > JamAlliedFlowCells)
					return;

				const CellStruct otherGoal = CellClass::Coord2Cell(pOtherDest->GetCoords());
				const double len = std::max(1.0, otherCell.DistanceFrom(otherGoal));

				if (((otherGoal.X - otherCell.X) * avgX + (otherGoal.Y - otherCell.Y) * avgY) / len < -0.3)
				{
					++alliedAgainst;
					lowestAlliedIndex = std::min(lowestAlliedIndex, pOther->Owner->ArrayIndex);
				}
			};

			for (auto const pUnit : UnitClass::Array)
				countAllied(pUnit);

			for (auto const pInf : InfantryClass::Array)
				countAllied(pInf);

			if (alliedAgainst > n || (alliedAgainst == n && alliedAgainst > 0 && pHouse->ArrayIndex > lowestAlliedIndex))
			{
				for (auto const& [pHeld, want] : block)
				{
					FootClass* const pFoot = pHeld ? pHeld->Foot : nullptr;

					if (yielded + alliedYielded >= 12 || !pFoot || !pFoot->IsAlive || pFoot->InLimbo || left.contains(pFoot))
						continue;

					if (auto const pCell = findBackOff(pFoot, want.first, want.second))
					{
						taken.push_back(pCell->MapCoords);
						pFoot->ClearMegaMissionData();
						pFoot->SetTarget(nullptr);
						pFoot->SetDestination(nullptr, true);

						if (IssueMoveOrder(pFoot, pCell, 0.0))
						{
							++alliedYielded;
							left.insert(pFoot);
						}
					}
				}

				if (alliedYielded > 0)
				{
					Debug::Log("[NeuralAI] Frame %d | House #%d jam at (%d,%d): %d of %d held units back off for %d allied units coming the other way\n",
						now, pHouse->ArrayIndex, center.X, center.Y, alliedYielded, n, alliedAgainst);
				}
			}
		}

		// Ships in the block take a leg of a real water route (GroundRouteHop: cell by cell, buildings
		// block) to their destination: match #7061, Fludded Recources, 15 ships held for minutes in a
		// channel our own naval yard closed, with open sea all around the island. The leg of an armed
		// ship that carries nobody is an attack-move (IssueAttackMoveHop), that of the others a move.
		int detoured = 0;

		for (auto const& [pHeld, want] : block)
		{
			FootClass* const pShip = pHeld ? pHeld->Foot : nullptr;

			if (detoured >= 12 || !pShip || !pShip->IsAlive || pShip->InLimbo)
				continue;

			auto const pShipType = pShip->GetTechnoType();

			if (!pShipType || !(pShipType->Naval || pShipType->MovementZone == MovementZone::Water
				|| pShipType->MovementZone == MovementZone::WaterBeach))
			{
				continue;
			}

			if (auto const pHop = GroundRouteHop(pShip, pHeld->Dest, 14))
			{
				pShip->ClearMegaMissionData();
				pShip->SetTarget(nullptr);

				if (IsArmedNonTransport(pShipType) ? IssueAttackMoveHop(pShip, pHop) : IssueMoveOrder(pShip, pHop, 1.5))
					++detoured;
			}
		}

		if (detoured > 0)
		{
			CountDecision(NeuralDecision::GroundRouteHop, pHouse->ArrayIndex);
			Debug::Log("[NeuralAI] Frame %d | House #%d naval jam at (%d,%d): %d ships sent along a water route around it\n",
				now, pHouse->ArrayIndex, center.X, center.Y, detoured);
		}

		if (moved > 0 || gaveUp > 0 || yielded > 0 || detoured > 0 || rerouted > 0 || alliedYielded > 0 || breaching > 0)
		{
			macro.LastJamBreakFrame = now;

			if (moved > 0 || gaveUp > 0)
				CountDecision(NeuralDecision::JamCleared, pHouse->ArrayIndex);

			if (yielded > 0 || alliedYielded > 0)
				CountDecision(NeuralDecision::JamYielded, pHouse->ArrayIndex);

			if (rerouted > 0)
				CountDecision(NeuralDecision::GroundRouteHop, pHouse->ArrayIndex);

			Debug::Log("[NeuralAI] Frame %d | House #%d jam at (%d,%d)%s: %d held units, %d idle moved out (of %d idle), %d backed off, "
				"%d gave up a spot inside it, %d sent around\n", now, pHouse->ArrayIndex, center.X, center.Y,
				narrow ? " in a narrow passage" : "", n, moved, static_cast<int>(idle.size()), yielded, gaveUp, rerouted);
		}

		// What the block is made of (diagnostics, at most once per 900 frames): held units by mission,
		// the destinations most of them share, their types.
		if (now - macro.LastJamDiagFrame >= 900 || now < macro.LastJamDiagFrame)
		{
			macro.LastJamDiagFrame = now;
			std::map<int, int> byMission;
			std::map<std::pair<short, short>, int> byDest;
			std::map<std::string, int> byType;

			for (auto const& [pHeld, want] : block)
			{
				if (!pHeld || !pHeld->Foot)
					continue;

				byMission[static_cast<int>(pHeld->Foot->CurrentMission)]++;
				byDest[{ pHeld->Dest.X, pHeld->Dest.Y }]++;

				if (auto const pHeldType = pHeld->Foot->GetTechnoType())
					byType[pHeldType->ID]++;
			}

			std::string text;

			for (auto const& [mission, count] : byMission)
				text += "m" + std::to_string(mission) + "x" + std::to_string(count) + " ";

			std::vector<std::pair<int, std::pair<short, short>>> dests;

			for (auto const& [cell, count] : byDest)
				dests.push_back({ count, cell });

			std::sort(dests.begin(), dests.end(), [](auto const& a, auto const& b) { return a.first > b.first; });
			text += "| dest ";

			for (size_t i = 0; i < dests.size() && i < 4; ++i)
				text += "(" + std::to_string(dests[i].second.first) + "," + std::to_string(dests[i].second.second) + ")x" + std::to_string(dests[i].first) + " ";

			text += "| types ";

			for (auto const& [typeId, count] : byType)
				text += typeId + "x" + std::to_string(count) + " ";

			text += "| around ";

			for (auto const& [reason, count] : around)
				text += reason + "x" + std::to_string(count) + " ";

			Debug::Log("[NeuralAI] Frame %d | House #%d jam detail at (%d,%d): %s\n", now, pHouse->ArrayIndex, center.X, center.Y, text.c_str());

			// The ground around the first block of each house (diagnostics): '#' building, '~' water,
			// '^' impassable for tracked vehicles, 'u' our unit, 'e' another house's unit, 'H' a held
			// unit of the block, '.' free; 31 x 21 cells, row by row.
			if (!macro.JamMapLogged)
			{
				macro.JamMapLogged = true;
				Debug::Log("[NeuralAI] House #%d jam map around (%d,%d), x %d..%d:\n", pHouse->ArrayIndex, center.X, center.Y,
					center.X - 15, center.X + 15);

				for (int dy = -10; dy <= 10; ++dy)
				{
					char row[40] = {};

					for (int dx = -15; dx <= 15; ++dx)
					{
						const CellStruct c { static_cast<short>(center.X + dx), static_cast<short>(center.Y + dy) };
						auto const pCell = MapClass::Instance.TryGetCellAt(c);
						char ch = ' ';

						if (pCell)
						{
							ch = '.';

							if (pCell->GetBuilding())
								ch = '#';
							else if (pCell->LandType == LandType::Water)
								ch = '~';
							else if (!pCell->IsClearToMove(SpeedType::Track, true, true, -1, MovementZone::Normal, -1, false))
								ch = '^';

							if (ch == '.')
							{
								for (auto const& [pHeld, want] : block)
								{
									if (pHeld && pHeld->Cell == c)
									{
										ch = 'H';
										break;
									}
								}
							}

							if (ch == '.')
							{
								if (auto const pTechno = abstract_cast<TechnoClass*>(pCell->FirstObject); pTechno && pTechno->Owner)
									ch = pTechno->Owner == pHouse ? 'u' : 'e';
							}
						}

						row[dx + 15] = ch;
					}

					Debug::Log("[NeuralAI]   y %3d %s\n", center.Y + dy, row);
				}
			}
		}
	}

	// Bridge and tunnel mouths and narrow passages kept clear: every 300 frames, our idle ground units
	// (IsIdleBlocker) standing on a passage mouth (IsPassageMouthCell), on a bridge deck or within 2
	// cells of one, within 2 cells of a tunnel tube's entry or exit cell, within 3 cells of a tunnel
	// building of ours or an ally (Ares Tunnel=), or in a narrow passage (IsNarrowPassage: a road
	// between buildings, cliffs or water, user: idle units must not stand in the way near the roads)
	// are moved 4..12 cells away (not onto a bridge, a tube, a mouth or another narrow passage) when
	// one of our units within 6 cells waits there with an order (move, attack-move, enter, harvest;
	// 90+ frames on its cell). Up to 12 per pass.
	void UpdateJamMouths(HouseClass* pHouse)
	{
		auto& macro = GetMacroState(pHouse);
		const int now = Unsorted::CurrentFrame;

		if (macro.LastMouthClearFrame >= 0 && now >= macro.LastMouthClearFrame && now - macro.LastMouthClearFrame < 300)
			return;

		macro.LastMouthClearFrame = now;

		std::vector<std::pair<CellStruct, double>> mouths;

		for (auto const pTube : TubeClass::Array)
		{
			if (!pTube)
				continue;

			mouths.emplace_back(pTube->EnterCell, 2.0);
			mouths.emplace_back(pTube->ExitCell, 2.0);
		}

		for (auto const pBld : BuildingClass::Array)
		{
			if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || !pBld->Owner || !pHouse->IsAlliedWith(pBld->Owner))
				continue;

			auto const pBldExt = BuildingTypeExt::ExtMap.Find(pBld->Type);

			if (pBldExt && pBldExt->Tunnel)
			{
				const double reach = 3.0 + std::max(pBld->Type->GetFoundationWidth(), pBld->Type->GetFoundationHeight(false)) / 2.0;
				mouths.emplace_back(pBld->GetMapCoords(), reach);
			}
		}

		// Our units waiting with an order: the traffic a mouth is kept clear for.
		std::vector<CellStruct> waiting;

		auto const collectWaiting = [&](FootClass* pFoot)
		{
			if (!pFoot || pFoot->Owner != pHouse || !pFoot->IsAlive || pFoot->InLimbo || pFoot->IsInAir())
				return;

			const bool ordered = pFoot->CurrentMission == Mission::Move || pFoot->CurrentMission == Mission::AttackMove
				|| pFoot->MegaMission == Mission::AttackMove || pFoot->CurrentMission == Mission::Enter
				|| ((pFoot->CurrentMission == Mission::Harvest || pFoot->CurrentMission == Mission::Return) && pFoot->Destination);

			if (!ordered)
				return;

			auto const pClock = GetClock(macro, pFoot->UniqueID, NeuralClock::Still);

			if (pClock && now >= pClock->Since && now - pClock->Since >= 90)
				waiting.push_back(pFoot->GetMapCoords());
		};

		for (auto const pUnit : UnitClass::Array)
			collectWaiting(pUnit);

		for (auto const pInf : InfantryClass::Array)
			collectWaiting(pInf);

		if (waiting.empty())
			return;

		auto const atMouth = [&](const CellStruct& here) -> bool
		{
			if (IsPassageMouthCell(here))
				return true;

			for (auto const& [cell, reach] : mouths)
			{
				if (here.DistanceFrom(cell) <= reach)
					return true;
			}

			for (int dy = -2; dy <= 2; ++dy)
			{
				for (int dx = -2; dx <= 2; ++dx)
				{
					auto const pCell = MapClass::Instance.TryGetCellAt(
						CellStruct { static_cast<short>(here.X + dx), static_cast<short>(here.Y + dy) });

					if (pCell && (pCell->ContainsBridge() || pCell->ContainsBridgeEx()))
						return true;
				}
			}

			return false;
		};

		std::vector<CellStruct> occupied;
		std::vector<CellStruct> taken;
		int moved = 0;

		auto const clearFoot = [&](FootClass* pFoot)
		{
			if (moved >= 12 || !IsIdleBlocker(pHouse, pFoot))
				return;

			const CellStruct here = pFoot->GetMapCoords();
			bool trafficNear = false;

			for (auto const& w : waiting)
			{
				if (w != here && w.DistanceFrom(here) <= 6.0)
				{
					trafficNear = true;
					break;
				}
			}

			if (!trafficNear || (!atMouth(here) && !IsNarrowPassage(here)))
				return;

			if (occupied.empty())
			{
				for (auto const pU : UnitClass::Array)
				{
					if (pU && pU->IsAlive && !pU->InLimbo)
						occupied.push_back(pU->GetMapCoords());
				}
			}

			if (auto const pCell = FindClearingCell(pFoot, here, 4, 12, 0.0, 0.0, occupied, taken, true, true))
			{
				if (atMouth(pCell->MapCoords))
					return;

				taken.push_back(pCell->MapCoords);

				if (IssueMoveOrder(pFoot, pCell, 0.0))
					++moved;
			}
		};

		for (auto const pUnit : UnitClass::Array)
			clearFoot(pUnit);

		for (auto const pInf : InfantryClass::Array)
			clearFoot(pInf);

		if (moved > 0)
		{
			CountDecision(NeuralDecision::MouthCleared, pHouse->ArrayIndex);
			Debug::Log("[NeuralAI] Frame %d | House #%d cleared %d idle units from bridge/tunnel mouths and narrow passages\n", now,
				pHouse->ArrayIndex, moved);
		}
	}

	// Where an idle unit standing in an emergency lane steps aside: a free cell of its ground (water
	// for a ship) 1..EmergencyLaneSideCells away, on no lane, not a bridge, tube or passage mouth.
	// Across the way (dirX, dirY) beats along it, nearer beats farther, and open ground, cells no
	// unit stands on and cells not handed out yet are preferred (FindWaitCellNear, the lowest score).
	CellClass* FindLaneSideCell(FootClass* pFoot, const CellStruct& here, double dirX, double dirY,
		const std::unordered_set<int>& laneCells, const std::vector<CellStruct>& taken)
	{
		auto const pType = pFoot->GetTechnoType();

		if (!pType)
			return nullptr;

		const int zone = ObjectZone(pFoot, pType->MovementZone);
		const bool naval = pType->Naval || pType->MovementZone == MovementZone::Water || pType->MovementZone == MovementZone::WaterBeach;
		NeuralWaitAsker asker {};
		asker.Speed = pType->SpeedType;
		asker.Movement = pType->MovementZone;
		asker.Zone = zone;
		asker.Naval = naval;
		NeuralWaitSearch search {};
		search.MinRing = 1;
		search.MaxRing = EmergencyLaneSideCells;
		search.Pick = NeuralWaitPick::LowestScore;

		return FindWaitCellNear(here, search, asker,
			WaitInMap | WaitNoBuilding | WaitSurfaceOfAsker | WaitOffDeck | WaitOffMouth | WaitZone | WaitClearIgnoringUnits,
			[&laneCells](const CellStruct& c, const CellClass*) { return laneCells.contains(BridgeCellIndex(c)); },
			[&](const CellStruct& c, const CellClass* pCell, int r, int dx, int dy)
			{
				const double along = std::abs(dx * dirX + dy * dirY) / std::sqrt(static_cast<double>(dx * dx + dy * dy));
				int value = static_cast<int>(along * 100.0) + r * 20;

				if (pCell->GetContent())
					value += 60;

				if (std::find(taken.begin(), taken.end(), c) != taken.end())
					value += 200;

				if (IsNarrowPassage(c))
					value += 40;

				return value;
			});
	}

	// Emergency lanes (EmergencyLaneCheckFrames): our idle units standing on the next cells of a unit
	// of ours that waits with an order step aside, across its way, so it gets through.
	void UpdateEmergencyLanes(HouseClass* pHouse)
	{
		auto& macro = GetMacroState(pHouse);
		const int now = Unsorted::CurrentFrame;

		if (macro.LastEmergencyLaneFrame >= 0 && now >= macro.LastEmergencyLaneFrame && now - macro.LastEmergencyLaneFrame < EmergencyLaneCheckFrames)
			return;

		macro.LastEmergencyLaneFrame = now;

		struct NeuralLane
		{
			std::vector<CellStruct> Cells;
			double DirX;
			double DirY;
		};

		std::vector<NeuralLane> lanes;
		std::unordered_set<int> laneCells;

		auto const collectLane = [&](FootClass* pFoot)
		{
			if (!pFoot || pFoot->Owner != pHouse || !pFoot->IsAlive || pFoot->InLimbo || pFoot->IsInAir() || pFoot->Transporter)
				return;

			const bool ordered = pFoot->CurrentMission == Mission::Move || pFoot->CurrentMission == Mission::AttackMove
				|| pFoot->MegaMission == Mission::AttackMove || pFoot->CurrentMission == Mission::Enter
				|| pFoot->CurrentMission == Mission::Harvest || pFoot->CurrentMission == Mission::Return;
			AbstractClass* const pGoal = pFoot->Destination ? pFoot->Destination : pFoot->MegaDestination;

			if (!ordered || !pGoal)
				return;

			auto const pClock = GetClock(macro, pFoot->UniqueID, NeuralClock::Still);

			if (!pClock || now < pClock->Since || now - pClock->Since < EmergencyLaneWaitFrames)
				return;

			const CellStruct here = pFoot->GetMapCoords();
			NeuralLane lane { {}, 0.0, 0.0 };
			CellStruct cell = here;

			// Its path, the way the engine walks it.
			for (int step = 0; step < EmergencyLaneCells; ++step)
			{
				const int dir = pFoot->PathDirections[step];

				if (dir < 0 || dir > 7)
					break;

				cell = cell + Unsorted::AdjacentCell[dir];
				lane.Cells.push_back(cell);
			}

			// No path held: the straight way to its destination.
			if (lane.Cells.empty())
			{
				const CellStruct goal = CellClass::Coord2Cell(pGoal->GetCoords());
				const int dx = goal.X - here.X;
				const int dy = goal.Y - here.Y;
				const int span = std::max(std::abs(dx), std::abs(dy));

				for (int i = 1; i <= std::min(span, EmergencyLaneCells); ++i)
					lane.Cells.push_back(CellStruct { static_cast<short>(here.X + dx * i / span), static_cast<short>(here.Y + dy * i / span) });
			}

			if (lane.Cells.empty())
				return;

			const double vx = lane.Cells.back().X - here.X;
			const double vy = lane.Cells.back().Y - here.Y;
			const double len = std::sqrt(vx * vx + vy * vy);

			if (len < 0.5)
				return;

			lane.DirX = vx / len;
			lane.DirY = vy / len;

			for (auto const& c : lane.Cells)
				laneCells.insert(BridgeCellIndex(c));

			lanes.push_back(std::move(lane));
		};

		for (auto const pUnit : UnitClass::Array)
			collectLane(pUnit);

		for (auto const pInf : InfantryClass::Array)
			collectLane(pInf);

		if (lanes.empty())
			return;

		std::vector<CellStruct> taken;
		std::unordered_set<FootClass*> stepped;
		int moved = 0;
		int served = 0;

		for (auto const& lane : lanes)
		{
			if (moved >= EmergencyLaneMovesPerCheck)
				break;

			bool helped = false;

			for (auto const& c : lane.Cells)
			{
				auto const pCell = MapClass::Instance.CoordinatesLegal(c) ? MapClass::Instance.TryGetCellAt(c) : nullptr;

				if (!pCell || pCell->GetBuilding())
					break;

				for (auto pObj = pCell->GetContent(); pObj && moved < EmergencyLaneMovesPerCheck; pObj = pObj->NextObject)
				{
					auto const pBlocker = abstract_cast<FootClass*>(pObj);

					if (!pBlocker || stepped.contains(pBlocker) || !IsIdleBlocker(pHouse, pBlocker))
						continue;

					if (auto const pSide = FindLaneSideCell(pBlocker, c, lane.DirX, lane.DirY, laneCells, taken))
					{
						taken.push_back(pSide->MapCoords);
						stepped.insert(pBlocker);

						if (IssueMoveOrder(pBlocker, pSide, 0.0))
						{
							++moved;
							helped = true;
						}
					}
				}
			}

			if (helped)
				++served;
		}

		if (moved > 0)
		{
			CountDecision(NeuralDecision::JamCleared, pHouse->ArrayIndex);
			macro.EmergencyLaneMoved += moved;
			macro.EmergencyLaneServed += served;
		}

		if (macro.EmergencyLaneMoved > 0 && (macro.EmergencyLaneLogFrame < 0 || now < macro.EmergencyLaneLogFrame
			|| now - macro.EmergencyLaneLogFrame >= EmergencyLaneLogFrames))
		{
			Debug::Log("[NeuralAI] Frame %d | House #%d emergency lanes: %d idle units stepped aside for %d units waiting with an order "
				"(since frame %d)\n", now, pHouse->ArrayIndex, macro.EmergencyLaneMoved, macro.EmergencyLaneServed,
				std::max(0, macro.EmergencyLaneLogFrame));
			macro.EmergencyLaneLogFrame = now;
			macro.EmergencyLaneMoved = 0;
			macro.EmergencyLaneServed = 0;
		}
	}

	// Hovering flyer watchdog: a flying unit of ours (jumpjet, or a Fly unit that is no aircraft) held
	// in the air over one cell (within 1.5) for 600 frames, 900 when it is in a plan, without firing in
	// the last 300 frames, over water or 12+ cells from any building of ours, is doing nothing where
	// anti-air finds it (match #6164: a HIND hovered over the ocean on a finished move until shot
	// down; a jumpjet cannot settle on water, so its move never ends and nothing gave it new work).
	// Its orders are dropped and it flies home (FindCarrierHomeCell); the carryall / transport logic
	// takes it from there. The state is logged so the order that left it there can be traced.
	// Landed or near our base it is also released (orders dropped, free for the AI's next job, no trip
	// home) when what it holds is a dead order: a move it already finished, or a target out of reach
	// it does not go after (match #6176: a HIND landed on an island coast, Move to its own cell and a
	// target 67 cells away, for minutes; the ground watchdog skips jumpjets).
	int GroundRangeOf(TechnoTypeClass* pType);
	void OrderFootAttack(FootClass* pFoot, AbstractClass* pTarget);

	// A flyer that hits the ground and carries nothing, out of any plan, idle with no target (on Guard
	// or a finished move), goes for the nearest known enemy building within FlyerChainCells (user,
	// 2026-11-20: Kirovs «deberían seguir atacando enemigos conforme los van destruyendo»; with a bomb of
	// 1.5 cells such a flyer sees nothing to hit from Guard and waited for its wave's next order).
	bool ChainFlyerStrike(HouseClass* pHouse, UnitClass* pUnit)
	{
		auto const pType = pUnit->Type;

		if (pType->Passengers > 0 || pUnit->Target || GroundRangeOf(pType) <= 0 || GetMacroState(pHouse).PlanMembers.contains(pUnit->UniqueID))
			return false;

		const CellStruct here = pUnit->GetMapCoords();
		const bool guarding = pUnit->CurrentMission == Mission::Guard || pUnit->CurrentMission == Mission::Area_Guard;
		const bool finishedMove = pUnit->CurrentMission == Mission::Move && pUnit->MegaMission != Mission::AttackMove
			&& (!pUnit->Destination || CellClass::Coord2Cell(pUnit->Destination->GetCoords()).DistanceFrom(here) <= 1.5);

		if (!guarding && !finishedMove)
			return false;

		if (auto const pExt = UnitExt::Fetch(pUnit); pExt && pExt->CarryallCargo)
			return false;

		BuildingClass* pBest = nullptr;
		double bestDistance = FlyerChainCells + 0.01;

		for (auto const pBld : BuildingClass::Array)
		{
			if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || !pBld->Owner || pBld->Owner == pHouse || pBld->Owner->IsNeutral()
				|| pHouse->IsAlliedWith(pBld->Owner) || pBld->Type->Immune || pBld->Type->Insignificant || pBld->Type->Wall
				|| !IsEnemyBuildingKnown(pHouse, pBld))
			{
				continue;
			}

			const double distance = pBld->GetMapCoords().DistanceFrom(here);

			if (distance < bestDistance)
			{
				bestDistance = distance;
				pBest = pBld;
			}
		}

		if (!pBest)
			return false;

		OrderFootAttack(pUnit, pBest);
		NoteOrderCaller(pUnit, "attack");

		static int logSerial = -1;
		static int logCount = 0;

		if (logSerial != NeuralMatchSerial)
		{
			logSerial = NeuralMatchSerial;
			logCount = 0;
		}

		if (logCount++ < FlyerChainLogLines)
		{
			Debug::Log("[NeuralAI] House %d flyer chain (TEMP): %s %u at (%d,%d) idle (mission %d) -> %s of house %d at (%d,%d), %d cells, frame %d.\n",
				pHouse->ArrayIndex, pType->ID, pUnit->UniqueID, here.X, here.Y, static_cast<int>(pUnit->CurrentMission), pBest->Type->ID,
				pBest->Owner->ArrayIndex, pBest->GetMapCoords().X, pBest->GetMapCoords().Y, static_cast<int>(bestDistance), Unsorted::CurrentFrame);
		}

		return true;
	}

	void UpdateHoveringFlyers(HouseClass* pHouse)
	{
		auto& macro = GetMacroState(pHouse);
		const int now = Unsorted::CurrentFrame;
		const int hoverPrevious = BeginClockSample(macro, NeuralClock::Hover);

		for (auto const pUnit : UnitClass::Array)
		{
			// A flying transport of a transport operation (or active v2 LandTaxi) hangs over its cell
			// on purpose (it waits to come down, or for its passengers); its own manager handles watchdogs.
			if (!pUnit || pUnit->Owner != pHouse || !pUnit->IsAlive || pUnit->InLimbo || !pUnit->Type
				|| !(pUnit->Type->JumpJet || pUnit->Type->MovementZone == MovementZone::Fly)
				|| IsInTransportOp(pHouse, pUnit->UniqueID)
				|| (NeuralAIv2::UseV2Commander(pHouse) && IsInLandTaxi(pHouse, pUnit->UniqueID)))
			{
				continue;
			}

			// Idle with an enemy building near: the next strike (a new job starts a new track).
			if (ChainFlyerStrike(pHouse, pUnit))
				continue;

			const CellStruct here = pUnit->GetMapCoords();
			NeuralClockState track { here, now };

			if (auto const pCarried = CarriedClock(macro, pUnit->UniqueID, NeuralClock::Hover, hoverPrevious);
				pCarried && pCarried->Anchor.DistanceFrom(here) <= 1.5 && now >= pCarried->Since)
			{
				track = *pCarried;
			}

			auto const pHoverTargetTech = abstract_cast<TechnoClass*>(pUnit->Target);
			auto const pHoverTargetFoot = abstract_cast<FootClass*>(pHoverTargetTech);
			const bool hoverTargetAllied = pHoverTargetTech && pHoverTargetTech->IsAlive && !pHoverTargetTech->InLimbo
				&& pHoverTargetTech->Owner && pHouse->IsAlliedWith(pHoverTargetTech->Owner);
			const bool hoverTargetParasited = pHoverTargetFoot && pHoverTargetFoot->ParasiteEatingMe != nullptr;
			const bool activelyHoverHealing = hoverTargetAllied && IsRepairerUnit(pUnit)
				&& (pHoverTargetTech->GetHealthPercentage() < 0.99 || hoverTargetParasited)
				&& here.DistanceFrom(pHoverTargetTech->GetMapCoords()) <= 2.5;

			if (hoverTargetAllied && IsRepairerUnit(pUnit)
				&& pHoverTargetTech->GetHealthPercentage() >= 0.99 && !hoverTargetParasited)
			{
				pUnit->SetTarget(nullptr);
				pUnit->ClearMegaMissionData();
				pUnit->SetDestination(nullptr, true);
				pUnit->QueueMission(Mission::Guard, true);
				continue;
			}

			if (activelyHoverHealing || pUnit->IsFiring
				|| (pUnit->LastFireBulletFrame > 0 && now >= pUnit->LastFireBulletFrame && now - pUnit->LastFireBulletFrame < 300))
			{
				track.Since = now;
			}

			const bool inPlan = macro.PlanMembers.contains(pUnit->UniqueID);

			if (now - track.Since < (inPlan ? 900 : 600))
			{
				KeepClock(macro, pUnit->UniqueID, NeuralClock::Hover, track);
				continue;
			}

			auto const pCell = pUnit->GetCell();
			const bool inAir = pUnit->IsInAir();
			bool exposed = inAir && pCell && pCell->LandType == LandType::Water;

			if (inAir && !exposed)
			{
				exposed = true;

				for (auto const pOwnBld : pHouse->Buildings)
				{
					if (pOwnBld && pOwnBld->IsAlive && !pOwnBld->InLimbo && pOwnBld->GetMapCoords().DistanceFrom(here) <= 12.0)
					{
						exposed = false;
						break;
					}
				}
			}

			// A flyer that hits the ground and carries nothing is no stranded transport: a bomber over the
			// enemy base waits for the next order of its wave there (match #12600: Kirovs sent home 232
			// times, most of them near the enemy base). Only transports and flyers with no weapon for the
			// ground fly home when exposed; the others are only released from a dead order.
			if (exposed && pUnit->Type->Passengers <= 0 && GroundRangeOf(pUnit->Type) > 0)
			{
				auto const pFlyerExt = UnitExt::Fetch(pUnit);

				if (!pFlyerExt || !pFlyerExt->CarryallCargo)
					exposed = false;
			}

			auto const pDestCell = abstract_cast<CellClass*>(pUnit->Destination);
			const bool finishedMove = pUnit->CurrentMission == Mission::Move
				&& (!pUnit->Destination || CellClass::Coord2Cell(pUnit->Destination->GetCoords()).DistanceFrom(here) <= 1.5);
			const bool targetOutOfReach = pUnit->Target && !pUnit->IsCloseEnoughToAttack(pUnit->Target);
			const bool deadOrder = finishedMove || targetOutOfReach;

			if (!exposed && !deadOrder)
			{
				KeepClock(macro, pUnit->UniqueID, NeuralClock::Hover, track);
				continue;
			}

			auto const pTargetObj = abstract_cast<ObjectClass*>(pUnit->Target);
			auto const pCarryExt = UnitExt::Fetch(pUnit);
			Debug::Log("[NeuralAI] Frame %d | House #%d hovering %s #%u at (%d,%d) for %d frames: mission %d mega %d dest (%d,%d) target %s (%d,%d) passengers %d carryall state %d cargo %s plan %d -> %s\n",
				now, pHouse->ArrayIndex, pUnit->Type->ID, pUnit->UniqueID, here.X, here.Y, now - track.Since,
				static_cast<int>(pUnit->CurrentMission), static_cast<int>(pUnit->MegaMission),
				pDestCell ? pDestCell->MapCoords.X : -1, pDestCell ? pDestCell->MapCoords.Y : -1,
				pTargetObj && pTargetObj->GetType() ? pTargetObj->GetType()->ID : "-",
				pTargetObj ? pTargetObj->GetMapCoords().X : -1, pTargetObj ? pTargetObj->GetMapCoords().Y : -1,
				pUnit->Passengers.NumPassengers, pCarryExt ? static_cast<int>(pCarryExt->CarryallState) : -1,
				(pCarryExt && pCarryExt->CarryallCargo && pCarryExt->CarryallCargo->GetTechnoType()) ? pCarryExt->CarryallCargo->GetTechnoType()->ID : "-",
				inPlan ? 1 : 0, exposed ? "home" : "released");

			pUnit->SetTarget(nullptr);
			pUnit->ClearMegaMissionData();
			pUnit->SetDestination(nullptr, true);

			if (!exposed)
			{
				pUnit->QueueMission(Mission::Guard, true);
				ChainFlyerStrike(pHouse, pUnit);
			}
			else if (auto const pHome = FindCarrierHomeCell(pHouse, pUnit))
				IssueMoveOrder(pUnit, pHome, 0.0);
			else
				pUnit->QueueMission(Mission::Guard, true);

			CountDecision(NeuralDecision::HoverReleased, pHouse->ArrayIndex);
			// Its next stop starts a new track.
		}
	}

	// TEMP diagnostic: the biggest group of our held units (each within 2 cells of another) once it
	// has 12 or more, at most once per 900 frames per house: how far it runs, how many stand in a
	// narrow passage, how near their goals are, their missions, plans and the source of their last
	// wave or plan order (user, match #10286, Blistering Heatstroke: 40+ units of one house held in
	// one line by an enemy outpost, the followed one 3 cells from its goal).
	bool IsOnRepairTrip(const HouseClass* pHouse, DWORD uid);

	void LogHeldColumn(HouseClass* pHouse, const std::vector<NeuralHeldOrder>& held)
	{
		static int serial = -1;
		static int lastFrame[64] {};
		const int houseIndex = pHouse->ArrayIndex;
		const int now = Unsorted::CurrentFrame;

		if (serial != NeuralMatchSerial)
		{
			serial = NeuralMatchSerial;
			std::fill(std::begin(lastFrame), std::end(lastFrame), -1);
		}

		if (held.size() < 12 || houseIndex < 0 || houseIndex >= 64 || (lastFrame[houseIndex] >= 0 && now - lastFrame[houseIndex] < 900))
			return;

		std::vector<int> group(held.size(), -1);
		size_t bestGroup = 0;
		size_t bestSize = 0;

		for (size_t i = 0; i < held.size(); ++i)
		{
			if (group[i] >= 0)
				continue;

			std::vector<size_t> open { i };
			group[i] = static_cast<int>(i);
			size_t size = 0;

			while (!open.empty())
			{
				const size_t k = open.back();
				open.pop_back();
				++size;

				for (size_t j = 0; j < held.size(); ++j)
				{
					if (group[j] < 0 && std::abs(held[j].Cell.X - held[k].Cell.X) <= 2 && std::abs(held[j].Cell.Y - held[k].Cell.Y) <= 2)
					{
						group[j] = static_cast<int>(i);
						open.push_back(j);
					}
				}
			}

			if (size > bestSize)
			{
				bestSize = size;
				bestGroup = i;
			}
		}

		if (bestSize < 12)
			return;

		lastFrame[houseIndex] = now;
		auto const& macro = GetMacroState(pHouse);
		auto const& tags = CreditTags[std::clamp(houseIndex, 0, 31)];
		short minX = SHRT_MAX, maxX = SHRT_MIN, minY = SHRT_MAX, maxY = SHRT_MIN;
		int narrow = 0, goalNear = 0, goalMid = 0, goalFar = 0, inPlan = 0, onRepair = 0, longest = 0;
		std::map<std::string, int> missions, sources, types;
		std::map<std::pair<short, short>, int> dests;

		for (size_t i = 0; i < held.size(); ++i)
		{
			if (group[i] != static_cast<int>(bestGroup))
				continue;

			auto const& h = held[i];
			FootClass* const pFoot = h.Foot;
			minX = std::min(minX, h.Cell.X);
			maxX = std::max(maxX, h.Cell.X);
			minY = std::min(minY, h.Cell.Y);
			maxY = std::max(maxY, h.Cell.Y);
			narrow += IsNarrowPassage(h.Cell) ? 1 : 0;
			const double goal = h.Cell.DistanceFrom(h.Dest);
			(goal <= 4.0 ? goalNear : (goal <= 12.0 ? goalMid : goalFar))++;
			dests[{ h.Dest.X, h.Dest.Y }]++;

			if (auto const pClock = GetClock(macro, pFoot->UniqueID, NeuralClock::Still); pClock && now >= pClock->Since)
				longest = std::max(longest, now - pClock->Since);

			const bool member = macro.PlanMembers.contains(pFoot->UniqueID);
			inPlan += member ? 1 : 0;
			onRepair += IsOnRepairTrip(pHouse, pFoot->UniqueID) ? 1 : 0;
			missions["m" + std::to_string(static_cast<int>(pFoot->CurrentMission)) + "/" + std::to_string(static_cast<int>(pFoot->MegaMission))]++;

			if (auto const pType = pFoot->GetTechnoType())
				types[pType->ID]++;

			auto const it = tags.find(pFoot->UniqueID);
			const int source = it != tags.end() ? it->second.CommandSource : -1;
			std::string sourceName = source == CreditSourceWave ? "wave" : (source >= 0 ? "plan" + std::to_string(source) : "none");

			if (it != tags.end() && source >= 0)
				sourceName += now - it->second.CommandFrame < 1800 ? "<1800" : ">1800";

			sources[sourceName]++;
		}

		// Nearest building of a house we are at war with, to the group's centre.
		const CellStruct centre { static_cast<short>((minX + maxX) / 2), static_cast<short>((minY + maxY) / 2) };
		double enemyDist = 999.0;
		CellStruct enemyAt = CellStruct::Empty;

		for (auto const pBld : BuildingClass::Array)
		{
			if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Owner || pBld->Owner == pHouse || pHouse->IsAlliedWith(pBld->Owner)
				|| pBld->Owner->IsNeutral())
			{
				continue;
			}

			const double d = pBld->GetMapCoords().DistanceFrom(centre);

			if (d < enemyDist)
			{
				enemyDist = d;
				enemyAt = pBld->GetMapCoords();
			}
		}

		std::string text;

		for (auto const& [key, count] : missions)
			text += key + "x" + std::to_string(count) + " ";

		text += "| sources ";

		for (auto const& [key, count] : sources)
			text += key + "x" + std::to_string(count) + " ";

		std::vector<std::pair<int, std::pair<short, short>>> topDests;

		for (auto const& [cell, count] : dests)
			topDests.push_back({ count, cell });

		std::sort(topDests.begin(), topDests.end(), [](auto const& a, auto const& b) { return a.first > b.first; });
		text += "| dest ";

		for (size_t i = 0; i < topDests.size() && i < 5; ++i)
		{
			text += "(" + std::to_string(topDests[i].second.first) + "," + std::to_string(topDests[i].second.second) + ")x"
				+ std::to_string(topDests[i].first) + " ";
		}

		text += "| types ";

		for (auto const& [key, count] : types)
			text += key + "x" + std::to_string(count) + " ";

		Debug::Log("[NeuralAI] held column DIAG house %d frame %d: %d held in x %d..%d y %d..%d (%d in a narrow passage), goal within 4 cells %d, "
			"5-12 %d, farther %d, in a plan %d, on a repair trip %d, longest held %d frames, nearest enemy building (%d,%d) %.0f cells | %s\n",
			houseIndex, now, static_cast<int>(bestSize), minX, maxX, minY, maxY, narrow, goalNear, goalMid, goalFar, inPlan, onRepair, longest,
			enemyAt.X, enemyAt.Y, enemyDist, text.c_str());
	}

	// Narrow water passage gate (user approved, 2026-11-19): 23 destroyers of a house jammed a channel 4 cells wide, all
	// sent through it at once (match #11499). Every NavalPassageCheckFrames the ships of ours on their way (a move or an
	// attack-move whose goal is more than 3 cells off) that stand in a narrow water passage (IsNarrowWaterPassage) are
	// grouped, within 4 cells of the first one in UnitClass order; a group with NavalNarrowPassageShips or more of them
	// held still NavalPassageHeldFrames (IsFootHeldStill) is a jammed passage, and a column that moves passes whole. A
	// ship of ours on its way outside the narrow water, within NavalPassageApproachCells of a jammed passage, whose goal
	// lies past it (the passage nearer than the goal and within 3 cells of the straight way there), waits where it is:
	// its order is kept (NavalPassageWaits) and dropped, and the order helpers leave it alone (IsWaitingAtNavalPassage).
	// Never one that fights, a transport, one with passengers aboard, one on a repair trip or below 40% health, nor one
	// the gate let go on within NavalPassageCooldownFrames. It goes on, the longest waiting first (the lower UniqueID
	// among equals), while fewer than NavalNarrowPassageShips ships of ours stand held in the passage, or after
	// NavalPassageWaitMostFrames; it takes its order up again only while it is still idle with no other order. A ship a
	// transport operation takes stops waiting.
	void UpdateNavalPassageGate(HouseClass* pHouse)
	{
		auto& macro = GetMacroState(pHouse);
		const int now = Unsorted::CurrentFrame;

		if (macro.NavalPassageCheckFrame >= 0 && now >= macro.NavalPassageCheckFrame && now - macro.NavalPassageCheckFrame < NavalPassageCheckFrames)
			return;

		macro.NavalPassageCheckFrame = now;

		std::erase_if(macro.NavalPassageReleased, [now](const auto& entry)
			{ return now < entry.second || now - entry.second >= NavalPassageCooldownFrames; });

		struct NeuralShipOnWay
		{
			FootClass* Ship;
			CellStruct Cell;
			CellStruct Goal;
			bool Inside;
			bool Held;
		};

		std::vector<NeuralShipOnWay> onWay;
		std::map<DWORD, FootClass*> ownShips;

		for (auto const pUnit : UnitClass::Array)
		{
			if (!pUnit || pUnit->Owner != pHouse || !pUnit->IsAlive || pUnit->InLimbo || !pUnit->Type || !IsWaterBound(pUnit->Type))
				continue;

			ownShips.emplace(pUnit->UniqueID, pUnit);

			if (IsInTransportOp(pHouse, pUnit->UniqueID) || macro.NavalPassageWaits.contains(pUnit->UniqueID))
				continue;

			const bool attackMove = pUnit->MegaMission == Mission::AttackMove;
			AbstractClass* const pGoal = (attackMove && pUnit->MegaDestination) ? pUnit->MegaDestination : pUnit->Destination;

			if (!pGoal || (!attackMove && pUnit->CurrentMission != Mission::Move))
				continue;

			const CellStruct here = pUnit->GetMapCoords();
			const CellStruct goal = CellClass::Coord2Cell(pGoal->GetCoords());

			if (here.DistanceFrom(goal) <= 3.0)
				continue;

			onWay.push_back({ pUnit, here, goal,
				IsNarrowWaterPassage(here, pUnit->Type->MovementZone, ObjectZone(pUnit, pUnit->Type->MovementZone)),
				IsFootHeldStill(pHouse, pUnit, NavalPassageHeldFrames) });
		}

		auto const within4 = [](const CellStruct& a, const CellStruct& b)
		{ return std::abs(a.X - b.X) <= 4 && std::abs(a.Y - b.Y) <= 4; };

		// Ships of ours held in a passage: those on their way, in the narrow water within 4 cells of its centre, still.
		auto const heldIn = [&](const CellStruct& center)
		{
			return static_cast<int>(std::count_if(onWay.begin(), onWay.end(),
				[&](const NeuralShipOnWay& ship) { return ship.Inside && ship.Held && within4(ship.Cell, center); }));
		};

		// The jammed passages: the centre of each group in the narrow water with NavalNarrowPassageShips or more held still.
		std::vector<CellStruct> jammed;
		std::vector<bool> grouped(onWay.size(), false);

		for (size_t i = 0; i < onWay.size(); ++i)
		{
			if (!onWay[i].Inside || grouped[i])
				continue;

			int count = 0;
			int stillCount = 0;
			int sumX = 0;
			int sumY = 0;

			for (size_t j = i; j < onWay.size(); ++j)
			{
				if (onWay[j].Inside && !grouped[j] && within4(onWay[j].Cell, onWay[i].Cell))
				{
					grouped[j] = true;
					++count;
					stillCount += onWay[j].Held ? 1 : 0;
					sumX += onWay[j].Cell.X;
					sumY += onWay[j].Cell.Y;
				}
			}

			if (stillCount >= NavalNarrowPassageShips)
				jammed.push_back(CellStruct { static_cast<short>(sumX / count), static_cast<short>(sumY / count) });
		}

		int held = 0;

		for (auto const& ship : onWay)
		{
			auto const pShipType = ship.Ship->GetTechnoType();

			if (ship.Inside || ship.Ship->Target || !pShipType || pShipType->Passengers > 0 || ship.Ship->Passengers.NumPassengers > 0
				|| ship.Ship->GetHealthPercentage() < 0.4 || IsOnRepairTrip(pHouse, ship.Ship->UniqueID)
				|| macro.NavalPassageReleased.contains(ship.Ship->UniqueID))
			{
				continue;
			}

			for (auto const& center : jammed)
			{
				const double toCenter = ship.Cell.DistanceFrom(center);
				const double toGoal = ship.Cell.DistanceFrom(ship.Goal);

				if (within4(ship.Cell, center) || toCenter > NavalPassageApproachCells || toCenter >= toGoal)
					continue;

				const double wayX = (ship.Goal.X - ship.Cell.X) / toGoal;
				const double wayY = (ship.Goal.Y - ship.Cell.Y) / toGoal;
				const double offX = center.X - ship.Cell.X;
				const double offY = center.Y - ship.Cell.Y;

				if (offX * wayX + offY * wayY <= 0.0 || std::abs(offX * wayY - offY * wayX) > 3.0)
					continue;

				macro.NavalPassageWaits[ship.Ship->UniqueID] = { center, ship.Goal, ship.Ship->MegaMission == Mission::AttackMove, now };
				ship.Ship->ClearMegaMissionData();
				ship.Ship->SetDestination(nullptr, true);
				ship.Ship->QueueMission(Mission::Guard, true);
				CountDecision(NeuralDecision::NavalPassageWait, pHouse->ArrayIndex);
				++held;

				break;
			}
		}

		std::vector<std::pair<int, DWORD>> waiting;

		for (auto const& [uid, wait] : macro.NavalPassageWaits)
			waiting.emplace_back(wait.Frame, uid);

		std::sort(waiting.begin(), waiting.end());
		std::vector<CellStruct> released;
		int resumed = 0;

		for (auto const& [frame, uid] : waiting)
		{
			auto const itWait = macro.NavalPassageWaits.find(uid);

			if (itWait == macro.NavalPassageWaits.end())
				continue;

			const NeuralPassageWait wait = itWait->second;
			auto const itShip = ownShips.find(uid);

			if (itShip == ownShips.end() || IsInTransportOp(pHouse, uid))
			{
				macro.NavalPassageWaits.erase(itWait);
				continue;
			}

			const bool timeUp = now < wait.Frame || now - wait.Frame >= NavalPassageWaitMostFrames;
			const int stillInPassage = heldIn(wait.Passage) + static_cast<int>(std::count_if(released.begin(), released.end(),
				[&](const CellStruct& passage) { return within4(passage, wait.Passage); }));

			if (!timeUp && stillInPassage >= NavalNarrowPassageShips)
				continue;

			FootClass* const pShip = itShip->second;
			DropNavalPassageWait(pShip);
			released.push_back(wait.Passage);
			++resumed;

			// Only a ship still idle with no other order takes its order up again: one that fights or got an order meanwhile
			// is left to it.
			auto const pGoalCell = MapClass::Instance.TryGetCellAt(wait.Goal);
			const bool idle = (pShip->CurrentMission == Mission::Guard || pShip->CurrentMission == Mission::Area_Guard)
				&& !pShip->Target && !pShip->Destination && pShip->MegaMission != Mission::AttackMove;

			if (!pGoalCell || !idle)
				continue;

			if (wait.AttackMove)
				IssueAttackMoveHop(pShip, pGoalCell);
			else
				IssueMoveOrder(pShip, pGoalCell, 1.5);
		}

		// TEMP diagnostic: what the gate did, NavalPassageLogLines lines a match.
		static int logSerial = -1;
		static int logLines = 0;

		if (logSerial != NeuralMatchSerial)
		{
			logSerial = NeuralMatchSerial;
			logLines = 0;
		}

		if ((held > 0 || resumed > 0) && logLines < NavalPassageLogLines)
		{
			++logLines;
			Debug::Log("[NeuralAI] Frame %d | House #%d naval passage gate DIAG: %d jammed passages (first at (%d,%d), %d held in it), %d ships on "
				"their way, %d held outside, %d went on, %d waiting\n", now, pHouse->ArrayIndex, static_cast<int>(jammed.size()),
				jammed.empty() ? -1 : jammed.front().X, jammed.empty() ? -1 : jammed.front().Y, jammed.empty() ? 0 : heldIn(jammed.front()),
				static_cast<int>(onWay.size()), held, resumed, static_cast<int>(macro.NavalPassageWaits.size()));
		}
	}

	// Stuck order watchdog: a ground unit with a move or attack-move destination that has not
	// left its cell is released (orders cleared, back to Guard) so the AI gives it a new job:
	// after 450 frames when the destination is in another movement zone (unreachable: e.g. the
	// only bridge was destroyed and the pathfinder parks it on the near bank forever), after 1800
	// frames otherwise (a traffic jam that does not clear). Units fighting are never touched.
	// Aircraft stuck on an attack they never fly are released as well (see below).
	void UpdateStuckUnits(HouseClass* pHouse)
	{
		if (!pHouse)
			return;

		auto& macro = GetMacroState(pHouse);
		const int now = Unsorted::CurrentFrame;
		// Units of ours held 450+ frames on one cell with an order pending, and where they want to go.
		std::vector<NeuralHeldOrder> stuckOrders;
		const int orderPrevious = BeginClockSample(macro, NeuralClock::OrderStill);

		auto check = [&](FootClass* pFoot, bool skip)
		{
			if (skip || !pFoot || pFoot->Owner != pHouse || !pFoot->IsAlive || pFoot->InLimbo || pFoot->IsInAir())
				return;

			// The slaves of a slave miner walk between it and the ore in a crowd, and its slave manager
			// drives them: they are neither stuck nor in a jam, and an order of ours takes them off
			// their work (slaves were the unit most often "freed" from jams; a Yuri house sat at 5
			// credits for half an hour with its miners deployed).
			if (pFoot->SlaveOwner)
				return;

			// A unit of a transport operation waits on purpose by its beach, and the operation looks after
			// its moves (182 orders of this watchdog found on them in 13 matches).
			if (IsInTransportOp(pHouse, pFoot->UniqueID))
				return;

			auto const pType = pFoot->GetTechnoType();

			// Ships included: an unreachable naval order (land cell) is dropped like any other.
			if (!pType || pType->JumpJet || pType->Teleporter || pType->MovementZone == MovementZone::Fly)
				return;

			// An attack on a target out of reach counts as a move toward it: in a block of our own
			// units it waits for a path forever.
			const bool attackingOutOfReach = pFoot->CurrentMission == Mission::Attack && pFoot->Target
				&& !pFoot->IsCloseEnoughToAttack(pFoot->Target);
			// Entering a building (a tunnel, a depot, a bio reactor) waits in the queue like a move; a
			// transport's boarding has its own one-by-one control.
			BuildingClass* const pEnterBuilding = pFoot->CurrentMission == Mission::Enter
				? abstract_cast<BuildingClass*>(pFoot->Destination ? pFoot->Destination : pFoot->Target)
				: nullptr;
			// A unit whose pathfinder aborted a Move/AttackMove back to Guard or Area_Guard
			// often retains a stale non-null Destination far away while MegaMission is cleared.
			// Track it as a stuck order so UpdateJamBreaker and UpdateEmergencyLanes see base
			// and bridge jams and clear the phantom destination.
			const bool guardWithStaleDest = (pFoot->CurrentMission == Mission::Guard
					|| pFoot->CurrentMission == Mission::Area_Guard)
				&& pFoot->Destination != nullptr
				&& !pFoot->Target
				&& !pFoot->BunkerLinkedItem
				&& !IsLeavingItsFactory(pFoot)
				&& !IsFerryParkedToLoad(pHouse, pFoot->UniqueID)
				&& !IsInLandTaxi(pHouse, pFoot->UniqueID);
			const bool moving = pFoot->CurrentMission == Mission::Move || pFoot->CurrentMission == Mission::AttackMove
				|| pFoot->MegaMission == Mission::AttackMove || attackingOutOfReach || pEnterBuilding
				|| guardWithStaleDest;
			AbstractClass* const pDest = pEnterBuilding ? pEnterBuilding
				: (pFoot->Destination ? pFoot->Destination
					: (pFoot->MegaDestination ? pFoot->MegaDestination : (attackingOutOfReach ? pFoot->Target : nullptr)));

			if (!moving || !pDest)
				return;

			const CellStruct here = pFoot->GetMapCoords();
			const CellStruct destCell = CellClass::Coord2Cell(pDest->GetCoords());

			if (here.DistanceFrom(destCell) <= 2.5)
				return;

			NeuralClockState track { here, now };

			if (auto const pCarried = CarriedClock(macro, pFoot->UniqueID, NeuralClock::OrderStill, orderPrevious);
				pCarried && pCarried->Anchor.DistanceFrom(here) <= 1.5)
			{
				track = *pCarried;
			}

			auto const pTargetTechno = abstract_cast<TechnoClass*>(pFoot->Target);

			// Fighting: firing, or a live target within reach. A target out of reach does not keep a
			// unit that never moves from being released.
			if (pFoot->IsFiring
				|| (pTargetTechno && pTargetTechno->IsAlive && !pTargetTechno->InLimbo && pFoot->IsCloseEnoughToAttack(pTargetTechno)))
			{
				track.Since = now;
			}

			const int stuckFrames = now - track.Since;
			auto const pDestObject = abstract_cast<ObjectClass*>(pDest);
			const int footZone = ObjectZone(pFoot, pType->MovementZone);
			const int destZone = MapClass::Instance.GetMovementZoneType(
				destCell, pType->MovementZone, pDestObject && pDestObject->OnBridge);
			bool unreachable = footZone > 1 && destZone != footZone;

			// A destination on an impassable cell (a building, an obstacle; zone 1) is reachable
			// when a cell next to it (up to 2 away) is in our zone, as for attack-moves onto enemy
			// buildings.
			if (unreachable && destZone <= 1)
			{
				for (int r = 1; r <= 2 && unreachable; ++r)
				{
					for (int dy = -r; dy <= r && unreachable; ++dy)
					{
						for (int dx = -r; dx <= r && unreachable; ++dx)
						{
							if (std::abs(dx) != r && std::abs(dy) != r)
								continue;

							const CellStruct nc { static_cast<short>(destCell.X + dx), static_cast<short>(destCell.Y + dy) };

							if (MapClass::Instance.GetMovementZoneType(nc, pType->MovementZone, false) == footZone)
								unreachable = false;
						}
					}
				}
			}

			// Stalled attack-move or Guard/Area_Guard with a leftover Destination: the engine
			// fell back to Guard without clearing Destination or MegaMission. Feed non-unreachable
			// cases into stuckOrders so JamBreaker/EmergencyLanes unjam bases and bridges, clear the
			// stale destination, and nudge long-held non-deployer vehicles out of friendly crowds.
			const bool stalledAttackMove = (pFoot->CurrentMission == Mission::Guard || pFoot->CurrentMission == Mission::Area_Guard)
				&& pFoot->MegaMission == Mission::AttackMove;
			const bool stalledGuardDest = guardWithStaleDest && !stalledAttackMove;

			if ((unreachable && stuckFrames >= 450) || stuckFrames >= 1800
				|| ((stalledAttackMove || stalledGuardDest) && stuckFrames >= 150))
			{
				const bool heldLong = IsFootHeldStill(pHouse, pFoot, 180);

				if (!unreachable && (stalledAttackMove || stalledGuardDest))
					stuckOrders.push_back({ pFoot, here, destCell });

				pFoot->ClearMegaMissionData();
				pFoot->SetDestination(nullptr, true);
				pFoot->ClearNavigationList();
				pFoot->QueueMission(Mission::Guard, true);

				if (!unreachable && heldLong && (stalledAttackMove || stalledGuardDest)
					&& pFoot->WhatAmI() == AbstractType::Unit && !pFoot->BunkerLinkedItem)
				{
					auto const pU = static_cast<UnitClass*>(pFoot);

					if (pU->Type && !pU->Type->DeploysInto && !pU->Type->Harvester && !pU->Type->ResourceGatherer)
						pU->Scatter(CoordStruct::Empty, true, false);
				}

				const bool shouldNotifyV2Abort = unreachable || stuckFrames >= 1800
					|| IsFootHeldStill(pHouse, pFoot, 450);

				if (shouldNotifyV2Abort && NeuralAIv2::UseV2Commander(pHouse))
					NeuralAIv2::OnUnitStuckReleased(pHouse, pFoot->UniqueID, destCell);

				CountDecision(unreachable ? NeuralDecision::UnreachableOrderDropped
					: ((stalledAttackMove || stalledGuardDest) ? NeuralDecision::AttackMoveStalled : NeuralDecision::StuckUnitReleased),
					pHouse->ArrayIndex);
				return; // Its next order starts a new track.
			}

			if (stuckFrames >= 450)
				stuckOrders.push_back({ pFoot, here, destCell });

			KeepClock(macro, pFoot->UniqueID, NeuralClock::OrderStill, track);
		};

		for (auto const pUnit : UnitClass::Array)
			check(pUnit, !pUnit || !pUnit->Type || pUnit->Type->Harvester || pUnit->Type->ResourceGatherer);

		for (auto const pInf : InfantryClass::Array)
			check(pInf, false);

		// Where every ground unit of ours stands and since when (firing restarts it): IsFootHeldStill.
		{
			const int stillPrevious = BeginClockSample(macro, NeuralClock::Still);

			auto const trackProgress = [&](FootClass* pFoot)
			{
				if (!pFoot || pFoot->Owner != pHouse || !pFoot->IsAlive || pFoot->InLimbo || pFoot->IsInAir())
					return;

				const CellStruct here = pFoot->GetMapCoords();
				NeuralClockState track { here, now };

				if (auto const pCarried = CarriedClock(macro, pFoot->UniqueID, NeuralClock::Still, stillPrevious);
					pCarried && pCarried->Anchor.DistanceFrom(here) <= 1.5 && !pFoot->IsFiring)
				{
					track = *pCarried;
				}

				KeepClock(macro, pFoot->UniqueID, NeuralClock::Still, track);
			};

			for (auto const pUnit : UnitClass::Array)
				trackProgress(pUnit);

			for (auto const pInf : InfantryClass::Array)
				trackProgress(pInf);
		}

		PurgeClocks(macro);

		LogHeldColumn(pHouse, stuckOrders);
		UpdateJamBreaker(pHouse, stuckOrders);
		UpdateNavalPassageGate(pHouse);
		UpdateJamMouths(pHouse);
		UpdateEmergencyLanes(pHouse);
		UpdateHoveringFlyers(pHouse);

		// Aircraft on Mission::Attack that neither move nor fire: when the engine finds no fire
		// location for the target it goes back to "return to base" and, still armed and targeting,
		// straight back to picking a location, so the aircraft sits on its pad for the rest of the
		// match, never reloading and never free for other work. Released (target cleared, idle
		// mode: back to the pad and reload) after 450 frames on the ground without moving or a
		// shot, or 1800 frames in the air without a shot. Plan members too: their plan sends them
		// again once they rest armed (ReadyPlanAircraft); left alone they stayed on Attack on
		// their pad until the plan ran out of time.
		const int airPrevious = BeginClockSample(macro, NeuralClock::Air);

		for (auto const pAir : AircraftClass::Array)
		{
			if (!pAir || pAir->Owner != pHouse || !pAir->IsAlive || pAir->InLimbo || !pAir->Type || pAir->Type->Spawned
				|| pAir->CurrentMission != Mission::Attack || !pAir->Target || IsInTransportOp(pHouse, pAir->UniqueID))
			{
				continue;
			}

			const CellStruct here = pAir->GetMapCoords();
			// The cell and the ammo it keeps to, and since when (Aux: the ammo).
			NeuralClockState track { here, now, pAir->Ammo, now };

			if (auto const pCarried = CarriedClock(macro, pAir->UniqueID, NeuralClock::Air, airPrevious))
			{
				track = *pCarried;

				if (track.Anchor.DistanceFrom(here) > 1.5)
				{
					track.Anchor = here;
					track.Since = now;
				}

				if (track.Aux != pAir->Ammo)
				{
					track.Aux = pAir->Ammo;
					track.AuxSince = now;
				}
			}

			if (pAir->IsFiring)
			{
				track.Since = now;
				track.AuxSince = now;
			}

			// An aircraft sent to attack from its dock is put back to sleep by the dock one frame
			// later, with its target (trace of 2026-11-14: mission Sleep 14 frames old at every tick,
			// target kept, linked), so it never takes off and gets the same order every tick. With
			// a load to drop it leaves the dock's radio link as soon as it is on Attack.
			if (!pAir->IsInAir() && pAir->Ammo != 0)
			{
				if (auto const pHolder = abstract_cast<BuildingClass*>(pAir->GetNthLink(0)))
					pAir->SendCommand(RadioCommand::NotifyUnlink, pHolder);
			}

			const bool parked = !pAir->IsInAir() && now - track.Since >= 450 && now - track.AuxSince >= 450;
			const bool idleFlight = pAir->IsInAir() && now - track.AuxSince >= 1800;

			if (parked || idleFlight)
			{
				pAir->SetTarget(nullptr);
				pAir->SetDestination(nullptr, true);
				pAir->EnterIdleMode(false, true);
				CountDecision(NeuralDecision::AirAttackStalled, pHouse->ArrayIndex);
				continue; // Its next attack starts a new track.
			}

			KeepClock(macro, pAir->UniqueID, NeuralClock::Air, track);
		}
	}

	// Idle harvester dispatcher: an empty harvester on Harvest that has not left its cell for 900
	// frames found no ore within its scan, and vanilla keeps it waiting in place (e.g. on a
	// depleted field). Send it to the nearest worthy ore field (>= 4 ore cells in 5x5) on its own
	// landmass within 96 cells, 8+ cells away and 10+ cells from known enemy structures; on
	// arrival it falls back to Guard and the harvester logic puts it back on Harvest.
	// Chrono miners (Teleporter) and deployable gatherers are left alone: a destination makes a
	// chrono miner loop-teleport, and slave miners have their own routing.
	void UpdateIdleHarvesters(HouseClass* pHouse)
	{
		if (!pHouse)
			return;

		auto& macro = GetMacroState(pHouse);
		const int now = Unsorted::CurrentFrame;
		// Expert 0 in charge moves a harvester stuck on a drained field three times sooner.
		auto const pIdleExt = HouseExt::Fetch(pHouse);
		const int idleWait = (pIdleExt && pIdleExt->NeuralAI_ActiveExpert == 0) ? 300 : 900;
		std::vector<CellStruct> enemyStructures;
		bool enemyStructuresKnown = false;
		const int harvestPrevious = BeginClockSample(macro, NeuralClock::HarvestIdle);

		for (auto const pUnit : UnitClass::Array)
		{
			if (!pUnit || pUnit->Owner != pHouse || !pUnit->IsAlive || pUnit->InLimbo || !pUnit->Type
				|| !pUnit->Type->Harvester || pUnit->Type->Teleporter || pUnit->Type->DeploysInto || pUnit->IsInAir())
			{
				continue;
			}

			if (pUnit->CurrentMission != Mission::Harvest || pUnit->HasAnyLink()
				|| pUnit->Tiberium.GetTotalAmount() > 0.0f)
			{
				continue;
			}

			const CellStruct here = pUnit->GetMapCoords();
			NeuralClockState track { here, now };

			if (auto const pCarried = CarriedClock(macro, pUnit->UniqueID, NeuralClock::HarvestIdle, harvestPrevious);
				pCarried && pCarried->Anchor.DistanceFrom(here) <= 1.5)
			{
				track = *pCarried;
			}

			if (now - track.Since < idleWait)
			{
				KeepClock(macro, pUnit->UniqueID, NeuralClock::HarvestIdle, track);
				continue;
			}

			if (!enemyStructuresKnown)
			{
				enemyStructuresKnown = true;

				for (auto const pEB : BuildingClass::Array)
				{
					if (pEB && pEB->IsAlive && !pEB->InLimbo && pEB->Owner && pEB->Type && pEB->Owner != pHouse
						&& !pHouse->IsAlliedWith(pEB->Owner) && !pEB->Owner->IsNeutral() && IsEnemyBuildingKnown(pHouse, pEB))
					{
						enemyStructures.push_back(pEB->GetMapCoords());
					}
				}
			}

			const MovementZone mz = pUnit->Type->MovementZone;
			const int unitZone = ObjectZone(pUnit, mz);
			CellClass* pBestOre = nullptr;
			// Distance plus the enemy route heat the straight way there crosses (40 heat = 1 cell),
			// so a harvester does not cross the hottest enemy routes for a slightly closer field.
			int bestCost = INT_MAX;
			CellClass* pNearestOre = nullptr;
			int nearestDist = INT_MAX;

			for (int dy = -96; dy <= 96; dy += 3)
			{
				for (int dx = -96; dx <= 96; dx += 3)
				{
					const int d = std::max(std::abs(dx), std::abs(dy));

					if (d < 8 || (d >= bestCost && d >= nearestDist))
						continue;

					const CellStruct tc { static_cast<short>(here.X + dx), static_cast<short>(here.Y + dy) };
					auto const pCell = MapClass::Instance.TryGetCellAt(tc);

					if (!pCell || pCell->GetContainedTiberiumValue() <= 0)
						continue;

					if (unitZone >= 0 && MapClass::Instance.GetMovementZoneType(tc, mz, false) != unitZone)
						continue;

					bool nearEnemy = false;

					for (auto const& ec : enemyStructures)
					{
						if (std::max(std::abs(ec.X - tc.X), std::abs(ec.Y - tc.Y)) < 10)
						{
							nearEnemy = true;
							break;
						}
					}

					if (nearEnemy)
						continue;

					int fieldCells = 0;

					for (int fy = -2; fy <= 2; ++fy)
					{
						for (int fx = -2; fx <= 2; ++fx)
						{
							auto const pFC = MapClass::Instance.TryGetCellAt(
								CellStruct { static_cast<short>(tc.X + fx), static_cast<short>(tc.Y + fy) });

							if (pFC && pFC->GetContainedTiberiumValue() > 0)
								fieldCells++;
						}
					}

					if (fieldCells < 4)
						continue;

					if (d < nearestDist)
					{
						nearestDist = d;
						pNearestOre = pCell;
					}

					const int cost = d + RouteHeatAlong(pHouse, here, tc) / 40;

					if (cost < bestCost)
					{
						bestCost = cost;
						pBestOre = pCell;
					}
				}
			}

			if (pBestOre && pNearestOre && pBestOre != pNearestOre && pBestOre->MapCoords.DistanceFrom(pNearestOre->MapCoords) > 6.0)
				CountDecision(NeuralDecision::RouteHarvesterDetour, pHouse->ArrayIndex);

			if (!pBestOre)
				pBestOre = FindFreeOreFieldCell(pHouse, here, ObjectZone(pUnit, MovementZone::Normal), 8, true);

			if (pBestOre)
			{
				pUnit->SetDestination(pBestOre, true);
				pUnit->QueueMission(Mission::Move, true);
				NoteOrderCaller(pUnit, "move");
				CountDecision(NeuralDecision::IdleHarvesterSent, pHouse->ArrayIndex);
				continue; // A new track starts when it is back on Harvest.
			}

			// No field in reach: look again in 900 frames rather than scanning every tick.
			track.Since = now;
			KeepClock(macro, pUnit->UniqueID, NeuralClock::HarvestIdle, track);
		}
	}

	int BuildingGroundZone(const BuildingClass* pBld);

	// Calls visit(field, distance to `from`) for every ore field a slave miner of ours may take: on
	// its land (when zone >= 0), holding MinerFieldMinOreCells or more, with no mining site (a
	// deployed miner or a refinery of ours, of an ally or a known enemy one) and no cell of
	// `reserved` (fields other miners were just sent to) within MinerFieldClearCells, and no known
	// enemy structure within 12. The miner ignoreUid is left out of the mining sites.
	template <typename Visit>
	void ForEachMinerOreField(HouseClass* pHouse, const CellStruct& from, int zone, DWORD ignoreUid,
		const std::vector<CellStruct>& reserved, Visit&& visit)
	{
		if (!pHouse)
			return;

		std::vector<CellStruct> miningSites(reserved);
		std::vector<CellStruct> enemyStructures;

		for (auto const pBld : BuildingClass::Array)
		{
			if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || !pBld->Owner || pBld->UniqueID == ignoreUid)
				continue;

			const bool own = pBld->Owner == pHouse || pHouse->IsAlliedWith(pBld->Owner);
			const bool knownEnemy = !own && !pBld->Owner->IsNeutral() && IsEnemyBuildingKnown(pHouse, pBld);

			if ((pBld->Type->ResourceGatherer || pBld->Type->Refinery) && (own || knownEnemy))
				miningSites.push_back(pBld->GetMapCoords());

			if (knownEnemy)
				enemyStructures.push_back(pBld->GetMapCoords());
		}

		auto chebyshev = [](const CellStruct& a, const CellStruct& b)
		{
			return std::max(std::abs(a.X - b.X), std::abs(a.Y - b.Y));
		};

		for (auto const& field : GetOreFields())
		{
			if (field.OreCells < MinerFieldMinOreCells)
				continue;

			if (zone >= 0 && MapClass::Instance.GetMovementZoneType(field.Cell, MovementZone::Normal, false) != zone)
				continue;

			bool blocked = false;

			for (auto const& site : miningSites)
			{
				if (chebyshev(site, field.Cell) <= MinerFieldClearCells)
				{
					blocked = true;
					break;
				}
			}

			for (size_t e = 0; !blocked && e < enemyStructures.size(); ++e)
			{
				if (chebyshev(enemyStructures[e], field.Cell) <= 12)
					blocked = true;
			}

			if (blocked || IsOreFieldTakenByTeam(pHouse, field))
				continue;

			if (auto const pCell = MapClass::Instance.TryGetCellAt(field.Cell))
			{
				if (!visit(pCell, from != CellStruct::Empty ? chebyshev(field.Cell, from) : 0))
					return;
			}
		}
	}

	// The nearest field ForEachMinerOreField allows within maxDist cells of `from`, or nullptr.
	CellClass* FindMinerOreField(HouseClass* pHouse, const CellStruct& from, int zone, DWORD ignoreUid, int maxDist,
		const std::vector<CellStruct>& reserved = {})
	{
		if (from == CellStruct::Empty)
			return nullptr;

		CellClass* pBest = nullptr;
		int bestDist = maxDist + 1;

		ForEachMinerOreField(pHouse, from, zone, ignoreUid, reserved, [&](CellClass* pCell, int dist)
		{
			if (dist < bestDist)
			{
				bestDist = dist;
				pBest = pCell;
			}

			return true;
		});

		return pBest;
	}

	// How many fields ForEachMinerOreField allows on that land, counted up to `limit`.
	int CountMinerOreFields(HouseClass* pHouse, int zone, int limit)
	{
		int count = 0;

		ForEachMinerOreField(pHouse, CellStruct::Empty, zone, 0, {}, [&](CellClass*, int)
		{
			return ++count < limit;
		});

		return count;
	}

	// Deployed slave miners with no ore left in their slaves' reach. The engine packs one up by
	// itself only for ore within SlaveMinerLongScan of it; past that it stays deployed for good and
	// earns nothing, as a player would never leave it (match #10437: a Yuri house went from 6902 to
	// 425 ore per 900 frames with 295000 ore left in 68 fields of its land, its miners still deployed).
	// Every 150 frames: the ore samples of each miner (read by the economy unit cap, where a miner
	// without ore takes no place), and a miner without ore for MinerStrandedFrames packs up for the
	// field FindMinerOreField picks, as the engine does it (SlaveManagerClass::Owner_AI, state 5:
	// archive target, then Selling). The undeployed miner then goes to that field
	// (ExecuteTacticalAndSpecOpsMicro gives an idle one its field) and deploys there.
	void UpdateStrandedSlaveMiners(HouseClass* pHouse)
	{
		if (!pHouse || !IsAITickWindow(150, 0))
			return;

		auto& macro = GetMacroState(pHouse);
		const int now = Unsorted::CurrentFrame;
		const int reach = RulesClass::Instance ? std::clamp(RulesClass::Instance->SlaveMinerSlaveScan / Unsorted::LeptonsPerCell, 4, 32) : 14;
		std::unordered_map<DWORD, int> samples;
		std::unordered_map<DWORD, int> strandedSince;
		// Fields chosen in this pass: three miners packed up together went for the same field.
		std::vector<CellStruct> reservedFields;
		int deployed = 0;
		int productive = 0;
		int stranded = 0;

		for (auto const pBld : pHouse->Buildings)
		{
			if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || !pBld->Type->ResourceGatherer
				|| !pBld->Type->UndeploysInto)
			{
				continue;
			}

			deployed++;
			const CellStruct bc = pBld->GetMapCoords();
			int oreSamples = 0;

			for (int dy = -reach; dy <= reach; dy += 2)
			{
				for (int dx = -reach; dx <= reach; dx += 2)
				{
					auto const pCell = MapClass::Instance.TryGetCellAt(CellStruct { static_cast<short>(bc.X + dx), static_cast<short>(bc.Y + dy) });

					if (pCell && pCell->GetContainedTiberiumValue() > 0)
						oreSamples++;
				}
			}

			samples[pBld->UniqueID] = oreSamples;

			if (oreSamples >= MinerProductiveOreSamples)
			{
				productive++;
				continue;
			}

			stranded++;
			int since = now;

			if (auto const it = macro.StrandedMinerSince.find(pBld->UniqueID); it != macro.StrandedMinerSince.end() && it->second <= now)
				since = it->second;

			strandedSince[pBld->UniqueID] = since;

			if (now - since < MinerStrandedFrames || pBld->CurrentMission == Mission::Construction
				|| pBld->CurrentMission == Mission::Selling || pBld->QueuedMission == Mission::Selling)
			{
				continue;
			}

			auto const pField = FindMinerOreField(pHouse, bc, BuildingGroundZone(pBld), pBld->UniqueID, MinerFieldMaxCells, reservedFields);

			// No field in reach: looked for again after MinerStrandedFrames.
			if (!pField)
			{
				strandedSince[pBld->UniqueID] = now;
				continue;
			}

			Debug::Log("[NeuralAI] House %d slave miner %s %u at (%d,%d): %d ore samples within %d cells for %d frames, packs up for "
				"the field at (%d,%d), frame %d.\n", pHouse->ArrayIndex, pBld->Type->ID, pBld->UniqueID, bc.X, bc.Y, oreSamples, reach,
				now - since, pField->MapCoords.X, pField->MapCoords.Y, now);
			pBld->unknown_bool_4F8 = true;
			pBld->SetArchiveTarget(pField);
			pBld->QueueMission(Mission::Selling, false);
			reservedFields.push_back(pField->MapCoords);
			macro.MinerRelocations++;
			strandedSince.erase(pBld->UniqueID);
		}

		macro.MinerOreSamples = std::move(samples);
		macro.StrandedMinerSince = std::move(strandedSince);

		if (deployed > 0 && (macro.MinerLogFrame < 0 || now < macro.MinerLogFrame || now - macro.MinerLogFrame >= MinerLogFrames))
		{
			int slaves = 0;

			for (auto const pSlave : InfantryClass::Array)
			{
				if (pSlave && pSlave->IsAlive && !pSlave->InLimbo && pSlave->SlaveOwner && pSlave->SlaveOwner->Owner == pHouse)
					slaves++;
			}

			Debug::Log("[NeuralAI] House %d slave miners: %d deployed, %d with ore in reach, %d without, %d slaves at work, "
				"%d packed up since frame %d, frame %d.\n", pHouse->ArrayIndex, deployed, productive, stranded, slaves,
				macro.MinerRelocations, std::max(0, macro.MinerLogFrame), now);
			macro.MinerLogFrame = now;
			macro.MinerRelocations = 0;
		}

		// Harvest income of refinery harvesters against deployed miners, to weigh one economy against
		// the other (user: mobile refineries must not leave a house behind).
		if (macro.IncomeLogFrame < 0 || now < macro.IncomeLogFrame)
		{
			macro.IncomeLogFrame = now;
		}
		else if (now - macro.IncomeLogFrame >= IncomeLogFrames)
		{
			int harvesters = 0;
			int refineries = 0;

			for (auto const pOwnUnit : UnitClass::Array)
			{
				if (pOwnUnit && pOwnUnit->Owner == pHouse && pOwnUnit->IsAlive && pOwnUnit->Type && pOwnUnit->Type->Harvester
					&& !pOwnUnit->Type->DeploysInto)
				{
					harvesters++;
				}
			}

			for (auto const pOwnBld : pHouse->Buildings)
			{
				if (pOwnBld && pOwnBld->IsAlive && !pOwnBld->InLimbo && pOwnBld->Type && pOwnBld->Type->Refinery
					&& !pOwnBld->Type->ResourceGatherer)
				{
					refineries++;
				}
			}

			if (macro.HarvesterIncome > 0 || macro.MinerIncome > 0)
			{
				Debug::Log("[NeuralAI] House %d harvest income over %d frames: %d from %d harvesters at %d refineries, %d from %d "
					"deployed miners, frame %d.\n", pHouse->ArrayIndex, now - macro.IncomeLogFrame, macro.HarvesterIncome, harvesters,
					refineries, macro.MinerIncome, deployed, now);
			}

			// Income trend (user, 2026-11-18: foresee the falling resource flow, plan the expansion before
			// the credits run out): the income per gatherer of this window against the best of the last
			// IncomeTrendWindows. Under IncomeFallingPermille of it twice in a row, the economy is falling:
			// in 37 of 50 drops of ordinary matches the house had as many harvesters as at its best, each
			// one brought 3041 per window against 5593 (they drive farther to thinner ore), and the
			// fields-running-dry expansion waited until half the refineries had no ore left.
			const int gatherers = harvesters + deployed;

			if (gatherers >= 2 && now >= IncomeTrendMinFrame)
			{
				auto& windows = macro.IncomePerGathererWindows;
				const int perGatherer = (macro.HarvesterIncome + macro.MinerIncome) / gatherers;
				const int best = windows.empty() ? 0 : *std::max_element(windows.begin(), windows.end());
				const bool low = best > 0 && static_cast<int64_t>(perGatherer) * 1000 < static_cast<int64_t>(best) * IncomeFallingPermille;
				macro.IncomeLowWindows = low ? macro.IncomeLowWindows + 1 : 0;
				const bool falling = macro.IncomeLowWindows >= 2;

				if (falling != macro.IncomeFalling)
				{
					Debug::Log("[NeuralAI] House %d income trend: %s, %d per gatherer against the best %d of the last %d windows, "
						"%d gatherers at %d refineries, held ore %d lasting %d frames, frame %d.\n", pHouse->ArrayIndex,
						falling ? "falling" : "recovered", perGatherer, best, static_cast<int>(windows.size()), gatherers, refineries,
						macro.HeldOre, macro.HeldOreRunway, now);
				}

				macro.IncomeFalling = falling;
				windows.push_back(perGatherer);

				if (static_cast<int>(windows.size()) > IncomeTrendWindows)
					windows.erase(windows.begin());
			}
			else if (gatherers < 2)
			{
				macro.IncomeLowWindows = 0;
				macro.IncomeFalling = false;
			}

			macro.IncomeLogFrame = now;
			macro.HarvesterIncome = 0;
			macro.MinerIncome = 0;
		}
	}

	// The standing building of this house (alive, on the map) with this UniqueID, or null.
	BuildingClass* FindOwnStandingBuildingByID(HouseClass* pHouse, DWORD id)
	{
		for (auto const pBld : pHouse->Buildings)
		{
			if (pBld && pBld->IsAlive && !pBld->InLimbo && pBld->UniqueID == id)
				return pBld;
		}

		return nullptr;
	}

	// Offensive crawl bookkeeping: confirm the cells chosen for stones toward the enemy once a
	// structure of ours stands there, then count the confirmed stones that are destroyed. The
	// trainer credits slots 38 / 81 with how well forward stones survive.
	void UpdateOffensiveStones(HouseClass* pHouse)
	{
		if (!pHouse)
			return;

		auto& macro = GetMacroState(pHouse);
		const int now = Unsorted::CurrentFrame;

		if (now - macro.LastStoneCheckFrame < 150)
			return;

		macro.LastStoneCheckFrame = now;

		auto findOwnAt = [pHouse](const CellStruct& cell) -> BuildingClass*
		{
			for (auto const pB : pHouse->Buildings)
			{
				if (pB && pB->IsAlive && !pB->InLimbo && pB->Type && pB->GetMapCoords() == cell)
					return pB;
			}

			return nullptr;
		};

		std::vector<std::pair<CellStruct, int>> stillPending;

		for (auto const& [cell, frame] : macro.OffensiveStoneCells)
		{
			if (auto const pPlaced = findOwnAt(cell))
			{
				macro.OffensiveStones.push_back(pPlaced->UniqueID);
				CountDecision(NeuralDecision::CrawlStoneForward, pHouse->ArrayIndex);
			}
			else if (now - frame <= 1800)
			{
				stillPending.emplace_back(cell, frame);
			}
		}

		macro.OffensiveStoneCells = std::move(stillPending);

		// Bridgeheads (BridgeheadEnemyCells): a building of ours taken from an enemy near a known building
		// of an enemy, one to build around, becomes a stone of the offensive crawl.
		for (auto const pB : BuildingClass::Array)
		{
			if (!pB || !pB->IsAlive || pB->InLimbo || !pB->Type || !pB->Type->Capturable || !pB->Owner)
				continue;

			const int owner = pB->Owner->IsNeutral() ? -1 : pB->Owner->ArrayIndex;
			auto const [it, inserted] = macro.CapturableOwners.try_emplace(pB->UniqueID, owner);
			const int previous = it->second;
			it->second = owner;

			if (inserted || previous == owner || pB->Owner != pHouse || previous < 0 || previous >= HouseClass::Array.Count)
				continue;

			auto const pFormer = HouseClass::Array.GetItem(previous);
			auto const pType = pB->Type;

			if (!pFormer || pFormer == pHouse || pHouse->IsAlliedWith(pFormer)
				|| !(pType->BaseNormal || pType->ConstructionYard || pType->Factory != AbstractType::None || BuildingTypeExt::IsAIBaseNormal(pType))
				|| std::find(macro.OffensiveStones.begin(), macro.OffensiveStones.end(), pB->UniqueID) != macro.OffensiveStones.end())
			{
				continue;
			}

			const CellStruct bc = pB->GetMapCoords();
			const BuildingClass* pNearEnemy = nullptr;

			for (auto const pEB : BuildingClass::Array)
			{
				if (pEB && pEB != pB && pEB->IsAlive && !pEB->InLimbo && pEB->Type && !pEB->Type->Insignificant && pEB->Owner
					&& pEB->Owner != pHouse && !pHouse->IsAlliedWith(pEB->Owner) && !pEB->Owner->IsNeutral()
					&& pEB->GetMapCoords().DistanceFrom(bc) <= BridgeheadEnemyCells && IsEnemyBuildingKnown(pHouse, pEB))
				{
					pNearEnemy = pEB;
					break;
				}
			}

			if (!pNearEnemy)
				continue;

			macro.OffensiveStones.push_back(pB->UniqueID);
			CountDecision(NeuralDecision::CrawlStoneForward, pHouse->ArrayIndex);
			Debug::Log("[NeuralAI] House %d bridgehead (TEMP): %s at (%d,%d) taken from house %d, %s of house %d %d cells away, frame %d.\n",
				pHouse->ArrayIndex, pType->ID, bc.X, bc.Y, previous, pNearEnemy->Type->ID, pNearEnemy->Owner->ArrayIndex,
				static_cast<int>(pNearEnemy->GetMapCoords().DistanceFrom(bc)), now);
		}

		std::vector<DWORD> alive;

		for (const DWORD id : macro.OffensiveStones)
		{
			if (FindOwnStandingBuildingByID(pHouse, id))
				alive.push_back(id);
			else
				CountDecision(NeuralDecision::CrawlStoneLost, pHouse->ArrayIndex);
		}

		macro.OffensiveStones = std::move(alive);
	}

	// Cell of the newest forward stone of the offensive crawl still standing (the front), or Empty.
	CellStruct GetNewestOffensiveStoneCell(HouseClass* pHouse)
	{
		auto const& stones = GetMacroState(pHouse).OffensiveStones;

		if (stones.empty())
			return CellStruct::Empty;

		auto const pFront = FindOwnStandingBuildingByID(pHouse, stones.back());

		return pFront ? pFront->GetMapCoords() : CellStruct::Empty;
	}

	// Resource hoarder (Expert 6 at full strength, every house a little): the best ore field we
	// do not mine yet. Value = ore cells + 40 for a spawner tree (a renewable field); risk tier 0 =
	// no known enemy structure within 20 cells, 1 = one is near (only Expert 6 claims those, after
	// every tier 0 field); fields held by a known enemy refinery or ConYard (14 cells) are left to
	// the raid plans. Fog-fair: enemy structures count only when known. Only fields on the
	// landmass of one of our ConYards (the MCV / crawl can reach them).
	// The same pass grades the work there is for Expert 6 (ExpansionOpportunity, the selector
	// prior): explored free fields out of known enemy defense reach, by value over distance, the
	// best three; those beyond the crawl's reach (60 cells from any structure of ours) only count
	// while an expansion MCV can be built. Fields matter less the more we already mine.
	bool IsCellInKnownEnemyDefenseReach(HouseClass* pHouse, const CellStruct& cell, int marginCells);

	void UpdateResourceClaim(HouseClass* pHouse)
	{
		if (!pHouse)
			return;

		auto& macro = GetMacroState(pHouse);
		const int now = Unsorted::CurrentFrame;

		if (now - macro.LastResourceClaimFrame < 300)
			return;

		macro.LastResourceClaimFrame = now;
		macro.ResourceClaimCell = CellStruct::Empty;
		macro.ResourceClaimTreeCell = CellStruct::Empty;
		macro.ResourceClaimTier = -1;
		macro.ResourceClaimZone = -1;
		macro.ExpansionOpportunity = 0;
		macro.ClaimNeedsMCV = false;

		auto const pExt = HouseExt::Fetch(pHouse);
		const bool hoarder = pExt && pExt->NeuralAI_ActiveExpert == 6;

		std::vector<CellStruct> ownHubs;
		std::vector<std::pair<CellStruct, int>> ownAnchors; // cell, zone
		std::vector<CellStruct> ownStructures;

		for (auto const pBld : pHouse->Buildings)
		{
			if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type)
				continue;

			const CellStruct bc = pBld->GetMapCoords();

			if (pBld->Type->Refinery || pBld->Type->ResourceDestination)
				ownHubs.push_back(bc);

			if (pBld->Type->ConstructionYard)
				ownAnchors.emplace_back(bc, MapClass::Instance.GetMovementZoneType(bc, MovementZone::Normal, pBld->OnBridge));

			if (!pBld->Type->Wall && !pBld->Type->Insignificant && !pBld->Type->InvisibleInGame)
				ownStructures.push_back(bc);
		}

		if (ownAnchors.empty())
		{
			NoteTeamResourceClaim(pHouse, CellStruct::Empty);
			return;
		}

		// An expansion MCV is possible: a ground war factory and money for it, below the yard cap the
		// production uses (2 + free fields up to 3, + 1 with a big bank, at most 6).
		const int money = pHouse->Available_Money();
		const bool canSendMCV = pHouse->NumWarFactories > 0 && money >= 2500
			&& pHouse->NumConYards < std::clamp(2 + std::min(3, macro.UncolonizedOreFields) + (money >= 15000 ? 1 : 0), 2, 6);
		std::array<int, 3> bestWorth {};

		std::vector<CellStruct> enemyStructures;
		std::vector<CellStruct> enemyHubs;

		for (auto const pBld : BuildingClass::Array)
		{
			if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || !pBld->Owner || pBld->Owner == pHouse
				|| pHouse->IsAlliedWith(pBld->Owner) || pBld->Owner->IsNeutral() || pBld->Type->Insignificant
				|| pBld->Type->InvisibleInGame || !IsEnemyBuildingKnown(pHouse, pBld))
			{
				continue;
			}

			const CellStruct bc = pBld->GetMapCoords();
			enemyStructures.push_back(bc);

			if (pBld->Type->Refinery || pBld->Type->ResourceDestination || pBld->Type->ConstructionYard)
				enemyHubs.push_back(bc);
		}

		auto chebyshev = [](const CellStruct& a, const CellStruct& b)
		{
			return std::max(std::abs(a.X - b.X), std::abs(a.Y - b.Y));
		};

		int bestMetric = INT_MAX;
		// Best field left to a teammate (team blackboard: an ally mines it or claimed it first).
		int bestYieldedMetric = INT_MAX;

		for (auto const& field : GetOreFields())
		{
			if (std::any_of(ownHubs.begin(), ownHubs.end(), [&](const CellStruct& h) { return chebyshev(h, field.Cell) <= 14; }))
				continue;

			if (std::any_of(enemyHubs.begin(), enemyHubs.end(), [&](const CellStruct& h) { return chebyshev(h, field.Cell) <= 14; }))
				continue;

			const int tier = std::any_of(enemyStructures.begin(), enemyStructures.end(),
				[&](const CellStruct& e) { return chebyshev(e, field.Cell) <= 20; }) ? 1 : 0;

			if (tier == 1 && !hoarder)
				continue;

			const int fieldZone = MapClass::Instance.GetMovementZoneType(field.Cell, MovementZone::Normal, false);
			int dist = INT_MAX;

			for (auto const& [anchorCell, anchorZone] : ownAnchors)
			{
				if (anchorZone == fieldZone)
					dist = std::min(dist, chebyshev(anchorCell, field.Cell));
			}

			if (dist == INT_MAX)
				continue;

			const int value = field.OreCells + (field.SpawnerTree ? 40 : 0);
			const int metric = tier * 100000 + dist * 3 - value;
			int crawlDist = INT_MAX;

			for (auto const& sc : ownStructures)
				crawlDist = std::min(crawlDist, chebyshev(sc, field.Cell));

			const bool beyondCrawl = crawlDist > 60;

			if (IsOreFieldTakenByTeam(pHouse, field))
			{
				bestYieldedMetric = std::min(bestYieldedMetric, metric);
				continue;
			}

			if (metric < bestMetric)
			{
				bestMetric = metric;
				macro.ResourceClaimCell = field.Cell;
				macro.ResourceClaimTier = tier;
				macro.ResourceClaimZone = fieldZone;
				macro.ClaimNeedsMCV = beyondCrawl;
			}

			// Work for Expert 6: only what it knows (explored ground) and can take now.
			if (beyondCrawl && !canSendMCV)
				continue;

			auto const pFieldCell = MapClass::Instance.TryGetCellAt(field.Cell);

			if (!pFieldCell || !IsCellVisibleToAI(pHouse, pFieldCell) || IsCellInKnownEnemyDefenseReach(pHouse, field.Cell, 3))
				continue;

			int worth = std::min(120, value) * 2 * 30 / std::max(30, dist);

			if (tier == 1)
				worth /= 2;

			for (auto& slot : bestWorth)
			{
				if (worth > slot)
					std::swap(worth, slot);
			}
		}

		// Each field more is worth less the more we already mine (5% per refinery of ours, 8% with a
		// bank of 30000+ where income stopped being the limit; denied ground still counts, so never
		// below a third): on maps with ore everywhere the three best fields always look perfect.
		int opportunity = bestWorth[0] + bestWorth[1] + bestWorth[2];
		const int perRefinery = money >= 30000 ? 8 : 5;
		opportunity = opportunity * std::max(34, 100 - perRefinery * static_cast<int>(ownHubs.size())) / 100;

		// Nothing to gather with: the money for the first step of a crawl or a refinery is missing.
		if (money < 1500 && pHouse->CountResourceGatherers == 0)
			opportunity /= 2;

		macro.ExpansionOpportunity = std::min(450, opportunity);

		if (bestYieldedMetric < bestMetric)
		{
			CountDecision(NeuralDecision::TeamClaimYield, pHouse->ArrayIndex);

			if (macro.ResourceClaimCell != CellStruct::Empty && OreBlockKey(macro.ResourceClaimCell) != TeamReports[pHouse->ArrayIndex].ClaimBlock)
			{
				Debug::Log("[NeuralAI] Frame %d | Team | House #%d leaves a better ore field to its team, claims (%d,%d)\n", now,
					pHouse->ArrayIndex, macro.ResourceClaimCell.X, macro.ResourceClaimCell.Y);
			}
		}

		NoteTeamResourceClaim(pHouse, macro.ResourceClaimCell);

		// The field's spawner tree (within 6 cells of its cell): its refinery goes next to it.
		if (macro.ResourceClaimCell != CellStruct::Empty)
		{
			int bestTree = INT_MAX;

			for (int dy = -6; dy <= 6; ++dy)
			{
				for (int dx = -6; dx <= 6; ++dx)
				{
					const CellStruct tc { static_cast<short>(macro.ResourceClaimCell.X + dx), static_cast<short>(macro.ResourceClaimCell.Y + dy) };

					if (auto const pCell = MapClass::Instance.TryGetCellAt(tc))
					{
						if (auto const pTerrain = pCell->GetTerrain(false);
							pTerrain && pTerrain->IsAlive && pTerrain->Type && pTerrain->Type->SpawnsTiberium
							&& std::abs(dx) + std::abs(dy) < bestTree)
						{
							bestTree = std::abs(dx) + std::abs(dy);
							macro.ResourceClaimTreeCell = tc;
						}
					}
				}
			}
		}
	}

	bool CanBuildUnderHumanRules(HouseClass* pHouse, TechnoTypeClass* pType);

	// A real structure a player can place: not a hidden switch, limbo upgrade or wall.
	// AIBuildThis as the INI writes it decides for the Neural AI (user, 2026-11-20): =no keeps a building
	// from it, =yes lets it build one a human cannot pick from the sidebar (TechLevel -1, the AI variants of
	// a mod) under the other prerequisites. Without the tag a building is judged as a human's. A
	// construction yard comes from its MCV, never from a yard.
	bool IsKeptFromAI(const BuildingTypeClass* pType)
	{
		auto const& written = BuildingTypeExt::Fetch(pType)->AIBuildThis_Written;
		return written.isset() && !written.Get();
	}

	bool IsAIOnlyBuilding(const TechnoTypeClass* pType)
	{
		if (!pType || pType->WhatAmI() != AbstractType::BuildingType || pType->TechLevel >= 0)
			return false;

		auto const pBld = static_cast<const BuildingTypeClass*>(pType);
		return !pBld->ConstructionYard && BuildingTypeExt::Fetch(pBld)->AIBuildThis_Written.Get(false);
	}

	bool IsPlayerFacingBuilding(BuildingTypeClass* pType)
	{
		return pType && pType->Selectable && !pType->InvisibleInGame && !pType->Insignificant && !pType->Wall
			&& !pType->Gate && ((pType->TechLevel >= 0 && pType->TechLevel <= 10) || IsAIOnlyBuilding(pType));
	}

	// Radars and tech centers, the steps of a tree toward its top: Rules PrerequisiteRadar and
	// PrerequisiteTech, the [AI] BuildRadar and BuildTech lists, a Radar or SpySat building. Weighed as
	// tech whatever else they are: a tech center may grant a superweapon, a radar may be an airfield.
	bool IsCoreTechBuilding(BuildingTypeClass* pType)
	{
		if (!pType)
			return false;

		if (pType->Radar || pType->SpySat)
			return true;

		auto const pRules = RulesClass::Instance;

		if (!pRules)
			return false;

		const int idx = pType->ArrayIndex;

		return pRules->BuildTech.FindItemIndex(pType) != -1 || pRules->BuildRadar.FindItemIndex(pType) != -1
			|| pRules->PrerequisiteRadar.FindItemIndex(idx) != -1 || pRules->PrerequisiteTech.FindItemIndex(idx) != -1;
	}

	// We own a member of the Rules group (PrerequisiteRadar or PrerequisiteTech) this building belongs
	// to: the group is met, as the generic prerequisites of the mod see it (two tech labs of one side
	// meet one group), so another member is no tech step by itself.
	bool OwnsCoreTechGroupOf(HouseClass* pHouse, BuildingTypeClass* pType)
	{
		auto const pRules = RulesClass::Instance;

		if (!pHouse || !pType || !pRules)
			return false;

		auto const ownsMemberOf = [pHouse](TypeList<int>& group)
		{
			for (const int member : group)
			{
				if (member >= 0 && member < BuildingTypeClass::Array.Count
					&& pHouse->CountOwnedNow(BuildingTypeClass::Array.GetItem(member)) > 0)
				{
					return true;
				}
			}

			return false;
		};

		const int idx = pType->ArrayIndex;

		return (pRules->PrerequisiteRadar.FindItemIndex(idx) != -1 && ownsMemberOf(pRules->PrerequisiteRadar))
			|| (pRules->PrerequisiteTech.FindItemIndex(idx) != -1 && ownsMemberOf(pRules->PrerequisiteTech));
	}

	void CollectPrerequisiteBuildings(int prereq, std::vector<int>& out, int depth);

	// Branch choices (map-wide, computed once per match): building types that exclude another
	// building through Prerequisite.Negative, or are excluded by one. Building one closes the other
	// branch (two tech labs, rival defense lines), so a player picks by taste, not by a fixed rule.
	std::vector<char> BranchChoiceBuildings;
	int BranchChoiceMatchSerial { -1 };
	bool BranchChoiceReady { false };

	bool IsBranchChoiceBuilding(int buildingIdx)
	{
		if (!BranchChoiceReady || BranchChoiceMatchSerial != NeuralMatchSerial
			|| static_cast<int>(BranchChoiceBuildings.size()) != BuildingTypeClass::Array.Count)
		{
			BranchChoiceReady = true;
			BranchChoiceMatchSerial = NeuralMatchSerial;
			BranchChoiceBuildings.assign(static_cast<size_t>(BuildingTypeClass::Array.Count), 0);

			std::vector<int> excluded;

			for (auto const pType : BuildingTypeClass::Array)
			{
				auto const pTypeExt = pType ? TechnoTypeExt::Fetch(pType) : nullptr;

				if (!pTypeExt || pTypeExt->Prerequisite_Negative.empty())
					continue;

				for (const int negative : pTypeExt->Prerequisite_Negative)
				{
					excluded.clear();
					CollectPrerequisiteBuildings(negative, excluded, 0);

					for (const int b : excluded)
					{
						if (b >= 0 && b < BuildingTypeClass::Array.Count)
						{
							BranchChoiceBuildings[static_cast<size_t>(b)] = 1;
							BranchChoiceBuildings[static_cast<size_t>(pType->ArrayIndex)] = 1;
						}
					}
				}
			}
		}

		return buildingIdx >= 0 && buildingIdx < static_cast<int>(BranchChoiceBuildings.size())
			&& BranchChoiceBuildings[static_cast<size_t>(buildingIdx)] != 0;
	}

	// Deterministic per-match taste in [-range, range] for one house and one type (game seed,
	// house, type): the same all match, different between matches, identical on every client.
	int MatchTaste(HouseClass* pHouse, int typeIdx, int range)
	{
		const uint32_t taste = (static_cast<uint32_t>(Game::Seed) * 2654435761u)
			^ (static_cast<uint32_t>(pHouse->ArrayIndex + 1) * 40503u)
			^ (static_cast<uint32_t>(typeIdx + 1) * 2246822519u);
		return static_cast<int>(taste % static_cast<uint32_t>(2 * range + 1)) - range;
	}

	// Building types that satisfy one prerequisite entry: the building itself (index >= 0), or the
	// members of a generic prerequisite group (index < 0: Phobos [GenericPrerequisites] when
	// defined, else the vanilla POWER / FACTORY / BARRACKS / RADAR / TECH / PROC lists).
	void CollectPrerequisiteBuildings(int prereq, std::vector<int>& out, int depth)
	{
		if (prereq >= 0)
		{
			out.push_back(prereq);
			return;
		}

		if (depth > 4)
			return;

		auto const pRulesExt = RulesExt::Global();
		const int group = -prereq;

		if (pRulesExt && group < pRulesExt->GenericPrerequisites.Count && pRulesExt->GenericPrerequisites.GetItem(group).Count > 0)
		{
			for (const int member : pRulesExt->GenericPrerequisites.GetItem(group))
				CollectPrerequisiteBuildings(member, out, depth + 1);

			return;
		}

		auto const pRules = RulesClass::Instance;

		if (!pRules)
			return;

		TypeList<int>* pList = nullptr;

		switch (prereq)
		{
		case -1: pList = &pRules->PrerequisitePower; break;
		case -2: pList = &pRules->PrerequisiteFactory; break;
		case -3: pList = &pRules->PrerequisiteBarracks; break;
		case -4: pList = &pRules->PrerequisiteRadar; break;
		case -5: pList = &pRules->PrerequisiteTech; break;
		case -6: pList = &pRules->PrerequisiteProc; break;
		default: break;
		}

		if (pList)
		{
			for (const int member : *pList)
				out.push_back(member);
		}
	}

	// Tech tree progress like a human player (every 900 frames): for each building type we do not
	// own, how many unit or building types of our tree (not buildable yet) list it, or a generic
	// group it belongs to, among their missing prerequisites. Read from the prerequisite lists, nothing named, so captured ConYards that
	// open foreign trees count the same way. HasBuildableTechUnlock: one of those unlockers can be
	// built right now (its own prerequisites are met), so the tech tree is not done yet.
	void UpdateTechUnlocks(HouseClass* pHouse)
	{
		if (!pHouse)
			return;

		auto& macro = GetMacroState(pHouse);
		const int now = Unsorted::CurrentFrame;

		if (now - macro.TechUnlockFrame < 900 && now >= macro.TechUnlockFrame)
			return;

		macro.TechUnlockFrame = now;
		macro.TechUnlocks.clear();
		macro.TechUnlockTypes.clear();
		macro.HasBuildableTechUnlock = false;

		std::vector<int> satisfiers;

		// Our tree: types available to our country (HouseExt::IsAvailableToHouse: owners, required
		// and forbidden houses, parent country), or owned by the country of a foreign ConYard we hold
		// (a captured one opens its owners' tree), within our tech level. "Not buildable yet" is
		// judged under human rules (CanBuildUnderHumanRules): for an AI house the game's CanBuild
		// skips prerequisites and even ownership, so it calls nearly everything buildable.
		DWORD foreignYardOwners = 0u;

		for (auto const pOwnBld : pHouse->Buildings)
		{
			if (pOwnBld && pOwnBld->IsAlive && pOwnBld->Type && pOwnBld->Type->ConstructionYard
				&& !HouseExt::IsAvailableToHouse(pHouse, pOwnBld->Type))
			{
				foreignYardOwners |= pOwnBld->Type->OwnerFlags;
			}
		}

		// Research: a superweapon that delivers hidden (limbo) buildings opens what lists them as
		// prerequisites. Those buildings are never on the sidebar, so the unlock counts for the
		// visible building that grants the superweapon. A two-step research (a hidden marker that
		// grants the finishing superweapon) is followed back to the visible building too.
		std::unordered_map<int, std::vector<int>> limboHosts;

		for (auto const pHostType : BuildingTypeClass::Array)
		{
			if (!pHostType || pHostType->TechLevel > pHouse->TechLevel)
				continue;

			auto const pHostExt = BuildingTypeExt::Fetch(pHostType);
			const int swSlots = 2 + static_cast<int>(pHostExt->SuperWeapons.size());

			for (int i = 0; i < swSlots; ++i)
			{
				auto const pSWType = SuperWeaponTypeClass::Array.GetItemOrDefault(pHostExt->GetSuperWeaponIndex(i));

				if (!pSWType)
					continue;

				for (auto const pDelivered : SWTypeExt::Fetch(pSWType)->LimboDelivery_Types)
				{
					if (pDelivered && pDelivered != pHostType && !IsPlayerFacingBuilding(pDelivered))
						limboHosts[pDelivered->ArrayIndex].push_back(pHostType->ArrayIndex);
				}
			}
		}

		// Visible buildings of our tree that grant (directly or through a hidden marker) the
		// superweapon delivering this hidden building, in building array order.
		auto researchHostsOf = [&](int limboIdx, std::vector<int>& out)
		{
			std::vector<int> pending { limboIdx };
			std::vector<int> seen;

			for (size_t step = 0; step < pending.size() && step < 16; ++step)
			{
				auto const it = limboHosts.find(pending[step]);

				if (it == limboHosts.end())
					continue;

				for (const int host : it->second)
				{
					if (std::find(seen.begin(), seen.end(), host) != seen.end())
						continue;

					seen.push_back(host);
					auto const pHost = BuildingTypeClass::Array.GetItem(host);

					if (!IsPlayerFacingBuilding(pHost))
						pending.push_back(host);
					else if ((pHost->TechLevel >= 0 || IsAIOnlyBuilding(pHost)) && !IsKeptFromAI(pHost)
						&& (HouseExt::IsAvailableToHouse(pHouse, pHost) || (pHost->OwnerFlags & foreignYardOwners)))
						out.push_back(host);
				}
			}
		};

		auto scanType = [&](TechnoTypeClass* pType)
		{
			// What a captured secret lab grants is outside the tech levels on purpose (as in
			// CanBuildUnderHumanRules): its missing prerequisites count like those of any other type,
			// so the house builds toward a boon it holds and cannot make yet. So does a building only
			// the AI builds (IsAIOnlyBuilding); one kept from the AI counts for nothing, and so does a
			// type the practice ground's structures-only rival may never build (PracticeRefusesType).
			if (!pType || PracticeRefusesType(pHouse, pType) || (!pHouse->HasFromSecretLab(pType) && !IsAIOnlyBuilding(pType)
					&& (pType->TechLevel < 0 || pType->TechLevel > pHouse->TechLevel))
				|| (pType->WhatAmI() == AbstractType::BuildingType && IsKeptFromAI(static_cast<BuildingTypeClass*>(pType)))
				|| !(HouseExt::IsAvailableToHouse(pHouse, pType) || (pType->OwnerFlags & foreignYardOwners))
				|| CanBuildUnderHumanRules(pHouse, pType))
			{
				return;
			}

			std::vector<int> unlockers;

			for (const int prereq : pType->Prerequisite)
			{
				const bool met = prereq >= 0 ? HouseExt::HasBuildingPrerequisite(pHouse, prereq)
					: (RulesExt::Global() && -prereq < RulesExt::Global()->GenericPrerequisites.Count
						&& RulesExt::Global()->GenericPrerequisites.GetItem(-prereq).Count > 0
						? HouseExt::HasGenericPrerequisite(prereq, pHouse)
						: false);

				if (met)
					continue;

				satisfiers.clear();
				CollectPrerequisiteBuildings(prereq, satisfiers, 0);

				// A vanilla group we already own a member of is met as well.
				if (prereq < 0 && std::any_of(satisfiers.begin(), satisfiers.end(),
						[pHouse](int b) { return HouseExt::HasBuildingPrerequisite(pHouse, b); }))
				{
					continue;
				}

				for (const int b : satisfiers)
				{
					if (b < 0 || b >= BuildingTypeClass::Array.Count)
						continue;

					if (IsPlayerFacingBuilding(BuildingTypeClass::Array.GetItem(b)))
						unlockers.push_back(b);
					else
						researchHostsOf(b, unlockers);
				}
			}

			std::sort(unlockers.begin(), unlockers.end());
			unlockers.erase(std::unique(unlockers.begin(), unlockers.end()), unlockers.end());

			for (const int b : unlockers)
			{
				macro.TechUnlocks[b]++;
				macro.TechUnlockTypes[b].push_back(pType);
			}
		};

		for (auto const pType : InfantryTypeClass::Array)
			scanType(pType);

		for (auto const pType : UnitTypeClass::Array)
			scanType(pType);

		for (auto const pType : AircraftTypeClass::Array)
			scanType(pType);

		// A building a secret lab grants is no sidebar building by its tech level, and counts all the same.
		for (auto const pType : BuildingTypeClass::Array)
		{
			if (IsPlayerFacingBuilding(pType) || (pType && pHouse->HasFromSecretLab(pType)))
				scanType(pType);
		}

		// What the buildings an unlocker opens unlock in turn counts for it too, at half weight per
		// step, TechUnlockTransitiveDepth steps deep: a radar opens the tech center, which opens the
		// super units and the superweapons, so the step toward them weighs what lies behind it. Sums of
		// whole numbers scaled by 2 per step, the same whatever order the map gives.
		if constexpr (TechUnlockTransitiveDepth > 0)
		{
			constexpr int scale = 1 << TechUnlockTransitiveDepth;
			std::unordered_map<int, int> weights;

			for (auto const& [buildingIdx, count] : macro.TechUnlocks)
				weights[buildingIdx] = count * scale;

			for (int step = 0; step < TechUnlockTransitiveDepth; ++step)
			{
				std::unordered_map<int, int> next;

				for (auto const& [buildingIdx, count] : macro.TechUnlocks)
				{
					int weight = count * scale;

					for (auto const pOpened : macro.TechUnlockTypes[buildingIdx])
					{
						if (pOpened->WhatAmI() != AbstractType::BuildingType)
							continue;

						if (auto const it = weights.find(static_cast<BuildingTypeClass*>(pOpened)->ArrayIndex); it != weights.end())
							weight += it->second / 2;
					}

					next[buildingIdx] = weight;
				}

				weights = std::move(next);
			}

			for (auto& [buildingIdx, count] : macro.TechUnlocks)
				count = weights[buildingIdx] / scale;
		}

		for (auto const& [buildingIdx, count] : macro.TechUnlocks)
		{
			auto const pBld = BuildingTypeClass::Array.GetItem(buildingIdx);

			if (count > 0 && IsPlayerFacingBuilding(pBld) && pHouse->CountOwnedNow(pBld) == 0
				&& CanBuildUnderHumanRules(pHouse, pBld))
			{
				macro.HasBuildableTechUnlock = true;
				break;
			}
		}
	}

	// Progressive unit tier (every 150 frames): super units come in step by step, as the tech a
	// player can afford grows, even when the tech tree is complete from minute 0. The cap starts at
	// TechLevel 2 and rises one level every 3 / 2 / 1 game minutes (Easy / Normal / Hard), up to the
	// house's tech level (the map's limit), where it ends. It rises sooner when the house has seen an
	// enemy unit of a higher tier (seen tier + 1, fog-fair) or has lost half its peak buildings.
	void UpdateUnitTierCap(HouseClass* pHouse)
	{
		if (!pHouse)
			return;

		auto& macro = GetMacroState(pHouse);
		const int now = Unsorted::CurrentFrame;

		if (now - macro.LastUnitTierFrame < 150 && now >= macro.LastUnitTierFrame)
			return;

		macro.LastUnitTierFrame = now;

		for (auto const pTechno : TechnoClass::Array)
		{
			if (!pTechno || !pTechno->IsAlive || pTechno->InLimbo || !pTechno->Owner || pTechno->Owner == pHouse
				|| pTechno->Owner->IsNeutral() || pHouse->IsAlliedWith(pTechno->Owner)
				|| pTechno->WhatAmI() == AbstractType::Building || !IsCellVisibleToAI(pHouse, pTechno->GetCell()))
			{
				continue;
			}

			if (auto const pType = pTechno->GetTechnoType())
				macro.SeenEnemyUnitTier = std::max(macro.SeenEnemyUnitTier, std::clamp(pType->TechLevel, 0, 10));
		}

		macro.PeakOwnedBuildings = std::max(macro.PeakOwnedBuildings, pHouse->OwnedBuildings);

		const int diffIdx = static_cast<int>(pHouse->GetAIDifficultyIndex());
		const int framesPerTier = 900 * (diffIdx >= 2 ? 3 : (diffIdx == 1 ? 2 : 1));
		int cap = 2 + std::max(0, now) / framesPerTier;

		if (macro.SeenEnemyUnitTier > 0)
			cap = std::max(cap, macro.SeenEnemyUnitTier + 1);

		if (macro.PeakOwnedBuildings >= 8 && pHouse->OwnedBuildings * 2 < macro.PeakOwnedBuildings)
			cap++;

		macro.UnitTierCap = std::min(cap, std::max(0, pHouse->TechLevel));
	}

	// Whether the progressive tier lets this house build this unit now. Economy and utility units are
	// never held back (harvesters, MCVs and other deployers, engineers, unarmed transports, carryalls),
	// and a very expensive unit counts as at least tier 7 whatever its TechLevel says.
	bool IsUnitTierAllowed(HouseClass* pHouse, TechnoTypeClass* pType)
	{
		if (!pHouse || !pType)
			return false;

		auto const& macro = GetMacroState(pHouse);

		if (macro.UnitTierCap >= std::max(0, pHouse->TechLevel))
			return true;

		if (auto const pUnitType = abstract_cast<UnitTypeClass*>(pType))
		{
			if (pUnitType->Harvester || pUnitType->ResourceGatherer || pUnitType->DeploysInto)
				return true;
		}

		if (auto const pInfType = abstract_cast<InfantryTypeClass*>(pType); pInfType && pInfType->Engineer)
			return true;

		auto const pWeapon = pType->GetWeapon(0);
		const bool armed = pWeapon && pWeapon->WeaponType && pWeapon->WeaponType->Damage > 0;

		auto const pAirType = abstract_cast<AircraftTypeClass*>(pType);

		if (!armed && (pType->Passengers > 0 || (pAirType && pAirType->Carryall)))
			return true;

		const int tier = std::max(std::clamp(pType->TechLevel, 0, 10), pType->Cost >= 2000 ? 7 : 0);

		return tier <= macro.UnitTierCap;
	}

	// Production queues the bank governor may grow, in tie-break order.
	enum class BankQueue : int
	{
		Vehicle,
		Infantry,
		Aircraft,
		Naval,

		Count
	};

	// Bank governor (every 450 frames). A production queue builds one object at a time, so its
	// spending rate is fixed by the rules (BuildSpeed: minutes per 1000 credits) and the factory
	// count (each extra factory of the kind divides the build time by MultipleFactory), whatever
	// the object costs. A bank beyond the reserve is wasted strength when the queues cannot spend
	// it: the governor compares what they can spend with the measured income plus the surplus
	// spread over 9000 frames, and while they fall short it wants one more factory at a time in
	// the slowest queue until they would not. Only a queue that kept producing (85% of the AI
	// ticks since the last sample) gets one: a queue that waits for something to build (army caps,
	// no target) does not spend faster with more factories. Airfields are never added: they are
	// hangars that follow the docks the aircraft need. Only game state is read (money spent
	// and held, factory counts, factories producing, rules), so every machine computes the same
	// wants.
	void UpdateBankGovernor(HouseClass* pHouse)
	{
		if (!pHouse)
			return;

		auto& macro = GetMacroState(pHouse);
		const int now = Unsorted::CurrentFrame;
		const int money = pHouse->Available_Money();
		const int earned = pHouse->CreditsSpent + money;

		if (macro.BankIncomeFrame < 0 || now < macro.BankIncomeFrame)
		{
			macro.BankIncomeFrame = now;
			macro.BankIncomeEarned = earned;

			return;
		}

		const int elapsed = now - macro.BankIncomeFrame;

		if (elapsed < 450)
			return;

		const int sample = static_cast<int>(std::max<int64_t>(0, static_cast<int64_t>(earned - macro.BankIncomeEarned)) * 1000 / elapsed);
		macro.BankIncomeRate = macro.BankIncomeRate < 0 ? sample : (macro.BankIncomeRate + sample) / 2;
		macro.BankIncomeFrame = now;
		macro.BankIncomeEarned = earned;
		macro.BankGovernorActive = false;
		macro.BankWantedFactories.fill(0);

		std::array<bool, static_cast<size_t>(BankQueue::Count)> queueKeptBusy {};

		for (size_t q = 0; q < queueKeptBusy.size(); ++q)
			queueKeptBusy[q] = macro.BankQueueTicks[q] > 0 && macro.BankQueueBusyTicks[q] * 100 >= macro.BankQueueTicks[q] * 85;

		macro.BankQueueTicks.fill(0);
		macro.BankQueueBusyTicks.fill(0);
		macro.BankWantedYards = 0;
		macro.BankSurplus = 0;

		RulesClass* const pRules = RulesClass::Instance;

		if (!pRules || pRules->BuildSpeed <= 0.0 || pHouse->NumConYards <= 0 || macro.BankIncomeRate <= 0)
			return;

		// Credits one factory spends per 1000 frames (900 frames per game minute), and the gain
		// of each extra factory in permille.
		const int64_t baseRate = static_cast<int64_t>(1000000.0 / (pRules->BuildSpeed * 900.0));
		const int multiplePermille = static_cast<int>(pRules->MultipleFactory * 1000.0f);

		if (baseRate <= 0 || multiplePermille <= 0 || multiplePermille >= 1000)
			return;

		// In YR engine each build has 54 steps at >= 1 frame/step, so MultipleFactory gains saturate
		// instead of growing unboundedly to 1,000,000+ credits/1000f across 40 helipads.
		const int64_t maxSingleQueueRate = std::max<int64_t>(baseRate * 10, 18000);
		auto const queueRate = [baseRate, multiplePermille, maxSingleQueueRate](int factories) -> int64_t
		{
			if (factories <= 0)
				return 0;

			int64_t rate = baseRate;

			for (int i = 1; i < factories && rate < maxSingleQueueRate; ++i)
				rate = std::min(maxSingleQueueRate, rate * 1000 / multiplePermille);

			return rate;
		};

		std::array<int, static_cast<size_t>(BankQueue::Count)> counts {};
		counts[static_cast<size_t>(BankQueue::Vehicle)] = pHouse->NumWarFactories;
		counts[static_cast<size_t>(BankQueue::Infantry)] = pHouse->NumBarracks;
		counts[static_cast<size_t>(BankQueue::Aircraft)] = pHouse->NumAirpads;
		// With the sea ours the shipyards only grow for long-range siege ships (SeaControl*): more of them
		// built more warships with nothing to fight (match #12392: 2 to 9 shipyards).
		const bool shipyardsUseful = HouseNeedsNaval(pHouse) && (!macro.SeaControl || macro.SeaControlLongRangeShip);
		counts[static_cast<size_t>(BankQueue::Naval)] = shipyardsUseful ? pHouse->NumShipyards : 0;

		int64_t capacity = queueRate(pHouse->NumConYards);

		for (size_t q = 0; q < counts.size(); ++q)
		{
			// Full/idle airfields spend 0 credits and must not mask War Factory deficit; Barracks build
			// cheap infantry and cannot absorb tank-scale macro income beyond a modest ceiling.
			if (q == static_cast<size_t>(BankQueue::Aircraft) && !queueKeptBusy[q])
				continue;

			const int64_t qCap = queueRate(counts[q]);
			capacity += (q == static_cast<size_t>(BankQueue::Infantry))
				? std::min<int64_t>(qCap, baseRate * 3)
				: qCap;
		}

		// The reserve (BankReserveCredits) covers a raid on the harvesters: above it the bank is surplus
		// the queues should spend.
		const int reserve = KnobScaled(pHouse, NeuralKnob::BankReserve, BankReserveCredits);
		const int64_t surplus = static_cast<int64_t>(money) - reserve;
		const int64_t needed = macro.BankIncomeRate + std::max<int64_t>(0, surplus) * 1000 / 9000;
		macro.BankSpendCapacity = static_cast<int>(std::min<int64_t>(capacity, INT_MAX));
		macro.BankSpendNeeded = static_cast<int>(std::min<int64_t>(needed, INT_MAX));
		macro.BankSurplus = static_cast<int>(std::clamp<int64_t>(surplus, 0, INT_MAX));

		// The income alone can outrun the queues: a house below the reserve with more coming in than
		// its busy queues spend still gets the factories that keep up with it (income over capacity
		// in 11% of the samples after frame 6000, in 119 of 126 houses, with median credits 8530
		// and one war factory: nothing was added before the bank passed 15000 plus the income).
		// Not before the house has its first war factory and barracks: the opening income outruns
		// a ConYard and one barracks, and the copy would come before the war factory.
		if (needed <= capacity || (surplus <= 0 && (pHouse->NumWarFactories <= 0 || pHouse->NumBarracks <= 0)))
			return;

		auto wanted = counts;
		const int maxAdded = surplus >= 50000 ? 12 : 8;

		for (int added = 0; added < maxAdded && capacity < needed; ++added)
		{
			int best = -1;
			int bestEffectiveCount = INT_MAX;

			for (int q = 0; q < static_cast<int>(BankQueue::Count); ++q)
			{
				if (q == static_cast<int>(BankQueue::Aircraft) || counts[q] <= 0)
					continue;

				// Vehicle queue may briefly flicker idle between picks; with an offensive bank keep
				// scaling War Factories as long as we have fewer than the cap.
				const bool queueEligible = queueKeptBusy[q]
					|| (q == static_cast<int>(BankQueue::Vehicle) && surplus >= 25000 && counts[q] < 14);

				if (!queueEligible)
					continue;

				// Avoid spamming 10-15 Barracks on rich maps: cap governor Barracks additions at 5
				// and require at least ~2.5x as many War Factories as Barracks.
				if (q == static_cast<int>(BankQueue::Infantry)
					&& (wanted[q] >= 5 || macro.ArmyUnused[1] >= 4 || wanted[q] * 5 >= wanted[static_cast<int>(BankQueue::Vehicle)] * 2))
				{
					continue;
				}

				const int effectiveCount = (q == static_cast<int>(BankQueue::Infantry)) ? (wanted[q] * 2 + 2) : wanted[q];

				if (best < 0 || effectiveCount < bestEffectiveCount)
				{
					best = q;
					bestEffectiveCount = effectiveCount;
				}
			}

			if (best < 0)
				break;

			const int64_t prevRate = queueRate(wanted[best]);
			const int64_t nextRate = queueRate(wanted[best] + 1);
			capacity += std::max<int64_t>(baseRate / 4, nextRate - prevRate);
			wanted[best]++;
		}

		macro.BankGovernorActive = true;
		macro.BankWantedFactories = wanted;

		// The building queue builds those factories one at a time: while three or more are wanted,
		// one more ConYard (its own MultipleFactory gain), up to four, six from 100000 credits
		// beyond the reserve.
		int factoryDeficit = 0;

		for (int q = 0; q < static_cast<int>(BankQueue::Count); ++q)
			factoryDeficit += wanted[q] - counts[q];

		if (surplus > 0 && factoryDeficit >= 3 && pHouse->NumConYards < (surplus >= 100000 ? 6 : 4))
			macro.BankWantedYards = pHouse->NumConYards + 1;
	}

	// Credits beyond the governor's reserve that make a house play offensively: losses are bought
	// back at once, so waves leave with less advantage, forward stones go toward the enemy and an
	// enemy across the water is harassed from range and invaded with a beachhead.
	constexpr int OffensiveBankSurplus = 25000;

	// Windows of four the governor's factories keep under threat with an offensive bank: the money
	// is there, building time is not, and the last window still goes to the towers and the tech.
	constexpr int OffensiveBankThreatWindows = 3;

	bool HasOffensiveBank(HouseClass* pHouse)
	{
		return pHouse && GetMacroState(pHouse).BankSurplus >= OffensiveBankSurplus;
	}

	// Factories the bank governor still wants in this queue (0 when it is idle).
	int BankFactoryDeficit(HouseClass* pHouse, BankQueue queue, int owned)
	{
		auto const& macro = GetMacroState(pHouse);

		if (!macro.BankGovernorActive)
			return 0;

		return std::max(0, macro.BankWantedFactories[static_cast<size_t>(queue)] - owned);
	}

	int VisibleEnemyThreatNear(HouseClass* pHouse, const CellStruct& cell, int radius);
	bool IsBuildingEnterableFromZone(const BuildingClass* pBld, int zone, MovementZone movementZone = MovementZone::Normal);
	bool OrderFootToEnter(FootClass* pFoot, TechnoClass* pEnterTarget, const char* callerFile = __builtin_FILE(), int callerLine = __builtin_LINE());

	// Expert 0 (Economy & Crisis) bookkeeping and actions, every 150 frames. The peaks of static
	// refineries and harvesters are tracked for every house; EconomyRecoveryActive is set when a raid
	// cost a third of either (production then rebuilds the economy first while Expert 0 runs).
	// Any house, whatever the expert (without income it is dead anyway):
	// - Broke: no income and less than a harvester's price: sell the least useful structure, one per
	//   600 frames: a factory copy, a defense copy far from any known enemy structure, a power plant
	//   copy the power surplus can spare, any defense copy, then a lone support structure that is no
	//   factory. Never a ConYard or a refinery.
	// - Harvesters under fire: a damaged one goes home to a refinery with no enemy in sight.
	// - EconomyTrouble: the selector prior of Expert 0 (what it could fix now; 0 vetoes it).
	// While Expert 0 is in charge it also acts:
	// - Harvesters under fire go home at the first enemy seen near them, damaged or not.
	// - Blackout: with low power, high-drain structures that are neither factories nor defenses go
	//   offline (the existing micro brings them back online once the surplus is >= 150).
	// - Harvester balance: a refinery with 3+ harvesters waiting next to it sends one to the ore of a
	//   refinery of ours that has none (one per 450 frames).
	int GroundRangeOf(TechnoTypeClass* pType);

	// Emergency sale on a repair station, as a player can do (Phobos: a unit standing on a building
	// with UnitSell, default UnitRepair, is sold; Unsellable / UnitsUnsellable respected). While the
	// income has to be restored and the credits do not cover it, the least needed sellable vehicle
	// (armed, no harvester, deployer, transport or naval unit, in no plan, 300+ credits; most
	// expensive first, nearer first) drives onto our nearest such station and is sold there, one
	// at a time, until the credits reach targetMoney.
	void UpdateDepotEmergencySale(HouseClass* pHouse, bool needed, int targetMoney)
	{
		auto& macro = GetMacroState(pHouse);

		if (!needed || targetMoney == INT_MAX || pHouse->Available_Money() >= targetMoney)
		{
			macro.DepotSaleUnit = 0;
			return;
		}

		std::vector<BuildingClass*> depots;

		for (auto const pBld : pHouse->Buildings)
		{
			if (pBld && pBld->IsAlive && !pBld->InLimbo && pBld->Type && !pBld->Type->Naval
				&& BuildingTypeExt::ExtMap.Find(pBld->Type)->UnitSell.Get(pBld->Type->UnitRepair))
			{
				depots.push_back(pBld);
			}
		}

		if (depots.empty())
		{
			macro.DepotSaleUnit = 0;
			return;
		}

		auto const sellable = [pHouse, &macro](UnitClass* pUnit)
		{
			auto const pType = pUnit ? pUnit->Type : nullptr;

			if (!pType || pUnit->Owner != pHouse || !pUnit->IsAlive || pUnit->InLimbo || pType->Naval || pType->Harvester
				|| pType->ResourceGatherer || pType->DeploysInto || IsAmphibiousOrAirTransport(pType) || pType->Cost < 300
				|| pUnit->Passengers.NumPassengers > 0 || GroundRangeOf(pType) <= 0 || macro.PlanMembers.contains(pUnit->UniqueID)
				|| IsAirborneThreatTechno(pUnit))
			{
				return false;
			}

			auto const pTypeExt = TechnoTypeExt::ExtMap.Find(pType);

			return !(pTypeExt && pTypeExt->Unsellable.Get(RulesExt::Global()->UnitsUnsellable));
		};

		UnitClass* pSale = nullptr;

		for (auto const pUnit : UnitClass::Array)
		{
			if (pUnit && pUnit->UniqueID == macro.DepotSaleUnit)
			{
				pSale = sellable(pUnit) ? pUnit : nullptr;
				break;
			}
		}

		auto const nearestDepot = [&depots](UnitClass* pUnit)
		{
			BuildingClass* pBest = nullptr;
			int bestDist = INT_MAX;

			for (auto const pDepot : depots)
			{
				const int d = pUnit->DistanceFrom(pDepot);

				if (d < bestDist)
				{
					bestDist = d;
					pBest = pDepot;
				}
			}

			return pBest;
		};

		if (!pSale)
		{
			int bestScore = INT_MIN;

			for (auto const pUnit : UnitClass::Array)
			{
				if (!sellable(pUnit))
					continue;

				auto const pDepot = nearestDepot(pUnit);
				const int score = pUnit->Type->Cost - pUnit->DistanceFrom(pDepot) / Unsorted::LeptonsPerCell * 20;

				if (score > bestScore || (score == bestScore && pSale && pUnit->UniqueID < pSale->UniqueID))
				{
					bestScore = score;
					pSale = pUnit;
				}
			}

			if (!pSale)
				return;

			macro.DepotSaleUnit = pSale->UniqueID;
		}

		auto const pDepot = nearestDepot(pSale);
		auto const pCell = pSale->GetCell();

		if (pCell && std::find(depots.begin(), depots.end(), pCell->GetBuilding()) != depots.end())
		{
			pSale->Sell(-1);
			macro.DepotSaleUnit = 0;
			CountDecision(NeuralDecision::DepotEmergencySale, pHouse->ArrayIndex);
		}
		else if (pSale->CurrentMission != Mission::Enter)
		{
			OrderFootToEnter(pSale, pDepot);
		}
	}

	// TEMP diagnostic (economy hold): the name of what a hold saves for (1 harvester, 2 refinery, 3 MCV,
	// 4 broke: a harvester, or a refinery when no harvester can be built).
	const char* EconomyHoldKindName(int kind)
	{
		static constexpr const char* Names[] = { "none", "harvester", "refinery", "MCV", "broke" };

		return kind >= 0 && kind <= 4 ? Names[kind] : "?";
	}

	// TEMP diagnostic (economy hold): the house's ConYards and MCVs.
	int EconomyHoldOwnedYards(HouseClass* pHouse)
	{
		int yards = pHouse->ConYards.Count;

		for (auto const pUnit : UnitClass::Array)
		{
			if (pUnit && pUnit->Owner == pHouse && pUnit->IsAlive && pUnit->Type && pUnit->Type->DeploysInto
				&& pUnit->Type->DeploysInto->ConstructionYard)
			{
				yards++;
			}
		}

		return yards;
	}

	// Whether a factory of the house is building what the economy hold saves for (1 harvester,
	// 2 refinery, 3 MCV, 4 broke: a harvester or a refinery).
	bool EconomyHoldItemInProduction(HouseClass* pHouse, int kind)
	{
		for (auto const pFactory : FactoryClass::Array)
		{
			if (!pFactory || pFactory->Owner != pHouse || !pFactory->Object)
				continue;

			auto const pType = pFactory->Object->GetTechnoType();
			auto const pUnitType = abstract_cast<UnitTypeClass*>(pType);
			auto const pBldType = abstract_cast<BuildingTypeClass*>(pType);
			const bool harvester = pUnitType && pUnitType->Harvester && !pUnitType->DeploysInto;
			const bool refinery = pBldType && pBldType->Refinery && !pBldType->ResourceGatherer;
			const bool mcv = pUnitType && pUnitType->DeploysInto && pUnitType->DeploysInto->ConstructionYard;

			if ((kind == 1 && harvester) || (kind == 2 && refinery) || (kind == 3 && mcv) || (kind == 4 && (harvester || refinery)))
				return true;
		}

		return false;
	}

	void UpdateEconomyCrisis(HouseClass* pHouse)
	{
		if (!pHouse || pHouse->Defeated)
			return;

		auto& macro = GetMacroState(pHouse);
		const int now = Unsorted::CurrentFrame;

		if (now - macro.LastEconomyCrisisFrame < 150 && now >= macro.LastEconomyCrisisFrame)
			return;

		macro.LastEconomyCrisisFrame = now;

		std::vector<BuildingClass*> refineries;
		std::vector<UnitClass*> harvesters;
		int deployedGatherers = 0;
		int cashBuildings = 0;

		for (auto const pBld : pHouse->Buildings)
		{
			if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || pBld->CurrentMission == Mission::Selling)
				continue;

			if (pBld->Type->ProduceCashAmount > 0)
				cashBuildings++;

			// A deployed slave miner (ResourceGatherer, Yuri) gathers by itself: counted with the
			// gatherers, not the refineries, so deploying one never looks like a lost harvester.
			if (pBld->Type->ResourceGatherer)
				deployedGatherers++;
			else if (pBld->Type->Refinery || pBld->Type->ResourceDestination)
				refineries.push_back(pBld);
		}

		for (auto const pUnit : UnitClass::Array)
		{
			// Mobile slave miners (they deploy into their refinery) gather too. Not one in limbo: the
			// harvester a factory is building exists already, waiting for the credits it needs.
			if (pUnit && pUnit->Owner == pHouse && pUnit->IsAlive && !pUnit->InLimbo && pUnit->Type
				&& (pUnit->Type->Harvester || pUnit->Type->ResourceGatherer
					|| (pUnit->Type->DeploysInto && (pUnit->Type->DeploysInto->Refinery || pUnit->Type->DeploysInto->ResourceGatherer))))
			{
				harvesters.push_back(pUnit);
			}
		}

		const int refCount = static_cast<int>(refineries.size());
		const int harvCount = static_cast<int>(harvesters.size()) + deployedGatherers;
		macro.PeakRefineries = std::max(macro.PeakRefineries, refCount);
		macro.PeakHarvesters = std::max(macro.PeakHarvesters, harvCount);
		macro.EconomyRecoveryActive = (macro.PeakRefineries >= 2 && refCount * 3 < macro.PeakRefineries * 2)
			|| (macro.PeakHarvesters >= 3 && harvCount * 3 < macro.PeakHarvesters * 2);

		auto const pExt = HouseExt::Fetch(pHouse);

		if (!pExt)
			return;

		const bool expertInCharge = pExt->NeuralAI_ActiveExpert == 0;

		// Harvesters under fire: an armed enemy in our sight within 7 cells. A damaged one (any one
		// while Expert 0 is in charge) goes home to the nearest refinery it can reach with no enemy in
		// sight around it, so the load is not lost and the guards there take over. One order per
		// harvester per 600 frames. Chrono miners are counted but never ordered (an order makes
		// them loop-teleport); slave miners deploy where they stop.
		int underFire = 0;
		{
			std::unordered_map<DWORD, int> keptRetreats;

			for (auto const pHarv : harvesters)
			{
				if (!pHarv->Type->Harvester || pHarv->Type->DeploysInto || pHarv->IsInAir())
					continue;

				const CellStruct hc = pHarv->GetMapCoords();

				if (VisibleEnemyThreatNear(pHouse, hc, 7) <= 0)
					continue;

				underFire++;

				if (pHarv->Type->Teleporter)
					continue;

				auto const lastIt = macro.HarvesterRetreatFrames.find(pHarv->UniqueID);
				const bool recentOrder = lastIt != macro.HarvesterRetreatFrames.end() && now - lastIt->second < 600;

				if (recentOrder)
					keptRetreats.emplace(pHarv->UniqueID, lastIt->second);

				if (recentOrder || (!expertInCharge && pHarv->GetHealthPercentage() >= 0.9)
					|| pHarv->CurrentMission == Mission::Enter || pHarv->CurrentMission == Mission::Unload
					|| pHarv->QueuedMission == Mission::Enter || pHarv->HasAnyLink())
				{
					continue;
				}

				const int harvZone = ObjectZone(pHarv, pHarv->Type->MovementZone);
				BuildingClass* pHome = nullptr;
				BuildingClass* pNearestHome = nullptr;
				// Distance plus the enemy route heat the straight way home crosses (40 heat = 1 cell).
				int bestCost = INT_MAX;
				int nearestDist = INT_MAX;

				for (auto const pRef : refineries)
				{
					if (!pRef->Type->Refinery || !IsBuildingEnterableFromZone(pRef, harvZone))
						continue;

					const int dist = static_cast<int>(pRef->GetMapCoords().DistanceFrom(hc));

					if (dist < 6 || dist > 60 || (dist >= bestCost && dist >= nearestDist)
						|| VisibleEnemyThreatNear(pHouse, pRef->GetMapCoords(), 8) > 0)
					{
						continue;
					}

					if (dist < nearestDist)
					{
						nearestDist = dist;
						pNearestHome = pRef;
					}

					const int cost = dist + RouteHeatAlong(pHouse, hc, pRef->GetMapCoords()) / 40;

					if (cost < bestCost)
					{
						bestCost = cost;
						pHome = pRef;
					}
				}

				if (!pHome)
					continue;

				if (pHome != pNearestHome)
					CountDecision(NeuralDecision::RouteHarvesterDetour, pHouse->ArrayIndex);

				OrderFootToEnter(pHarv, pHome);
				keptRetreats[pHarv->UniqueID] = now;
				CountDecision(NeuralDecision::HarvesterRetreat, pHouse->ArrayIndex);
			}

			macro.HarvesterRetreatFrames = std::move(keptRetreats);
		}

		macro.HarvestersUnderFire = underFire;

		// Refineries no harvester serves while another has 3+ waiting next to it (the balance below
		// has work), and storage nearly full while it limits our income.
		BuildingClass* pCrowded = nullptr;
		BuildingClass* pIdle = nullptr;
		int starvedRefineries = 0;

		if (refCount >= 2)
		{
			int crowdedQueue = 2;

			for (auto const pRef : refineries)
			{
				int queuedNear = 0;
				bool anyAssigned = false;

				for (auto const pHarv : harvesters)
				{
					const int dist = pHarv->DistanceFrom(pRef);

					if (dist <= 6 * 256)
						queuedNear++;

					if (dist <= 14 * 256)
						anyAssigned = true;
				}

				if (queuedNear > crowdedQueue)
				{
					crowdedQueue = queuedNear;
					pCrowded = pRef;
				}

				if (!anyAssigned)
				{
					starvedRefineries++;

					if (!pIdle)
						pIdle = pRef;
				}
			}
		}

		macro.StarvedRefineries = pCrowded ? starvedRefineries : 0;

		// Storage only limits income where a refinery keeps the harvest (Refinery.UseStorage, the
		// same rule a human player has): 85% full means the next unloads will be lost.
		bool storageLimited = false;

		for (auto const pBld : pHouse->Buildings)
		{
			if (pBld->IsOnMap && !pBld->InLimbo && BuildingTypeExt::Fetch(pBld->Type)->Refinery_UseStorage)
			{
				storageLimited = true;
				break;
			}
		}

		bool nearlyFull = storageLimited && pHouse->TotalStorage > 0
			&& pHouse->OwnedTiberium.GetTotalAmount() >= static_cast<float>(pHouse->TotalStorage) * 0.85f;

		// Only trouble Expert 0 can fix: a silo we can build now (a silo may need a refinery type
		// the storage option disables, so a full house can have none).
		if (nearlyFull)
		{
			nearlyFull = std::any_of(BuildingTypeClass::Array.begin(), BuildingTypeClass::Array.end(), [pHouse](BuildingTypeClass* pType)
				{
					return pType && pType->Storage > 0 && !pType->Refinery && !pType->ResourceGatherer && !pType->ResourceDestination
						&& CanBuildUnderHumanRules(pHouse, pType);
				});
		}

		macro.StorageNearlyFull = nearlyFull;

		if (pHouse->HasLowPower())
		{
			if (macro.LowPowerSinceFrame < 0 || macro.LowPowerSinceFrame > now)
				macro.LowPowerSinceFrame = now;
		}
		else
		{
			macro.LowPowerSinceFrame = -1;
		}

		// Blackout.
		if (expertInCharge && pHouse->HasLowPower())
		{
			for (auto const pBld : pHouse->Buildings)
			{
				if (pBld && pBld->IsAlive && !pBld->InLimbo && pBld->Type && pBld->Type->TogglePower && pBld->StuffEnabled
					&& !pBld->IsIronCurtained() && !pBld->Type->IsBaseDefense && pBld->Type->Factory == AbstractType::None
					&& !pBld->Type->ConstructionYard && !pBld->Type->Refinery && pBld->Type->PowerDrain >= 100)
				{
					pBld->GoOffline();
				}
			}
		}

		// Broke.
		int cheapestHarvester = INT_MAX;

		for (auto const pType : UnitTypeClass::Array)
		{
			if (pType && (pType->Harvester || pType->ResourceGatherer)
				&& (!pType->DeploysInto || pType->DeploysInto->Refinery || pType->DeploysInto->ResourceGatherer)
				&& CanBuildUnderHumanRules(pHouse, pType))
				cheapestHarvester = std::min(cheapestHarvester, pType->GetActualCost(pHouse));
		}

		const bool harvesterBuildable = cheapestHarvester != INT_MAX;

		// Without a refinery no harvester can be built: the cheapest refinery (with its free
		// harvester) is then what the credits are kept for.
		if (!harvesterBuildable && refCount == 0)
		{
			for (auto const pType : BuildingTypeClass::Array)
			{
				if (pType && (pType->Refinery || pType->ResourceGatherer) && CanBuildUnderHumanRules(pHouse, pType))
					cheapestHarvester = std::min(cheapestHarvester, pType->GetActualCost(pHouse));
			}
		}

		// No income: nothing gathers (harvesters, slave miners deployed or not).
		const bool noIncome = harvCount == 0;

		// Broke hold: while nothing gathers, no cash building pays and a harvester (or, with no
		// refinery left, a refinery) can be built, every production that does not restore income stops
		// spending, so the last credits and what a broke sale returns go to that one item. A refinery
		// waits while a harvester can be built (it costs more for the same income), a power plant
		// goes on under low power. The vehicle in the war factory is cancelled (refunded; the harvester
		// needs that queue), the others are put on hold and resumed once something gathers.
		const bool holdForHarvester = noIncome && cashBuildings == 0 && cheapestHarvester != INT_MAX;
		macro.BrokeHoldActive = holdForHarvester;

		// Dry economy: we own gatherers and refineries, yet no unload has paid for 3600 frames (never
		// one after frame 9000) while we hold less than 1500 credits: the fields within reach are
		// gone (match #6526, Siberian Wastes, minute 129: three houses at $2-$24 with 5-8
		// harvesters each and no ore left on the map). No more harvesters or refineries then, and
		// every 300 frames one building that earns nothing more is sold for an army (SellForDryEconomy).
		const int lastHarvest = macro.LastHarvestIncomeFrame;
		const int money = pHouse->Available_Money();
		// The fields themselves must be gone too: half or more of our refineries have fewer than 6
		// ore cells around them (Production.inl depletion check), so harvesters chased off by an
		// attack for a while never trigger it.
		const bool fieldsDepleted = macro.RefineriesChecked > 0 && macro.RefineriesDepleted * 2 >= macro.RefineriesChecked;
		macro.DryEconomyActive = harvCount > 0 && refCount > 0 && cashBuildings == 0 && money < 1500 && now > 9000
			&& fieldsDepleted && (lastHarvest < 0 || now - lastHarvest > 3600);

		if (macro.DryEconomyActive && now - macro.LastDrySaleFrame >= 300)
		{
			if (SellForDryEconomy(pHouse))
				macro.LastDrySaleFrame = now;
		}

		// Emergency money from units sold on a repair station: for the item that restores income,
		// or for an MCV when no ConYard and no MCV is left.
		{
			bool hasMcv = false;
			int mcvCost = INT_MAX;

			for (auto const pUnit : UnitClass::Array)
			{
				if (pUnit && pUnit->Owner == pHouse && pUnit->IsAlive && pUnit->Type && pUnit->Type->DeploysInto
					&& pUnit->Type->DeploysInto->ConstructionYard)
				{
					hasMcv = true;
					break;
				}
			}

			if (pHouse->ConYards.Count == 0 && !hasMcv)
			{
				for (auto const pType : UnitTypeClass::Array)
				{
					if (pType && pType->DeploysInto && pType->DeploysInto->ConstructionYard && CanBuildUnderHumanRules(pHouse, pType))
						mcvCost = std::min(mcvCost, pType->GetActualCost(pHouse));
				}
			}

			const bool needMcv = mcvCost != INT_MAX;
			const bool savingForExpansion = !holdForHarvester && !needMcv && macro.ExpansionSaveTarget > 0;
			UpdateDepotEmergencySale(pHouse, holdForHarvester || needMcv || savingForExpansion,
				needMcv ? mcvCost : (savingForExpansion ? macro.ExpansionSaveTarget : cheapestHarvester));
		}

		// Economy hold: an economic investment the production wants and cannot pay yet, in this
		// order: a harvester (fewer than refineries), a refinery for a newly reached field, the expansion
		// MCV when our fields ran dry. Until the credits reach it the other production waits
		// (suspended, never cancelled), except harvesters, refineries, MCVs, transports, income,
		// power under low power, and nothing waits while our base is under attack. The item is the pick
		// of its queue as soon as it is wanted (the production pick), so it is paid as the credits come
		// in. A hold whose item is in no factory after EconomyHoldStartFrames, or that bought nothing
		// for 3600 frames, rests 1800 (the investment may be blocked elsewhere).
		// Without it the trickle of income went to the army and the investment never came.
		const bool baseUnderAttack = pHouse->LATime > 0 && now - pHouse->LATime < 1350;
		const int economyTarget = macro.HarvesterSaveTarget > 0 ? macro.HarvesterSaveTarget
			: (macro.RefinerySaveTarget > 0 ? macro.RefinerySaveTarget : macro.ExpansionSaveTarget);
		bool holdForEconomy = !holdForHarvester && !baseUnderAttack && economyTarget > 0
			&& pHouse->Available_Money() < economyTarget && now >= macro.EconomyHoldPauseUntil;
		// Saving for the island MCV on a slow trickle of income takes longer than 3600 frames, and the
		// rest after it gave the credits back to the army before the MCV was ever paid.
		const bool islandHold = macro.IslandExpansionUrgent && economyTarget == macro.ExpansionSaveTarget;

		// Island expansion (UpdateIslandOreOutlook) and the fields we hold nearly gone: every 450
		// frames one building that earns nothing more is sold toward the island MCV.
		// SellForDryEconomy keeps ConYards, naval buildings, defenses and the last of each type.
		if (islandHold && macro.ExpansionSaveTarget > 0 && pHouse->Available_Money() < macro.ExpansionSaveTarget
			&& !macro.DryEconomyActive && now - macro.LastIslandSaleFrame >= 450
			&& (macro.IslandHomeOre < 3000 || (macro.IslandOreRunway >= 0 && macro.IslandOreRunway < 2700)))
		{
			const int moneyBefore = pHouse->Available_Money();
			macro.LastIslandSaleFrame = now;

			if (SellForDryEconomy(pHouse))
			{
				Debug::Log("[NeuralAI] House %d IslandExpansion: home ore %d, %d of %d credits for the MCV, that sale goes to it, frame %d.\n",
					pHouse->ArrayIndex, macro.IslandHomeOre, moneyBefore, macro.ExpansionSaveTarget, now);
			}
		}

		bool holdRested = false;

		if (!holdForEconomy)
		{
			macro.EconomyHoldSince = -1;
		}
		else if (macro.EconomyHoldSince < 0 || macro.EconomyHoldSince > now)
		{
			macro.EconomyHoldSince = now;
		}
		else if (now - macro.EconomyHoldSince > (islandHold ? 9000 : 3600)
			|| (!islandHold && now - macro.EconomyHoldSince > EconomyHoldStartFrames
				&& !EconomyHoldItemInProduction(pHouse, macro.HarvesterSaveTarget > 0 ? 1 : (macro.RefinerySaveTarget > 0 ? 2 : 3))))
		{
			macro.EconomyHoldPauseUntil = now + 1800;
			macro.EconomyHoldSince = -1;
			holdForEconomy = false;
			holdRested = true;
		}

		// TEMP diagnostic (economy hold, 2026-11-20, matches #11905 and #11911: a war factory pick
		// cancelled hundreds of times while the awaited item never started): when a hold ends, what it
		// saved for, how long it lasted, why it ended, what it cancelled, and how much of that kind the
		// house owns now against when it began. A hold that ended with the credits at the price is looked
		// at again 1800 frames later. The status lines while a hold lasts come from the production pick.
		{
			const int holdKind = holdForHarvester ? 4
				: (!holdForEconomy ? 0 : (macro.HarvesterSaveTarget > 0 ? 1 : (macro.RefinerySaveTarget > 0 ? 2 : 3)));
			auto const kindAssets = [pHouse, harvCount, refCount](int kind)
			{
				return (kind == 1 || kind == 4) ? harvCount : (kind == 2 ? refCount : EconomyHoldOwnedYards(pHouse));
			};

			if (macro.EconomyHoldPaidKind != 0 && (now - macro.EconomyHoldPaidFrame >= 1800 || now < macro.EconomyHoldPaidFrame))
			{
				Debug::Log("[NeuralAI] House %d economy hold DIAG paid check: %s, owned %d when paid and %d now, in production %d, "
					"credits %d, frame %d.\n", pHouse->ArrayIndex, EconomyHoldKindName(macro.EconomyHoldPaidKind), macro.EconomyHoldPaidAssets,
					kindAssets(macro.EconomyHoldPaidKind), EconomyHoldItemInProduction(pHouse, macro.EconomyHoldPaidKind) ? 1 : 0, money, now);
				macro.EconomyHoldPaidKind = 0;
			}

			if (holdKind != macro.EconomyHoldKind)
			{
				if (macro.EconomyHoldKind != 0)
				{
					const int oldKind = macro.EconomyHoldKind;
					const int oldTarget = oldKind == 1 ? macro.HarvesterSaveTarget
						: (oldKind == 2 ? macro.RefinerySaveTarget : (oldKind == 3 ? macro.ExpansionSaveTarget : 0));
					const bool paid = oldKind != 4 && holdKind == 0 && !holdRested && !baseUnderAttack && oldTarget > 0 && money >= oldTarget;
					const char* why = holdRested ? "rested after its time"
						: (oldKind == 4 ? "something gathers again"
							: (holdKind == 4 ? "the broke hold took over"
								: (baseUnderAttack ? "base under attack"
									: (oldTarget <= 0 ? "the target is gone" : (paid ? "the credits reached the price" : "another target")))));

					Debug::Log("[NeuralAI] House %d economy hold DIAG end: %s after %d frames, %s, %d cancels, owned %d then %d now, "
						"in production %d, credits %d, frame %d.\n", pHouse->ArrayIndex, EconomyHoldKindName(oldKind), now - macro.EconomyHoldStartFrame,
						why, macro.EconomyHoldCancels, macro.EconomyHoldStartAssets, kindAssets(oldKind),
						EconomyHoldItemInProduction(pHouse, oldKind) ? 1 : 0, money, now);

					if (paid)
					{
						macro.EconomyHoldPaidKind = oldKind;
						macro.EconomyHoldPaidFrame = now;
						macro.EconomyHoldPaidAssets = kindAssets(oldKind);
					}
				}

				macro.EconomyHoldKind = holdKind;
				macro.EconomyHoldStartFrame = holdKind != 0 ? now : -1;
				macro.EconomyHoldStartAssets = holdKind != 0 ? kindAssets(holdKind) : 0;
				macro.EconomyHoldCancels = 0;
				macro.EconomyHoldLineCancels = 0;
			}
		}

		// Recovery sale (user): saving for the harvester or the refinery that restores the income,
		// short of its price and with nothing coming in, a surplus factory is sold (see
		// EconomyRecoverySaleFrames). The dry economy and the island expansion have their own sales.
		{
			const bool savesForIncome = holdForHarvester
				|| (holdForEconomy && !islandHold && (macro.HarvesterSaveTarget > 0 || macro.RefinerySaveTarget > 0));
			const int recoveryTarget = holdForHarvester ? cheapestHarvester : economyTarget;
			const bool nothingComesIn = noIncome || (macro.EconomyRecoveryActive
				&& (lastHarvest < 0 ? now > 9000 : now - lastHarvest > EconomyRecoverySaleQuietFrames));

			if (savesForIncome && nothingComesIn && !macro.DryEconomyActive && pHouse->Available_Money() < recoveryTarget
				&& (now - macro.LastRecoverySaleFrame >= EconomyRecoverySaleFrames || now < macro.LastRecoverySaleFrame)
				&& SellSurplusFactory(pHouse, GetNewestOffensiveStoneCell(pHouse), EconomyRecoveryKeepFactories, true,
					macro.OffensiveStones))
			{
				macro.LastRecoverySaleFrame = now;
			}
		}

		const bool holdForExpansion = holdForEconomy;
		const bool holdProduction = holdForHarvester || holdForEconomy;

		// No repairs while broke: wrench repairs stop, units on a repair station (service depot,
		// shipyard) step off it.
		if (holdForHarvester)
		{
			for (auto const pBld : pHouse->Buildings)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type)
					continue;

				if (pBld->IsBeingRepaired)
					pBld->SetRepairState(0);

				if (!pBld->Type->UnitRepair)
					continue;

				const CellStruct exitCell = pBld->GetMapCoords() + CellStruct { static_cast<short>(pBld->Type->GetFoundationWidth() + 2), 0 };

				for (int i = 0; pBld->RadioLinks.IsAllocated && i < pBld->RadioLinks.Capacity; ++i)
				{
					auto const pDocked = abstract_cast<FootClass*>(pBld->GetNthLink(i));

					if (!pDocked || !pDocked->IsAlive || pDocked->Owner != pHouse || pDocked->GetHealthPercentage() >= 1.0
						|| pDocked->UniqueID == macro.DepotSaleUnit)
					{
						continue;
					}

					if (auto const pExitCell = MapClass::Instance.TryGetCellAt(exitCell))
					{
						pDocked->SetDestination(pExitCell, true);
						pDocked->QueueMission(Mission::Move, false);
						NoteOrderCaller(pDocked, "move");
					}
				}
			}
		}

		// The queue the item we save for is built in (a harvester or an MCV: the war factory, a
		// refinery: the ConYard). What stands in it is cancelled (refunded) so the item can start; the
		// other productions wait on hold. A production held in that queue blocked it for good once the
		// engine stopped abandoning held productions (2026-11-17: bases stuck at a ConYard and one
		// power plant, the refinery picked for the whole match).
		const AbstractType awaitedQueue = holdForHarvester
			? (harvesterBuildable ? AbstractType::UnitType : AbstractType::BuildingType)
			: (macro.RefinerySaveTarget > 0 && macro.HarvesterSaveTarget <= 0 ? AbstractType::BuildingType : AbstractType::UnitType);

		for (auto const pFactory : FactoryClass::Array)
		{
			if (!pFactory || pFactory->Owner != pHouse || !pFactory->Object)
				continue;

			auto const pObject = pFactory->Object;
			auto const pType = pObject->GetTechnoType();
			const DWORD objectId = pObject->UniqueID;
			auto const held = std::find(macro.BrokeHeldObjects.begin(), macro.BrokeHeldObjects.end(), objectId);

			// Without a hold every production paused with the manual flag goes on: only the hold pauses
			// them so, and the engine resumes none of them (Update_Factories skips IsManual, Factory_AI
			// leaves them to us). Unsuspend(true) would pause it again at once like a player's click
			// (0x4C9EA0); the engine starts the computer's productions with false (0x4503C5). Also one
			// held before the list was lost (2026-11-17: the designated factory kept a half built
			// vehicle the whole match, the pick behind it never came out and the credits piled up).
			if (!holdProduction)
			{
				if (pFactory->IsSuspended && pFactory->IsManual && !pFactory->IsDone())
					pFactory->Unsuspend(false);

				continue;
			}

			// One held before in the queue we now save for gives it up too.
			if (pType && held != macro.BrokeHeldObjects.end() && pFactory->IsSuspended && pType->WhatAmI() == awaitedQueue
				&& !(abstract_cast<UnitTypeClass*>(pType) && static_cast<UnitTypeClass*>(pType)->Naval))
			{
				Debug::Log("[NeuralAI] House %d hold: cancelling %s, held in the queue of what we save for.\n", pHouse->ArrayIndex, pType->ID);
				macro.EconomyHoldCancels++;
				macro.EconomyHoldLineCancels++;
				macro.BrokeHeldObjects.erase(held);
				NoteBuildingCancel(pHouse->ArrayIndex, abstract_cast<BuildingTypeClass*>(pType));
				pFactory->AbandonProduction();
				continue;
			}

			if (!pType || pFactory->IsSuspended || pFactory->IsDone() || held != macro.BrokeHeldObjects.end())
				continue;

			auto const pUnitType = abstract_cast<UnitTypeClass*>(pType);
			auto const pBldType = abstract_cast<BuildingTypeClass*>(pType);
			auto const pInfType = abstract_cast<InfantryTypeClass*>(pType);
			const bool restoresIncome = (pUnitType
					&& (pUnitType->Harvester || pUnitType->ResourceGatherer
						|| (pUnitType->DeploysInto
							&& (pUnitType->DeploysInto->Refinery || pUnitType->DeploysInto->ResourceGatherer
								|| (pUnitType->DeploysInto->ConstructionYard && pHouse->ConYards.Count == 0)))))
				|| (pBldType && (((pBldType->Refinery || pBldType->ResourceGatherer) && !harvesterBuildable)
					|| pBldType->ProduceCashAmount > 0
					|| (pBldType->PowerBonus > pBldType->PowerDrain && pHouse->HasLowPower())))
				|| (pInfType && pInfType->Engineer)
				|| (holdForExpansion && pUnitType
					&& (IsAmphibiousOrAirTransport(pUnitType) || (pUnitType->DeploysInto && pUnitType->DeploysInto->ConstructionYard)))
				// The island MCV and its ride come out of the first war factory and shipyard, and on any map
				// saving for a 3rd+ refinery never cancels the house's very first war factory (Match #18155).
				|| (holdForExpansion && macro.IslandExpansionUrgent && pBldType
					&& ((pBldType->Factory == AbstractType::UnitType && (pBldType->Naval ? pHouse->NumShipyards == 0 : pHouse->NumWarFactories == 0))
						|| std::find(macro.IslandMcvPrerequisites.begin(), macro.IslandMcvPrerequisites.end(), pBldType->ArrayIndex)
							!= macro.IslandMcvPrerequisites.end()))
				|| (holdForEconomy && !holdForHarvester && refCount >= 2 && pBldType
					&& pBldType->Factory == AbstractType::UnitType && !pBldType->Naval && pHouse->NumWarFactories == 0)
				|| (holdForEconomy && pBldType && (pBldType->Refinery || pBldType->ResourceGatherer));

			if (restoresIncome)
				continue;

			// The building the yard picked on purpose while we save for a refinery (HoldKeptBuildingIdx,
			// set by the structure pick): neither cancelled nor held. It is built, paid as it goes with the
			// other queues on hold, and the refinery follows it.
			if (holdForEconomy && pBldType && macro.RefinerySaveTarget > 0 && macro.HarvesterSaveTarget <= 0
				&& pBldType->ArrayIndex == macro.HoldKeptBuildingIdx)
			{
				continue;
			}

			if (pType->WhatAmI() == awaitedQueue && !(pUnitType && pUnitType->Naval))
			{
				Debug::Log("[NeuralAI] House %d %s: cancelling %s, it holds the queue of what we save for.\n", pHouse->ArrayIndex,
					holdForHarvester ? "broke" : "economy hold", pType->ID);
				macro.EconomyHoldCancels++;
				macro.EconomyHoldLineCancels++;
				NoteBuildingCancel(pHouse->ArrayIndex, pBldType);
				pFactory->AbandonProduction();
			}
			else
			{
				pFactory->Suspend(true);
				macro.BrokeHeldObjects.push_back(objectId);
			}
		}

		if (!holdProduction)
			macro.BrokeHeldObjects.clear();

		if (noIncome && cheapestHarvester != INT_MAX && pHouse->Available_Money() < cheapestHarvester
			&& now - macro.LastBrokeSaleFrame >= 600)
		{
			std::map<int, int> typeCounts;

			for (auto const pBld : pHouse->Buildings)
			{
				if (pBld && pBld->IsAlive && !pBld->InLimbo && pBld->Type && pBld->CurrentMission != Mission::Selling)
					typeCounts[pBld->Type->ArrayIndex]++;
			}

			std::vector<CellStruct> enemyCells;

			for (auto const pEB : BuildingClass::Array)
			{
				if (pEB && pEB->IsAlive && !pEB->InLimbo && pEB->Owner && pEB->Owner != pHouse && !pEB->Owner->IsNeutral()
					&& !pHouse->IsAlliedWith(pEB->Owner) && IsEnemyBuildingKnown(pHouse, pEB))
				{
					enemyCells.push_back(pEB->GetMapCoords());
				}
			}

			BuildingClass* pSell = nullptr;
			int bestTier = INT_MAX;

			for (auto const pBld : pHouse->Buildings)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || pBld->CurrentMission == Mission::Selling
					|| pBld->Type->ConstructionYard || pBld->Type->Refinery || pBld->Type->ResourceDestination
					|| pBld->Type->Unsellable || pBld->Type->InvisibleInGame || pBld->Type->Naval)
				{
					// Never a naval building: on an island map the yard is the only way off the
					// island for an MCV or an army (user: selling it is a death sentence).
					continue;
				}

				const CellStruct bc = pBld->GetMapCoords();
				const bool hasCopy = typeCounts[pBld->Type->ArrayIndex] >= 2;
				const int netPower = pBld->Type->PowerBonus - pBld->Type->PowerDrain;
				int tier = INT_MAX;

				if (netPower > 0)
				{
					if (hasCopy && pHouse->PowerOutput - pHouse->PowerDrain >= netPower)
						tier = 2;
				}
				else if (hasCopy && pBld->Type->Factory != AbstractType::None)
				{
					tier = 0;
				}
				else if (hasCopy && pBld->Type->IsBaseDefense)
				{
					tier = std::none_of(enemyCells.begin(), enemyCells.end(), [&bc](const CellStruct& e) { return bc.DistanceFrom(e) <= 30.0; })
						? 1 : 3;
				}
				else if (pBld->Type->Factory == AbstractType::None && !pBld->Type->IsBaseDefense)
				{
					tier = 4;
				}

				if (tier < bestTier)
				{
					bestTier = tier;
					pSell = pBld;
				}
			}

			if (pSell)
			{
				macro.LastBrokeSaleFrame = now;
				Debug::Log("[NeuralAI] House %d broke (no income, %d credits): selling %s at (%d,%d) for a harvester.\n",
					pHouse->ArrayIndex, pHouse->Available_Money(), pSell->Type->ID, pSell->GetMapCoords().X, pSell->GetMapCoords().Y);
				pSell->Sell(1);
			}
		}

		// Selector prior of Expert 0: the economy trouble it can act on now. Nothing gathering (with a
		// harvester or a refinery buildable), harvesters with no refinery, a raid that cost a third of
		// the economy, low power that lasted 300 frames (worse the bigger the deficit), harvesters
		// under fire, a refinery no harvester serves while another is crowded, storage nearly full.
		// To that it adds the work the economy always has (EconomyWork*): what the fields we hold still
		// lack, and plain poverty. Expert 0 is never vetoed.
		{
			int trouble = 0;
			// Only harvesters that unload at a refinery need one (a slave miner is its own refinery).
			const bool dockingHarvesterOwned = std::any_of(harvesters.begin(), harvesters.end(),
				[](UnitClass* pHarv) { return pHarv->Type->Harvester && !pHarv->Type->DeploysInto; });

			if (noIncome && cheapestHarvester != INT_MAX)
				trouble += 900;
			else if (refCount == 0 && dockingHarvesterOwned)
				trouble += 600;

			if (macro.EconomyRecoveryActive)
				trouble += 450;

			if (macro.LowPowerSinceFrame >= 0 && now - macro.LowPowerSinceFrame >= 300)
				trouble += 250 + std::clamp((pHouse->PowerDrain - pHouse->PowerOutput) * 2, 0, 250);

			trouble += 150 * std::min(2, underFire);

			if (macro.StarvedRefineries > 0)
				trouble += 200;

			if (macro.StorageNearlyFull)
				trouble += 350;

			// A falling income (IncomeFalling): Expert 0 takes charge before the credits run out.
			if (macro.IncomeFalling)
				trouble += 400;

			const int missingRefineries = std::max(0, macro.HeldRefineryRoom - refCount);
			const int missingHarvesters = std::max(0, 2 * refCount - static_cast<int>(harvesters.size()));
			int work = std::min(EconomyWorkMost, missingRefineries * EconomyWorkPerRefinery + missingHarvesters * EconomyWorkPerHarvester);

			if (macro.BankIncomeRate >= 0 && macro.BankIncomeRate < macro.BankSpendCapacity
				&& pHouse->Available_Money() < KnobScaled(pHouse, NeuralKnob::ArmyFirstShort, ArmyFirstShortCredits))
				work += EconomyPoorBonus;

			macro.EconomyTrouble = std::min(EconomyPriorMost, trouble + work);
		}

		// Harvester balance, whoever is in charge: the economy is always looked after.
		if (refCount >= 2 && now - macro.LastHarvesterBalanceFrame >= 450)
		{
			if (pCrowded && pIdle && pCrowded != pIdle)
			{
				CellClass* pOre = FindFreeOreFieldCell(pHouse, pIdle->GetMapCoords(),
					MapClass::Instance.GetMovementZoneType(pIdle->GetMapCoords(), MovementZone::Normal, false), 0, true);

				if (pOre && pOre->MapCoords.DistanceFrom(pIdle->GetMapCoords()) <= 16.0)
				{
					for (auto const pHarv : harvesters)
					{
						// Chrono miners loop-teleport on a destination, slave miners deploy where they stop. A
						// harvester of a transport operation (a shuttle's) takes orders from it alone.
						if (pHarv->DistanceFrom(pCrowded) <= 6 * 256 && !pHarv->InLimbo && pHarv->CurrentMission != Mission::Enter
							&& pHarv->CurrentMission != Mission::Unload && pHarv->Type->Harvester && !pHarv->Type->Teleporter
							&& !pHarv->Type->DeploysInto && !IsInTransportOp(pHouse, pHarv->UniqueID))
						{
							macro.LastHarvesterBalanceFrame = now;
							pHarv->SetDestination(pOre, true);
							pHarv->QueueMission(Mission::Harvest, false);
							CountDecision(NeuralDecision::HarvesterRebalance, pHouse->ArrayIndex);
							break;
						}
					}
				}
			}
		}
	}

	// FindSpatialTetrisBuildCell costs 20-55 ms in a late game. Questions that only need a rough
	// answer (is there room for it, where would it go: deploy stands, a fleeing MCV, the shipyard
	// check) share one answer per house and building type for 240 frames; real placement always
	// searches. Lookups only, keyed by house and type index, tied to NeuralMatchSerial.
	CellStruct CachedTetrisBuildCell(HouseClass* pHouse, BuildingTypeClass* pType)
	{
		if (!pHouse || !pType)
			return CellStruct::Empty;

		struct Entry
		{
			int MatchSerial;
			int Frame;
			CellStruct Cell;
		};

		static std::unordered_map<int, Entry> cache;
		const int key = pHouse->ArrayIndex * 8192 + pType->ArrayIndex;
		const int now = Unsorted::CurrentFrame;

		if (auto const it = cache.find(key); it != cache.end() && it->second.MatchSerial == NeuralMatchSerial
			&& now >= it->second.Frame && now - it->second.Frame < 240)
		{
			return it->second.Cell;
		}

		const CellStruct cell = NeuralAI::FindSpatialTetrisBuildCell(pHouse, pType);
		cache[key] = Entry { NeuralMatchSerial, now, cell };
		return cell;
	}

	// Expert 3 (FFA opportunism), every 450 frames, only with two or more living enemies and Expert 3
	// in charge: a priority bonus per enemy house for the main enemy choice (Micro), from what this
	// house has seen only (fog-fair):
	// - up to +600 (40 per unit) to an enemy caught fighting someone else (its visible units next to a
	//   third house's known structures, or a third house's visible units next to its known structures):
	//   hit it while busy.
	// - +500 to an enemy whose visible units are inside our base (12 cells of our buildings): never
	//   two fronts, answer the one at the door first.
	// - up to +400 to the weakest by known structures, +150 to the nearest known base.
	// - the visible threat of an enemy not at our door counts 40%: let the others wear the big one down.
	void UpdateFfaTargets(HouseClass* pHouse)
	{
		if (!pHouse)
			return;

		auto& macro = GetMacroState(pHouse);
		const int now = Unsorted::CurrentFrame;

		if (now - macro.LastFfaTargetFrame < 450 && now >= macro.LastFfaTargetFrame)
			return;

		macro.LastFfaTargetFrame = now;
		macro.FfaEnemyBonus.fill(0);
		macro.FfaThreatScale.fill(100);

		auto const pExt = HouseExt::Fetch(pHouse);

		if (!pExt || pExt->NeuralAI_ActiveExpert != 3)
			return;

		std::vector<HouseClass*> enemies;

		for (auto const pOther : HouseClass::Array)
		{
			if (pOther && pOther != pHouse && !pHouse->IsAlliedWith(pOther) && !pOther->IsNeutral() && !NeuralAI::IsSpectatorHouse(pOther)
				&& !pOther->Defeated && pOther->ArrayIndex >= 0 && pOther->ArrayIndex < 8)
			{
				enemies.push_back(pOther);
			}
		}

		if (enemies.size() < 2)
			return;

		// Known structures per house (enemies and third parties alike) and our own building cells.
		std::map<int, std::vector<CellStruct>> knownStructures;
		std::vector<CellStruct> ownCells;

		for (auto const pBld : BuildingClass::Array)
		{
			if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Owner || !pBld->Type || pBld->Type->InvisibleInGame)
				continue;

			if (pBld->Owner == pHouse)
				ownCells.push_back(pBld->GetMapCoords());
			else if (!pBld->Owner->IsNeutral() && IsEnemyBuildingKnown(pHouse, pBld))
				knownStructures[pBld->Owner->ArrayIndex].push_back(pBld->GetMapCoords());
		}

		auto isNear = [](const std::vector<CellStruct>& cells, const CellStruct& c, int range)
		{
			return std::any_of(cells.begin(), cells.end(),
				[&](const CellStruct& o) { return std::max(std::abs(o.X - c.X), std::abs(o.Y - c.Y)) <= range; });
		};

		std::array<int, 8> busy {};
		std::array<bool, 8> atOurDoor {};

		for (auto const pTechno : TechnoClass::Array)
		{
			if (!pTechno || !pTechno->IsAlive || pTechno->InLimbo || !pTechno->Owner || pTechno->Owner == pHouse
				|| pTechno->Owner->IsNeutral() || pTechno->WhatAmI() == AbstractType::Building
				|| pTechno->Owner->ArrayIndex < 0 || pTechno->Owner->ArrayIndex >= 8
				|| !IsCellVisibleToAI(pHouse, pTechno->GetCell()))
			{
				continue;
			}

			const int owner = pTechno->Owner->ArrayIndex;
			const CellStruct c = pTechno->GetMapCoords();

			if (!pHouse->IsAlliedWith(pTechno->Owner) && isNear(ownCells, c, 12))
				atOurDoor[owner] = true;

			for (auto const& [third, cells] : knownStructures)
			{
				if (third == owner || third < 0 || third >= 8)
					continue;

				if (isNear(cells, c, 12))
				{
					busy[owner]++; // its units at a third house's base
					busy[third]++; // that third house is under attack
				}
			}
		}

		int maxKnown = 1;

		for (auto const pEnemy : enemies)
			maxKnown = std::max(maxKnown, static_cast<int>(knownStructures[pEnemy->ArrayIndex].size()));

		const CellStruct home = pHouse->ConYards.Count > 0 ? pHouse->ConYards.GetItem(0)->GetMapCoords() : pHouse->BaseSpawnCell;
		int nearestIdx = -1;
		int nearestDist = INT_MAX;

		for (auto const pEnemy : enemies)
		{
			for (auto const& c : knownStructures[pEnemy->ArrayIndex])
			{
				const int d = std::max(std::abs(c.X - home.X), std::abs(c.Y - home.Y));

				if (d < nearestDist)
				{
					nearestDist = d;
					nearestIdx = pEnemy->ArrayIndex;
				}
			}
		}

		for (auto const pEnemy : enemies)
		{
			const int idx = pEnemy->ArrayIndex;
			const int known = static_cast<int>(knownStructures[idx].size());
			int bonus = 0;

			// Graded: a few units trading at a border do not make a house busy, a siege does.
			bonus += std::min(600, 40 * busy[idx]);

			if (atOurDoor[idx])
				bonus += 500;

			if (known > 0)
				bonus += 400 * (maxKnown - known) / maxKnown;

			if (idx == nearestIdx)
				bonus += 150;

			macro.FfaEnemyBonus[idx] = bonus;
			macro.FfaThreatScale[idx] = atOurDoor[idx] ? 100 : 40;

			// Tacit coalition: its target is the one to wear down now, at full threat; a truce
			// partner busy with it is no opportunity.
			if (idx == macro.Coalition.Target)
			{
				macro.FfaEnemyBonus[idx] += 300;
				macro.FfaThreatScale[idx] = 100;
			}
			else if (IsTacitTrucePartner(pHouse, idx))
			{
				macro.FfaEnemyBonus[idx] = 0;
				macro.FfaThreatScale[idx] = 20;
			}
		}
	}

	// Per-tick match tactics feeding the wave logic:
	// 1. our armed ground units that died within 22 cells of the current wave target, by the
	//    side they came from (points 31/42: the next waves approach from another side);
	// 2. a counterattack window when the enemy pressure near home peaked (>= 200) and collapsed
	//    to a quarter (point 45);
	// 3. every 900 frames: continuous pressure when our economy leads (point 53) and the enemy
	//    house to focus, the clearly weakest one (points 39/51). All fog-fair.
	void UpdateMatchTactics(HouseClass* pHouse, const std::array<int16_t, NeuralAI::OutputVectorSize>& scores)
	{
		if (!pHouse)
			return;

		auto& macro = GetMacroState(pHouse);
		const int now = Unsorted::CurrentFrame;
		const CellStruct home = GetHouseHomeCell(pHouse);

		{
			std::unordered_set<DWORD> alive;
			std::vector<NeuralGroundLossTrack> next;

			for (auto const pTech : TechnoClass::Array)
			{
				if (!pTech || pTech->Owner != pHouse || !pTech->IsAlive)
					continue;

				const auto what = pTech->WhatAmI();

				if (what != AbstractType::Unit && what != AbstractType::Infantry)
					continue;

				alive.insert(pTech->UniqueID);
				auto const pType = pTech->GetTechnoType();
				auto const pWS = pType ? pType->GetWeapon(0) : nullptr;

				if (pTech->InLimbo || !pType || pType->Naval || !pWS || GetWeaponThreatRate(pWS->WeaponType) <= 0)
					continue;

				next.push_back({ pTech->UniqueID, pTech->GetMapCoords(), GetCombatValueOfType(pType, false) });
			}

			const bool waveRecent = macro.LastWaveTargetCell != CellStruct::Empty && now - macro.LastWaveDispatchFrame <= 3600;

			for (auto const& track : macro.GroundLossTracks)
			{
				if (!waveRecent || alive.contains(track.ID) || track.Coords.DistanceFrom(macro.LastWaveTargetCell) > 22.0)
					continue;

				const int sector = AttackSectorOf(macro.LastWaveTargetCell, track.Coords);

				if (sector >= 0)
					macro.FailedApproachWeight[sector] += track.Value;
			}

			macro.GroundLossTracks = std::move(next);

			if (now - macro.FailedApproachDecayFrame >= 2700 || macro.FailedApproachDecayFrame > now)
			{
				macro.FailedApproachDecayFrame = now;

				for (auto& weight : macro.FailedApproachWeight)
					weight = weight * 8 / 10;
			}
		}

		if (home != CellStruct::Empty)
		{
			int threat = 0;

			for (auto const& [uid, sighting] : macro.EnemySightings)
			{
				if (now - sighting.LastSeenFrame <= 150 && sighting.LastCoords.DistanceFrom(home) <= 22.0)
					threat += sighting.Value;
			}

			if (threat > macro.HomeThreatPeak || now - macro.HomeThreatPeakFrame > 2700 || macro.HomeThreatPeakFrame > now)
			{
				macro.HomeThreatPeak = threat;
				macro.HomeThreatPeakFrame = now;
			}
			else if (macro.HomeThreatPeak >= 200 && threat * 4 <= macro.HomeThreatPeak)
			{
				// Their attack broke on our base: hit back while they are depleted.
				if (SlotGate(scores[37], -200, 37))
				{
					macro.CounterattackUntilFrame = now + 1200;
					CountDecision(NeuralDecision::Counterattack, pHouse->ArrayIndex);
				}

				macro.HomeThreatPeak = threat;
				macro.HomeThreatPeakFrame = now;
			}
		}

		if (now - macro.TacticsRefreshFrame < 900 && macro.TacticsRefreshFrame <= now)
			return;

		macro.TacticsRefreshFrame = now;

		int ownRefineries = 0;

		for (auto const pBld : pHouse->Buildings)
		{
			if (pBld && pBld->IsAlive && !pBld->InLimbo && pBld->Type && (pBld->Type->Refinery || pBld->Type->ResourceDestination))
				ownRefineries++;
		}

		std::array<int, 32> enemyStrength {};
		std::array<int, 32> enemyKnownBuildings {};
		std::array<int, 32> enemyKnownRefineries {};

		for (auto const pBld : BuildingClass::Array)
		{
			if (!pBld || pBld->InLimbo || !pBld->IsAlive || !pBld->Type || !pBld->Owner || pBld->Owner == pHouse
				|| pHouse->IsAlliedWith(pBld->Owner) || pBld->Owner->IsNeutral() || pBld->Owner->Defeated
				|| NeuralAI::IsSpectatorHouse(pBld->Owner) || pBld->Type->Insignificant || !IsEnemyBuildingKnown(pHouse, pBld))
			{
				continue;
			}

			const int idx = std::clamp(pBld->Owner->ArrayIndex, 0, 31);
			enemyKnownBuildings[idx]++;
			enemyStrength[idx] += 10 + (pBld->Type->IsBaseDefense ? 25 : 0);

			if (pBld->Type->Refinery || pBld->Type->ResourceDestination)
				enemyKnownRefineries[idx]++;
		}

		for (auto const& [uid, sighting] : macro.EnemySightings)
		{
			if (sighting.OwnerIndex >= 0 && sighting.OwnerIndex < 32 && now - sighting.LastSeenFrame <= 2700)
				enemyStrength[sighting.OwnerIndex] += sighting.Value;
		}

		int weakest = -1;
		int weakestStrength = INT_MAX;
		int strongestStrength = 0;
		int enemies = 0;
		int richestEnemyRefineries = 0;

		for (int i = 0; i < 32; ++i)
		{
			if (enemyKnownBuildings[i] <= 0)
				continue;

			enemies++;
			richestEnemyRefineries = std::max(richestEnemyRefineries, enemyKnownRefineries[i]);
			strongestStrength = std::max(strongestStrength, enemyStrength[i]);

			if (enemyStrength[i] < weakestStrength)
			{
				weakestStrength = enemyStrength[i];
				weakest = i;
			}
		}

		macro.PressureMode = pHouse->Available_Money() >= 2500 && pHouse->NumWarFactories >= 1 && ownRefineries >= 2
			&& ownRefineries >= richestEnemyRefineries + 1 && SlotGate(scores[37], 0, 37);

		// The weakest enemy is focused as the untrained brain does it, with the gate at a neutral score.
		// It used Expert 3's routing slot (43), which the expert credit drove to -1489: trained houses
		// focused the weakest enemy in 14% of the checks, untrained ones in about 78% (2026-11-17).
		macro.FocusEnemyIndex = (enemies >= 2 && weakestStrength * 10 <= strongestStrength * 6 && SlotGate(0, -150, -1))
			? weakest
			: -1;

		// An enemy house to finish off (user, 2026-11-27: «se supone que la IA intentaba destruir cuanto antes
		// los más débiles»): FinishTargetStructuresMost known structures or fewer, none of them a defense, and
		// no army of it seen for 2700 frames (its strength is then 10 a structure). The one with the fewest
		// structures goes first, never a truce partner. In match #21000 a house left with one reactor and no
		// unit lasted 23 minutes against single aircraft passes. The waves, the air wings and the main enemy
		// choice weigh it (FinishTarget*Bonus).
		int finishTarget = -1;

		for (int i = 0; i < 32; ++i)
		{
			macro.FinishPeakKnown[i] = std::max(macro.FinishPeakKnown[i], enemyKnownBuildings[i]);

			if (enemyKnownBuildings[i] <= 0 || enemyKnownBuildings[i] > FinishTargetStructuresMost
				|| enemyStrength[i] != 10 * enemyKnownBuildings[i] || IsTacitTrucePartner(pHouse, i)
				|| (macro.FinishPeakKnown[i] < FinishTargetPeakLeast && now < FinishTargetLateFrame))
			{
				continue;
			}

			if (finishTarget < 0 || enemyKnownBuildings[i] < enemyKnownBuildings[finishTarget])
				finishTarget = i;
		}

		if (finishTarget != macro.FinishTargetIndex)
		{
			// TEMP diagnostic (finish target, 2026-11-27): every change, FinishTargetLogLines a match.
			static int finishLogSerial = -1;
			static int finishLogLines = 0;

			if (finishLogSerial != NeuralMatchSerial)
			{
				finishLogSerial = NeuralMatchSerial;
				finishLogLines = 0;
			}

			if (finishLogLines < FinishTargetLogLines)
			{
				++finishLogLines;
				Debug::Log("[NeuralAI] House %d finish target (TEMP): house %d (%d known structures of %d at most, no defense, no army seen),"
					" was %d, frame %d.\n", pHouse->ArrayIndex, finishTarget, finishTarget >= 0 ? enemyKnownBuildings[finishTarget] : 0,
					finishTarget >= 0 ? macro.FinishPeakKnown[finishTarget] : 0, macro.FinishTargetIndex, now);
			}

			macro.FinishTargetIndex = finishTarget;
		}
	}

} // namespace

namespace
{
	// Path search backoff. A failed search of the engine's path finder costs about 6 ms (five tries
	// of 1.2 ms) and a unit that cannot get through asks again every few frames: a match had a
	// million failures, half of its wall time. A unit of a Neural AI house whose searches to one
	// place fail PathBackoffFails times in a row (a gap of PathBackoffForgetFrames without a failure
	// starts the count again) skips its searches to that place for PathBackoffFirstFrames, doubled
	// with each further failure up to PathBackoffMaxFrames. A new goal PathBackoffGoalCells or more
	// away is searched at once.
	constexpr int PathBackoffFails = 3;
	constexpr int PathBackoffFirstFrames = 15;
	constexpr int PathBackoffMaxFrames = 240;
	constexpr int PathBackoffForgetFrames = 60;
	constexpr double PathBackoffGoalCells = 3.0;

	struct NeuralPathBackoff
	{
		int Fails { 0 };
		int LastFailFrame { -100000 };
		int SkipUntil { -100000 };
		CellStruct Goal { CellStruct::Empty };
	};

	std::unordered_map<DWORD, NeuralPathBackoff> PathBackoffs;
	int PathBackoffSerial = -1;

	// Failed path searches of our infantry from a cell that holds a building (FreeSoldiersShutInBuildings):
	// the cell, the frames with a failure there in a row (none more than ShutInFailGapFrames apart),
	// and the last of them.
	struct NeuralBuildingPathFails
	{
		CellStruct Cell { CellStruct::Empty };
		int Frames { 0 };
		int LastFrame { -100000 };
	};

	std::unordered_map<DWORD, NeuralBuildingPathFails> BuildingPathFails;

	// Failed path searches of a ground unit from where it stands (SellPocketBlock): its first cell
	// of the stretch, the first and the last frame, how many, the first goal and whether another
	// goal PocketGoalCells or more from it failed too.
	constexpr double PocketGoalCells = 8.0;

	struct NeuralPocketFails
	{
		CellStruct Cell { CellStruct::Empty };
		CellStruct Goal { CellStruct::Empty };
		int FirstFrame { -100000 };
		int LastFrame { -100000 };
		int Fails { 0 };
		bool TwoGoals { false };
	};

	std::unordered_map<DWORD, NeuralPocketFails> PocketFails;

	void NotePocketFail(const FootClass* pFoot, const CellStruct& from, const CellStruct& to)
	{
		if (from != pFoot->GetMapCoords() || pFoot->IsInAir())
			return;

		const int now = Unsorted::CurrentFrame;

		if (PocketFails.size() > 2048)
		{
			std::erase_if(PocketFails, [now](const auto& entry)
				{ return now - entry.second.LastFrame > PocketFailGapFrames; });
		}

		auto& fails = PocketFails[pFoot->UniqueID];

		if (now - fails.LastFrame > PocketFailGapFrames || now < fails.LastFrame || fails.Cell.DistanceFrom(from) > PocketStepCells)
		{
			fails.Cell = from;
			fails.Goal = to;
			fails.FirstFrame = now;
			fails.LastFrame = now;
			fails.Fails = 1;
			fails.TwoGoals = false;
		}
		else if (fails.LastFrame != now)
		{
			fails.Fails++;
			fails.LastFrame = now;

			if (fails.Goal.DistanceFrom(to) >= PocketGoalCells)
				fails.TwoGoals = true;
		}
	}

	// Places the engine's path finder does not reach. The zone map can hold a place for one land
	// with ours while no path leads there (an outpost shut behind its own buildings), and a house
	// that keeps it as the target of its waves sends its army at it for the rest of the match: its
	// units set out, fail to path, fall back to Area Guard and get the order again (user's match
	// #9553, Mount Yamantau: 1650 waves launched at one outpost in 35000 frames and 56000 path
	// failures to its cells). The failures of a house's units that stand PathDeadGoalFarCells or
	// more from their goal are counted per square of PathDeadGoalGridCells; PathDeadGoalFails of
	// them within PathDeadGoalWindowFrames mark the square for PathDeadGoalFrames, and the wave
	// target picker passes over a building in or next to a marked square while it has another.
	constexpr int PathDeadGoalGridCells = 8;
	constexpr double PathDeadGoalFarCells = 12.0;
	constexpr int PathDeadGoalFails = 60;
	constexpr int PathDeadGoalWindowFrames = 900;
	constexpr int PathDeadGoalFrames = 2700;
	// A square is no place the path finder does not reach while a ground vehicle of the house that came
	// on its own wheels stood within PathDeadReachCells of it in the last PathDeadGoalFrames, unless the
	// search over the zones failed to it in that time (a fallen bridge): failed cell searches of a big
	// wave sent from afar marked squares its units stood in (user, 2026-12-15: «A2+B1+C1+C2», match
	// #45804 on Tetrad Bloodshed, where the whole army then waited for a ride on its own ground).
	// PathDeadReachLogLines: the TEMP lines a match of the marks so refused.
	constexpr int PathDeadReachCells = 4;
	constexpr int PathDeadReachLogLines = 200;

	struct NeuralPathDeadGoal
	{
		int Fails { 0 };
		int WindowStart { 0 };
		int DeadUntil { -1 };
		// The last failure of the search over the zones counted here, and the window whose refused mark was
		// written (PathDeadReachLogLines).
		int LastHierarchical { -100000 };
		int ReachLogWindow { -1 };
	};

	std::unordered_map<int, NeuralPathDeadGoal> PathDeadGoals;

	// Where a ground vehicle of ours that came on its own wheels last stood (NotePathReachedSquares): the
	// frame, per square within PathDeadReachCells of it, and its type.
	struct NeuralPathReach
	{
		int Frame { -100000 };
		const TechnoTypeClass* Type { nullptr };
	};

	std::unordered_map<int, NeuralPathReach> PathReachedSquares;
	// Vehicles of ours that rode a transport or a carryall this match, and the last frame each one was a
	// member of a transport operation: where they stand proves no path.
	std::unordered_set<DWORD> PathCarriedUnits;
	std::unordered_map<DWORD, int> PathOpMemberFrames;

	int PathDeadGoalKey(int houseIndex, const CellStruct& cell)
	{
		return (houseIndex << 20) | ((cell.X / PathDeadGoalGridCells) << 10) | (cell.Y / PathDeadGoalGridCells);
	}

	// The vehicle of ours that disproves the mark of this square (PathDeadReachCells), null when none.
	const NeuralPathReach* PathDeadGoalReach(int key, const NeuralPathDeadGoal& goal)
	{
		const int now = Unsorted::CurrentFrame;

		if (now >= goal.LastHierarchical && now - goal.LastHierarchical < PathDeadGoalFrames)
			return nullptr;

		auto const it = PathReachedSquares.find(key);

		if (it == PathReachedSquares.end() || now < it->second.Frame || now - it->second.Frame >= PathDeadGoalFrames)
			return nullptr;

		return &it->second;
	}

	void ResetPathBackoffsForMatch()
	{
		if (PathBackoffSerial == NeuralMatchSerial)
			return;

		PathBackoffSerial = NeuralMatchSerial;
		PathBackoffs.clear();
		PathDeadGoals.clear();
		PathReachedSquares.clear();
		PathCarriedUnits.clear();
		PathOpMemberFrames.clear();
		BuildingPathFails.clear();
		PocketFails.clear();
	}

	// The frames in a row on which a path search of this unit from this cell (one holding a building)
	// failed, 0 when none failed there in the last ShutInFailGapFrames.
	int BuildingPathFailFrames(const FootClass* pFoot, const CellStruct& cell)
	{
		if (!pFoot || PathBackoffSerial != NeuralMatchSerial)
			return 0;

		auto const it = BuildingPathFails.find(pFoot->UniqueID);

		if (it == BuildingPathFails.end() || it->second.Cell != cell || Unsorted::CurrentFrame - it->second.LastFrame > ShutInFailGapFrames)
			return 0;

		return it->second.Frames;
	}

	void NoteBuildingPathFail(const FootClass* pFoot, const CellStruct& from)
	{
		if (pFoot->WhatAmI() != AbstractType::Infantry || from != pFoot->GetMapCoords())
			return;

		auto const pCell = MapClass::Instance.TryGetCellAt(from);

		if (!pCell || !pCell->GetBuilding())
			return;

		const int now = Unsorted::CurrentFrame;

		if (BuildingPathFails.size() > 1024)
		{
			std::erase_if(BuildingPathFails, [now](const auto& entry)
				{ return now - entry.second.LastFrame > ShutInFailGapFrames; });
		}

		auto& fails = BuildingPathFails[pFoot->UniqueID];

		if (fails.Cell != from || now - fails.LastFrame > ShutInFailGapFrames)
		{
			fails.Cell = from;
			fails.Frames = 1;
			fails.LastFrame = now;
		}
		else if (fails.LastFrame != now)
		{
			fails.Frames++;
			fails.LastFrame = now;
		}
	}

	void NotePathDeadGoal(int houseIndex, const CellStruct& from, const CellStruct& to, bool hierarchical)
	{
		if (houseIndex < 0 || from.DistanceFrom(to) < PathDeadGoalFarCells)
			return;

		const int now = Unsorted::CurrentFrame;
		const int key = PathDeadGoalKey(houseIndex, to);
		auto& goal = PathDeadGoals[key];

		if (hierarchical)
			goal.LastHierarchical = now;

		if (now - goal.WindowStart > PathDeadGoalWindowFrames)
		{
			goal.WindowStart = now;
			goal.Fails = 0;
		}

		if (++goal.Fails < PathDeadGoalFails)
			return;

		// A vehicle of ours stood there lately: the square is not marked.
		if (auto const pReach = PathDeadGoalReach(key, goal))
		{
			static int logSerial = -1;
			static int logLines = 0;

			if (logSerial != NeuralMatchSerial)
			{
				logSerial = NeuralMatchSerial;
				logLines = 0;
			}

			if (goal.ReachLogWindow != goal.WindowStart && logLines < PathDeadReachLogLines)
			{
				++logLines;
				goal.ReachLogWindow = goal.WindowStart;
				Debug::Log("[NeuralAI] House %d path dead goal refused (TEMP): %d searches from afar failed to the square of (%d,%d) in %d frames, "
					"but our %s stood within %d cells of it %d frames ago, frame %d.\n", houseIndex, goal.Fails, to.X, to.Y,
					now - goal.WindowStart, pReach->Type ? pReach->Type->ID : "?", PathDeadReachCells, now - pReach->Frame, now);
			}

			return;
		}

		if (now >= goal.DeadUntil)
		{
			Debug::Log("[NeuralAI] House %d path dead goal: %d searches from afar failed to the square of (%d,%d) in %d frames, frame %d.\n",
				houseIndex, goal.Fails, to.X, to.Y, now - goal.WindowStart, now);
		}

		goal.DeadUntil = now + PathDeadGoalFrames;
	}

	// Is this cell in or next to a square the house's units do not find a path to? A mark a vehicle of ours
	// disproved since (PathDeadGoalReach) counts no more.
	bool IsPathDeadGoal(const HouseClass* pHouse, const CellStruct& cell)
	{
		if (!pHouse || PathDeadGoals.empty() || PathBackoffSerial != NeuralMatchSerial)
			return false;

		for (int dy = -PathDeadGoalGridCells; dy <= PathDeadGoalGridCells; dy += PathDeadGoalGridCells)
		{
			for (int dx = -PathDeadGoalGridCells; dx <= PathDeadGoalGridCells; dx += PathDeadGoalGridCells)
			{
				const CellStruct beside { static_cast<short>(cell.X + dx), static_cast<short>(cell.Y + dy) };

				if (beside.X < 0 || beside.Y < 0)
					continue;

				const int key = PathDeadGoalKey(pHouse->ArrayIndex, beside);
				auto const it = PathDeadGoals.find(key);

				if (it != PathDeadGoals.end() && Unsorted::CurrentFrame < it->second.DeadUntil && !PathDeadGoalReach(key, it->second))
					return true;
			}
		}

		return false;
	}

	// Is a square the house's units find no path to within this many cells of a cell?
	bool IsPathDeadGoalWithin(const HouseClass* pHouse, const CellStruct& cell, double cells)
	{
		if (!pHouse || PathDeadGoals.empty() || PathBackoffSerial != NeuralMatchSerial)
			return false;

		for (auto const& [key, goal] : PathDeadGoals)
		{
			if ((key >> 20) != pHouse->ArrayIndex || Unsorted::CurrentFrame >= goal.DeadUntil)
				continue;

			const CellStruct centre { static_cast<short>(((key >> 10) & 0x3FF) * PathDeadGoalGridCells + PathDeadGoalGridCells / 2),
				static_cast<short>((key & 0x3FF) * PathDeadGoalGridCells + PathDeadGoalGridCells / 2) };

			if (centre.DistanceFrom(cell) <= cells && !PathDeadGoalReach(key, goal))
				return true;
		}

		return false;
	}

	// Ground vehicles that move on land only and on their own wheels: no ship, hovercraft, amphibian,
	// digger, jumpjet or teleporter, whose way there is no way for the rest.
	bool ProvesGroundReach(const UnitTypeClass* pType)
	{
		if (!pType || pType->Naval || pType->JumpJet || pType->Teleporter || pType->BalloonHover)
			return false;

		switch (pType->MovementZone)
		{
		case MovementZone::Normal:
		case MovementZone::Crusher:
		case MovementZone::Destroyer:
		case MovementZone::CrusherAll:
			return true;
		default:
			return false;
		}
	}

	// Every 90 frames, the squares where ground vehicles of the house stand that came there on their own
	// wheels (PathDeadReachCells): none that rode a transport or a carryall this match, nor one that was a
	// member of a transport operation in the last PathDeadGoalFrames.
	void NotePathReachedSquares(HouseClass* pHouse)
	{
		if (!pHouse || !IsAITickWindow(90, 15))
			return;

		ResetPathBackoffsForMatch();
		const int now = Unsorted::CurrentFrame;
		const int houseIndex = pHouse->ArrayIndex;

		if (PathOpMemberFrames.size() > 4096)
		{
			std::erase_if(PathOpMemberFrames, [now](const auto& entry)
				{ return now < entry.second || now - entry.second >= PathDeadGoalFrames; });
		}

		if (PathReachedSquares.size() > 16384)
		{
			std::erase_if(PathReachedSquares, [now](const auto& entry)
				{ return now < entry.second.Frame || now - entry.second.Frame >= PathDeadGoalFrames; });
		}

		for (auto const pUnit : UnitClass::Array)
		{
			if (!pUnit || pUnit->Owner != pHouse || !pUnit->IsAlive || !pUnit->Type)
				continue;

			const DWORD uid = pUnit->UniqueID;

			if (pUnit->Transporter || (!pUnit->InLimbo && pUnit->IsInAir()))
			{
				PathCarriedUnits.insert(uid);
				continue;
			}

			if (pUnit->InLimbo || !ProvesGroundReach(pUnit->Type))
				continue;

			if (IsInTransportOp(pHouse, uid))
			{
				PathOpMemberFrames[uid] = now;
				continue;
			}

			if (PathCarriedUnits.contains(uid))
				continue;

			if (auto const it = PathOpMemberFrames.find(uid); it != PathOpMemberFrames.end() && now >= it->second
				&& now - it->second < PathDeadGoalFrames)
			{
				continue;
			}

			const CellStruct at = pUnit->GetMapCoords();

			for (int dy = -PathDeadReachCells; dy <= PathDeadReachCells; dy += PathDeadReachCells)
			{
				for (int dx = -PathDeadReachCells; dx <= PathDeadReachCells; dx += PathDeadReachCells)
				{
					const CellStruct nearCell { static_cast<short>(at.X + dx), static_cast<short>(at.Y + dy) };

					if (nearCell.X < 0 || nearCell.Y < 0)
						continue;

					auto& reach = PathReachedSquares[PathDeadGoalKey(houseIndex, nearCell)];
					reach.Frame = now;
					reach.Type = pUnit->Type;
				}
			}
		}
	}
}

bool NeuralAI::ShouldSkipPathSearch(const FootClass* pFoot, const CellStruct* pGoal)
{
	if (!pFoot || !pGoal || PathBackoffSerial != NeuralMatchSerial)
		return false;

	auto const it = PathBackoffs.find(pFoot->UniqueID);

	if (it == PathBackoffs.end() || Unsorted::CurrentFrame >= it->second.SkipUntil || it->second.Goal.DistanceFrom(*pGoal) >= PathBackoffGoalCells)
		return false;

	return true;
}

// The search over the zones found no way for a unit of a Neural AI house: one count per unit and
// frame for the path dead goal memory, as for the cell search (user's match #10790: 9420 of these
// and 74 of the others while the waves of a house kept leaving for a base behind a fallen bridge).
void NeuralAI::OnHierarchicalPathFailure(FootClass* pFoot, const CellStruct& from, const CellStruct& to)
{
	static int serial = -1;
	static std::unordered_map<DWORD, int> lastFrames;

	if (!pFoot || !pFoot->Owner || !NeuralAI::IsEnabledForHouse(pFoot->Owner))
		return;

	ResetPathBackoffsForMatch();

	if (serial != NeuralMatchSerial)
	{
		serial = NeuralMatchSerial;
		lastFrames.clear();
	}

	const int now = Unsorted::CurrentFrame;

	if (lastFrames.size() > 4096)
		std::erase_if(lastFrames, [now](const auto& entry) { return entry.second != now; });

	auto& last = lastFrames[pFoot->UniqueID];

	if (last == now)
		return;

	last = now;
	NotePathDeadGoal(pFoot->Owner->ArrayIndex, from, to, true);
}

void NeuralAI::OnPathFailure(FootClass* pFoot, const CellStruct& from, const CellStruct& to)
{
	if (!pFoot)
		return;

	// The engine reports up to five failures per search: one count per unit and frame.
	ResetPathBackoffsForMatch();

	if (pFoot->Owner && NeuralAI::IsEnabledForHouse(pFoot->Owner))
	{
		const int now = Unsorted::CurrentFrame;
		NoteBuildingPathFail(pFoot, from);
		NotePocketFail(pFoot, from, to);

		if (PathBackoffs.size() > 4096)
		{
			std::erase_if(PathBackoffs, [now](const auto& entry)
				{ return now - std::max(entry.second.LastFailFrame, entry.second.SkipUntil) > PathBackoffForgetFrames * 10; });
		}

		auto& backoff = PathBackoffs[pFoot->UniqueID];

		if (backoff.LastFailFrame != now)
		{
			if (now - std::max(backoff.LastFailFrame, backoff.SkipUntil) > PathBackoffForgetFrames
				|| backoff.Goal.DistanceFrom(to) >= PathBackoffGoalCells)
			{
				backoff.Fails = 0;
			}

			backoff.Fails++;
			backoff.LastFailFrame = now;
			backoff.Goal = to;
			NotePathDeadGoal(pFoot->Owner->ArrayIndex, from, to, false);

			if (backoff.Fails >= PathBackoffFails)
			{
				backoff.SkipUntil = now + std::min(PathBackoffMaxFrames,
					PathBackoffFirstFrames << std::min(backoff.Fails - PathBackoffFails, 5));
			}
		}
	}
}
