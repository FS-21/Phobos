#pragma once

#include <GeneralStructures.h>

#include <array>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

class TechnoTypeClass;

namespace NeuralAIv2
{
	// Shared architectural and token limits aligned across PHV2BRN, Spatial, Tactical, and RL specs
	inline constexpr uint32_t MAX_HOUSES = 32u;
	inline constexpr size_t V2MaxHouses = 32u;
	inline constexpr uint8_t MAX_SPATIAL_NODES = 24u;
	inline constexpr uint8_t INVALID_NODE = 255u;
	inline constexpr uint8_t V2InvalidNode = 255u;
	inline constexpr uint8_t NUM_FORCE_ROLES = 14u;
	inline constexpr uint8_t INVALID_ROLE = 255u;
	inline constexpr uint8_t MAX_TACTICAL_EVENTS = 16u;
	inline constexpr uint8_t MAX_HISTORY_TOKENS = 8u;
	inline constexpr uint8_t MAX_ACTIVE_TASKS = 12u;
	inline constexpr size_t V2MaxActiveTasks = 12u;
	inline constexpr uint16_t V2TaskNone = 0u;
	inline constexpr uint8_t V2ZoneBuildDirectiveCapacity = 4u;

	inline constexpr uint8_t NUM_PRIMITIVES = 12u;
	inline constexpr uint8_t NUM_FORCE_FRACS = 4u;
	inline constexpr uint8_t NUM_POSTURES = 4u;
	inline constexpr uint8_t NUM_PROD_QUEUES = 5u;

	inline constexpr uint16_t D_SIT_IN = 192u;
	inline constexpr uint16_t D_TOK_IN = 64u;
	inline constexpr uint16_t D_CAND_STATIC = 227u;
	inline constexpr uint16_t D_CAND_DYN = 16u;
	inline constexpr uint16_t D_CAND_DYN_STRIDE = 16u;
	inline constexpr uint16_t N_SEQ_FIXED = 62u;
	inline constexpr uint16_t N_SEQ_TOKENS = 62u;
	inline constexpr uint16_t N_IN_TOTAL = 63u;
	inline constexpr uint16_t N_TOK_TYPES = 8u;
	inline constexpr uint16_t MAX_CANDIDATES = 64u;
	inline constexpr uint16_t MAX_TICK_CANDS = 128u;
	inline constexpr int WAIT_SAVE_CAND_IDX = 0;

	// Deterministic per-queue candidate caps (including index 0 = Wait/Save), summing to MAX_TICK_CANDS
	inline constexpr std::array<uint16_t, NUM_PROD_QUEUES> QUEUE_MAX_CANDS = { 48u, 24u, 32u, 12u, 12u };
	static_assert(QUEUE_MAX_CANDS[0] + QUEUE_MAX_CANDS[1] + QUEUE_MAX_CANDS[2]
		+ QUEUE_MAX_CANDS[3] + QUEUE_MAX_CANDS[4] == MAX_TICK_CANDS);

	// Fixed semantic slot offsets inside SeqTokens[62][64] and SeqTypes[62]
	inline constexpr uint8_t SLOT_SPATIAL_FIRST = 0u;
	inline constexpr uint8_t SLOT_FORCE_FIRST = 24u;
	inline constexpr uint8_t SLOT_EVENT_FIRST = 38u;
	inline constexpr uint8_t SLOT_HISTORY_FIRST = 54u;

	// Fixed-point Q4.10 activation contract shared with PHV2BRN
	inline constexpr int32_t ACT_SHIFT = 10;
	inline constexpr int32_t ACT_ONE = 1024;
	inline constexpr int16_t ACT_MAX = 16383;
	inline constexpr int16_t ACT_MIN = -16383;

	// Bitmask flags for V2TaskLease::Flags
	inline constexpr uint8_t V2LeaseFlag_StandoffArtillery = 1u << 0;
	inline constexpr uint8_t V2LeaseFlag_HoldFireUntilArrival = 1u << 1;
	inline constexpr uint8_t V2LeaseFlag_InRepairDetour = 1u << 2;

	// Sequence token type IDs (TokenType 0 preserves Phase 1 history compatibility)
	enum class TokenType : uint8_t
	{
		HistoryPick = 0,
		SpatialNode = 1,
		ForceRole = 2,
		TacticalEvent = 3,
		Reserved4 = 4,
		Reserved5 = 5,
		Reserved6 = 6,
		EmptySlot = 7
	};

	// Functional force roles (bits 0..13 of tactical role_mask)
	enum class V2RoleId : uint8_t
	{
		MBT = 0,
		RaiderFast = 1,
		AntiInfantry = 2,
		AntiAir = 3,
		ArtillerySiege = 4,
		InfantryGarrison = 5,
		SpecOpsEngSpy = 6,
		NavalSurface = 7,
		NavalSiege = 8,
		SubASW = 9,
		AirStrike = 10,
		AirInterceptor = 11,
		TransportCarryall = 12,
		HarvesterMCV = 13,
		Count = 14
	};

	// Deterministic unit commitment state for force summary aggregation
	enum class V2CommitState : uint8_t
	{
		Idle = 0,
		InV2Task = 1,
		InTransit = 2,
		Repairing = 3,
		Engaged = 4,
		Count = 5
	};

	// Compositional tactical primitives (1..11 align 1:1 with NeuralTacticalEventKind 1..11)
	enum class V2PrimitiveId : uint8_t
	{
		NoOp = 0,
		AttackZone = 1,
		HarassEcoZone = 2,
		DefendOrInterceptZone = 3,
		RetreatAndRegroup = 4,
		ScoutZone = 5,
		AmphibiousOrAirborneAssaultZone = 6,
		AirStrikeZone = 7,
		NavalStrikeZone = 8,
		SpecOpsZone = 9,
		ExpandOrFortifyZone = 10,
		SuperweaponStrikeZone = 11
	};

	// Committed eligible squad fraction buckets
	enum class V2ForceFrac : uint8_t
	{
		Pct25 = 0,
		Pct50 = 1,
		Pct75 = 2,
		Pct100 = 3
	};

	// Tactical execution posture modifier
	enum class V2Posture : uint8_t
	{
		Standard = 0,
		Aggressive = 1,
		Cautious = 2,
		HoldOrSpecial = 3
	};

	// Bitmask flags describing why a map anchor was selected into NeuralSpatialGraph
	enum SpatialAnchorFlag : uint16_t
	{
		AnchorOwnBase = 1u << 0,
		AnchorEnemyBase = 1u << 1,
		AnchorOreField = 1u << 2,
		AnchorBridge = 1u << 3,
		AnchorTechBuilding = 1u << 4,
		AnchorUrbanCluster = 1u << 5,
		AnchorRouteDefense = 1u << 6,
		AnchorRouteAmbush = 1u << 7,
		AnchorFrontline = 1u << 8,
		AnchorNavalOrIsland = 1u << 9,
		AnchorUnscoutedSt = 1u << 10
	};

	// Packed uint16_t edge bitfield layout in EdgeMatrix[24][24]
	namespace EdgeBit
	{
		inline constexpr uint16_t DistBucketMask = 0x000Fu;
		inline constexpr uint16_t SameGroundZone = 1u << 4;
		inline constexpr uint16_t IntactBridge = 1u << 5;
		inline constexpr uint16_t BrokenBridge = 1u << 6;
		inline constexpr uint16_t UsefulWaterCrossing = 1u << 7;
		inline constexpr uint16_t PathDeadBlocked = 1u << 8;
		inline constexpr uint16_t AirDirect = 1u << 9;
		inline constexpr uint16_t EdgeClassShift = 10u;
	}

	// Task lease priority ladder preventing unit theft across subsystems
	enum class V2TaskPriority : uint8_t
	{
		Idle = 0,
		RoutineTask = 1,
		UrgentTask = 2,
		TransportOp = 3,
		Survival = 4,
		FactoryExit = 5
	};

	// Active lease lifecycle mode for a v2-controlled unit
	enum class V2LeaseMode : uint8_t
	{
		None = 0,
		Transit = 1,
		ZoneHold = 2,
		TransportOp = 3,
		EnterOrDeploy = 4,
		AirSortie = 5
	};

	// Caller classification for V2MayOrderUnit arbitration
	enum class V2OrderKind : uint8_t
	{
		LegacyRoutine = 0,
		V2TaskCommand = 1,
		LocalCombatReflex = 2,
		TransportOperation = 3,
		SurvivalOverride = 4
	};

	// Runtime state machine stages for V2TacticalTask
	enum class V2TaskState : uint8_t
	{
		Forming = 0,
		Moving = 1,
		Executing = 2,
		Completed = 3,
		Aborted = 4
	};

	// Structured tactical-to-placement directive kinds replacing legacy ad-hoc placement globals
	enum class V2BuildDirectiveKind : uint8_t
	{
		None = 0,
		ExpandBase = 1,
		FortifyGround = 2,
		FortifyAA = 3,
		ForwardFactory = 4,
		ForwardRepair = 5,
		NavalYard = 6
	};

	// Pure-integer bit-exact quantization and math helpers (zero floating point)
	inline int16_t ClampQ10(int64_t value) noexcept
	{
		if (value > ACT_MAX)
			return ACT_MAX;

		if (value < ACT_MIN)
			return ACT_MIN;

		return static_cast<int16_t>(value);
	}

	inline uint64_t ISqrt64(uint64_t value) noexcept
	{
		uint64_t res = 0ULL;
		uint64_t bit = 1ULL << 62;

		while (bit > value)
			bit >>= 2;

		while (bit != 0ULL)
		{
			if (value >= res + bit)
			{
				value -= res + bit;
				res = (res >> 1) + bit;
			}
			else
			{
				res >>= 1;
			}

			bit >>= 2;
		}

		return res;
	}

	inline int64_t RoundShift64(int64_t value, int shift) noexcept
	{
		if (shift <= 0)
			return value;

		if (shift >= 64)
			return 0;

		if (shift == 63)
			return ((value >> 62) + 1) >> 1;

		return (value >> shift) + ((value >> (shift - 1)) & 1);
	}

	inline int64_t RoundDivide64(int64_t num, int64_t den) noexcept
	{
		if (den == 0)
			return 0;

		int64_t q = num / den;
		const int64_t r = num % den;
		const int64_t absR = r < 0 ? -r : r;
		const int64_t absDen = den < 0 ? -den : den;

		if (absR * 2 >= absDen)
			q += ((num ^ den) >= 0) ? 1 : -1;

		return q;
	}

	inline int16_t ScaleLinearQ10(int64_t val, int64_t refOne, int16_t maxQ10 = 4096) noexcept
	{
		if (val <= 0 || refOne <= 0)
			return 0;

		const int64_t q = (val * ACT_ONE + refOne / 2) / refOne;
		return q > maxQ10 ? maxQ10 : static_cast<int16_t>(q);
	}

	// Pure-integer monotonic log2(1 + val / unit) in Q4.10 using bit-scan and linear mantissa
	inline int16_t Log1pScaledQ10(int64_t val, int64_t unit) noexcept
	{
		if (val <= 0 || unit <= 0)
			return 0;

		const uint64_t ratio = static_cast<uint64_t>(val) * 1024ULL / static_cast<uint64_t>(unit);
		const uint64_t clampedRatio = ratio > (1ULL << 40) ? (1ULL << 40) : ratio;
		const uint64_t x = 1024ULL + clampedRatio;

		int msb = 10;
		uint64_t t = x >> 10;

		while (t > 1ULL)
		{
			t >>= 1;
			++msb;
		}

		const uint64_t base = 1ULL << msb;
		const int64_t frac = static_cast<int64_t>(((x - base) << 10) >> msb);
		return ClampQ10(static_cast<int64_t>(msb - 10) * ACT_ONE + frac);
	}

#pragma pack(push, 1)
	struct NeuralSpatialNodeMeta
	{
		int16_t CellX;
		int16_t CellY;
		int16_t CanonFwdQ10;
		int16_t CanonRightQ10;
		uint16_t DistHomeQ10;
		uint16_t AnchorFlags;
		int16_t GroundZone;
		int16_t WaterZone;
		uint8_t PriorityTier;
		int8_t PrimaryOwner;
		int16_t BridgeSpanIdx;
		int32_t OreBlockKey;
	};

	struct V2TacticalAction
	{
		uint8_t PrimitiveId;
		uint8_t TargetNodeId;
		uint16_t RoleMask;
		uint8_t ForceFrac;
		uint8_t Posture;
		uint16_t IssuedTaskId;
	};

	struct V2ProductionDecision
	{
		int8_t ChosenCandIdx[5];
		int16_t ChosenTypeIdx[5];
		uint8_t LayerAMask;
		uint8_t CandCount[5];
	};
#pragma pack(pop)

	static_assert(sizeof(NeuralSpatialNodeMeta) == 24);
	static_assert(offsetof(NeuralSpatialNodeMeta, CellX) == 0);
	static_assert(offsetof(NeuralSpatialNodeMeta, CellY) == 2);
	static_assert(offsetof(NeuralSpatialNodeMeta, CanonFwdQ10) == 4);
	static_assert(offsetof(NeuralSpatialNodeMeta, CanonRightQ10) == 6);
	static_assert(offsetof(NeuralSpatialNodeMeta, DistHomeQ10) == 8);
	static_assert(offsetof(NeuralSpatialNodeMeta, AnchorFlags) == 10);
	static_assert(offsetof(NeuralSpatialNodeMeta, GroundZone) == 12);
	static_assert(offsetof(NeuralSpatialNodeMeta, WaterZone) == 14);
	static_assert(offsetof(NeuralSpatialNodeMeta, PriorityTier) == 16);
	static_assert(offsetof(NeuralSpatialNodeMeta, PrimaryOwner) == 17);
	static_assert(offsetof(NeuralSpatialNodeMeta, BridgeSpanIdx) == 18);
	static_assert(offsetof(NeuralSpatialNodeMeta, OreBlockKey) == 20);

	static_assert(sizeof(V2TacticalAction) == 8);
	static_assert(offsetof(V2TacticalAction, PrimitiveId) == 0);
	static_assert(offsetof(V2TacticalAction, TargetNodeId) == 1);
	static_assert(offsetof(V2TacticalAction, RoleMask) == 2);
	static_assert(offsetof(V2TacticalAction, ForceFrac) == 4);
	static_assert(offsetof(V2TacticalAction, Posture) == 5);
	static_assert(offsetof(V2TacticalAction, IssuedTaskId) == 6);

	static_assert(sizeof(V2ProductionDecision) == 21);
	static_assert(offsetof(V2ProductionDecision, ChosenCandIdx) == 0);
	static_assert(offsetof(V2ProductionDecision, ChosenTypeIdx) == 5);
	static_assert(offsetof(V2ProductionDecision, LayerAMask) == 15);
	static_assert(offsetof(V2ProductionDecision, CandCount) == 16);

	// Per-role single-pass aggregation scratchpad used by UpdateOwnForceSummary
	struct V2RoleAccum
	{
		int32_t TotalCount { 0 };
		int32_t TotalCost { 0 };
		int32_t TotalCombatVal { 0 };
		int64_t SumHealthQ10 { 0 };
		int32_t EliteCount { 0 };

		int32_t StateCount[5] {};
		int32_t StateCost[5] {};
		int64_t StateHealthQ10[5] {};

		int64_t IdleSumFwdQ10 { 0 };
		int64_t IdleSumRightQ10 { 0 };
		int64_t IdleSumDistQ10 { 0 };
		int32_t IdlePosCount { 0 };

		int64_t BusySumFwdQ10 { 0 };
		int64_t BusySumRightQ10 { 0 };
		int64_t BusySumDistQ10 { 0 };
		int32_t BusyPosCount { 0 };

		int32_t NodeCounts[MAX_SPATIAL_NODES] {};
		int32_t AACapableCount { 0 };
		int32_t AmphibAirCount { 0 };
		int32_t AmmoReadyCount { 0 };
		int32_t LoadedCount { 0 };
		int32_t InProdCount { 0 };
		int32_t HomeZoneCount { 0 };
		int32_t IslandZoneCount { 0 };
		int32_t AfflictedCount { 0 };
		int32_t OffTaskCount { 0 };
		int32_t DefTaskCount { 0 };
	};

	struct ZoneBuildDirective
	{
		uint16_t TaskId { V2TaskNone };
		uint8_t TargetNodeId { V2InvalidNode };
		V2BuildDirectiveKind Kind { V2BuildDirectiveKind::None };
		uint8_t Priority { 0u };
		CellStruct AnchorCell { CellStruct::Empty };
		int32_t GroundZone { -1 };
		int32_t CreatedFrame { -1 };
		int32_t UntilFrame { -1 };
		int32_t NoRoomUntilFrame { -1 };
		uint8_t BuildingsPlaced { 0u };
		uint8_t BuildingsWanted { 1u };
	};

	struct V2TaskLease
	{
		uint16_t TaskId { V2TaskNone };
		uint8_t PrimitiveId { 0u };
		uint8_t TargetNodeId { V2InvalidNode };
		V2TaskPriority Priority { V2TaskPriority::Idle };
		V2LeaseMode Mode { V2LeaseMode::None };
		uint8_t RoleId { 0u };
		uint8_t Flags { 0u };
		CellStruct AnchorCell { CellStruct::Empty };
		CellStruct GoalCell { CellStruct::Empty };
		CellStruct RouteHopCell { CellStruct::Empty };
		int32_t AssignedFrame { -1 };
		int32_t LastOrderFrame { -1 };
		int32_t CommitValue { 0 };
		DWORD TargetObjectId { 0u };
	};

	// Preserves task ownership when a unit deploys into a building or packs back up
	struct V2DeploySuccessorTrace
	{
		const TechnoTypeClass* PrevType { nullptr };
		CellStruct LastCell { CellStruct::Empty };
		int32_t LastFrame { -1 };
		V2TaskLease Lease {};
	};

	// Lookup-only tables keyed by UniqueID; iteration for order issuing uses sorted task MemberUids
	struct V2HouseLeaseTable
	{
		int32_t MatchSerial { -1 };
		std::unordered_map<DWORD, V2TaskLease> UnitLeases;
		std::unordered_map<DWORD, V2DeploySuccessorTrace> DeployTraces;
		uint32_t RefusedByTaskLease { 0u };
		uint32_t RefusedByFactoryExit { 0u };
		uint32_t UnexpectedBypassCount { 0u };
	};

	struct V2TacticalTask
	{
		uint16_t TaskId { V2TaskNone };
		V2PrimitiveId Primitive { V2PrimitiveId::NoOp };
		uint8_t TargetNodeId { V2InvalidNode };
		uint8_t Posture { 0u };
		uint16_t RoleMask { 0u };
		V2TaskState State { V2TaskState::Forming };
		uint8_t PrimaryRole { 0u };
		int8_t TargetOwner { -1 };
		CellStruct AnchorCell { CellStruct::Empty };
		CellStruct StagingCell { CellStruct::Empty };
		int32_t TargetGroundZone { -1 };
		int32_t CreatedFrame { 0 };
		int32_t StateEnteredFrame { 0 };
		int32_t MaxDurationFrames { 3600 };
		int32_t LastProgressFrame { 0 };
		int32_t BestMinDistToAnchor { INT32_MAX };
		int32_t InitialMemberCount { 0 };
		int32_t LandedCount { 0 };
		int32_t StuckAborts { 0 };
		int32_t ValueCommitted { 0 };
		int32_t ValueKilled { 0 };
		int32_t ValueLost { 0 };
		uint16_t OutcomeFlags { 0u };
		DWORD FocusTargetUid { 0u };
		std::vector<DWORD> MemberUids;
		std::vector<CellStruct> RouteWaypoints;
		uint8_t WaypointCursor { 0u };
	};
}
