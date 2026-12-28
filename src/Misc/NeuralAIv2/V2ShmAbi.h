#pragma once

#include "V2Events.h"

namespace NeuralAIv2
{
	// Isolated Windows named shared memory prefixes (strictly separate from v1 Local\PhobosAI*)
	inline constexpr const char* SHM_PREFIX_CONTROL = "Local\\PhobosAIv2_Control_";
	inline constexpr const char* SHM_PREFIX_BRAIN = "Local\\PhobosAIv2_Brain_";
	inline constexpr const char* SHM_PREFIX_ROLLOUT = "Local\\PhobosAIv2_Rollout_";
	inline constexpr const char* SHM_PREFIX_TELEMETRY = "Local\\PhobosAIv2_Telemetry_";

	inline constexpr uint32_t SHM_ABI_VERSION = 1u;
	inline constexpr uint32_t MAX_TYPE_TABLE = 1024u;
	inline constexpr uint32_t MAX_FATE_RECORDS = 4096u;
	inline constexpr uint32_t ROLLOUT_CAPACITY = 2048u;
	inline constexpr uint32_t MAX_BRAIN_BYTES = 16u * 1024u * 1024u;
	inline constexpr uint32_t MAX_BRAIN_SHM_BYTES = 256u + 2u * MAX_BRAIN_BYTES;
	inline constexpr uint32_t ROLLOUT_TYPE_TABLE_OFFSET = 4096u;
	inline constexpr uint32_t ROLLOUT_OUTCOMES_OFFSET = 528384u;
	inline constexpr uint32_t ROLLOUT_FATES_OFFSET = 529408u;
	inline constexpr uint32_t ROLLOUT_STEPS_OFFSET = 660480u;
	inline constexpr uint32_t ROLLOUT_SHM_TOTAL_BYTES = 34214912u;

	enum class V2RunMode : uint8_t
	{
		Disabled = 0,
		TrainCurriculum = 1,
		TrainFull = 2,
		EvalAB = 3,
		DesyncLAN = 4,
		DeployVisible = 5
	};

	enum class V2SideKind : uint8_t
	{
		V2PolicySlot0 = 0,
		V2PolicySlot1 = 1,
		FrozenV1Sparring = 2,
		StockAI = 3
	};

	enum class V2EndReason : uint8_t
	{
		None = 0,
		OneSideLeft = 1,
		ScenarioSuccess = 2,
		FrameLimit = 3,
		Stalemate = 4,
		Mercy = 5,
		Stopped = 6,
		Error = 7
	};

#pragma pack(push, 1)
	// Unified observation packet shared by inference, rollouts, and PHV2REC human replays
	struct Phv2ObservationPacket
	{
		uint32_t Frame;
		uint8_t HouseIndex;
		uint8_t NodeCount;
		uint8_t EventCount;
		uint8_t HistoryCount;
		uint32_t ObsFlags;
		uint32_t Reserved0;
		int16_t SitIn[D_SIT_IN];
		int16_t SeqTokens[N_SEQ_FIXED][D_TOK_IN];
		uint8_t SeqTypes[N_SEQ_FIXED];
		uint8_t Pad0[2];
		uint16_t EdgeMatrix[MAX_SPATIAL_NODES][MAX_SPATIAL_NODES];
		NeuralSpatialNodeMeta NodeMeta[MAX_SPATIAL_NODES];
		NeuralTacticalEvent RawEvents[MAX_TACTICAL_EVENTS];
	};

	// Mini-scenario trait-based unit or building spawn override entry
	struct V2ScenarioSpawnEntry
	{
		uint8_t SideSlot;
		uint8_t RoleId;
		uint8_t Count;
		uint8_t AnchorZone;
		int16_t OffsetX;
		int16_t OffsetY;
		uint8_t VetLevel;
		uint8_t HealthPct;
		uint16_t Flags;
	};

	// Control shared memory block mapped read-only by the game (Local\PhobosAIv2_Control_<slot>)
	struct V2ControlShm
	{
		char Magic[8];
		uint32_t AbiVersion;
		uint32_t TotalBytes;
		volatile uint32_t SeqNo;
		uint32_t SlotIndex;
		uint32_t MatchId;
		uint8_t Mode;
		uint8_t SideKind[2];
		uint8_t RecordRollout;
		uint8_t RecordSidesMask;
		uint8_t TraceDesync;
		volatile uint8_t StopRequested;
		volatile uint8_t ViewRequestMode;
		uint32_t MaxFrames;
		uint32_t NoCombatStalemateFrames;
		uint32_t TacticalTickCadence;
		uint32_t ProductionTickCadence;
		int32_t ExploreTempQ16[2];
		uint64_t ExploreSeed[2];
		uint64_t BrainGenExpected[2];
		uint64_t RulesSignatureExpected;
		uint64_t FeatureSchemaHashExpected;
		uint16_t ScenarioId;
		uint8_t ScenarioRoleFlip;
		uint8_t ScenarioUseMatchRng;
		uint64_t ScenarioSeed;
		int32_t ScenarioCreditsJitterPct;
		int32_t ScenarioForceJitterPct;
		uint32_t ScenarioFlags;
		int32_t SideDifficultyOverride[2];
		uint8_t HousePolicyMap[32];
		char MatchToken[32];
		char V1FrozenDir[260];
		V2ScenarioSpawnEntry ScenarioOverrides[64];
		uint16_t NumScenarioOverrides;
		uint16_t Reserved0;
		uint32_t HeaderCrc32;
		int32_t ScenarioCreditsA;
		int32_t ScenarioCreditsB;
		uint8_t ReservedPad[2848];
	};

	// Header for RAM-only PHV2BRN model handoff (Local\PhobosAIv2_Brain_<slot>)
	struct V2BrainShmHeader
	{
		char Magic[8];
		uint32_t AbiVersion;
		uint32_t HeaderBytes;
		uint32_t TotalMappedBytes;
		volatile uint32_t WriteSeq;
		uint64_t BrainGen[2];
		uint32_t SlotOffset[2];
		uint32_t SlotSize[2];
		uint64_t SlotFnv1a64[2];
		uint32_t SlotStepNum[2];
		uint8_t SlotFormat[2];
		uint8_t ReservedFlags[6];
		char SlotTag[2][48];
		uint8_t ReservedPad[72];
	};

	// Header for SPSC rollout streaming ring (Local\PhobosAIv2_Rollout_<slot>)
	struct V2RolloutHeader
	{
		char Magic[8];
		uint32_t AbiVersion;
		uint32_t TotalShmBytes;
		uint32_t StepBytes;
		uint32_t StepCapacity;
		uint32_t MatchId;
		uint32_t SlotIndex;
		uint32_t ProcessId;
		uint32_t ScenarioId;
		uint64_t RulesSignature;
		uint64_t FeatureSchemaHash;
		uint64_t BrainFnv1a64[2];
		uint64_t BrainGen[2];
		uint32_t MatchSeed;
		uint32_t TypeTableOffset;
		uint32_t TypeTableCount;
		uint32_t OutcomesOffset;
		uint32_t FatesOffset;
		uint32_t FatesCapacity;
		uint32_t StepsOffset;
		volatile uint32_t WriteIndex;
		volatile uint32_t ReadIndex;
		volatile uint32_t DroppedSteps;
		volatile uint32_t FateWriteCount;
		volatile uint32_t MatchFinished;
		uint32_t FinalFrame;
		uint8_t EndReason;
		uint8_t ActiveHouses;
		uint8_t WinnerPolicySlot;
		uint8_t WinnerHouseIdx;
		uint16_t TypeCounts[4];
		char MatchToken[32];
		char MapName[64];
		uint8_t ReservedPad[3848];
	};

	struct V2TypeTraitEntry
	{
		uint8_t QueueKind;
		uint8_t FunctionalRole;
		int16_t EngineTypeIdx;
		int32_t Cost;
		uint32_t Flags;
		char TypeId[32];
		int16_t StaticTraitsQ10[227];
		uint8_t Reserved[14];
	};

	struct V2RolloutOutcome
	{
		uint8_t HouseIdx;
		uint8_t PolicySlot;
		uint8_t SideKind;
		uint8_t Won;
		uint8_t Defeated;
		uint8_t TeamId;
		int16_t CountryIdx;
		uint32_t SurvivedFrames;
		int32_t FinalScore;
		int32_t FinalNetWorth;
		int32_t TotalValueKilled;
		int32_t TotalValueLost;
		int32_t EnemyProdDestroyedVal;
		int32_t OwnProdLostVal;
		int32_t TotalOreHarvested;
		int32_t ScenarioObjectiveQ16;
		uint32_t UnitsBuilt[5];
		uint32_t TacticalSteps;
		uint32_t ProdSteps;
		uint32_t StuckUnitTicks;
		uint32_t BlackoutTicks;
		uint32_t ZeroIncomeTicks;
		int32_t TerminalRewardQ16;
		uint8_t Reserved[40];
	};

	struct V2UnitFateRecord
	{
		uint32_t ObjectUniqueId;
		uint32_t ProducerStepIdx;
		uint32_t StartFrame;
		uint32_t EndFrame;
		uint8_t HouseIdx;
		uint8_t QueueKind;
		int16_t TypeTableIdx;
		uint8_t Fate;
		uint8_t KillerHouse;
		uint16_t Kills;
		int32_t ValueDestroyed;
		int32_t Cost;
	};

	struct V2RolloutStep
	{
		// Step identity and control flags
		uint32_t Frame;
		uint32_t EpisodeStepIdx;
		int32_t ExploreTempQ16;
		uint64_t BrainGen;
		uint8_t HouseIdx;
		uint8_t PolicySlot;
		uint8_t IsTerminal;
		uint8_t NumSpatialNodes;
		uint8_t NumActiveTasks;
		uint8_t StepFlags;
		uint16_t IssuedTaskId;
		uint32_t ReservedHdr;

		// Fog-fair actor observation snapshot
		int16_t SitIn[192];
		int16_t SeqTokens[62][64];
		uint8_t SeqTypes[62];
		uint8_t PadObs[2];
		uint16_t SpatialAdj[24][24];

		// Factored 5-head tactical action, masks, and exact integer Q30 behavior probabilities
		uint8_t PrimitiveId;
		uint8_t TargetNodeId;
		uint16_t RoleMaskChosen;
		uint8_t ForceFrac;
		uint8_t Posture;
		uint8_t ActiveFactorMask;
		uint8_t PadTac0;
		uint16_t LegalPrimitiveMask;
		uint16_t LegalRoleMask;
		uint32_t LegalNodeMask;
		uint8_t LegalForceFracMask;
		uint8_t LegalPostureMask;
		uint16_t PadTac1;
		int32_t ProbPrimQ30;
		int32_t ProbNodeQ30;
		int32_t ProbRoleMaskQ30[14];
		int32_t ProbForceFracQ30;
		int32_t ProbPostureQ30;
		uint8_t ReservedTac[36];

		// Joint 5-queue production actions and candidate pool
		int8_t ProdCandIdx[5];
		uint8_t ProdLayerAMask;
		uint8_t ProdOpenMask;
		uint8_t TotalTickCands;
		int16_t ProdTypeIdx[5];
		uint8_t ProdCandOffset[5];
		uint8_t ProdCandCount[5];
		int32_t ProbProdQ30[5];
		int16_t TickCandTableIdx[128];
		int16_t TickCandDynQ10[128][16];
		uint8_t ReservedProd[32];

		// Dense reward telemetry and privileged CTDE critic state (never read by the actor)
		int32_t OwnNetWorth;
		int32_t OppNetWorth;
		int32_t EnemyKilledValueDelta;
		int32_t OwnLostValueDelta;
		int32_t EnemyProdDmgDelta;
		int32_t OwnProdLostDelta;
		int32_t OreHarvestedDelta;
		int32_t OwnScore;
		int32_t OppScore;
		int32_t ScenarioObjectiveQ16;
		uint16_t OwnOreNodesControlled;
		uint16_t OppOreNodesControlled;
		uint16_t TotalActiveOreNodes;
		int16_t OwnTechDerricks;
		int16_t OppTechDerricks;
		uint16_t OwnHarvesterCount;
		int32_t OwnArmyValue;
		int32_t OppArmyValue;
		int32_t OwnCredits;
		int32_t OppCredits;
		uint16_t OwnConYards;
		uint16_t OppConYards;
		uint16_t OwnFactories;
		uint16_t OppFactories;
		uint8_t OwnPowerRatioPct;
		uint8_t OppPowerRatioPct;
		uint8_t OwnMaxTechTier;
		uint8_t OppMaxTechTier;
		int16_t PrivCriticFeatsQ10[128];
		uint8_t NewEventsCount;
		uint8_t PadEv[3];
		NeuralTacticalEvent NewEvents[6];
		uint8_t ReservedE[28];

		// Reserved expansion padding
		uint8_t ReservedPad[1744];
	};

	// Complete mapped layout of Local\PhobosAIv2_Rollout_<slot> (never instantiate on the stack)
	struct V2RolloutShmLayout
	{
		V2RolloutHeader Header;
		V2TypeTraitEntry TypeTable[MAX_TYPE_TABLE];
		V2RolloutOutcome Outcomes[8];
		V2UnitFateRecord Fates[MAX_FATE_RECORDS];
		V2RolloutStep Steps[ROLLOUT_CAPACITY];
	};

	// Live telemetry snapshot shared with Trainer v2 dashboard (Local\PhobosAIv2_Telemetry_<slot>)
	struct V2TelemetryShm
	{
		char Magic[8];
		uint32_t AbiVersion;
		volatile uint32_t SeqNo;
		uint32_t JsonLen;
		uint32_t SlotIndex;
		uint32_t ProcessId;
		uint32_t MatchId;
		uint32_t Frame;
		uint32_t MaxFrames;
		uint32_t MeasuredFps;
		uint32_t AvgInferenceUs;
		uint32_t P99InferenceUs;
		uint32_t RolloutStepsWritten;
		uint8_t Finished;
		uint8_t EndReason;
		uint8_t WinnerPolicySlot;
		uint8_t ScenarioId;
		uint8_t BrainRefusalCode[2];
		uint8_t RuntimeErrorCode[2];
		uint64_t BrainFnv1a64[2];
		uint8_t Reserved[48];
		char JsonPayload[262016];
	};

	// PHV2REC v1 human match recording binary chunks
	struct HumanRecChunkHeader
	{
		char Kind[4];
		uint32_t Length;
		uint32_t Sequence;
		uint32_t Crc32;
	};

	struct HumanRecHead
	{
		char Magic[8];
		uint16_t Version;
		uint16_t HeadSize;
		uint16_t ObsPacketSize;
		uint16_t PickHeaderSize;
		uint16_t CandEntrySize;
		uint16_t ActionRecordSize;
		uint16_t TailSize;
		uint16_t MaxCandidates;
		uint64_t FeatureSchemaHash;
		uint64_t RulesSignature;
		uint64_t TypeTableHash;
		char Token[32];
		char Commit[48];
		char MapName[64];
		uint32_t Seed;
		uint32_t MatchStartFrame;
		uint8_t HumanHouseIndex;
		uint8_t HumanSideIndex;
		int16_t HumanCountryIndex;
		uint8_t HouseCount;
		uint8_t FogOfWar;
		uint8_t GameMode;
		uint8_t DirtyGit;
		uint8_t LoadedFromSave;
		uint8_t Reserved[47];
	};

	struct HumanRecCandidate
	{
		int16_t TypeIndex;
		uint8_t Flags;
		uint8_t OwnedCountClamped;
		int16_t CandDyn[16];
	};

	struct HumanRecPickHeader
	{
		uint32_t PickSeqId;
		uint32_t Frame;
		uint32_t StartedObjectUID;
		uint8_t HouseIndex;
		uint8_t QueueId;
		uint8_t BuildCat;
		uint8_t ChosenCandIdx;
		int16_t ChosenTypeIndex;
		uint16_t CandCount;
		int32_t AvailableMoney;
		uint32_t FactoryUID;
		uint8_t QueuedCountInFactory;
		uint8_t PickFlags;
		int16_t PlacementCellX;
		int16_t PlacementCellY;
		uint8_t PlacementNodeIdx;
		uint8_t Reserved0[29];
	};

	struct HumanRecTacticalAction
	{
		uint32_t Frame;
		uint8_t HouseIndex;
		uint8_t InferredPrimitiveId;
		uint8_t TargetNodeId;
		uint8_t ForceFrac;
		uint16_t RoleMask;
		uint8_t Posture;
		uint8_t UnitCount;
		int32_t CommittedValue;
		int16_t TargetCellX;
		int16_t TargetCellY;
		int16_t SourceCellX;
		int16_t SourceCellY;
		uint8_t Reserved[24];
	};

	struct HumanRecTail
	{
		uint32_t EndFrame;
		uint8_t MatchOutcome;
		uint8_t NothingLost;
		uint8_t Reserved0[2];
		uint32_t TotalPicks;
		uint32_t TotalPicksByQueue[5];
		uint32_t TotalTacticalActions;
		uint32_t DroppedSlots;
		uint32_t ChunksBefore;
		uint32_t HumanKilledValue;
		uint32_t HumanLostValue;
		uint32_t HumanFinalNetWorth;
		uint32_t BestEnemyFinalNetWorth;
		uint64_t BytesBefore;
		uint8_t Reserved1[60];
	};
#pragma pack(pop)

	// Cache-line aligned SPSC ring slot for the const Human Match Recorder background writer
	struct alignas(64) HumanRecSlot
	{
		static constexpr uint32_t MaxPayloadBytes = 16384u - 8u;
		uint32_t ChunkKind;
		uint32_t PayloadBytes;
		uint8_t Data[MaxPayloadBytes];
	};

	static_assert(sizeof(Phv2ObservationPacket) == 10512);
	static_assert(offsetof(Phv2ObservationPacket, SitIn) == 16);
	static_assert(offsetof(Phv2ObservationPacket, SeqTokens) == 400);
	static_assert(offsetof(Phv2ObservationPacket, SeqTypes) == 8336);
	static_assert(offsetof(Phv2ObservationPacket, EdgeMatrix) == 8400);
	static_assert(offsetof(Phv2ObservationPacket, NodeMeta) == 9552);
	static_assert(offsetof(Phv2ObservationPacket, RawEvents) == 10128);

	static_assert(sizeof(V2ScenarioSpawnEntry) == 12);
	static_assert(sizeof(V2ControlShm) == 4096);
	static_assert(offsetof(V2ControlShm, SeqNo) == 16);
	static_assert(offsetof(V2ControlShm, MaxFrames) == 36);
	static_assert(offsetof(V2ControlShm, HousePolicyMap) == 140);
	static_assert(offsetof(V2ControlShm, MatchToken) == 172);
	static_assert(offsetof(V2ControlShm, V1FrozenDir) == 204);
	static_assert(offsetof(V2ControlShm, ScenarioOverrides) == 464);
	static_assert(offsetof(V2ControlShm, HeaderCrc32) == 1236);
	static_assert(offsetof(V2ControlShm, ScenarioCreditsA) == 1240);
	static_assert(offsetof(V2ControlShm, ScenarioCreditsB) == 1244);

	static_assert(sizeof(V2BrainShmHeader) == 256);
	static_assert(offsetof(V2BrainShmHeader, WriteSeq) == 20);
	static_assert(offsetof(V2BrainShmHeader, BrainGen) == 24);
	static_assert(offsetof(V2BrainShmHeader, SlotOffset) == 40);
	static_assert(offsetof(V2BrainShmHeader, SlotSize) == 48);
	static_assert(offsetof(V2BrainShmHeader, SlotFnv1a64) == 56);
	static_assert(offsetof(V2BrainShmHeader, SlotTag) == 88);

	static_assert(sizeof(V2RolloutHeader) == 4096);
	static_assert(offsetof(V2RolloutHeader, TypeTableOffset) == 92);
	static_assert(offsetof(V2RolloutHeader, OutcomesOffset) == 100);
	static_assert(offsetof(V2RolloutHeader, FatesOffset) == 104);
	static_assert(offsetof(V2RolloutHeader, StepsOffset) == 112);
	static_assert(offsetof(V2RolloutHeader, WriteIndex) == 116);
	static_assert(offsetof(V2RolloutHeader, MatchFinished) == 132);
	static_assert(offsetof(V2RolloutHeader, MatchToken) == 152);
	static_assert(offsetof(V2RolloutHeader, MapName) == 184);

	static_assert(sizeof(V2TypeTraitEntry) == 512);
	static_assert(offsetof(V2TypeTraitEntry, TypeId) == 12);
	static_assert(offsetof(V2TypeTraitEntry, StaticTraitsQ10) == 44);

	static_assert(sizeof(V2RolloutOutcome) == 128);
	static_assert(offsetof(V2RolloutOutcome, ScenarioObjectiveQ16) == 40);
	static_assert(offsetof(V2RolloutOutcome, TerminalRewardQ16) == 84);

	static_assert(sizeof(V2UnitFateRecord) == 32);
	static_assert(offsetof(V2UnitFateRecord, HouseIdx) == 16);
	static_assert(offsetof(V2UnitFateRecord, Fate) == 20);
	static_assert(offsetof(V2UnitFateRecord, Cost) == 28);

	static_assert(sizeof(V2RolloutStep) == 16384);
	static_assert(offsetof(V2RolloutStep, SitIn) == 32);
	static_assert(offsetof(V2RolloutStep, SeqTokens) == 416);
	static_assert(offsetof(V2RolloutStep, SeqTypes) == 8352);
	static_assert(offsetof(V2RolloutStep, SpatialAdj) == 8416);
	static_assert(offsetof(V2RolloutStep, PrimitiveId) == 9568);
	static_assert(offsetof(V2RolloutStep, LegalPrimitiveMask) == 9576);
	static_assert(offsetof(V2RolloutStep, ProbPrimQ30) == 9588);
	static_assert(offsetof(V2RolloutStep, ProdCandIdx) == 9696);
	static_assert(offsetof(V2RolloutStep, TickCandTableIdx) == 9744);
	static_assert(offsetof(V2RolloutStep, TickCandDynQ10) == 10000);
	static_assert(offsetof(V2RolloutStep, OwnNetWorth) == 14128);
	static_assert(offsetof(V2RolloutStep, PrivCriticFeatsQ10) == 14208);
	static_assert(offsetof(V2RolloutStep, NewEvents) == 14468);
	static_assert(offsetof(V2RolloutStep, ReservedPad) == 14640);

	static_assert(offsetof(V2RolloutShmLayout, Header) == 0);
	static_assert(offsetof(V2RolloutShmLayout, TypeTable) == ROLLOUT_TYPE_TABLE_OFFSET);
	static_assert(offsetof(V2RolloutShmLayout, Outcomes) == ROLLOUT_OUTCOMES_OFFSET);
	static_assert(offsetof(V2RolloutShmLayout, Fates) == ROLLOUT_FATES_OFFSET);
	static_assert(offsetof(V2RolloutShmLayout, Steps) == ROLLOUT_STEPS_OFFSET);
	static_assert(sizeof(V2RolloutShmLayout) == ROLLOUT_SHM_TOTAL_BYTES);

	static_assert(sizeof(V2TelemetryShm) == 262144);
	static_assert(offsetof(V2TelemetryShm, SeqNo) == 12);
	static_assert(offsetof(V2TelemetryShm, JsonLen) == 16);
	static_assert(offsetof(V2TelemetryShm, Finished) == 56);
	static_assert(offsetof(V2TelemetryShm, BrainFnv1a64) == 64);
	static_assert(offsetof(V2TelemetryShm, JsonPayload) == 128);

	static_assert(sizeof(HumanRecChunkHeader) == 16);
	static_assert(sizeof(HumanRecHead) == 256);
	static_assert(offsetof(HumanRecHead, LoadedFromSave) == 208);
	static_assert(sizeof(HumanRecCandidate) == 36);
	static_assert(sizeof(HumanRecPickHeader) == 64);
	static_assert(sizeof(HumanRecTacticalAction) == 48);
	static_assert(sizeof(HumanRecTail) == 128);
	static_assert(sizeof(HumanRecSlot) == 16384);

	// Compatibility namespace alias matching phase2_rl_curriculum.md §1.4
	namespace Abi
	{
		using NeuralAIv2::MAX_SPATIAL_NODES;
		using NeuralAIv2::INVALID_NODE;
		using NeuralAIv2::NUM_FORCE_ROLES;
		using NeuralAIv2::MAX_TACTICAL_EVENTS;
		using NeuralAIv2::MAX_HISTORY_TOKENS;
		using NeuralAIv2::D_SIT_IN;
		using NeuralAIv2::D_TOK_IN;
		using NeuralAIv2::N_SEQ_TOKENS;
		using NeuralAIv2::D_CAND_STATIC;
		using NeuralAIv2::D_CAND_DYN_STRIDE;
		using NeuralAIv2::MAX_TICK_CANDS;
		using NeuralAIv2::QUEUE_MAX_CANDS;
		using NeuralAIv2::MAX_TYPE_TABLE;
		using NeuralAIv2::MAX_FATE_RECORDS;
		using NeuralAIv2::ROLLOUT_CAPACITY;
		using NeuralAIv2::MAX_BRAIN_BYTES;
		using NeuralAIv2::V2RunMode;
		using NeuralAIv2::V2SideKind;
		using NeuralAIv2::V2EndReason;
		using NeuralAIv2::V2PrimitiveId;
		using NeuralAIv2::NeuralTacticalEvent;
		using NeuralAIv2::Phv2ObservationPacket;
		using NeuralAIv2::V2ScenarioSpawnEntry;
		using NeuralAIv2::V2ControlShm;
		using NeuralAIv2::V2BrainShmHeader;
		using NeuralAIv2::V2RolloutHeader;
		using NeuralAIv2::V2TypeTraitEntry;
		using NeuralAIv2::V2RolloutOutcome;
		using NeuralAIv2::V2UnitFateRecord;
		using NeuralAIv2::V2RolloutStep;
		using NeuralAIv2::V2RolloutShmLayout;
		using NeuralAIv2::V2TelemetryShm;
	}
}
