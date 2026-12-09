// NeuralAI.Practice.inl: The rival of the trainer's practice ground (trainer docs\learning_review\27_practice_ground_spec.md).
// Part of NeuralAI.cpp (included in order; one translation unit).
//
// A practice match is a headless training match (slots 1 to 59, or 60 to 63 with PHOBOS_PRACTICE_TEST=1) whose
// trainer set PHOBOS_PRACTICE=1. It is read once per scenario start and never saved, so a loaded game has it off.
// - Every practice match: no quiet stalemate (the frame limit and the mercy rule stay), and a "practice" telemetry
//   object.
// - A structures-only rival (PHOBOS_PRACTICE_RIVAL=structures, the house of policy slot PHOBOS_PRACTICE_RIVAL_SLOT)
//   builds buildings, economy units and unarmed base deployers (Nanocores) only, launches no super weapon, and any
//   other unit it gets (starting units, survivors, crates, free units, taken units) is removed when the guard finds
//   it, with no kill credited to anyone.
//   It builds no unit factory it can never use, weighs its defenses as a base under attack (under vehicle attack
//   once its first refinery stands), and has no last resort (it never sells its base when it can produce nothing
//   more).
// - The Easy AI rival (PHOBOS_PRACTICE_RIVAL=easy) has no rule here: its difficulty comes from spawn.ini.
// Off, every function returns at once and nothing in a match changes. Integer counts, array order, no random number.
namespace
{
	enum class PracticeRivalKind : int
	{
		None,
		Structures,
		Easy
	};

	// What the trainer reads of a house.
	struct PracticeHouseStats
	{
		bool Seen { false };
		int Difficulty { -1 };
		int Rof { 0 };
		int Firepower { 0 };
		int StartCredits { 0 };
		std::array<int, 5> Built {}; // the queues of the shadow record: buildings, infantry, vehicles, ships, aircraft
		int EconomyBuilt { 0 };
		int DeployersBuilt { 0 }; // unarmed base deployers that are not economy units (PracticeIsBaseDeployerType)
		int LastKilledBuildings { 0 };
		int FirstEnemyBldKilledFrame { -1 };
	};

	struct NeuralPracticeState
	{
		bool On { false };
		PracticeRivalKind Rival { PracticeRivalKind::None };
		int RivalSlot { -1 };
		int RivalHouse { -1 }; // ArrayIndex, or -1 when not resolved
		bool StartRead { false };
		bool FirstGuardDone { false };
		int RefusedAtPick { 0 };
		int RefusedAtFactory { 0 };
		std::array<int, 4> RemovedAtStart {}; // infantry, vehicles, ships, aircraft
		std::array<int, 4> RemovedLater {};
		int RemovedTaken { 0 };
		int RemovalFailed { 0 };
		int FirstLaterFrame { -1 };
		int SwSkipped { 0 };
		int EconomyFactoryKinds { -1 }; // bits of PracticeFactoryKind that make an economy unit of the rival's tree; -1 until known
		std::vector<std::pair<const TechnoClass*, DWORD>> LastRemoved; // pointer and UniqueID, compared only
		std::array<PracticeHouseStats, 32> Houses {};
	};

	NeuralPracticeState Practice;

	const char* PracticeRivalName(PracticeRivalKind kind)
	{
		switch (kind)
		{
		case PracticeRivalKind::Structures:
			return "structures";
		case PracticeRivalKind::Easy:
			return "easy";
		default:
			return "none";
		}
	}

	bool PracticeStructuresRival(const HouseClass* pHouse)
	{
		return Practice.RivalHouse >= 0 && Practice.Rival == PracticeRivalKind::Structures && pHouse
			&& pHouse->ArrayIndex == Practice.RivalHouse;
	}

	bool PracticeHasWeapon(const TechnoTypeClass* pType)
	{
		if (pType->Spawns)
			return true;

		const int count = std::clamp(std::max(pType->WeaponCount, 2), 0, static_cast<int>(std::size(pType->Weapon)));

		for (int i = 0; i < count; ++i)
		{
			if (pType->Weapon[i].WeaponType || pType->EliteWeapon[i].WeaponType)
				return true;
		}

		return false;
	}

	// The economy units of the Neural AI's vehicle pick (isEconomyUnit, NeuralAI.Production.inl): harvesters,
	// resource gatherers and deployers into a refinery, gatherer or resource destination.
	bool PracticeIsEconomyType(const TechnoTypeClass* pType)
	{
		if (pType->ResourceGatherer)
			return true;

		auto const pUnit = abstract_cast<const UnitTypeClass*>(pType);

		if (!pUnit)
			return false;

		auto const pInto = pUnit->DeploysInto;

		return pUnit->Harvester
			|| (pInto && (pInto->Refinery || pInto->ResourceGatherer || pInto->ResourceDestination));
	}

	bool IsBaseDeployerUnit(const UnitTypeClass* pType); // NeuralAI.MobileFactory.inl
	int PracticeFactoryKind(const BuildingTypeClass* pBld);

	// An unarmed base deployer (a Nanocore, an outpost: IsBaseDeployerUnit) that unfolds into a building other than a
	// yard or a unit factory (user, 2026-12-08, «Sí, apruébalo»: the structures-only rival builds its Nanocores too, as a
	// house of a Nanocore side grows its base with them). Never an MCV, so a lost yard stays lost, and never a mobile
	// factory, as the rival has no army to make. By traits only.
	bool PracticeIsBaseDeployerType(const TechnoTypeClass* pType)
	{
		auto const pUnit = abstract_cast<const UnitTypeClass*>(pType);

		return pUnit && IsBaseDeployerUnit(pUnit) && PracticeFactoryKind(pUnit->DeploysInto) < 0 && !PracticeHasWeapon(pType);
	}

	// What the structures-only rival may produce: buildings, economy units and unarmed base deployers.
	bool PracticeMayProduce(const TechnoTypeClass* pType)
	{
		return pType->WhatAmI() == AbstractType::BuildingType || PracticeIsEconomyType(pType) || PracticeIsBaseDeployerType(pType);
	}

	// What the structures-only rival may keep: what it may produce, the slaves of its miners, and an unarmed
	// unit that deploys into a building (its starting MCV, a yard it packed up).
	bool PracticeMayKeep(const TechnoTypeClass* pType)
	{
		if (PracticeMayProduce(pType) || pType->Slaved)
			return true;

		auto const pUnit = abstract_cast<const UnitTypeClass*>(pType);

		return pUnit && pUnit->DeploysInto && !PracticeHasWeapon(pType);
	}

	// The structures-only rival may not build this type. Every candidate loop of the Neural AI asks it first
	// (CanBuildUnderHumanRules).
	bool PracticeRefusesType(const HouseClass* pHouse, const TechnoTypeClass* pType)
	{
		return Practice.RivalHouse >= 0 && pType && PracticeStructuresRival(pHouse) && !PracticeMayProduce(pType);
	}

	// A pick of the rival's unit queues that it may not build becomes no pick (the forced picks that do not go
	// through CanBuildUnderHumanRules).
	template <typename TArray>
	int PracticeFilterPick(const HouseClass* pHouse, int index, const TArray& array)
	{
		if (Practice.RivalHouse < 0 || index < 0 || !PracticeStructuresRival(pHouse) || index >= array.Count)
			return index;

		auto const pType = array.GetItem(index);

		if (!pType || PracticeMayProduce(pType))
			return index;

		Practice.RefusedAtPick++;

		return -1;
	}

	// The rival launches no super weapon (spec 27 §3.4). Counted where a launch could have been tried with one ready.
	bool PracticeSkipsSuperWeapons(const HouseClass* pHouse)
	{
		if (Practice.RivalHouse < 0 || !PracticeStructuresRival(pHouse))
			return false;

		if (std::any_of(pHouse->Supers.begin(), pHouse->Supers.end(), [](SuperClass* pSuper) { return pSuper && pSuper->IsReady; }))
			Practice.SwSkipped++;

		return true;
	}

	// The unit factory kind of a building type: 0 infantry, 1 vehicles, 2 ships, 3 aircraft (helipads too);
	// -1 when it makes no unit.
	int PracticeFactoryKind(const BuildingTypeClass* pBld)
	{
		switch (pBld->Factory)
		{
		case AbstractType::InfantryType:
			return 0;
		case AbstractType::UnitType:
			return pBld->Naval ? 2 : 1;
		case AbstractType::AircraftType:
			return 3;
		default:
			return pBld->Helipad ? 3 : -1;
		}
	}

	template <typename TArray>
	void PracticeNoteEconomyKinds(const TArray& array, HouseClass* pHouse, int& kinds)
	{
		for (auto const pType : array)
		{
			if (!pType || !PracticeIsEconomyType(pType) || pType->TechLevel < 0 || pType->TechLevel > pHouse->TechLevel
				|| !HouseExt::IsAvailableToHouse(pHouse, pType))
			{
				continue;
			}

			const AbstractType what = pType->WhatAmI();
			const int kind = what == AbstractType::InfantryType ? 0 : (what == AbstractType::AircraftType ? 3 : (pType->Naval ? 2 : 1));
			kinds |= 1 << kind;
		}
	}

	// The factory kinds that make an economy unit of the rival's tree (a harvester: the war factory), by traits.
	// Known at the first building pick of the rival, the same frame on every client.
	int PracticeEconomyFactoryKinds(HouseClass* pHouse)
	{
		if (Practice.EconomyFactoryKinds < 0)
		{
			int kinds = 0;
			PracticeNoteEconomyKinds(InfantryTypeClass::Array, pHouse, kinds);
			PracticeNoteEconomyKinds(UnitTypeClass::Array, pHouse, kinds);
			PracticeNoteEconomyKinds(AircraftTypeClass::Array, pHouse, kinds);
			Practice.EconomyFactoryKinds = kinds;
		}

		return Practice.EconomyFactoryKinds;
	}

	// The building opens a type the rival has not got yet and may build (UpdateTechUnlocks counts no other type
	// for it): a defense, a tech building, an economy unit.
	bool PracticeOpensTypes(const HouseClass* pHouse, const BuildingTypeClass* pBld)
	{
		auto const& unlocks = GetMacroState(pHouse).TechUnlocks;
		auto const it = unlocks.find(pBld->ArrayIndex);

		return it != unlocks.end() && it->second > 0;
	}

	// The structures-only rival builds no unit factory it can never use (spec 27 §3.2, as amended on 2026-12-07):
	// - a factory of a kind that makes an economy unit of its tree (the war factory, for harvesters): while it has
	//   none of that kind;
	// - any other factory (barracks, shipyard, airfield): only the first of its type, and only while it opens a type
	//   the rival may build (a barracks opening a pillbox, an airfield that is the radar);
	// - never a second one of a type.
	bool PracticeSkipsFactory(HouseClass* pHouse, const BuildingTypeClass* pBld, int owned)
	{
		if (Practice.RivalHouse < 0 || !pBld || !PracticeStructuresRival(pHouse))
			return false;

		const int kind = PracticeFactoryKind(pBld);

		if (kind < 0)
			return false;

		if (owned > 0)
			return true;

		if (PracticeEconomyFactoryKinds(pHouse) & (1 << kind))
		{
			for (auto const pOwn : pHouse->Buildings)
			{
				if (pOwn && pOwn->IsAlive && pOwn->Type && PracticeFactoryKind(pOwn->Type) == kind)
					return true;
			}

			return false;
		}

		return !PracticeOpensTypes(pHouse, pBld);
	}

	// The building pick of the rival after every rule (some name a building past the scored loop): a factory
	// PracticeSkipsFactory refuses becomes no pick, counted with the refused unit picks.
	int PracticeFilterBuildingPick(HouseClass* pHouse, int index)
	{
		if (Practice.RivalHouse < 0 || index < 0 || index >= BuildingTypeClass::Array.Count || !PracticeStructuresRival(pHouse))
			return index;

		auto const pBld = BuildingTypeClass::Array.GetItem(index);

		if (!pBld || !PracticeSkipsFactory(pHouse, pBld, BuildingTypeExt::CountOwnedNowWithDeployOrUpgrade(pBld, pHouse)))
			return index;

		Practice.RefusedAtPick++;

		return -1;
	}

	// The structures-only rival weighs its defenses as a base under attack does, all match long: it has no army,
	// so its towers are all it has (spec 27 §3.2, as amended on 2026-12-07).
	bool PracticeDefendsAsAttacked(const HouseClass* pHouse)
	{
		return Practice.RivalHouse >= 0 && PracticeStructuresRival(pHouse);
	}

	// Once its first refinery stands, the structures-only rival weighs its towers as a base under vehicle attack
	// does: its anti-armor and high-tier towers come before more power plants and refineries, which still come in
	// their turn (slowed, never banned). Before that refinery towers wait, as refinery first asks of every house.
	bool PracticeDefendsAsVehicleAttack(const HouseClass* pHouse, int ownedRefineries)
	{
		return ownedRefineries >= 1 && PracticeDefendsAsAttacked(pHouse);
	}

	// The match begins: the switch, read once. Called after the policy slots are set.
	void StartPractice()
	{
		Practice = NeuralPracticeState {};
		Practice.StartRead = true;

		char testText[4] {};
		const bool isTest = GetEnvironmentVariableA("PHOBOS_PRACTICE_TEST", testText, sizeof(testText)) == 1 && testText[0] == '1';

		if (!NeuralAI::HeadlessMode || !NeuralAI::TrainingMode || NeuralAI::TrainSlotIndex < 1
			|| NeuralAI::TrainSlotIndex > (isTest ? 63 : 59))
		{
			return;
		}

		char text[32] {};
		const DWORD onLength = GetEnvironmentVariableA("PHOBOS_PRACTICE", text, sizeof(text));

		if (onLength == 0)
			return;

		if (onLength != 1 || text[0] != '1')
		{
			Debug::Log("[NeuralAI] Practice off: PHOBOS_PRACTICE is not 1.\n");
			return;
		}

		PracticeRivalKind rival = PracticeRivalKind::None;
		const DWORD rivalLength = GetEnvironmentVariableA("PHOBOS_PRACTICE_RIVAL", text, sizeof(text));

		if (rivalLength > 0 && rivalLength < sizeof(text))
		{
			if (_stricmp(text, "structures") == 0)
				rival = PracticeRivalKind::Structures;
			else if (_stricmp(text, "easy") == 0)
				rival = PracticeRivalKind::Easy;
		}

		if (rival == PracticeRivalKind::None)
		{
			Debug::Log("[NeuralAI] Practice off: PHOBOS_PRACTICE_RIVAL is not structures or easy.\n");
			return;
		}

		const DWORD slotLength = GetEnvironmentVariableA("PHOBOS_PRACTICE_RIVAL_SLOT", text, sizeof(text));

		if (slotLength != 1 || (text[0] != '0' && text[0] != '1'))
		{
			Debug::Log("[NeuralAI] Practice off: PHOBOS_PRACTICE_RIVAL_SLOT is not 0 or 1.\n");
			return;
		}

		Practice.On = true;
		Practice.Rival = rival;
		Practice.RivalSlot = text[0] - '0';

		int found = -1;
		int matches = 0;

		for (auto const pHouse : HouseClass::Array)
		{
			if (!pHouse || !NeuralAI::IsEnabledForHouse(pHouse))
				continue;

			if (HouseExt::Fetch(pHouse)->NeuralAI_PolicySlot == Practice.RivalSlot)
			{
				found = pHouse->ArrayIndex;
				matches++;
			}
		}

		if (matches == 1)
		{
			Practice.RivalHouse = found;
			Debug::Log("[NeuralAI] Practice: the rival is house %d (policy slot %d), %s.\n", found, Practice.RivalSlot,
				PracticeRivalName(rival));
		}
		else
		{
			Debug::Log("[NeuralAI] Practice: no rival rules, %d Neural houses have policy slot %d.\n", matches, Practice.RivalSlot);
		}
	}

	void PracticeNoteProduced(const HouseClass* pHouse, const TechnoClass* pTechno)
	{
		if (!Practice.On || !pHouse || !pTechno || pHouse->ArrayIndex < 0 || pHouse->ArrayIndex >= 32)
			return;

		auto const pType = pTechno->GetTechnoType();
		const int queue = pType ? ShadowQueueOf(pTechno, pType) : -1;

		if (queue < 0)
			return;

		auto& stats = Practice.Houses[pHouse->ArrayIndex];
		stats.Built[queue]++;

		if (queue != ShadowBuildings && PracticeIsEconomyType(pType))
			stats.EconomyBuilt++;
		else if (queue != ShadowBuildings && PracticeIsBaseDeployerType(pType))
			stats.DeployersBuilt++;
	}

	int PracticeKindOf(const TechnoClass* pTechno)
	{
		switch (pTechno->WhatAmI())
		{
		case AbstractType::Infantry:
			return 0;
		case AbstractType::Unit:
			return pTechno->GetTechnoType()->Naval ? 2 : 1;
		default:
			return 3;
		}
	}

	template <typename TArray>
	void PracticeCollectDisallowed(const TArray& array, const HouseClass* pRival, std::vector<TechnoClass*>& out)
	{
		for (auto const pObject : array)
		{
			if (!pObject || pObject->Owner != pRival || !pObject->IsAlive || pObject->InLimbo || pObject->Health <= 0)
				continue;

			auto const pType = pObject->GetTechnoType();

			if (pType && !PracticeMayKeep(pType))
				out.push_back(pObject);
		}
	}

	// Every frame of a practice match (before OnHeadlessFrameTick's 60-frame return): the structures-only rival
	// loses any unit it may not keep. A unit in limbo (a passenger, a garrison) is left until it comes out. The
	// removal is the Vanish of AutoDeath without its RegisterKill, so no house is credited with a kill.
	void RunPracticeGuard(int frame)
	{
		if (Practice.RivalHouse < 0 || Practice.Rival != PracticeRivalKind::Structures)
			return;

		auto const pRival = HouseClass::Array.GetItemOrDefault(Practice.RivalHouse);

		if (!pRival)
			return;

		std::vector<TechnoClass*> remove;
		PracticeCollectDisallowed(InfantryClass::Array, pRival, remove);
		PracticeCollectDisallowed(UnitClass::Array, pRival, remove);
		PracticeCollectDisallowed(AircraftClass::Array, pRival, remove);

		for (auto const pObject : remove)
		{
			for (auto const& [pLast, uniqueId] : Practice.LastRemoved)
			{
				if (pLast == pObject && uniqueId == pObject->UniqueID)
				{
					Practice.RemovalFailed++;
					Debug::Log("[NeuralAI] Practice: %s (unique %u) of the rival is still there a frame after its removal, frame %d.\n",
						pObject->GetTechnoType()->ID, uniqueId, frame);
					break;
				}
			}
		}

		Practice.LastRemoved.clear();

		for (auto const pObject : remove)
		{
			const int kind = PracticeKindOf(pObject);
			auto const pOriginal = pObject->GetOriginalOwner();

			if (!Practice.FirstGuardDone)
			{
				Practice.RemovedAtStart[kind]++;
			}
			else
			{
				Practice.RemovedLater[kind]++;

				if (Practice.FirstLaterFrame < 0)
					Practice.FirstLaterFrame = frame;
			}

			if (pOriginal && pOriginal != pRival)
				Practice.RemovedTaken++;

			if (Practice.FirstGuardDone)
			{
				Debug::Log("[NeuralAI] Practice: removed %s (unique %u) of the rival%s, frame %d.\n", pObject->GetTechnoType()->ID,
					pObject->UniqueID, (pOriginal && pOriginal != pRival) ? ", taken from another house" : "", frame);
			}

			Practice.LastRemoved.emplace_back(pObject, pObject->UniqueID);

			pObject->KillPassengers(nullptr);
			pObject->Stun();
			pObject->Limbo();
			pObject->UnInit();
		}

		if (!Practice.FirstGuardDone)
		{
			Practice.FirstGuardDone = true;
			Debug::Log("[NeuralAI] Practice: removed %d starting units of the rival (infantry %d, vehicles %d, ships %d, aircraft %d).\n",
				static_cast<int>(remove.size()), Practice.RemovedAtStart[0], Practice.RemovedAtStart[1], Practice.RemovedAtStart[2],
				Practice.RemovedAtStart[3]);
		}
	}

	// Every 60 frames of a practice match: what the measures need that the game does not keep.
	void SamplePractice(int frame)
	{
		if (!Practice.On)
			return;

		for (auto const pHouse : HouseClass::Array)
		{
			if (!pHouse || pHouse->ArrayIndex < 0 || pHouse->ArrayIndex >= 32 || pHouse->IsNeutral() || NeuralAI::IsSpectatorHouse(pHouse))
				continue;

			auto& stats = Practice.Houses[pHouse->ArrayIndex];

			if (!stats.Seen)
			{
				stats.Seen = true;
				stats.Difficulty = static_cast<int>(pHouse->AIDifficulty);
				stats.Rof = static_cast<int>(std::lround(pHouse->ROFMultiplier * 100.0));
				stats.Firepower = static_cast<int>(std::lround(pHouse->FirepowerMultiplier * 100.0));
				stats.StartCredits = pHouse->Available_Money();
				stats.LastKilledBuildings = pHouse->TotalKilledBuildings;
			}

			if (pHouse->TotalKilledBuildings > stats.LastKilledBuildings)
			{
				stats.LastKilledBuildings = pHouse->TotalKilledBuildings;

				if (stats.FirstEnemyBldKilledFrame < 0)
					stats.FirstEnemyBldKilledFrame = frame;
			}
		}
	}

	// The "practice" object of the telemetry JSON (only in a practice match).
	void AppendPracticeTelemetry(std::string& json)
	{
		if (!Practice.On)
			return;

		char buf[1024];
		int len = std::snprintf(buf, sizeof(buf),
			",\n  \"practice\": {\"on\": 1, \"rival\": \"%s\", \"rivalSlot\": %d, \"rivalHouse\": %d, \"resolved\": %d, "
			"\"refusedAtPick\": %d, \"refusedAtFactory\": %d, \"removedAtStart\": [%d, %d, %d, %d], "
			"\"removedLater\": [%d, %d, %d, %d], \"removedTaken\": %d, \"removalFailed\": %d, \"firstLaterFrame\": %d, "
			"\"swSkipped\": %d, \"houses\": [",
			PracticeRivalName(Practice.Rival), Practice.RivalSlot, Practice.RivalHouse, Practice.RivalHouse >= 0 ? 1 : 0,
			Practice.RefusedAtPick, Practice.RefusedAtFactory, Practice.RemovedAtStart[0], Practice.RemovedAtStart[1],
			Practice.RemovedAtStart[2], Practice.RemovedAtStart[3], Practice.RemovedLater[0], Practice.RemovedLater[1],
			Practice.RemovedLater[2], Practice.RemovedLater[3], Practice.RemovedTaken, Practice.RemovalFailed,
			Practice.FirstLaterFrame, Practice.SwSkipped);

		if (len > 0)
			json.append(buf, std::min<size_t>(static_cast<size_t>(len), sizeof(buf) - 1));

		bool first = true;

		for (auto const pHouse : HouseClass::Array)
		{
			if (!pHouse || pHouse->ArrayIndex < 0 || pHouse->ArrayIndex >= 32 || pHouse->IsNeutral() || NeuralAI::IsSpectatorHouse(pHouse))
				continue;

			auto const& stats = Practice.Houses[pHouse->ArrayIndex];

			if (!stats.Seen)
				continue;

			int unitsLost = 0;
			int bldsLost = 0;

			for (auto const pOther : HouseClass::Array)
			{
				if (!pOther || pOther == pHouse || pHouse->ArrayIndex >= static_cast<int>(std::size(pOther->KilledUnitsOfHouses)))
					continue;

				unitsLost += pOther->KilledUnitsOfHouses[pHouse->ArrayIndex];
				bldsLost += pOther->KilledBuildingsOfHouses[pHouse->ArrayIndex];
			}

			auto const pExt = HouseExt::Fetch(pHouse);
			const int policy = (pExt && NeuralAI::IsEnabledForHouse(pHouse)) ? pExt->NeuralAI_PolicySlot : -1;

			len = std::snprintf(buf, sizeof(buf),
				"%s{\"idx\": %d, \"policy\": %d, \"difficulty\": %d, \"rof\": %d, \"firepower\": %d, \"startCredits\": %d, "
				"\"unitsBuilt\": [%d, %d, %d, %d, %d], \"economyBuilt\": %d, \"deployersBuilt\": %d, \"unitsLost\": %d, "
				"\"bldsLost\": %d, \"firstEnemyBldKilledFrame\": %d}",
				first ? "" : ", ", pHouse->ArrayIndex, policy, stats.Difficulty, stats.Rof, stats.Firepower, stats.StartCredits,
				stats.Built[0], stats.Built[1], stats.Built[2], stats.Built[3], stats.Built[4], stats.EconomyBuilt,
				stats.DeployersBuilt, unitsLost, bldsLost, stats.FirstEnemyBldKilledFrame);

			if (len > 0)
				json.append(buf, std::min<size_t>(static_cast<size_t>(len), sizeof(buf) - 1));

			first = false;
		}

		json.append("]}");
	}
} // namespace

// The factory hook of every AI factory (0x450319, Hooks.AINavalProduction.cpp): the last stop for a type the
// structures-only rival may not build, counted, as nothing should reach it.
bool NeuralAI::PracticeRefusesFactoryType(const HouseClass* pHouse, const TechnoTypeClass* pType)
{
	if (!PracticeRefusesType(pHouse, pType))
		return false;

	Practice.RefusedAtFactory++;

	return true;
}

bool NeuralAI::PracticeBlocksSuperWeapons(const HouseClass* pHouse)
{
	return PracticeSkipsSuperWeapons(pHouse);
}
