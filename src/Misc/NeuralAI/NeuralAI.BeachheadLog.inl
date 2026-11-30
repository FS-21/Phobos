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
		int SlotSamples { 0 };
		int SlotThereOthersWait { 0 };
		// Deployer types the house could ask for at the last look (-1: none yet).
		int PieceDefenses { -1 };
		int PieceFactories { -1 };
		int PieceFrame { -100000 };
		int SummaryFrame { -100000 };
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

	// A known enemy building: its cell, the zone of its ground (of this call only) and the reach of a
	// base defense in cells (0 for any other building).
	struct BeachheadLogEnemy
	{
		CellStruct Cell;
		int Zone;
		int Reach;
	};

	std::vector<BeachheadLogEnemy> CollectBeachheadLogEnemies(HouseClass* pHouse)
	{
		std::vector<BeachheadLogEnemy> enemies;

		for (auto const pBld : BuildingClass::Array)
		{
			if (!pBld || pBld->InLimbo || !pBld->IsAlive || !pBld->Owner || !pBld->Type || pBld->Type->Insignificant
				|| pBld->Type->InvisibleInGame || pBld->Owner == pHouse || pHouse->IsAlliedWith(pBld->Owner)
				|| pBld->Owner->IsNeutral() || !IsEnemyBuildingKnown(pHouse, pBld))
			{
				continue;
			}

			const int reach = pBld->Type->IsBaseDefense
				? (GroundRangeOf(pBld->Type) + Unsorted::LeptonsPerCell - 1) / Unsorted::LeptonsPerCell
				: 0;
			enemies.push_back({ pBld->GetMapCoords(), ObjectZone(pBld, MovementZone::Normal), reach });
		}

		return enemies;
	}

	int BeachheadLogHomeZone(const BeachheadLogState& log)
	{
		return log.HomeCell != CellStruct::Empty
			? MapClass::Instance.GetMovementZoneType(log.HomeCell, MovementZone::Normal, false)
			: -1;
	}

	// Ground other than the land of the first yard, with a known enemy building on it.
	bool IsBeachheadLogLand(int zone, int homeZone, const std::vector<BeachheadLogEnemy>& enemies)
	{
		return IsGroundZone(zone) && IsGroundZone(homeZone) && zone != homeZone
			&& std::any_of(enemies.begin(), enemies.end(), [zone](const BeachheadLogEnemy& enemy) { return enemy.Zone == zone; });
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

	bool IsBeachheadLogBuildingThere(HouseClass* pHouse, const BuildingClass* pBld, int homeZone, const std::vector<BeachheadLogEnemy>& enemies)
	{
		return !enemies.empty() && pBld && pBld->Type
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
		auto const enemies = CollectBeachheadLogEnemies(pHouse);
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

		auto const enemies = CollectBeachheadLogEnemies(pHouse);
		const int homeZone = BeachheadLogHomeZone(*pLog);

		if (!IsBeachheadLogBuildingThere(pHouse, pFactory, homeZone, enemies))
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
		auto const enemies = CollectBeachheadLogEnemies(pHouse);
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

		auto const enemies = CollectBeachheadLogEnemies(pHouse);
		const int homeZone = BeachheadLogHomeZone(*pLog);

		if (enemies.empty() || !IsBeachheadLogLand(BeachheadLogLandOf(pHouse, cell, pType->Naval, false), homeZone, enemies))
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
	// stands on such land while another yard has no refinery near. The scored pick may not be the final
	// one, the factory may be wanted elsewhere, and a yard without a refinery may have no field.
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
		int othersWithout = 0;

		if (slotYard != CellStruct::Empty)
		{
			auto const enemies = CollectBeachheadLogEnemies(pHouse);
			const int homeZone = BeachheadLogHomeZone(*pLog);
			slotThere = IsBeachheadLogLand(BeachheadLogLandOf(pHouse, slotYard, false, false), homeZone, enemies);
			pLog->SlotSamples++;

			if (slotThere)
			{
				for (auto const pYard : pHouse->Buildings)
				{
					if (!pYard || !pYard->IsAlive || pYard->InLimbo || !pYard->Type || !pYard->Type->ConstructionYard
						|| IsBeachheadLogBuildingThere(pHouse, pYard, homeZone, enemies))
					{
						continue;
					}

					const CellStruct yardCell = pYard->GetMapCoords();
					const int yardZone = ObjectZone(pYard, MovementZone::Normal);
					const bool hasOne = std::any_of(pHouse->Buildings.begin(), pHouse->Buildings.end(), [yardZone, &yardCell](BuildingClass* pBld)
						{
							return pBld && pBld->IsAlive && !pBld->InLimbo && pBld->Type
								&& BeachheadLogBuildingOf(pBld->Type) == BeachheadLogBuilding::Refinery
								&& pBld->GetMapCoords().DistanceFrom(yardCell) <= BeachheadLogYardCells
								&& ObjectZone(pBld, MovementZone::Normal) == yardZone;
						});

					othersWithout += hasOne ? 0 : 1;
				}

				pLog->SlotThereOthersWait += othersWithout > 0 ? 1 : 0;
			}
		}

		if ((!overRefinery && othersWithout == 0) || pLog->PickLines >= BeachheadLogPickLines)
			return;

		pLog->PickLines++;
		Debug::Log("[NeuralAI] House %d beachhead log (TEMP): factories wanted on other land %d, scored pick %s (%d), best refinery %s (%d); "
			"refinery slot yard (%d,%d) on enemy land %d, %d yards elsewhere with no refinery near, frame %d.\n",
			pHouse->ArrayIndex, factoriesWanted ? 1 : 0, pPick ? pPick->ID : "none", pPick ? pickScore : 0, pRefinery ? pRefinery->ID : "none",
			pRefinery ? refineryScore : 0, slotYard.X, slotYard.Y, slotThere ? 1 : 0, othersWithout, now);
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
	void ScanBeachheadLogSites(HouseClass* pHouse, BeachheadLogState& log, const std::vector<BeachheadLogEnemy>& enemies, int homeZone)
	{
		auto& scan = log.Scan;
		const int now = Unsorted::CurrentFrame;

		if (scan.Cursor < 0)
		{
			if (scan.StartFrame >= 0 && now - scan.StartFrame < BeachheadLogQuietFrames)
				return;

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

			for (auto const& enemy : enemies)
			{
				const double dist = enemy.Cell.DistanceFrom(cell);
				nearBuilding = nearBuilding || dist < BeachheadLogQuietCells;
				nearDefense = nearDefense || (enemy.Reach > 0 && dist <= enemy.Reach + BeachheadLogReachMargin);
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
	std::array<int, 4> CountBeachheadLogFields(HouseClass* pHouse, int homeZone, const std::vector<BeachheadLogEnemy>& enemies)
	{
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
				|| std::any_of(enemies.begin(), enemies.end(), [&isWithin](const BeachheadLogEnemy& enemy) { return isWithin(enemy.Cell, 12); }))
			{
				continue;
			}

			counts[(zone == homeZone ? 0 : 2) + (IsBeachheadLogCellKnown(field.Cell) ? 0 : 1)]++;
		}

		return counts;
	}

	// A sample of the house every BeachheadLogFrames: what a beachhead group would need to start, and what
	// the bases of today on an enemy's landmass did so far. The first line is printed when one of the
	// conditions changes too, the others only every BeachheadLogQuietFrames.
	void LogBeachheadSummary(HouseClass* pHouse, BeachheadLogState& log, const std::vector<BeachheadLogEnemy>& enemies, int homeZone)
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

		Debug::Log("[NeuralAI] House %d beachhead log (TEMP) units: on enemy land now: yards %d, refineries %d, war factories %d, barracks %d, "
			"shipyards %d, defenses %d, power %d, other %d; made there of all: MCVs %d/%d, harvesters %d/%d, refinery deployers %d/%d, "
			"other deployers %d/%d, carriers %d/%d, other %d/%d; products moved %d, to enemy land %d; ticks of the primary there: "
			"war factory %d/%d, barracks %d/%d, shipyard %d/%d, frame %d.\n",
			pHouse->ArrayIndex, yardsThere, there[0], there[1], there[2], there[3], there[4], there[5], there[6],
			log.MadeThere[0], log.Made[0], log.MadeThere[1], log.Made[1], log.MadeThere[2], log.Made[2], log.MadeThere[3], log.Made[3],
			log.MadeThere[4], log.Made[4], log.MadeThere[5], log.Made[5], log.Transfers, log.TransfersThere,
			log.PrimaryThereTicks[0], log.PrimaryTicks[0], log.PrimaryThereTicks[1], log.PrimaryTicks[1],
			log.PrimaryThereTicks[2], log.PrimaryTicks[2], now);

		Debug::Log("[NeuralAI] House %d beachhead log (TEMP) buildings: placed there of all: refineries %d/%d, war factories %d/%d, barracks %d/%d, "
			"shipyards %d/%d, defenses %d/%d, power %d/%d, other %d/%d; factory over a refinery in %d of %d picks; refinery slot there while "
			"another yard has none in %d of %d; ore samples %d, urgency hidden %d, shuttles kept from starting %d, ended %d; "
			"cost of the log %.3f ms in %d calls, worst %.3f ms, frame %d.\n",
			pHouse->ArrayIndex, log.PlacedThere[0], log.Placed[0], log.PlacedThere[1], log.Placed[1], log.PlacedThere[2], log.Placed[2],
			log.PlacedThere[3], log.Placed[3], log.PlacedThere[4], log.Placed[4], log.PlacedThere[5], log.Placed[5],
			log.PlacedThere[6], log.Placed[6], log.PickOverRefinery, log.PickSamples, log.SlotThereOthersWait, log.SlotSamples,
			log.OreSamples, log.OreHidesUrgent, log.OreShutsShuttle, log.OreEndsShuttle, log.TotalMs, log.Calls, log.MaxMs, now);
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

		auto const enemies = CollectBeachheadLogEnemies(pHouse);
		const int homeZone = BeachheadLogHomeZone(*pLog);
		const int now = Unsorted::CurrentFrame;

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

		if (!enemies.empty() || pLog->Scan.Cursor >= 0)
			ScanBeachheadLogSites(pHouse, *pLog, enemies, homeZone);

		// Apart from each other: no tick samples every house.
		if (now - pLog->SummaryFrame >= BeachheadLogFrames
			&& (pLog->SummaryFrame >= 0 || now >= pHouse->ArrayIndex * BeachheadLogHouseGap))
		{
			LogBeachheadSummary(pHouse, *pLog, enemies, homeZone);
		}
	}

} // namespace
