// NeuralAI.TransportLog.inl: TEMP diagnostic (transport design, commit T1, 2026-12-01). Before any new
// rule for the transports is written, it measures what they would change: how long the members of the
// transport operations go without a seat, how many transports the rule of today and the new ones
// want, the carriers no operation takes, what the armed carriers do, and what gives and takes away
// the destination of the units that keep to one spot.
// It only reads the game and the state of the AI, and no decision reads what it keeps. It takes no
// random numbers, calls nothing that keeps or drops an answer (GetOpCarrier, HasNoManualEnter,
// IsTransportFreeForOp and FindSafeIslandLandingCell do), and runs in training only.
// Part of NeuralAI.cpp (included in order; one translation unit).

namespace
{
	constexpr int TransportLogSampleFrames = 900;
	constexpr int TransportLogSummaryFrames = 9000;
	// A member let go that joins no other operation in this time is done waiting.
	constexpr int TransportLogForgetFrames = 18000;
	// The members without a seat wait up to this far from the staging cell (UpdateTransportOperation).
	constexpr double TransportLogBeachCells = 2.0 * (OpBerthRingCells + OpBerthWaitCells);
	// The new rules: the income that counts as rich, and the losses in crossings within a time that
	// keep operations without a transport from asking for one more.
	constexpr int TransportLogRichIncome = 4000;
	constexpr int TransportLogLossFrames = 9000;
	constexpr int TransportLogLossesMost = 2;
	// A unit on one spot: this long, and this many orders to go somewhere else.
	constexpr int TransportLogSpotFrames = 450;
	constexpr int TransportLogSpotOrders = 3;
	constexpr double TransportLogSpotCells = 1.5;
	constexpr double TransportLogSpotGoalCells = 2.5;
	// Lines: of each house, but for the types, of the match. A line must fit the buffer of Debug::Log
	// (4096 characters), so the lists in one stop at TransportLogListChars.
	constexpr int TransportLogWaitLines = 60;
	constexpr int TransportLogFleetLines = 120;
	constexpr int TransportLogOperationLines = 120;
	constexpr int TransportLogSpotLines = 80;
	constexpr int TransportLogSpotUnitLines = 10;
	constexpr int TransportLogTypeLines = 150;
	constexpr size_t TransportLogListChars = 1200;

	constexpr const char* TransportLogKindNames[] = { "MCVs", "other deployers", "engineers", "vehicles", "soldiers" };
	constexpr int TransportLogKinds = 5;

	// What the tags of a type say about carrying units. Armed: a weapon that does damage and is not
	// NeverUse, or aircraft it launches. Carrier: some unit can board it and it comes with none inside,
	// or it lifts a vehicle, whatever its seats and weapons. Crosses: it moves as a transport that
	// crosses water does. Refused: why no operation takes it (GetOpCarrier), null when one does.
	struct TransportLogType
	{
		bool NoEnter { false };
		bool NoUnload { false };
		bool Payload { false };
		bool Armed { false };
		bool Carryall { false };
		bool Carrier { false };
		bool Crosses { false };
		const char* Refused { nullptr };
	};

	// Read once per type and match.
	const TransportLogType& TransportLogTypeOf(const TechnoTypeClass* pType)
	{
		static int serial = -1;
		// Key access only.
		static std::unordered_map<const TechnoTypeClass*, TransportLogType> types;

		if (serial != NeuralMatchSerial)
		{
			serial = NeuralMatchSerial;
			types.clear();
		}

		auto const [it, added] = types.try_emplace(pType);
		auto& facts = it->second;

		if (!added)
			return facts;

		auto const pTypeExt = TechnoTypeExt::Fetch(pType);
		auto const pAirType = abstract_cast<const AircraftTypeClass*>(pType);
		const bool isVehicle = pType->WhatAmI() == AbstractType::UnitType;
		char payload[256] {};

		facts.NoUnload = (pTypeExt && pTypeExt->NoManualUnload.Get(false))
			|| (CCINIClass::INI_Rules && CCINIClass::INI_Rules->ReadBool(pType->ID, "NoManualUnload", false));
		facts.NoEnter = (CCINIClass::INI_Rules && CCINIClass::INI_Rules->ReadBool(pType->ID, "NoManualEnter", false))
			|| (facts.NoUnload && static_cast<int>(pType->SizeLimit) >= 50);
		facts.Payload = CCINIClass::INI_Rules
			&& CCINIClass::INI_Rules->ReadString(pType->ID, "InitialPayload.Types", "", payload, sizeof(payload)) > 0
			&& !INIClass::IsBlank(payload);
		facts.Armed = pType->Spawns != nullptr;

		for (int i = 0; i < std::clamp(pType->WeaponCount, 2, TechnoTypeClass::MaxWeapons) && !facts.Armed; ++i)
		{
			auto const pWeapon = pType->GetWeapon(static_cast<size_t>(i), false).WeaponType;
			facts.Armed = pWeapon && !pWeapon->NeverUse && (pWeapon->Damage > 0 || pWeapon->Spawner);
		}

		facts.Carryall = pAirType ? pAirType->Carryall : (isVehicle && pTypeExt && pTypeExt->Carryall);
		facts.Carrier = facts.Carryall
			|| (pType->Passengers > 0 && static_cast<int>(pType->SizeLimit) >= 1 && !facts.NoEnter && !facts.Payload);
		// IsAmphibiousOrAirTransport without its four seats.
		facts.Crosses = pType->SpeedType == SpeedType::Hover || pType->SpeedType == SpeedType::Amphibious
			|| pType->SpeedType == SpeedType::FloatBeach || pType->SpeedType == SpeedType::Winged
			|| pType->MovementZone == MovementZone::Amphibious
			|| pType->MovementZone == MovementZone::AmphibiousDestroyer
			|| pType->MovementZone == MovementZone::AmphibiousCrusher || pType->MovementZone == MovementZone::Fly
			|| pType->MovementZone == MovementZone::Subterrannean || pType->JumpJet || pType->ConsideredAircraft;

		if (pAirType)
			facts.Refused = pAirType->Carryall ? nullptr : "passenger aircraft";
		else if (!isVehicle)
			facts.Refused = "no vehicle";
		else if (!facts.Crosses)
			facts.Refused = "does not cross";
		else if (pType->Gunner)
			facts.Refused = "gunner";
		else if (facts.NoEnter)
			facts.Refused = "no manual enter";
		else if (facts.NoUnload)
			facts.Refused = "no manual unload";
		else if (pType->Passengers < 4)
			facts.Refused = "few seats";

		return facts;
	}

	OpCarrier TransportLogCarrierOf(const TechnoTypeClass* pType)
	{
		if (auto const pAirType = abstract_cast<const AircraftTypeClass*>(pType))
			return pAirType->Carryall ? OpCarrier::Carryall : OpCarrier::Flyer;

		return OpTypeFlies(pType) ? OpCarrier::Flyer : OpCarrier::Surface;
	}

	int TransportLogKindOf(const TechnoTypeClass* pType)
	{
		if (auto const pInfType = abstract_cast<const InfantryTypeClass*>(pType))
			return pInfType->Engineer ? 2 : 4;

		if (pType && pType->DeploysInto)
			return pType->DeploysInto->ConstructionYard ? 0 : 1;

		return 3;
	}

	// How a member of the operations has waited, until it lands, dies or stays let go for long: the
	// frames with no seat, those of them near the staging cell of its operation (not walking to it),
	// and those in an operation with no transport. Was*: how the last look found it.
	struct TransportLogMember
	{
		NeuralOpClient Client { NeuralOpClient::Wave };
		int Kind { 0 };
		const char* TypeId { "" };
		int OpId { -1 };
		int TargetZone { -1 };
		int Operations { 0 };
		int FirstFrame { 0 };
		int SeenFrame { -1 };
		// When it left its last operation (-1: it is in one).
		int LeftFrame { -1 };
		int NoSeat { 0 };
		int AtBeach { 0 };
		int NoTransport { 0 };
		bool WasNoSeat { false };
		bool WasAtBeach { false };
		bool WasNoTransport { false };
	};

	enum class TransportLogOutcome : uint8_t
	{
		Landed,
		LetGo,
		Lost
	};

	constexpr const char* TransportLogOutcomeNames[] = { "landed", "let go", "lost" };

	// The members of one client and kind that are done waiting.
	struct TransportLogWaits
	{
		std::array<int, 3> Outcomes {};
		std::vector<int> NoSeat {};
		std::vector<int> AtBeach {};
		std::vector<int> NoTransport {};
	};

	// A carrier type no operation takes, over the samples: the most of them at once, and the samples with
	// any, by what they could do (0: owned, 1: take a member with no seat across, 2: and free to,
	// 3: and its operation has had no transport for OpStarvedFrames).
	struct TransportLogRefused
	{
		std::array<int, 4> Most {};
		std::array<int, 4> Samples {};
	};

	// A change of where a unit heads, and who made it: "engine" (or a hook, or another house) between two
	// AI ticks of its house, the code noted in the tick, or "unnoted" in it.
	struct TransportLogChange
	{
		int Frame { 0 };
		CellStruct From { CellStruct::Empty };
		CellStruct To { CellStruct::Empty };
		const char* File { "" };
		int Line { 0 };
	};

	// A unit that keeps to one spot: where, since when, where it headed at the last look, the orders to go
	// somewhere else and those dropped before it got there, and the last changes.
	struct TransportLogSpot
	{
		CellStruct Anchor { CellStruct::Empty };
		int Since { 0 };
		int SeenFrame { -1 };
		CellStruct Goal { CellStruct::Empty };
		int Mission { -1 };
		int Orders { 0 };
		int Dropped { 0 };
		bool Told { false };
		int Lines { 0 };
		int ChangeCount { 0 };
		std::array<TransportLogChange, 6> Changes {};
	};

	struct TransportLogHouse
	{
		int MatchSerial { -1 };
		int LookFrame { -1 };
		int SampleFrame { -1 };
		int SummaryFrame { 0 };
		std::map<DWORD, TransportLogMember> Members {};
		std::map<std::pair<int, int>, TransportLogWaits> Waits {};
		// What the operations asked for at the end of the last tick: the demand of this one holds it.
		std::array<int, 16> AskedBefore {};
		// Transport types scored in the samples, by what the rule of today says and the new ones say
		// (0: do not build, 1: build).
		std::array<std::array<int, 2>, 2> Builds {};
		int CarrierSamples { 0 };
		int WaitingSamples { 0 };
		std::map<std::string, TransportLogRefused> Refused {};
		// Armed carriers that cross, by what they were doing: seen, and of those, needed by a member
		// with no seat; and the last order noted on the needed ones out of the operations.
		std::map<std::string, std::pair<int, int>> ArmedWork {};
		std::map<std::string, int> ArmedOrders {};
		// Key access only, but to forget the old ones.
		std::unordered_map<DWORD, TransportLogSpot> Spots {};
		int SpotUnits { 0 };
		std::map<std::string, int> SpotChanges {};
		int WaitLines { 0 };
		int FleetLines { 0 };
		int OperationLines { 0 };
		int SpotLines { 0 };
		// What this log costs, in milliseconds.
		double TickMs { 0.0 };
		double TotalMs { 0.0 };
		double WorstMs { 0.0 };
		int Ticks { 0 };
	};

	std::array<TransportLogHouse, 32> TransportLogHouses {};

	// The log of a house; null out of training.
	TransportLogHouse* GetTransportLog(HouseClass* pHouse)
	{
		if (!NeuralAI::HeadlessMode || !pHouse || pHouse->ArrayIndex < 0 || pHouse->ArrayIndex >= 32)
			return nullptr;

		auto& log = TransportLogHouses[static_cast<size_t>(pHouse->ArrayIndex)];
		const int now = Unsorted::CurrentFrame;

		if (log.MatchSerial != NeuralMatchSerial || now < log.SummaryFrame)
		{
			log = TransportLogHouse {};
			log.MatchSerial = NeuralMatchSerial;
			log.SummaryFrame = now;
		}

		return &log;
	}

	struct TransportLogTimer
	{
		explicit TransportLogTimer(TransportLogHouse& log) : Log { log } { QueryPerformanceCounter(&this->Start); }
		~TransportLogTimer() { this->Log.TickMs += ElapsedMs(this->Start); }

		TransportLogTimer(const TransportLogTimer&) = delete;
		TransportLogTimer& operator=(const TransportLogTimer&) = delete;

		TransportLogHouse& Log;
		LARGE_INTEGER Start {};
	};

	// Adds an item to a list of a line while there is room for it.
	void AddToTransportLogList(std::string& list, const char* item)
	{
		if (list.size() + std::strlen(item) <= TransportLogListChars)
			list += item;
	}

	// An operation with members that have no seat, and those members. Starved: it has had no transport for
	// OpStarvedFrames.
	struct TransportLogOperation
	{
		const NeuralTransportOperation* Op { nullptr };
		std::vector<FootClass*> Waiting {};
		bool Starved { false };
	};

	struct TransportLogView
	{
		std::vector<TransportLogOperation> Operations {};
		// The vehicles and aircraft of the house on the map that an operation takes, and those that are
		// carriers and cross though none does.
		std::vector<FootClass*> Carriers {};
	};

	// The transports and the operations of the house now. The pointers are good until the next order.
	TransportLogView LookAtTransports(HouseClass* pHouse)
	{
		TransportLogView view {};
		auto const& macro = GetMacroState(pHouse);
		const int now = Unsorted::CurrentFrame;
		// Key access only.
		std::unordered_map<DWORD, FootClass*> members;

		auto const note = [&](FootClass* pFoot)
		{
			if (!pFoot || pFoot->Owner != pHouse || !pFoot->IsAlive || pFoot->Health <= 0 || pFoot->InLimbo)
				return;

			if (macro.TransportOpOf.contains(pFoot->UniqueID))
				members[pFoot->UniqueID] = pFoot;

			if (pFoot->WhatAmI() == AbstractType::Infantry || !pFoot->GetTechnoType())
				return;

			auto const& facts = TransportLogTypeOf(pFoot->GetTechnoType());

			if (!facts.Refused || (facts.Carrier && facts.Crosses))
				view.Carriers.push_back(pFoot);
		};

		for (auto const pUnit : UnitClass::Array)
			note(pUnit);

		for (auto const pInf : InfantryClass::Array)
			note(pInf);

		for (auto const pAir : AircraftClass::Array)
			note(pAir);

		for (auto const& op : macro.TransportOps)
		{
			if (op.Over || op.Client == NeuralOpClient::Shuttle || op.Staging == CellStruct::Empty || op.Landing == CellStruct::Empty)
				continue;

			TransportLogOperation operation {};
			operation.Op = &op;
			operation.Starved = op.Transports.empty() && now - op.LastTransportFrame >= OpStarvedFrames;

			for (auto const& member : op.Members)
			{
				if (member.Aboard || member.Transport || member.Work != NeuralShuttleWork::None)
					continue;

				if (auto const itMember = members.find(member.UniqueID); itMember != members.end())
					operation.Waiting.push_back(itMember->second);
			}

			if (!operation.Waiting.empty())
				view.Operations.push_back(std::move(operation));
		}

		return view;
	}

	// Whether a carrier could take a member with no seat of this operation across, whatever it does now.
	bool CouldTransportLogCarrierServe(FootClass* pCarrier, const TransportLogOperation& operation)
	{
		auto const pType = pCarrier->GetTechnoType();
		auto const& op = *operation.Op;
		const OpCarrier carrier = TransportLogCarrierOf(pType);

		return CanTransportTypeLink(pType, pCarrier->GetMapCoords(), op.Staging) && CanTransportTypeLink(pType, op.Staging, op.Landing)
			&& std::any_of(operation.Waiting.begin(), operation.Waiting.end(),
				[pCarrier, carrier](FootClass* pMember) { return OpCarrierTakes(pCarrier, carrier, pMember); });
	}

	// Whether it is free to, by the checks of IsTransportFreeForOp, which here drop nothing. An aircraft
	// is asked about as a carryall: the other kinds are read as vehicles.
	bool IsTransportLogCarrierFree(HouseClass* pHouse, FootClass* pCarrier, const TransportLogOperation& operation)
	{
		const OpCarrier carrier = pCarrier->WhatAmI() == AbstractType::Aircraft ? OpCarrier::Carryall : OpCarrier::Surface;

		return std::strcmp(DescribeOpTransportRefusal(pHouse, pCarrier, carrier, operation.Op->Staging, operation.Op->Landing), "free") == 0;
	}

	// The first work that holds a carrier.
	const char* DescribeTransportLogWork(HouseClass* pHouse, FootClass* pFoot)
	{
		auto const& macro = GetMacroState(pHouse);
		const DWORD uid = pFoot->UniqueID;

		if (IsInTransportOp(pHouse, uid))
			return "operation";

		if (IsPlanMember(pHouse, uid))
			return "plan";

		if (IsFerryParkedToLoad(pHouse, uid))
			return "ferry loader";

		if (IsOnRepairTrip(pHouse, uid))
			return "repair trip";

		if (IsActiveScout(pHouse, uid))
			return "scouting";

		if (IsSneakStrikeActive(pHouse, uid))
			return "sneak strike";

		if (IsInLandTaxi(pHouse, uid))
			return "land taxi";

		if (macro.PassengerFillHolds.contains(uid) || macro.PassengerFillUntilFull.contains(uid))
			return "filling its seats";

		if (macro.CapitalHeld.contains(uid))
			return "capital group";

		if (macro.TankGuard.contains(uid))
			return "tank guard";

		if (macro.WaveGoals.contains(uid))
			return "wave";

		if (pFoot->Passengers.NumPassengers > 0)
			return "loaded";

		if (pFoot->Target)
			return "target";

		if (pFoot->Destination || pFoot->MegaMission == Mission::AttackMove)
			return "moving";

		return "idle";
	}

	// Once a match: every type whose answer changes with the new definition, or that is a carrier that
	// crosses though no operation takes it.
	void LogTransportLogTypes()
	{
		static int serial = -1;

		if (serial == NeuralMatchSerial)
			return;

		serial = NeuralMatchSerial;
		int taken = 0;
		int carriers = 0;
		int crossing = 0;
		int armed = 0;
		int listed = 0;

		auto const note = [&](const TechnoTypeClass* pType)
		{
			if (!pType)
				return;

			auto const& facts = TransportLogTypeOf(pType);
			const bool takes = !facts.Refused;
			const bool crossingCarrier = facts.Carrier && facts.Crosses;
			const bool wouldTake = crossingCarrier && !pType->Gunner && !facts.NoUnload
				&& pType->WhatAmI() != AbstractType::InfantryType;

			taken += takes ? 1 : 0;
			carriers += facts.Carrier ? 1 : 0;
			crossing += crossingCarrier ? 1 : 0;
			armed += crossingCarrier && facts.Armed ? 1 : 0;

			if (wouldTake == takes && (takes || !crossingCarrier))
				return;

			if (listed++ >= TransportLogTypeLines)
				return;

			Debug::Log("[NeuralAI] Transport log (TEMP) type %s: an operation takes it %d (%s), would %d, carrier %d, crosses %d, armed %d, "
				"carryall %d, seats %d, size limit %d, gunner %d, open topped %d, no manual enter %d, no manual unload %d, payload %d, "
				"naval %d, movement %d, speed %d, tech level %d.\n", pType->ID, takes ? 1 : 0, takes ? "yes" : facts.Refused,
				wouldTake ? 1 : 0, facts.Carrier ? 1 : 0, facts.Crosses ? 1 : 0, facts.Armed ? 1 : 0, facts.Carryall ? 1 : 0,
				pType->Passengers, static_cast<int>(pType->SizeLimit), pType->Gunner ? 1 : 0, pType->OpenTopped ? 1 : 0,
				facts.NoEnter ? 1 : 0, facts.NoUnload ? 1 : 0, facts.Payload ? 1 : 0, pType->Naval ? 1 : 0,
				static_cast<int>(pType->MovementZone), static_cast<int>(pType->SpeedType), pType->TechLevel);
		};

		for (auto const pType : UnitTypeClass::Array)
			note(pType);

		for (auto const pType : AircraftTypeClass::Array)
			note(pType);

		for (auto const pType : InfantryTypeClass::Array)
			note(pType);

		Debug::Log("[NeuralAI] Transport log (TEMP) types: an operation takes %d, %d are carriers by the new definition, %d of them cross "
			"(%d armed), %d types to look at (%d lines at most), frame %d.\n", taken, carriers, crossing, armed, listed,
			TransportLogTypeLines, Unsorted::CurrentFrame);
	}

	void FinishTransportLogMember(HouseClass* pHouse, TransportLogHouse& log, DWORD uid, const TransportLogMember& entry,
		TransportLogOutcome outcome)
	{
		const size_t result = static_cast<size_t>(outcome);
		auto& waits = log.Waits[{ static_cast<int>(entry.Client), entry.Kind }];
		waits.Outcomes[result]++;
		waits.NoSeat.push_back(entry.NoSeat);
		waits.AtBeach.push_back(entry.AtBeach);
		waits.NoTransport.push_back(entry.NoTransport);

		// The MCVs and the other deployers one by one.
		if (entry.Kind > 1 || log.WaitLines >= TransportLogWaitLines)
			return;

		log.WaitLines++;
		Debug::Log("[NeuralAI] House %d transport log (TEMP) wait: %s %u (%s) %s %d frames after it joined, operation %d (%d in all): %d "
			"frames without a seat, %d of them by the beach, %d with no transport in the operation, frame %d.\n", pHouse->ArrayIndex,
			entry.TypeId, uid, OpClientName(entry.Client), TransportLogOutcomeNames[result],
			(entry.LeftFrame >= 0 ? entry.LeftFrame : Unsorted::CurrentFrame) - entry.FirstFrame, entry.OpId, entry.Operations,
			entry.NoSeat, entry.AtBeach, entry.NoTransport, Unsorted::CurrentFrame);
	}

	// Follows every member of the operations of the house, but for the shuttles of harvesters. Frames since
	// the last look count as that look found the member.
	void FollowTransportLogMembers(HouseClass* pHouse, TransportLogHouse& log)
	{
		auto const& macro = GetMacroState(pHouse);
		const int now = Unsorted::CurrentFrame;
		const int lastLook = log.LookFrame;
		log.LookFrame = now;

		if (macro.TransportOps.empty() && log.Members.empty())
			return;

		// Key access only.
		std::unordered_map<DWORD, FootClass*> foots;

		auto const collect = [&](FootClass* pFoot)
		{
			if (pFoot && pFoot->Owner == pHouse && pFoot->IsAlive && pFoot->Health > 0
				&& (macro.TransportOpOf.contains(pFoot->UniqueID) || log.Members.contains(pFoot->UniqueID)))
			{
				foots[pFoot->UniqueID] = pFoot;
			}
		};

		for (auto const pUnit : UnitClass::Array)
			collect(pUnit);

		for (auto const pInf : InfantryClass::Array)
			collect(pInf);

		auto const addFrames = [now, lastLook](TransportLogMember& entry)
		{
			if (lastLook < 0 || entry.SeenFrame != lastLook || entry.LeftFrame >= 0)
				return;

			const int frames = now - lastLook;
			entry.NoSeat += entry.WasNoSeat ? frames : 0;
			entry.AtBeach += entry.WasAtBeach ? frames : 0;
			entry.NoTransport += entry.WasNoTransport ? frames : 0;
		};

		for (auto const& op : macro.TransportOps)
		{
			if (op.Over || op.Client == NeuralOpClient::Shuttle)
				continue;

			for (auto const& member : op.Members)
			{
				auto const itFoot = foots.find(member.UniqueID);
				auto const pType = itFoot != foots.end() ? itFoot->second->GetTechnoType() : nullptr;

				if (!pType)
					continue;

				auto const [it, added] = log.Members.try_emplace(member.UniqueID);
				auto& entry = it->second;

				if (added)
					entry.FirstFrame = now;
				else
					addFrames(entry);

				if (entry.OpId != op.Id || entry.LeftFrame >= 0)
					entry.Operations++;

				entry.Client = member.Client;
				entry.Kind = TransportLogKindOf(pType);
				entry.TypeId = pType->ID;
				entry.OpId = op.Id;
				entry.TargetZone = op.TargetZone;
				entry.SeenFrame = now;
				entry.LeftFrame = -1;
				entry.WasNoSeat = !member.Aboard && !member.Transport && member.Work == NeuralShuttleWork::None;
				entry.WasAtBeach = entry.WasNoSeat && op.Staging != CellStruct::Empty
					&& itFoot->second->GetMapCoords().DistanceFrom(op.Staging) <= TransportLogBeachCells;
				entry.WasNoTransport = entry.WasNoSeat && op.Transports.empty();
			}
		}

		// Out of the operations: on the land it went to, gone, or let go (a seat may come with its next
		// operation). The zone it went to is the one of the last look.
		for (auto it = log.Members.begin(); it != log.Members.end();)
		{
			auto& entry = it->second;

			if (entry.SeenFrame == now)
			{
				++it;
				continue;
			}

			auto const itFoot = foots.find(it->first);
			auto const pFoot = itFoot != foots.end() ? itFoot->second : nullptr;
			const bool leaves = entry.LeftFrame < 0;

			if (leaves)
			{
				addFrames(entry);
				entry.LeftFrame = now;
			}

			if (!pFoot)
			{
				FinishTransportLogMember(pHouse, log, it->first, entry, leaves ? TransportLogOutcome::Lost : TransportLogOutcome::LetGo);
				it = log.Members.erase(it);
			}
			else if (leaves && !pFoot->InLimbo && entry.TargetZone >= 0 && OpFootGroundZone(pFoot) == entry.TargetZone)
			{
				FinishTransportLogMember(pHouse, log, it->first, entry, TransportLogOutcome::Landed);
				it = log.Members.erase(it);
			}
			else if (now - entry.LeftFrame >= TransportLogForgetFrames)
			{
				FinishTransportLogMember(pHouse, log, it->first, entry, TransportLogOutcome::LetGo);
				it = log.Members.erase(it);
			}
			else
			{
				++it;
			}
		}
	}

	// The carriers no operation takes, and what the armed ones do, against the members with no seat.
	void SampleTransportLogCarriers(HouseClass* pHouse, TransportLogHouse& log, const TransportLogView& view)
	{
		const int now = Unsorted::CurrentFrame;
		auto const& orders = LastOrderCaller[static_cast<size_t>(pHouse->ArrayIndex)];
		std::map<std::string, std::array<int, 4>> refused;

		for (auto const pCarrier : view.Carriers)
		{
			auto const pType = pCarrier->GetTechnoType();
			auto const& facts = TransportLogTypeOf(pType);
			const bool armedCarrier = facts.Armed && facts.Carrier && facts.Crosses;

			if (!facts.Refused && !armedCarrier)
				continue;

			std::array<int, 4> could { 1, 0, 0, 0 };

			for (auto const& operation : view.Operations)
			{
				if (!CouldTransportLogCarrierServe(pCarrier, operation))
					continue;

				could[1] = 1;

				if (!IsTransportLogCarrierFree(pHouse, pCarrier, operation))
					continue;

				could[2] = 1;

				if (operation.Starved)
					could[3] = 1;
			}

			if (facts.Refused)
			{
				auto& counts = refused[std::string(facts.Refused) + " " + pType->ID];

				for (size_t i = 0; i < counts.size(); ++i)
					counts[i] += could[i];
			}

			if (!armedCarrier)
				continue;

			auto& work = log.ArmedWork[DescribeTransportLogWork(pHouse, pCarrier)];
			work.first++;
			work.second += could[1];

			if (!could[1] || IsInTransportOp(pHouse, pCarrier->UniqueID))
				continue;

			auto const itOrder = orders.find(pCarrier->UniqueID);
			char order[128] = "none noted";

			if (itOrder != orders.end() && itOrder->second.File && now - itOrder->second.Frame < TransportLogSampleFrames)
			{
				std::snprintf(order, sizeof(order), "%s %s:%d", itOrder->second.Kind ? itOrder->second.Kind : "order",
					itOrder->second.File, itOrder->second.Line);
			}

			log.ArmedOrders[order]++;
		}

		log.CarrierSamples++;
		log.WaitingSamples += view.Operations.empty() ? 0 : 1;

		for (auto const& [key, counts] : refused)
		{
			auto& total = log.Refused[key];

			for (size_t i = 0; i < counts.size(); ++i)
			{
				total.Most[i] = std::max(total.Most[i], counts[i]);
				total.Samples[i] += counts[i] > 0 ? 1 : 0;
			}
		}
	}

	void LogTransportLogOperations(HouseClass* pHouse, TransportLogHouse& log, const TransportLogView& view)
	{
		if (view.Operations.empty() || log.OperationLines >= TransportLogOperationLines)
			return;

		log.OperationLines++;
		auto const& macro = GetMacroState(pHouse);
		const int now = Unsorted::CurrentFrame;
		int starved = 0;
		int taken = 0;
		int busy = 0;
		std::string list;

		for (auto const& operation : view.Operations)
		{
			auto const& op = *operation.Op;
			int size = 0;

			for (auto const pMember : operation.Waiting)
				size += std::max(1, static_cast<int>(pMember->GetTechnoType()->Size));

			starved += operation.Starved ? 1 : 0;
			char item[160];
			std::snprintf(item, sizeof(item), " #%d %s: %d with no seat (size %d), %d transports, %d frames without one;", op.Id,
				OpClientName(op.Client), static_cast<int>(operation.Waiting.size()), size, static_cast<int>(op.Transports.size()),
				op.Transports.empty() ? now - op.LastTransportFrame : 0);
			AddToTransportLogList(list, item);
		}

		for (auto const pCarrier : view.Carriers)
		{
			if (TransportLogTypeOf(pCarrier->GetTechnoType()).Refused)
				continue;

			taken++;
			busy += IsInTransportOp(pHouse, pCarrier->UniqueID) ? 1 : 0;
		}

		Debug::Log("[NeuralAI] House %d transport log (TEMP) operations: %d open, %d with members without a seat, %d starved, %d carriers "
			"they take (%d in one), %d lost lately, money %d, income %d:%s frame %d.\n", pHouse->ArrayIndex,
			static_cast<int>(macro.TransportOps.size()), static_cast<int>(view.Operations.size()), starved, taken, busy,
			static_cast<int>(macro.OpLossSpots.size()), static_cast<int>(pHouse->Available_Money()), macro.BankIncomeRate, list.c_str(), now);
	}

	// Runs after the transport operations: their members have the seats of this tick.
	void LogTransportWaits(HouseClass* pHouse)
	{
		auto const pLog = GetTransportLog(pHouse);

		if (!pLog)
			return;

		const TransportLogTimer timer { *pLog };
		const int now = Unsorted::CurrentFrame;
		LogTransportLogTypes();
		FollowTransportLogMembers(pHouse, *pLog);

		if (pLog->SampleFrame >= 0 && now - pLog->SampleFrame < TransportLogSampleFrames)
			return;

		pLog->SampleFrame = now;
		const TransportLogView view = LookAtTransports(pHouse);
		SampleTransportLogCarriers(pHouse, *pLog, view);

		if (pLog->CarrierSamples % 2 == 1)
			LogTransportLogOperations(pHouse, *pLog, view);
	}

	// How many transports of a type can load at once around the staging cell of an operation, `most` at
	// most: the rules of PickOpBerth, but for the units that stand there now and the other operations.
	int CountTransportLogBerths(const NeuralTransportOperation& op, const TechnoTypeClass* pType, int most)
	{
		const bool flies = OpTypeFlies(pType);
		const int ownZone = flies ? -1 : MapClass::Instance.GetMovementZoneType(op.Staging, pType->MovementZone, false);
		std::vector<CellStruct> berths;

		auto const originLand = [&op](const CellStruct& cell)
		{
			auto const pCell = MapClass::Instance.CoordinatesLegal(cell) ? MapClass::Instance.TryGetCellAt(cell) : nullptr;

			return pCell && pCell->LandType != LandType::Water && !pCell->GetBuilding()
				&& MapClass::Instance.GetMovementZoneType(cell, MovementZone::Normal, false) == op.OriginZone;
		};

		auto const isBerth = [&](const CellStruct& cell)
		{
			auto const pCell = MapClass::Instance.CoordinatesLegal(cell) ? MapClass::Instance.TryGetCellAt(cell) : nullptr;

			if (!pCell || pCell->GetBuilding())
				return false;

			if (flies)
				return pCell->LandType != LandType::Beach && originLand(cell);

			if (MapClass::Instance.GetMovementZoneType(cell, pType->MovementZone, false) != ownZone)
				return false;

			for (int dy = -1; dy <= 1; ++dy)
			{
				for (int dx = -1; dx <= 1; ++dx)
				{
					if (originLand(CellStruct { static_cast<short>(cell.X + dx), static_cast<short>(cell.Y + dy) }))
						return true;
				}
			}

			return false;
		};

		for (int ring = 0; ring <= OpBerthRingCells; ++ring)
		{
			for (int dy = -ring; dy <= ring; ++dy)
			{
				for (int dx = -ring; dx <= ring; ++dx)
				{
					if (std::abs(dx) != ring && std::abs(dy) != ring)
						continue;

					const CellStruct cell { static_cast<short>(op.Staging.X + dx), static_cast<short>(op.Staging.Y + dy) };

					if (std::any_of(berths.begin(), berths.end(),
						[&cell](const CellStruct& berth) { return berth.DistanceFrom(cell) < OpBerthSpacingCells; }) || !isBerth(cell))
					{
						continue;
					}

					berths.push_back(cell);

					if (static_cast<int>(berths.size()) >= most)
						return most;
				}
			}
		}

		return static_cast<int>(berths.size());
	}

	// What the score of a transport type worked out (scoreFerryTransport).
	struct TransportLogScore
	{
		int Seats { 1 };
		int SizeLimit { 1 };
		int Demand { 0 };
		int Owned { 0 };
		int Capacity { 0 };
		int Idle { 0 };
		int Wanted { 0 };
		bool FarShort { false };
		int Penalty { 0 };
		int Money { 0 };
	};

	// What the new rules would say of a transport type next to what the rule of today says:
	// - by seats: as today, with the income in the place of the cash in the bank;
	// - by operation: one more than it has (or builds) when one that has been without a transport for
	//   OpStarvedFrames could ride in it and nothing free could take it, but never more than the
	//   operations need one by one (with the same loads, one each at least, and no more than can load
	//   around their staging cell at once), and not after losses in crossings;
	// - an idle one keeps a new one from being built when it can serve someone who waits, or for the
	//   demand out of the operations, which has no crossing, as today; not while the demand is far
	//   above what the fleet holds, whatever the cash.
	// The danger of the crossing is only told.
	void LogTransportFleet(HouseClass* pHouse, const TechnoTypeClass* pCandidate, const TransportLogScore& score)
	{
		auto const pLog = GetTransportLog(pHouse);

		if (!pLog || !pCandidate || score.Seats <= 0)
			return;

		const TransportLogTimer timer { *pLog };
		auto const& macro = GetMacroState(pHouse);
		const int now = Unsorted::CurrentFrame;
		const TransportLogView view = LookAtTransports(pHouse);
		const int loads = score.Seats * OpTripsPlanned;
		const int richLoads = (macro.BankIncomeRate >= TransportLogRichIncome && score.Demand >= score.Seats * 4)
			? std::max(1, (score.Seats * 3 + 1) / 2)
			: loads;
		const int wantedBySeats = std::max(1, std::min((score.Demand + loads - 1) / loads + 10,
			(score.Demand + richLoads - 1) / richLoads));
		auto const pCandidateAir = abstract_cast<const AircraftTypeClass*>(pCandidate);

		auto const couldServe = [&](const TransportLogOperation& operation)
		{
			auto const& op = *operation.Op;

			return CanTransportTypeLink(pCandidate, op.Staging, op.Landing) && CanTransportTypeComeTo(pHouse, pCandidate, op.Staging)
				&& std::any_of(operation.Waiting.begin(), operation.Waiting.end(), [&](FootClass* pMember)
					{
						auto const pMemberType = pMember->GetTechnoType();

						if (pCandidateAir && pCandidateAir->Carryall)
							return CarryallTypeCanLiftType(pCandidate, pMemberType);

						const int size = std::max(1, static_cast<int>(pMemberType->Size));

						return size <= score.SizeLimit && size <= score.Seats;
					});
		};

		int neededOneByOne = 0;
		int missing = 0;

		for (auto const& op : macro.TransportOps)
		{
			if (op.Over || op.Client == NeuralOpClient::Shuttle || op.Staging == CellStruct::Empty || op.Landing == CellStruct::Empty)
				continue;

			int size = 0;

			for (auto const& member : op.Members)
				size += (member.Size <= score.SizeLimit && member.Size <= score.Seats) ? member.Size : 0;

			if (size <= 0)
				continue;

			int needed = (size + loads - 1) / loads;

			if (needed > 1)
				needed = std::max(1, CountTransportLogBerths(op, pCandidate, needed));

			neededOneByOne += needed;
			missing += std::max(0, needed - static_cast<int>(op.Transports.size()));
		}

		int starved = 0;
		int starvedServed = 0;
		int starvedWithFree = 0;

		for (auto const& operation : view.Operations)
		{
			if (!operation.Starved)
				continue;

			starved++;

			if (!couldServe(operation))
				continue;

			starvedServed++;

			for (auto const pCarrier : view.Carriers)
			{
				if (!TransportLogTypeOf(pCarrier->GetTechnoType()).Refused && CouldTransportLogCarrierServe(pCarrier, operation)
					&& IsTransportLogCarrierFree(pHouse, pCarrier, operation))
				{
					starvedWithFree++;
					break;
				}
			}
		}

		// Idle for an operation that the type could serve too: one that stands in for a new one.
		int idleThatServe = 0;

		for (auto const pCarrier : view.Carriers)
		{
			if (TransportLogTypeOf(pCarrier->GetTechnoType()).Refused)
				continue;

			for (auto const& operation : view.Operations)
			{
				if (CouldTransportLogCarrierServe(pCarrier, operation) && IsTransportLogCarrierFree(pHouse, pCarrier, operation)
					&& couldServe(operation))
				{
					idleThatServe++;
					break;
				}
			}
		}

		int outside = 0;

		for (int size = 1; size <= std::min(15, score.SizeLimit); ++size)
		{
			const size_t index = static_cast<size_t>(size);
			outside += std::max(0, macro.FerryDemandSizeBySize[index] - pLog->AskedBefore[index]);
		}

		const int lost = static_cast<int>(std::count_if(macro.OpLossSpots.begin(), macro.OpLossSpots.end(),
			[now](const NeuralOpLossSpot& spot) { return now - spot.Frame < TransportLogLossFrames; }));
		const int wantedByOperation = (starvedServed > starvedWithFree && lost < TransportLogLossesMost)
			? std::min(score.Owned + 1, neededOneByOne)
			: 0;
		const int wantedNew = std::max(wantedBySeats, wantedByOperation);
		const bool farShortNew = score.Demand > std::max(1, score.Capacity * OpTripsPlanned) * FerryFleetFarShortTimes;
		const bool idleHoldsNew = !farShortNew && (idleThatServe > 0 || (score.Idle > 0 && outside > 0));
		const bool buildsToday = score.Owned < score.Wanted && (score.Idle <= 0 || score.FarShort);
		const bool buildsNew = score.Owned < wantedNew && !idleHoldsNew;
		pLog->Builds[buildsToday ? 1 : 0][buildsNew ? 1 : 0]++;

		// Every time the answers differ, and every fifth sample.
		if (pLog->FleetLines >= TransportLogFleetLines || (buildsToday == buildsNew && !IsAITickWindow(5 * TransportLogSampleFrames, 0)))
			return;

		pLog->FleetLines++;
		Debug::Log("[NeuralAI] House %d transport log (TEMP) fleet, %s: %d seats asked (%d out of the operations), %d owned with %d seats, "
			"%d idle, money %d, income %d; today wants %d, far short %d, builds %d; new by seats %d, by operation %d (%d starved, %d it could "
			"serve, %d of those with a free one, %d needed one by one, %d missing, %d lost lately, danger penalty %d), wants %d, %d idle "
			"that serve, far short %d, builds %d, frame %d.\n", pHouse->ArrayIndex, pCandidate->ID, score.Demand, outside, score.Owned,
			score.Capacity, score.Idle, score.Money, macro.BankIncomeRate, score.Wanted, score.FarShort ? 1 : 0, buildsToday ? 1 : 0,
			wantedBySeats, wantedByOperation, starved, starvedServed, starvedWithFree, neededOneByOne, missing, lost, score.Penalty,
			wantedNew, idleThatServe, farShortNew ? 1 : 0, buildsNew ? 1 : 0, now);
	}

	// Where a unit heads, as UpdateStuckUnits reads it (Empty: nowhere).
	CellStruct TransportLogGoalOf(const FootClass* pFoot)
	{
		AbstractClass* const pGoal = pFoot->Destination ? pFoot->Destination
			: (pFoot->MegaMission == Mission::AttackMove ? pFoot->MegaDestination : nullptr);

		return pGoal ? CellClass::Coord2Cell(pGoal->GetCoords()) : CellStruct::Empty;
	}

	// The trace of a unit that keeps to one spot and gets orders to go somewhere else: the last change
	// with the state of the unit, and with `past` the changes before it.
	void LogTransportLogSpot(HouseClass* pHouse, FootClass* pFoot, const TransportLogSpot& spot, const TransportLogChange& change,
		int missionBefore, bool past)
	{
		auto const pType = pFoot->GetTechnoType();
		const CellStruct here = pFoot->GetMapCoords();
		auto const pCell = pFoot->GetCell();
		auto const pTarget = abstract_cast<TechnoClass*>(pFoot->Target);
		const int targetCells = pTarget ? static_cast<int>(pTarget->GetMapCoords().DistanceFrom(here)) : -1;
		const CellStruct away = change.To != CellStruct::Empty ? change.To : change.From;
		std::string list;

		if (past)
		{
			const int size = static_cast<int>(spot.Changes.size());

			for (int i = std::max(0, spot.ChangeCount - size); i < spot.ChangeCount - 1; ++i)
			{
				auto const& old = spot.Changes[static_cast<size_t>(i % size)];
				char item[160];
				std::snprintf(item, sizeof(item), " frame %d (%d,%d) -> (%d,%d) by %s:%d;", old.Frame, old.From.X, old.From.Y, old.To.X,
					old.To.Y, old.File, old.Line);
				AddToTransportLogList(list, item);
			}
		}

		Debug::Log("[NeuralAI] House %d transport log (TEMP) spot: %s %u at (%d,%d) keeps to it for %d frames with %d orders to go "
			"elsewhere and %d dropped: (%d,%d) -> (%d,%d) by %s:%d, mission %d -> %d (queued %d, mega %d), moving %d, path %d (waits %d, "
			"delay %d), on bridge %d (bridge cell %d), zone %d to %d, target %u (%d cells away), %d passengers, work %s, frame %d%s%s\n",
			pHouse->ArrayIndex, pType->ID, pFoot->UniqueID, here.X, here.Y, change.Frame - spot.Since, spot.Orders, spot.Dropped,
			change.From.X, change.From.Y, change.To.X, change.To.Y, change.File, change.Line, missionBefore, spot.Mission,
			static_cast<int>(pFoot->QueuedMission), static_cast<int>(pFoot->MegaMission), pFoot->Locomotor->Is_Moving() ? 1 : 0,
			pFoot->PathDirections[0], pFoot->PathWaitTimes, pFoot->PathDelayTimer.GetTimeLeft(), pFoot->OnBridge ? 1 : 0,
			pCell && pCell->ContainsBridge() ? 1 : 0,
			MapClass::Instance.GetMovementZoneType(here, pType->MovementZone, pFoot->OnBridge),
			MapClass::Instance.GetMovementZoneType(away, pType->MovementZone, false), pTarget ? pTarget->UniqueID : 0u, targetCells,
			pFoot->Passengers.NumPassengers, DescribeTransportLogWork(pHouse, pFoot), change.Frame, past ? "; before:" : "",
			list.c_str());
	}

	// Looks at where every vehicle and soldier of the house heads, when its AI tick begins and when it is
	// over: a change between the two is an order of the tick, and one from its end to the next tick is
	// not. A unit that fires starts anew, as for UpdateStuckUnits.
	void FollowTransportLogSpots(HouseClass* pHouse, TransportLogHouse& log, bool tickEnd)
	{
		const int now = Unsorted::CurrentFrame;
		auto const& orders = LastOrderCaller[static_cast<size_t>(pHouse->ArrayIndex)];

		auto const look = [&](FootClass* pFoot, const TechnoTypeClass* pType)
		{
			if (!pType || !pFoot->IsAlive || pFoot->InLimbo || pFoot->SlaveOwner || pType->ResourceGatherer || pFoot->IsInAir())
				return;

			const CellStruct here = pFoot->GetMapCoords();
			const CellStruct goal = TransportLogGoalOf(pFoot);
			const int mission = static_cast<int>(pFoot->CurrentMission);
			auto& spot = log.Spots[pFoot->UniqueID];

			if (spot.SeenFrame < 0 || now - spot.SeenFrame > TransportLogSpotFrames || pFoot->IsFiring
				|| spot.Anchor.DistanceFrom(here) > TransportLogSpotCells)
			{
				if (spot.Told && log.SpotLines < TransportLogSpotLines)
				{
					log.SpotLines++;
					Debug::Log("[NeuralAI] House %d transport log (TEMP) spot: %s %u left (%d,%d) after %d frames with %d orders to go "
						"elsewhere and %d dropped, at (%d,%d), firing %d, frame %d.\n", pHouse->ArrayIndex, pType->ID, pFoot->UniqueID,
						spot.Anchor.X, spot.Anchor.Y, now - spot.Since, spot.Orders, spot.Dropped, here.X, here.Y,
						pFoot->IsFiring ? 1 : 0, now);
				}

				const int lines = spot.Lines;
				spot = TransportLogSpot {};
				spot.Anchor = here;
				spot.Since = now;
				spot.SeenFrame = now;
				spot.Goal = goal;
				spot.Mission = mission;
				spot.Lines = lines;
				return;
			}

			const CellStruct before = spot.Goal;
			const int missionBefore = spot.Mission;
			spot.SeenFrame = now;
			spot.Goal = goal;
			spot.Mission = mission;

			if (goal == before)
				return;

			const bool order = goal != CellStruct::Empty && here.DistanceFrom(goal) > TransportLogSpotGoalCells;
			const bool dropped = goal == CellStruct::Empty && here.DistanceFrom(before) > TransportLogSpotGoalCells;

			if (!order && !dropped)
				return;

			TransportLogChange change { now, before, goal, tickEnd ? "unnoted" : "engine", 0 };

			if (tickEnd)
			{
				auto const itOrder = orders.find(pFoot->UniqueID);

				if (itOrder != orders.end() && itOrder->second.File && itOrder->second.Frame == now)
				{
					change.File = itOrder->second.File;
					change.Line = itOrder->second.Line;
				}
			}

			spot.Orders += order ? 1 : 0;
			spot.Dropped += dropped ? 1 : 0;
			spot.Changes[static_cast<size_t>(spot.ChangeCount) % spot.Changes.size()] = change;
			spot.ChangeCount++;

			if (now - spot.Since < TransportLogSpotFrames || spot.Orders < TransportLogSpotOrders)
				return;

			char key[128];
			std::snprintf(key, sizeof(key), "%s by %s:%d", order ? "given" : "dropped", change.File, change.Line);
			log.SpotChanges[key]++;
			const bool first = !spot.Told;
			spot.Told = true;
			log.SpotUnits += first ? 1 : 0;

			if (log.SpotLines >= TransportLogSpotLines || spot.Lines >= TransportLogSpotUnitLines)
				return;

			log.SpotLines++;
			spot.Lines++;
			LogTransportLogSpot(pHouse, pFoot, spot, change, missionBefore, first);
		};

		for (auto const pUnit : UnitClass::Array)
		{
			if (pUnit && pUnit->Owner == pHouse)
				look(pUnit, pUnit->Type);
		}

		for (auto const pInf : InfantryClass::Array)
		{
			if (pInf && pInf->Owner == pHouse)
				look(pInf, pInf->Type);
		}
	}

	std::string DescribeTransportLogWaits(std::vector<int> waits)
	{
		if (waits.empty())
			return "none";

		std::sort(waits.begin(), waits.end());

		auto const at = [&waits](size_t percent) { return waits[(waits.size() - 1) * percent / 100]; };
		auto const over = [&waits](int frames)
		{
			return static_cast<int>(std::count_if(waits.begin(), waits.end(), [frames](int wait) { return wait > frames; }));
		};

		char text[160];
		std::snprintf(text, sizeof(text), "median %d, 75th %d, 90th %d, most %d, over 900 %d, over 1800 %d, over 3600 %d", at(50), at(75),
			at(90), waits.back(), over(900), over(1800), over(3600));

		return text;
	}

	// The totals of the match so far.
	void LogTransportLogSummary(HouseClass* pHouse, TransportLogHouse& log)
	{
		const int house = pHouse->ArrayIndex;
		const int now = Unsorted::CurrentFrame;
		// Members in operations now, and of those, the ones that have waited over 1800 frames by the beach.
		std::map<std::pair<int, int>, std::pair<int, int>> open;

		for (auto const& [uid, entry] : log.Members)
		{
			if (entry.LeftFrame >= 0)
				continue;

			auto& counts = open[{ static_cast<int>(entry.Client), entry.Kind }];
			counts.first++;
			counts.second += entry.AtBeach > OpStarvedFrames ? 1 : 0;
		}

		for (auto const& [key, counts] : open)
			log.Waits.try_emplace(key);

		for (auto const& [key, waits] : log.Waits)
		{
			if (key.second < 0 || key.second >= TransportLogKinds)
				continue;

			auto const itOpen = open.find(key);
			const std::pair<int, int> still = itOpen != open.end() ? itOpen->second : std::pair<int, int> { 0, 0 };

			Debug::Log("[NeuralAI] House %d transport log (TEMP) waits, %s of %s: %d landed, %d let go, %d lost; without a seat: %s; of it, by "
				"the beach: %s; with no transport in the operation: %s; %d in operations now (%d over 1800 by the beach), frame %d.\n",
				house, TransportLogKindNames[key.second], OpClientName(static_cast<NeuralOpClient>(key.first)), waits.Outcomes[0],
				waits.Outcomes[1], waits.Outcomes[2], DescribeTransportLogWaits(waits.NoSeat).c_str(),
				DescribeTransportLogWaits(waits.AtBeach).c_str(), DescribeTransportLogWaits(waits.NoTransport).c_str(), still.first,
				still.second, now);
		}

		Debug::Log("[NeuralAI] House %d transport log (TEMP) fleet totals: both build %d, only today %d, only the new rules %d, neither %d, "
			"frame %d.\n", house, log.Builds[1][1], log.Builds[1][0], log.Builds[0][1], log.Builds[0][0], now);

		for (auto const& [key, counts] : log.Refused)
		{
			Debug::Log("[NeuralAI] House %d transport log (TEMP) refused, %s: owned in %d of %d samples (%d at most); could take a member "
				"without a seat in %d of %d (%d at most), free in %d (%d), starved operation in %d (%d), frame %d.\n", house, key.c_str(),
				counts.Samples[0], log.CarrierSamples, counts.Most[0], counts.Samples[1], log.WaitingSamples, counts.Most[1],
				counts.Samples[2], counts.Most[2], counts.Samples[3], counts.Most[3], now);
		}

		auto const listOf = [](const std::map<std::string, int>& counts)
		{
			std::vector<std::pair<std::string, int>> sorted(counts.begin(), counts.end());
			std::stable_sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
			std::string list;

			for (size_t i = 0; i < sorted.size() && i < 12; ++i)
			{
				char item[160];
				std::snprintf(item, sizeof(item), " %s %d;", sorted[i].first.c_str(), sorted[i].second);
				AddToTransportLogList(list, item);
			}

			return list;
		};

		if (!log.ArmedWork.empty())
		{
			std::string work;

			for (auto const& [key, counts] : log.ArmedWork)
			{
				char item[96];
				std::snprintf(item, sizeof(item), " %s %d (%d needed);", key.c_str(), counts.first, counts.second);
				AddToTransportLogList(work, item);
			}

			Debug::Log("[NeuralAI] House %d transport log (TEMP) armed carriers that cross, in %d samples:%s last orders of the needed ones out "
				"of the operations:%s frame %d.\n", house, log.CarrierSamples, work.c_str(), listOf(log.ArmedOrders).c_str(), now);
		}

		if (log.SpotUnits > 0)
		{
			Debug::Log("[NeuralAI] House %d transport log (TEMP) spots: %d times a unit kept to a spot with orders to go elsewhere, changes "
				"then:%s frame %d.\n", house, log.SpotUnits, listOf(log.SpotChanges).c_str(), now);
		}

		Debug::Log("[NeuralAI] House %d transport log (TEMP) cost: %.3f ms a tick, %.3f ms at most, %d ticks, frame %d.\n", house,
			log.Ticks > 0 ? log.TotalMs / log.Ticks : 0.0, log.WorstMs, log.Ticks, now);

		std::erase_if(log.Spots, [now](const auto& entry) { return now - entry.second.SeenFrame > 2 * TransportLogSpotFrames; });
	}

	// Looks at the house when its AI tick begins and when it is over.
	struct TransportLogTick
	{
		explicit TransportLogTick(HouseClass* pHouse) : House { pHouse }
		{
			auto const pLog = GetTransportLog(pHouse);

			if (!pLog)
				return;

			const TransportLogTimer timer { *pLog };
			auto const& macro = GetMacroState(pHouse);
			const int age = Unsorted::CurrentFrame - macro.OpWaitingFrame;
			pLog->AskedBefore = macro.OpWaitingSizeBySize;

			if (macro.OpWaitingFrame < 0 || age < 0 || age > 600)
				pLog->AskedBefore.fill(0);

			FollowTransportLogSpots(pHouse, *pLog, false);
		}

		~TransportLogTick()
		{
			auto const pLog = GetTransportLog(this->House);

			if (!pLog)
				return;

			{
				const TransportLogTimer timer { *pLog };
				const int now = Unsorted::CurrentFrame;
				FollowTransportLogSpots(this->House, *pLog, true);

				if (now - pLog->SummaryFrame >= TransportLogSummaryFrames)
				{
					pLog->SummaryFrame = now;
					LogTransportLogSummary(this->House, *pLog);
				}
			}

			pLog->TotalMs += pLog->TickMs;
			pLog->WorstMs = std::max(pLog->WorstMs, pLog->TickMs);
			pLog->TickMs = 0.0;
			pLog->Ticks++;
		}

		TransportLogTick(const TransportLogTick&) = delete;
		TransportLogTick& operator=(const TransportLogTick&) = delete;

		HouseClass* House;
	};
}
