// NeuralAI.Step4.inl: Step 4 of the shadow program: the network decides drawn picks in training matches.
// Part of NeuralAI.cpp (included in order; one translation unit), right after NeuralAI.ShadowRecord.inl.
//
// The design is the trainer's docs\learning_review\26_step4_spec.md. Only a recorded headless training match whose
// trainer sent PHOBOS_STEP4 turns it on, and only for the infantry and vehicle queues. At the fix of a pass the network
// answers from the pick that the recorder has just built, so it reads what it was trained on. At the scored point of
// the next pass that answer may take the place of the scored pick, if the pass is eligible and its window was drawn
// for the network; the whole chain of rules then runs on it. The draw reads no game random number and the answer uses
// integers only (NeuralAI.Step4Core.inl), so a match plays the same on every PC. Every eligible pass is written in the
// record (version 2). Nothing else in the game reads what this file keeps.
//
// Version 1.1 (spec 26 §15): with PHOBOS_STEP4_SOURCE=2 no model is read, and the option of a drawn window is the
// rules' own runner-up of the same pass, drawn only when it is a near tie. In every recorded step-4 match, the FATE
// chunk tells what each started object achieved: destroyed or alive at the end, and the enemy objects it destroyed.
namespace
{
	constexpr int Step4WindowFrames = 900;
	constexpr int Step4SnapshotFrames = 900;
	// A larger gap between the scored total and the answer's total is a forced score, never the network's to take.
	constexpr int Step4GapLimit = 1000;
	// With source 2 only near ties are drawn: the runner-up at most this far below the scored pick (spec 26 §15.2).
	constexpr int Step4RunnerGapLimit = 280;

	// Where the option of a drawn window comes from (PHOBOS_STEP4_SOURCE, spec 26 §15.2).
	constexpr uint8_t Step4SourceNetwork = 1;
	constexpr uint8_t Step4SourceRunnerUp = 2;

	// FATE (spec 26 §15.3): the fate of a started object, and the cap on its entries.
	constexpr uint8_t Step4FateGone = 0;
	constexpr uint8_t Step4FateDestroyed = 1;
	constexpr uint8_t Step4FateAlive = 2;
	constexpr uint8_t Step4FateAliveOtherOwner = 3;
	// Not decided yet; never written.
	constexpr uint8_t Step4FateOpen = 255;
	constexpr uint8_t Step4NoHouse = 255;
	constexpr size_t Step4MaxFates = 65535;
	constexpr size_t Step4MinCandidates = 2;
	// The trajectory's picks have this many output slots.
	constexpr int Step4TrajectorySlots = 40;

	constexpr uint8_t Step4KindTraining = 1;
	constexpr uint8_t Step4KindPairs = 2;
	constexpr uint8_t Step4KindPractice = 3;

	// The step-4 state of a pass (byte 304 of a version-2 pick).
	constexpr uint8_t Step4StateOff = 0;
	constexpr uint8_t Step4StateNoAnswer = 1;
	constexpr uint8_t Step4StateNotEligible = 2;
	constexpr uint8_t Step4StateRules = 3;
	constexpr uint8_t Step4StateNetwork = 4;

	// The answer given at a fix (byte 305).
	constexpr uint8_t Step4AnswerNotAsked = 0;
	constexpr uint8_t Step4AnswerPick = 1;
	constexpr uint8_t Step4AnswerNotSure = 2;
	constexpr uint8_t Step4AnswerScored = 3;

	// Why a pass was not eligible (byte 306), checked in this order.
	constexpr uint8_t Step4ReasonCondition = 1;
	constexpr uint8_t Step4ReasonScoredMoved = 2;
	constexpr uint8_t Step4ReasonNotCandidate = 3;
	constexpr uint8_t Step4ReasonProtected = 4;
	constexpr uint8_t Step4ReasonNotFree = 5;
	constexpr uint8_t Step4ReasonGap = 6;
	constexpr uint8_t Step4ReasonCandidateCount = 7;
	constexpr uint8_t Step4ReasonNotSure = 8;
	constexpr uint8_t Step4ReasonSame = 9;

	// Errors that stop step 4 for the rest of the match: those of Step4Core::Error, and this one.
	constexpr uint8_t Step4ErrorFramesBack = 5;

	// The stamps of the DLLs whose recorded inputs, candidate notes, condition bits and type table mean the same as
	// this DLL's: a model trained on their records may answer here. Any change to one of those must take stamps out of
	// this list (spec 26 §7.2). The recent-pick columns (spec 24 §18) are built from the stored picks that these stamps
	// already write, so they remove no stamp; a DLL that changes when or which picks are stored, or their final type or
	// frame, must remove stamps too.
	// They are STAMPS_THIRD of the school (design 30 §6.1, test a), oldest first; each is an ancestor of the next, and
	// dff6d2165 is this DLL's base. A school set carries the newest stamp of its matches, so a round-3 model carries
	// dff6d2165. Along the chain NeuralAI.ShadowRecord.inl is unchanged. The only recorder call that changes is the
	// AllySite step of the building queue (a09f86e5d), which step 4 does not use. The situation inputs change once:
	// 78c673316 reads IsSpectatorHouse in place of IsObserver, which differs only when a house is a spectator. The
	// candidate inputs hold no rule score, so the scoring changes that test b found (d378eb670) change the label, not
	// an input. A DLL cannot list its own commit: a later install adds the stamps that the school admits.
	const char* const Step4DataStamps[] = { "5ddf7c692", "1810ffe12", "407c2a9d3", "e6e8fd9f8", "0452e341b", "78c673316",
		"3fcb2a0c3", "a09f86e5d", "d378eb670", "0f6942102", "954ad7761", "7c94f7c19", "dff6d2165" };

	constexpr const char* Step4RefusalNames[] = { "none", "no path", "file unreadable or over 4 MiB", "file hash",
		"magic or version", "stamp not accepted", "rules signature", "index space", "feature hash", "queue, variant or shape",
		"a weight or bias out of range", "calibration out of range", "queue not in version 1", "file cut or too long" };

#pragma pack(push, 1)
	struct Step4QueueRecord
	{
		// 0 off, 1 on with the model loaded, 2 on but refused.
		uint8_t State;
		uint8_t Refusal;
		uint8_t Sides;
		uint8_t Factories;
		int32_t Tau;
		uint32_t TemperatureBits;
		uint32_t BestEpoch;
		uint64_t FileHash;
		uint64_t Seed;
		uint64_t RulesSignature;
		uint64_t IndexSpace;
		uint64_t FeatureHash;
		uint64_t Zero;
	};

	struct Step4SettingsRecord
	{
		uint16_t Version;
		uint16_t Zero1;
		uint32_t WindowFrames;
		uint8_t Share;
		uint8_t Kind;
		// Block version 2: where the option comes from (1 network, 2 runner-up).
		uint8_t Source;
		uint8_t Zero2;
		uint32_t Seed;
		Step4QueueRecord Queues[ShadowQueues];
	};

	struct Step4FateHeader
	{
		uint32_t Entries;
		uint32_t NotKept;
	};

	// What a started object achieved (spec 26 §15.3).
	struct Step4FateRecord
	{
		uint32_t Object;
		uint32_t Pick;
		uint32_t StartFrame;
		uint32_t EndFrame;
		uint8_t House;
		uint8_t Queue;
		int16_t Type;
		uint8_t Fate;
		uint8_t KillerHouse;
		uint16_t Kills;
		int32_t ValueDestroyed;
		uint32_t Zero;
	};

	struct Step4DrawHeader
	{
		uint32_t Entries;
		uint32_t ErrorFrame;
		uint32_t ErrorCode;
		uint32_t WindowsWithPasses;
	};

	struct Step4DrawRecord
	{
		uint8_t House;
		uint8_t Queue;
		// 1 rules, 2 network.
		uint8_t Assignment;
		uint8_t Share;
		uint32_t Window;
		uint32_t FirstFrame;
		uint32_t LastFrame;
		uint16_t Eligible;
		uint16_t Substituted;
		uint16_t Kept;
		uint16_t FinalWasAnswer;
		uint16_t Starts;
		uint16_t StartsAssigned;
		uint16_t Draw;
		uint16_t Zero;
	};

	struct Step4SnapshotRecord
	{
		uint32_t Frame;
		uint8_t House;
		uint8_t Team;
		uint16_t Zero;
		int32_t Money;
		int32_t Score;
		int32_t Kills;
		int32_t Losses;
	};
#pragma pack(pop)

	static_assert(sizeof(Step4QueueRecord) == 64 && sizeof(Step4SettingsRecord) == 336 && sizeof(Step4DrawHeader) == 16);
	static_assert(sizeof(Step4DrawRecord) == 32 && sizeof(Step4SnapshotRecord) == 24);
	static_assert(sizeof(Step4FateHeader) == 8 && sizeof(Step4FateRecord) == 32 && offsetof(Step4FateRecord, Fate) == 20
		&& offsetof(Step4FateRecord, ValueDestroyed) == 24 && offsetof(Step4SettingsRecord, Source) == 10);
	static_assert(sizeof(ShadowPickRecord) + sizeof(ShadowStep4Block) == 336 && NeuralAI::InputVectorSize == Step4Core::InputCount);
	static_assert(ShadowMaxCandidates == static_cast<size_t>(Step4Core::MaxCandidates));

	// The answer of the network for one queue of a house, given at the fix of a pass.
	struct Step4Answer
	{
		bool Valid { false };
		uint32_t Pass { 0 };
		uint8_t Code { Step4AnswerNotAsked };
		int Type { -1 };
		int32_t Confidence { 0 };
		// The scored pick of the pass that answered.
		int ScoredType { -1 };
		uint32_t PickId { 0 };
	};

	// Telemetry of a house (the step4 keys of its decisions). Nothing in the game reads it.
	struct Step4Counts
	{
		uint32_t Answers { 0 };
		uint32_t NotSure { 0 };
		std::array<uint32_t, 10> Confidence {};
		uint32_t Eligible { 0 };
		uint32_t Substituted { 0 };
		uint32_t Kept { 0 };
		uint32_t Rules { 0 };
		std::array<uint32_t, 2> QueueEligible {};
		std::array<uint32_t, 2> QueueSubstituted {};
		double InferUs { 0.0 };
	};

	// A start of the option that the draw assigned, for the trajectory's pick of that start.
	struct Step4DrawnStart
	{
		DWORD Object { 0 };
		bool NetworkAssigned { false };
		int8_t WinnerSlot { -1 };
		int8_t RunnerSlot { -1 };
		int16_t Margin { 0 };
		uint8_t Share { 0 };
	};

	struct Step4House
	{
		bool Recorded { false };
		uint8_t Policy { ShadowNone };
		uint32_t Passes { 0 };
		std::array<Step4Answer, ShadowQueues> Answers {};
		std::array<int64_t, ShadowQueues> LastWindowWithPass { -1, -1, -1, -1, -1 };
		Step4Counts Counts {};
		// The drawn starts found by the last scan of the house's factories.
		std::vector<Step4DrawnStart> DrawnStarts;
	};

	struct Step4Queue
	{
		bool Asked { false };
		Step4QueueRecord Record {};
		Step4Core::Model Model;
		Step4Core::Runner Runner;
	};

	struct Step4Match
	{
		uint8_t Kind { 0 };
		uint8_t Source { Step4SourceNetwork };
		int Share { 0 };
		int Every { 1 };
		uint32_t Seed { 0 };
		// On, and not stopped by an error.
		bool Running { false };
		uint32_t ErrorFrame { 0 };
		uint8_t ErrorCode { 0 };
		int LastFrame { 0 };
		uint32_t WindowsWithPasses { 0 };
		std::array<Step4Queue, ShadowQueues> Queues;
		std::array<Step4House, ShadowHouses> Houses;
		Step4Core::TypeTable Table;
		std::map<std::tuple<uint32_t, int, int>, Step4DrawRecord> Draws;
		std::vector<Step4SnapshotRecord> Snapshots;
		int LastSnapshotFrame { -1 };
		// The vehicle candidates of the pass in progress: type, restores the income, answers a ferry demand.
		bool NoteTraits { false };
		std::vector<std::tuple<int, bool, bool>> Traits;
		// A test match (PHOBOS_SHADOW_TEST=1) logs the recent picks that each answer read.
		bool LogRecent { false };
		// FATE: one entry per written matched start, in their order, and where each object's entry is.
		std::vector<Step4FateRecord> Fates;
		std::unordered_map<DWORD, uint32_t> FateOf;
		uint32_t FatesNotKept { 0 };
		bool FatesClosed { false };
	};

	// Kept after the end of the match, for the last telemetry. A new scenario replaces it.
	std::unique_ptr<Step4Match> Step4Run;

	void AddStep4(uint16_t& counter)
	{
		if (counter < 65535)
			++counter;
	}

	// The model of the queue is loaded and the house's side is in its mask (whether or not an error stopped it since).
	bool IsStep4Switched(int house, int queue)
	{
		if (!Step4Run || house < 0 || house >= ShadowHouses || (queue != ShadowInfantry && queue != ShadowVehicles))
			return false;

		auto const& state = Step4Run->Houses[house];
		auto const& settings = Step4Run->Queues[queue];
		return settings.Record.State == 1 && state.Recorded && state.Policy <= 1 && (settings.Record.Sides & (1u << state.Policy)) != 0;
	}

	// Types the network never decides (spec 26 §3.3): economy, deployers and engineers. Read from traits only.
	bool IsStep4Protected(int queue, int typeIndex)
	{
		const TechnoTypeClass* pType = nullptr;

		if (queue == ShadowInfantry && typeIndex >= 0 && typeIndex < InfantryTypeClass::Array.Count)
			pType = InfantryTypeClass::Array.GetItem(typeIndex);
		else if (queue == ShadowVehicles && typeIndex >= 0 && typeIndex < UnitTypeClass::Array.Count)
			pType = UnitTypeClass::Array.GetItem(typeIndex);

		if (!pType)
			return true;

		if (pType->ResourceGatherer || pType->DeploysInto)
			return true;

		if (queue == ShadowVehicles && static_cast<const UnitTypeClass*>(pType)->Harvester)
			return true;

		return queue == ShadowInfantry && static_cast<const InfantryTypeClass*>(pType)->Engineer;
	}

	void StopStep4(uint8_t code)
	{
		auto& run = *Step4Run;

		if (!run.Running)
			return;

		run.Running = false;
		run.ErrorFrame = static_cast<uint32_t>(std::max(Unsorted::CurrentFrame, 1));
		run.ErrorCode = code;
		run.NoteTraits = false;

		for (auto& house : run.Houses)
		{
			for (auto& answer : house.Answers)
				answer = Step4Answer {};
		}

		Debug::Log("[NeuralAI] Step 4 stopped for the rest of the match, frame %d: error %d.\n", Unsorted::CurrentFrame, code);
	}

	const ShadowCandidateRecord* FindStep4Candidate(const std::vector<ShadowCandidateRecord>& candidates, int typeIndex)
	{
		if (typeIndex < 0)
			return nullptr;

		auto const it = std::find_if(candidates.begin(), candidates.end(),
			[typeIndex](const ShadowCandidateRecord& candidate) { return candidate.TypeIndex == typeIndex; });
		return it != candidates.end() ? &*it : nullptr;
	}

	// A pass of a recorded house begins.
	void BeginStep4Pass(const HouseClass* pHouse)
	{
		if (!Step4Run || !pHouse || pHouse->ArrayIndex < 0 || pHouse->ArrayIndex >= ShadowHouses)
			return;

		auto& run = *Step4Run;
		const int frame = Unsorted::CurrentFrame;

		if (frame < run.LastFrame)
			StopStep4(Step4ErrorFramesBack);

		run.LastFrame = std::max(run.LastFrame, frame);
		auto& state = run.Houses[pHouse->ArrayIndex];
		state.Passes++;
		state.DrawnStarts.clear();
		run.Traits.clear();
		run.NoteTraits = run.Running && IsStep4Switched(pHouse->ArrayIndex, ShadowVehicles);
	}

	// What a vehicle candidate of this pass would tell the rules if it were the pick.
	void NoteStep4VehicleTraits(int typeIndex, bool restoresIncome, bool answersFerryDemand)
	{
		if (Step4Run && Step4Run->NoteTraits)
			Step4Run->Traits.emplace_back(typeIndex, restoresIncome, answersFerryDemand);
	}

	// At the scored point of a pass: whether the answer of the last pass may take the place of the scored pick (spec 26
	// §3), the draw of the window (§4), and the answer put in if the window is the network's. The vehicle queue also
	// gives what its rules read about the pick, so the answer brings its own.
	void ConsiderStep4(const HouseClass* pHouse, int queue, bool noIncome, bool belowTankFloor, bool savingForTransport,
		int& bestIdx, int& bestScore, bool* pRestoresIncome = nullptr, bool* pAnswersFerryDemand = nullptr)
	{
		if (!Step4Run || !ShadowPassOn || !pHouse || !IsStep4Switched(pHouse->ArrayIndex, queue))
			return;

		auto& run = *Step4Run;
		const int house = pHouse->ArrayIndex;
		const int frame = Unsorted::CurrentFrame;
		const uint32_t window = static_cast<uint32_t>(frame / Step4WindowFrames);
		auto& work = Shadow->Work[queue];
		auto& block = work.Step4;
		auto& state = run.Houses[house];
		block.State = Step4StateNoAnswer;
		block.Share = static_cast<uint8_t>(run.Share);
		block.Window = window;

		if (state.LastWindowWithPass[queue] != static_cast<int64_t>(window))
		{
			state.LastWindowWithPass[queue] = window;
			run.WindowsWithPasses++;
		}

		auto const& answer = state.Answers[queue];
		const uint32_t age = state.Passes - answer.Pass;
		const bool runnerUp = run.Source == Step4SourceRunnerUp;

		if (!run.Running)
			return;

		// The network's option is the answer of the last pass; the runner-up is chosen below, from this pass.
		if (!runnerUp)
		{
			if (!answer.Valid || answer.Code == Step4AnswerNotAsked || age < 1 || age > static_cast<uint32_t>(run.Every))
				return;

			block.ConsideredType = static_cast<int16_t>(answer.Type);
			block.ConsideredConfidence = answer.Confidence;
			block.ConsideredPick = answer.PickId;
		}

		auto const& macro = GetMacroState(pHouse);
		const uint32_t conditions = (pHouse->HasLowPower() ? ShadowLowPower : 0u)
			| (noIncome ? ShadowNoIncome : 0u)
			| (macro.CounterUnderAttack ? ShadowCounterUnderAttack : 0u)
			| (macro.RefinerySaveTarget > 0 ? ShadowSavesForRefinery : 0u)
			| (macro.HarvesterSaveTarget > 0 ? ShadowSavesForHarvester : 0u)
			| (macro.ExpansionSaveTarget > 0 ? ShadowSavesForMcv : 0u)
			| (queue == ShadowVehicles && belowTankFloor ? ShadowBelowTankFloor : 0u)
			| (savingForTransport ? ShadowSavesForTransport : 0u);

		const int scored = bestIdx;
		auto const pScored = FindStep4Candidate(work.Candidates, scored);

		// What the vehicle rules read about a candidate, as noted in this pass.
		auto const traitsOf = [&run](int type) -> const std::tuple<int, bool, bool>*
		{
			auto const it = std::find_if(run.Traits.begin(), run.Traits.end(),
				[type](const std::tuple<int, bool, bool>& traits) { return std::get<0>(traits) == type; });
			return it != run.Traits.end() ? &*it : nullptr;
		};

		auto const isFree = [](const ShadowCandidateRecord* pCandidate)
		{
			return (pCandidate->Flags & ShadowFree) != 0 && pCandidate->Slot >= 0;
		};

		const bool countGood = work.Candidates.size() >= Step4MinCandidates && work.Candidates.size() <= ShadowMaxCandidates;
		const ShadowCandidateRecord* pOption = nullptr;
		uint8_t reason = 0;

		if (runnerUp)
		{
			// R: the highest total among the other candidates that are free, have a slot and are not protected (vehicles:
			// whose traits were noted), the first one on a tie (spec 26 §15.2).
			for (auto const& candidate : work.Candidates)
			{
				if (candidate.TypeIndex == scored || !isFree(&candidate) || IsStep4Protected(queue, candidate.TypeIndex)
					|| (queue == ShadowVehicles && !traitsOf(candidate.TypeIndex)))
				{
					continue;
				}

				if (!pOption || candidate.Total > pOption->Total)
					pOption = &candidate;
			}

			block.ConsideredType = static_cast<int16_t>(pOption ? pOption->TypeIndex : -1);

			if (conditions != 0)
				reason = Step4ReasonCondition;
			else if (scored < 0 || !pScored)
				reason = Step4ReasonScoredMoved;
			else if (!pOption)
				reason = Step4ReasonNotCandidate;
			else if (IsStep4Protected(queue, scored))
				reason = Step4ReasonProtected;
			else if (!isFree(pScored))
				reason = Step4ReasonNotFree;
			else if (pScored->Total - pOption->Total > Step4RunnerGapLimit)
				reason = Step4ReasonGap;
			else if (!countGood)
				reason = Step4ReasonCandidateCount;
		}
		else
		{
			pOption = FindStep4Candidate(work.Candidates, answer.Type);

			if (conditions != 0)
				reason = Step4ReasonCondition;
			else if (scored < 0 || scored != answer.ScoredType || !pScored)
				reason = Step4ReasonScoredMoved;
			else if (!pOption || (queue == ShadowVehicles && !traitsOf(answer.Type)))
				reason = Step4ReasonNotCandidate;
			else if (IsStep4Protected(queue, scored) || IsStep4Protected(queue, answer.Type))
				reason = Step4ReasonProtected;
			else if (!isFree(pScored) || !isFree(pOption))
				reason = Step4ReasonNotFree;
			else if (pScored->Total - pOption->Total > Step4GapLimit)
				reason = Step4ReasonGap;
			else if (!countGood)
				reason = Step4ReasonCandidateCount;
			else if (answer.Code == Step4AnswerNotSure)
				reason = Step4ReasonNotSure;
			else if (answer.Type == scored)
				reason = Step4ReasonSame;
		}

		if (reason != 0)
		{
			block.State = Step4StateNotEligible;
			block.Reason = reason;
			return;
		}

		const uint16_t draw = Step4Core::DrawValue(run.Seed, static_cast<uint8_t>(house), static_cast<uint8_t>(queue), window);
		const bool network = Step4Core::GoesToNetwork(draw, run.Share);
		block.State = network ? Step4StateNetwork : Step4StateRules;
		block.Draw = draw;
		block.Margin = network ? pOption->Total - pScored->Total : pScored->Total - pOption->Total;

		auto [it, isNew] = run.Draws.try_emplace(std::make_tuple(window, house, queue));
		auto& entry = it->second;

		if (isNew)
		{
			entry.House = static_cast<uint8_t>(house);
			entry.Queue = static_cast<uint8_t>(queue);
			entry.Assignment = network ? 2 : 1;
			entry.Share = static_cast<uint8_t>(run.Share);
			entry.Window = window;
			entry.FirstFrame = static_cast<uint32_t>(frame);
			entry.Draw = draw;
			Debug::Log("[NeuralAI] Step 4: house %d queue %d window %u goes to the %s (draw %u, limit %u, share %d%%)\n",
				house, queue, window, network ? (runnerUp ? "runner-up" : "network") : "rules", static_cast<unsigned int>(draw),
				static_cast<unsigned int>(run.Share * 65536 / 100), run.Share);
		}

		entry.LastFrame = static_cast<uint32_t>(frame);
		AddStep4(entry.Eligible);
		auto& counts = state.Counts;
		const size_t queueSlot = queue == ShadowInfantry ? 0 : 1;
		counts.Eligible++;
		counts.QueueEligible[queueSlot]++;

		if (!network)
		{
			counts.Rules++;
			return;
		}

		AddStep4(entry.Substituted);
		counts.Substituted++;
		counts.QueueSubstituted[queueSlot]++;
		const int option = pOption->TypeIndex;
		NoteShadowStep(queue, ShadowRule::Network, option);
		bestIdx = option;
		bestScore = pOption->Total;
		auto const pTraits = queue == ShadowVehicles ? traitsOf(option) : nullptr;

		if (pTraits && pRestoresIncome)
			*pRestoresIncome = std::get<1>(*pTraits);

		if (pTraits && pAnswersFerryDemand)
			*pAnswersFerryDemand = std::get<2>(*pTraits);
	}

	// The pick of a queue is fixed: its step-4 block, and the network's answer for the next pass (spec 26 §2.2).
	void FixStep4Pick(const HouseClass* pHouse, int queue, ShadowPick& pick)
	{
		if (!Step4Run || Shadow->Head.Version < 2)
			return;

		const int house = pHouse->ArrayIndex;

		if (!IsStep4Switched(house, queue))
			return;

		auto& run = *Step4Run;
		auto& state = run.Houses[house];
		auto& block = pick.Step4;
		auto const& record = pick.Record;
		block = Shadow->Work[queue].Step4;

		if (block.State == Step4StateOff)
		{
			block.State = Step4StateNoAnswer;
			block.Share = static_cast<uint8_t>(run.Share);
			block.Window = static_cast<uint32_t>(Unsorted::CurrentFrame / Step4WindowFrames);
		}

		if (block.State == Step4StateRules || block.State == Step4StateNetwork)
		{
			const uint32_t window = block.Window;
			auto const it = run.Draws.find(std::make_tuple(window, house, queue));

			if (it != run.Draws.end() && block.State == Step4StateNetwork && record.Rule == static_cast<uint8_t>(ShadowRule::Network))
			{
				AddStep4(it->second.Kept);
				state.Counts.Kept++;
			}
			else if (it != run.Draws.end() && block.State == Step4StateRules && record.FinalType == block.ConsideredType)
			{
				AddStep4(it->second.FinalWasAnswer);
			}
		}

		auto& stored = state.Answers[queue];

		if (!run.Running)
			return;

		// With source 2 nothing is answered at the fix: the runner-up is chosen at the scored point (spec 26 §15.2).
		if (run.Source == Step4SourceRunnerUp)
		{
			stored = Step4Answer {};
			return;
		}

		auto const& candidates = pick.Candidates;
		const bool normal = record.Rule == static_cast<uint8_t>(ShadowRule::Scored) || record.Rule == static_cast<uint8_t>(ShadowRule::Network);

		if (!normal || record.Conditions != 0 || candidates.size() < Step4MinCandidates || candidates.size() > ShadowMaxCandidates
			|| record.ScoredType < 0 || IsStep4Protected(queue, record.ScoredType))
		{
			stored = Step4Answer {};
			return;
		}

		// With PHOBOS_STEP4_EVERY above 1 an answer is computed at most every that many passes.
		if (stored.Valid && state.Passes - stored.Pass < static_cast<uint32_t>(run.Every))
			return;

		auto& settings = run.Queues[queue];
		std::array<Step4Core::Candidate, Step4Core::MaxCandidates> list {};

		for (size_t index = 0; index < candidates.size(); ++index)
			list[index] = { candidates[index].TypeIndex, candidates[index].Flags, candidates[index].Owned };

		Step4Core::PickView view {};
		view.Queue = static_cast<uint8_t>(queue);
		std::memcpy(view.Inputs, record.Inputs, sizeof(view.Inputs));
		view.Money = record.Money;
		view.Conditions = record.Conditions;
		view.Difficulty = record.Difficulty;
		view.Archetype = record.Archetype;
		view.Expert = record.Expert;
		view.Policy = record.Policy;
		view.Frame = record.Frame;
		view.Candidates = list.data();
		view.Count = static_cast<int>(candidates.size());
		// The house's earlier stored picks of the queue (spec 24 §18.6). This pick is not stored yet, and no earlier pick
		// can still be stored: it is no longer published.
		auto const& recent = Shadow->Houses[house].Queues[queue];
		view.Recent = recent.Recent.data();
		view.RecentCount = recent.RecentCount;

		LARGE_INTEGER frequency {};
		LARGE_INTEGER before {};
		LARGE_INTEGER after {};
		QueryPerformanceFrequency(&frequency);
		QueryPerformanceCounter(&before);
		auto const result = settings.Runner.Run(settings.Model, run.Table, view);
		QueryPerformanceCounter(&after);
		auto& counts = state.Counts;
		counts.InferUs += 1000000.0 * static_cast<double>(after.QuadPart - before.QuadPart) / static_cast<double>(frequency.QuadPart);

		if (result.Error != Step4Core::ErrorNone || result.Index < 0 || result.Index >= view.Count)
		{
			StopStep4(result.Error != Step4Core::ErrorNone ? result.Error : static_cast<uint8_t>(Step4Core::ErrorCandidates));
			return;
		}

		// For the LAN test of spec 24 §18.6: the list read at each answer, to compare on both clients with E(p) computed from
		// the stored file.
		if (run.LogRecent)
		{
			char list[160] {};
			int length = 0;

			for (int r = 0; r < view.RecentCount && length >= 0 && length < static_cast<int>(sizeof(list)); ++r)
			{
				length += std::snprintf(list + length, sizeof(list) - static_cast<size_t>(length), " %d@%u", view.Recent[r].FinalType,
					view.Recent[r].Frame);
			}

			Debug::Log("[NeuralAI] Step 4 recent: house %d queue %d pick %u frame %u list %d:%s\n", house, queue, record.Id,
				record.Frame, view.RecentCount, list);
		}

		const int type = candidates[result.Index].TypeIndex;
		uint8_t code = Step4AnswerPick;

		if (!Step4Core::IsSure(result.ConfidenceQ16, settings.Model.Header().TauQ16))
			code = Step4AnswerNotSure;
		else if (type == record.ScoredType)
			code = Step4AnswerScored;

		stored.Valid = true;
		stored.Pass = state.Passes;
		stored.Code = code;
		stored.Type = type;
		stored.Confidence = result.ConfidenceQ16;
		stored.ScoredType = record.ScoredType;
		stored.PickId = record.Id;
		block.Answer = code;
		block.AnsweredType = static_cast<int16_t>(type);
		block.AnsweredConfidence = result.ConfidenceQ16;
		counts.Answers++;
		counts.Confidence[Step4Core::ConfidenceBucket(result.ConfidenceQ16)]++;

		if (code == Step4AnswerNotSure)
			counts.NotSure++;
	}

	// A start that the recorder tied to its pick. Starts of eligible passes are counted in their window, and a start of
	// the option that the draw assigned is kept for the trajectory (spec 26 §6.1).
	void NoteStep4Start(const HouseClass* pHouse, int queue, const ShadowPick& pick, DWORD object)
	{
		auto const& block = pick.Step4;

		if (!Step4Run || (block.State != Step4StateRules && block.State != Step4StateNetwork))
			return;

		auto& run = *Step4Run;
		const int house = pHouse->ArrayIndex;
		const uint32_t window = block.Window;
		auto const it = run.Draws.find(std::make_tuple(window, house, queue));

		if (it == run.Draws.end())
			return;

		auto& entry = it->second;
		AddStep4(entry.Starts);
		const bool network = block.State == Step4StateNetwork;
		const int started = pick.Record.FinalType;
		const bool assigned = network
			? pick.Record.Rule == static_cast<uint8_t>(ShadowRule::Network) && started == block.ConsideredType
			: started == pick.Record.ScoredType;

		if (!assigned)
			return;

		AddStep4(entry.StartsAssigned);

		// Only a drawn pick of an ordinary training match teaches, and only with a share that gives each option a chance.
		if (run.Kind != Step4KindTraining || block.Share < 1 || block.Share > 99)
			return;

		auto const pScored = FindStep4Candidate(pick.Candidates, pick.Record.ScoredType);
		auto const pAnswer = FindStep4Candidate(pick.Candidates, block.ConsideredType);

		if (!pScored || !pAnswer)
			return;

		auto const pWinner = network ? pAnswer : pScored;
		auto const pRunner = network ? pScored : pAnswer;

		if (pWinner->Slot < 0 || pWinner->Slot >= Step4TrajectorySlots || pRunner->Slot < 0 || pRunner->Slot >= Step4TrajectorySlots)
			return;

		Step4DrawnStart drawn {};
		drawn.Object = object;
		drawn.NetworkAssigned = network;
		drawn.WinnerSlot = pWinner->Slot;
		drawn.RunnerSlot = pRunner->Slot;
		const int margin = block.Margin;
		drawn.Margin = static_cast<int16_t>(std::clamp(margin, -32767, 32767));
		drawn.Share = block.Share;
		run.Houses[house].DrawnStarts.push_back(drawn);
	}

	// The drawn start of this object, found by the last scan of the house's factories.
	const Step4DrawnStart* FindStep4DrawnStart(int house, DWORD object)
	{
		if (!Step4Run || house < 0 || house >= ShadowHouses)
			return nullptr;

		auto const& starts = Step4Run->Houses[house].DrawnStarts;
		auto const it = std::find_if(starts.begin(), starts.end(), [object](const Step4DrawnStart& start) { return start.Object == object; });
		return it != starts.end() ? &*it : nullptr;
	}

	// A matched start was written: its object gets a FATE entry (spec 26 §15.3), unless it has one or the cap is reached.
	void NoteStep4Fate(const ShadowStartRecord& start)
	{
		if (!Step4Run || Step4Run->FatesClosed || start.Object == 0)
			return;

		auto& run = *Step4Run;

		if (run.FateOf.count(start.Object) != 0)
			return;

		if (run.Fates.size() >= Step4MaxFates)
		{
			run.FatesNotKept++;
			return;
		}

		run.FateOf.emplace(start.Object, static_cast<uint32_t>(run.Fates.size()));
		Step4FateRecord fate {};
		fate.Object = start.Object;
		fate.Pick = start.Pick;
		fate.StartFrame = start.Frame;
		fate.House = start.House;
		fate.Queue = start.Queue;
		fate.Type = start.StartedType;
		fate.Fate = Step4FateOpen;
		fate.KillerHouse = Step4NoHouse;
		run.Fates.push_back(fate);
	}

	// A techno is destroyed (TechnoClass::RegisterDestruction, the same on every client): its own entry, and the credit
	// of its killer's entry for an enemy object (spec 26 §15.3). Only the record reads it.
	void NoteStep4Destroyed(TechnoClass* pVictim, TechnoClass* pKiller)
	{
		if (!Step4Run || Step4Run->FatesClosed || Step4Run->Fates.empty() || !pVictim)
			return;

		auto& run = *Step4Run;
		auto const victim = run.FateOf.find(pVictim->UniqueID);

		if (victim != run.FateOf.end())
		{
			auto& fate = run.Fates[victim->second];

			if (fate.Fate == Step4FateOpen)
			{
				fate.Fate = Step4FateDestroyed;
				fate.EndFrame = static_cast<uint32_t>(std::max(Unsorted::CurrentFrame, 0));
				auto const pKillerOwner = pKiller ? pKiller->Owner : nullptr;
				fate.KillerHouse = pKillerOwner && pKillerOwner->ArrayIndex >= 0 && pKillerOwner->ArrayIndex < Step4NoHouse
					? static_cast<uint8_t>(pKillerOwner->ArrayIndex)
					: Step4NoHouse;
			}
		}

		if (!pKiller)
			return;

		auto const killer = run.FateOf.find(pKiller->UniqueID);

		if (killer == run.FateOf.end())
			return;

		auto& credit = run.Fates[killer->second];
		auto const pKillerOwner = pKiller->Owner;
		auto const pVictimOwner = pVictim->Owner;

		if (!pKillerOwner || !pVictimOwner || pKillerOwner->ArrayIndex != credit.House || pVictimOwner == pKillerOwner
			|| pKillerOwner->IsAlliedWith(pVictimOwner))
		{
			return;
		}

		if (credit.Kills < 65535)
			credit.Kills++;

		if (auto const pType = pVictim->GetTechnoType())
			credit.ValueDestroyed += pType->Cost;
	}

	// The match ends: every entry gets its fate, and FATE takes no more (spec 26 §15.3).
	void CloseStep4Fates()
	{
		if (!Step4Run || Step4Run->FatesClosed)
			return;

		auto& run = *Step4Run;

		if (!run.Fates.empty())
		{
			for (auto const pTechno : TechnoClass::Array)
			{
				if (!pTechno)
					continue;

				auto const it = run.FateOf.find(pTechno->UniqueID);

				if (it == run.FateOf.end())
					continue;

				auto& fate = run.Fates[it->second];

				if (fate.Fate == Step4FateOpen)
				{
					fate.Fate = pTechno->Owner && pTechno->Owner->ArrayIndex == fate.House ? Step4FateAlive
						: Step4FateAliveOtherOwner;
				}
			}
		}

		const uint32_t frame = static_cast<uint32_t>(std::max(Unsorted::CurrentFrame, 0));

		for (auto& fate : run.Fates)
		{
			if (fate.Fate == Step4FateOpen)
				fate.Fate = Step4FateGone;

			if (fate.Fate != Step4FateDestroyed)
				fate.EndFrame = frame;
		}

		run.FatesClosed = true;
	}

	// Money, score, kills and losses of every house with a policy, for the short-term measure (spec 26 §5.6). Only the
	// record reads them.
	void TakeStep4Snapshot()
	{
		if (!Step4Run || !ShadowRecording || Shadow->Head.Version < 2)
			return;

		const int frame = Unsorted::CurrentFrame;

		if (frame == Step4Run->LastSnapshotFrame)
			return;

		Step4Run->LastSnapshotFrame = frame;

		for (auto const pHouse : HouseClass::Array)
		{
			if (!pHouse || pHouse->ArrayIndex < 0 || pHouse->ArrayIndex >= ShadowHouses || !Shadow->Houses[pHouse->ArrayIndex].On)
				continue;

			int team = pHouse->ArrayIndex;

			for (auto const pOther : HouseClass::Array)
			{
				if (pOther && pOther->ArrayIndex < team && pHouse->IsAlliedWith(pOther))
					team = pOther->ArrayIndex;
			}

			int knownFoe = 0;
			int kills = 0;
			int losses = 0;
			IntentWorths(pHouse, knownFoe, kills, losses);

			Step4SnapshotRecord snapshot {};
			snapshot.Frame = static_cast<uint32_t>(frame);
			snapshot.House = static_cast<uint8_t>(pHouse->ArrayIndex);
			snapshot.Team = static_cast<uint8_t>(team);
			snapshot.Money = pHouse->Available_Money();
			snapshot.Score = HouseMatchScore(pHouse);
			snapshot.Kills = kills;
			snapshot.Losses = losses;
			Step4Run->Snapshots.push_back(snapshot);
		}
	}

	// The STP4 chunk.
	void BuildStep4Settings(std::vector<uint8_t>& payload)
	{
		Step4SettingsRecord settings {};
		// Block version 2 has the source (spec 26 §15.2).
		settings.Version = 2;
		settings.WindowFrames = Step4WindowFrames;
		settings.Source = Step4SourceNetwork;

		if (Step4Run)
		{
			settings.Share = static_cast<uint8_t>(Step4Run->Share);
			settings.Kind = Step4Run->Kind;
			settings.Source = Step4Run->Source;
			settings.Seed = Step4Run->Seed;

			for (size_t queue = 0; queue < ShadowQueues; ++queue)
				settings.Queues[queue] = Step4Run->Queues[queue].Record;
		}

		AppendShadow(payload, settings);
	}

	// Room that the DRAW, HSNP and FATE chunks need now, with room for moreFates FATE entries to come.
	size_t Step4EndBytes(size_t moreFates)
	{
		if (!Step4Run || !Shadow || Shadow->Head.Version < 2)
			return 0;

		auto const& run = *Step4Run;
		const size_t fates = run.FatesClosed ? run.Fates.size() : std::min(run.Fates.size() + moreFates, Step4MaxFates);
		return 3 * sizeof(ShadowChunkHeader) + sizeof(Step4DrawHeader) + run.Draws.size() * sizeof(Step4DrawRecord)
			+ sizeof(uint32_t) + (run.Snapshots.size() + ShadowHouses) * sizeof(Step4SnapshotRecord)
			+ sizeof(Step4FateHeader) + fates * sizeof(Step4FateRecord);
	}

	// The match ends: the last snapshot, then DRAW, HSNP and FATE, right before TAIL. False if the record was stopped.
	bool WriteStep4End(ShadowTailRecord& totals)
	{
		TakeStep4Snapshot();
		CloseStep4Fates();
		std::vector<uint8_t> draws;
		std::vector<uint8_t> snapshots;
		std::vector<uint8_t> fates;
		Step4DrawHeader header {};
		Step4FateHeader fateHeader {};

		if (Step4Run)
		{
			header.Entries = static_cast<uint32_t>(Step4Run->Draws.size());
			header.ErrorFrame = Step4Run->ErrorFrame;
			header.ErrorCode = Step4Run->ErrorCode;
			header.WindowsWithPasses = Step4Run->WindowsWithPasses;
			fateHeader.Entries = static_cast<uint32_t>(Step4Run->Fates.size());
			fateHeader.NotKept = Step4Run->FatesNotKept;
		}

		AppendShadow(draws, header);
		AppendShadow(snapshots, static_cast<uint32_t>(Step4Run ? Step4Run->Snapshots.size() : 0));
		AppendShadow(fates, fateHeader);

		if (Step4Run)
		{
			for (auto const& [key, entry] : Step4Run->Draws)
				AppendShadow(draws, entry);

			AppendShadowAll(snapshots, Step4Run->Snapshots);
			AppendShadowAll(fates, Step4Run->Fates);
			Step4Run->Running = false;
			Step4Run->NoteTraits = false;
		}

		if (!WriteShadowChunk("DRAW", draws) || !WriteShadowChunk("HSNP", snapshots) || !WriteShadowChunk("FATE", fates))
			return false;

		totals.DrawEntries = header.Entries;
		totals.SnapshotEntries = Step4Run ? static_cast<uint32_t>(Step4Run->Snapshots.size()) : 0;
		totals.FateEntries = fateHeader.Entries;
		return true;
	}

	// Reads a whole number of at most three digits up to the next separator.
	bool ReadStep4Number(const char*& pText, int& value)
	{
		int digits = 0;
		value = 0;

		while (*pText >= '0' && *pText <= '9' && digits < 4)
		{
			value = value * 10 + (*pText - '0');
			++pText;
			++digits;
		}

		return digits > 0 && digits < 4;
	}

	// PHOBOS_STEP4: <queue>:<side mask>:<share>[,...]. Null if it is good, else why not.
	const char* ParseStep4Queues(const char* pText, Step4Match& run)
	{
		int share = -1;

		while (true)
		{
			int queue = 0;
			int sides = 0;
			int entryShare = 0;

			if (!ReadStep4Number(pText, queue) || *pText++ != ':' || !ReadStep4Number(pText, sides) || *pText++ != ':'
				|| !ReadStep4Number(pText, entryShare))
			{
				return "PHOBOS_STEP4 is not <queue>:<side mask>:<share>[,...]";
			}

			if (queue < 0 || queue >= ShadowQueues || sides < 1 || sides > 3 || entryShare < 0 || entryShare > 100)
				return "a value of PHOBOS_STEP4 is out of range";

			if (run.Queues[queue].Asked)
				return "PHOBOS_STEP4 names a queue twice";

			if (share >= 0 && entryShare != share)
				return "the queues of PHOBOS_STEP4 have different shares";

			share = entryShare;
			run.Queues[queue].Asked = true;
			run.Queues[queue].Record.Sides = static_cast<uint8_t>(sides);

			if (*pText == '\0')
				break;

			if (*pText++ != ',')
				return "PHOBOS_STEP4 is not <queue>:<side mask>:<share>[,...]";
		}

		run.Share = share;
		return nullptr;
	}

	// PHOBOS_STEP4_MODEL_<queue>: <absolute path>|<FNV-1a-64, 16 hex digits>.
	bool ParseStep4Model(const char* pText, std::string& path, uint64_t& hash)
	{
		auto const pBar = std::strrchr(pText, '|');

		if (!pBar || pBar == pText || std::strlen(pBar + 1) != 16)
			return false;

		hash = 0;

		for (auto pDigit = pBar + 1; *pDigit; ++pDigit)
		{
			const char c = *pDigit;
			const int digit = c >= '0' && c <= '9' ? c - '0' : (c >= 'a' && c <= 'f' ? c - 'a' + 10 : (c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1));

			if (digit < 0)
				return false;

			hash = (hash << 4) | static_cast<uint64_t>(digit);
		}

		path.assign(pText, pBar);
		return true;
	}

	// Reads a whole file of at most the core's limit. False if it cannot.
	bool ReadStep4File(const std::string& path, std::vector<uint8_t>& bytes)
	{
		const HANDLE file = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

		if (file == INVALID_HANDLE_VALUE)
			return false;

		LARGE_INTEGER size {};
		bool good = GetFileSizeEx(file, &size) && size.QuadPart > 0 && size.QuadPart <= static_cast<LONGLONG>(Step4Core::MaxModelSize);

		if (good)
		{
			bytes.resize(static_cast<size_t>(size.QuadPart));
			DWORD read = 0;
			good = ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr) && read == bytes.size();
		}

		CloseHandle(file);
		return good;
	}

	// The match begins (OnScenarioStart, after the shadow record started). A load never comes here, so step 4 stays
	// off after a load.
	void StartStep4()
	{
		Step4Run.reset();
		char text[256] {};
		const DWORD length = GetEnvironmentVariableA("PHOBOS_STEP4", text, sizeof(text));

		if (length == 0)
			return;

		if (!ShadowRecording)
		{
			Debug::Log("[NeuralAI] Step 4 off: the match is not recorded.\n");
			return;
		}

		auto run = std::make_unique<Step4Match>();
		const char* pWhyNot = length >= sizeof(text) ? "PHOBOS_STEP4 is too long" : ParseStep4Queues(text, *run);

		if (!pWhyNot)
		{
			char kind[4] {};
			const DWORD kindLength = GetEnvironmentVariableA("PHOBOS_STEP4_KIND", kind, sizeof(kind));

			if (kindLength != 1 || kind[0] < '1' || kind[0] > '3')
				pWhyNot = "PHOBOS_STEP4_KIND is not 1, 2 or 3";
			else
				run->Kind = static_cast<uint8_t>(kind[0] - '0');
		}

		if (!pWhyNot)
		{
			char every[4] {};
			const DWORD everyLength = GetEnvironmentVariableA("PHOBOS_STEP4_EVERY", every, sizeof(every));

			if (everyLength == 0)
				run->Every = 1;
			else if (everyLength == 1 && (every[0] == '1' || every[0] == '2' || every[0] == '4'))
				run->Every = every[0] - '0';
			else
				pWhyNot = "PHOBOS_STEP4_EVERY is not 1, 2 or 4";
		}

		if (!pWhyNot)
		{
			char source[4] {};
			const DWORD sourceLength = GetEnvironmentVariableA("PHOBOS_STEP4_SOURCE", source, sizeof(source));

			if (sourceLength == 0)
				run->Source = Step4SourceNetwork;
			else if (sourceLength == 1 && (source[0] == '1' || source[0] == '2'))
				run->Source = static_cast<uint8_t>(source[0] - '0');
			else
				pWhyNot = "PHOBOS_STEP4_SOURCE is not 1 or 2";
		}

		const bool runnerUp = run->Source == Step4SourceRunnerUp;

		// The models of the queues that version 1 has: path and hash. A queue without its variable has no path. The
		// runner-up needs no model, so its variables are not read.
		std::array<std::string, ShadowQueues> paths {};
		std::array<uint64_t, ShadowQueues> hashes {};

		for (int queue = 0; queue < ShadowQueues && !pWhyNot; ++queue)
		{
			if (runnerUp || !run->Queues[queue].Asked || (queue != ShadowInfantry && queue != ShadowVehicles))
				continue;

			char name[32] {};
			std::snprintf(name, sizeof(name), "PHOBOS_STEP4_MODEL_%d", queue);
			char value[1024] {};
			const DWORD valueLength = GetEnvironmentVariableA(name, value, sizeof(value));

			if (valueLength >= sizeof(value) || (valueLength > 0 && !ParseStep4Model(value, paths[queue], hashes[queue])))
				pWhyNot = "a PHOBOS_STEP4_MODEL variable is not <path>|<16 hex digits>";
		}

		if (pWhyNot)
		{
			Debug::Log("[NeuralAI] Step 4 off: %s.\n", pWhyNot);
			return;
		}

		run->Seed = Shadow->Head.Seed;
		char testText[4] {};
		run->LogRecent = GetEnvironmentVariableA("PHOBOS_SHADOW_TEST", testText, sizeof(testText)) == 1 && testText[0] == '1';

		for (size_t house = 0; house < ShadowHouses; ++house)
		{
			run->Houses[house].Recorded = Shadow->Houses[house].On;
			run->Houses[house].Policy = Shadow->Houses[house].Policy;
		}

		auto const types = BuildShadowTypeTable();
		const bool tableGood = run->Table.Parse(types.data(), types.size());

		for (int queue = 0; queue < ShadowQueues; ++queue)
		{
			auto& settings = run->Queues[queue];

			if (!settings.Asked)
				continue;

			auto& record = settings.Record;
			record.State = 2;

			// Source 2: queues 1 and 2 are on with no model; the others are refused as with a model (spec 26 §15.2).
			if (runnerUp)
			{
				if (queue != ShadowInfantry && queue != ShadowVehicles)
				{
					record.Refusal = Step4Core::RefusalQueue;
					Debug::Log("[NeuralAI] Step 4: queue %d refused (%s).\n", queue, Step4RefusalNames[record.Refusal]);
					continue;
				}

				record.State = 1;
				run->Running = true;
				Debug::Log("[NeuralAI] Step 4 on: queue %d, side mask %d, share %d%%, kind %d, the rules' runner-up within %d "
					"points.\n", queue, record.Sides, run->Share, run->Kind, Step4RunnerGapLimit);
				continue;
			}

			if (queue != ShadowInfantry && queue != ShadowVehicles)
				record.Refusal = Step4Core::RefusalQueue;
			else if (paths[queue].empty())
				record.Refusal = Step4Core::RefusalNoPath;
			else if (!tableGood)
				record.Refusal = Step4Core::RefusalIndexSpace;

			std::vector<uint8_t> bytes;

			if (record.Refusal == 0 && !ReadStep4File(paths[queue], bytes))
				record.Refusal = Step4Core::RefusalUnreadable;

			if (record.Refusal == 0)
			{
				record.FileHash = Step4Core::Fnv1a64(bytes.data(), bytes.size());

				if (record.FileHash != hashes[queue])
					record.Refusal = Step4Core::RefusalFileHash;
			}

			if (record.Refusal == 0)
			{
				record.Refusal = settings.Model.Load(bytes.data(), bytes.size(), static_cast<uint8_t>(queue), Step4DataStamps,
					std::size(Step4DataStamps), Shadow->Head.RulesSignature, run->Table);
			}

			if (record.Refusal != 0)
			{
				Debug::Log("[NeuralAI] Step 4: queue %d refused (%s).\n", queue,
					record.Refusal < std::size(Step4RefusalNames) ? Step4RefusalNames[record.Refusal] : "unknown");
				continue;
			}

			auto const& head = settings.Model.Header();
			record.State = 1;
			record.Factories = static_cast<uint8_t>(head.FactoryCount);
			record.Tau = head.TauQ16;
			record.TemperatureBits = head.TemperatureBits;
			record.BestEpoch = head.BestEpoch;
			record.Seed = head.Seed;
			record.RulesSignature = head.RulesSignature;
			record.IndexSpace = head.IndexSpace;
			record.FeatureHash = head.FeatureHash;
			settings.Runner.Reset();
			run->Running = true;
			Debug::Log("[NeuralAI] Step 4 on: queue %d, side mask %d, share %d%%, kind %d, every %d pass(es); model epoch %u, "
				"tau %d/65536, file %016llX.\n", queue, record.Sides, run->Share, run->Kind, run->Every, record.BestEpoch,
				record.Tau, record.FileHash);
		}

		// Switched on, even with every model refused: the record says so in version 2.
		auto& head = Shadow->Head;
		head.Version = 2;
		head.PickSize = static_cast<uint16_t>(sizeof(ShadowPickRecord) + sizeof(ShadowStep4Block));
		head.Rules = static_cast<uint32_t>(ShadowRuleCount);
		run->LastFrame = Unsorted::CurrentFrame;
		Step4Run = std::move(run);
		TakeStep4Snapshot();
	}

	// The step4 keys of a house's decisions (spec 26 §7.6). Only sent when the house has a queue switched on.
	void AppendStep4Decisions(int house, std::string& text)
	{
		if (!Step4Run || !(IsStep4Switched(house, ShadowInfantry) || IsStep4Switched(house, ShadowVehicles)))
			return;

		auto const& counts = Step4Run->Houses[house].Counts;
		char buffer[640];
		std::snprintf(buffer, sizeof(buffer),
			"%s\"step4On\": 1, \"step4Share\": %d, \"step4Answers\": %u, \"step4NoSe\": %u, \"step4Conf0\": %u, \"step4Conf1\": %u, "
			"\"step4Conf2\": %u, \"step4Conf3\": %u, \"step4Conf4\": %u, \"step4Conf5\": %u, \"step4Conf6\": %u, \"step4Conf7\": %u, "
			"\"step4Conf8\": %u, \"step4Conf9\": %u, \"step4Eligible\": %u, \"step4Substituted\": %u, \"step4Kept\": %u, "
			"\"step4Rules\": %u, \"step4Q1Eligible\": %u, \"step4Q1Substituted\": %u, \"step4Q2Eligible\": %u, "
			"\"step4Q2Substituted\": %u, \"step4Error\": %u, \"step4InferUs\": %llu",
			text.empty() ? "" : ", ", Step4Run->Share, counts.Answers, counts.NotSure, counts.Confidence[0], counts.Confidence[1],
			counts.Confidence[2], counts.Confidence[3], counts.Confidence[4], counts.Confidence[5], counts.Confidence[6],
			counts.Confidence[7], counts.Confidence[8], counts.Confidence[9], counts.Eligible, counts.Substituted, counts.Kept,
			counts.Rules, counts.QueueEligible[0], counts.QueueSubstituted[0], counts.QueueEligible[1], counts.QueueSubstituted[1],
			Step4Run->ErrorFrame, static_cast<unsigned long long>(counts.InferUs + 0.5));
		text += buffer;
	}
} // namespace
