#pragma once

#include "V2SpatialGraph.h"

#include <array>
#include <cstdint>

class HouseClass;
class TechnoClass;
class TechnoTypeClass;
class WeaponTypeClass;

namespace NeuralAIv2
{
	struct V2OwnForceSummary
	{
		int32_t MatchSerial { -1 };
		int32_t LastUpdateFrame { -100000 };
		std::array<V2RoleAccum, NUM_FORCE_ROLES> Roles {};

		int32_t TotalCombatUnits { 0 };
		int32_t TotalCombatValue { 0 };
		int32_t TotalNetWorth { 0 };
		int32_t OwnAACapacity { 0 };
		int32_t OwnHeavySiegeValue { 0 };
		int32_t OwnTransportCapacity { 0 };
		int32_t OwnEliteUnits { 0 };
		int32_t OwnDamagedBuildings { 0 };
		int32_t OwnDamagedVehicles { 0 };
		int32_t OwnDamagedHarvesters { 0 };
		int32_t OwnParasitedOrMindCtrl { 0 };
		int32_t OwnTemporaledOrBombed { 0 };
		int32_t OwnDetectorCoverage { 0 };
		int32_t OwnPowerPlants { 0 };
		int32_t OwnMcvs { 0 };
		int32_t OwnTunnelCount { 0 };
		int32_t OwnBunkerOrGrinderCount { 0 };
		int32_t OwnTechTier { -60 };
		int32_t OwnReadySupers { 0 };
		int32_t OwnFreeAirDocks { 0 };
		int32_t OwnActiveV2Units { 0 };
		uint8_t FactoryBusyMask { 0u };
	};

	void ResetForceSummaryForMatch() noexcept;
	int32_t GetEffectiveWeaponDamageV2(const WeaponTypeClass* pWeapon) noexcept;
	V2RoleId GetCachedRoleId(const TechnoTypeClass* pType) noexcept;
	int32_t GetCombatValueV2(const TechnoTypeClass* pType, bool requireAntiAir) noexcept;
	V2CommitState ClassifyV2CommitState(const HouseClass* pHouse, const TechnoClass* pTechno) noexcept;

	// Single-pass update populating both per-role summaries and per-node own/allied stats in graph
	void UpdateOwnForceSummary(const HouseClass* pHouse, V2SpatialGraph& graph) noexcept;
	const V2OwnForceSummary& GetForceSummary(const HouseClass* pHouse) noexcept;
}
