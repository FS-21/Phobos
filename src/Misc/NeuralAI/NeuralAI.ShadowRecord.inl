// NeuralAI.ShadowRecord.inl: Record of what every production pick was made of, for the trainer's shadow mode.
// Part of NeuralAI.cpp (included in order; one translation unit).
//
// Only a training match (slots 1 to 59) that the trainer gave a token (PHOBOS_SHADOW_TOKEN) is recorded, in
// debug\shadow_<token>.bin. With PHOBOS_SHADOW_TEST=1 the test slots (60 to 63) can be recorded too, as only they write
// the determinism trace. The trainer never lets those files teach. The layout is a contract with the trainer (its
// docs\learning_review\21_shadow_record_format.md).
// It only copies values where the code already has them. No decision, telemetry or training reads any of it. It
// calls no rule, search, cache or gate, and uses no random number. Without a token every call returns at once.
namespace
{
	// Defined in NeuralAI.Tactics.inl. Both only read fields.
	bool IsKeptFromAI(const BuildingTypeClass* pType);
	bool IsAIOnlyBuilding(const TechnoTypeClass* pType);

	// The queues of the record, as in the trajectory's picks.
	constexpr int ShadowBuildings = 0;
	constexpr int ShadowInfantry = 1;
	constexpr int ShadowVehicles = 2;
	constexpr int ShadowShips = 3;
	constexpr int ShadowAircraft = 4;
	constexpr int ShadowQueues = 5;

	// The rules that can set a pick. The trainer has the same list, in the same order (RULES in shadow_format.rs).
	enum class ShadowRule : uint8_t
	{
		Scored,
		AirRaidDefense,
		PriorityAirfield,
		BankFactory,
		BankFirstShipyard,
		BankMcvPrerequisite,
		TechFloor,
		ForwardRepair,
		CrossingPrerequisite,
		CaptureBarracks,
		IslandHold,
		AllySite,
		PowerPlant,
		RefineryHold,
		HeldFieldRefinery,
		YardNext,
		TankFloor,
		LightVehicle,
		Repairer,
		BunkerVehicle,
		BankMcv,
		Deployer,
		DeployerSecondQueue,
		HarvesterHold,
		McvHold,
		Garrison,
		Unknown,
		// Step 4 put its option in place of the scored one: the network's answer, or with source 2 the rules' runner-up.
		// Only version 2 of the record has it.
		Network,
		Count
	};

	constexpr size_t ShadowRuleCount = static_cast<size_t>(ShadowRule::Count);
	// Version 1 of the record has the rule codes up to Unknown.
	constexpr uint32_t ShadowRulesVersion1 = static_cast<uint32_t>(ShadowRule::Unknown) + 1;

	// What a candidate's flags say.
	constexpr uint8_t ShadowFree = 1;
	constexpr uint8_t ShadowInProduction = 2;
	constexpr uint8_t ShadowYardBuilds = 4;
	constexpr uint8_t ShadowDeployerOnly = 8;
	constexpr uint8_t ShadowSampled = 16;

	// Conditions of a pick that the code has. The first six are read when the pick is fixed.
	constexpr uint32_t ShadowLowPower = 1u << 0;
	constexpr uint32_t ShadowNoIncome = 1u << 1;
	constexpr uint32_t ShadowCounterUnderAttack = 1u << 2;
	constexpr uint32_t ShadowSavesForRefinery = 1u << 3;
	constexpr uint32_t ShadowSavesForHarvester = 1u << 4;
	constexpr uint32_t ShadowSavesForMcv = 1u << 5;
	constexpr uint32_t ShadowAttackedLately = 1u << 6;
	constexpr uint32_t ShadowAirRaid = 1u << 7;
	constexpr uint32_t ShadowFirstFactoryPending = 1u << 8;
	constexpr uint32_t ShadowBelowTankFloor = 1u << 9;
	constexpr uint32_t ShadowSavesForTransport = 1u << 10;

	// How a proposal ended, whether its rule's conditions were true, and how a start is tied to a pick.
	enum class ShadowProposalState : uint8_t { Offered = 1, Deciding = 2, KeptBack = 3, NoData = 4, Vetoed = 5 };
	enum class ShadowActive : uint8_t { NotKnown = 0, Yes = 1, No = 2 };
	enum class ShadowStartState : uint8_t { Matched = 0, OtherType = 1, NotPublished = 2, PickUnknown = 3 };
	enum class ShadowLossReason : uint8_t { Buffer = 1, FileLimit = 2, Other = 4 };
	enum class ShadowEnd : uint8_t { OneSideLeft = 1, Stalemate = 2, Mercy = 3, Other = 4 };

	constexpr uint8_t ShadowNone = 255;
	constexpr uint16_t ShadowOwnedUnknown = 65535;
	constexpr uint16_t ShadowAlwaysKept = 65535;
	constexpr int ShadowHouses = 32;
	constexpr size_t ShadowMaxCandidates = 96;
	// Of more than ShadowMaxCandidates, the best that are always kept.
	constexpr size_t ShadowBestKept = 64;
	constexpr size_t ShadowMaxFile = 8 * 1024 * 1024;
	// Room that is always left for the last chunks.
	constexpr size_t ShadowFileReserve = 64 * 1024;
	constexpr size_t ShadowMaxBuffer = 512 * 1024;
	constexpr size_t ShadowBlockSize = 256 * 1024;
	constexpr int ShadowBlockFrames = 1800;

#pragma pack(push, 1)
	struct ShadowChunkHeader
	{
		char Kind[4];
		uint32_t Length;
		uint32_t Sequence;
		uint32_t Crc;
	};

	struct ShadowHeadRecord
	{
		char Magic[8];
		uint16_t Version;
		uint16_t HeadSize;
		uint16_t PickSize;
		uint16_t CandidateSize;
		uint16_t ProposalSize;
		uint16_t StepSize;
		uint16_t StartSize;
		uint16_t LossSize;
		uint16_t TailSize;
		uint16_t Inputs;
		uint32_t Rules;
		char Token[32];
		char Commit[48];
		uint8_t Dirty;
		uint8_t ParallelQueues;
		uint8_t Policies;
		uint8_t HouseCount;
		uint32_t Slot;
		uint32_t MatchSerial;
		uint32_t Frame;
		uint64_t RulesSignature;
		uint64_t BaseSignature;
		uint64_t TypeHash;
		uint64_t BaseHash[2];
		uint32_t BaseSize[2];
		uint8_t BaseSource[2];
		uint8_t Zero1[2];
		uint32_t Seed;
		uint64_t PolicyHash[2];
		uint8_t HousePolicy[ShadowHouses];
		uint8_t Zero2[24];
	};

	struct ShadowTypeHeader
	{
		uint16_t Version;
		uint16_t Zero1;
		uint32_t Counts[4];
		uint16_t TypeSize;
		uint16_t WeaponSize;
		uint16_t WarheadSize;
		uint16_t Zero2;
		uint32_t Weapons;
		uint32_t Warheads;
	};

	// Fields of the rules, as they are. Indices are -1 with none.
	struct ShadowTypeRecord
	{
		char ID[24];
		int32_t Cost;
		int32_t Strength;
		int32_t TechLevel;
		int32_t Speed;
		int32_t Sight;
		int32_t Armor;
		int32_t SensorsSight;
		int32_t MovementZone;
		int32_t SpeedType;
		int32_t Passengers;
		// Hundredths.
		int32_t Size;
		int32_t SizeLimit;
		int32_t Storage;
		int32_t WeaponCount;
		int32_t BuildCat;
		int32_t Factory;
		int32_t PowerBonus;
		int32_t PowerDrain;
		int32_t NumberOfDocks;
		int32_t ProduceCashAmount;
		int32_t SuperWeapon;
		uint32_t Flags;
		// The first two weapons, and the first two elite ones.
		int16_t Weapon[4];
		int16_t DeploysInto;
		int16_t UndeploysInto;
		int16_t FreeUnit;
		int16_t Zero;
	};

	struct ShadowWeaponRecord
	{
		char ID[24];
		int32_t Damage;
		int32_t AmbientDamage;
		int32_t Burst;
		int32_t Rof;
		// Leptons.
		int32_t Range;
		int32_t MinimumRange;
		int32_t Speed;
		int32_t ProjectileRot;
		uint32_t Flags;
		int16_t Warhead;
		int16_t Zero;
	};

	struct ShadowWarheadRecord
	{
		char ID[24];
		float Verses[11];
		float CellSpread;
		float PercentAtMax;
		uint32_t Flags;
	};

	struct ShadowStartsHeader
	{
		uint32_t Picks;
		uint32_t Starts;
		uint32_t FirstFrame;
		uint32_t LastFrame;
	};

	struct ShadowPickRecord
	{
		uint32_t Size;
		uint32_t Id;
		uint32_t Frame;
		uint8_t House;
		uint8_t Queue;
		uint8_t Expert;
		uint8_t Archetype;
		uint8_t Policy;
		uint8_t Rule;
		uint8_t RuleBefore;
		uint8_t Difficulty;
		int32_t Money;
		uint32_t Conditions;
		uint32_t Zero1;
		int16_t Country;
		int16_t ScoredType;
		int16_t FinalType;
		uint16_t Seen;
		uint16_t Candidates;
		uint16_t Proposals;
		uint16_t Steps;
		uint16_t Zero2;
		int8_t Inputs[NeuralAI::InputVectorSize];
	};

	struct ShadowCandidateRecord
	{
		int16_t TypeIndex;
		int8_t Slot;
		uint8_t Flags;
		int32_t Total;
		int16_t Learned;
		uint16_t Owned;
		uint16_t Chance;
		uint16_t Zero;
	};

	struct ShadowProposalRecord
	{
		uint8_t Rule;
		uint8_t State;
		int16_t TypeIndex;
		uint8_t Active;
		uint8_t Zero[3];
	};

	struct ShadowStepRecord
	{
		uint8_t Rule;
		uint8_t Zero;
		int16_t TypeIndex;
	};

	struct ShadowStartRecord
	{
		uint32_t Number;
		uint32_t Frame;
		uint32_t Object;
		uint32_t Pick;
		int16_t StartedType;
		int16_t PublishedType;
		uint32_t PublishedFrame;
		uint8_t House;
		uint8_t Queue;
		uint8_t State;
		uint8_t BaseDefense;
		uint16_t Repeat;
		uint16_t Zero;
	};

	struct ShadowLossRecord
	{
		uint8_t House;
		uint8_t Queue;
		uint8_t Reason;
		uint8_t Zero;
		uint32_t FirstFrame;
		uint32_t LastFrame;
		uint32_t Starts;
	};

	struct ShadowTailRecord
	{
		uint32_t Frame;
		uint8_t End;
		uint8_t NothingLost;
		uint8_t Zero1[2];
		uint32_t Starts;
		uint32_t Picks;
		uint32_t StartsByState[4];
		uint32_t StartsByQueue[ShadowQueues];
		uint32_t Passes[ShadowQueues];
		uint32_t PassesNone[ShadowQueues];
		uint32_t Produced[ShadowQueues];
		uint32_t StartsLost;
		uint32_t ChunksBefore;
		uint64_t BytesBefore;
		uint32_t MostSeen;
		uint32_t PicksOverLimit;
		// Version 2 only: the DRAW and HSNP entries, the stored picks of step-4 state 4, and the FATE entries. Zero in
		// version 1.
		uint32_t DrawEntries;
		uint32_t SnapshotEntries;
		uint32_t PicksSubstituted;
		uint32_t FateEntries;
		uint8_t Zero2[8];
	};

	// What step 4 did in the pass of a pick. Version 2 writes it right after the fixed part of the pick.
	struct ShadowStep4Block
	{
		// 0 queue off for the house, 1 no usable answer, 2 not eligible, 3 eligible in the rules' window, 4 eligible in
		// the network's window, with the network's pick put in.
		uint8_t State { 0 };
		// The answer given at the fix of this pass: 0 not asked, 1 a pick, 2 not sure, 3 the scored pick.
		uint8_t Answer { 0 };
		// Why the pass was not eligible (state 2).
		uint8_t Reason { 0 };
		uint8_t Share { 0 };
		uint32_t Window { 0 };
		int16_t ConsideredType { -1 };
		int16_t AnsweredType { -1 };
		int32_t ConsideredConfidence { 0 };
		int32_t AnsweredConfidence { 0 };
		// Total of the assigned option minus total of the other one (states 3 and 4).
		int32_t Margin { 0 };
		uint32_t ConsideredPick { 0 };
		uint16_t Draw { 0 };
		uint16_t Zero { 0 };
	};
#pragma pack(pop)

	static_assert(sizeof(ShadowChunkHeader) == 16 && sizeof(ShadowHeadRecord) == 256 && sizeof(ShadowTypeHeader) == 36);
	static_assert(sizeof(ShadowTypeRecord) == 128 && sizeof(ShadowWeaponRecord) == 64 && sizeof(ShadowWarheadRecord) == 80);
	static_assert(sizeof(ShadowStartsHeader) == 16 && sizeof(ShadowPickRecord) == 304 && sizeof(ShadowCandidateRecord) == 16);
	static_assert(sizeof(ShadowProposalRecord) == 8 && sizeof(ShadowStepRecord) == 4 && sizeof(ShadowStartRecord) == 32);
	static_assert(sizeof(ShadowLossRecord) == 16 && sizeof(ShadowTailRecord) == 160 && sizeof(ShadowStep4Block) == 32);
	static_assert(offsetof(ShadowHeadRecord, Token) == 32 && offsetof(ShadowHeadRecord, RulesSignature) == 128
		&& offsetof(ShadowHeadRecord, HousePolicy) == 200 && offsetof(ShadowPickRecord, Inputs) == 48
		&& offsetof(ShadowTailRecord, StartsLost) == 112 && offsetof(ShadowTailRecord, DrawEntries) == 136 && offsetof(ShadowTailRecord, FateEntries) == 148
		&& offsetof(ShadowStep4Block, Margin) == 20 && ShadowRulesVersion1 == 27 && ShadowRuleCount == 28);

	// What one policy of the match reads: a base and a policy, as they were loaded.
	struct ShadowSide
	{
		const void* pBase { nullptr };
		size_t BaseSize { 0 };
		// 1 shared memory, 2 file.
		uint8_t BaseSource { 0 };
		const void* pPolicy { nullptr };
		size_t PolicySize { 0 };
	};

	// What a rule did in the pass, for one queue.
	struct ShadowRuleWork
	{
		int Type { -1 };
		ShadowActive Active { ShadowActive::NotKnown };
		bool Vetoed { false };
		bool KeptBack { false };
		bool NoData { false };
	};

	// What the pass has noted for one queue.
	struct ShadowWork
	{
		std::vector<ShadowCandidateRecord> Candidates;
		std::vector<ShadowStepRecord> Steps;
		std::array<ShadowRuleWork, ShadowRuleCount> Rules {};
		uint32_t Conditions { 0 };
		ShadowStep4Block Step4 {};

		void Clear()
		{
			this->Candidates.clear();
			this->Steps.clear();
			this->Rules.fill(ShadowRuleWork {});
			this->Conditions = 0;
			this->Step4 = ShadowStep4Block {};
		}
	};

	// A pick that is fixed. It is written with the first stored start that uses it.
	struct ShadowPick
	{
		ShadowPickRecord Record {};
		ShadowStep4Block Step4 {};
		std::vector<ShadowCandidateRecord> Candidates;
		std::vector<ShadowProposalRecord> Proposals;
		std::vector<ShadowStepRecord> Steps;
		int Starts { 0 };
		bool Written { false };
	};

	struct ShadowQueueState
	{
		// The pick of the last pass. None if it decided «none» or it is not known.
		std::shared_ptr<ShadowPick> Current;
		// What the factories can read. It has no pick if it is not known.
		std::shared_ptr<ShadowPick> Published;
		int PublishedType { -1 };
		int PublishedFrame { 0 };
		// The final type and frame of the last stored picks of the queue, oldest first: E(P) of spec 24 §18.1, which
		// step 4 reads at the fix of the next pick (§18.6). Only ScanShadowStarts adds to it, where it marks a pick
		// written, so the list holds exactly the picks of the file, each once and in PickId order.
		std::array<Step4Core::RecentPick, Step4Core::RecentPicks> Recent {};
		int RecentCount { 0 };
	};

	struct ShadowHouse
	{
		bool On { false };
		uint8_t Policy { ShadowNone };
		std::array<ShadowQueueState, ShadowQueues> Queues {};
	};

	struct ShadowLoss
	{
		int FirstFrame { 0 };
		int LastFrame { 0 };
		uint32_t Starts { 0 };
	};

	struct ShadowRecorder
	{
		ShadowHeadRecord Head {};
		std::array<ShadowHouse, ShadowHouses> Houses {};
		std::unordered_set<DWORD> SeenObjects;
		std::map<std::tuple<int, int, int>, ShadowLoss> Losses;

		HANDLE File { INVALID_HANDLE_VALUE };
		uint32_t Chunks { 0 };
		size_t Bytes { 0 };

		std::vector<uint8_t> PendingPicks;
		std::vector<uint8_t> PendingStarts;
		uint32_t PendingPickCount { 0 };
		uint32_t PendingStartCount { 0 };
		uint32_t PendingFirstFrame { 0 };
		uint32_t PendingLastFrame { 0 };
		int LastBlockFrame { 0 };

		uint32_t LastPickId { 0 };
		ShadowTailRecord Totals {};
		double WriteMs { 0.0 };
		double MostWriteMs { 0.0 };

		// The pass in progress.
		bool PassOpen { false };
		int PassHouse { -1 };
		int PassDifficulty { 0 };
		int PassMoney { 0 };
		std::array<int8_t, NeuralAI::InputVectorSize> PassInputs {};
		std::array<ShadowWork, ShadowQueues> Work {};
		// Queue and type of what the house's factories held when the pass began.
		std::vector<std::pair<int, int>> PassProductions;
	};

	// Kept apart from the rest: a match with no record only reads these.
	bool ShadowRecording = false;
	bool ShadowPassOn = false;
	std::unique_ptr<ShadowRecorder> Shadow;

	// Step 4 of the shadow program (NeuralAI.Step4.inl). It only acts in a match whose record has version 2.
	void BeginStep4Pass(const HouseClass* pHouse);
	void FixStep4Pick(const HouseClass* pHouse, int queue, ShadowPick& pick);
	void NoteStep4Start(const HouseClass* pHouse, int queue, const ShadowPick& pick, DWORD object);
	void BuildStep4Settings(std::vector<uint8_t>& payload);
	bool WriteStep4End(ShadowTailRecord& totals);
	size_t Step4EndBytes(size_t moreFates = 0);
	void NoteStep4Fate(const ShadowStartRecord& start);

	constexpr std::array<uint32_t, 256> ShadowCrcTable = []()
	{
		std::array<uint32_t, 256> table {};

		for (uint32_t index = 0; index < 256; ++index)
		{
			uint32_t value = index;

			for (int bit = 0; bit < 8; ++bit)
				value = (value & 1u) ? ((value >> 1) ^ 0xEDB88320u) : (value >> 1);

			table[index] = value;
		}

		return table;
	}();

	uint32_t ShadowCrc(const void* pData, size_t size, uint32_t crc)
	{
		auto const pBytes = static_cast<const uint8_t*>(pData);

		for (size_t index = 0; index < size; ++index)
			crc = (crc >> 8) ^ ShadowCrcTable[(crc ^ pBytes[index]) & 0xFFu];

		return crc;
	}

	template <typename T> void AppendShadow(std::vector<uint8_t>& out, const T& value)
	{
		auto const pBytes = reinterpret_cast<const uint8_t*>(&value);
		out.insert(out.end(), pBytes, pBytes + sizeof(T));
	}

	template <typename T> void AppendShadowAll(std::vector<uint8_t>& out, const std::vector<T>& values)
	{
		auto const pBytes = reinterpret_cast<const uint8_t*>(values.data());
		out.insert(out.end(), pBytes, pBytes + values.size() * sizeof(T));
	}

	// Stops the record of this match. The file has no TAIL, so nobody can take it as complete.
	void StopShadowRecord(const char* pReason)
	{
		Debug::Log("[NeuralAI] Shadow record stopped, frame %d: %s.\n", Unsorted::CurrentFrame, pReason);
		ShadowRecording = false;
		ShadowPassOn = false;

		if (Shadow && Shadow->File != INVALID_HANDLE_VALUE)
			CloseHandle(Shadow->File);

		Shadow.reset();
	}

	// Writes a whole chunk in one call. False if it could not (the record is stopped then).
	bool WriteShadowChunk(const char* pKind, const std::vector<uint8_t>& payload)
	{
		ShadowChunkHeader header {};
		std::memcpy(header.Kind, pKind, sizeof(header.Kind));
		header.Length = static_cast<uint32_t>(payload.size());
		header.Sequence = Shadow->Chunks;
		header.Crc = ShadowCrc(payload.data(), payload.size(),
			ShadowCrc(&header, offsetof(ShadowChunkHeader, Crc), 0xFFFFFFFFu)) ^ 0xFFFFFFFFu;

		std::vector<uint8_t> chunk;
		chunk.reserve(sizeof(header) + payload.size());
		AppendShadow(chunk, header);
		AppendShadowAll(chunk, payload);

		LARGE_INTEGER frequency {};
		LARGE_INTEGER before {};
		LARGE_INTEGER after {};
		QueryPerformanceFrequency(&frequency);
		QueryPerformanceCounter(&before);
		DWORD written = 0;
		const bool ok = WriteFile(Shadow->File, chunk.data(), static_cast<DWORD>(chunk.size()), &written, nullptr)
			&& written == chunk.size();
		QueryPerformanceCounter(&after);

		if (!ok)
		{
			StopShadowRecord("a block could not be written");
			return false;
		}

		const double ms = 1000.0 * static_cast<double>(after.QuadPart - before.QuadPart) / static_cast<double>(frequency.QuadPart);
		Shadow->WriteMs += ms;
		Shadow->MostWriteMs = std::max(Shadow->MostWriteMs, ms);
		Shadow->Chunks++;
		Shadow->Bytes += chunk.size();
		return true;
	}

	// The fields of every type, weapon and warhead of the match. Nothing in it depends on the houses.
	std::vector<uint8_t> BuildShadowTypeTable()
	{
		auto const copyId = [](char (&target)[24], const char* pId)
		{
			std::memcpy(target, pId, strnlen(pId, sizeof(target)));
		};

		std::unordered_map<const WeaponTypeClass*, int16_t> weapons;
		std::unordered_map<const WarheadTypeClass*, int16_t> warheads;

		for (int index = 0; index < WeaponTypeClass::Array.Count; ++index)
			weapons.emplace(WeaponTypeClass::Array.GetItem(index), static_cast<int16_t>(index));

		for (int index = 0; index < WarheadTypeClass::Array.Count; ++index)
			warheads.emplace(WarheadTypeClass::Array.GetItem(index), static_cast<int16_t>(index));

		auto const weaponIndex = [&weapons](const WeaponTypeClass* pWeapon)
		{
			auto const it = weapons.find(pWeapon);
			return pWeapon && it != weapons.end() ? it->second : static_cast<int16_t>(-1);
		};

		auto const common = [&](const TechnoTypeClass* pType)
		{
			ShadowTypeRecord record {};
			copyId(record.ID, pType->ID);
			record.Cost = pType->Cost;
			record.Strength = pType->Strength;
			record.TechLevel = pType->TechLevel;
			record.Speed = pType->Speed;
			record.Sight = pType->Sight;
			record.Armor = static_cast<int32_t>(pType->Armor);
			record.SensorsSight = pType->SensorsSight;
			record.MovementZone = static_cast<int32_t>(pType->MovementZone);
			record.SpeedType = static_cast<int32_t>(pType->SpeedType);
			record.Passengers = pType->Passengers;
			record.Size = static_cast<int32_t>(pType->Size * 100.0);
			record.SizeLimit = static_cast<int32_t>(pType->SizeLimit * 100.0);
			record.Storage = pType->Storage;
			record.WeaponCount = pType->WeaponCount;
			record.BuildCat = -1;
			record.Factory = -1;
			record.SuperWeapon = -1;
			record.Flags = (pType->Naval ? 1u << 0 : 0u)
				| (pType->ResourceGatherer ? 1u << 1 : 0u)
				| (pType->ResourceDestination ? 1u << 2 : 0u)
				| (pType->Crusher ? 1u << 3 : 0u)
				| (pType->OmniCrusher ? 1u << 4 : 0u)
				| (pType->Sensors ? 1u << 5 : 0u)
				| (pType->Cloakable ? 1u << 6 : 0u)
				| (pType->Underwater ? 1u << 7 : 0u)
				| (pType->ConsideredAircraft ? 1u << 8 : 0u)
				| (pType->Organic ? 1u << 9 : 0u)
				| (pType->OpenTopped ? 1u << 10 : 0u)
				| (pType->DeployFire ? 1u << 11 : 0u);

			for (int index = 0; index < 2; ++index)
			{
				record.Weapon[index] = weaponIndex(pType->Weapon[index].WeaponType);
				record.Weapon[index + 2] = weaponIndex(pType->EliteWeapon[index].WeaponType);
			}

			record.DeploysInto = static_cast<int16_t>(pType->DeploysInto ? pType->DeploysInto->ArrayIndex : -1);
			record.UndeploysInto = static_cast<int16_t>(pType->UndeploysInto ? pType->UndeploysInto->ArrayIndex : -1);
			record.FreeUnit = -1;
			return record;
		};

		ShadowTypeHeader header {};
		header.Version = 1;
		header.Counts[0] = BuildingTypeClass::Array.Count;
		header.Counts[1] = InfantryTypeClass::Array.Count;
		header.Counts[2] = UnitTypeClass::Array.Count;
		header.Counts[3] = AircraftTypeClass::Array.Count;
		header.TypeSize = sizeof(ShadowTypeRecord);
		header.WeaponSize = sizeof(ShadowWeaponRecord);
		header.WarheadSize = sizeof(ShadowWarheadRecord);
		header.Weapons = WeaponTypeClass::Array.Count;
		header.Warheads = WarheadTypeClass::Array.Count;

		std::vector<uint8_t> table;
		AppendShadow(table, header);

		for (auto const pType : BuildingTypeClass::Array)
		{
			auto record = common(pType);
			record.BuildCat = static_cast<int32_t>(pType->BuildCat);
			record.Factory = static_cast<int32_t>(pType->Factory);
			record.PowerBonus = pType->PowerBonus;
			record.PowerDrain = pType->PowerDrain;
			record.NumberOfDocks = pType->NumberOfDocks;
			record.ProduceCashAmount = pType->ProduceCashAmount;
			record.SuperWeapon = pType->SuperWeapon;
			record.FreeUnit = static_cast<int16_t>(pType->FreeUnit ? pType->FreeUnit->ArrayIndex : -1);
			record.Flags |= (pType->Powered ? 1u << 18 : 0u)
				| (pType->Refinery ? 1u << 19 : 0u)
				| (pType->Radar ? 1u << 20 : 0u)
				| (pType->Helipad ? 1u << 21 : 0u)
				| (pType->UnitRepair ? 1u << 22 : 0u)
				| (pType->ConstructionYard ? 1u << 23 : 0u)
				| (pType->IsBaseDefense ? 1u << 24 : 0u)
				| (pType->Capturable ? 1u << 25 : 0u)
				| (pType->CanBeOccupied ? 1u << 26 : 0u)
				| (IsAIOnlyBuilding(pType) ? 1u << 27 : 0u)
				| (IsKeptFromAI(pType) ? 1u << 28 : 0u);
			AppendShadow(table, record);
		}

		for (auto const pType : InfantryTypeClass::Array)
		{
			auto record = common(pType);
			record.Flags |= (pType->Engineer ? 1u << 13 : 0u)
				| (pType->Infiltrate ? 1u << 14 : 0u)
				| (pType->Assaulter ? 1u << 15 : 0u)
				| (pType->Occupier ? 1u << 16 : 0u)
				| (pType->C4 ? 1u << 17 : 0u);
			AppendShadow(table, record);
		}

		for (auto const pType : UnitTypeClass::Array)
		{
			auto record = common(pType);
			record.Flags |= pType->Harvester ? 1u << 12 : 0u;
			AppendShadow(table, record);
		}

		for (auto const pType : AircraftTypeClass::Array)
			AppendShadow(table, common(pType));

		for (auto const pWeapon : WeaponTypeClass::Array)
		{
			ShadowWeaponRecord record {};
			copyId(record.ID, pWeapon->ID);
			record.Damage = pWeapon->Damage;
			record.AmbientDamage = pWeapon->AmbientDamage;
			record.Burst = pWeapon->Burst;
			record.Rof = pWeapon->ROF;
			record.Range = pWeapon->Range;
			record.MinimumRange = pWeapon->MinimumRange;
			record.Speed = pWeapon->Speed;
			auto const it = warheads.find(pWeapon->Warhead);
			record.Warhead = pWeapon->Warhead && it != warheads.end() ? it->second : static_cast<int16_t>(-1);

			if (auto const pProjectile = pWeapon->Projectile)
			{
				record.ProjectileRot = pProjectile->ROT;
				record.Flags = (pProjectile->AA ? 1u << 0 : 0u)
					| (pProjectile->AG ? 1u << 1 : 0u)
					| (pProjectile->Inviso ? 1u << 2 : 0u);
			}

			AppendShadow(table, record);
		}

		for (auto const pWarhead : WarheadTypeClass::Array)
		{
			ShadowWarheadRecord record {};
			copyId(record.ID, pWarhead->ID);

			for (size_t index = 0; index < std::size(record.Verses); ++index)
				record.Verses[index] = static_cast<float>(pWarhead->Verses[index]);

			record.CellSpread = pWarhead->CellSpread;
			record.PercentAtMax = pWarhead->PercentAtMax;
			record.Flags = (pWarhead->Wall ? 1u << 0 : 0u)
				| (pWarhead->AffectsAllies ? 1u << 1 : 0u)
				| (pWarhead->EMEffect ? 1u << 2 : 0u)
				| (pWarhead->MindControl ? 1u << 3 : 0u);
			AppendShadow(table, record);
		}

		return table;
	}

	// Makes the file, with HEAD and TYPE. It stays open until the end of the match, and others can only read it:
	// so the trainer can tell that the game may still write to it.
	bool OpenShadowFile()
	{
		char path[MAX_PATH];
		std::snprintf(path, sizeof(path), "debug\\shadow_%.32s.bin", Shadow->Head.Token);
		Shadow->File = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);

		if (Shadow->File == INVALID_HANDLE_VALUE)
		{
			StopShadowRecord("its file could not be made");
			return false;
		}

		auto const types = BuildShadowTypeTable();
		Shadow->Head.Frame = static_cast<uint32_t>(Unsorted::CurrentFrame);
		Shadow->Head.TypeHash = HashBytesFNV1a(types.data(), types.size());
		std::vector<uint8_t> head;
		AppendShadow(head, Shadow->Head);

		if (!WriteShadowChunk("HEAD", head) || !WriteShadowChunk("TYPE", types))
			return false;

		if (Shadow->Head.Version < 2)
			return true;

		std::vector<uint8_t> settings;
		BuildStep4Settings(settings);
		return WriteShadowChunk("STP4", settings);
	}

	// Writes the starts that wait. False if the record has been stopped.
	bool FlushShadowRecord()
	{
		Shadow->LastBlockFrame = Unsorted::CurrentFrame;

		if (Shadow->PendingStartCount == 0)
			return true;

		if (Shadow->File == INVALID_HANDLE_VALUE && !OpenShadowFile())
			return false;

		std::vector<uint8_t> payload;
		payload.reserve(sizeof(ShadowStartsHeader) + Shadow->PendingPicks.size() + Shadow->PendingStarts.size());
		AppendShadow(payload, ShadowStartsHeader { Shadow->PendingPickCount, Shadow->PendingStartCount,
			Shadow->PendingFirstFrame, Shadow->PendingLastFrame });
		AppendShadowAll(payload, Shadow->PendingPicks);
		AppendShadowAll(payload, Shadow->PendingStarts);

		if (!WriteShadowChunk("STRT", payload))
			return false;

		Shadow->PendingPicks.clear();
		Shadow->PendingStarts.clear();
		Shadow->PendingPickCount = 0;
		Shadow->PendingStartCount = 0;
		return true;
	}

	// Outside the AI ticks, every 60 frames: the first block as soon as there is one, then by size or age.
	void FlushShadowRecordIfDue()
	{
		if (!ShadowRecording)
			return;

		const bool first = Shadow->File == INVALID_HANDLE_VALUE;
		const bool large = Shadow->PendingPicks.size() + Shadow->PendingStarts.size() >= ShadowBlockSize;

		if (first || large || Unsorted::CurrentFrame - Shadow->LastBlockFrame >= ShadowBlockFrames)
			FlushShadowRecord();
	}

	// Record queue of an object in a factory, or -1.
	int ShadowQueueOf(const TechnoClass* pObject, const TechnoTypeClass* pType)
	{
		switch (pObject->WhatAmI())
		{
		case AbstractType::Building:
			return ShadowBuildings;
		case AbstractType::Infantry:
			return ShadowInfantry;
		case AbstractType::Unit:
			return pType->Naval ? ShadowShips : ShadowVehicles;
		case AbstractType::Aircraft:
			return ShadowAircraft;
		default:
			return -1;
		}
	}

	// The house's record, if it has one.
	ShadowHouse* GetShadowHouse(const HouseClass* pHouse)
	{
		if (!ShadowRecording || !pHouse || pHouse->ArrayIndex < 0 || pHouse->ArrayIndex >= ShadowHouses)
			return nullptr;

		auto& house = Shadow->Houses[pHouse->ArrayIndex];
		return house.On ? &house : nullptr;
	}

	void NoteShadowLoss(int house, int queue, ShadowLossReason reason)
	{
		const int frame = Unsorted::CurrentFrame;
		auto& loss = Shadow->Losses[{ house, queue, static_cast<int>(reason) }];

		if (loss.Starts == 0)
			loss.FirstFrame = frame;

		loss.LastFrame = frame;
		loss.Starts++;
		Shadow->Totals.StartsLost++;
	}

	// FNV-1a hardly changes its high bits for the last bytes that it reads. Without this mix, neighbouring types would
	// come out together, and their chances would not be the ones written.
	uint64_t MixShadowHash(uint64_t hash)
	{
		hash ^= hash >> 33;
		hash *= 0xFF51AFD7ED558CCDull;
		hash ^= hash >> 33;
		hash *= 0xC4CEB9FE1A85EC53ull;
		return hash ^ (hash >> 33);
	}

	// Over the limit, keeps the best candidates, the types of the pick and of its proposals, and a sample of the
	// rest by a hash, with the chance that each one had. The order of the loop does not change.
	std::vector<ShadowCandidateRecord> LimitShadowCandidates(const ShadowPick& pick)
	{
		auto const& all = pick.Candidates;

		if (all.size() <= ShadowMaxCandidates)
			return all;

		std::vector<size_t> order(all.size());

		for (size_t index = 0; index < order.size(); ++index)
			order[index] = index;

		std::stable_sort(order.begin(), order.end(), [&all](size_t a, size_t b) { return all[a].Total > all[b].Total; });
		std::vector<bool> kept(all.size(), false);
		size_t keptCount = 0;

		auto const keep = [&kept, &keptCount](size_t index)
		{
			if (!kept[index])
			{
				kept[index] = true;
				++keptCount;
			}
		};

		for (size_t index = 0; index < ShadowBestKept; ++index)
			keep(order[index]);

		for (size_t index = 0; index < all.size(); ++index)
		{
			const int type = all[index].TypeIndex;

			if (type == pick.Record.FinalType || type == pick.Record.ScoredType
				|| std::any_of(pick.Proposals.begin(), pick.Proposals.end(), [type](const ShadowProposalRecord& p) { return p.TypeIndex == type; }))
			{
				keep(index);
			}
		}

		std::vector<std::pair<uint64_t, size_t>> rest;
		const uint32_t id = pick.Record.Id;
		const uint64_t idHash = HashValueFNV1a(id, FnvOffsetBasis);

		for (size_t index = 0; index < all.size(); ++index)
		{
			const int16_t type = all[index].TypeIndex;

			if (!kept[index])
				rest.emplace_back(MixShadowHash(HashValueFNV1a(type, idHash)), index);
		}

		std::sort(rest.begin(), rest.end());
		const size_t room = ShadowMaxCandidates - keptCount;
		const size_t chance = std::clamp<size_t>(ShadowAlwaysKept * room / rest.size(), 1, ShadowAlwaysKept - 1);
		std::vector<bool> sampled(all.size(), false);

		for (size_t index = 0; index < room; ++index)
			sampled[rest[index].second] = true;

		std::vector<ShadowCandidateRecord> limited;

		for (size_t index = 0; index < all.size(); ++index)
		{
			if (!kept[index] && !sampled[index])
				continue;

			limited.push_back(all[index]);

			if (sampled[index])
			{
				limited.back().Flags |= ShadowSampled;
				limited.back().Chance = static_cast<uint16_t>(chance);
			}
		}

		return limited;
	}

	// A pick of the queue is stored: it joins the queue's recent picks, and past five the oldest leaves.
	void AddShadowRecentPick(ShadowQueueState& state, const ShadowPickRecord& record)
	{
		if (state.RecentCount == Step4Core::RecentPicks)
		{
			std::move(state.Recent.begin() + 1, state.Recent.end(), state.Recent.begin());
			--state.RecentCount;
		}

		state.Recent[static_cast<size_t>(state.RecentCount++)] = { record.FinalType, record.Frame };
	}

	// Looks for productions that began since the last look, before anything new is published. Each one belongs to
	// the pick that its queue had published.
	void ScanShadowStarts(const HouseClass* pHouse)
	{
		auto const pState = GetShadowHouse(pHouse);

		if (!pState)
			return;

		for (auto const pFactory : FactoryClass::Array)
		{
			if (!pFactory || pFactory->Owner != pHouse || !pFactory->Object)
				continue;

			auto const pObject = pFactory->Object;
			auto const pType = pObject->GetTechnoType();

			if (!pType || !Shadow->SeenObjects.insert(pObject->UniqueID).second)
				continue;

			const int queue = ShadowQueueOf(pObject, pType);

			if (queue < 0 || pObject->UniqueID == 0)
			{
				NoteShadowLoss(pHouse->ArrayIndex, queue < 0 ? ShadowNone : queue, ShadowLossReason::Other);
				continue;
			}

			auto& published = pState->Queues[queue];
			const int started = pType->GetArrayIndex();
			const int frame = Unsorted::CurrentFrame;
			auto const pBuilding = abstract_cast<BuildingTypeClass*>(pType);

			ShadowStartRecord start {};
			start.Frame = static_cast<uint32_t>(frame);
			start.Object = pObject->UniqueID;
			start.StartedType = static_cast<int16_t>(started);
			start.PublishedType = static_cast<int16_t>(published.PublishedType);
			start.PublishedFrame = static_cast<uint32_t>(published.PublishedFrame);
			start.House = static_cast<uint8_t>(pHouse->ArrayIndex);
			start.Queue = static_cast<uint8_t>(queue);
			start.BaseDefense = pBuilding && pBuilding->BuildCat == BuildCat::Combat ? 1 : 0;

			std::shared_ptr<ShadowPick> pPick;
			ShadowStartState state = ShadowStartState::Matched;

			if (published.PublishedType < 0)
				state = ShadowStartState::NotPublished;
			else if (published.PublishedType != started)
				state = ShadowStartState::OtherType;
			else if (!published.Published)
				state = ShadowStartState::PickUnknown;
			else
				pPick = published.Published;

			start.State = static_cast<uint8_t>(state);

			std::vector<uint8_t> pickBytes;
			std::vector<ShadowCandidateRecord> candidates;

			if (pPick)
			{
				start.Pick = pPick->Record.Id;
				start.Repeat = static_cast<uint16_t>(std::min(pPick->Starts++, 65535));
				NoteStep4Start(pHouse, queue, *pPick, pObject->UniqueID);

				if (!pPick->Written)
				{
					const bool step4Block = Shadow->Head.Version >= 2;
					candidates = LimitShadowCandidates(*pPick);
					auto record = pPick->Record;
					record.Candidates = static_cast<uint16_t>(candidates.size());
					record.Size = static_cast<uint32_t>(sizeof(record) + (step4Block ? sizeof(ShadowStep4Block) : 0)
						+ candidates.size() * sizeof(ShadowCandidateRecord) + pPick->Proposals.size() * sizeof(ShadowProposalRecord)
						+ pPick->Steps.size() * sizeof(ShadowStepRecord));
					AppendShadow(pickBytes, record);

					if (step4Block)
						AppendShadow(pickBytes, pPick->Step4);

					AppendShadowAll(pickBytes, candidates);
					AppendShadowAll(pickBytes, pPick->Proposals);
					AppendShadowAll(pickBytes, pPick->Steps);
				}
			}

			const size_t pending = Shadow->PendingPicks.size() + Shadow->PendingStarts.size() + pickBytes.size() + sizeof(start);

			if (pending > ShadowMaxBuffer || Shadow->Bytes + pending + ShadowFileReserve + Step4EndBytes(pPick ? 1 : 0) > ShadowMaxFile)
			{
				NoteShadowLoss(pHouse->ArrayIndex, queue,
					pending > ShadowMaxBuffer ? ShadowLossReason::Buffer : ShadowLossReason::FileLimit);
				continue;
			}

			auto& totals = Shadow->Totals;

			if (!pickBytes.empty())
			{
				pPick->Written = true;
				AddShadowRecentPick(published, pPick->Record);
				AppendShadowAll(Shadow->PendingPicks, pickBytes);
				Shadow->PendingPickCount++;
				totals.Picks++;
				totals.MostSeen = std::max<uint32_t>(totals.MostSeen, pPick->Record.Seen);

				if (pPick->Step4.State == 4)
					totals.PicksSubstituted++;

				if (pPick->Record.Seen > candidates.size())
					totals.PicksOverLimit++;
			}

			start.Number = ++totals.Starts;
			totals.StartsByState[start.State]++;
			totals.StartsByQueue[queue]++;
			AppendShadow(Shadow->PendingStarts, start);

			// A matched start that is written: step 4 follows what its object achieves (FATE, spec 26 §15.3).
			if (pPick)
				NoteStep4Fate(start);

			if (Shadow->PendingStartCount++ == 0)
				Shadow->PendingFirstFrame = start.Frame;

			Shadow->PendingLastFrame = start.Frame;
		}
	}

	// A pass begins: first the starts of what was published until now, and then nothing of the last pass is known.
	void BeginShadowPass(const HouseClass* pHouse, int difficulty)
	{
		ShadowPassOn = false;
		auto const pState = GetShadowHouse(pHouse);

		if (!pState)
			return;

		if (Shadow->PassOpen)
		{
			StopShadowRecord("a pass began inside another one");
			return;
		}

		BeginStep4Pass(pHouse);
		ScanShadowStarts(pHouse);
		ShadowPassOn = true;
		Shadow->PassOpen = true;
		Shadow->PassHouse = pHouse->ArrayIndex;
		Shadow->PassDifficulty = difficulty;
		Shadow->PassMoney = 0;
		Shadow->PassInputs.fill(0);
		Shadow->PassProductions.clear();

		for (auto& work : Shadow->Work)
			work.Clear();

		for (auto& queue : pState->Queues)
			queue.Current.reset();

		for (auto const pFactory : FactoryClass::Array)
		{
			if (!pFactory || pFactory->Owner != pHouse || !pFactory->Object)
				continue;

			if (auto const pType = pFactory->Object->GetTechnoType())
				Shadow->PassProductions.emplace_back(ShadowQueueOf(pFactory->Object, pType), pType->GetArrayIndex());
		}
	}

	void EndShadowPass()
	{
		ShadowPassOn = false;

		if (Shadow)
			Shadow->PassOpen = false;
	}

	// The inputs that the network used in this pass.
	void NoteShadowInputs(const std::array<int8_t, NeuralAI::InputVectorSize>& features)
	{
		if (ShadowPassOn)
			Shadow->PassInputs = features;
	}

	void NoteShadowMoney(int money)
	{
		if (ShadowPassOn)
			Shadow->PassMoney = money;
	}

	// A valid candidate with its final total. A negative number owned is one that the pass does not work out.
	void NoteShadowCandidate(int queue, int typeIndex, int slot, bool isFree, int total, int owned, uint8_t flags = 0)
	{
		if (!ShadowPassOn)
			return;

		ShadowCandidateRecord candidate {};
		candidate.TypeIndex = static_cast<int16_t>(typeIndex);
		candidate.Slot = static_cast<int8_t>(slot);
		candidate.Flags = flags;
		candidate.Total = total;
		candidate.Owned = owned < 0 ? ShadowOwnedUnknown : static_cast<uint16_t>(std::min(owned, ShadowOwnedUnknown - 1));
		candidate.Chance = ShadowAlwaysKept;

		if (slot >= 0 && slot < NeuralAI::OutputVectorSize)
			candidate.Learned = GetMacroState(HouseClass::Array.GetItem(Shadow->PassHouse)).LearnedScores[slot];
		else
			candidate.Slot = -1;

		if (isFree)
			candidate.Flags |= ShadowFree;

		auto const& productions = Shadow->PassProductions;

		if (std::find(productions.begin(), productions.end(), std::make_pair(queue, typeIndex)) != productions.end())
			candidate.Flags |= ShadowInProduction;

		Shadow->Work[queue].Candidates.push_back(candidate);
	}

	ShadowRuleWork& GetShadowRule(int queue, ShadowRule rule)
	{
		return Shadow->Work[queue].Rules[static_cast<size_t>(rule)];
	}

	// What a rule offers, whether it is taken or not.
	void NoteShadowOffer(int queue, ShadowRule rule, int typeIndex)
	{
		if (ShadowPassOn && typeIndex >= 0)
			GetShadowRule(queue, rule).Type = typeIndex;
	}

	// The pass has worked out whether a rule was active, even if its type was already the pick.
	void NoteShadowActive(int queue, ShadowRule rule, bool active)
	{
		if (ShadowPassOn)
			GetShadowRule(queue, rule).Active = active ? ShadowActive::Yes : ShadowActive::No;
	}

	// A learned knob skipped a rule that was active.
	void NoteShadowVeto(int queue, ShadowRule rule)
	{
		if (!ShadowPassOn)
			return;

		GetShadowRule(queue, rule).Vetoed = true;
		GetShadowRule(queue, rule).Active = ShadowActive::Yes;
	}

	// What a rule is for is there, but one of its exceptions lets another pick stand. Active is about the first part only.
	void NoteShadowKeptBack(int queue, ShadowRule rule)
	{
		if (!ShadowPassOn)
			return;

		GetShadowRule(queue, rule).KeptBack = true;
		GetShadowRule(queue, rule).Active = ShadowActive::Yes;
	}

	// What a rule offers cannot be known without a search.
	void NoteShadowNoData(int queue, ShadowRule rule)
	{
		if (ShadowPassOn)
			GetShadowRule(queue, rule).NoData = true;
	}

	// The best score, or an active rule, sets the pick. If it already was that type, the rule only agrees.
	void NoteShadowStep(int queue, ShadowRule rule, int typeIndex)
	{
		if (!ShadowPassOn)
			return;

		auto& steps = Shadow->Work[queue].Steps;

		if (rule != ShadowRule::Scored)
		{
			NoteShadowOffer(queue, rule, typeIndex);
			NoteShadowActive(queue, rule, true);

			if (!steps.empty() && steps.back().TypeIndex == typeIndex)
				return;
		}

		steps.push_back({ static_cast<uint8_t>(rule), 0, static_cast<int16_t>(typeIndex) });
	}

	void NoteShadowCondition(int queue, uint32_t condition, bool isOn)
	{
		if (ShadowPassOn && isOn)
			Shadow->Work[queue].Conditions |= condition;
	}

	// The pick of a queue is final: nothing else in the pass changes it. A negative type is «none».
	void FixShadowPick(const HouseClass* pHouse, int queue, int finalType)
	{
		if (!ShadowPassOn)
			return;

		auto& totals = Shadow->Totals;
		totals.Passes[queue]++;

		if (finalType < 0)
		{
			totals.PassesNone[queue]++;
			return;
		}

		auto const& work = Shadow->Work[queue];
		auto const pExt = HouseExt::Fetch(pHouse);
		auto const& macro = GetMacroState(pHouse);
		auto const pPick = std::make_shared<ShadowPick>();
		pPick->Candidates = work.Candidates;
		pPick->Steps = work.Steps;

		// Something that the notes do not explain set this pick.
		if (pPick->Steps.empty() || pPick->Steps.back().TypeIndex != finalType)
			pPick->Steps.push_back({ static_cast<uint8_t>(ShadowRule::Unknown), 0, static_cast<int16_t>(finalType) });

		const uint8_t decider = pPick->Steps.back().Rule;
		uint8_t deciderBefore = ShadowNone;
		int typeBefore = -1;

		if (decider == static_cast<uint8_t>(ShadowRule::YardNext))
		{
			const size_t steps = pPick->Steps.size();
			deciderBefore = steps >= 2 ? pPick->Steps[steps - 2].Rule : static_cast<uint8_t>(ShadowRule::Unknown);
			typeBefore = steps >= 2 ? pPick->Steps[steps - 2].TypeIndex : -1;
		}

		for (size_t index = 1; index < static_cast<size_t>(ShadowRule::Unknown); ++index)
		{
			auto const& rule = work.Rules[index];
			const bool decides = index == decider;
			const bool decidesBefore = index == deciderBefore;
			const int type = decides ? finalType : (decidesBefore ? typeBefore : rule.Type);
			ShadowProposalState state = ShadowProposalState::Offered;

			if (type < 0 && !rule.NoData)
				continue;

			if (decides || decidesBefore)
				state = ShadowProposalState::Deciding;
			else if (type < 0)
				state = ShadowProposalState::NoData;
			else if (rule.Vetoed)
				state = ShadowProposalState::Vetoed;
			else if (rule.KeptBack)
				state = ShadowProposalState::KeptBack;

			pPick->Proposals.push_back({ static_cast<uint8_t>(index), static_cast<uint8_t>(state), static_cast<int16_t>(type),
				static_cast<uint8_t>(decides || decidesBefore ? ShadowActive::Yes : rule.Active), {} });
		}

		auto& record = pPick->Record;
		record.Id = ++Shadow->LastPickId;
		record.Frame = static_cast<uint32_t>(Unsorted::CurrentFrame);
		record.House = static_cast<uint8_t>(pHouse->ArrayIndex);
		record.Queue = static_cast<uint8_t>(queue);
		record.Expert = static_cast<uint8_t>(std::clamp(pExt->NeuralAI_ActiveExpert, 0, NeuralAI::NumSpecialists - 1));
		record.Archetype = pExt->NeuralAI_Archetype >= 0 && pExt->NeuralAI_Archetype < ShadowNone
			? static_cast<uint8_t>(pExt->NeuralAI_Archetype) : ShadowNone;
		record.Policy = Shadow->Houses[pHouse->ArrayIndex].Policy;
		record.Rule = decider;
		record.RuleBefore = deciderBefore;
		record.Difficulty = static_cast<uint8_t>(Shadow->PassDifficulty == 0 || Shadow->PassDifficulty == 1 ? Shadow->PassDifficulty : 2);
		record.Money = Shadow->PassMoney;
		record.Conditions = work.Conditions
			| (pHouse->HasLowPower() ? ShadowLowPower : 0u)
			| (macro.CounterUnderAttack ? ShadowCounterUnderAttack : 0u)
			| (macro.RefinerySaveTarget > 0 ? ShadowSavesForRefinery : 0u)
			| (macro.HarvesterSaveTarget > 0 ? ShadowSavesForHarvester : 0u)
			| (macro.ExpansionSaveTarget > 0 ? ShadowSavesForMcv : 0u);
		record.Country = static_cast<int16_t>(pHouse->Type ? pHouse->Type->ArrayIndex : -1);
		record.ScoredType = static_cast<int16_t>(
			!work.Steps.empty() && work.Steps.front().Rule == static_cast<uint8_t>(ShadowRule::Scored) ? work.Steps.front().TypeIndex : -1);
		record.FinalType = static_cast<int16_t>(finalType);
		record.Seen = static_cast<uint16_t>(std::min<size_t>(work.Candidates.size(), 65535));
		record.Proposals = static_cast<uint16_t>(pPick->Proposals.size());
		record.Steps = static_cast<uint16_t>(pPick->Steps.size());
		std::copy(Shadow->PassInputs.begin(), Shadow->PassInputs.end(), record.Inputs);
		FixStep4Pick(pHouse, queue, *pPick);
		Shadow->Houses[pHouse->ArrayIndex].Queues[queue].Current = pPick;
	}

	// A queue has just published this type: the factories can read it from now on.
	void PublishShadowPick(const HouseClass* pHouse, int queue, int typeIndex)
	{
		auto const pState = GetShadowHouse(pHouse);

		if (!pState)
			return;

		auto& state = pState->Queues[queue];
		std::shared_ptr<ShadowPick> pPick;

		if (typeIndex >= 0 && state.Current && state.Current->Record.FinalType == typeIndex)
			pPick = state.Current;

		if (typeIndex == state.PublishedType && pPick == state.Published)
			return;

		state.Published = pPick;
		state.PublishedType = std::max(typeIndex, -1);
		state.PublishedFrame = typeIndex >= 0 ? Unsorted::CurrentFrame : 0;
	}

	// An object came out of a factory.
	void NoteShadowProduced(const HouseClass* pHouse, const TechnoClass* pTechno)
	{
		if (!GetShadowHouse(pHouse) || !pTechno)
			return;

		auto const pType = pTechno->GetTechnoType();
		const int queue = pType ? ShadowQueueOf(pTechno, pType) : -1;

		if (queue >= 0)
			Shadow->Totals.Produced[queue]++;
	}

	// The token of this match, or an empty one with no record.
	std::string ReadShadowToken()
	{
		char testText[4] {};
		const bool isTest = GetEnvironmentVariableA("PHOBOS_SHADOW_TEST", testText, sizeof(testText)) == 1 && testText[0] == '1';

		if (!NeuralAI::HeadlessMode || !NeuralAI::TrainingMode || NeuralAI::TrainSlotIndex < 1
			|| NeuralAI::TrainSlotIndex > (isTest ? 63 : 59))
		{
			return {};
		}

		char text[64] {};
		const DWORD length = GetEnvironmentVariableA("PHOBOS_SHADOW_TOKEN", text, sizeof(text));

		if (length == 0)
			return {};

		const bool good = length == sizeof(ShadowHeadRecord::Token)
			&& std::all_of(text, text + length, [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });

		if (!good)
		{
			Debug::Log("[NeuralAI] Shadow record off: the token is wrong.\n");
			return {};
		}

		return text;
	}

	// The match begins. Every reason not to record it is checked here, once.
	void StartShadowRecord(const std::string& token, const std::array<ShadowSide, 2>& sides, bool opponentLoaded,
		uint64_t rulesSignature, uint64_t baseSignature)
	{
		static std::string lastToken;

		if (Shadow)
			StopShadowRecord("another match began");

		if (token.empty())
			return;

#ifdef STR_GIT_COMMIT
		const std::string commit = STR_GIT_COMMIT;
#else
		const std::string commit;
#endif
		const bool goodCommit = !commit.empty() && commit.size() < sizeof(ShadowHeadRecord::Commit)
			&& std::all_of(commit.begin(), commit.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; });
		const char* pWhyNot = nullptr;

		const bool tokenUsed = token == lastToken;
		lastToken = token;

		if (tokenUsed)
			pWhyNot = "this token was already used";
		else if (!goodCommit)
			pWhyNot = "the commit of the DLL is not known";
		else if (SessionClass::IsCampaign())
			pWhyNot = "it is a campaign";
		else if (RulesExt::Global()->AllowParallelAIQueues)
			pWhyNot = "with parallel AI queues a start cannot be tied to its pick";
		else if (HouseClass::Array.Count < 1 || HouseClass::Array.Count > ShadowHouses)
			pWhyNot = "too many houses";

		auto recorder = std::make_unique<ShadowRecorder>();
		int houses = 0;
		bool hasOpponent = false;

		for (auto const pHouse : HouseClass::Array)
		{
			if (pWhyNot || !pHouse || !NeuralAI::IsEnabledForHouse(pHouse))
				continue;

			const int policy = HouseExt::Fetch(pHouse)->NeuralAI_PolicySlot;

			if (pHouse->ArrayIndex < 0 || pHouse->ArrayIndex >= HouseClass::Array.Count || policy < 0 || policy > 1)
			{
				pWhyNot = "a house has a wrong index or policy";
				continue;
			}

			auto& house = recorder->Houses[pHouse->ArrayIndex];
			house.On = true;
			house.Policy = static_cast<uint8_t>(policy);
			hasOpponent = hasOpponent || policy == 1;
			++houses;
		}

		if (!pWhyNot && houses == 0)
			pWhyNot = "no house has the Neural AI";
		else if (!pWhyNot && hasOpponent && !opponentLoaded)
			pWhyNot = "the opponent's policy was not loaded";
		else if (!pWhyNot && (!sides[0].pBase || (hasOpponent && !sides[1].pBase)))
			pWhyNot = "the base of a side is not known";

		if (pWhyNot)
		{
			Debug::Log("[NeuralAI] Shadow record off: %s.\n", pWhyNot);
			return;
		}

		auto& head = recorder->Head;
		std::memcpy(head.Magic, "PHSHADOW", sizeof(head.Magic));
		head.Version = 1;
		head.HeadSize = sizeof(ShadowHeadRecord);
		head.PickSize = sizeof(ShadowPickRecord);
		head.CandidateSize = sizeof(ShadowCandidateRecord);
		head.ProposalSize = sizeof(ShadowProposalRecord);
		head.StepSize = sizeof(ShadowStepRecord);
		head.StartSize = sizeof(ShadowStartRecord);
		head.LossSize = sizeof(ShadowLossRecord);
		head.TailSize = sizeof(ShadowTailRecord);
		head.Inputs = NeuralAI::InputVectorSize;
		head.Rules = ShadowRulesVersion1;
		std::memcpy(head.Token, token.data(), sizeof(head.Token));
		std::memcpy(head.Commit, commit.data(), commit.size());
		head.Dirty = STR_GIT_DIRTY[0] != '\0' ? 1 : 0;
		head.Policies = hasOpponent ? 2 : 1;
		head.HouseCount = static_cast<uint8_t>(HouseClass::Array.Count);
		head.Slot = static_cast<uint32_t>(NeuralAI::TrainSlotIndex);
		head.MatchSerial = static_cast<uint32_t>(NeuralMatchSerial);
		head.RulesSignature = rulesSignature;
		head.BaseSignature = baseSignature;
		head.Seed = static_cast<uint32_t>(Game::Seed);

		for (size_t index = 0; index < head.Policies; ++index)
		{
			auto const& side = sides[index];
			head.BaseHash[index] = HashBytesFNV1a(side.pBase, side.BaseSize);
			head.BaseSize[index] = static_cast<uint32_t>(side.BaseSize);
			head.BaseSource[index] = side.BaseSource;
			head.PolicyHash[index] = side.pPolicy ? HashBytesFNV1a(side.pPolicy, side.PolicySize) : 0;
		}

		for (size_t index = 0; index < ShadowHouses; ++index)
			head.HousePolicy[index] = recorder->Houses[index].Policy;

		recorder->LastBlockFrame = Unsorted::CurrentFrame;
		Shadow = std::move(recorder);
		ShadowRecording = true;
		Debug::Log("[NeuralAI] Shadow record on for %d houses (%d policies), match serial %d.\n", houses, head.Policies, NeuralMatchSerial);
	}

	// The match ends: the last starts, what was lost and the totals. Later calls do nothing.
	void FinishShadowRecord(ShadowEnd end)
	{
		if (!ShadowRecording)
			return;

		for (auto const pHouse : HouseClass::Array)
			ScanShadowStarts(pHouse);

		if (!FlushShadowRecord())
			return;

		auto& totals = Shadow->Totals;

		// With no stored start there is no file.
		if (Shadow->File != INVALID_HANDLE_VALUE)
		{
			if (!Shadow->Losses.empty())
			{
				std::vector<uint8_t> payload;
				AppendShadow(payload, static_cast<uint32_t>(Shadow->Losses.size()));

				for (auto const& [key, loss] : Shadow->Losses)
				{
					auto const& [house, queue, reason] = key;
					AppendShadow(payload, ShadowLossRecord { static_cast<uint8_t>(house), static_cast<uint8_t>(queue),
						static_cast<uint8_t>(reason), 0, static_cast<uint32_t>(loss.FirstFrame), static_cast<uint32_t>(loss.LastFrame), loss.Starts });
				}

				if (!WriteShadowChunk("LOSS", payload))
					return;
			}

			totals.Frame = static_cast<uint32_t>(Unsorted::CurrentFrame);
			totals.End = static_cast<uint8_t>(end);
			totals.NothingLost = Shadow->Losses.empty() ? 1 : 0;
			if (Shadow->Head.Version >= 2 && !WriteStep4End(totals))
				return;

			totals.ChunksBefore = Shadow->Chunks;
			totals.BytesBefore = Shadow->Bytes;
			std::vector<uint8_t> payload;
			AppendShadow(payload, totals);

			if (!WriteShadowChunk("TAIL", payload))
				return;

			CloseHandle(Shadow->File);
		}

		Debug::Log("[NeuralAI] Shadow record ended, frame %d: %u starts (%u matched, %u of another type, %u not published, %u with the pick unknown), "
			"%u picks, %u lost, %u bytes in %u chunks, written in %.2f ms (the longest %.2f ms).\n",
			Unsorted::CurrentFrame, totals.Starts, totals.StartsByState[0], totals.StartsByState[1], totals.StartsByState[2],
			totals.StartsByState[3], totals.Picks, totals.StartsLost, static_cast<unsigned int>(Shadow->Bytes), Shadow->Chunks,
			Shadow->WriteMs, Shadow->MostWriteMs);
		ShadowRecording = false;
		ShadowPassOn = false;
		Shadow.reset();
	}
} // namespace
