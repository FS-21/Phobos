// NeuralAI.TransportLog.inl: TEMP diagnostic (transport design, commit T1, 2026-12-01). Before any new
// rule for the transports is written, it measures what they would change: how long the members of the
// transport operations go without a seat, how many transports the rule of today and the new ones
// want, the rides that MCVs look for out of the operations and why they have none, the carriers no
// operation takes, what the armed carriers do, what gives and takes away the
// destination of the units that keep to one spot, and where the carryalls leave the deployers.
// It only reads the game and the state of the AI, and no decision reads what it keeps. It takes no
// random numbers, calls nothing that keeps or drops an answer (GetOpCarrier, HasNoManualEnter,
// IsTransportFreeForOp and FindSafeIslandLandingCell do), and runs in training only.
// Part of NeuralAI.cpp (included in order; one translation unit).

namespace
{
	constexpr int TransportLogSampleFrames = 900;
	constexpr int TransportLogSummaryFrames = 9000;
	// A member let go that joins no other operation in this time is done waiting. Not an MCV or another
	// deployer: for them, only landing, unpacking, a loss or a new owner ends the wait.
	constexpr int TransportLogForgetFrames = 18000;
	// Frames between two looks of a house that still counts them (one out of the match has no ticks).
	constexpr int TransportLogGapMost = 450;
	// A deployer that is gone unpacked when a newer building of its kind stands this near.
	constexpr double TransportLogUnpackCells = 5.0;
	// The members without a seat wait up to this far from the staging cell (UpdateTransportOperation).
	constexpr double TransportLogBeachCells = 2.0 * (OpBerthRingCells + OpBerthWaitCells);
	// The new rules: the income that counts as rich, and the losses in crossings within a time that
	// keep operations without a transport from asking for one more.
	constexpr int TransportLogRichIncome = 4000;
	constexpr int TransportLogLossFrames = 9000;
	constexpr int TransportLogLossesMost = 2;
	// A unit on one spot: this long, and this many orders to go somewhere else.
	constexpr int TransportLogSpotFrames = 450;
	constexpr int TransportLogSpotOrdersLeast = 3;
	constexpr double TransportLogSpotCells = 1.5;
	constexpr double TransportLogSpotGoalCells = 2.5;
	// Lines: of each house, but for the types, of the match. A line must fit the buffer of Debug::Log
	// (4096 characters), so the lists in one stop at TransportLogListChars.
	constexpr int TransportLogWaitLines = 60;
	constexpr int TransportLogFleetLines = 120;
	constexpr int TransportLogOperationLines = 120;
	constexpr int TransportLogSpotLines = 80;
	constexpr int TransportLogSpotUnitLines = 10;
	constexpr int TransportLogAirliftLines = 60;
	constexpr int TransportLogSearchLines = 60;
	constexpr int TransportLogTakenLines = 40;
	constexpr int TransportLogTypeLines = 150;
	// The list of types begins at this frame, with a few of them a tick: the first AI tick of a match is
	// already one of its heaviest.
	constexpr int TransportLogTypesFrame = 300;
	constexpr int TransportLogTypesATick = 8;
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

	// How a member of the operations has waited, until it lands, unpacks, is lost, has a new owner or stays
	// let go for long (deployers never do, TransportLogForgetFrames): the
	// frames with no seat, those of them near the staging cell of its operation (not walking to it),
	// and those in an operation with no transport. Target: where its last operation takes it, a cell and
	// no zone number, as they change. Cell: where it was last seen on the map. Building: what it
	// deploys into. Was*: how the last look found it.
	struct TransportLogMember
	{
		NeuralOpClient Client { NeuralOpClient::Wave };
		int Kind { 0 };
		const char* TypeId { "" };
		int OpId { -1 };
		CellStruct Target { CellStruct::Empty };
		CellStruct Cell { CellStruct::Empty };
		const BuildingTypeClass* Building { nullptr };
		int Operations { 0 };
		int FirstFrame { 0 };
		int SeenFrame { -1 };
		// When it left its last operation (-1: it is in one).
		int LeftFrame { -1 };
		int NoSeat { 0 };
		int AtBeach { 0 };
		// AtBeach when it joined its operation.
		int BeachBefore { 0 };
		int NoTransport { 0 };
		bool WasNoSeat { false };
		bool WasAtBeach { false };
		bool WasNoTransport { false };
	};

	enum class TransportLogOutcome : uint8_t
	{
		Landed,
		LetGo,
		Lost,
		Unpacked,
		Taken
	};

	constexpr const char* TransportLogOutcomeNames[] = { "landed", "let go", "lost", "unpacked", "new owner" };
	constexpr size_t TransportLogOutcomes = 5;

	// The members of one client and kind that are done waiting.
	struct TransportLogWaits
	{
		std::array<int, TransportLogOutcomes> Outcomes {};
		std::vector<int> NoSeat {};
		std::vector<int> AtBeach {};
		std::vector<int> NoTransport {};
	};

	// Waits in steps of 450 frames: [0] counts those of none, [n] those over 450 (n - 1) frames and up to
	// 450 n, and the last one all the longer ones. They add up over many matches, unlike percentiles.
	// Most: the longest wait of all.
	struct TransportLogSteps
	{
		std::array<int, 41> Counts {};
		int Most { 0 };
	};

	// The longest wait without a seat by the beach of a member of an operation: in the operation (Here) and
	// with its earlier ones (All). Mcv*: of its MCVs (-1: none).
	struct TransportLogOpWaits
	{
		NeuralOpClient Client { NeuralOpClient::Wave };
		int Here { 0 };
		int All { 0 };
		int McvHere { -1 };
		int McvAll { -1 };
	};

	// The operations of one client and end.
	struct TransportLogOpTotals
	{
		int Operations { 0 };
		int WithMcv { 0 };
		TransportLogSteps Here {};
		TransportLogSteps All {};
		TransportLogSteps McvHere {};
		TransportLogSteps McvAll {};
	};

	// The transport types scored in one sample of the fleet, or built by the rule of a first heavy
	// transport (NoteTransportLogHeavy), of those that could serve an operation
	// without a transport for OpStarvedFrames: whether one of them says to build by the rule of today
	// and by the new ones, and whether nothing free could take a member of such an operation.
	struct TransportLogSample
	{
		int Frame { -1 };
		bool Serves { false };
		bool NoneFree { false };
		bool Today { false };
		bool New { false };
	};

	// A type the house could build but for its tier (IsUnitTierAllowed), once every TransportLogSampleFrames
	// at most: the times, and those a member without a seat, or one of a starved operation, needed it.
	struct TransportLogTier
	{
		int Frame { -1 };
		int Times { 0 };
		int Needed { 0 };
		int Starved { 0 };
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

	// A unit and the spot it keeps to: where, since when, and where it headed at the last look. Noted: it
	// got orders there (TransportLogSpotOrders). Every unit has one, read twice a tick: it stays small.
	struct TransportLogSpot
	{
		DWORD UnitID { 0 };
		CellStruct Anchor { CellStruct::Empty };
		int Since { 0 };
		int SeenFrame { -1 };
		CellStruct Goal { CellStruct::Empty };
		int Mission { -1 };
		bool Noted { false };
	};

	// The orders of a unit to go somewhere else while it keeps to its spot and those dropped before it got
	// there, and the last changes. Lines: those of the unit on all its spots.
	struct TransportLogSpotOrders
	{
		int Orders { 0 };
		int Dropped { 0 };
		bool Told { false };
		int Lines { 0 };
		int ChangeCount { 0 };
		std::array<TransportLogChange, 6> Changes {};
	};

	constexpr const char* TransportLogAirliftNames[] = { "rescue", "evacuation", "strike APC", "stranded harvester", "island",
		"expansion", "straggler", "none" };

	// A job of a carryall aircraft (AirliftJobs) from the first look at it. Cell and Goal: where its vehicle
	// was and headed then. Site: of a deployer (DeployOrders; Empty with none), at the first look, when it
	// was lifted and at the last look. GaveUp: the sites the deployer gave up while the carryall came for
	// it, and those by the rule of DeployerNoMoveFrames (GaveUpStill).
	struct TransportLogAirlift
	{
		const char* CarrierType { "" };
		DWORD CargoID { 0 };
		const char* CargoType { "" };
		bool Deployer { false };
		AirliftKind Kind { AirliftKind::None };
		int Frame { -1 };
		CellStruct Cell { CellStruct::Empty };
		CellStruct Goal { CellStruct::Empty };
		CellStruct FirstDrop { CellStruct::Empty };
		CellStruct Drop { CellStruct::Empty };
		CellStruct FirstSite { CellStruct::Empty };
		CellStruct LiftSite { CellStruct::Empty };
		CellStruct Site { CellStruct::Empty };
		int OrderFrame { -1 };
		int LiftFrame { -1 };
		int Retries { 0 };
		bool Comes { false };
		int GaveUp { 0 };
		int GaveUpStill { 0 };
		bool Seen { false };
	};

	// Jobs of the match so far. Those of deployers: with a drop away from the site when the job began (the next
	// waypoint of a route, say), with a site given up while the carryall came, and, set down with a
	// site, with a drop away from it by then, or left away from it.
	struct TransportLogAirlifts
	{
		int Jobs { 0 };
		int SetDown { 0 };
		int NotAboard { 0 };
		int Gone { 0 };
		int Deployers { 0 };
		int DeployersSetDown { 0 };
		int WithSite { 0 };
		int DropNotSite { 0 };
		int GaveUp { 0 };
		int GaveUpStill { 0 };
		int SetDownWithSite { 0 };
		int OldDrop { 0 };
		int AwayFromSite { 0 };
	};

	// How the search of an MCV for a ride ended (Open: it has not). LandField and LandUnpack: by the rule of
	// land before islands (IslandMcvWaitFrames).
	enum class TransportLogSearchEnd : uint8_t
	{
		Boarded,
		Airlifted,
		Operation,
		LandField,
		LandUnpack,
		Unpacked,
		Other,
		Lost,
		Taken,
		Open
	};

	constexpr const char* TransportLogSearchEndNames[] = { "boarded a transport", "lifted by a carryall", "joined an operation",
		"land rule, to a field", "land rule, unpacked", "unpacked by another rule", "another reason", "lost", "new owner" };
	constexpr size_t TransportLogSearchEnds = 9;

	// Waits without a ride that count apart, and the reasons of the criterion, in its order.
	constexpr std::array<int, 3> TransportLogSearchMarks { 900, 1800, 2250 };
	constexpr size_t TransportLogSearchMark = 1;
	constexpr int TransportLogSearchDecides = 1800;
	static_assert(TransportLogSearchMarks[TransportLogSearchMark] == TransportLogSearchDecides);
	constexpr const char* TransportLogReasonNames[] = { "no transport can carry it there", "all of them in operations",
		"the loader looks after another deployer", "the troops go first", "one is reserved but not there", "other or not known" };
	constexpr size_t TransportLogReasons = 6;
	constexpr size_t TransportLogReasonUnknown = 5;

	// A search of a yard MCV for a ride to an island: from when its wait (IslandMcvWaits, as WaitSince) is
	// first seen refreshed, or from when it wants the island again after a ride. NoRide: the frames that the
	// looks found no ride under way (IsIslandMcvRideUnderWay). LastFrame: the last look that found the wait
	// refreshed. FreeTurns: the AI ticks with no ride and a transport that could carry it out of the
	// operations; TroopTurns: of those, the ones when the loader let the troops go first. Reserved: the last
	// transport the loader reserved for it, and when. Taken: the reserved ones that went to an operation
	// without the MCV, each counted once.
	struct TransportLogSearch
	{
		int WaitSince { -1 };
		int Since { -1 };
		int LastFrame { -1 };
		const char* TypeId { "" };
		const BuildingTypeClass* Building { nullptr };
		CellStruct Cell { CellStruct::Empty };
		bool Ride { false };
		int NoRide { 0 };
		std::array<bool, 3> Reached {};
		int FreeTurns { 0 };
		int TroopTurns { 0 };
		DWORD Reserved { 0 };
		int ReservedFrame { -1 };
		std::vector<DWORD> Taken {};
		bool Over { false };
		bool Seen { false };
	};

	// Searches: how many, how many reached each mark, and the waits without a ride and in all. Taken: those
	// that lost a reserved transport to an operation, and of them, those that reached 1800 frames.
	struct TransportLogSearchTotals
	{
		int Searches { 0 };
		std::array<int, 3> Reached {};
		int Taken { 0 };
		int TakenMark { 0 };
		TransportLogSteps NoRide {};
		TransportLogSteps All {};
	};

	// What the ferry loader did in its last tick: the deployer it looks after, the island goal, the
	// transports it gave to the troops before that deployer, and the one it reserved for the deployer.
	struct TransportLogLoader
	{
		int Frame { -1 };
		DWORD Deployer { 0 };
		CellStruct Goal { CellStruct::Empty };
		std::vector<DWORD> TroopsFirst {};
		DWORD Reserved { 0 };
	};

	struct TransportLogHouse
	{
		int MatchSerial { -1 };
		int LookFrame { -1 };
		int SampleFrame { -1 };
		int SummaryFrame { 0 };
		std::map<DWORD, TransportLogMember> Members {};
		std::map<std::pair<int, int>, TransportLogWaits> Waits {};
		// The rides over, by MCVs (0) and other deployers (1) and by outcome: each wait without a seat by
		// the beach, over all the operations from when the unit began to look for a ride until it
		// landed, unpacked, was lost or had a new owner.
		std::array<std::array<TransportLogSteps, TransportLogOutcomes>, 2> Rides {};
		// The operations open now by Id; those that ended in this tick, and whether well (with landed
		// members and no failure); and the totals by client and end.
		std::map<int, TransportLogOpWaits> OpWaits {};
		std::map<int, bool> OpEnds {};
		std::map<std::pair<int, bool>, TransportLogOpTotals> OpTotals {};
		// What the operations asked for at the end of the last tick: the demand of this one holds it.
		std::array<int, 16> AskedBefore {};
		// Transport types scored in the samples, by what the rule of today says and the new ones say
		// (0: do not build, 1: build).
		std::array<std::array<int, 2>, 2> Builds {};
		// The samples of the fleet (one for the house every TransportLogSampleFrames), those with an
		// operation without a transport for OpStarvedFrames, and of these, those with no type scored and
		// with none that could serve it. All by whether one such operation has nothing free (1) or each has
		// something free (0): of those a scored type could serve in the rest, then as Builds.
		int FleetSamples { 0 };
		int StarvedSamples { 0 };
		std::array<int, 2> StarvedNotScored {};
		std::array<int, 2> StarvedNoType {};
		std::array<std::array<std::array<int, 2>, 2>, 2> StarvedBuilds {};
		TransportLogSample Sample {};
		std::map<std::string, TransportLogTier> Tiers {};
		bool Ended { false };
		int CarrierSamples { 0 };
		int WaitingSamples { 0 };
		std::map<std::string, TransportLogRefused> Refused {};
		// Armed carriers that cross, by what they were doing: seen, and of those, needed by a member
		// with no seat; and the last order noted on the needed ones out of the operations.
		std::map<std::string, std::pair<int, int>> ArmedWork {};
		std::map<std::string, int> ArmedOrders {};
		// Of the vehicles (0) and of the soldiers (1), each list by ID.
		std::array<std::vector<TransportLogSpot>, 2> Spots {};
		// By unit, of those that ever got such orders. Key access only.
		std::unordered_map<DWORD, TransportLogSpotOrders> SpotOrders {};
		int SpotUnits { 0 };
		std::map<std::string, int> SpotChanges {};
		// By MCV. SearchesBegun counts every search, also those still open.
		std::map<DWORD, TransportLogSearch> Searches {};
		int SearchesBegun { 0 };
		std::array<TransportLogSearchTotals, TransportLogSearchEnds> SearchEnds {};
		// Why those that reached each mark had no ride then. SearchBusy: the transports in operations of the
		// searches with the second reason at 1800 frames, by client (waves, economy, others).
		std::array<std::array<int, TransportLogReasons>, 3> SearchReasons {};
		std::array<int, 3> SearchBusy {};
		// FreeTurns and TroopTurns of all the searches, and of those that reached 1800 frames, until then,
		// with how many of these had such turns at all. UnseenTurns: turns with no ride and no loader seen.
		int FreeTurns { 0 };
		int TroopTurns { 0 };
		int FreeTurnsMark { 0 };
		int TroopTurnsMark { 0 };
		int SearchesTroops { 0 };
		int UnseenTurns { 0 };
		// Reserved transports that went to an operation without their MCV, by client (waves, economy,
		// others): how many, and the time since the reservation, in steps of 450 frames ([0]: the same tick).
		std::array<int, 3> TakenBy {};
		std::array<TransportLogSteps, 3> TakenAfter {};
		int TakenLines { 0 };
		int SearchLines { 0 };
		TransportLogLoader Loader {};
		// By carryall.
		std::map<DWORD, TransportLogAirlift> Airlifts {};
		TransportLogAirlifts AirliftTotals {};
		int AirliftLines { 0 };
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

	// The transports and the operations of the house now. The pointers are good until the next order. All
	// that its callers work out depends on an operation, but for the sample of the carriers, which asks
	// for all of them (allCarriers): with none to look at, the rest get an empty view.
	TransportLogView LookAtTransports(HouseClass* pHouse, bool allCarriers)
	{
		TransportLogView view {};
		auto const& macro = GetMacroState(pHouse);
		const int now = Unsorted::CurrentFrame;

		auto const isSkipped = [](const NeuralTransportOperation& op)
		{
			return op.Over || op.Client == NeuralOpClient::Shuttle || op.Staging == CellStruct::Empty || op.Landing == CellStruct::Empty;
		};

		if (!allCarriers && std::all_of(macro.TransportOps.begin(), macro.TransportOps.end(), isSkipped))
			return view;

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
			if (isSkipped(op))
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

	// Whether a carrier that operations take is free to take a member without a seat of this operation.
	bool HasTransportLogFreeCarrier(HouseClass* pHouse, const TransportLogView& view, const TransportLogOperation& operation)
	{
		return std::any_of(view.Carriers.begin(), view.Carriers.end(), [&](FootClass* pCarrier)
			{
				return !TransportLogTypeOf(pCarrier->GetTechnoType()).Refused && CouldTransportLogCarrierServe(pCarrier, operation)
					&& IsTransportLogCarrierFree(pHouse, pCarrier, operation);
			});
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

	// The list of types of the match so far: the kind (vehicles, aircraft, soldiers) and the type it goes on
	// with, and what it found.
	struct TransportLogTypeList
	{
		int MatchSerial { -1 };
		int Kind { 0 };
		int Next { 0 };
		int Taken { 0 };
		int Carriers { 0 };
		int Crossing { 0 };
		int Armed { 0 };
		int Listed { 0 };
	};

	// Once a match: every type whose answer changes with the new definition, or that is a carrier that
	// crosses though no operation takes it. A few types a tick, or all those left when the match is over.
	void LogTransportLogTypes(bool matchOver)
	{
		static TransportLogTypeList list;

		if (list.MatchSerial != NeuralMatchSerial)
		{
			list = TransportLogTypeList {};
			list.MatchSerial = NeuralMatchSerial;
		}

		if (list.Kind > 2 || (!matchOver && Unsorted::CurrentFrame < TransportLogTypesFrame))
			return;

		auto const note = [](const TechnoTypeClass* pType)
		{
			if (!pType)
				return;

			auto const& facts = TransportLogTypeOf(pType);
			const bool takes = !facts.Refused;
			const bool crossingCarrier = facts.Carrier && facts.Crosses;
			const bool wouldTake = crossingCarrier && !pType->Gunner && !facts.NoUnload
				&& pType->WhatAmI() != AbstractType::InfantryType;

			list.Taken += takes ? 1 : 0;
			list.Carriers += facts.Carrier ? 1 : 0;
			list.Crossing += crossingCarrier ? 1 : 0;
			list.Armed += crossingCarrier && facts.Armed ? 1 : 0;

			if (wouldTake == takes && (takes || !crossingCarrier))
				return;

			if (list.Listed++ >= TransportLogTypeLines)
				return;

			Debug::Log("[NeuralAI] Transport log (TEMP) type %s: an operation takes it %d (%s), would %d, carrier %d, crosses %d, armed %d, "
				"carryall %d, seats %d, size limit %d, gunner %d, open topped %d, no manual enter %d, no manual unload %d, payload %d, "
				"naval %d, movement %d, speed %d, tech level %d.\n", pType->ID, takes ? 1 : 0, takes ? "yes" : facts.Refused,
				wouldTake ? 1 : 0, facts.Carrier ? 1 : 0, facts.Crosses ? 1 : 0, facts.Armed ? 1 : 0, facts.Carryall ? 1 : 0,
				pType->Passengers, static_cast<int>(pType->SizeLimit), pType->Gunner ? 1 : 0, pType->OpenTopped ? 1 : 0,
				facts.NoEnter ? 1 : 0, facts.NoUnload ? 1 : 0, facts.Payload ? 1 : 0, pType->Naval ? 1 : 0,
				static_cast<int>(pType->MovementZone), static_cast<int>(pType->SpeedType), pType->TechLevel);
		};

		int looked = 0;

		auto const look = [&note, &looked, matchOver](auto const& types)
		{
			for (; list.Next < types.Count && (matchOver || looked < TransportLogTypesATick); ++looked)
				note(types.GetItem(list.Next++));

			if (list.Next >= types.Count)
			{
				list.Kind++;
				list.Next = 0;
			}
		};

		if (list.Kind == 0)
			look(UnitTypeClass::Array);

		if (list.Kind == 1)
			look(AircraftTypeClass::Array);

		if (list.Kind == 2)
			look(InfantryTypeClass::Array);

		if (list.Kind <= 2)
			return;

		Debug::Log("[NeuralAI] Transport log (TEMP) types: an operation takes %d, %d are carriers by the new definition, %d of them cross "
			"(%d armed), %d types to look at (%d lines at most), frame %d.\n", list.Taken, list.Carriers, list.Crossing, list.Armed,
			list.Listed, TransportLogTypeLines, Unsorted::CurrentFrame);
	}

	void AddTransportLogStep(TransportLogSteps& steps, int frames)
	{
		steps.Counts[std::min(steps.Counts.size() - 1, static_cast<size_t>((std::max(0, frames) + 449) / 450))]++;
		steps.Most = std::max(steps.Most, frames);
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

		if (entry.Kind <= 1)
			AddTransportLogStep(log.Rides[static_cast<size_t>(entry.Kind)][result], entry.AtBeach);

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

	// On the ground it was going to, by the zones of now.
	bool HasTransportLogMemberLanded(FootClass* pFoot, const TransportLogMember& entry)
	{
		if (pFoot->InLimbo || entry.Target == CellStruct::Empty)
			return false;

		const int zone = OpFootGroundZone(pFoot);

		return zone >= 0 && zone == OpCellGroundZone(entry.Target, false);
	}

	// How an MCV or another deployer that is gone ended. Building: what it deploys into; cell: where it was
	// last seen.
	TransportLogOutcome EndOfTransportLogDeployer(HouseClass* pHouse, DWORD uid, const BuildingTypeClass* pBuilding,
		const CellStruct& cell)
	{
		for (auto const pUnit : UnitClass::Array)
		{
			if (pUnit && pUnit->UniqueID == uid)
			{
				if (pUnit->IsAlive && pUnit->Health > 0 && pUnit->Owner != pHouse)
					return TransportLogOutcome::Taken;

				break;
			}
		}

		for (auto const pBld : pHouse->Buildings)
		{
			if (pBld && pBld->IsAlive && !pBld->InLimbo && pBld->Type && pBld->Type == pBuilding && pBld->UniqueID > uid
				&& pBld->GetMapCoords().DistanceFrom(cell) <= TransportLogUnpackCells)
			{
				return TransportLogOutcome::Unpacked;
			}
		}

		return TransportLogOutcome::Lost;
	}

	void NoteTransportLogOpWait(TransportLogOpWaits& waits, const TransportLogMember& entry)
	{
		const int here = entry.AtBeach - entry.BeachBefore;
		waits.Here = std::max(waits.Here, here);
		waits.All = std::max(waits.All, entry.AtBeach);

		if (entry.Kind == 0)
		{
			waits.McvHere = std::max(waits.McvHere, here);
			waits.McvAll = std::max(waits.McvAll, entry.AtBeach);
		}
	}

	// An operation ends (endOp, before its members go): well when it landed members and did not fail.
	void NoteTransportLogOpEnd(HouseClass* pHouse, const NeuralTransportOperation& op, bool failed)
	{
		auto const pLog = GetTransportLog(pHouse);

		if (pLog && op.Client != NeuralOpClient::Shuttle)
			pLog->OpEnds[op.Id] = !failed && op.Landed > 0;
	}

	// Follows every member of the operations of the house, but for the shuttles of harvesters. Frames since
	// the last look count as that look found the member.
	void FollowTransportLogMembers(HouseClass* pHouse, TransportLogHouse& log)
	{
		auto const& macro = GetMacroState(pHouse);
		const int now = Unsorted::CurrentFrame;
		const int lastLook = log.LookFrame;
		log.LookFrame = now;

		if (macro.TransportOps.empty() && log.Members.empty() && log.OpEnds.empty())
			return;

		// The units of the operations and the members that are followed, by ID, with those found below. Only
		// the IDs come from the maps, and they are sorted: the order of the maps changes nothing.
		std::vector<std::pair<DWORD, FootClass*>> foots;
		foots.reserve(macro.TransportOpOf.size() + log.Members.size());

		for (auto const& entry : macro.TransportOpOf)
			foots.emplace_back(entry.first, nullptr);

		for (auto const& entry : log.Members)
			foots.emplace_back(entry.first, nullptr);

		std::sort(foots.begin(), foots.end(), [](auto const& a, auto const& b) { return a.first < b.first; });
		foots.erase(std::unique(foots.begin(), foots.end(), [](auto const& a, auto const& b) { return a.first == b.first; }), foots.end());

		auto const findEntry = [&foots](DWORD uid) -> std::pair<DWORD, FootClass*>*
		{
			auto const itFoot = std::lower_bound(foots.begin(), foots.end(), uid, [](auto const& foot, DWORD id) { return foot.first < id; });

			return itFoot != foots.end() && itFoot->first == uid ? &*itFoot : nullptr;
		};

		auto const findFoot = [&findEntry](DWORD uid) -> FootClass*
		{
			auto const pEntry = findEntry(uid);

			return pEntry ? pEntry->second : nullptr;
		};

		auto const collect = [pHouse, &findEntry](FootClass* pFoot)
		{
			if (!pFoot || pFoot->Owner != pHouse || !pFoot->IsAlive || pFoot->Health <= 0)
				return;

			if (auto const pEntry = findEntry(pFoot->UniqueID))
				pEntry->second = pFoot;
		};

		for (auto const pUnit : UnitClass::Array)
			collect(pUnit);

		for (auto const pInf : InfantryClass::Array)
			collect(pInf);

		auto const addFrames = [now, lastLook](TransportLogMember& entry)
		{
			if (lastLook < 0 || now - lastLook > TransportLogGapMost || entry.SeenFrame != lastLook || entry.LeftFrame >= 0)
				return;

			const int frames = now - lastLook;
			entry.NoSeat += entry.WasNoSeat ? frames : 0;
			entry.AtBeach += entry.WasAtBeach ? frames : 0;
			entry.NoTransport += entry.WasNoTransport ? frames : 0;
		};

		auto const noteWait = [&log](const TransportLogMember& entry)
		{
			if (auto const itWaits = log.OpWaits.find(entry.OpId); itWaits != log.OpWaits.end())
				NoteTransportLogOpWait(itWaits->second, entry);
		};

		for (auto const& op : macro.TransportOps)
		{
			if (op.Over || op.Client == NeuralOpClient::Shuttle)
				continue;

			log.OpWaits[op.Id].Client = op.Client;

			for (auto const& member : op.Members)
			{
				auto const pFoot = findFoot(member.UniqueID);
				auto const pType = pFoot ? pFoot->GetTechnoType() : nullptr;

				if (!pType)
					continue;

				auto const [it, added] = log.Members.try_emplace(member.UniqueID);
				auto& entry = it->second;

				if (added)
					entry.FirstFrame = now;
				else
					addFrames(entry);

				if (entry.OpId != op.Id || entry.LeftFrame >= 0)
				{
					// From one operation straight to another, with the wait of the last look in the old one.
					if (entry.LeftFrame < 0)
						noteWait(entry);

					entry.Operations++;
					entry.BeachBefore = entry.AtBeach;
				}

				entry.Client = member.Client;
				entry.Kind = TransportLogKindOf(pType);
				entry.TypeId = pType->ID;
				entry.OpId = op.Id;
				entry.Target = member.Target;
				entry.Building = pType->DeploysInto;

				if (!pFoot->InLimbo)
					entry.Cell = pFoot->GetMapCoords();

				entry.SeenFrame = now;
				entry.LeftFrame = -1;
				entry.WasNoSeat = !member.Aboard && !member.Transport && member.Work == NeuralShuttleWork::None;
				entry.WasAtBeach = entry.WasNoSeat && op.Staging != CellStruct::Empty
					&& pFoot->GetMapCoords().DistanceFrom(op.Staging) <= TransportLogBeachCells;
				entry.WasNoTransport = entry.WasNoSeat && op.Transports.empty();
				noteWait(entry);
			}
		}

		// Out of the operations: on the ground it went to, gone, or let go (a seat may come with its next
		// operation). A deployer let go is looked at until its wait is over.
		for (auto it = log.Members.begin(); it != log.Members.end();)
		{
			auto& entry = it->second;

			if (entry.SeenFrame == now)
			{
				++it;
				continue;
			}

			auto const pFoot = findFoot(it->first);
			const bool leaves = entry.LeftFrame < 0;

			if (leaves)
			{
				addFrames(entry);
				noteWait(entry);
				entry.LeftFrame = now;
			}

			const bool deployer = entry.Kind <= 1;

			if (pFoot && !pFoot->InLimbo)
				entry.Cell = pFoot->GetMapCoords();

			if (!pFoot)
			{
				FinishTransportLogMember(pHouse, log, it->first, entry, deployer
					? EndOfTransportLogDeployer(pHouse, it->first, entry.Building, entry.Cell)
					: (leaves ? TransportLogOutcome::Lost : TransportLogOutcome::LetGo));
				it = log.Members.erase(it);
			}
			else if ((leaves || deployer) && HasTransportLogMemberLanded(pFoot, entry))
			{
				FinishTransportLogMember(pHouse, log, it->first, entry, TransportLogOutcome::Landed);
				it = log.Members.erase(it);
			}
			else if (!deployer && now - entry.LeftFrame >= TransportLogForgetFrames)
			{
				FinishTransportLogMember(pHouse, log, it->first, entry, TransportLogOutcome::LetGo);
				it = log.Members.erase(it);
			}
			else
			{
				++it;
			}
		}

		for (auto const& [id, well] : log.OpEnds)
		{
			auto const itWaits = log.OpWaits.find(id);

			if (itWaits == log.OpWaits.end())
				continue;

			auto const& waits = itWaits->second;
			auto& totals = log.OpTotals[{ static_cast<int>(waits.Client), well }];
			totals.Operations++;
			AddTransportLogStep(totals.Here, waits.Here);
			AddTransportLogStep(totals.All, waits.All);

			if (waits.McvHere >= 0)
			{
				totals.WithMcv++;
				AddTransportLogStep(totals.McvHere, waits.McvHere);
				AddTransportLogStep(totals.McvAll, waits.McvAll);
			}

			log.OpWaits.erase(itWaits);
		}

		log.OpEnds.clear();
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
		LogTransportLogTypes(false);
		FollowTransportLogMembers(pHouse, *pLog);

		if (pLog->SampleFrame >= 0 && now - pLog->SampleFrame < TransportLogSampleFrames)
			return;

		pLog->SampleFrame = now;
		const TransportLogView view = LookAtTransports(pHouse, true);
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

	// Whether the house could build one of this type that takes a member without a seat of this operation
	// across: it comes to the beach from its factory, makes the crossing and has room for the member.
	bool CouldTransportLogTypeServe(HouseClass* pHouse, const TechnoTypeClass* pType, int seats, int sizeLimit,
		const TransportLogOperation& operation)
	{
		auto const& op = *operation.Op;
		auto const pAirType = abstract_cast<const AircraftTypeClass*>(pType);

		return CanTransportTypeLink(pType, op.Staging, op.Landing) && CanTransportTypeComeTo(pHouse, pType, op.Staging)
			&& std::any_of(operation.Waiting.begin(), operation.Waiting.end(), [&](FootClass* pMember)
				{
					auto const pMemberType = pMember->GetTechnoType();

					if (pAirType && pAirType->Carryall)
						return CarryallTypeCanLiftType(pType, pMemberType);

					const int size = std::max(1, static_cast<int>(pMemberType->Size));

					return size <= sizeLimit && size <= seats;
				});
	}

	// A vehicle type the house could build now, but for its tier (the pick of the vehicles): a transport it
	// holds back, and whether someone without a seat could use it.
	void NoteTransportLogTier(HouseClass* pHouse, const UnitTypeClass* pType)
	{
		if (!pType)
			return;

		// Most types stop here: without seats and unable to lift, no type is a carrier (TransportLogTypeOf).
		if (auto const pTypeExt = TechnoTypeExt::Fetch(pType); pType->Passengers <= 0 && !(pTypeExt && pTypeExt->Carryall))
			return;

		auto const pLog = GetTransportLog(pHouse);

		if (!pLog)
			return;

		const TransportLogTimer timer { *pLog };
		auto const& facts = TransportLogTypeOf(pType);

		if (!facts.Carrier || !facts.Crosses)
			return;

		const int now = Unsorted::CurrentFrame;
		auto& tier = pLog->Tiers[pType->ID];

		if (tier.Frame >= 0 && now - tier.Frame < TransportLogSampleFrames)
			return;

		const TransportLogView view = LookAtTransports(pHouse, false);
		bool needed = false;
		bool starved = false;

		for (auto const& operation : view.Operations)
		{
			if ((!needed || (operation.Starved && !starved))
				&& CouldTransportLogTypeServe(pHouse, pType, pType->Passengers, static_cast<int>(pType->SizeLimit), operation))
			{
				needed = true;
				starved = starved || operation.Starved;
			}
		}

		tier.Frame = now;
		tier.Times++;
		tier.Needed += needed ? 1 : 0;
		tier.Starved += starved ? 1 : 0;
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

	// Adds a type to the sample of this tick. serves: it could serve a starved operation; noneFree: one
	// of those has nothing free; today, newRules: what each says.
	void NoteTransportLogSample(TransportLogHouse& log, bool serves, bool noneFree, bool today, bool newRules)
	{
		auto& sample = log.Sample;

		if (sample.Frame != Unsorted::CurrentFrame)
		{
			sample = TransportLogSample {};
			sample.Frame = Unsorted::CurrentFrame;
		}

		if (!serves)
			return;

		sample.Serves = true;
		sample.NoneFree = sample.NoneFree || noneFree;
		sample.Today = sample.Today || today;
		sample.New = sample.New || newRules;
	}

	// The rule of a first heavy transport for an MCV (needsHeavyMcvTransport) builds this type before the
	// counts below. The new rules keep it: both say to build.
	void NoteTransportLogHeavy(HouseClass* pHouse, const TechnoTypeClass* pCandidate, int seats, int sizeLimit)
	{
		auto const pLog = GetTransportLog(pHouse);

		if (!pLog || !pCandidate)
			return;

		const TransportLogTimer timer { *pLog };
		const TransportLogView view = LookAtTransports(pHouse, false);
		bool serves = false;
		bool noneFree = false;

		for (auto const& operation : view.Operations)
		{
			if (!operation.Starved || !CouldTransportLogTypeServe(pHouse, pCandidate, seats, sizeLimit, operation))
				continue;

			serves = true;
			noneFree = noneFree || !HasTransportLogFreeCarrier(pHouse, view, operation);
		}

		NoteTransportLogSample(*pLog, serves, noneFree, true, true);
	}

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
		const TransportLogView view = LookAtTransports(pHouse, false);
		const int loads = score.Seats * OpTripsPlanned;
		const int richLoads = (macro.BankIncomeRate >= TransportLogRichIncome && score.Demand >= score.Seats * 4)
			? std::max(1, (score.Seats * 3 + 1) / 2)
			: loads;
		const int wantedBySeats = std::max(1, std::min((score.Demand + loads - 1) / loads + 10,
			(score.Demand + richLoads - 1) / richLoads));

		auto const couldServe = [&](const TransportLogOperation& operation)
		{
			return CouldTransportLogTypeServe(pHouse, pCandidate, score.Seats, score.SizeLimit, operation);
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
			starvedWithFree += HasTransportLogFreeCarrier(pHouse, view, operation) ? 1 : 0;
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

		NoteTransportLogSample(*pLog, starvedServed > 0, starvedServed > starvedWithFree, buildsToday, buildsNew);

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

	// Counts a sample of the fleet when its tick is over, in the same ticks as the DIAG line. An operation
	// with members without a seat and without a transport for OpStarvedFrames makes it a starved one.
	void CountTransportLogSample(HouseClass* pHouse, TransportLogHouse& log)
	{
		if (!IsAITickWindow(TransportLogSampleFrames, 0))
			return;

		log.FleetSamples++;

		if (GetMacroState(pHouse).TransportOps.empty())
			return;

		const TransportLogView view = LookAtTransports(pHouse, false);
		bool starved = false;
		bool noneFree = false;

		for (auto const& operation : view.Operations)
		{
			if (!operation.Starved)
				continue;

			starved = true;
			noneFree = noneFree || !HasTransportLogFreeCarrier(pHouse, view, operation);
		}

		if (!starved)
			return;

		auto const& sample = log.Sample;
		log.StarvedSamples++;

		if (sample.Frame != Unsorted::CurrentFrame)
			log.StarvedNotScored[noneFree ? 1 : 0]++;
		else if (!sample.Serves)
			log.StarvedNoType[noneFree ? 1 : 0]++;
		else
			log.StarvedBuilds[sample.NoneFree ? 1 : 0][sample.Today ? 1 : 0][sample.New ? 1 : 0]++;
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
	void LogTransportLogSpot(HouseClass* pHouse, FootClass* pFoot, const TransportLogSpot& spot, const TransportLogSpotOrders& orders,
		const TransportLogChange& change, int missionBefore, bool past)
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
			const int size = static_cast<int>(orders.Changes.size());

			for (int i = std::max(0, orders.ChangeCount - size); i < orders.ChangeCount - 1; ++i)
			{
				auto const& old = orders.Changes[static_cast<size_t>(i % size)];
				char item[160];
				std::snprintf(item, sizeof(item), " frame %d (%d,%d) -> (%d,%d) by %s:%d;", old.Frame, old.From.X, old.From.Y, old.To.X,
					old.To.Y, old.File, old.Line);
				AddToTransportLogList(list, item);
			}
		}

		Debug::Log("[NeuralAI] House %d transport log (TEMP) spot: %s %u at (%d,%d) keeps to it for %d frames with %d orders to go "
			"elsewhere and %d dropped: (%d,%d) -> (%d,%d) by %s:%d, mission %d -> %d (queued %d, mega %d), moving %d, path %d (waits %d, "
			"delay %d), on bridge %d (bridge cell %d), zone %d to %d, target %u (%d cells away), %d passengers, work %s, frame %d%s%s\n",
			pHouse->ArrayIndex, pType->ID, pFoot->UniqueID, here.X, here.Y, change.Frame - spot.Since, orders.Orders, orders.Dropped,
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
		auto const& callers = LastOrderCaller[static_cast<size_t>(pHouse->ArrayIndex)];

		// next: the place in the list after the unit before this one.
		auto const look = [&](std::vector<TransportLogSpot>& spots, size_t& next, FootClass* pFoot, const TechnoTypeClass* pType)
		{
			if (!pType || !pFoot->IsAlive || pFoot->InLimbo || pFoot->SlaveOwner || pType->ResourceGatherer || pFoot->IsInAir())
				return;

			const CellStruct here = pFoot->GetMapCoords();
			const CellStruct goal = TransportLogGoalOf(pFoot);
			const int mission = static_cast<int>(pFoot->CurrentMission);
			const DWORD uid = pFoot->UniqueID;

			// New units get higher IDs, so this one should be the next of the list. If it is not, it is
			// searched for: the order only changes the cost.
			if (next >= spots.size() || spots[next].UnitID != uid)
			{
				auto itSpot = std::lower_bound(spots.begin(), spots.end(), uid,
					[](const TransportLogSpot& entry, DWORD id) { return entry.UnitID < id; });

				if (itSpot == spots.end() || itSpot->UnitID != uid)
				{
					TransportLogSpot added {};
					added.UnitID = uid;
					itSpot = spots.insert(itSpot, added);
				}

				next = static_cast<size_t>(itSpot - spots.begin());
			}

			// Good until the next unit is looked at.
			auto& spot = spots[next++];

			if (spot.SeenFrame < 0 || now - spot.SeenFrame > TransportLogSpotFrames || pFoot->IsFiring
				|| spot.Anchor.DistanceFrom(here) > TransportLogSpotCells)
			{
				if (spot.Noted)
				{
					auto& orders = log.SpotOrders[uid];

					if (orders.Told && log.SpotLines < TransportLogSpotLines)
					{
						log.SpotLines++;
						Debug::Log("[NeuralAI] House %d transport log (TEMP) spot: %s %u left (%d,%d) after %d frames with %d orders to go "
							"elsewhere and %d dropped, at (%d,%d), firing %d, frame %d.\n", pHouse->ArrayIndex, pType->ID, uid,
							spot.Anchor.X, spot.Anchor.Y, now - spot.Since, orders.Orders, orders.Dropped, here.X, here.Y,
							pFoot->IsFiring ? 1 : 0, now);
					}

					const int lines = orders.Lines;
					orders = TransportLogSpotOrders {};
					orders.Lines = lines;
					spot.Noted = false;
				}

				spot.Anchor = here;
				spot.Since = now;
				spot.SeenFrame = now;
				spot.Goal = goal;
				spot.Mission = mission;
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
				auto const itCaller = callers.find(uid);

				if (itCaller != callers.end() && itCaller->second.File && itCaller->second.Frame == now)
				{
					change.File = itCaller->second.File;
					change.Line = itCaller->second.Line;
				}
			}

			spot.Noted = true;
			auto& orders = log.SpotOrders[uid];
			orders.Orders += order ? 1 : 0;
			orders.Dropped += dropped ? 1 : 0;
			orders.Changes[static_cast<size_t>(orders.ChangeCount) % orders.Changes.size()] = change;
			orders.ChangeCount++;

			if (now - spot.Since < TransportLogSpotFrames || orders.Orders < TransportLogSpotOrdersLeast)
				return;

			char key[128];
			std::snprintf(key, sizeof(key), "%s by %s:%d", order ? "given" : "dropped", change.File, change.Line);
			log.SpotChanges[key]++;
			const bool first = !orders.Told;
			orders.Told = true;
			log.SpotUnits += first ? 1 : 0;

			if (log.SpotLines >= TransportLogSpotLines || orders.Lines >= TransportLogSpotUnitLines)
				return;

			log.SpotLines++;
			orders.Lines++;
			LogTransportLogSpot(pHouse, pFoot, spot, orders, change, missionBefore, first);
		};

		size_t next = 0;

		for (auto const pUnit : UnitClass::Array)
		{
			if (pUnit && pUnit->Owner == pHouse)
				look(log.Spots[0], next, pUnit, pUnit->Type);
		}

		next = 0;

		for (auto const pInf : InfantryClass::Array)
		{
			if (pInf && pInf->Owner == pHouse)
				look(log.Spots[1], next, pInf, pInf->Type);
		}
	}

	UnitClass* FindTransportLogUnit(HouseClass* pHouse, DWORD uid)
	{
		for (auto const pUnit : UnitClass::Array)
		{
			if (pUnit && pUnit->UniqueID == uid)
				return pUnit->Owner == pHouse && pUnit->IsAlive && pUnit->Health > 0 ? pUnit : nullptr;
		}

		return nullptr;
	}

	// A job is over: what it set out to do, what changed and where the vehicle is at this look.
	void EndTransportLogAirlift(HouseClass* pHouse, TransportLogHouse& log, DWORD carrierID, const TransportLogAirlift& airlift,
		bool carrierGone)
	{
		auto const apart = [](const CellStruct& a, const CellStruct& b)
		{
			return a != CellStruct::Empty && b != CellStruct::Empty && a.DistanceFrom(b) > McvIdleNearCells;
		};

		auto const pCargo = FindTransportLogUnit(pHouse, airlift.CargoID);
		const bool onMap = pCargo && !pCargo->InLimbo;
		const bool setDown = airlift.LiftFrame >= 0 && onMap;
		const CellStruct at = onMap ? pCargo->GetMapCoords() : CellStruct::Empty;
		const bool dropNotSite = airlift.Deployer && apart(airlift.FirstDrop, airlift.FirstSite);
		const bool oldDrop = setDown && airlift.Deployer && apart(airlift.Drop, airlift.Site);
		const bool away = setDown && airlift.Deployer && apart(at, airlift.Site);
		const char* const how = setDown ? "set down" : (!onMap ? "vehicle gone or in limbo" : "never aboard");

		auto& totals = log.AirliftTotals;
		totals.Jobs++;
		totals.SetDown += setDown ? 1 : 0;
		totals.NotAboard += onMap && !setDown ? 1 : 0;
		totals.Gone += !onMap ? 1 : 0;

		if (!airlift.Deployer)
			return;

		totals.Deployers++;
		totals.DeployersSetDown += setDown ? 1 : 0;
		totals.WithSite += airlift.FirstSite != CellStruct::Empty ? 1 : 0;
		totals.DropNotSite += dropNotSite ? 1 : 0;
		totals.GaveUp += airlift.GaveUp > 0 ? 1 : 0;
		totals.GaveUpStill += airlift.GaveUpStill > 0 ? 1 : 0;
		totals.SetDownWithSite += setDown && airlift.Site != CellStruct::Empty ? 1 : 0;
		totals.OldDrop += oldDrop ? 1 : 0;
		totals.AwayFromSite += away ? 1 : 0;

		if (log.AirliftLines >= TransportLogAirliftLines)
			return;

		log.AirliftLines++;
		const int kind = std::clamp(static_cast<int>(airlift.Kind), 0, static_cast<int>(AirliftKind::None));
		Debug::Log("[NeuralAI] House %d transport log (TEMP) airlift: %s %u, %s %u (%s), %s%s: began at frame %d with the vehicle at (%d,%d) "
			"heading for (%d,%d), pickup order %d, lifted %d, %d retries; drop (%d,%d), then (%d,%d); site (%d,%d), (%d,%d) when lifted, "
			"then (%d,%d); sites given up while it came %d (%d not moving); drop away from the site at first %d, at the end %d; now at "
			"(%d,%d), away from its site %d, frame %d.\n", pHouse->ArrayIndex, airlift.CarrierType, carrierID, airlift.CargoType,
			airlift.CargoID, TransportLogAirliftNames[kind], how, carrierGone ? " (carryall gone)" : "", airlift.Frame, airlift.Cell.X,
			airlift.Cell.Y, airlift.Goal.X, airlift.Goal.Y, airlift.OrderFrame, airlift.LiftFrame, airlift.Retries, airlift.FirstDrop.X,
			airlift.FirstDrop.Y, airlift.Drop.X, airlift.Drop.Y, airlift.FirstSite.X, airlift.FirstSite.Y, airlift.LiftSite.X,
			airlift.LiftSite.Y, airlift.Site.X, airlift.Site.Y, airlift.GaveUp, airlift.GaveUpStill, dropNotSite ? 1 : 0,
			oldDrop ? 1 : 0, at.X, at.Y, away ? 1 : 0, Unsorted::CurrentFrame);
	}

	// Follows the jobs of the carryall aircraft of the house. Only the AI ticks change them, so a look at the end
	// of each misses only a job that both begins and ends in one tick. AirliftJobs, AirliftCargoHolds and
	// DeployOrders are looked up by key and left as they are (IsAwaitingAirlift drops the holds that ran
	// out, so its conditions are asked here).
	void FollowTransportLogAirlifts(HouseClass* pHouse, TransportLogHouse& log)
	{
		if (AirliftJobs.empty() && log.Airlifts.empty())
			return;

		auto const& macro = GetMacroState(pHouse);
		const int now = Unsorted::CurrentFrame;

		for (auto& [carrierID, airlift] : log.Airlifts)
			airlift.Seen = false;

		for (auto const pAir : AircraftClass::Array)
		{
			if (!pAir || pAir->Owner != pHouse || !pAir->IsAlive || pAir->Health <= 0 || !pAir->Type || !pAir->Type->Carryall)
				continue;

			auto const itJob = AirliftJobs.find(pAir->UniqueID);
			auto itAirlift = log.Airlifts.find(pAir->UniqueID);

			if (itAirlift != log.Airlifts.end() && (itJob == AirliftJobs.end()
				|| itJob->second.CargoID != itAirlift->second.CargoID || itJob->second.Frame != itAirlift->second.Frame))
			{
				EndTransportLogAirlift(pHouse, log, pAir->UniqueID, itAirlift->second, false);
				log.Airlifts.erase(itAirlift);
				itAirlift = log.Airlifts.end();
			}

			if (itJob == AirliftJobs.end())
				continue;

			auto const& job = itJob->second;
			auto const pCargo = FindTransportLogUnit(pHouse, job.CargoID);
			auto const itDeploy = macro.DeployOrders.find(job.CargoID);
			auto const pDeploy = itDeploy != macro.DeployOrders.end() ? &itDeploy->second : nullptr;
			const CellStruct site = pDeploy ? pDeploy->Site : CellStruct::Empty;
			const bool isNew = itAirlift == log.Airlifts.end();

			if (isNew)
				itAirlift = log.Airlifts.try_emplace(pAir->UniqueID).first;

			auto& airlift = itAirlift->second;
			airlift.Seen = true;

			if (isNew)
			{
				airlift.CarrierType = pAir->Type->ID;
				airlift.CargoID = job.CargoID;
				airlift.Frame = job.Frame;
				airlift.Kind = job.Kind;
				airlift.FirstDrop = job.Drop;
				airlift.FirstSite = site;
				airlift.Site = site;

				if (pCargo && pCargo->Type)
				{
					airlift.CargoType = pCargo->Type->ID;
					airlift.Deployer = pCargo->Type->DeploysInto != nullptr;
					airlift.Cell = pCargo->GetMapCoords();
					airlift.Goal = TransportLogGoalOf(pCargo);
				}
			}

			auto const itHold = AirliftCargoHolds.find(job.CargoID);
			const int age = job.OrderFrame >= 0 ? now - job.OrderFrame : -1;
			const bool comes = itHold != AirliftCargoHolds.end() && itHold->second == pAir->UniqueID && !job.Lifted
				&& age >= 0 && age <= CarryallPickupTimeoutFrames;

			// A site given up (it is the last failed one) while the carryall comes, now or at the last look.
			if ((comes || airlift.Comes) && pDeploy && airlift.Site != CellStruct::Empty && site != airlift.Site
				&& !pDeploy->FailedSites.empty() && pDeploy->FailedSites.back() == airlift.Site)
			{
				airlift.GaveUp++;
				airlift.GaveUpStill += pDeploy->HeldIn ? 1 : 0;
			}

			if (job.Lifted && airlift.LiftFrame < 0)
			{
				airlift.LiftFrame = now;
				airlift.LiftSite = site;
			}

			airlift.Comes = comes;
			airlift.Drop = job.Drop;
			airlift.Site = site;
			airlift.OrderFrame = std::max(airlift.OrderFrame, job.OrderFrame);
			airlift.Retries = std::max(airlift.Retries, job.Retries);
		}

		for (auto it = log.Airlifts.begin(); it != log.Airlifts.end();)
		{
			if (it->second.Seen)
			{
				++it;
				continue;
			}

			EndTransportLogAirlift(pHouse, log, it->first, it->second, true);
			it = log.Airlifts.erase(it);
		}
	}

	// The ferry loader chose its deployer (Micro). Its steps of this tick come after.
	void NoteTransportLogLoader(HouseClass* pHouse, const UnitClass* pDeployer, const CellClass* pGoal)
	{
		auto const pLog = GetTransportLog(pHouse);

		if (!pLog)
			return;

		pLog->Loader = TransportLogLoader {};
		pLog->Loader.Frame = Unsorted::CurrentFrame;
		pLog->Loader.Deployer = pDeployer ? pDeployer->UniqueID : 0;
		pLog->Loader.Goal = pGoal ? pGoal->MapCoords : CellStruct::Empty;
	}

	// A transport came to the step that reserves one for the deployer (Micro).
	void NoteTransportLogLoaderStep(HouseClass* pHouse, const UnitClass* pTransport, bool troopsFirst, bool reserved)
	{
		auto const pLog = GetTransportLog(pHouse);

		if (!pLog || !pTransport || pLog->Loader.Frame != Unsorted::CurrentFrame)
			return;

		if (troopsFirst)
			pLog->Loader.TroopsFirst.push_back(pTransport->UniqueID);

		if (reserved)
			pLog->Loader.Reserved = pTransport->UniqueID;
	}

	// The client of an operation as the searches tell it: 0 waves, 1 economy, 2 others.
	size_t TransportLogClientOf(const NeuralHouseMacroState& macro, int opId)
	{
		for (auto const& op : macro.TransportOps)
		{
			if (op.Id == opId && !op.Over)
				return op.Client == NeuralOpClient::Wave ? 0 : (op.Client == NeuralOpClient::Economy ? 1 : 2);
		}

		return 2;
	}

	// The transports of the house that could take an MCV to the island goal: one with the seats and the size
	// for it, of the kinds the ferry loader takes, or a carryall that can lift it. Each comes to it and
	// makes the crossing by its zones (CanTransportTypeLink), whatever it does now. Busy: those in
	// operations, by client (waves, economy, others); Outside: the rest.
	struct TransportLogRides
	{
		int Able { 0 };
		std::vector<DWORD> Outside {};
		std::array<int, 3> Busy {};
	};

	TransportLogRides FindTransportLogRides(HouseClass* pHouse, UnitClass* pMcv, const CellStruct& goal)
	{
		TransportLogRides rides {};
		auto const& macro = GetMacroState(pHouse);
		const CellStruct from = pMcv->GetMapCoords();
		const int size = std::max(1, static_cast<int>(pMcv->Type->TechnoTypeClass::Size));

		auto const note = [&](FootClass* pFoot)
		{
			if (!pFoot || pFoot->Owner != pHouse || !pFoot->IsAlive || pFoot->Health <= 0 || pFoot->InLimbo || pFoot == pMcv)
				return;

			auto const pType = pFoot->GetTechnoType();

			if (!pType)
				return;

			const bool lifts = TransportLogTypeOf(pType).Carryall && CarryallTypeCanLiftType(pType, pMcv->Type);
			const bool seats = pFoot->WhatAmI() == AbstractType::Unit && IsAmphibiousOrAirTransport(pType)
				&& size <= static_cast<int>(pType->SizeLimit) && size <= pType->Passengers;

			if ((!lifts && !seats) || !CanTransportTypeLink(pType, pFoot->GetMapCoords(), from) || !CanTransportTypeLink(pType, from, goal))
				return;

			rides.Able++;
			auto const itOp = macro.TransportOpOf.find(pFoot->UniqueID);

			if (itOp == macro.TransportOpOf.end())
			{
				rides.Outside.push_back(pFoot->UniqueID);
				return;
			}

			rides.Busy[TransportLogClientOf(macro, itOp->second)]++;
		};

		for (auto const pUnit : UnitClass::Array)
			note(pUnit);

		for (auto const pAir : AircraftClass::Array)
			note(pAir);

		return rides;
	}

	// Adds the time up to a frame to a search, as its last look found it. A longer gap than the rule
	// allows (IslandMcvWaitGapFrames) does not count.
	void AddTransportLogSearchTime(TransportLogSearch& search, int until)
	{
		const int frames = until - search.LastFrame;

		if (frames < 0 || frames > IslandMcvWaitGapFrames)
			return;

		search.NoRide += search.Ride ? 0 : frames;
		search.LastFrame = until;
	}

	// The marks a search has reached, each once, with its reason. True when it has just reached 1800 frames.
	bool MarkTransportLogSearch(TransportLogHouse& log, TransportLogSearch& search, size_t reason)
	{
		bool decides = false;

		for (size_t i = 0; i < TransportLogSearchMarks.size(); ++i)
		{
			if (search.Reached[i] || search.NoRide < TransportLogSearchMarks[i])
				continue;

			search.Reached[i] = true;
			log.SearchReasons[i][reason]++;

			if (TransportLogSearchMarks[i] != TransportLogSearchDecides)
				continue;

			decides = true;
			log.FreeTurnsMark += search.FreeTurns;
			log.TroopTurnsMark += search.TroopTurns;
			log.SearchesTroops += search.TroopTurns > 0 ? 1 : 0;
		}

		return decides;
	}

	void AddTransportLogSearch(TransportLogSearchTotals& totals, const TransportLogSearch& search)
	{
		totals.Searches++;

		for (size_t i = 0; i < search.Reached.size(); ++i)
			totals.Reached[i] += search.Reached[i] ? 1 : 0;

		totals.Taken += search.Taken.empty() ? 0 : 1;
		totals.TakenMark += !search.Taken.empty() && search.Reached[TransportLogSearchMark] ? 1 : 0;
		AddTransportLogStep(totals.NoRide, search.NoRide);
		AddTransportLogStep(totals.All, search.LastFrame - search.Since);
	}

	void EndTransportLogSearch(TransportLogHouse& log, TransportLogSearch& search, TransportLogSearchEnd end)
	{
		AddTransportLogSearchTime(search, Unsorted::CurrentFrame);
		MarkTransportLogSearch(log, search, TransportLogReasonUnknown);
		AddTransportLogSearch(log.SearchEnds[static_cast<size_t>(end)], search);
		search.Over = true;
	}

	// Whether the rule of land before islands unpacked an MCV where it waited since its last look: it notes
	// the cell in the tick it gives the order.
	bool HasTransportLogLandUnpacked(HouseClass* pHouse, const CellStruct& cell, int since)
	{
		auto const& yards = GetMacroState(pHouse).IslandWaitYards;

		return std::any_of(yards.begin(), yards.end(), [&cell, since](const std::pair<CellStruct, int>& yard)
			{ return yard.second >= since && yard.first.DistanceFrom(cell) <= TransportLogSpotCells; });
	}

	// How the search of an MCV that is still ours ended. The rule takes the wait away in the tick it
	// unpacks it or it no longer wants the island, so its absence tells no more than that.
	TransportLogSearchEnd HowTransportLogSearchEnds(HouseClass* pHouse, const UnitClass* pUnit, const TransportLogSearch& search,
		const NeuralIslandMcvWait* pWait)
	{
		if (IsInTransportOp(pHouse, pUnit->UniqueID))
			return TransportLogSearchEnd::Operation;

		if (pUnit->IsOnCarryall || abstract_cast<AircraftClass*>(pUnit->Transporter))
			return TransportLogSearchEnd::Airlifted;

		if (pUnit->Transporter)
			return TransportLogSearchEnd::Boarded;

		if (pUnit->InLimbo)
			return TransportLogSearchEnd::Other;

		if (pWait && pWait->SinceFrame == search.WaitSince)
		{
			if (pWait->Released)
				return pWait->LandField != CellStruct::Empty ? TransportLogSearchEnd::LandField : TransportLogSearchEnd::LandUnpack;

			return Unsorted::CurrentFrame - pWait->SeenFrame > IslandMcvWaitGapFrames ? TransportLogSearchEnd::Other
				: TransportLogSearchEnd::Open;
		}

		if (HasTransportLogLandUnpacked(pHouse, pUnit->GetMapCoords(), search.LastFrame))
			return TransportLogSearchEnd::LandUnpack;

		if (pUnit->IsDeploying || pUnit->CurrentMission == Mission::Unload || pUnit->QueuedMission == Mission::Unload)
			return TransportLogSearchEnd::Unpacked;

		return TransportLogSearchEnd::Other;
	}

	// Notes the transport that the loader has reserved for an MCV in this tick. Whether the last one it
	// reserved is in an operation that does not carry the MCV: the reservation lasts one tick, and its mark
	// (IsFerryParkedToLoad) is not set on that path. Once for each search and transport, whatever the time.
	void FollowTransportLogReserved(HouseClass* pHouse, TransportLogHouse& log, DWORD uid, TransportLogSearch& search)
	{
		const int now = Unsorted::CurrentFrame;
		auto const& macro = GetMacroState(pHouse);

		if (log.Loader.Frame == now && log.Loader.Deployer == uid && log.Loader.Reserved != 0)
		{
			search.Reserved = log.Loader.Reserved;
			search.ReservedFrame = now;
		}

		if (search.Reserved == 0 || std::find(search.Taken.begin(), search.Taken.end(), search.Reserved) != search.Taken.end())
			return;

		auto const itOp = macro.TransportOpOf.find(search.Reserved);
		auto const itOwn = macro.TransportOpOf.find(uid);

		if (itOp == macro.TransportOpOf.end() || (itOwn != macro.TransportOpOf.end() && itOwn->second == itOp->second))
			return;

		const size_t client = TransportLogClientOf(macro, itOp->second);
		search.Taken.push_back(search.Reserved);
		log.TakenBy[client]++;
		AddTransportLogStep(log.TakenAfter[client], now - search.ReservedFrame);

		if (log.TakenLines >= TransportLogTakenLines)
			return;

		log.TakenLines++;
		Debug::Log("[NeuralAI] House %d transport log (TEMP) search: transport %u, reserved %d frames ago for %s %u, is in operation %d "
			"of %s without it; the MCV at (%d,%d), without a ride for %d frames at the last look, %d taken in this search, frame %d.\n",
			pHouse->ArrayIndex, search.Reserved, now - search.ReservedFrame, search.TypeId, uid, itOp->second,
			client == 0 ? "a wave" : (client == 1 ? "the economy" : "another client"), search.Cell.X, search.Cell.Y, search.NoRide,
			static_cast<int>(search.Taken.size()), now);
	}

	// The search goes on with no ride now: whether a transport out of the operations could take it, and why
	// it has none (the first reason that holds, in the order of the criterion). What the loader did counts
	// only from this tick, and its reserved transport only while no operation has taken it since. A ride
	// under way leaves the reason unknown.
	void FollowTransportLogSearch(HouseClass* pHouse, TransportLogHouse& log, UnitClass* pUnit, TransportLogSearch& search)
	{
		const int now = Unsorted::CurrentFrame;
		auto const& loader = log.Loader;
		size_t reason = TransportLogReasonUnknown;
		TransportLogRides rides {};
		bool troopsFirst = false;
		const bool reservedTaken = loader.Frame == now && loader.Reserved != 0
			&& GetMacroState(pHouse).TransportOpOf.contains(loader.Reserved);
		search.Ride = IsIslandMcvRideUnderWay(pHouse, pUnit);

		if (!search.Ride)
		{
			if (loader.Frame != now || loader.Goal == CellStruct::Empty)
			{
				log.UnseenTurns++;
			}
			else
			{
				const bool chosen = loader.Deployer == pUnit->UniqueID;
				rides = FindTransportLogRides(pHouse, pUnit, loader.Goal);
				troopsFirst = chosen && std::any_of(rides.Outside.begin(), rides.Outside.end(), [&loader](DWORD uid)
					{ return std::find(loader.TroopsFirst.begin(), loader.TroopsFirst.end(), uid) != loader.TroopsFirst.end(); });

				if (!rides.Outside.empty())
				{
					search.FreeTurns++;
					log.FreeTurns++;
					search.TroopTurns += troopsFirst ? 1 : 0;
					log.TroopTurns += troopsFirst ? 1 : 0;
				}

				if (rides.Able == 0)
					reason = 0;
				else if (rides.Outside.empty())
					reason = 1;
				else if (!chosen && loader.Deployer != 0)
					reason = 2;
				else if (troopsFirst)
					reason = 3;
				else if (chosen && loader.Reserved != 0 && !reservedTaken)
					reason = 4;
			}
		}

		if (!MarkTransportLogSearch(log, search, reason))
			return;

		if (reason == 1)
		{
			for (size_t i = 0; i < log.SearchBusy.size(); ++i)
				log.SearchBusy[i] += rides.Busy[i];
		}

		if (log.SearchLines >= TransportLogSearchLines)
			return;

		log.SearchLines++;
		Debug::Log("[NeuralAI] House %d transport log (TEMP) search: %s %u at (%d,%d) wants an island for %d frames, %d without a ride (one "
			"under way now %d); why: %s; %d transports could carry it, %d out of the operations, in them %d of waves, %d of the "
			"economy, %d others; the loader seen in this tick %d, goal (%d,%d), looks after %u, reserved %u (in an operation now %d), "
			"troops first %d; turns "
			"with one out of the operations %d, with the troops first %d, frame %d.\n", pHouse->ArrayIndex, search.TypeId,
			pUnit->UniqueID, search.Cell.X, search.Cell.Y, now - search.Since, search.NoRide, search.Ride ? 1 : 0,
			TransportLogReasonNames[reason], rides.Able, static_cast<int>(rides.Outside.size()), rides.Busy[0], rides.Busy[1],
			rides.Busy[2], loader.Frame == now ? 1 : 0, loader.Goal.X, loader.Goal.Y, loader.Deployer, loader.Reserved,
			reservedTaken ? 1 : 0, troopsFirst ? 1 : 0, search.FreeTurns, search.TroopTurns, now);
	}

	// Follows the waits of the yard MCVs for a ride to an island (IslandMcvWaits, only found by key: an
	// entry may stay for long with no MCV behind it). A wait that begins again (SinceFrame) or is not refreshed
	// for IslandMcvWaitGapFrames ends its search. So does a ride: one after it that wants the island
	// again is another search, though the rule may go on with the same wait. The last look when the match
	// is over only ends searches: it is no AI tick.
	void FollowTransportLogSearches(HouseClass* pHouse, TransportLogHouse& log, bool matchOver)
	{
		auto const& waits = GetMacroState(pHouse).IslandMcvWaits;
		const int now = Unsorted::CurrentFrame;

		if (waits.empty() && log.Searches.empty())
			return;

		for (auto& [uid, search] : log.Searches)
			search.Seen = false;

		for (auto const pUnit : UnitClass::Array)
		{
			if (!pUnit || pUnit->Owner != pHouse || !pUnit->IsAlive || pUnit->Health <= 0 || !pUnit->Type)
				continue;

			auto const itWait = waits.find(pUnit->UniqueID);
			auto itSearch = log.Searches.find(pUnit->UniqueID);
			const NeuralIslandMcvWait* const pWait = itWait != waits.end() ? &itWait->second : nullptr;

			if (itSearch != log.Searches.end())
			{
				auto& search = itSearch->second;
				search.Seen = true;

				if (!search.Over)
				{
					FollowTransportLogReserved(pHouse, log, pUnit->UniqueID, search);
					const TransportLogSearchEnd end = HowTransportLogSearchEnds(pHouse, pUnit, search, pWait);

					if (end != TransportLogSearchEnd::Open)
						EndTransportLogSearch(log, search, end);
				}

				if (!pWait || pWait->SinceFrame != search.WaitSince)
				{
					log.Searches.erase(itSearch);
					itSearch = log.Searches.end();
				}
			}

			// Only with a wait that the rule has refreshed in this tick.
			if (matchOver || !pWait || pWait->SeenFrame != now)
				continue;

			if (itSearch == log.Searches.end() || itSearch->second.Over)
			{
				if (pWait->Released || pUnit->InLimbo || pUnit->Transporter || pUnit->IsOnCarryall
					|| IsInTransportOp(pHouse, pUnit->UniqueID))
				{
					continue;
				}

				TransportLogSearch search {};
				search.WaitSince = pWait->SinceFrame;
				search.Since = now;
				search.LastFrame = now;
				search.TypeId = pUnit->Type->ID;
				search.Building = pUnit->Type->DeploysInto;
				search.Cell = pUnit->GetMapCoords();
				search.Seen = true;
				itSearch = log.Searches.insert_or_assign(pUnit->UniqueID, search).first;
				log.SearchesBegun++;
				FollowTransportLogReserved(pHouse, log, pUnit->UniqueID, itSearch->second);
			}

			auto& search = itSearch->second;
			AddTransportLogSearchTime(search, now);
			search.Cell = pUnit->GetMapCoords();
			FollowTransportLogSearch(pHouse, log, pUnit, search);
		}

		// The MCVs that are no longer ours.
		for (auto it = log.Searches.begin(); it != log.Searches.end();)
		{
			auto& search = it->second;

			if (search.Seen)
			{
				++it;
				continue;
			}

			if (!search.Over)
			{
				auto end = TransportLogSearchEnd::Lost;

				switch (EndOfTransportLogDeployer(pHouse, it->first, search.Building, search.Cell))
				{
				case TransportLogOutcome::Taken:
					end = TransportLogSearchEnd::Taken;
					break;
				case TransportLogOutcome::Unpacked:
					end = HasTransportLogLandUnpacked(pHouse, search.Cell, search.LastFrame) ? TransportLogSearchEnd::LandUnpack
						: TransportLogSearchEnd::Unpacked;
					break;
				default:
					break;
				}

				EndTransportLogSearch(log, search, end);
			}

			it = log.Searches.erase(it);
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

	std::string DescribeTransportLogSteps(const TransportLogSteps& steps)
	{
		std::string list;
		char item[32];

		for (size_t i = 0; i < steps.Counts.size(); ++i)
		{
			if (steps.Counts[i] == 0)
				continue;

			std::snprintf(item, sizeof(item), " %d:%d", static_cast<int>(i), steps.Counts[i]);
			AddToTransportLogList(list, item);
		}

		if (list.empty())
			return " none";

		std::snprintf(item, sizeof(item), " most %d", steps.Most);
		AddToTransportLogList(list, item);

		return list;
	}

	// The totals of the match so far.
	void LogTransportLogSummary(int house, TransportLogHouse& log)
	{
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

			Debug::Log("[NeuralAI] House %d transport log (TEMP) waits, %s of %s: %d landed, %d let go, %d lost, %d unpacked, "
				"%d with a new owner; without a seat: %s; of it, by the beach: %s; "
				"with no transport in the operation: %s; %d in operations now (%d over 1800 by the beach), frame %d.\n",
				house, TransportLogKindNames[key.second], OpClientName(static_cast<NeuralOpClient>(key.first)), waits.Outcomes[0],
				waits.Outcomes[1], waits.Outcomes[2], waits.Outcomes[3], waits.Outcomes[4],
				DescribeTransportLogWaits(waits.NoSeat).c_str(),
				DescribeTransportLogWaits(waits.AtBeach).c_str(), DescribeTransportLogWaits(waits.NoTransport).c_str(), still.first,
				still.second, now);
		}

		// The rides that deployers look for. Those not over have waited at least this long.
		for (size_t kind = 0; kind < log.Rides.size(); ++kind)
		{
			auto const& rides = log.Rides[kind];
			TransportLogSteps waiting {};
			int waitingNow = 0;

			for (auto const& [uid, entry] : log.Members)
			{
				if (entry.Kind != static_cast<int>(kind))
					continue;

				AddTransportLogStep(waiting, entry.AtBeach);
				waitingNow++;
			}

			auto const of = [&rides](TransportLogOutcome outcome) -> const TransportLogSteps&
				{ return rides[static_cast<size_t>(outcome)]; };
			auto const count = [&of](TransportLogOutcome outcome)
			{
				int total = 0;

				for (const int step : of(outcome).Counts)
					total += step;

				return total;
			};

			Debug::Log("[NeuralAI] House %d transport log (TEMP) rides of %s, wait without a seat by the beach in steps of 450 frames "
				"(step:rides): landed %d:%s; unpacked %d:%s; lost %d:%s; new owner %d:%s; not over, at least, %d:%s; frame %d.\n", house,
				TransportLogKindNames[kind], count(TransportLogOutcome::Landed),
				DescribeTransportLogSteps(of(TransportLogOutcome::Landed)).c_str(), count(TransportLogOutcome::Unpacked),
				DescribeTransportLogSteps(of(TransportLogOutcome::Unpacked)).c_str(), count(TransportLogOutcome::Lost),
				DescribeTransportLogSteps(of(TransportLogOutcome::Lost)).c_str(), count(TransportLogOutcome::Taken),
				DescribeTransportLogSteps(of(TransportLogOutcome::Taken)).c_str(), waitingNow,
				DescribeTransportLogSteps(waiting).c_str(), now);
		}

		for (auto const& [key, totals] : log.OpTotals)
		{
			const int client = key.first;
			const int opened = static_cast<int>(std::count_if(log.OpWaits.begin(), log.OpWaits.end(),
				[client](const auto& entry) { return static_cast<int>(entry.second.Client) == client; }));

			Debug::Log("[NeuralAI] House %d transport log (TEMP) operation waits, %s that ended %s: %d, %d of them with MCVs, %d open now; "
				"longest wait without a seat by the beach, in steps of 450 frames (step:operations): in the operation%s; with the "
				"earlier ones%s; of the MCVs, in the operation%s; with the earlier ones%s; frame %d.\n", house,
				OpClientName(static_cast<NeuralOpClient>(client)), key.second ? "well" : "badly", totals.Operations, totals.WithMcv,
				opened, DescribeTransportLogSteps(totals.Here).c_str(), DescribeTransportLogSteps(totals.All).c_str(),
				DescribeTransportLogSteps(totals.McvHere).c_str(), DescribeTransportLogSteps(totals.McvAll).c_str(), now);
		}

		auto const& noneFree = log.StarvedBuilds[1];
		auto const& withFree = log.StarvedBuilds[0];
		Debug::Log("[NeuralAI] House %d transport log (TEMP) starved samples: %d of %d; no type scored: nothing free %d, with a free "
			"one %d; none that could serve: nothing free %d, with a free one %d; scored, nothing free: both build %d, only today %d, "
			"only the new rules %d, neither %d; scored, with a free one: both build %d, only today %d, only the new rules %d, "
			"neither %d, frame %d.\n", house, log.StarvedSamples, log.FleetSamples, log.StarvedNotScored[1], log.StarvedNotScored[0],
			log.StarvedNoType[1], log.StarvedNoType[0], noneFree[1][1], noneFree[1][0], noneFree[0][1], noneFree[0][0],
			withFree[1][1], withFree[1][0], withFree[0][1], withFree[0][0], now);

		for (auto const& [type, tier] : log.Tiers)
		{
			Debug::Log("[NeuralAI] House %d transport log (TEMP) held by the tier, %s: %d times, needed by a member without a seat in %d, "
				"by a starved operation in %d, frame %d.\n", house, type.c_str(), tier.Times, tier.Needed, tier.Starved, now);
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

		// Always: a house with no such line has no totals at all.
		{
			auto const tell = [house, now](const char* how, const TransportLogSearchTotals& totals)
			{
				if (totals.Searches == 0)
					return;

				Debug::Log("[NeuralAI] House %d transport log (TEMP) searches of MCVs, %s: %d; %d waited 900 frames or more without a ride, "
					"%d 1800, %d 2250; %d lost a reserved transport to an operation, %d of them with 1800; in steps of 450 frames "
					"(step:searches), without a ride%s; in all%s; frame %d.\n", house, how,
					totals.Searches, totals.Reached[0], totals.Reached[1], totals.Reached[2], totals.Taken, totals.TakenMark,
					DescribeTransportLogSteps(totals.NoRide).c_str(), DescribeTransportLogSteps(totals.All).c_str(), now);
			};

			TransportLogSearchTotals notOver {};

			for (auto const& [uid, search] : log.Searches)
			{
				if (!search.Over)
					AddTransportLogSearch(notOver, search);
			}

			for (size_t i = 0; i < log.SearchEnds.size(); ++i)
				tell(TransportLogSearchEndNames[i], log.SearchEnds[i]);

			tell("not over, at least", notOver);
			int taken = notOver.Taken;
			int takenMark = notOver.TakenMark;

			for (auto const& totals : log.SearchEnds)
			{
				taken += totals.Taken;
				takenMark += totals.TakenMark;
			}

			Debug::Log("[NeuralAI] House %d transport log (TEMP) reserved transports that went to an operation without their MCV: in %d "
				"searches, %d of them with 1800 frames without a ride; transports to waves %d, to the economy %d, to others %d; frames "
				"since the reservation in steps of 450 (step:transports, 0 the same tick), to waves%s; to the economy%s; to others%s; "
				"frame %d.\n", house, taken, takenMark, log.TakenBy[0], log.TakenBy[1], log.TakenBy[2],
				DescribeTransportLogSteps(log.TakenAfter[0]).c_str(), DescribeTransportLogSteps(log.TakenAfter[1]).c_str(),
				DescribeTransportLogSteps(log.TakenAfter[2]).c_str(), now);
			std::string reasons;

			for (size_t i = 0; i < log.SearchReasons.size(); ++i)
			{
				char item[128];
				auto const& counts = log.SearchReasons[i];
				std::snprintf(item, sizeof(item), " at %d: %d, %d, %d, %d, %d, %d;", TransportLogSearchMarks[i], counts[0], counts[1],
					counts[2], counts[3], counts[4], counts[5]);
				AddToTransportLogList(reasons, item);
			}

			Debug::Log("[NeuralAI] House %d transport log (TEMP) searches of MCVs: %d begun, %d not over; why none had a ride when it reached "
				"each mark (the reasons of the criterion, 1 to 6):%s transports in operations with reason 2 at 1800: %d of waves, %d "
				"of the economy, %d others; turns with one out of the operations %d, of them with the troops first %d; up to 1800 in "
				"the searches that reached it: %d and %d (%d searches with any); turns without the loader %d, frame %d.\n", house,
				log.SearchesBegun, notOver.Searches, reasons.c_str(), log.SearchBusy[0], log.SearchBusy[1], log.SearchBusy[2],
				log.FreeTurns, log.TroopTurns, log.FreeTurnsMark, log.TroopTurnsMark, log.SearchesTroops, log.UnseenTurns, now);
		}

		if (auto const& airlifts = log.AirliftTotals; airlifts.Jobs > 0)
		{
			Debug::Log("[NeuralAI] House %d transport log (TEMP) airlifts: %d jobs over (%d set down, %d never aboard, %d vehicles gone), %d of "
				"deployers (%d set down); of these, %d with a site at first, %d with a drop away from it; %d gave up a site while the "
				"carryall came (%d not moving); set down with a site %d, with a drop away from it %d, left away from it %d; %d under way, "
				"frame %d.\n", house, airlifts.Jobs, airlifts.SetDown, airlifts.NotAboard, airlifts.Gone, airlifts.Deployers,
				airlifts.DeployersSetDown, airlifts.WithSite, airlifts.DropNotSite, airlifts.GaveUp, airlifts.GaveUpStill,
				airlifts.SetDownWithSite, airlifts.OldDrop, airlifts.AwayFromSite, static_cast<int>(log.Airlifts.size()), now);
		}

		Debug::Log("[NeuralAI] House %d transport log (TEMP) cost: %.3f ms a tick, %.3f ms at most, %d ticks, frame %d.\n", house,
			log.Ticks > 0 ? log.TotalMs / log.Ticks : 0.0, log.WorstMs, log.Ticks, now);

		// The units not seen for long, and their orders with them.
		auto const isOld = [now](const TransportLogSpot& spot) { return now - spot.SeenFrame > 2 * TransportLogSpotFrames; };

		for (auto& spots : log.Spots)
		{
			for (auto const& spot : spots)
			{
				if (isOld(spot))
					log.SpotOrders.erase(spot.UnitID);
			}

			std::erase_if(spots, isOld);
		}
	}

	// The totals of every house when the match is over, once: those since the last ones would be lost. A
	// house out of the match has no ticks, but keeps its totals.
	void LogTransportLogAtEnd()
	{
		if (!NeuralAI::HeadlessMode)
			return;

		for (auto const pHouse : HouseClass::Array)
		{
			if (!pHouse || pHouse->ArrayIndex < 0 || pHouse->ArrayIndex >= 32)
				continue;

			auto& log = TransportLogHouses[static_cast<size_t>(pHouse->ArrayIndex)];

			if (log.MatchSerial != NeuralMatchSerial || log.Ticks == 0 || log.Ended)
				continue;

			LogTransportLogTypes(true);

			// The units lost since the last tick of a house out of the match end their waits here.
			log.Ended = true;
			FollowTransportLogMembers(pHouse, log);
			FollowTransportLogSearches(pHouse, log, true);
			LogTransportLogSummary(pHouse->ArrayIndex, log);
		}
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
				CountTransportLogSample(this->House, *pLog);
				FollowTransportLogAirlifts(this->House, *pLog);
				FollowTransportLogSearches(this->House, *pLog, false);

				if (now - pLog->SummaryFrame >= TransportLogSummaryFrames)
				{
					pLog->SummaryFrame = now;
					LogTransportLogSummary(this->House->ArrayIndex, *pLog);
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
