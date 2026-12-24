// NeuralAI.Transport.inl: Transport capability and move order helpers.
// Part of NeuralAI.cpp (included in order; one translation unit).

namespace
{
	// Only units with the actual Teleport locomotor (e.g. Chrono Legionnaire / Chrono Miner)
	// can teleport across terrain and water; mods often set Teleporter=yes on walking infantry
	// (e.g. cyborgs) for chrono-effect immunity without changing their Walk locomotor.
	bool IsTrueTeleporterType(const TechnoTypeClass* pType)
	{
		return pType && pType->Teleporter && pType->Locomotor == LocomotionClass::CLSIDs::Teleport;
	}

	// A unit that needs no transport over water or cliffs: amphibious, hovering, flying, burrowing,
	// teleporting, or a ship.
	bool CrossesWaterAlone(const TechnoTypeClass* pType)
	{
		if (!pType)
			return false;

		return pType->MovementZone == MovementZone::Amphibious || pType->MovementZone == MovementZone::AmphibiousDestroyer
			|| pType->MovementZone == MovementZone::AmphibiousCrusher || pType->MovementZone == MovementZone::Fly
			|| pType->MovementZone == MovementZone::Subterrannean || pType->MovementZone == MovementZone::Water
			|| pType->SpeedType == SpeedType::Hover || pType->SpeedType == SpeedType::Winged || pType->JumpJet
			|| IsTrueTeleporterType(pType) || pType->Naval;
	}

	bool IsAmphibiousOrAirTransport(const TechnoTypeClass* pType)
	{
		if (!pType || pType->Passengers < 4)
			return false;

		return pType->SpeedType == SpeedType::Hover || pType->SpeedType == SpeedType::Amphibious
			|| pType->SpeedType == SpeedType::FloatBeach || pType->SpeedType == SpeedType::Winged
			|| pType->MovementZone == MovementZone::Amphibious
			|| pType->MovementZone == MovementZone::AmphibiousDestroyer
			|| pType->MovementZone == MovementZone::AmphibiousCrusher || pType->MovementZone == MovementZone::Fly
			|| pType->MovementZone == MovementZone::Subterrannean || pType->JumpJet || pType->ConsideredAircraft;
	}

	// An armed, closed, non-amphibious/non-subterranean land APC (e.g. Soviet Flak Track HTK,
	// Passengers >= 3, OpenTopped=no): carries slow ground infantry at vehicle speed (both in waves
	// and as a point-to-point land taxi) and unloads them automatically upon combat contact.
	bool IsGroundCombatAPCType(const TechnoTypeClass* pType)
	{
		return pType && pType->WhatAmI() == AbstractType::UnitType && !pType->Naval
			&& !pType->OpenTopped && !pType->Gunner && pType->Passengers >= 3
			&& !IsAmphibiousOrAirTransport(pType) && pType->MovementZone != MovementZone::Subterrannean
			&& const_cast<TechnoTypeClass*>(pType)->GetWeapon(0) && const_cast<TechnoTypeClass*>(pType)->GetWeapon(0)->WeaponType
			&& !HasNoManualEnter(pType) && !HasNoManualUnload(pType);
	}

	// An amphibious/air/subterranean ground transport doubles as a land strike APC (engineer
	// or C4 insertion) whenever no water crossing needs it: it has no ferry trip in progress
	// and its house has no fresh ferry demand. Naval transports never do land strikes.
	bool IsTransportFreeForLandStrike(HouseClass* pHouse, UnitClass* pTrans)
	{
		if (!pHouse || !pTrans || !pTrans->Type)
			return false;

		if (!IsAmphibiousOrAirTransport(pTrans->Type))
			return true;

		if (pTrans->Type->Naval || FindFerryTrip(pTrans->UniqueID))
			return false;

		auto const& macro = GetMacroState(pHouse);

		if (macro.FerryDemandFrame >= 0 && Unsorted::CurrentFrame - macro.FerryDemandFrame <= 600)
		{
			for (int size = 1; size <= 15; ++size)
			{
				if (macro.FerryDemandSizeBySize[size] > 0)
					return false;
			}
		}

		return true;
	}

	// Type-level carryall rule, the one UnitExt::CarryallCanLift applies to a unit carrier: a vehicle
	// (not organic, naval or NonVehicle) whose type allows lifting (Carryall.Allowed), not listed in the
	// carrier's Carryall.IgnoreTypes, and within its size limit (Carryall.SizeLimit, and SizeLimit for
	// an aircraft carryall) unless the carrier lists it in Carryall.AllowTypes. Carryall.ExclusiveWithPassengers
	// depends on the carrier's passengers right now: the engine check covers it for unit carriers.
	bool CarryallTypeCanLiftType(const TechnoTypeClass* pCarryType, const TechnoTypeClass* pCargoType)
	{
		auto const pCargo = abstract_cast<const UnitTypeClass*>(pCargoType);

		if (!pCarryType || !pCargo || pCargo->Organic || pCargo->NonVehicle)
			return false;

		auto const pCargoExt = TechnoTypeExt::Fetch(pCargo);
		auto const pCarryExt = TechnoTypeExt::Fetch(pCarryType);

		// Both AircraftClass Carryalls (via Ares 0x416E37 CarryallCanLift + Phobos 0x4DDD66 / 0x419B1D water LZ hooks)
		// and Phobos UnitClass Jumpjet Carryalls (UnitExt::CarryallCanLift / CanCargoLandOnCell) can lift and drop
		// Naval=yes ships onto water subject to Carryall.Allowed, IgnoreTypes, SizeLimit and AllowTypes.

		if (pCargoExt && !pCargoExt->Carryall_Allowed.Get())
			return false;

		if (pCarryExt && pCarryExt->Carryall_IgnoreTypes.Contains(const_cast<UnitTypeClass*>(pCargo)))
			return false;

		if (pCarryExt && pCarryExt->Carryall_AllowTypes.Contains(const_cast<UnitTypeClass*>(pCargo)))
			return true;

		const int cargoSize = static_cast<int>(pCargo->TechnoTypeClass::Size);

		if (pCarryType->WhatAmI() == AbstractType::AircraftType && pCarryType->SizeLimit > 0
			&& cargoSize > static_cast<int>(pCarryType->SizeLimit))
		{
			return false;
		}

		return !(pCarryExt && pCarryExt->Carryall_SizeLimit.isset() && cargoSize > pCarryExt->Carryall_SizeLimit.Get());
	}

	// Finds a safe coastal/flank cell on a target island (matching
	// targetIslandZone) away from enemy turrets & units
	// Validates Carryall pickup against rulesmd.ini tags (Carryall.Allowed,
	// Carryall.SizeLimit, SizeLimit, Organic, Naval, NonVehicle) and engine
	// Action::Capture
	bool CanCarryallLiftUnit(AircraftClass* pCarryall, UnitClass* pUnit)
	{
		if (!pCarryall || !pUnit || pCarryall->InLimbo || !pCarryall->IsAlive || pUnit->InLimbo || !pUnit->IsAlive)
			return false;

		auto const pCarryType = pCarryall->Type;
		auto const pUnitType = pUnit->Type;
		if (!pCarryType || !pUnitType || !pCarryType->Carryall)
			return false;

		// A carryall lifts one vehicle; most carryall types leave Passengers unset (0), which
		// must not read as "no capacity" (that silently disabled every AI airlift).
		if (pCarryall->Passengers.NumPassengers >= std::max(1, static_cast<int>(pCarryType->Passengers)) || pUnit->IsOnCarryall
			|| pUnit->IsIronCurtained())
		{
			return false;
		}

		// Troops aboard and a slung vehicle exclude each other on this carrier.
		if (pCarryall->Passengers.NumPassengers > 0)
		{
			auto const pCarryTypeExt = TechnoTypeExt::Fetch(pCarryType);

			if (pCarryTypeExt && pCarryTypeExt->Carryall_ExclusiveWithPassengers)
				return false;
		}

		if (!CarryallTypeCanLiftType(pCarryType, pUnitType))
			return false;

		return !pUnit->Transporter;
	}

	// Whether the engine gives a carryall aircraft (pCarryall, or any) the ride now
	// (AircraftClass::Mission_Move_Carryall): the vehicle answers the link request only with a free radio
	// link or one to that carryall already, and turns the ride down while it unloads, deploys, is
	// tethered (a dock, a repair pad) or goes into a transport or a building. A ride turned down sends the
	// carryall back to Guard with no destination.
	bool CarryallRideAccepted(UnitClass* pUnit, const TechnoClass* pCarryall = nullptr)
	{
		const bool linkedToCarryall = pCarryall && pUnit->ContainsLink(pCarryall);

		if (!linkedToCarryall && (pUnit->IsTether || !pUnit->HasFreeLink()))
			return false;

		return !pUnit->IsDeploying && pUnit->CurrentMission != Mission::Unload && pUnit->CurrentMission != Mission::Enter
			&& pUnit->QueuedMission != Mission::Enter;
	}

	// Whether a pickup of the vehicle went wrong lately (AirliftRefusedUntil).
	bool IsAirliftRefused(const UnitClass* pUnit)
	{
		auto const itRefused = AirliftRefusedUntil.find(pUnit->UniqueID);

		return itRefused != AirliftRefusedUntil.end() && Unsorted::CurrentFrame < itRefused->second
			&& itRefused->second - Unsorted::CurrentFrame <= CarryallRefusedPickupFrames;
	}

	// Can a transport of this type carry something between these two cells? One that flies or
	// burrows goes anywhere. One that rides land and water needs both ends within the ground and
	// water it covers itself (one zone of its own movement), so a hovercraft is not asked to get
	// past a cliff that only a flyer or a carryall crosses. Ships keep their own shore logic.
	bool CanTransportTypeLink(const TechnoTypeClass* pTransType, const CellStruct& from, const CellStruct& to)
	{
		if (!pTransType)
			return false;

		const MovementZone zone = pTransType->MovementZone;

		if (zone != MovementZone::Amphibious && zone != MovementZone::AmphibiousCrusher && zone != MovementZone::AmphibiousDestroyer)
			return true;

		if (pTransType->JumpJet || pTransType->ConsideredAircraft)
			return true;

		const int fromZone = MapClass::Instance.GetMovementZoneType(from, zone, false);
		const int toZone = MapClass::Instance.GetMovementZoneType(to, zone, false);

		return fromZone >= 0 && fromZone == toZone;
	}

	// Can a transport of this type come to `at` from where the house builds it? Only one that rides
	// land and water can be shut out (CanTransportTypeLink): built at a naval yard on water that no
	// beach joins to the ground of `at`, it never gets there (user, 2026-11-18, Fort Urban Square: the
	// shores are walls, the hovercraft stayed by its yard all match while 12 back doors waited for
	// it). With no factory of the house for it yet, nothing tells: true.
	bool CanTransportTypeComeTo(HouseClass* pHouse, const TechnoTypeClass* pTransType, const CellStruct& at)
	{
		if (!pHouse || !pTransType)
			return false;

		const MovementZone zone = pTransType->MovementZone;

		if ((zone != MovementZone::Amphibious && zone != MovementZone::AmphibiousCrusher && zone != MovementZone::AmphibiousDestroyer)
			|| pTransType->JumpJet || pTransType->ConsideredAircraft)
		{
			return true;
		}

		const int atZone = MapClass::Instance.GetMovementZoneType(at, zone, false);

		if (atZone < 0)
			return false;

		bool anyFactory = false;

		for (auto const pBld : pHouse->Buildings)
		{
			auto const pType = pBld ? pBld->Type : nullptr;

			if (!pType || !pBld->IsAlive || pBld->InLimbo || pType->Factory != AbstractType::UnitType || pType->Naval != pTransType->Naval)
				continue;

			anyFactory = true;
			const CellStruct topLeft = pBld->GetMapCoords();
			const int width = pType->GetFoundationWidth();
			const int height = pType->GetFoundationHeight(false);

			for (int dy = -2; dy < height + 2; ++dy)
			{
				for (int dx = -2; dx < width + 2; ++dx)
				{
					if (dx >= 0 && dx < width && dy >= 0 && dy < height)
						continue;

					const CellStruct cell { static_cast<short>(topLeft.X + dx), static_cast<short>(topLeft.Y + dy) };

					if (MapClass::Instance.CoordinatesLegal(cell) && MapClass::Instance.GetMovementZoneType(cell, zone, false) == atZone)
						return true;
				}
			}
		}

		return !anyFactory;
	}

	// One question for "can the house carry this across" (rule consolidation, case 4): the cargo type
	// (null: anything of size 1 that rides inside a transport), the two cells (with CarryLink), who may
	// answer and what a transport must do. Owned units, owned aircraft, unit types, then aircraft types,
	// each in array order; the first yes answers. It only reads.
	// Sources: CarryOwned, the house's own (any job, any health); CarryBuildableNow, a type with a
	// factory of its kind now and its prerequisites met; CarrySide, a unit type of the house's side with
	// a factory of its kind or a construction yard; CarryPrereqOnly, a type with its prerequisites met,
	// no factory needed.
	// Rules: CarrySlingUnit, a unit carryall that lifts the cargo counts; CarrySlingAir, a carryall
	// aircraft that lifts it; CarryAirHolds, an aircraft that seats it; CarryLink, a unit hold makes the
	// crossing (CanTransportTypeLink); CarryOwnedComes, an owned unit hold links where it stands to From;
	// CarryBuiltComes, a buildable unit type comes to From (CanTransportTypeComeTo); CarryAloneIsYes, a
	// cargo that crosses water on its own answers yes; CarryTechCap10, TechLevel 10 at most;
	// CarryOwnedNoStrayCargo, an owned transport with cargo counts only while an operation holds it;
	// CarryNoGunner, a unit hold with a gunner does not count; CarryNoSeat, no seat test;
	// CarryAnyFlyerIsYes, a flying hold answers yes before any link, and so does an aircraft that is a
	// carryall or has passengers.
	// SeatSize: the seat the cargo needs when there is no cargo type (0: the cargo's size, or 1).
	enum CarrySource : unsigned
	{
		CarryOwned = 1u << 0,
		CarryBuildableNow = 1u << 1,
		CarrySide = 1u << 2,
		CarryPrereqOnly = 1u << 3,
		CarryNotOwned = 1u << 4
	};

	enum CarryRule : unsigned
	{
		CarrySlingUnit = 1u << 0,
		CarrySlingAir = 1u << 1,
		CarryAirHolds = 1u << 2,
		CarryLink = 1u << 3,
		CarryOwnedComes = 1u << 4,
		CarryBuiltComes = 1u << 5,
		CarryAloneIsYes = 1u << 6,
		CarryTechCap10 = 1u << 7,
		CarryOwnedNoStrayCargo = 1u << 8,
		CarryNoGunner = 1u << 9,
		CarryNoSeat = 1u << 10,
		CarryAnyFlyerIsYes = 1u << 11
	};

	struct CarryQuery
	{
		const TechnoTypeClass* Cargo { nullptr };
		int SeatSize { 0 };
		CellStruct From { CellStruct::Empty };
		CellStruct To { CellStruct::Empty };
		unsigned Sources { 0 };
		unsigned Rules { 0 };
	};

	bool CanHouseCarry(HouseClass* pHouse, const CarryQuery& query)
	{
		if (!pHouse)
			return false;

		auto const pCargo = query.Cargo;
		const unsigned sources = query.Sources;
		const unsigned rules = query.Rules;

		if ((rules & CarryAloneIsYes) && CrossesWaterAlone(pCargo))
		{
			return true;
		}

		const int passSize = query.SeatSize > 0 ? query.SeatSize : (pCargo ? std::max(1, static_cast<int>(pCargo->Size)) : 1);
		auto const pCargoUnit = pCargo ? abstract_cast<const UnitTypeClass*>(pCargo) : nullptr;
		auto const pCargoExt = pCargo ? TechnoTypeExt::Fetch(pCargo) : nullptr;
		const bool liftable = pCargoUnit && !pCargoUnit->Organic && !pCargoUnit->Naval && !pCargoUnit->NonVehicle
			&& (!pCargoExt || pCargoExt->Carryall_Allowed.Get());

		auto const seats = [passSize, rules](const TechnoTypeClass* pType)
		{
			return (rules & CarryNoSeat) || (static_cast<int>(pType->SizeLimit) >= passSize && pType->Passengers >= passSize);
		};

		auto const flies = [](const TechnoTypeClass* pType)
		{
			return pType->WhatAmI() == AbstractType::AircraftType || pType->JumpJet || pType->ConsideredAircraft
				|| pType->MovementZone == MovementZone::Fly;
		};

		auto const holds = [&](const TechnoTypeClass* pType)
		{
			return IsAmphibiousOrAirTransport(pType) && seats(pType) && (!(rules & CarryNoGunner) || !pType->Gunner)
				&& (((rules & CarryAnyFlyerIsYes) && flies(pType)) || !(rules & CarryLink)
					|| CanTransportTypeLink(pType, query.From, query.To));
		};

		auto const unitSlings = [&](const TechnoTypeClass* pType)
		{
			auto const pTypeExt = TechnoTypeExt::Fetch(pType);

			return (rules & CarrySlingUnit) && pTypeExt && pTypeExt->Carryall && liftable && CarryallTypeCanLiftType(pType, pCargo);
		};

		auto const airAnswers = [&](const AircraftTypeClass* pType)
		{
			if ((rules & CarryAnyFlyerIsYes) && (pType->Carryall || pType->Passengers > 0))
				return true;

			return pType->Carryall ? ((rules & CarrySlingAir) && liftable && CarryallTypeCanLiftType(pType, pCargo))
				: ((rules & CarryAirHolds) && seats(pType));
		};

		auto const levelAllowed = [&](const TechnoTypeClass* pType)
		{
			return pType->TechLevel >= 0 && (!(rules & CarryTechCap10) || pType->TechLevel <= 10) && pType->TechLevel <= pHouse->TechLevel;
		};

		auto const strayCargo = [&](const FootClass* pFoot)
		{
			return (rules & CarryOwnedNoStrayCargo) && pFoot->Passengers.NumPassengers > 0 && !IsInTransportOp(pHouse, pFoot->UniqueID);
		};

		if (sources & CarryOwned)
		{
			for (auto const pUnit : UnitClass::Array)
			{
				if (!pUnit || pUnit->Owner != pHouse || pUnit->InLimbo || !pUnit->IsAlive || !pUnit->Type || strayCargo(pUnit))
					continue;

				auto const pType = pUnit->Type;

				// A transport no operation would take now (under OpTransportMinHealth, or docked at a building)
				// is none that comes (match #12347: an operation waited 9000 frames for two such).
				const bool unfitTransport = pUnit->GetHealthPercentage() < OpTransportMinHealth
					|| abstract_cast<BuildingClass*>(pUnit->GetNthLink(0)) != nullptr;

				if (holds(pType) && !unfitTransport
					&& (!(rules & CarryOwnedComes) || CanTransportTypeLink(pType, pUnit->GetMapCoords(), query.From)))
				{
					return true;
				}

				if (unitSlings(pType))
					return true;
			}

			for (auto const pAir : AircraftClass::Array)
			{
				if (!pAir || pAir->Owner != pHouse || pAir->InLimbo || !pAir->IsAlive || !pAir->Type || strayCargo(pAir))
					continue;

				if (airAnswers(pAir->Type))
					return true;
			}
		}

		const unsigned int sideBit = (pHouse->Type && pHouse->Type->ArrayIndex >= 0 && pHouse->Type->ArrayIndex < 32)
			? (1u << pHouse->Type->ArrayIndex) : 0u;

		if (sources & (CarryBuildableNow | CarrySide | CarryPrereqOnly))
		{
			for (auto const pType : UnitTypeClass::Array)
			{
				if (!pType || !levelAllowed(pType))
					continue;

				const bool carries = holds(pType) || unitSlings(pType);

				if (!carries)
					continue;

				if ((sources & CarryPrereqOnly) && HouseExt::PrerequisitesMet(pHouse, pType))
					return true;

				const bool hasFactoryNow = pType->Naval ? (pHouse->NumShipyards > 0) : (pHouse->NumWarFactories > 0);

				if ((sources & CarryBuildableNow) && hasFactoryNow && HouseExt::PrerequisitesMet(pHouse, pType)
					&& (!(rules & CarryBuiltComes) || CanTransportTypeComeTo(pHouse, pType, query.From)))
				{
					return true;
				}

				if ((sources & CarrySide) && sideBit != 0u && pType->InOwners(sideBit) && (hasFactoryNow || pHouse->NumConYards > 0))
					return true;
			}
		}

		if ((sources & CarryPrereqOnly) || ((sources & CarryBuildableNow) && (pHouse->NumAirpads > 0 || pHouse->NumWarFactories > 0)))
		{
			for (auto const pType : AircraftTypeClass::Array)
			{
				if (pType && levelAllowed(pType) && airAnswers(pType) && HouseExt::PrerequisitesMet(pHouse, pType))
					return true;
			}
		}

		return false;
	}

	// The transport types of the house's side (InOwners) that hold the cargo by the rules of the query
	// (the seat, CarryNoGunner, CarryLink, CarryBuiltComes, CarryAirHolds for aircraft that are no
	// carryalls), TechLevel allowed, none of them owned with CarryNotOwned: unit types in array order,
	// then aircraft types. No factory or base is needed. It only reads.
	template <typename Fn>
	void ForEachCarrierType(HouseClass* pHouse, const CarryQuery& query, Fn&& fn)
	{
		if (!pHouse || !pHouse->Type || pHouse->Type->ArrayIndex < 0 || pHouse->Type->ArrayIndex >= 32)
			return;

		const unsigned int sideBit = 1u << pHouse->Type->ArrayIndex;
		const unsigned rules = query.Rules;
		const int passSize = query.SeatSize > 0 ? query.SeatSize
			: (query.Cargo ? std::max(1, static_cast<int>(query.Cargo->Size)) : 1);

		auto const passes = [&](const TechnoTypeClass* pType)
		{
			return pType->TechLevel >= 0 && (!(rules & CarryTechCap10) || pType->TechLevel <= 10) && pType->TechLevel <= pHouse->TechLevel
				&& pType->InOwners(sideBit) && pType->Passengers >= passSize && static_cast<int>(pType->SizeLimit) >= passSize
				&& (!(query.Sources & CarryNotOwned) || pHouse->CountOwnedNow(pType) == 0)
				&& (!(rules & CarryLink) || CanTransportTypeLink(pType, query.From, query.To))
				&& (!(rules & CarryBuiltComes) || CanTransportTypeComeTo(pHouse, pType, query.From));
		};

		for (auto const pType : UnitTypeClass::Array)
		{
			if (pType && IsAmphibiousOrAirTransport(pType) && (!(rules & CarryNoGunner) || !pType->Gunner) && passes(pType))
				fn(pType);
		}

		if (!(rules & CarryAirHolds))
			return;

		for (auto const pType : AircraftTypeClass::Array)
		{
			if (pType && !pType->Carryall && pType->Passengers > 0 && passes(pType))
				fn(pType);
		}
	}

	// With both cells given, only transports that can make that very crossing count
	// (CanTransportTypeLink): the unit's cell and the landing on the ground it wants to reach.
	// With no foot type, any cargo that rides inside a transport (size 1, not slung by a carryall):
	// whether the house can put anything at all on that ground.
	// buildableNow: only transports it owns or can build now count, not those of its side that it
	// may build once it has the prerequisites (an operation waits for a transport that comes now),
	// and not the sling of a unit carryall (an operation seats a unit in its bay only, GetOpCarrier).
	// It asks CanHouseCarry (checked against the old body over the batch of 2026-11-19, 12:50).
	bool CanHouseFerryTypeAcrossWater(HouseClass* pHouse, const TechnoTypeClass* pFootType, const CellStruct* pFrom = nullptr,
		const CellStruct* pTo = nullptr, bool buildableNow = false)
	{
		const bool cells = pFrom && pTo;
		CarryQuery query {};
		query.Cargo = pFootType;
		query.From = cells ? *pFrom : CellStruct::Empty;
		query.To = cells ? *pTo : CellStruct::Empty;
		query.Sources = CarryOwned | CarryBuildableNow | (buildableNow ? 0u : CarrySide);
		query.Rules = CarrySlingAir | CarryAirHolds | CarryTechCap10 | CarryAloneIsYes | (buildableNow ? 0u : CarrySlingUnit)
			| (cells ? CarryLink : 0u);

		return CanHouseCarry(pHouse, query);
	}

	// Can the house carry a unit of this type from `from` to `to` now: a transport it owns, or can build
	// now, with a seat for it (or a carryall aircraft that lifts it), that links the two cells
	// (CanTransportTypeLink) and comes to `from`, from where it stands or from where the house builds it
	// (CanTransportTypeComeTo). The back door asks it for each member of its team, and an operation that
	// no transport takes asks it for its staging cell (OpNoReachFrames). The sling of a unit carryall
	// does not count: an operation seats a unit in its bay only (GetOpCarrier), and one that waited for
	// a vehicle it could not seat held it OpNoTransportFrames. An owned transport with cargo that no
	// operation holds (the old ferry loader's) does not count either (user approved, 2026-11-19, P3:
	// two operations waited OpNoTransportFrames for the one loaded transport of their house).
	// It asks CanHouseCarry.
	bool CanHouseCarryNow(HouseClass* pHouse, const TechnoTypeClass* pFootType, const CellStruct& from, const CellStruct& to)
	{
		if (!pFootType)
			return false;

		CarryQuery query {};
		query.Cargo = pFootType;
		query.From = from;
		query.To = to;
		query.Sources = CarryOwned | CarryBuildableNow;
		query.Rules = CarrySlingAir | CarryAirHolds | CarryTechCap10 | CarryLink | CarryOwnedComes | CarryBuiltComes
			| CarryOwnedNoStrayCargo;

		return CanHouseCarry(pHouse, query);
	}

	bool CanHouseCarryWithOwnedTransport(HouseClass* pHouse, const TechnoTypeClass* pFootType, const CellStruct& from, const CellStruct& to)
	{
		if (!pFootType)
			return false;

		CarryQuery query {};
		query.Cargo = pFootType;
		query.From = from;
		query.To = to;
		query.Sources = CarryOwned;
		query.Rules = CarrySlingAir | CarryAirHolds | CarryLink | CarryOwnedComes | CarryOwnedNoStrayCargo;

		return CanHouseCarry(pHouse, query);
	}

	// A crossing our units wait for and no transport the house owns makes: the passenger transport
	// types of its side that would make it (CanTransportTypeLink, a seat for the unit) and that it
	// owns none of are noted for the production. It builds the buildings they still lack and then one
	// of them (user: "make the AI build the tech center when it needs it"). Kept CrossingNeedFrames
	// after the last wait. Never a type that cannot come to `from` from where the house builds it
	// (CanTransportTypeComeTo): built, it would never take anyone.
	void NoteCrossingNeed(HouseClass* pHouse, const CellStruct& from, const CellStruct& to, int passSize)
	{
		if (!pHouse || !pHouse->Type || from == CellStruct::Empty || to == CellStruct::Empty)
			return;

		const int typeIndex = pHouse->Type->ArrayIndex;

		if (typeIndex < 0 || typeIndex >= 32)
			return;

		auto& macro = GetMacroState(pHouse);
		const int now = Unsorted::CurrentFrame;

		if (macro.CrossingNeedFrame < 0 || now < macro.CrossingNeedFrame || now - macro.CrossingNeedFrame > CrossingNeedFrames)
			macro.CrossingNeedTypes.clear();

		macro.CrossingNeedFrame = now;
		passSize = std::max(1, passSize);

		CarryQuery query {};
		query.SeatSize = passSize;
		query.From = from;
		query.To = to;
		query.Sources = CarrySide | CarryNotOwned;
		query.Rules = CarryNoGunner | CarryAirHolds | CarryLink | CarryBuiltComes;

		ForEachCarrierType(pHouse, query, [&macro](const TechnoTypeClass* pType)
			{
				if (std::find(macro.CrossingNeedTypes.begin(), macro.CrossingNeedTypes.end(), pType) == macro.CrossingNeedTypes.end())
					macro.CrossingNeedTypes.push_back(pType);
			});
	}

	// Can the house put anything on the ground of `to` from `from` with a transport it owns or can
	// build? Ground that fails is no island to colonize or ferry to: it is not reached at all.
	bool CanHouseReachGroundByTransport(HouseClass* pHouse, const CellStruct& from, const CellStruct& to)
	{
		return CanHouseFerryTypeAcrossWater(pHouse, nullptr, &from, &to);
	}

	// Issues a Move only when it actually changes the order. Every new destination makes
	// the engine re-path and resets its blockage escalation (FootClass::Assign_Destination:
	// IsToPathAroundBlockage / BlockagePathDelay), so units jammed behind others never learn
	// to path around them; and moving infantry stop and re-path on ANY destination, even
	// the same one (InfantryClass::Assign_Destination, 0x51ABB7..0x51ABCC: Stop_Driver
	// unless in Attack with the same target). Vehicles ignore an identical destination
	// (UnitClass::Assign_Destination, 0x741A80). keepWithinCells adds hysteresis: a freshly
	// recomputed cell close to the one the unit is already heading to (e.g. a landing
	// beach re-scored by occupancy) keeps the current order instead of zig-zagging.
	// Ships (water-only movement): a destination outside their water body, e.g. a land cell on the
	// enemy's coast, can never be reached; the pathfinder gives up and the ship freezes in Guard.
	// Returns the nearest cell of the ship's own zone within 12 cells of the target (nullptr when
	// the target is fine, the unit is not water-only, or nothing is found).
	CellClass* NearestReachableNavalCell(FootClass* pFoot, const CellStruct& target)
	{
		auto const pType = pFoot ? pFoot->GetTechnoType() : nullptr;

		if (!pType || (pType->MovementZone != MovementZone::Water && pType->MovementZone != MovementZone::WaterBeach))
			return nullptr;

		const int ownZone = ObjectZone(pFoot, pType->MovementZone);

		if (ownZone < 0 || MapClass::Instance.GetMovementZoneType(target, pType->MovementZone, false) == ownZone)
			return nullptr;

		// Up to 32 cells: a wave target deep inland (12 was too short) left ships with a land cell
		// they could never reach, so their attack-move stalled and was sent again in a loop.
		for (int r = 1; r <= 32; ++r)
		{
			CellClass* pBest = nullptr;
			int bestDist = INT_MAX;

			for (int dy = -r; dy <= r; ++dy)
			{
				for (int dx = -r; dx <= r; ++dx)
				{
					if (std::abs(dx) != r && std::abs(dy) != r)
						continue;

					const CellStruct c { static_cast<short>(target.X + dx), static_cast<short>(target.Y + dy) };
					auto const pCell = MapClass::Instance.TryGetCellAt(c);

					if (!pCell || MapClass::Instance.GetMovementZoneType(c, pType->MovementZone, false) != ownZone)
						continue;

					const int d = dx * dx + dy * dy;

					if (d < bestDist)
					{
						bestDist = d;
						pBest = pCell;
					}
				}
			}

			if (pBest)
				return pBest;
		}

		return nullptr;
	}

	// A ship (water-only movement) cannot shell a target farther from the nearest water of its own
	// sea than its weapon reaches. An attack order on such a target leaves it standing: it can
	// neither get closer nor fire, the stuck watchdog drops the order and its owner logic gives it
	// again (destroyers sent at buildings 9 to 21 cells inland).
	bool IsOutOfNavalReach(FootClass* pFoot, const CellStruct& target, int rangeLeptons)
	{
		auto const pType = pFoot ? pFoot->GetTechnoType() : nullptr;

		if (!pType || (pType->MovementZone != MovementZone::Water && pType->MovementZone != MovementZone::WaterBeach))
			return false;

		const int ownZone = ObjectZone(pFoot, pType->MovementZone);

		if (ownZone < 0 || MapClass::Instance.GetMovementZoneType(target, pType->MovementZone, false) == ownZone)
			return false;

		auto const pShore = NearestReachableNavalCell(pFoot, target);

		return !pShore || pShore->MapCoords.DistanceFrom(target) * Unsorted::LeptonsPerCell > rangeLeptons;
	}

	// A unit that moves only on water (a ship; not an amphibious unit, a hover or a flyer).
	bool IsWaterBound(const TechnoTypeClass* pType)
	{
		return pType && (pType->MovementZone == MovementZone::Water || pType->MovementZone == MovementZone::WaterBeach);
	}

	// The nearest cell of one water zone (a ship's sea) to a cell: its distance in cells and its height
	// level. Cells is NavalShoreSearchCells + 1 when none lies within NavalShoreSearchCells. The answers of
	// a movement zone are kept until its zones are numbered anew (ZoneNumberingMark).
	struct NavalShore
	{
		float Cells { 0.0f };
		int Level { 0 };
	};

	// TEMP diagnostic (zone numbers, 2026-11-30): the search and the reach test apart from the cache, to
	// check the kept answers when the numbers change.
	NavalShore FindNavalShore(const CellStruct& cell, MovementZone movementZone, int zone)
	{
		NavalShore shore { static_cast<float>(NavalShoreSearchCells + 1), 0 };

		for (int r = 0; r <= NavalShoreSearchCells && r < shore.Cells; ++r)
		{
			for (int dy = -r; dy <= r; ++dy)
			{
				for (int dx = -r; dx <= r; ++dx)
				{
					if (std::max(std::abs(dx), std::abs(dy)) != r)
						continue;

					const CellStruct c { static_cast<short>(cell.X + dx), static_cast<short>(cell.Y + dy) };
					auto const pShoreCell = MapClass::Instance.TryGetCellAt(c);

					if (!pShoreCell || MapClass::Instance.GetMovementZoneType(c, movementZone, false) != zone)
						continue;

					const float d = static_cast<float>(std::sqrt(static_cast<double>(dx * dx + dy * dy)));

					if (d < shore.Cells)
					{
						shore.Cells = d;
						shore.Level = pShoreCell->Level;
					}
				}
			}
		}

		return shore;
	}

	bool IsShoreWithinReach(const NavalShore& shore, const CellStruct& target, int reachLeptons)
	{
		if (shore.Cells > NavalShoreSearchCells)
			return false;

		auto const pTargetCell = MapClass::Instance.TryGetCellAt(target);
		const double flat = shore.Cells * Unsorted::LeptonsPerCell;
		const double rise = pTargetCell ? std::max(0, pTargetCell->Level - shore.Level) * Unsorted::LevelHeight : 0.0;

		return std::sqrt(flat * flat + rise * rise) + NavalReachMarginLeptons <= reachLeptons;
	}

	NavalShore NearestNavalShore(const CellStruct& cell, MovementZone movementZone, int zone, int askedReach = 0)
	{
		struct KeptShores
		{
			ZoneNumberingMark Mark {};
			std::unordered_map<unsigned long long, NavalShore> Shores {};
			std::unordered_map<unsigned long long, int> Reaches {}; // TEMP diagnostic: the last reach asked for
		};

		static std::map<MovementZone, KeptShores> keptShores;
		auto& kept = keptShores[movementZone];
		auto& cache = kept.Shores;
		const ZoneNumberingMark oldMark = kept.Mark; // TEMP diagnostic
		const bool dropped = kept.Mark.Renew(movementZone);

		// TEMP diagnostic (zone numbers, 2026-11-30): how many of the kept answers are wrong under the new
		// numbers, and how many of those change a reach test that was asked for.
		if (AreZonesRenumbered(oldMark, kept.Mark) && !cache.empty())
		{
			constexpr int CheckedAnswers = 32;
			int checkedAnswers = 0;
			int wrongAnswers = 0;
			int changedReaches = 0;
			CellStruct firstWrong = CellStruct::Empty;
			int firstZone = -1;
			float firstKept = 0.0f;
			float firstNow = 0.0f;

			for (auto const& [oldKey, oldShore] : cache)
			{
				if (checkedAnswers >= CheckedAnswers)
					break;

				checkedAnswers++;
				const CellStruct oldCell { static_cast<short>((oldKey >> 10) & 0x3FFu), static_cast<short>(oldKey & 0x3FFu) };
				const int oldZone = static_cast<int>(static_cast<unsigned int>(oldKey >> 20));
				const NavalShore newShore = FindNavalShore(oldCell, movementZone, oldZone);

				if (newShore.Cells == oldShore.Cells && newShore.Level == oldShore.Level)
					continue;

				if (++wrongAnswers == 1)
				{
					firstWrong = oldCell;
					firstZone = oldZone;
					firstKept = oldShore.Cells;
					firstNow = newShore.Cells;
				}

				auto const itReach = kept.Reaches.find(oldKey);

				if (itReach != kept.Reaches.end()
					&& IsShoreWithinReach(oldShore, oldCell, itReach->second) != IsShoreWithinReach(newShore, oldCell, itReach->second))
				{
					changedReaches++;
				}
			}

			Debug::Log("[NeuralAI] TEMP naval shores: movement zone %d, %s (drop %d of that kind), %d kept, %d checked, %d wrong now, "
				"%d of them change a reach, first (%d,%d) zone %d from %.1f to %.1f cells, frame %d.\n", static_cast<int>(movementZone),
				ZoneDropKindName(oldMark, kept.Mark), CountZoneDrop(0, oldMark, kept.Mark), static_cast<int>(cache.size()),
				checkedAnswers, wrongAnswers, changedReaches, firstWrong.X, firstWrong.Y, firstZone, firstKept, firstNow,
				Unsorted::CurrentFrame);
		}

		if (dropped || cache.size() > 65536)
		{
			cache.clear();
			kept.Reaches.clear();
		}

		const unsigned long long key = (static_cast<unsigned long long>(static_cast<unsigned int>(zone)) << 20)
			| (static_cast<unsigned long long>(static_cast<unsigned short>(cell.X) & 0x3FFu) << 10)
			| static_cast<unsigned long long>(static_cast<unsigned short>(cell.Y) & 0x3FFu);

		if (askedReach > 0)
			kept.Reaches[key] = askedReach;

		if (auto const it = cache.find(key); it != cache.end())
			return it->second;

		const NavalShore shore = FindNavalShore(cell, movementZone, zone);
		cache.emplace(key, shore);

		return shore;
	}

	// The reach of a weapon against a building as the engine measures it (TechnoTypeClass::In_Range,
	// from the shooter's center to the building's): a third of a cell short of its Range and, for a
	// shot that does not arc, a quarter cell more per cell of the footprint's width and height.
	int WeaponReachAgainst(const WeaponTypeClass* pWeapon, const BuildingTypeClass* pBldType)
	{
		if (!pWeapon)
			return 0;

		int reach = pWeapon->Range - Unsorted::LeptonsPerCell / 3;

		if (pBldType && !(pWeapon->Projectile && pWeapon->Projectile->Arcing))
			reach += (pBldType->GetFoundationWidth() + pBldType->GetFoundationHeight(false)) * (Unsorted::LeptonsPerCell / 4);

		return reach;
	}

	// How far a unit hits land from where it stands, in leptons: its longest gun that hits land
	// (WeaponReachAgainst the building when one is given), NavalSpawnerReachCells when its only land
	// weapon is its aircraft (pOnlyAircraft tells it), 0 when nothing of it hits land.
	int NavalLandReach(const TechnoTypeClass* pType, const BuildingTypeClass* pBldType, bool* pOnlyAircraft = nullptr)
	{
		int reach = 0;
		bool spawner = false;

		if (pOnlyAircraft)
			*pOnlyAircraft = false;

		for (int i = 0; pType && i < 2; ++i)
		{
			auto const pWeapon = pType->GetWeapon(static_cast<size_t>(i), false).WeaponType;

			if (!pWeapon || !LandTargetingAllows(pType, i))
				continue;

			if (pWeapon->Spawner)
				spawner = true;
			else if (pWeapon->Damage > 0 && (!pWeapon->Projectile || pWeapon->Projectile->AG))
				reach = std::max(reach, WeaponReachAgainst(pWeapon, pBldType));
		}

		if (reach <= 0 && spawner)
		{
			reach = NavalSpawnerReachCells * Unsorted::LeptonsPerCell;

			if (pOnlyAircraft)
				*pOnlyAircraft = true;
		}

		return reach;
	}

	// A warship that shells the coast from afar (NavalLandReach): with aircraft as its only land weapon,
	// or a gun of 10 cells or more. A gun that hits land is what a ship shells with, whatever else it
	// launches: a destroyer with an anti-submarine plane is no carrier. pReach gets the reach on the
	// scale of a weapon's Range.
	bool IsLongRangeSiegeShipType(const TechnoTypeClass* pType, int* pReach = nullptr)
	{
		bool onlyAircraft = false;
		const int reach = NavalLandReach(pType, nullptr, &onlyAircraft);
		const int range = (reach > 0 && !onlyAircraft) ? reach + Unsorted::LeptonsPerCell / 3 : reach;

		if (pReach)
			*pReach = range;

		return onlyAircraft || range >= 10 * Unsorted::LeptonsPerCell;
	}

	int AntiAirRangeCells(TechnoTypeClass* pType);

	// Weapons that hit under water: they sink submarines.
	bool HitsUnderwaterType(const TechnoTypeClass* pType)
	{
		const auto targeting = pType->NavalTargeting;

		return targeting == NavalTargetingType::Underwater_Secondary || targeting == NavalTargetingType::Underwater_Only
			|| targeting == NavalTargetingType::Organic_Secondary;
	}

	// The NavalAbility bits of a warship, read off its type and off the one it deploys into
	// (GetConvertDeployTargetType): a ship can fight on the surface and hide as a submarine.
	int NavalAbilitiesOf(const TechnoTypeClass* pType)
	{
		int abilities = 0;

		for (auto const pForm : { pType, static_cast<const TechnoTypeClass*>(GetConvertDeployTargetType(pType)) })
		{
			if (!pForm)
				continue;

			if (IsLongRangeSiegeShipType(pForm))
				abilities |= NavalAbility::ShellsFromAfar;

			if (NavalLandReach(pForm, nullptr) > 0)
				abilities |= NavalAbility::HitsLand;

			if (AntiAirRangeCells(const_cast<TechnoTypeClass*>(pForm)) > 0)
				abilities |= NavalAbility::HitsAir;

			if (HitsUnderwaterType(pForm))
				abilities |= NavalAbility::HitsUnderwater;

			if (pForm->Underwater)
				abilities |= NavalAbility::GoesUnderwater;
		}

		return abilities;
	}

	// Does a shot of reachLeptons from the nearest water of one sea get to a land cell? Height counts:
	// the engine measures a straight shot in three dimensions, so a building on a cliff is farther.
	bool IsNavalShoreWithin(const CellStruct& target, MovementZone movementZone, int zone, int reachLeptons)
	{
		return IsShoreWithinReach(NearestNavalShore(target, movementZone, zone, reachLeptons), target, reachLeptons);
	}

	// Does a water-bound unit hit a land cell from its own sea (NavalLandReach, against the building that
	// stands there when one is given)? A cell of its own sea counts as reached, and so does any cell for a
	// unit on no known zone (a dock cell): nothing is known against it.
	bool NavalReaches(const FootClass* pFoot, const CellStruct& target, const BuildingClass* pBuilding)
	{
		auto const pType = pFoot ? pFoot->GetTechnoType() : nullptr;

		if (!pType)
			return false;

		const int zone = ObjectZone(pFoot, pType->MovementZone);

		if (zone < 0 || MapClass::Instance.GetMovementZoneType(target, pType->MovementZone, false) == zone)
			return true;

		const int reach = NavalLandReach(pType, pBuilding ? pBuilding->Type : nullptr);

		return reach > 0 && IsNavalShoreWithin(target, pType->MovementZone, zone, reach);
	}

	// Does a water-bound unit get a target within the reach of the weapon it fires at it from some cell of its own sea?
	// A target on its sea counts as reached (the unit goes to it), and so does any target for a unit that is not
	// water-bound or stands on no known zone. Otherwise the weapon the engine picks for the target must be one it may
	// fire at it, and its reach (WeaponReachAgainst for a building, a third of a cell short of the Range for anything
	// else, NavalSpawnerReachCells for aircraft) must cover the nearest water of the sea (IsNavalShoreWithin).
	bool IsNavalTargetInReach(FootClass* pFoot, AbstractClass* pTarget)
	{
		auto const pType = pFoot ? pFoot->GetTechnoType() : nullptr;

		if (!pType || !pTarget || !IsWaterBound(pType))
			return true;

		const int zone = ObjectZone(pFoot, pType->MovementZone);
		const CellStruct target = CellClass::Coord2Cell(pTarget->GetCoords());

		if (zone < 0 || MapClass::Instance.GetMovementZoneType(target, pType->MovementZone, false) == zone)
			return true;

		const int weaponIndex = pFoot->SelectWeapon(pTarget);
		const FireError error = pFoot->GetFireError(pTarget, weaponIndex, true);

		if (error == FireError::ILLEGAL || error == FireError::CANT || error == FireError::NONE)
			return false;

		auto const pSlot = pFoot->GetWeapon(weaponIndex);
		auto const pWeapon = pSlot ? pSlot->WeaponType : nullptr;

		if (!pWeapon)
			return false;

		auto const pBuilding = abstract_cast<BuildingClass*>(pTarget);
		const int reach = pWeapon->Spawner ? NavalSpawnerReachCells * Unsorted::LeptonsPerCell
			: (pBuilding ? WeaponReachAgainst(pWeapon, pBuilding->Type) : pWeapon->Range - Unsorted::LeptonsPerCell / 3);

		return IsNavalShoreWithin(target, pType->MovementZone, zone, reach);
	}

	bool IsBridgeOrTubeCell(const CellClass* pCell);

	// Units of ours sent to one cell queue for it: the engine only looks for a nearby cell for a unit
	// farther than CloseEnough from it, and every unit finds the same one, so the rest wait in a row
	// (ships sent to the water cell nearest an inland target, held in a narrow channel for 100000
	// frames). A flyer only finishes a move once it can settle on its cell: several sent to one cell
	// kept hovering there in Mission::Move and got the order again and again. When another unit of
	// ours holds the cell or heads to it, a vehicle, ship or flyer gets the nearest cell within
	// DestinationSpreadCells that none holds or heads to and nothing stands on (ring by ring, fixed
	// order, so a unit keeps the cell it already has; FindWaitCellNear); off the air in the cell's zone, at most
	// DestinationSpreadLevels levels from it and off bridges and tubes. Infantry share cells, and
	// gatherers and units that deploy into a building want their exact cell: they keep it.
	CellClass* SpreadDestination(FootClass* pFoot, CellClass* pCell)
	{
		auto const pType = pFoot ? pFoot->GetTechnoType() : nullptr;

		if (!pType || !pCell || !pFoot->Owner)
			return pCell;

		const bool flyer = pType->JumpJet || pType->MovementZone == MovementZone::Fly || pFoot->WhatAmI() == AbstractType::Aircraft;
		auto const pUnit = abstract_cast<UnitClass*>(pFoot);

		if (!flyer && (!pUnit || !pUnit->Type || pType->ResourceGatherer || pUnit->Type->Harvester || pUnit->Type->DeploysInto))
			return pCell;

		const CellStruct target = pCell->MapCoords;
		const int zone = flyer ? -1 : MapClass::Instance.GetMovementZoneType(target, pType->MovementZone, false);

		if (!flyer && zone < 0)
			return pCell;

		std::vector<CellStruct> claimed;

		auto const isNear = [&](const CellStruct& c)
		{
			const double dx = c.X - target.X;
			const double dy = c.Y - target.Y;

			return dx * dx + dy * dy <= DestinationClaimCells * DestinationClaimCells;
		};

		auto const claim = [&](FootClass* pOther)
		{
			if (!pOther || pOther == pFoot || pOther->Owner != pFoot->Owner || !pOther->IsAlive || pOther->InLimbo)
				return;

			if (auto const pOtherDest = abstract_cast<CellClass*>(pOther->Destination))
			{
				if (isNear(pOtherDest->MapCoords))
					claimed.push_back(pOtherDest->MapCoords);
			}
			else if (isNear(pOther->GetMapCoords()))
			{
				claimed.push_back(pOther->GetMapCoords());
			}
		};

		for (auto const pOtherUnit : UnitClass::Array)
			claim(pOtherUnit);

		if (flyer)
		{
			for (auto const pInf : InfantryClass::Array)
				claim(pInf);

			for (auto const pAir : AircraftClass::Array)
				claim(pAir);
		}

		auto const isClaimed = [&](const CellStruct& c)
		{
			return std::find(claimed.begin(), claimed.end(), c) != claimed.end();
		};

		if (!isClaimed(target))
			return pCell;

		NeuralWaitAsker asker {};
		asker.Speed = pType->SpeedType;
		asker.Movement = pType->MovementZone;
		asker.Zone = zone;
		asker.RefLevel = pCell->Level;
		asker.LevelSpan = DestinationSpreadLevels;
		NeuralWaitSearch search {};
		search.MinRing = 1;
		search.MaxRing = DestinationSpreadCells;
		auto const pCand = FindWaitCellNear(target, search, asker,
			WaitInMap | WaitNoBuilding | WaitClearOfUnits | (flyer ? 0u : (WaitZone | WaitLevelNear | WaitOffDeck)),
			[&isClaimed](const CellStruct& c, const CellClass*) { return isClaimed(c); });

		if (!pCand)
			return pCell;

		auto& macro = GetMacroState(pFoot->Owner);
		const int now = Unsorted::CurrentFrame;
		++macro.DestinationSpreadCount;

		if (macro.DestinationSpreadLogFrame < 0 || now < macro.DestinationSpreadLogFrame
			|| now - macro.DestinationSpreadLogFrame >= DestinationSpreadLogFrames)
		{
			Debug::Log("[NeuralAI] Frame %d | House #%d spread %d orders to free cells next to a destination another unit "
				"of ours holds or heads to (since frame %d), last %s (%d,%d) -> (%d,%d)\n", now, pFoot->Owner->ArrayIndex,
				macro.DestinationSpreadCount, std::max(0, macro.DestinationSpreadLogFrame), pType->ID, target.X, target.Y,
				pCand->MapCoords.X, pCand->MapCoords.Y);
			macro.DestinationSpreadLogFrame = now;
			macro.DestinationSpreadCount = 0;
		}

		return pCand;
	}

	// Coarse sea route for a ship: breadth-first search over the cells of its movement zone on a
	// 3-cell grid (8 directions, fixed order), from the ship to target (a cell of its zone). Returns
	// the first cell of the route at least `hop` cells from the ship, or nullptr when the target is
	// within reach of one order (hop + 5) or no route is found (6000 grid nodes at most). A long
	// naval order then goes in hops the engine path finder can manage.
	CellClass* NavalRouteHop(FootClass* pFoot, const CellStruct& target, int hop)
	{
		auto const pType = pFoot ? pFoot->GetTechnoType() : nullptr;

		if (!pType || (pType->MovementZone != MovementZone::Water && pType->MovementZone != MovementZone::WaterBeach))
			return nullptr;

		const CellStruct from = pFoot->GetMapCoords();

		if (from.DistanceFrom(target) <= hop + 5.0)
			return nullptr;

		const MovementZone mz = pType->MovementZone;
		const int zone = ObjectZone(pFoot, mz);

		if (zone < 0 || MapClass::Instance.GetMovementZoneType(target, mz, false) != zone)
			return nullptr;

		constexpr int Step = 3;
		constexpr int DirX[8] = { 1, 1, 0, -1, -1, -1, 0, 1 };
		constexpr int DirY[8] = { 0, 1, 1, 1, 0, -1, -1, -1 };
		auto const key = [](const CellStruct& c) { return (static_cast<uint32_t>(static_cast<uint16_t>(c.X)) << 16) | static_cast<uint16_t>(c.Y); };

		std::unordered_map<uint32_t, CellStruct> parent;
		std::vector<CellStruct> queue { from };
		parent.emplace(key(from), from);
		CellStruct reached = CellStruct::Empty;

		for (size_t head = 0; head < queue.size() && queue.size() < 6000; ++head)
		{
			const CellStruct node = queue[head];

			if (node.DistanceFrom(target) <= Step + 0.5)
			{
				reached = node;
				break;
			}

			for (int d = 0; d < 8; ++d)
			{
				const CellStruct next { static_cast<short>(node.X + DirX[d] * Step), static_cast<short>(node.Y + DirY[d] * Step) };

				if (!MapClass::Instance.CoordinatesLegal(next) || parent.contains(key(next))
					|| MapClass::Instance.GetMovementZoneType(next, mz, false) != zone)
				{
					continue;
				}

				parent.emplace(key(next), node);
				queue.push_back(next);
			}
		}

		if (reached == CellStruct::Empty)
			return nullptr;

		std::vector<CellStruct> route;

		for (CellStruct c = reached; c != from; c = parent[key(c)])
			route.push_back(c);

		for (auto it = route.rbegin(); it != route.rend(); ++it)
		{
			if (from.DistanceFrom(*it) >= hop)
				return MapClass::Instance.TryGetCellAt(*it);
		}

		return nullptr;
	}

	// Coarse land route for a ground unit: breadth-first search over the cells of its movement zone,
	// one cell at a time (a cliff line must never be stepped over; a diagonal step needs both of its
	// side cells in the zone), 8 directions in a fixed order, 40000 cells at most. The route is cached
	// per movement zone, start and target (4-cell grid) for 900 frames. Returns the route cell `hop`
	// steps ahead of the unit, or nullptr when the target is within hop + 10 cells, out of the zone,
	// or no route is found. Match #6194 (Polar Knot): both bases sit on plateaus whose cliff tiles
	// are missing from the theater; they load as flat cells, the zone map links their one-level steps
	// and the engine path finder fails inside a corridor over them ("Regular findpath failure"), so
	// whole waves stood in their own base. Legs along a route with the real step rule get out.
	// With avoidResources the route keeps off resource cells (past the first cells around the unit,
	// so one standing in a field can leave it) and is given for any target more than hop + 2 away.
	// Why the last GroundRouteHop call gave no leg.
	enum class NeuralRouteAnswer : int
	{
		Given = 0,
		Excluded, // flyer, jumpjet, teleporter, burrower
		Near, // the target is within the leg plus its margin
		NoZone, // the unit stands on no zone of its own
		GoalOffZone, // no cell of its zone at or around the target
		Budget, // the house used its searches of this tick and has no route kept
		NoRoute, // the search found none
		ShortLeg, // the leg would end next to the unit
	};

	NeuralRouteAnswer LastGroundRouteAnswer = NeuralRouteAnswer::Given;

	bool IsNarrowPassage(const CellStruct& center);

	// With pAvoidPassage the route keeps off the narrow cells (IsNarrowPassage) within JamAvoidCells
	// of that spot, past the first cells around the unit, and is given for any target more than
	// hop + 2 away: the way around a passage that stays blocked.
	CellClass* GroundRouteHop(FootClass* pFoot, const CellStruct& target, int hop, bool avoidResources = false,
		const CellStruct* pAvoidPassage = nullptr)
	{
		auto const pType = pFoot ? pFoot->GetTechnoType() : nullptr;
		LastGroundRouteAnswer = NeuralRouteAnswer::Excluded;

		if (!pType || pType->JumpJet || pType->Teleporter || pType->MovementZone == MovementZone::Fly
			|| pType->MovementZone == MovementZone::Subterrannean || pFoot->IsInAir())
		{
			return nullptr;
		}

		// Ships too (match #7061, Fludded Recources: a naval yard built across a narrow channel; the
		// zone map still links both sides, so the engine kept sending 15 ships into the blocked
		// channel although open sea led around the island). Water is flat: no step rule.
		const bool naval = pType->Naval || pType->MovementZone == MovementZone::Water
			|| pType->MovementZone == MovementZone::WaterBeach;
		const CellStruct from = pFoot->GetMapCoords();
		CellStruct goal = target;

		LastGroundRouteAnswer = NeuralRouteAnswer::Near;

		if (from.DistanceFrom(goal) <= hop + ((avoidResources || pAvoidPassage) ? 2.0 : 10.0))
			return nullptr;

		const MovementZone mz = pType->MovementZone;
		const int zone = ObjectZone(pFoot, mz);
		LastGroundRouteAnswer = NeuralRouteAnswer::NoZone;

		if (zone <= 1)
			return nullptr;

		// A target off the unit's zone (a ship sent at a land cell, a cell next to a building that is
		// water or cliff) stands for the nearest cell of the zone around it: within 8 cells for a
		// ship, RouteGoalSnapCells for the rest.
		if (MapClass::Instance.GetMovementZoneType(goal, mz, false) != zone)
		{
			bool found = false;
			const int reach = naval ? 8 : RouteGoalSnapCells;

			for (int r = 1; r <= reach && !found; ++r)
			{
				for (int dy = -r; dy <= r && !found; ++dy)
				{
					for (int dx = -r; dx <= r && !found; ++dx)
					{
						if (std::max(std::abs(dx), std::abs(dy)) != r)
							continue;

						const CellStruct c { static_cast<short>(target.X + dx), static_cast<short>(target.Y + dy) };

						if (MapClass::Instance.CoordinatesLegal(c) && MapClass::Instance.GetMovementZoneType(c, mz, false) == zone)
						{
							goal = c;
							found = true;
						}
					}
				}
			}
		}

		LastGroundRouteAnswer = NeuralRouteAnswer::GoalOffZone;

		if (MapClass::Instance.GetMovementZoneType(goal, mz, false) != zone)
			return nullptr;

		// A goal on a resource cell has no way to it that keeps off them.
		if (avoidResources)
		{
			auto const pGoalCell = MapClass::Instance.TryGetCellAt(goal);

			if (!pGoalCell || pGoalCell->GetContainedTiberiumIndex() >= 0)
				return nullptr;
		}

		struct GroundRoute
		{
			int MatchSerial;
			int Frame;
			std::vector<CellStruct> Cells; // start -> target
			std::vector<uint8_t> OnDeck; // per route cell: on the deck of a high bridge
		};

		static std::unordered_map<uint64_t, GroundRoute> routes;
		const int now = Unsorted::CurrentFrame;
		// Units around one start share a route: a wider square for the way around a field, whose legs
		// are short and start from the route cell nearest to each unit.
		const int startGrid = avoidResources ? 8 : 4;
		uint64_t routeKey = (static_cast<uint64_t>(static_cast<uint16_t>(zone)) << 48)
			| (static_cast<uint64_t>(static_cast<uint8_t>(mz)) << 40)
			| (static_cast<uint64_t>(static_cast<uint16_t>(from.X / startGrid)) << 30)
			| (static_cast<uint64_t>(static_cast<uint16_t>(from.Y / startGrid)) << 20)
			| (static_cast<uint64_t>(static_cast<uint16_t>(goal.X / 4)) << 10) | static_cast<uint64_t>(static_cast<uint16_t>(goal.Y / 4))
			| (avoidResources ? (1ull << 63) : 0ull);

		// A way around a passage is a route of its own, per spot avoided.
		if (pAvoidPassage)
		{
			routeKey ^= (1ull << 62);
			routeKey ^= ((static_cast<uint64_t>(static_cast<uint16_t>(pAvoidPassage->X)) << 16) | static_cast<uint16_t>(pAvoidPassage->Y))
				* 0x9E3779B97F4A7C15ull;
		}

		if (routes.size() > 256)
		{
			std::erase_if(routes, [now](const auto& entry)
				{ return entry.second.MatchSerial != NeuralMatchSerial || now < entry.second.Frame || now - entry.second.Frame > 900; });
		}

		auto it = routes.find(routeKey);

		bool search = it == routes.end() || it->second.MatchSerial != NeuralMatchSerial || now < it->second.Frame
			|| now - it->second.Frame > 900;

		// A search floods thousands of cells: a house starts a few per tick. Past that an old route of
		// this match serves once more, and a unit with none waits for the next tick (a wave spread over
		// many start cells cost 30 ms of one tick).
		if (search)
		{
			static int searchFrame = -1;
			static int searchSerial = 0;
			static std::array<int, 32> searches {};

			if (searchFrame != now || searchSerial != NeuralMatchSerial)
			{
				searchFrame = now;
				searchSerial = NeuralMatchSerial;
				searches.fill(0);
			}

			const int owner = pFoot->Owner ? pFoot->Owner->ArrayIndex : -1;

			if (owner >= 0 && owner < 32 && searches[owner]++ >= GroundRouteSearchesPerTick)
			{
				LastGroundRouteAnswer = NeuralRouteAnswer::Budget;

				if (it == routes.end() || it->second.MatchSerial != NeuralMatchSerial)
					return nullptr;

				search = false;
			}
		}

		if (search)
		{
			constexpr int DirX[8] = { 1, 0, -1, 0, 1, -1, -1, 1 };
			constexpr int DirY[8] = { 0, 1, 0, -1, 1, 1, -1, -1 };
			// Per cell tables of one search instead of hash maps (a search of 12000 cells took 10 to 30 ms
			// with them): the cell each one was reached from, and whether the unit can stand on it.
			// A cell has two places to stand on: its ground, and the deck of a high bridge over it. A
			// search over the ground alone never leaves an island joined to the rest by high bridges
			// (match #8533, No Rest for the Wicked, 16 of them: no route at all for either army).
			constexpr int GridSide = 512;
			constexpr size_t GridCells = static_cast<size_t>(GridSide) * GridSide;
			static std::vector<uint32_t> cameFrom(GridCells * 2);
			static std::vector<uint8_t> standable(GridCells * 2);
			std::fill(cameFrom.begin(), cameFrom.end(), 0u);
			std::fill(standable.begin(), standable.end(), static_cast<uint8_t>(0));

			struct RouteNode
			{
				CellStruct Cell;
				bool Deck;
			};

			auto const onGrid = [](const CellStruct& c) { return c.X >= 0 && c.Y >= 0 && c.X < GridSide && c.Y < GridSide; };
			auto const slot = [](const RouteNode& n)
			{ return (n.Deck ? GridCells : 0) + static_cast<size_t>(n.Cell.Y) * GridSide + static_cast<size_t>(n.Cell.X); };

			if (!onGrid(from))
				return nullptr;

			// A place the unit can stand on. Ground: in its zone and clear for its speed type (other units
			// ignored). Deck: a standing high bridge whose deck is in its zone (ships stay on the water).
			// Buildings found on ground of the zone are kept: when no route is found they are its walls.
			std::vector<BuildingClass*> walls;

			auto const canStand = [&](const RouteNode& n)
			{
				if (!onGrid(n.Cell))
					return false;

				uint8_t& known = standable[slot(n)];

				if (known == 0)
				{
					auto const pCell = MapClass::Instance.CoordinatesLegal(n.Cell) ? MapClass::Instance.TryGetCellAt(n.Cell) : nullptr;
					bool clear = false;

					// Off the passage to go around: any cell far from the spot, next to the unit or not narrow.
					auto const offPassage = [&]()
					{
						return !pAvoidPassage || n.Cell.DistanceFrom(*pAvoidPassage) > JamAvoidCells || n.Cell.DistanceFrom(from) <= 2.5
							|| !IsNarrowPassage(n.Cell);
					};

					if (pCell && n.Deck)
					{
						clear = !naval && pCell->ContainsBridge() && MapClass::Instance.GetMovementZoneType(n.Cell, mz, true) == zone
							&& offPassage();
					}
					else if (pCell && MapClass::Instance.GetMovementZoneType(n.Cell, mz, false) == zone)
					{
						clear = pCell->IsClearToMove(pType->SpeedType, true, true, -1, mz, -1, false)
							&& (!avoidResources || pCell->GetContainedTiberiumIndex() < 0 || n.Cell.DistanceFrom(from) <= 2.5)
							&& offPassage();

						if (!clear && walls.size() < RouteWallsKept)
						{
							auto const pWall = pCell->GetBuilding();

							if (pWall && std::find(walls.begin(), walls.end(), pWall) == walls.end())
								walls.push_back(pWall);
						}
					}

					known = clear ? 1 : 2;
				}

				return known == 1;
			};

			// One step between two such places, as the engine path finder allows it (FootClass::Can_Reach):
			// the same height level, or one level apart with the lower one a ground slope (SlopeIndex != 0;
			// a slope cell rises from its own level to the next one). A deck stands CellClass::BridgeLevels
			// over its cell, level with the ground at both of its ends: that is where a unit gets on and
			// off it, and ground under a bridge never links to the deck above.
			// The zone map links any two cells less than 2 levels apart, so a flat step of one level
			// shares the zone although no unit can climb it (Polar Knot: cliff and ramp tiles of tile sets
			// missing from the theater load as flat clear cells).
			auto const canStep = [naval](const RouteNode& a, const RouteNode& b)
			{
				if (naval)
					return true;

				auto const pA = MapClass::Instance.TryGetCellAt(a.Cell);
				auto const pB = MapClass::Instance.TryGetCellAt(b.Cell);

				if (!pA || !pB)
					return false;

				const int levelA = pA->Level + (a.Deck ? CellClass::BridgeLevels : 0);
				const int levelB = pB->Level + (b.Deck ? CellClass::BridgeLevels : 0);

				if (levelA == levelB)
					return true;

				if (std::abs(levelA - levelB) != 1)
					return false;

				const RouteNode& lower = levelA < levelB ? a : b;

				return !lower.Deck && (levelA < levelB ? pA : pB)->SlopeIndex != 0;
			};

			// A side cell of a diagonal step lets it through on either of its two places.
			auto const sideOpen = [&](const RouteNode& node, const CellStruct& side, const RouteNode& next)
			{
				for (int deck = 0; deck < 2; ++deck)
				{
					const RouteNode via { side, deck != 0 };

					if (canStand(via) && canStep(node, via) && canStep(via, next))
						return true;
				}

				return false;
			};

			const RouteNode start { from, !naval && pFoot->OnBridge };
			std::vector<RouteNode> queue { start };
			queue.reserve(16384);
			cameFrom[slot(start)] = static_cast<uint32_t>(slot(start)) + 1;
			bool found = false;
			RouteNode reached { CellStruct::Empty, false };

			const size_t maxNodes = avoidResources ? ResourceDetourMaxNodes : 40000;

			for (size_t head = 0; head < queue.size() && queue.size() < maxNodes; ++head)
			{
				const RouteNode node = queue[head];

				if (node.Cell.DistanceFrom(goal) <= 1.5)
				{
					reached = node;
					found = true;
					break;
				}

				for (int d = 0; d < 8; ++d)
				{
					const CellStruct nextCell { static_cast<short>(node.Cell.X + DirX[d]), static_cast<short>(node.Cell.Y + DirY[d]) };

					for (int deck = 0; deck < 2; ++deck)
					{
						const RouteNode next { nextCell, deck != 0 };

						if (!canStand(next) || cameFrom[slot(next)] != 0 || !canStep(node, next))
							continue;

						if (d >= 4 && (!sideOpen(node, CellStruct { nextCell.X, node.Cell.Y }, next)
							|| !sideOpen(node, CellStruct { node.Cell.X, nextCell.Y }, next)))
						{
							continue;
						}

						cameFrom[slot(next)] = static_cast<uint32_t>(slot(node)) + 1;
						queue.push_back(next);
					}
				}
			}

			GroundRoute route { NeuralMatchSerial, now, {}, {} };

			if (found)
			{
				for (RouteNode n = reached; n.Cell != from || n.Deck != start.Deck;)
				{
					route.Cells.push_back(n.Cell);
					route.OnDeck.push_back(n.Deck ? 1 : 0);
					const size_t back = static_cast<size_t>(cameFrom[slot(n)]) - 1;
					const size_t cell = back % GridCells;
					n = RouteNode { CellStruct { static_cast<short>(cell % GridSide), static_cast<short>(cell / GridSide) }, back >= GridCells };
				}

				std::reverse(route.Cells.begin(), route.Cells.end());
				std::reverse(route.OnDeck.begin(), route.OnDeck.end());
			}
			else if (!avoidResources && !pAvoidPassage && queue.size() < maxNodes)
			{
				// The whole ground the unit can walk was searched and the target, in its zone, is not on
				// it: buildings close the way (the zone map does not know them). Logged a few times per
				// match with the buildings the search ran into that stand nearest to the target.
				static int wallLogSerial = -1;
				static int wallLogCount = 0;

				if (wallLogSerial != NeuralMatchSerial)
				{
					wallLogSerial = NeuralMatchSerial;
					wallLogCount = 0;
				}

				if (wallLogCount < RouteWallLogsPerMatch)
				{
					++wallLogCount;
					std::string wallText;

					std::sort(walls.begin(), walls.end(), [&goal](BuildingClass* a, BuildingClass* b)
					{
						const double distA = a->GetMapCoords().DistanceFrom(goal);
						const double distB = b->GetMapCoords().DistanceFrom(goal);

						return distA != distB ? distA < distB : a->UniqueID < b->UniqueID;
					});

					if (walls.size() > RouteWallsLogged)
						walls.resize(RouteWallsLogged);

					for (auto const pWall : walls)
					{
						const CellStruct wc = pWall->GetMapCoords();
						char item[64];
						std::snprintf(item, sizeof(item), " %s h%d (%d,%d)", pWall->Type->ID, pWall->Owner ? pWall->Owner->ArrayIndex : -1, wc.X, wc.Y);
						wallText += item;
					}

					Debug::Log("[NeuralAI] Ground route closed: %s of house %d (%d,%d)->(%d,%d) mz %d zone %d, searched %d, frame %d, buildings on its edge:%s\n",
						pType->ID, pFoot->Owner ? pFoot->Owner->ArrayIndex : -1, from.X, from.Y, goal.X, goal.Y, static_cast<int>(mz), zone,
						static_cast<int>(queue.size()), now, wallText.empty() ? " none" : wallText.c_str());
				}
			}

			// Diagnostics, the first 4 routes of a match: land types and heights along the route.
			static int routeLogSerial = -1;
			static int routeLogCount = 0;

			if (routeLogSerial != NeuralMatchSerial)
			{
				routeLogSerial = NeuralMatchSerial;
				routeLogCount = 0;
			}

			if (routeLogCount < 4)
			{
				++routeLogCount;
				int landCounts[16] = {};
				int minLevel = 999;
				int maxLevel = -999;
				int maxStep = 0;
				int prevLevel = INT_MIN;

				for (auto const& c : route.Cells)
				{
					if (auto const pC = MapClass::Instance.TryGetCellAt(c))
					{
						landCounts[std::clamp(static_cast<int>(pC->LandType), 0, 15)]++;
						minLevel = std::min(minLevel, static_cast<int>(pC->Level));
						maxLevel = std::max(maxLevel, static_cast<int>(pC->Level));

						if (prevLevel != INT_MIN)
							maxStep = std::max(maxStep, std::abs(static_cast<int>(pC->Level) - prevLevel));

						prevLevel = pC->Level;
					}
				}

				char landText[160] = "";
				size_t landLen = 0;

				for (int lt = 0; lt < 16; ++lt)
				{
					if (landCounts[lt] > 0 && landLen < sizeof(landText) - 16)
						landLen += std::snprintf(landText + landLen, sizeof(landText) - landLen, "L%d:%d ", lt, landCounts[lt]);
				}

				Debug::Log("[NeuralAI] Ground route %s (%d,%d)->(%d,%d) mz %d zone %d: %d cells (%d on bridges), land %s levels %d..%d max step %d, searched %d\n",
					pType->ID, from.X, from.Y, target.X, target.Y, static_cast<int>(mz), zone, static_cast<int>(route.Cells.size()),
					static_cast<int>(std::count(route.OnDeck.begin(), route.OnDeck.end(), static_cast<uint8_t>(1))),
					landText, minLevel, maxLevel, maxStep, static_cast<int>(queue.size()));

				// The ground of the first 40 route cells (first route of the match only): 'r' route, '#'
				// building, '~' water, '^' not clear for this unit, '/' a slope, 'u' a unit, digits the height level.
				if (routeLogCount == 1)
				{
					// Without a route, the ground around the start.
					const int around = route.Cells.empty() ? 24 : 0;
					int x0 = from.X - around, x1 = from.X + around, y0 = from.Y - around, y1 = from.Y + around;

					for (size_t i = 0; i < route.Cells.size() && i < 40; ++i)
					{
						x0 = std::min<int>(x0, route.Cells[i].X);
						x1 = std::max<int>(x1, route.Cells[i].X);
						y0 = std::min<int>(y0, route.Cells[i].Y);
						y1 = std::max<int>(y1, route.Cells[i].Y);
					}

					x0 -= 4; x1 = std::min(x1 + 4, x0 + 59); y0 -= 4; y1 = std::min(y1 + 4, y0 + 49);

					for (int y = y0; y <= y1; ++y)
					{
						char row[64] = {};

						for (int x = x0; x <= x1; ++x)
						{
							const CellStruct c { static_cast<short>(x), static_cast<short>(y) };
							auto const pC = MapClass::Instance.TryGetCellAt(c);
							char ch = ' ';

							if (pC)
							{
								const bool onRoute = std::find(route.Cells.begin(), route.Cells.begin() + std::min<size_t>(40, route.Cells.size()), c)
									!= route.Cells.begin() + std::min<size_t>(40, route.Cells.size());

								if (pC->GetBuilding())
									ch = '#';
								else if (pC->LandType == LandType::Water)
									ch = '~';
								else if (!pC->IsClearToMove(pType->SpeedType, true, true, -1, mz, -1, false))
									ch = '^';
								else if (onRoute)
									ch = 'r';
								else if (pC->SlopeIndex != 0)
									ch = '/';
								else if (pC->FirstObject)
									ch = 'u';
								else
									ch = static_cast<char>('0' + std::clamp(static_cast<int>(pC->Level), 0, 9));
							}

							row[x - x0] = ch;
						}

						Debug::Log("[NeuralAI]   route y %3d x%3d %s\n", y, x0, row);
					}
				}
			}

			it = routes.insert_or_assign(routeKey, std::move(route)).first;
		}

		// The route cell `hop` steps ahead of the route cell nearest to this unit (units of one group
		// share a cached route from a start up to 4 cells away). Counted in steps, not in straight
		// distance: a leg is then a stretch of the route itself, which the engine path finder walks
		// even where its zone map links cells no unit can step between (Polar Knot: a 25-cell
		// straight leg around a plateau edge still failed).
		auto const& cells = it->second.Cells;
		LastGroundRouteAnswer = NeuralRouteAnswer::NoRoute;

		if (cells.empty())
			return nullptr;

		size_t nearest = 0;
		double nearestDist = from.DistanceFrom(cells[0]);

		for (size_t i = 1; i < cells.size(); ++i)
		{
			const double dist = from.DistanceFrom(cells[i]);

			if (dist < nearestDist)
			{
				nearestDist = dist;
				nearest = i;
			}
		}

		size_t next = std::min(cells.size() - 1, nearest + static_cast<size_t>(std::max(1, hop)));

		// A leg never ends on a bridge or at its mouth, where the units of the wave would stop in each
		// other's way: it runs on to the ground past the far end, and on past the passage mouth there
		// (PassageMouthSteps reach further than RouteLegPastBridgeCells). A leg ending in the mouth
		// before a bridge runs on over it the same way. Match #11562 (Fort Urban Square): legs past
		// a bridge ended 4 cells beyond its deck, inside its mouth; the units held on that bridge
		// kept them as their way on and 5 to 32 of them stood there for 10500 frames.
		auto const& onDeck = it->second.OnDeck;
		auto const deckAt = [&onDeck](size_t index) { return index < onDeck.size() && onDeck[index]; };

		if (deckAt(next))
		{
			while (next + 1 < cells.size() && deckAt(next))
				++next;

			next = std::min(cells.size() - 1, next + RouteLegPastBridgeCells);
		}

		while (next + 1 < cells.size() && (deckAt(next) || IsPassageMouthCell(cells[next])))
			++next;

		LastGroundRouteAnswer = NeuralRouteAnswer::ShortLeg;

		if (from.DistanceFrom(cells[next]) < 3.0)
			return nullptr;

		LastGroundRouteAnswer = NeuralRouteAnswer::Given;

		if (((TelemetryViewRequest && TelemetryViewRequest[0] != 0u) || !TelemetryJsonShmFromTrainer)
			&& next + 3 < cells.size())
		{
			if (TelemetryGroundRoutes.size() > 256)
			{
				std::erase_if(TelemetryGroundRoutes, [now](const auto& entry)
				{
					return entry.second.MatchSerial != NeuralMatchSerial || now < entry.second.Frame || now - entry.second.Frame > 360;
				});
			}

			std::vector<CellStruct> wps;
			wps.reserve(10);
			wps.push_back(cells[next]);
			const size_t rem = cells.size() - 1 - next;
			const size_t stride = std::max<size_t>(10, (rem + 7) / 8);

			for (size_t idx = next + stride; idx + 3 < cells.size() && wps.size() < 9; idx += stride)
				wps.push_back(cells[idx]);

			wps.push_back(cells.back());
			TelemetryGroundRoutes[pFoot->UniqueID] = { NeuralMatchSerial, now, cells[next], std::move(wps) };
		}

		return MapClass::Instance.TryGetCellAt(cells[next]);
	}

	// An idle unit (Guard, Area_Guard, None, Sleep) takes the mission now; a busy one gets it queued.
	void ForceOrQueueMission(FootClass* pFoot, Mission mission, bool startQueued)
	{
		if (pFoot->CurrentMission == Mission::Guard || pFoot->CurrentMission == Mission::Area_Guard
			|| pFoot->CurrentMission == Mission::None || pFoot->CurrentMission == Mission::Sleep)
		{
			pFoot->ForceMission(mission);
		}
		else
		{
			pFoot->QueueMission(mission, startQueued);
		}
	}

	// The attack-move as the engine's mega mission sets it up: no target, the mega destination (a cell)
	// and the mega target (an object, or null), then the destination (the mega destination, or the
	// fallback when there is none) and the Move mission.
	void SetUpAttackMove(FootClass* pFoot, AbstractClass* pMegaDestination, AbstractClass* pMegaTarget,
		AbstractClass* pFallbackDestination)
	{
		pFoot->SetTarget(nullptr);
		pFoot->SetArchiveTarget(nullptr);
		pFoot->MegaMission = Mission::AttackMove;
		pFoot->MegaDestination = pMegaDestination;
		pFoot->MegaTarget = pMegaTarget;
		pFoot->HaveAttackMoveTarget = false;
		pFoot->SetDestination(pFoot->MegaDestination ? pFoot->MegaDestination : pFallbackDestination, true);
		ForceOrQueueMission(pFoot, Mission::Move, true);
	}

	bool IssueMoveOrder(FootClass* pFoot, AbstractClass* pDest, double keepWithinCells = 1.5,
		const char* callerFile = __builtin_FILE(), int callerLine = __builtin_LINE())
	{
		// A unit of a transport operation takes its orders from the operation alone; a ship that waits outside a
		// crowded narrow passage stays where it is.
		if (!pFoot || !pDest || pFoot->InLimbo || !pFoot->IsAlive || IsHeldByTransportOp(pFoot) || IsWaitingAtNavalPassage(pFoot))
			return false;

		// Another code holds the unit for its own goal (order leases).
		if (!MayOrderUnit(pFoot, CellClass::Coord2Cell(pDest->GetCoords()), callerFile, callerLine))
			return false;

		// A unit already heading to a cell another unit of ours holds or heads to takes its own free
		// cell now: the hysteresis below would keep it on the shared one.
		CellClass* pSharedCell = nullptr;

		if (auto const pDestAsCell = abstract_cast<CellClass*>(pDest))
		{
			auto const pReach = NearestReachableNavalCell(pFoot, pDestAsCell->MapCoords);
			auto const pAsked = pReach ? pReach : pDestAsCell;
			pDest = SpreadDestination(pFoot, pAsked);

			if (pDest != pAsked)
				pSharedCell = pAsked;
		}

		const bool isMoving = pFoot->CurrentMission == Mission::Move || pFoot->QueuedMission == Mission::Move;

		if (isMoving && pFoot->Destination && (!pSharedCell || pFoot->Destination != pSharedCell))
		{
			if (pFoot->Destination == pDest)
			{
				CountDecision(NeuralDecision::MoveOrderSkipped, pFoot->Owner ? pFoot->Owner->ArrayIndex : -1);
				return false;
			}

			if (keepWithinCells > 0.0)
			{
				auto const pOldCell = abstract_cast<CellClass*>(pFoot->Destination);
				auto const pNewCell = abstract_cast<CellClass*>(pDest);

				if (pOldCell && pNewCell && pOldCell->MapCoords.DistanceFrom(pNewCell->MapCoords) <= keepWithinCells)
				{
					CountDecision(NeuralDecision::MoveOrderSkipped, pFoot->Owner ? pFoot->Owner->ArrayIndex : -1);
					return false;
				}
			}
		}

		// Already standing there: the engine clears the destination on arrival, so without this a
		// group holding a point got the same move order every AI tick.
		if (!isMoving && keepWithinCells > 0.0)
		{
			auto const pDestCell = abstract_cast<CellClass*>(pDest);

			if (pDestCell && pFoot->GetMapCoords().DistanceFrom(pDestCell->MapCoords) <= keepWithinCells)
			{
				CountDecision(NeuralDecision::MoveOrderSkipped, pFoot->Owner ? pFoot->Owner->ArrayIndex : -1);
				return false;
			}
		}

		pFoot->SetDestination(pDest, true);
		pFoot->QueueMission(Mission::Move, true);
		CountDecision(NeuralDecision::MoveOrderIssued, pFoot->Owner ? pFoot->Owner->ArrayIndex : -1);
		NoteOrderCaller(pFoot, "move", callerFile, callerLine);

		return true;
	}

	CellClass* GetSafeAirHop(HouseClass* pHouse, FootClass* pCarrier, CellClass* pGoal);

	// Sends an idle, empty carryall with no airlift job back home (it would otherwise hover
	// wherever it dropped its last cargo, e.g. over an expansion island or the front): next to
	// the nearest own repair station, else construction yard, else factory. Does nothing when
	// it is already within 8 cells of any of them. Returns true when an order was issued.
	CellClass* FindCarrierHomeCell(HouseClass* pHouse, FootClass* pCarrier, int* pNearestHomeDist = nullptr)
	{
		if (!pHouse || !pCarrier)
			return nullptr;

		BuildingClass* pBest = nullptr;
		int bestRank = 3;
		int bestDist = INT_MAX;
		int nearestHomeDist = INT_MAX;

		for (auto const pBld : pHouse->Buildings)
		{
			if (!pBld || pBld->InLimbo || !pBld->IsAlive || !pBld->Type)
				continue;

			const int rank = pBld->Type->UnitRepair ? 0
				: (pBld->Type->ConstructionYard ? 1 : (pBld->Type->Factory != AbstractType::None ? 2 : 3));

			if (rank >= 3)
				continue;

			const int dist = pCarrier->DistanceFrom(pBld);
			nearestHomeDist = std::min(nearestHomeDist, dist);

			if (rank < bestRank || (rank == bestRank && dist < bestDist))
			{
				bestRank = rank;
				bestDist = dist;
				pBest = pBld;
			}
		}

		if (pNearestHomeDist)
			*pNearestHomeDist = nearestHomeDist;

		if (!pBest)
			return nullptr;

		// Park just south of the footprint, never on top of the building itself.
		const CellStruct bldCell = pBest->GetMapCoords();
		const CellStruct parkCoords { bldCell.X, static_cast<short>(bldCell.Y + pBest->Type->GetFoundationHeight(false) + 1) };
		CellClass* pPark = MapClass::Instance.TryGetCellAt(parkCoords);

		return pPark ? pPark : pBest->GetCell();
	}

	bool ReturnIdleCarryallToBase(HouseClass* pHouse, FootClass* pCarrier)
	{
		int nearestHomeDist = INT_MAX;
		CellClass* const pPark = FindCarrierHomeCell(pHouse, pCarrier, &nearestHomeDist);

		if (!pPark || nearestHomeDist <= 8 * Unsorted::LeptonsPerCell)
			return false;

		return IssueMoveOrder(pCarrier, GetSafeAirHop(pHouse, pCarrier, pPark), 3.0);
	}

} // namespace
