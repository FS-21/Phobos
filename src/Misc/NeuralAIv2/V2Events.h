#pragma once

#include "V2Types.h"

class HouseClass;

namespace NeuralAIv2
{
	// Tactical outcome event kinds (1..11 align 1:1 with V2PrimitiveId 1..11)
	enum class NeuralTacticalEventKind : uint8_t
	{
		None = 0,
		AttackOutcome = 1,
		HarassOutcome = 2,
		DefenseOutcome = 3,
		RetreatOutcome = 4,
		ScoutOutcome = 5,
		AssaultLandingOutcome = 6,
		AirStrikeOutcome = 7,
		NavalStrikeOutcome = 8,
		SpecOpsOutcome = 9,
		ExpansionOutcome = 10,
		SuperweaponImpact = 11,
		BaseRaided = 12,
		BridgeStateChanged = 13,
		KeyBuildingLostOrTaken = 14,
		PathBlocked = 15,
		Count = 16
	};

	// Bitmask flags for NeuralTacticalEvent::OutcomeFlags
	enum NeuralOutcomeFlag : uint16_t
	{
		OutcomeSuccess = 1u << 0,
		OutcomePartial = 1u << 1,
		OutcomeFailed = 1u << 2,
		OutcomeAbortedPath = 1u << 3,
		OutcomeStoppedByAA = 1u << 4,
		OutcomeStoppedByDefense = 1u << 5,
		OutcomeStoppedByArmy = 1u << 6,
		OutcomeStoppedByStealth = 1u << 7,
		OutcomeStoppedByMindCtrl = 1u << 8,
		OutcomeIntelRevealed = 1u << 9,
		OutcomeEnemyInitiated = 1u << 10,
		OutcomeTransportLost = 1u << 11
	};

#pragma pack(push, 1)
	struct NeuralTacticalEvent
	{
		uint32_t Frame;
		uint8_t EventKind;
		uint8_t NodeIndex;
		int8_t TargetOwner;
		uint8_t PrimaryRole;
		int32_t ValueCommitted;
		int32_t ValueKilled;
		int32_t ValueLost;
		uint16_t OutcomeFlags;
		uint16_t TaskId;
	};
#pragma pack(pop)

	static_assert(sizeof(NeuralTacticalEvent) == 24);
	static_assert(offsetof(NeuralTacticalEvent, Frame) == 0);
	static_assert(offsetof(NeuralTacticalEvent, EventKind) == 4);
	static_assert(offsetof(NeuralTacticalEvent, NodeIndex) == 5);
	static_assert(offsetof(NeuralTacticalEvent, TargetOwner) == 6);
	static_assert(offsetof(NeuralTacticalEvent, PrimaryRole) == 7);
	static_assert(offsetof(NeuralTacticalEvent, ValueCommitted) == 8);
	static_assert(offsetof(NeuralTacticalEvent, ValueKilled) == 12);
	static_assert(offsetof(NeuralTacticalEvent, ValueLost) == 16);
	static_assert(offsetof(NeuralTacticalEvent, OutcomeFlags) == 20);
	static_assert(offsetof(NeuralTacticalEvent, TaskId) == 22);

	struct NeuralTacticalEventRing
	{
		static constexpr uint32_t Capacity = MAX_TACTICAL_EVENTS;
		std::array<NeuralTacticalEvent, Capacity> Entries {};
		std::array<CellStruct, Capacity> EventCells {};
		uint32_t Head { 0u };
		uint32_t Count { 0u };

		void Reset() noexcept
		{
			Entries.fill(NeuralTacticalEvent {});
			EventCells.fill(CellStruct::Empty);
			Head = 0u;
			Count = 0u;
		}
	};

	// Records a tactical or engine outcome into the house's chronological ring buffer.
	// When eventCell is Empty and ev.NodeIndex is valid, the cell is resolved from the current spatial graph.
	void RecordTacticalEvent(const HouseClass* pHouse, const NeuralTacticalEvent& ev,
		CellStruct eventCell = CellStruct::Empty) noexcept;
}
