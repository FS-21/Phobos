// NeuralAI.BeachheadLog.inl: TEMP diagnostic of the island beachheads (proposal F, commit 1: log only).
// It measures what the bases of today on an enemy's landmass do to the rest of the house (where its
// units come out, what its ore counts for, where its buildings and defenses go), how long a building
// takes to pack up, and when a beachhead group could have started and where.
// No decision reads anything of this file, and nothing here gives an order, draws a random number or
// keeps a movement zone. Nothing here calls a helper that refreshes a shared cache: the ore fields
// (OreFieldCache) and the vision maps are read only as another rule left them, and only when they are
// of this match, or of this house and frame. That is why the free fields leave out the test for the
// fields of a teammate. Not measured here, as other branches still change them: the escort a group
// would find (the free unit test) and the seats it would need (what counts as a transport).
// Part of NeuralAI.cpp (included in order; one translation unit).

namespace
{
	enum class BeachheadLogUnit : uint8_t
	{
		Mcv,
		Harvester,
		RefineryDeployer,
		OtherDeployer,
		// Seats or a carryall. Not the transport test of the transport rules.
		Carrier,
		Other,
		Count
	};

	constexpr const char* BeachheadLogUnitNames[] = { "MCV", "harvester", "refinery deployer", "other deployer", "carrier", "other" };
	static_assert(std::size(BeachheadLogUnitNames) == static_cast<size_t>(BeachheadLogUnit::Count));

	enum class BeachheadLogBuilding : uint8_t
	{
		Refinery,
		WarFactory,
		Barracks,
		Shipyard,
		Defense,
		Power,
		Other,
		Count
	};

	constexpr const char* BeachheadLogBuildingNames[] = { "refinery", "war factory", "barracks", "shipyard", "defense", "power", "other" };
	static_assert(std::size(BeachheadLogBuildingNames) == static_cast<size_t>(BeachheadLogBuilding::Count));

	// A building of ours that packs up into its vehicle, followed until the vehicle shows up.
	struct BeachheadLogPack
	{
		DWORD BuildingID { 0 };
		int BuildingType { -1 };
		int UnitType { -1 };
		CellStruct Cell { CellStruct::Empty };
		int Since { -1 };
		int SeenFrame { -1 };
		int TetherTicks { 0 };
		bool HadArchive { false };
	};

	// One pass over a grid of the map for the places a quiet beachhead could stand on.
	struct BeachheadLogScan
	{
		int Cursor { -1 };
		int StartFrame { -1 };
		int Waits { 0 };
		int Land { 0 };
		int NearBuilding { 0 };
		int NearDefense { 0 };
		int NoRoom { 0 };
		int Good { 0 };
		int GoodOre { 0 };
		int GoodOwnLand { 0 };
		CellStruct Best { CellStruct::Empty };
		bool BestOre { false };
		double BestDist { 0.0 };
	};

	struct BeachheadLogState
	{
		// Where the first yard of the house stood. Kept for the whole match: a cell, never its zone.
		CellStruct HomeCell { CellStruct::Empty };
		// 0 war factory, 1 barracks, 2 shipyard.
		std::array<DWORD, 3> PrimaryID {};
		std::array<int, 3> PrimaryTicks {};
		std::array<int, 3> PrimaryThereTicks {};
		// The AI ticks of the house, those with a building of ours on an enemy's landmass and the first one.
		int Ticks { 0 };
		int BaseThereTicks { 0 };
		int BaseThereFrame { -1 };
		std::array<int, static_cast<size_t>(BeachheadLogUnit::Count)> Made {};
		std::array<int, static_cast<size_t>(BeachheadLogUnit::Count)> MadeThere {};
		std::array<int, static_cast<size_t>(BeachheadLogBuilding::Count)> Placed {};
		std::array<int, static_cast<size_t>(BeachheadLogBuilding::Count)> PlacedThere {};
		int Transfers { 0 };
		int TransfersThere { 0 };
		int OreSamples { 0 };
		int OreHidesUrgent { 0 };
		int OreShutsShuttle { 0 };
		int OreEndsShuttle { 0 };
		int OreLogFrame { -100000 };
		int PickFrame { -100000 };
		int PickSamples { 0 };
		int PickOverRefinery { 0 };
		// The chances of a case and how often it came up in them. "There" is an enemy's landmass.
		// Vehicles made with a usable factory of theirs there and another elsewhere; those of them that came
		// out there. The last entry is for the carriers of the shipyards.
		std::array<int, static_cast<size_t>(BeachheadLogUnit::Count) + 1> Choice {};
		std::array<int, static_cast<size_t>(BeachheadLogUnit::Count) + 1> ChoiceThere {};
		// The product under way (0 vehicles, 1 infantry, 2 ships), the factory that holds it and whether it
		// was counted as one with both choices. Then the counts of each queue.
		std::array<DWORD, 3> ProductID {};
		std::array<DWORD, 3> HolderID {};
		std::array<bool, 3> HolderThere {};
		std::array<bool, 3> ProductCounted {};
		std::array<int, 3> ProductChoices {};
		std::array<int, 3> ProductMoves {};
		std::array<int, 3> ProductMovesThere {};
		// The remote yards that want a refinery in the building pick of SlotFrame, in its order.
		std::vector<CellStruct> SlotYards {};
		int SlotFrame { -1 };
		int SlotChoices { 0 };
		int SlotChoicesThere { 0 };
		// 0 refinery, 1 war factory, 2 barracks (as BeachheadLogBuilding): whether the first base ever had
		// one, how many were placed with none left there and a building of ours on enemy land, and those
		// that went to enemy land.
		std::array<bool, 3> HomeHad {};
		std::array<int, 3> HomeLost {};
		std::array<int, 3> HomeLostThere {};
		// The gates an MCV type goes through before its score.
		int GateFrame { -100000 };
		int GateSamples { 0 };
		int GateCrossing { 0 };
		int SizeOnly { 0 };
		int SizeOnlyBuildings { 0 };
		int SizeOnlyUnits { 0 };
		int SizeChances { 0 };
		int SizeThere { 0 };
		int CapChances { 0 };
		int CapThere { 0 };
		// The yards there at the last tick, and the last one destroyed.
		std::vector<DWORD> YardsThere {};
		int YardLostFrame { -100000 };
		int LostThereFrame { -1 };
		bool LostThereHeldNoted { true };
		int LostThere { 0 };
		int LostThereHeld { 0 };
		// Deployers asked for, and those a group could take: the goal a hub or none, and for a factory
		// another one of its kind standing.
		int FactoryRequests { 0 };
		int FactoryRequestsFree { 0 };
		int DefenseRequests { 0 };
		int DefenseRequestsFree { 0 };
		// The start conditions of a group (escort and seats apart), then the time it would gather for.
		int StartSamples { 0 };
		int StartRun { 0 };
		int StartRunMost { 0 };
		int GatherSince { -1 };
		bool GatherNeedsDefense { false };
		bool GatherHasFactory { false };
		bool GatherHasDefense { false };
		int Gathers { 0 };
		int GathersWithPieces { 0 };
		int GathersOutOfTime { 0 };
		int GathersCancelled { 0 };
		// Deployer types the house could ask for at the last look (-1: none yet).
		int PieceDefenses { -1 };
		int PieceFactories { -1 };
		int PieceFrame { -100000 };
		int SummaryFrame { -100000 };
		// Read by the totals at the end of the match only (LogBeachheadTotalsAtEnd): the frame of the last
		// totals, and whether those of the end are out.
		int TotalsFrame { -1 };
		bool Ended { false };
		std::array<int, 3> IncomeRun {};
		int ConditionMask { -1 };
		std::vector<BeachheadLogPack> Packs {};
		BeachheadLogScan Scan {};
		// The last pass that ended.
		BeachheadLogScan LastScan {};
		int LastScanFrame { -1 };
		int UnitLines { 0 };
		int EventLines { 0 };
		int PlacementLines { 0 };
		int PickLines { 0 };
		int OreLines { 0 };
		int PackLines { 0 };
		int SummaryLines { 0 };
		int ChangeLines { 0 };
		// Wall clock, for the cost only: printed and never compared with anything.
		double TotalMs { 0.0 };
		double MaxMs { 0.0 };
		int Calls { 0 };
	};

	// Income levels compared with each other: 4000 is the one the design starts with.
	constexpr std::array<int, 3> BeachheadLogIncomes { 2000, 3000, 4000 };

	std::array<BeachheadLogState, 32> BeachheadLogs {};
	int BeachheadLogSerial { -1 };

	BeachheadLogState* GetBeachheadLog(const HouseClass* pHouse)
	{
		if (BeachheadLogSerial != NeuralMatchSerial)
		{
			BeachheadLogSerial = NeuralMatchSerial;
			BeachheadLogs.fill(BeachheadLogState {});
		}

		if (!pHouse || pHouse->ArrayIndex < 0 || pHouse->ArrayIndex >= static_cast<int>(BeachheadLogs.size()))
			return nullptr;

		return &BeachheadLogs[pHouse->ArrayIndex];
	}

	// Adds the time of its scope to the cost of the log. Never two of them at once.
	struct BeachheadLogTimer
	{
		BeachheadLogState& State;
		LARGE_INTEGER Start {};

		explicit BeachheadLogTimer(BeachheadLogState& state) : State { state }
		{
			QueryPerformanceCounter(&this->Start);
		}

		~BeachheadLogTimer()
		{
			LARGE_INTEGER end {};
			LARGE_INTEGER frequency {};
			QueryPerformanceCounter(&end);
			QueryPerformanceFrequency(&frequency);

			if (frequency.QuadPart <= 0)
				return;

			const double ms = static_cast<double>(end.QuadPart - this->Start.QuadPart) * 1000.0 / static_cast<double>(frequency.QuadPart);
			this->State.TotalMs += ms;
			this->State.MaxMs = std::max(this->State.MaxMs, ms);
			this->State.Calls++;
		}
	};

	// A known enemy building: its cell, the zone of its ground (of this call only) and, of a base defense,
	// its type and its reach in cells (0 for any other building, and until the site pass asks for it).
	struct BeachheadLogEnemy
	{
		CellStruct Cell;
		int Zone;
		BuildingTypeClass* Defense;
		int Reach { 0 };
	};

	// The known enemy buildings of one look: the buildings of the map are gone through once, the first time
	// something asks for them. A look that never does goes through none.
	struct BeachheadLogEnemies
	{
		HouseClass* House;
		bool Ready { false };
		std::vector<BeachheadLogEnemy> List {};
		// The zones of the list, each once.
		std::vector<int> Zones {};
		bool HasReaches { false };
		// Set when none of our land buildings stands on an enemy's landmass: no other one of ours does then
		// (the land of a naval one is that of a land building).
		bool NoneThere { false };
	};

	const std::vector<BeachheadLogEnemy>& CollectBeachheadLogEnemies(BeachheadLogEnemies& enemies)
	{
		if (enemies.Ready)
			return enemies.List;

		enemies.Ready = true;
		auto const pHouse = enemies.House;

		// IsEnemyBuildingKnown takes only these.
		if (GetMacroState(pHouse).SeenEnemyBuildings.empty())
			return enemies.List;

		for (auto const pBld : BuildingClass::Array)
		{
			if (!pBld || pBld->InLimbo || !pBld->IsAlive || !pBld->Owner || !pBld->Type || pBld->Type->Insignificant
				|| pBld->Type->InvisibleInGame || pBld->Owner == pHouse || pHouse->IsAlliedWith(pBld->Owner)
				|| pBld->Owner->IsNeutral() || !IsEnemyBuildingKnown(pHouse, pBld))
			{
				continue;
			}

			const int zone = ObjectZone(pBld, MovementZone::Normal);
			enemies.List.push_back({ pBld->GetMapCoords(), zone, pBld->Type->IsBaseDefense ? pBld->Type : nullptr });

			if (std::find(enemies.Zones.begin(), enemies.Zones.end(), zone) == enemies.Zones.end())
				enemies.Zones.push_back(zone);
		}

		return enemies.List;
	}

	int BeachheadLogHomeZone(const BeachheadLogState& log)
	{
		return log.HomeCell != CellStruct::Empty
			? MapClass::Instance.GetMovementZoneType(log.HomeCell, MovementZone::Normal, false)
			: -1;
	}

	// Ground other than the land of the first yard, with a known enemy building on it.
	bool IsBeachheadLogLand(int zone, int homeZone, BeachheadLogEnemies& enemies)
	{
		if (!IsGroundZone(zone) || !IsGroundZone(homeZone) || zone == homeZone)
			return false;

		CollectBeachheadLogEnemies(enemies);

		return std::find(enemies.Zones.begin(), enemies.Zones.end(), zone) != enemies.Zones.end();
	}

	// The land of a building of ours, or of the cell one goes to. A naval one stands on water: the land
	// of our nearest land building within BeachheadLogShoreCells is taken for it (-1: none).
	int BeachheadLogLandOf(HouseClass* pHouse, const CellStruct& cell, bool naval, bool onBridge)
	{
		if (!naval)
			return MapClass::Instance.GetMovementZoneType(cell, MovementZone::Normal, onBridge);

		BuildingClass* pNearest = nullptr;
		double nearestDist = 0.0;

		for (auto const pBld : pHouse->Buildings)
		{
			if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || pBld->Type->Naval)
				continue;

			const double dist = pBld->GetMapCoords().DistanceFrom(cell);

			if (dist <= BeachheadLogShoreCells && (!pNearest || dist < nearestDist))
			{
				nearestDist = dist;
				pNearest = pBld;
			}
		}

		return pNearest ? ObjectZone(pNearest, MovementZone::Normal) : -1;
	}

	bool IsBeachheadLogBuildingThere(HouseClass* pHouse, const BuildingClass* pBld, int homeZone, BeachheadLogEnemies& enemies)
	{
		return !enemies.NoneThere && pBld && pBld->Type
			&& IsBeachheadLogLand(BeachheadLogLandOf(pHouse, pBld->GetMapCoords(), pBld->Type->Naval, pBld->OnBridge), homeZone, enemies);
	}

	BeachheadLogUnit BeachheadLogUnitOf(const UnitTypeClass* pType)
	{
		if (pType->Harvester || pType->Weeder || pType->ResourceGatherer)
			return BeachheadLogUnit::Harvester;

		if (auto const pInto = pType->DeploysInto)
		{
			if (pInto->ConstructionYard)
				return BeachheadLogUnit::Mcv;

			if (pInto->Refinery || pInto->ResourceDestination)
				return BeachheadLogUnit::RefineryDeployer;

			if (IsBaseDeployerUnit(pType))
				return BeachheadLogUnit::OtherDeployer;
		}

		auto const pTypeExt = TechnoTypeExt::Fetch(pType);

		return (pType->Passengers > 0 || (pTypeExt && pTypeExt->Carryall)) ? BeachheadLogUnit::Carrier : BeachheadLogUnit::Other;
	}

	BeachheadLogBuilding BeachheadLogBuildingOf(const BuildingTypeClass* pType)
	{
		if (pType->Refinery || pType->ResourceDestination || pType->ResourceGatherer)
			return BeachheadLogBuilding::Refinery;

		if (pType->Factory == AbstractType::UnitType)
			return pType->Naval ? BeachheadLogBuilding::Shipyard : BeachheadLogBuilding::WarFactory;

		if (pType->Factory == AbstractType::InfantryType)
			return BeachheadLogBuilding::Barracks;

		if (pType->IsBaseDefense)
			return BeachheadLogBuilding::Defense;

		return pType->PowerBonus > pType->PowerDrain ? BeachheadLogBuilding::Power : BeachheadLogBuilding::Other;
	}

	// UpdatePrimaryFactories is about to make pNew the primary factory of its kind: the product under
	// way that moves to it, when either factory stands on an enemy's landmass.
	void LogBeachheadTransfer(HouseClass* pHouse, BuildingClass* pNew, AbstractType kind, bool naval)
	{
		if (!pNew || (kind != AbstractType::UnitType && kind != AbstractType::InfantryType))
			return;

		auto const pLog = GetBeachheadLog(pHouse);

		if (!pLog || pLog->HomeCell == CellStruct::Empty)
			return;

		const BeachheadLogTimer timer { *pLog };

		// The product that is about to move, found as UpdatePrimaryFactories finds it.
		FactoryClass* pActive = pHouse->GetPrimaryFactory(kind, naval, BuildCat::DontCare);
		BuildingClass* pOld = nullptr;

		for (auto const pBld : pHouse->Buildings)
		{
			if (!pBld || !pBld->Type || pBld->Type->Factory != kind || pBld->Type->Naval != naval || !pBld->Factory)
				continue;

			if (!pActive && pBld->IsAlive)
				pActive = pBld->Factory;

			if (pBld->Factory == pActive && pBld != pNew)
			{
				pOld = pBld;
				break;
			}
		}

		auto const pProduct = pActive ? pActive->Object : nullptr;
		auto const pProductType = pProduct ? pProduct->GetTechnoType() : nullptr;

		if (!pOld || !pProductType)
			return;

		pLog->Transfers++;
		BeachheadLogEnemies enemies { pHouse };
		const int homeZone = BeachheadLogHomeZone(*pLog);
		const bool toThere = IsBeachheadLogBuildingThere(pHouse, pNew, homeZone, enemies);
		const bool fromThere = IsBeachheadLogBuildingThere(pHouse, pOld, homeZone, enemies);

		if (toThere && !fromThere)
			pLog->TransfersThere++;

		if (toThere == fromThere || pLog->EventLines >= BeachheadLogEventLines)
			return;

		pLog->EventLines++;
		auto const pUnitType = abstract_cast<UnitTypeClass*>(pProductType);
		const CellStruct oldCell = pOld->GetMapCoords();
		const CellStruct newCell = pNew->GetMapCoords();
		Debug::Log("[NeuralAI] House %d beachhead log (TEMP): %s (%s, step %d of 54) moves %s enemy land, from %s at (%d,%d) to %s at (%d,%d), frame %d.\n",
			pHouse->ArrayIndex, pProductType->ID, pUnitType ? BeachheadLogUnitNames[static_cast<size_t>(BeachheadLogUnitOf(pUnitType))] : "infantry",
			pActive->GetProgress(), toThere ? "to" : "out of", pOld->Type->ID, oldCell.X, oldCell.Y, pNew->Type->ID, newCell.X, newCell.Y,
			Unsorted::CurrentFrame);
	}

	// Whether a usable factory that may build the product stands on an enemy's landmass (first) and
	// elsewhere (second), for those who ask for both. Elsewhere may be any land of ours, near the place the
	// product is for or not.
	std::pair<bool, bool> FindBeachheadLogChoice(HouseClass* pHouse, AbstractType kind, bool naval, const TechnoTypeClass* pProduct,
		int homeZone, BeachheadLogEnemies& enemies)
	{
		std::pair<bool, bool> choice { false, false };

		if (enemies.NoneThere)
			return choice;

		auto const pProductExt = TechnoTypeExt::Fetch(pProduct);

		for (auto const pBld : pHouse->Buildings)
		{
			if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || pBld->Type->Factory != kind || pBld->Type->Naval != naval
				|| pBld->IsUnderEMP() || pBld->Deactivated || pBld->CurrentMission == Mission::Selling
				|| pBld->QueuedMission == Mission::Selling || pBld->CurrentMission == Mission::Construction)
			{
				continue;
			}

			if (pProductExt && !pProductExt->BuiltAt.empty()
				&& std::find(pProductExt->BuiltAt.begin(), pProductExt->BuiltAt.end(), pBld->Type) == pProductExt->BuiltAt.end())
			{
				continue;
			}

			if (IsBeachheadLogBuildingThere(pHouse, pBld, homeZone, enemies))
				choice.first = true;
			else
				choice.second = true;
		}

		return choice;
	}

	// The product under way of each queue, looked at once an AI tick: whether a usable factory stands
	// there and another elsewhere while it is made (once a product), and whether the factory that holds
	// it changed, whichever rule did it. A move there and back within a tick is not seen.
	void UpdateBeachheadLogProducts(HouseClass* pHouse, BeachheadLogState& log, BeachheadLogEnemies& enemies, int homeZone)
	{
		std::array<BuildingClass*, 3> holders {};

		for (auto const pBld : pHouse->Buildings)
		{
			if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || !pBld->Factory || !pBld->Factory->Object
				|| (pBld->Type->Factory != AbstractType::UnitType && pBld->Type->Factory != AbstractType::InfantryType))
			{
				continue;
			}

			const size_t kind = pBld->Type->Factory == AbstractType::InfantryType ? 1 : (pBld->Type->Naval ? 2 : 0);

			if (!holders[kind])
				holders[kind] = pBld;
		}

		for (size_t kind = 0; kind < holders.size(); ++kind)
		{
			auto const pHolder = holders[kind];

			if (!pHolder)
			{
				log.ProductID[kind] = 0;
				continue;
			}

			auto const pProduct = pHolder->Factory->Object;
			auto const pProductType = pProduct->GetTechnoType();
			const bool isThere = IsBeachheadLogBuildingThere(pHouse, pHolder, homeZone, enemies);
			const bool isNew = log.ProductID[kind] != pProduct->UniqueID;

			if (isNew)
				log.ProductCounted[kind] = false;

			if (!log.ProductCounted[kind] && pProductType)
			{
				auto const choice = FindBeachheadLogChoice(pHouse, pHolder->Type->Factory, pHolder->Type->Naval, pProductType, homeZone, enemies);

				if (choice.first && choice.second)
				{
					log.ProductCounted[kind] = true;
					log.ProductChoices[kind]++;
				}
			}

			if (!isNew && log.HolderID[kind] != pHolder->UniqueID)
			{
				log.ProductMoves[kind]++;
				log.ProductMovesThere[kind] += (isThere && !log.HolderThere[kind]) ? 1 : 0;
			}

			log.ProductID[kind] = pProduct->UniqueID;
			log.HolderID[kind] = pHolder->UniqueID;
			log.HolderThere[kind] = isThere;
		}
	}

	// A yard of ours on an enemy's landmass that was destroyed (its loss is the one that holds expansion
	// MCVs back, ConYardLostFrame). A yard missing for another reason since the last tick, with another
	// one destroyed in that tick, counts too.
	void UpdateBeachheadLogYards(HouseClass* pHouse, BeachheadLogState& log, BeachheadLogEnemies& enemies, int homeZone)
	{
		const int lostFrame = GetMacroState(pHouse).ConYardLostFrame;

		if (lostFrame != log.YardLostFrame)
		{
			log.YardLostFrame = lostFrame;

			const bool lostThere = std::any_of(log.YardsThere.begin(), log.YardsThere.end(), [pHouse](DWORD uid)
				{
					return std::none_of(pHouse->Buildings.begin(), pHouse->Buildings.end(), [uid](BuildingClass* pBld)
						{ return pBld && pBld->UniqueID == uid && pBld->IsAlive && !pBld->InLimbo; });
				});

			if (lostThere)
			{
				log.LostThereFrame = lostFrame;
				log.LostThereHeldNoted = false;
				log.LostThere++;
			}
		}

		log.YardsThere.clear();

		for (auto const pBld : pHouse->Buildings)
		{
			if (pBld && pBld->IsAlive && !pBld->InLimbo && pBld->Type && pBld->Type->ConstructionYard
				&& IsBeachheadLogBuildingThere(pHouse, pBld, homeZone, enemies))
			{
				log.YardsThere.push_back(pBld->UniqueID);
			}
		}
	}

	// A vehicle came out of a factory (the engine has already sent it out): what it is and whether that
	// factory stands on an enemy's landmass.
	void LogBeachheadProduced(HouseClass* pHouse, TechnoClass* pTechno)
	{
		auto const pUnit = abstract_cast<UnitClass*>(pTechno);
		auto const pLog = (pUnit && pUnit->Type) ? GetBeachheadLog(pHouse) : nullptr;

		if (!pLog || pLog->HomeCell == CellStruct::Empty)
			return;

		const BeachheadLogTimer timer { *pLog };
		const bool naval = pUnit->Type->Naval;
		const CellStruct unitCell = pUnit->GetMapCoords();
		BuildingClass* pFactory = nullptr;
		double bestDist = 0.0;

		// The factory that still holds it, else the nearest of its kind.
		for (auto const pBld : pHouse->Buildings)
		{
			if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || pBld->Type->Factory != AbstractType::UnitType
				|| pBld->Type->Naval != naval)
			{
				continue;
			}

			if (pBld->Factory && pBld->Factory->Object == pUnit)
			{
				pFactory = pBld;
				break;
			}

			const double dist = pBld->GetMapCoords().DistanceFrom(unitCell);

			if (!pUnit->InLimbo && dist <= BeachheadLogExitCells && (!pFactory || dist < bestDist))
			{
				bestDist = dist;
				pFactory = pBld;
			}
		}

		if (!pFactory)
			return;

		const BeachheadLogUnit kind = BeachheadLogUnitOf(pUnit->Type);
		pLog->Made[static_cast<size_t>(kind)]++;

		BeachheadLogEnemies enemies { pHouse };
		const int homeZone = BeachheadLogHomeZone(*pLog);
		const bool isThere = IsBeachheadLogBuildingThere(pHouse, pFactory, homeZone, enemies);
		auto const choice = FindBeachheadLogChoice(pHouse, AbstractType::UnitType, naval, pUnit->Type, homeZone, enemies);

		if (choice.first && choice.second)
		{
			const size_t slot = (naval && kind == BeachheadLogUnit::Carrier)
				? static_cast<size_t>(BeachheadLogUnit::Count)
				: static_cast<size_t>(kind);
			pLog->Choice[slot]++;
			pLog->ChoiceThere[slot] += isThere ? 1 : 0;
		}

		if (!isThere)
			return;

		pLog->MadeThere[static_cast<size_t>(kind)]++;

		if (kind == BeachheadLogUnit::Other || pLog->UnitLines >= BeachheadLogUnitLines)
			return;

		pLog->UnitLines++;
		int elsewhere = 0;
		bool yardThere = false;
		const CellStruct factoryCell = pFactory->GetMapCoords();
		const int factoryZone = BeachheadLogLandOf(pHouse, factoryCell, naval, pFactory->OnBridge);

		for (auto const pBld : pHouse->Buildings)
		{
			if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type)
				continue;

			if (pBld->Type->ConstructionYard && ObjectZone(pBld, MovementZone::Normal) == factoryZone)
				yardThere = true;

			// Whether that one could build it (BuiltAt, power) is not checked.
			if (pBld->Type->Factory == AbstractType::UnitType && pBld->Type->Naval == naval
				&& !IsBeachheadLogBuildingThere(pHouse, pBld, homeZone, enemies))
			{
				elsewhere++;
			}
		}

		Debug::Log("[NeuralAI] House %d beachhead log (TEMP): %s %s %u comes out on enemy land, of %s at (%d,%d), primary %d, yard there %d, "
			"%d factories of its kind elsewhere, frame %d.\n",
			pHouse->ArrayIndex, BeachheadLogUnitNames[static_cast<size_t>(kind)], pUnit->Type->ID, pUnit->UniqueID, pFactory->Type->ID,
			factoryCell.X, factoryCell.Y, pFactory->IsPrimaryFactory ? 1 : 0, yardThere ? 1 : 0, elsewhere, Unsorted::CurrentFrame);
	}

	// The held landmasses (hubZones of UpdateIslandOreOutlook, sorted) that are an enemy's and have no
	// refinery of ours: only a yard there makes their ore count. Used within that call, never kept.
	std::vector<int> FindBeachheadLogOreZones(HouseClass* pHouse, const std::vector<int>& hubZones)
	{
		std::vector<int> zones;
		auto const pLog = GetBeachheadLog(pHouse);

		if (!pLog || pLog->HomeCell == CellStruct::Empty || hubZones.size() < 2)
			return zones;

		const BeachheadLogTimer timer { *pLog };
		BeachheadLogEnemies enemies { pHouse };
		const int homeZone = BeachheadLogHomeZone(*pLog);

		for (const int zone : hubZones)
		{
			if (!IsBeachheadLogLand(zone, homeZone, enemies))
				continue;

			const bool hasRefinery = std::any_of(pHouse->Buildings.begin(), pHouse->Buildings.end(), [zone](BuildingClass* pBld)
				{
					return pBld && pBld->IsAlive && !pBld->InLimbo && pBld->Type
						&& (pBld->Type->Refinery || pBld->Type->ResourceDestination) && ObjectZone(pBld, MovementZone::Normal) == zone;
				});

			if (!hasRefinery)
				zones.push_back(zone);
		}

		return zones;
	}

	// What the island ore outlook would say without the ore of those landmasses (beachOre). The limits
	// are those of UpdateIslandOreOutlook and of the harvester shuttles. The free field and the runway
	// are the real ones: without that land they could be others.
	void LogBeachheadOre(HouseClass* pHouse, int homeOre, int beachOre, bool hasField, bool rich, int runway, bool urgent)
	{
		auto const pLog = beachOre > 0 ? GetBeachheadLog(pHouse) : nullptr;

		if (!pLog)
			return;

		const int rest = homeOre - beachOre;
		const bool urgentWithout = hasField && (rest < 25000 || (runway >= 0 && runway < 18000) || rich);
		const bool shutsShuttle = homeOre >= ShuttleHomeOre && rest < ShuttleHomeOre;
		const bool endsShuttle = homeOre >= 2 * ShuttleHomeOre && rest < 2 * ShuttleHomeOre;
		pLog->OreSamples++;
		pLog->OreHidesUrgent += (urgentWithout && !urgent) ? 1 : 0;
		pLog->OreShutsShuttle += shutsShuttle ? 1 : 0;
		pLog->OreEndsShuttle += endsShuttle ? 1 : 0;

		const int now = Unsorted::CurrentFrame;

		if (pLog->OreLines >= BeachheadLogOreLines || now - pLog->OreLogFrame < BeachheadLogQuietFrames)
			return;

		pLog->OreLogFrame = now;
		pLog->OreLines++;
		Debug::Log("[NeuralAI] House %d beachhead log (TEMP): home ore %d, %d of it on enemy land with no refinery of ours; free field across water %d, "
			"rich %d, runway %d, urgent %d (without that ore %d), only that ore keeps a shuttle from starting %d, would end one %d, frame %d.\n",
			pHouse->ArrayIndex, homeOre, beachOre, hasField ? 1 : 0, rich ? 1 : 0, runway, urgent ? 1 : 0, urgentWithout ? 1 : 0,
			shutsShuttle ? 1 : 0, endsShuttle ? 1 : 0, now);
	}

	// A finished building got its cell: how many go to an enemy's landmass, and for those what the first
	// base and the other yards have of the same kind. A yard without one may not want it.
	void LogBeachheadPlacement(HouseClass* pHouse, const BuildingTypeClass* pType, const CellStruct& cell)
	{
		auto const pLog = (pType && cell != CellStruct::Empty) ? GetBeachheadLog(pHouse) : nullptr;

		if (!pLog || pLog->HomeCell == CellStruct::Empty)
			return;

		const BeachheadLogTimer timer { *pLog };
		const BeachheadLogBuilding kind = BeachheadLogBuildingOf(pType);
		pLog->Placed[static_cast<size_t>(kind)]++;

		BeachheadLogEnemies enemies { pHouse };
		const int homeZone = BeachheadLogHomeZone(*pLog);

		const bool goesThere = IsBeachheadLogLand(BeachheadLogLandOf(pHouse, cell, pType->Naval, false), homeZone, enemies);

		// The first base had this kind of building and has none left: where the new one goes.
		if (const size_t core = static_cast<size_t>(kind); core < pLog->HomeHad.size())
		{
			bool atHome = false;
			bool baseThere = false;

			for (auto const pBld : pHouse->Buildings)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type)
					continue;

				atHome = atHome || (BeachheadLogBuildingOf(pBld->Type) == kind
					&& pBld->GetMapCoords().DistanceFrom(pLog->HomeCell) <= BeachheadLogHomeCells);
				baseThere = baseThere || IsBeachheadLogBuildingThere(pHouse, pBld, homeZone, enemies);
			}

			if (atHome)
			{
				pLog->HomeHad[core] = true;
			}
			else if (pLog->HomeHad[core] && baseThere)
			{
				pLog->HomeLost[core]++;
				pLog->HomeLostThere[core] += goesThere ? 1 : 0;
			}
		}

		if (!goesThere)
			return;

		pLog->PlacedThere[static_cast<size_t>(kind)]++;

		if (pLog->PlacementLines >= BeachheadLogPlacementLines)
			return;

		pLog->PlacementLines++;
		int atHome = 0;
		int sameThere = 0;
		int otherYards = 0;
		int otherYardsWithout = 0;

		for (auto const pBld : pHouse->Buildings)
		{
			if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type)
				continue;

			const CellStruct bldCell = pBld->GetMapCoords();
			const bool nearHome = bldCell.DistanceFrom(pLog->HomeCell) <= BeachheadLogHomeCells;
			const bool isThere = IsBeachheadLogBuildingThere(pHouse, pBld, homeZone, enemies);

			if (BeachheadLogBuildingOf(pBld->Type) == kind)
			{
				atHome += nearHome ? 1 : 0;
				sameThere += isThere ? 1 : 0;
			}

			if (!pBld->Type->ConstructionYard || nearHome || isThere)
				continue;

			otherYards++;
			const int yardZone = ObjectZone(pBld, MovementZone::Normal);
			const bool hasOne = std::any_of(pHouse->Buildings.begin(), pHouse->Buildings.end(),
				[pHouse, kind, yardZone, &bldCell](BuildingClass* pOther)
				{
					return pOther && pOther->IsAlive && !pOther->InLimbo && pOther->Type && BeachheadLogBuildingOf(pOther->Type) == kind
						&& pOther->GetMapCoords().DistanceFrom(bldCell) <= BeachheadLogYardCells
						&& BeachheadLogLandOf(pHouse, pOther->GetMapCoords(), pOther->Type->Naval, pOther->OnBridge) == yardZone;
				});

			otherYardsWithout += hasOne ? 0 : 1;
		}

		Debug::Log("[NeuralAI] House %d beachhead log (TEMP): %s %s placed on enemy land at (%d,%d), %d on such land before; %d within %d cells of "
			"the first base, %d other yards (%d with none near), last attack on the house %d frames ago, frame %d.\n",
			pHouse->ArrayIndex, BeachheadLogBuildingNames[static_cast<size_t>(kind)], pType->ID, cell.X, cell.Y, sameThere, atHome,
			BeachheadLogHomeCells, otherYards, otherYardsWithout, pHouse->LATime > 0 ? Unsorted::CurrentFrame - pHouse->LATime : -1,
			Unsorted::CurrentFrame);
	}

	// The scored building pick every BeachheadLogPickFrames: a land war factory or a barracks that beat
	// the best refinery while a base of ours on another land, with a known enemy there, lacks one of them
	// (factoriesWanted), and whether the yard that holds the new refinery slot (slotYard, Empty: none)
	// stands on such land while a yard elsewhere wants one too (NoteBeachheadSlotYard). The scored pick
	// may not be the final one and the factory may be wanted elsewhere.
	void LogBeachheadPick(HouseClass* pHouse, int pickIdx, int pickScore, int refineryIdx, int refineryScore, bool factoriesWanted,
		const CellStruct& slotYard)
	{
		auto const pLog = (factoriesWanted || slotYard != CellStruct::Empty) ? GetBeachheadLog(pHouse) : nullptr;
		const int now = Unsorted::CurrentFrame;

		if (!pLog || pLog->HomeCell == CellStruct::Empty || now - pLog->PickFrame < BeachheadLogPickFrames)
			return;

		const BeachheadLogTimer timer { *pLog };
		pLog->PickFrame = now;
		auto const pPick = (pickIdx >= 0 && pickIdx < BuildingTypeClass::Array.Count) ? BuildingTypeClass::Array.GetItem(pickIdx) : nullptr;
		auto const pRefinery = (refineryIdx >= 0 && refineryIdx < BuildingTypeClass::Array.Count)
			? BuildingTypeClass::Array.GetItem(refineryIdx)
			: nullptr;
		bool overRefinery = false;

		if (factoriesWanted)
		{
			const BeachheadLogBuilding kind = pPick ? BeachheadLogBuildingOf(pPick) : BeachheadLogBuilding::Other;
			overRefinery = pRefinery && pickScore > refineryScore
				&& (kind == BeachheadLogBuilding::WarFactory || kind == BeachheadLogBuilding::Barracks);
			pLog->PickSamples++;
			pLog->PickOverRefinery += overRefinery ? 1 : 0;
		}

		bool slotThere = false;
		int wantingThere = 0;
		int wantingElsewhere = 0;

		if (slotYard != CellStruct::Empty && pLog->SlotFrame == now)
		{
			BeachheadLogEnemies enemies { pHouse };
			const int homeZone = BeachheadLogHomeZone(*pLog);
			slotThere = IsBeachheadLogLand(BeachheadLogLandOf(pHouse, slotYard, false, false), homeZone, enemies);

			for (auto const& yardCell : pLog->SlotYards)
			{
				if (IsBeachheadLogLand(BeachheadLogLandOf(pHouse, yardCell, false, false), homeZone, enemies))
					wantingThere++;
				else
					wantingElsewhere++;
			}

			if (wantingThere > 0 && wantingElsewhere > 0)
			{
				pLog->SlotChoices++;
				pLog->SlotChoicesThere += slotThere ? 1 : 0;
			}
		}

		const bool slotTaken = slotThere && wantingElsewhere > 0;

		if ((!overRefinery && !slotTaken) || pLog->PickLines >= BeachheadLogPickLines)
			return;

		pLog->PickLines++;
		Debug::Log("[NeuralAI] House %d beachhead log (TEMP): factories wanted on other land %d, scored pick %s (%d), best refinery %s (%d); "
			"refinery slot yard (%d,%d) on enemy land %d, remote yards that want a refinery there %d, elsewhere %d, frame %d.\n",
			pHouse->ArrayIndex, factoriesWanted ? 1 : 0, pPick ? pPick->ID : "none", pPick ? pickScore : 0, pRefinery ? pRefinery->ID : "none",
			pRefinery ? refineryScore : 0, slotYard.X, slotYard.Y, slotThere ? 1 : 0, wantingThere, wantingElsewhere, now);
	}

	// A remote yard that wants a refinery in this building pick, by the rule's own test. The first one
	// holds the new refinery slot.
	void NoteBeachheadSlotYard(HouseClass* pHouse, const CellStruct& yardCell)
	{
		auto const pLog = GetBeachheadLog(pHouse);

		if (!pLog)
			return;

		if (pLog->SlotFrame != Unsorted::CurrentFrame)
		{
			pLog->SlotFrame = Unsorted::CurrentFrame;
			pLog->SlotYards.clear();
		}

		pLog->SlotYards.push_back(yardCell);
	}

	// A deployer the building pick just asked for, and whether a beachhead group could take it: its goal
	// a hub or none, and for a factory another one of its kind standing. A unit with no request (packed
	// from a building) is not seen here.
	void NoteBeachheadRequest(HouseClass* pHouse, const BuildingTypeClass* pType, NeuralPlacementGoalKind goalKind)
	{
		auto const pLog = pType ? GetBeachheadLog(pHouse) : nullptr;

		if (!pLog)
			return;

		const BeachheadLogBuilding kind = BeachheadLogBuildingOf(pType);
		const bool isFactory = kind == BeachheadLogBuilding::WarFactory || kind == BeachheadLogBuilding::Barracks;

		if (!isFactory && kind != BeachheadLogBuilding::Defense)
			return;

		const bool isFree = (goalKind == NeuralPlacementGoalKind::None || goalKind == NeuralPlacementGoalKind::Hub)
			&& (!isFactory || std::any_of(pHouse->Buildings.begin(), pHouse->Buildings.end(), [kind](BuildingClass* pBld)
				{ return pBld && pBld->IsAlive && !pBld->InLimbo && pBld->Type && BeachheadLogBuildingOf(pBld->Type) == kind; }));

		if (isFactory)
		{
			pLog->FactoryRequests++;
			pLog->FactoryRequestsFree += isFree ? 1 : 0;
		}
		else
		{
			pLog->DefenseRequests++;
			pLog->DefenseRequestsFree += isFree ? 1 : 0;
		}

		// The first one in time is enough, whatever comes later.
		if (isFree && pLog->GatherSince >= 0 && Unsorted::CurrentFrame - pLog->GatherSince <= BeachheadLogGatherFrames)
			(isFactory ? pLog->GatherHasFactory : pLog->GatherHasDefense) = true;
	}

	// The gates an MCV type goes through before its score, as the vehicle pick has them.
	struct BeachheadLogMcvGates
	{
		bool Packed { false };
		bool BankWantsYard { false };
		bool LowScores { false };
		int MaxYards { 0 };
		int Army { 0 };
		int FreeFields { 0 };
		int Money { 0 };
		bool NoGround { false };
		// Expansion MCVs wait, and whether our army being behind is enough for it.
		bool Waits { false };
		bool ArmyBehind { false };
		bool NoIncome { false };
		bool YardWaits { false };
		// It has to cross water. Whether it can is not asked again here, so the sample is left out.
		bool Crosses { false };
	};

	// One sample of those gates every BeachheadLogPickFrames, for the first MCV type of the pick that is
	// not under way: whether the size gate (35 buildings or 40 armed units, with no free field or under
	// 5000 credits) is the only one shut while there is a free field, and whether it, the yard cap or
	// the wait after a lost yard is shut only for our buildings on an enemy's landmass. With all of them
	// open the MCV may still lose to another pick.
	void LogBeachheadMcvGates(HouseClass* pHouse, const BeachheadLogMcvGates& gates)
	{
		auto const pLog = pHouse->NumConYards >= 1 ? GetBeachheadLog(pHouse) : nullptr;
		const int now = Unsorted::CurrentFrame;

		if (!pLog || pLog->HomeCell == CellStruct::Empty || now - pLog->GateFrame < BeachheadLogPickFrames)
			return;

		const BeachheadLogTimer timer { *pLog };
		pLog->GateFrame = now;
		pLog->GateSamples++;

		if (gates.Packed)
			return;

		if (gates.Crosses)
		{
			pLog->GateCrossing++;
			return;
		}

		const int yards = pHouse->NumConYards;
		const int buildings = pHouse->Buildings.Count;
		const bool manyBuildings = buildings >= 35;
		const bool manyUnits = gates.Army >= 40;
		const bool size = !gates.BankWantsYard && (manyBuildings || manyUnits) && (gates.FreeFields == 0 || gates.Money < 5000);
		const bool cap = !gates.BankWantsYard && yards >= gates.MaxYards;
		const bool others = gates.NoIncome || (!gates.BankWantsYard && (gates.LowScores || gates.NoGround || gates.YardWaits));

		if (size && !cap && !others && !gates.Waits && gates.FreeFields > 0)
		{
			pLog->SizeOnly++;
			pLog->SizeOnlyBuildings += !manyUnits ? 1 : 0;
			pLog->SizeOnlyUnits += !manyBuildings ? 1 : 0;
		}

		BeachheadLogEnemies enemies { pHouse };
		const int homeZone = BeachheadLogHomeZone(*pLog);
		int yardsThere = 0;
		int buildingsThere = 0;

		for (auto const pBld : pHouse->Buildings)
		{
			if (pBld && pBld->IsAlive && !pBld->InLimbo && IsBeachheadLogBuildingThere(pHouse, pBld, homeZone, enemies))
			{
				buildingsThere++;
				yardsThere += pBld->Type->ConstructionYard ? 1 : 0;
			}
		}

		if (buildingsThere > 0 && !gates.BankWantsYard && !cap && !others && !gates.Waits && !manyUnits
			&& gates.FreeFields > 0 && gates.Money < 5000)
		{
			pLog->SizeChances++;
			pLog->SizeThere += (manyBuildings && buildings - buildingsThere < 35) ? 1 : 0;
		}

		if (yardsThere > 0 && !gates.BankWantsYard && !size && !others && !gates.Waits)
		{
			pLog->CapChances++;
			pLog->CapThere += (cap && yards - yardsThere < gates.MaxYards) ? 1 : 0;
		}

		// Once for each yard lost there.
		if (!pLog->LostThereHeldNoted && gates.Waits && !gates.ArmyBehind && !size && !cap && !others
			&& GetMacroState(pHouse).ConYardLostFrame == pLog->LostThereFrame)
		{
			pLog->LostThereHeldNoted = true;
			pLog->LostThereHeld++;
		}
	}

	// The deployer types the house can ask for now (deployerOfBuilding of the building pick), by what a
	// beachhead group needs. Whether one can cross or board is not checked.
	void NoteBeachheadPieces(HouseClass* pHouse, const std::unordered_map<int, UnitTypeClass*>& deployerOfBuilding)
	{
		auto const pLog = GetBeachheadLog(pHouse);
		const int now = Unsorted::CurrentFrame;

		if (!pLog || now - pLog->PieceFrame < BeachheadLogPickFrames)
			return;

		const BeachheadLogTimer timer { *pLog };
		pLog->PieceFrame = now;
		pLog->PieceDefenses = 0;
		pLog->PieceFactories = 0;

		// Counts only: the order of the map changes nothing.
		for (auto const& [buildingIdx, pDeployerType] : deployerOfBuilding)
		{
			if (!pDeployerType || !pDeployerType->DeploysInto)
				continue;

			const BeachheadLogBuilding kind = BeachheadLogBuildingOf(pDeployerType->DeploysInto);

			if (kind == BeachheadLogBuilding::Defense)
				pLog->PieceDefenses++;
			else if (kind == BeachheadLogBuilding::WarFactory || kind == BeachheadLogBuilding::Barracks)
				pLog->PieceFactories++;
		}
	}

	// Whether the vision maps are of this house and frame. The log never rebuilds them.
	bool IsBeachheadLogVisionReady(const HouseClass* pHouse)
	{
		constexpr size_t cells = static_cast<size_t>(VisionMapSide) * VisionMapSide;

		return VisionMapFrame == Unsorted::CurrentFrame && VisionMapOwner == pHouse->ArrayIndex
			&& VisionMap.size() >= cells && CurrentSightMap.size() >= cells;
	}

	// IsCellKnownToAI without the rebuild: only after IsBeachheadLogVisionReady.
	bool IsBeachheadLogCellKnown(const CellStruct& cell)
	{
		if (cell.X < 0 || cell.X >= VisionMapSide || cell.Y < 0 || cell.Y >= VisionMapSide)
			return false;

		const size_t idx = static_cast<size_t>(cell.Y) * VisionMapSide + cell.X;

		return IsKnownByVisionRule(CurrentSightMap[idx] != 0, VisionMap[idx] != 0, false);
	}

	// A flat square of BeachheadLogRoomCells of known, free ground on one landmass. It is not the
	// foundation test of the engine (its hooks may move units): it only says that about that much room
	// is there.
	bool HasBeachheadLogRoom(const CellStruct& corner, int zone)
	{
		auto const pCorner = MapClass::Instance.TryGetCellAt(corner);

		if (!pCorner)
			return false;

		for (int dy = 0; dy < BeachheadLogRoomCells; ++dy)
		{
			for (int dx = 0; dx < BeachheadLogRoomCells; ++dx)
			{
				const CellStruct cell { static_cast<short>(corner.X + dx), static_cast<short>(corner.Y + dy) };

				if (!IsBeachheadLogCellKnown(cell))
					return false;

				auto const pCell = MapClass::Instance.TryGetCellAt(cell);

				if (!pCell || pCell->Level != pCorner->Level || pCell->SlopeIndex != 0 || pCell->OverlayTypeIndex >= 0
					|| (pCell->LandType != LandType::Clear && pCell->LandType != LandType::Rough && pCell->LandType != LandType::Road)
					|| pCell->GetBuilding() || pCell->GetTerrain(false)
					|| MapClass::Instance.GetMovementZoneType(cell, MovementZone::Normal, false) != zone)
				{
					return false;
				}
			}
		}

		return true;
	}

	// The next BeachheadLogScanCells grid cells of the site pass. A site is on an enemy's landmass, on
	// known ground, BeachheadLogQuietCells or more from every known enemy building, out of the reach of
	// the known defenses plus BeachheadLogReachMargin, and with room. Distances go between top-left
	// corners (the design measures them from the foundations). Whether a transport could land near is
	// not checked, nor is the quiet landing search.
	void ScanBeachheadLogSites(HouseClass* pHouse, BeachheadLogState& log, BeachheadLogEnemies& enemies, int homeZone)
	{
		auto& scan = log.Scan;
		const int now = Unsorted::CurrentFrame;

		if (scan.Cursor < 0)
		{
			if ((scan.StartFrame >= 0 && now - scan.StartFrame < BeachheadLogQuietFrames)
				|| CollectBeachheadLogEnemies(enemies).empty())
			{
				return;
			}

			scan = BeachheadLogScan {};
			scan.Cursor = 0;
			scan.StartFrame = now;
		}

		if (!IsBeachheadLogVisionReady(pHouse))
		{
			scan.Waits++;
			return;
		}

		constexpr int side = VisionMapSide / BeachheadLogScanStep;
		const int end = std::min(scan.Cursor + BeachheadLogScanCells, side * side);

		for (; scan.Cursor < end; ++scan.Cursor)
		{
			const CellStruct cell { static_cast<short>((scan.Cursor % side) * BeachheadLogScanStep),
				static_cast<short>((scan.Cursor / side) * BeachheadLogScanStep) };

			if (!IsBeachheadLogCellKnown(cell) || !MapClass::Instance.TryGetCellAt(cell))
				continue;

			const int zone = MapClass::Instance.GetMovementZoneType(cell, MovementZone::Normal, false);

			if (!IsBeachheadLogLand(zone, homeZone, enemies))
				continue;

			scan.Land++;
			bool nearBuilding = false;
			bool nearDefense = false;

			// Once a look, for the first cell on an enemy's landmass.
			if (!enemies.HasReaches)
			{
				enemies.HasReaches = true;

				for (auto& enemy : enemies.List)
				{
					if (enemy.Defense)
						enemy.Reach = (GroundRangeOf(enemy.Defense) + Unsorted::LeptonsPerCell - 1) / Unsorted::LeptonsPerCell;
				}
			}

			// Squares of whole numbers of cells: the answers are those of the distances.
			for (auto const& enemy : enemies.List)
			{
				const int dx = enemy.Cell.X - cell.X;
				const int dy = enemy.Cell.Y - cell.Y;
				const int square = dx * dx + dy * dy;
				const int reach = enemy.Reach + BeachheadLogReachMargin;
				nearBuilding = nearBuilding || square < BeachheadLogQuietCells * BeachheadLogQuietCells;
				nearDefense = nearDefense || (enemy.Reach > 0 && square <= reach * reach);

				if (nearBuilding && nearDefense)
					break;
			}

			if (nearBuilding || nearDefense)
			{
				scan.NearBuilding += nearBuilding ? 1 : 0;
				scan.NearDefense += nearDefense ? 1 : 0;
				continue;
			}

			if (!HasBeachheadLogRoom(cell, zone))
			{
				scan.NoRoom++;
				continue;
			}

			// Only fields of this match, on ground the house knows now. Ore on another landmass counts too.
			const bool ore = OreFieldCacheSerial == NeuralMatchSerial
				&& std::any_of(OreFieldCache.begin(), OreFieldCache.end(), [&cell](const NeuralOreField& field)
				{
					return field.Cell.DistanceFrom(cell) <= BeachheadLogOreCells && IsBeachheadLogCellKnown(field.Cell);
				});
			const bool ownLand = std::any_of(pHouse->Buildings.begin(), pHouse->Buildings.end(), [zone](BuildingClass* pBld)
				{
					return pBld && pBld->IsAlive && !pBld->InLimbo && pBld->Type && !pBld->Type->Naval
						&& ObjectZone(pBld, MovementZone::Normal) == zone;
				});
			scan.Good++;
			scan.GoodOre += ore ? 1 : 0;

			if (ownLand)
			{
				scan.GoodOwnLand++;
				continue;
			}

			// Ore first, then the nearest to the first base.
			const double homeDist = log.HomeCell.DistanceFrom(cell);

			if (scan.Best == CellStruct::Empty || (ore && !scan.BestOre) || (ore == scan.BestOre && homeDist < scan.BestDist))
			{
				scan.Best = cell;
				scan.BestOre = ore;
				scan.BestDist = homeDist;
			}
		}

		if (scan.Cursor >= side * side)
		{
			scan.Cursor = -1;
			log.LastScan = scan;
			log.LastScanFrame = now;
		}
	}

	// Follows the buildings of ours on Mission::Selling that can pack up into a vehicle. It looks once an
	// AI tick, so each frame it prints is that rough. A yard with no archive target is sold, not packed up.
	void UpdateBeachheadLogPacks(HouseClass* pHouse, BeachheadLogState& log)
	{
		const int now = Unsorted::CurrentFrame;

		for (auto const pBld : pHouse->Buildings)
		{
			if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || !pBld->Type->UndeploysInto
				|| pBld->CurrentMission != Mission::Selling || (pBld->Type->ConstructionYard && !pBld->ArchiveTarget)
				|| log.Packs.size() >= BeachheadLogPacksMost)
			{
				continue;
			}

			const DWORD uid = pBld->UniqueID;

			if (std::any_of(log.Packs.begin(), log.Packs.end(), [uid](const BeachheadLogPack& pack) { return pack.BuildingID == uid; }))
				continue;

			log.Packs.push_back({ uid, pBld->Type->ArrayIndex, pBld->Type->UndeploysInto->ArrayIndex, pBld->GetMapCoords(), now, now, 0,
				pBld->ArchiveTarget != nullptr });
		}

		for (size_t i = 0; i < log.Packs.size();)
		{
			auto& pack = log.Packs[i];
			BuildingClass* pBuilding = nullptr;

			for (auto const pBld : pHouse->Buildings)
			{
				if (pBld && pBld->UniqueID == pack.BuildingID && pBld->IsAlive && !pBld->InLimbo)
				{
					pBuilding = pBld;
					break;
				}
			}

			UnitClass* pVehicle = nullptr;
			const char* how = nullptr;

			if (pBuilding)
			{
				pack.SeenFrame = now;
				pack.TetherTicks += pBuilding->IsTether ? 1 : 0;

				if (pBuilding->CurrentMission != Mission::Selling)
					how = "stopped, the building stays";
			}
			else
			{
				for (auto const pUnit : UnitClass::Array)
				{
					if (pUnit && pUnit->Owner == pHouse && pUnit->IsAlive && !pUnit->InLimbo && pUnit->Type
						&& pUnit->Type->ArrayIndex == pack.UnitType && pUnit->UniqueID > pack.BuildingID
						&& pUnit->GetMapCoords().DistanceFrom(pack.Cell) <= BeachheadLogPackCells)
					{
						pVehicle = pUnit;
						break;
					}
				}

				if (pVehicle)
					how = "a vehicle of its type is near";
				else if (now - pack.SeenFrame >= BeachheadLogPackWaitFrames)
					how = "gone and no vehicle near";
			}

			if (!how)
			{
				++i;
				continue;
			}

			if (log.PackLines < BeachheadLogPackLines)
			{
				log.PackLines++;
				Debug::Log("[NeuralAI] House %d beachhead log (TEMP): pack-up of %s at (%d,%d): %s (%u), first seen on Selling at frame %d, "
					"last seen standing at %d, %d ticks tethered, archive target %d, frame %d.\n",
					pHouse->ArrayIndex, BuildingTypeClass::Array.GetItem(pack.BuildingType)->ID, pack.Cell.X, pack.Cell.Y, how,
					pVehicle ? pVehicle->UniqueID : 0, pack.Since, pack.SeenFrame, pack.TetherTicks, pack.HadArchive ? 1 : 0, now);
			}

			log.Packs.erase(log.Packs.begin() + static_cast<std::ptrdiff_t>(i));
		}
	}

	// Free ore fields, judged as FindFreeOreFieldCell does but with no test for the fields of a teammate
	// (see the top of the file): { on the land of the first base, known; there, unknown; on other land,
	// known; there, unknown }. Unknown is ground the house does not know now, so with fog of war a field
	// seen before counts as unknown.
	std::array<int, 4> CountBeachheadLogFields(HouseClass* pHouse, int homeZone, BeachheadLogEnemies& enemies)
	{
		auto const& enemyList = CollectBeachheadLogEnemies(enemies);
		std::array<int, 4> counts {};
		std::vector<CellStruct> hubs;

		for (auto const pBld : pHouse->Buildings)
		{
			if (pBld && pBld->IsAlive && !pBld->InLimbo && pBld->Type
				&& (pBld->Type->Refinery || pBld->Type->ResourceDestination || pBld->Type->ConstructionYard))
			{
				hubs.push_back(pBld->GetMapCoords());
			}
		}

		for (auto const& field : OreFieldCache)
		{
			auto const isWithin = [&field](const CellStruct& cell, int reach)
			{
				return std::max(std::abs(cell.X - field.Cell.X), std::abs(cell.Y - field.Cell.Y)) <= reach;
			};
			const int zone = MapClass::Instance.GetMovementZoneType(field.Cell, MovementZone::Normal, false);

			if (!IsGroundZone(zone)
				|| std::any_of(hubs.begin(), hubs.end(), [&isWithin](const CellStruct& hub) { return isWithin(hub, 14); })
				|| std::any_of(enemyList.begin(), enemyList.end(),
					[&isWithin](const BeachheadLogEnemy& enemy) { return isWithin(enemy.Cell, 12); }))
			{
				continue;
			}

			counts[(zone == homeZone ? 0 : 2) + (IsBeachheadLogCellKnown(field.Cell) ? 0 : 1)]++;
		}

		return counts;
	}

	// The totals of a house so far, for its summary and, marked as final, for the end of the match. It only
	// reads the state: it takes no sample and looks at nothing on the map.
	void LogBeachheadTotals(int house, const BeachheadLogState& log, bool isFinal)
	{
		const char* const mark = isFinal ? "final " : "";
		const int now = Unsorted::CurrentFrame;

		Debug::Log("[NeuralAI] House %d beachhead log (TEMP) %sunits: made there of all: MCVs %d/%d, harvesters %d/%d, refinery deployers %d/%d, "
			"other deployers %d/%d, carriers %d/%d, other %d/%d; products moved %d, to enemy land %d; ticks of the primary there: "
			"war factory %d/%d, barracks %d/%d, shipyard %d/%d; AI ticks with a building there %d/%d, the first at frame %d, frame %d.\n",
			house, mark,
			log.MadeThere[0], log.Made[0], log.MadeThere[1], log.Made[1], log.MadeThere[2], log.Made[2], log.MadeThere[3], log.Made[3],
			log.MadeThere[4], log.Made[4], log.MadeThere[5], log.Made[5], log.Transfers, log.TransfersThere,
			log.PrimaryThereTicks[0], log.PrimaryTicks[0], log.PrimaryThereTicks[1], log.PrimaryTicks[1],
			log.PrimaryThereTicks[2], log.PrimaryTicks[2], log.BaseThereTicks, log.Ticks, log.BaseThereFrame, now);

		Debug::Log("[NeuralAI] House %d beachhead log (TEMP) %sbuildings: placed there of all: refineries %d/%d, war factories %d/%d, barracks %d/%d, "
			"shipyards %d/%d, defenses %d/%d, power %d/%d, other %d/%d; factory over a refinery in %d of %d picks; "
			"ore samples %d, urgency hidden %d, shuttles kept from starting %d, ended %d; "
			"cost of the log %.3f ms in %d calls, worst %.3f ms, frame %d.\n",
			house, mark, log.PlacedThere[0], log.Placed[0], log.PlacedThere[1], log.Placed[1], log.PlacedThere[2], log.Placed[2],
			log.PlacedThere[3], log.Placed[3], log.PlacedThere[4], log.Placed[4], log.PlacedThere[5], log.Placed[5],
			log.PlacedThere[6], log.Placed[6], log.PickOverRefinery, log.PickSamples,
			log.OreSamples, log.OreHidesUrgent, log.OreShutsShuttle, log.OreEndsShuttle, log.TotalMs, log.Calls, log.MaxMs, now);

		Debug::Log("[NeuralAI] House %d beachhead log (TEMP) %schances: came out there of those made with a usable factory there and another elsewhere: "
			"MCVs %d/%d, harvesters %d/%d, refinery deployers %d/%d, other deployers %d/%d, carriers %d/%d, other %d/%d, carriers of a shipyard %d/%d; "
			"products with both: vehicles %d (moved %d, to enemy land %d), infantry %d (%d, %d), ships %d (%d, %d); "
			"refinery slot there, with yards that want it there and elsewhere %d/%d; placed there after the first base lost its last one: "
			"refineries %d/%d, war factories %d/%d, barracks %d/%d, frame %d.\n",
			house, mark, log.ChoiceThere[0], log.Choice[0], log.ChoiceThere[1], log.Choice[1], log.ChoiceThere[2], log.Choice[2],
			log.ChoiceThere[3], log.Choice[3], log.ChoiceThere[4], log.Choice[4], log.ChoiceThere[5], log.Choice[5],
			log.ChoiceThere[6], log.Choice[6], log.ProductChoices[0], log.ProductMoves[0], log.ProductMovesThere[0],
			log.ProductChoices[1], log.ProductMoves[1], log.ProductMovesThere[1],
			log.ProductChoices[2], log.ProductMoves[2], log.ProductMovesThere[2], log.SlotChoicesThere, log.SlotChoices,
			log.HomeLostThere[0], log.HomeLost[0], log.HomeLostThere[1], log.HomeLost[1], log.HomeLostThere[2], log.HomeLost[2], now);

		Debug::Log("[NeuralAI] House %d beachhead log (TEMP) %sgates: MCV samples %d (%d need a crossing, left out), only the size gate shut with a free "
			"field %d (%d by buildings alone, %d by units alone), only for the buildings there %d/%d; yard cap only for the yards there %d/%d; "
			"yards there destroyed %d, only that loss held an MCV back after %d; group: start conditions in %d samples (%d in a row at most), "
			"gathers %d, with the pieces %d, out of time %d, cancelled %d, open %d; requests it could take: factories %d of %d, defenses %d of %d, "
			"frame %d.\n",
			house, mark, log.GateSamples, log.GateCrossing, log.SizeOnly, log.SizeOnlyBuildings, log.SizeOnlyUnits, log.SizeThere,
			log.SizeChances, log.CapThere, log.CapChances, log.LostThere, log.LostThereHeld, log.StartSamples, log.StartRunMost, log.Gathers,
			log.GathersWithPieces, log.GathersOutOfTime, log.GathersCancelled, log.GatherSince >= 0 ? 1 : 0, log.FactoryRequestsFree,
			log.FactoryRequests, log.DefenseRequestsFree, log.DefenseRequests, now);
	}

	// The totals of every house when the match is over, once: what came after its last ones would be lost.
	// None for a house whose last ones are of this very frame. A house out of the match keeps its totals.
	void LogBeachheadTotalsAtEnd()
	{
		if (BeachheadLogSerial != NeuralMatchSerial)
			return;

		for (int house = 0; house < static_cast<int>(BeachheadLogs.size()); ++house)
		{
			auto& log = BeachheadLogs[house];

			if (log.Ticks == 0 || log.Ended)
				continue;

			log.Ended = true;

			if (log.TotalsFrame != Unsorted::CurrentFrame)
				LogBeachheadTotals(house, log, true);
		}
	}

	// A sample of the house every BeachheadLogFrames: what a beachhead group would need to start, and what
	// the bases of today on an enemy's landmass did so far. The first line is printed when one of the
	// conditions changes too, the others only every BeachheadLogQuietFrames.
	void LogBeachheadSummary(HouseClass* pHouse, BeachheadLogState& log, BeachheadLogEnemies& enemies, int homeZone)
	{
		auto const& macro = GetMacroState(pHouse);
		const int now = Unsorted::CurrentFrame;
		log.SummaryFrame = now;

		for (size_t i = 0; i < BeachheadLogIncomes.size(); ++i)
			log.IncomeRun[i] = macro.BankIncomeRate >= BeachheadLogIncomes[i] ? log.IncomeRun[i] + 1 : 0;

		int refineries = 0;
		int yardsThere = 0;
		std::array<int, static_cast<size_t>(BeachheadLogBuilding::Count)> there {};

		for (auto const pBld : pHouse->Buildings)
		{
			if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type)
				continue;

			if (pBld->Type->Refinery)
				refineries++;

			if (const size_t core = static_cast<size_t>(BeachheadLogBuildingOf(pBld->Type)); core < log.HomeHad.size()
				&& pBld->GetMapCoords().DistanceFrom(log.HomeCell) <= BeachheadLogHomeCells)
			{
				log.HomeHad[core] = true;
			}

			if (!IsBeachheadLogBuildingThere(pHouse, pBld, homeZone, enemies))
				continue;

			if (pBld->Type->ConstructionYard)
				yardsThere++;
			else
				there[static_cast<size_t>(BeachheadLogBuildingOf(pBld->Type))]++;
		}

		// Packed MCVs: those in a transport or a transport operation are counted apart.
		int mcvs = 0;
		int mcvsUnderWay = 0;

		for (auto const pUnit : UnitClass::Array)
		{
			if (!pUnit || pUnit->Owner != pHouse || !pUnit->IsAlive || !pUnit->Type || !pUnit->Type->DeploysInto
				|| !pUnit->Type->DeploysInto->ConstructionYard || (pUnit->InLimbo && !pUnit->Transporter))
			{
				continue;
			}

			if (pUnit->Transporter || IsInTransportOp(pHouse, pUnit->UniqueID))
				mcvsUnderWay++;
			else
				mcvs++;
		}

		// MCV types of the rules that a house may own one of at most, whoever may build them.
		int mcvTypesLimited = 0;

		for (auto const pType : UnitTypeClass::Array)
		{
			if (pType && pType->DeploysInto && pType->DeploysInto->ConstructionYard && pType->BuildLimit == 1)
				mcvTypesLimited++;
		}

		const bool economy = refineries >= 2 && pHouse->NumConYards >= 1 && !macro.EconomyRecoveryActive;
		const bool startable = economy && log.IncomeRun.back() >= BeachheadLogIncomeSamples && log.LastScan.Best != CellStruct::Empty;
		log.StartRun = startable ? log.StartRun + 1 : 0;
		log.StartRunMost = std::max(log.StartRunMost, log.StartRun);
		log.StartSamples += startable ? 1 : 0;

		// A group that starts to gather takes the deployers asked for from then on, for BeachheadLogGatherFrames.
		// Only the economy recovery stops it. It needs a factory, and a defense when one could be asked for at
		// the start (or that was not known yet). With no pieces in time another window may open at the next
		// sample. The cases of an MCV, the escort and the seats are left out.
		if (log.GatherSince >= 0)
		{
			if (log.GatherHasFactory && (log.GatherHasDefense || !log.GatherNeedsDefense))
			{
				log.GathersWithPieces++;
				log.GatherSince = -1;
			}
			else if (macro.EconomyRecoveryActive)
			{
				log.GathersCancelled++;
				log.GatherSince = -1;
			}
			else if (now - log.GatherSince > BeachheadLogGatherFrames)
			{
				log.GathersOutOfTime++;
				log.GatherSince = -1;
			}
		}
		else if (startable)
		{
			log.Gathers++;
			log.GatherSince = now;
			log.GatherNeedsDefense = log.PieceDefenses != 0;
			log.GatherHasFactory = false;
			log.GatherHasDefense = false;
		}

		int conditions = (economy ? 1 : 0) + (log.LastScan.Best != CellStruct::Empty ? 2 : 0) + (log.PieceFactories > 0 ? 4 : 0)
			+ (log.PieceDefenses > 0 ? 8 : 0) + (mcvs > 0 ? 16 : 0);

		for (size_t i = 0; i < log.IncomeRun.size(); ++i)
			conditions += log.IncomeRun[i] >= BeachheadLogIncomeSamples ? 32 << i : 0;

		// The totals have a limit of their own: changes early in the match never use them up.
		const bool printsTotals = now % BeachheadLogQuietFrames < BeachheadLogFrames && log.SummaryLines < BeachheadLogSummaryLines;
		const bool printsChange = conditions != log.ConditionMask && log.ChangeLines < BeachheadLogChangeLines;
		log.ConditionMask = conditions;

		if (!printsTotals && !printsChange)
			return;

		if (printsTotals)
			log.SummaryLines++;
		else
			log.ChangeLines++;

		// -1: not read, as the vision maps or the ore fields were not ready.
		const auto fields = (IsBeachheadLogVisionReady(pHouse) && OreFieldCacheSerial == NeuralMatchSerial)
			? CountBeachheadLogFields(pHouse, homeZone, enemies)
			: std::array<int, 4> { -1, -1, -1, -1 };
		const int orders = static_cast<int>(macro.DeployerBuilds.size() + macro.DeployOrders.size());
		auto const& scan = log.LastScan;

		Debug::Log("[NeuralAI] House %d beachhead log (TEMP) state: economy %d (refineries %d, yards %d, recovery %d), income %d, samples in a row "
			"at %d/%d/%d: %d/%d/%d, deployer types now: factories %d, defenses %d, packed MCVs %d (and %d under way), MCV types with a limit of one %d, "
			"deployer orders %d of %d, free fields on the first land: known %d, unknown %d, on other land: known %d, unknown %d; "
			"escort and seats not checked, frame %d.\n",
			pHouse->ArrayIndex, economy ? 1 : 0, refineries, pHouse->NumConYards, macro.EconomyRecoveryActive ? 1 : 0, macro.BankIncomeRate,
			BeachheadLogIncomes[0], BeachheadLogIncomes[1], BeachheadLogIncomes[2], log.IncomeRun[0], log.IncomeRun[1], log.IncomeRun[2],
			log.PieceFactories, log.PieceDefenses, mcvs, mcvsUnderWay, mcvTypesLimited, orders, DeployerOrdersMost + pHouse->NumWarFactories,
			fields[0], fields[1], fields[2], fields[3], now);

		if (!printsTotals)
			return;

		Debug::Log("[NeuralAI] House %d beachhead log (TEMP) sites: last pass ended at frame %d (%d ticks waited for vision): enemy land cells %d, "
			"near a building %d, near a defense %d, no room %d, good %d (%d with ore, %d on land with a building of ours), best (%d,%d) ore %d, frame %d.\n",
			pHouse->ArrayIndex, log.LastScanFrame, scan.Waits, scan.Land, scan.NearBuilding, scan.NearDefense, scan.NoRoom, scan.Good, scan.GoodOre,
			scan.GoodOwnLand, scan.Best.X, scan.Best.Y, scan.BestOre ? 1 : 0, now);

		Debug::Log("[NeuralAI] House %d beachhead log (TEMP) there now: yards %d, refineries %d, war factories %d, barracks %d, shipyards %d, "
			"defenses %d, power %d, other %d, frame %d.\n",
			pHouse->ArrayIndex, yardsThere, there[0], there[1], there[2], there[3], there[4], there[5], there[6], now);

		LogBeachheadTotals(pHouse->ArrayIndex, log, false);
		log.TotalsFrame = now;
	}

	// Once an AI tick of the house, after its transport operations. The rest of this file is called by
	// the rules it looks at.
	void UpdateBeachheadLog(HouseClass* pHouse)
	{
		auto const pLog = GetBeachheadLog(pHouse);

		if (!pLog)
			return;

		const BeachheadLogTimer timer { *pLog };

		if (pLog->HomeCell == CellStruct::Empty)
		{
			if (pHouse->ConYards.Count > 0 && pHouse->ConYards.GetItem(0))
				pLog->HomeCell = pHouse->ConYards.GetItem(0)->GetMapCoords();

			if (pLog->HomeCell == CellStruct::Empty)
				return;
		}

		UpdateBeachheadLogPacks(pHouse, *pLog);

		BeachheadLogEnemies enemies { pHouse };
		const int homeZone = BeachheadLogHomeZone(*pLog);
		const int now = Unsorted::CurrentFrame;

		pLog->Ticks++;

		// The land buildings are enough: the land of a naval one is that of the nearest of them.
		enemies.NoneThere = std::none_of(pHouse->Buildings.begin(), pHouse->Buildings.end(), [pHouse, homeZone, &enemies](BuildingClass* pBld)
			{
				return pBld && pBld->IsAlive && !pBld->InLimbo && pBld->Type && !pBld->Type->Naval
					&& IsBeachheadLogBuildingThere(pHouse, pBld, homeZone, enemies);
			});

		if (!enemies.NoneThere)
		{
			pLog->BaseThereTicks++;

			if (pLog->BaseThereFrame < 0)
				pLog->BaseThereFrame = now;
		}

		UpdateBeachheadLogYards(pHouse, *pLog, enemies, homeZone);
		UpdateBeachheadLogProducts(pHouse, *pLog, enemies, homeZone);

		// The primary factories, whichever rule chose them.
		for (auto const pBld : pHouse->Buildings)
		{
			if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || !pBld->IsPrimaryFactory
				|| (pBld->Type->Factory != AbstractType::UnitType && pBld->Type->Factory != AbstractType::InfantryType))
			{
				continue;
			}

			const size_t kind = pBld->Type->Factory == AbstractType::InfantryType ? 1 : (pBld->Type->Naval ? 2 : 0);
			const bool isThere = IsBeachheadLogBuildingThere(pHouse, pBld, homeZone, enemies);
			pLog->PrimaryTicks[kind]++;
			pLog->PrimaryThereTicks[kind] += isThere ? 1 : 0;

			if (pLog->PrimaryID[kind] == pBld->UniqueID)
				continue;

			pLog->PrimaryID[kind] = pBld->UniqueID;

			if (isThere && pLog->EventLines < BeachheadLogEventLines)
			{
				pLog->EventLines++;
				const CellStruct cell = pBld->GetMapCoords();
				Debug::Log("[NeuralAI] House %d beachhead log (TEMP): the primary %s is now %s %u at (%d,%d), on enemy land, frame %d.\n",
					pHouse->ArrayIndex, kind == 0 ? "war factory" : (kind == 1 ? "barracks" : "shipyard"), pBld->Type->ID, pBld->UniqueID,
					cell.X, cell.Y, now);
			}
		}

		ScanBeachheadLogSites(pHouse, *pLog, enemies, homeZone);

		// Apart from each other: no tick samples every house.
		if (now - pLog->SummaryFrame >= BeachheadLogFrames
			&& (pLog->SummaryFrame >= 0 || now >= pHouse->ArrayIndex * BeachheadLogHouseGap))
		{
			LogBeachheadSummary(pHouse, *pLog, enemies, homeZone);
		}
	}

} // namespace
