#include "V2Primitives.h"

#include <Misc/NeuralAI/NeuralAI.h>

#include <AircraftClass.h>
#include <AircraftTypeClass.h>
#include <BuildingClass.h>
#include <BuildingTypeClass.h>
#include <BulletTypeClass.h>
#include <CCINIClass.h>
#include <CellClass.h>
#include <FactoryClass.h>
#include <FootClass.h>
#include <GameModeOptionsClass.h>
#include <HouseClass.h>
#include <InfantryClass.h>
#include <InfantryTypeClass.h>
#include <LocomotionClass.h>
#include <MapClass.h>
#include <OverlayTypeClass.h>
#include <SessionClass.h>
#include <SuperClass.h>
#include <SuperWeaponTypeClass.h>
#include <TechnoClass.h>
#include <TechnoTypeClass.h>
#include <UnitClass.h>
#include <UnitTypeClass.h>
#include <Unsorted.h>
#include <WarheadTypeClass.h>
#include <WeaponTypeClass.h>
#include <Ext/BuildingType/Body.h>
#include <Ext/Rules/Body.h>
#include <Ext/SWType/Body.h>
#include <Ext/Techno/Body.h>
#include <Ext/TechnoType/Body.h>
#include <Ext/Unit/Body.h>
#include <Utilities/Debug.h>
#include <Utilities/GeneralUtils.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace NeuralAIv1Muscles
{
	bool IsFootOnRepairTrip(const HouseClass* pHouse, DWORD uid) noexcept;
	int CountActiveCommanderTransportOpsForV2(const HouseClass* pHouse) noexcept;
	int PutAshoreNowForV2(FootClass* pTransport, int groundZone = -1) noexcept;
	bool ReleaseStalledTransportForV2(HouseClass* pHouse, DWORD transUid, int idleFrames) noexcept;
	bool IsFootHeldStillForV2(const HouseClass* pHouse, const FootClass* pFoot, int minFrames) noexcept;
}

namespace NeuralAIv2
{
	namespace
	{
		constexpr uint16_t RoleBit(V2RoleId role) noexcept
		{
			return static_cast<uint16_t>(1u << static_cast<uint8_t>(role));
		}

		inline bool HealthBelowPercent(const TechnoClass* pTechno, int pct) noexcept
		{
			if (!pTechno)
				return false;

			const TechnoTypeClass* const pType = pTechno->GetTechnoType();
			const int maxHp = pType ? std::max(1, pType->Strength) : 1;
			return static_cast<int64_t>(pTechno->Health) * 100LL < static_cast<int64_t>(maxHp) * pct;
		}

		constexpr uint16_t GroundCombatRoles =
			RoleBit(V2RoleId::MBT)
			| RoleBit(V2RoleId::RaiderFast)
			| RoleBit(V2RoleId::AntiInfantry)
			| RoleBit(V2RoleId::AntiAir)
			| RoleBit(V2RoleId::ArtillerySiege)
			| RoleBit(V2RoleId::InfantryGarrison);

		constexpr uint16_t AssaultRoles = GroundCombatRoles | RoleBit(V2RoleId::SpecOpsEngSpy);
		constexpr uint16_t HarassRoles =
			RoleBit(V2RoleId::RaiderFast)
			| RoleBit(V2RoleId::MBT)
			| RoleBit(V2RoleId::AntiInfantry)
			| RoleBit(V2RoleId::InfantryGarrison)
			| RoleBit(V2RoleId::AirStrike);
		constexpr uint16_t DefendRoles =
			GroundCombatRoles
			| RoleBit(V2RoleId::NavalSurface)
			| RoleBit(V2RoleId::NavalSiege)
			| RoleBit(V2RoleId::SubASW)
			| RoleBit(V2RoleId::AirInterceptor);
		constexpr uint16_t RetreatRoles =
			GroundCombatRoles
			| RoleBit(V2RoleId::SpecOpsEngSpy)
			| RoleBit(V2RoleId::NavalSurface)
			| RoleBit(V2RoleId::NavalSiege)
			| RoleBit(V2RoleId::SubASW)
			| RoleBit(V2RoleId::AirStrike)
			| RoleBit(V2RoleId::AirInterceptor);
		constexpr uint16_t ScoutRoles =
			RoleBit(V2RoleId::RaiderFast)
			| RoleBit(V2RoleId::InfantryGarrison)
			| RoleBit(V2RoleId::SpecOpsEngSpy)
			| RoleBit(V2RoleId::SubASW)
			| RoleBit(V2RoleId::AirStrike)
			| RoleBit(V2RoleId::AirInterceptor);
		constexpr uint16_t NavalRoles =
			RoleBit(V2RoleId::NavalSurface)
			| RoleBit(V2RoleId::NavalSiege)
			| RoleBit(V2RoleId::SubASW);
		constexpr uint16_t AirRoles =
			RoleBit(V2RoleId::AirStrike)
			| RoleBit(V2RoleId::AirInterceptor);
		constexpr uint16_t ExpandRoles =
			RoleBit(V2RoleId::HarvesterMCV)
			| RoleBit(V2RoleId::MBT)
			| RoleBit(V2RoleId::AntiAir)
			| RoleBit(V2RoleId::InfantryGarrison);

		inline int ManhattanDist(CellStruct a, CellStruct b) noexcept
		{
			return std::abs(static_cast<int>(a.X) - static_cast<int>(b.X))
				+ std::abs(static_cast<int>(a.Y) - static_cast<int>(b.Y));
		}

		inline bool IsHostileHouse(const HouseClass* pHouse, const HouseClass* pOther) noexcept
		{
			return pHouse && pOther && pOther != pHouse && !pHouse->IsAlliedWith(pOther) && !pOther->IsNeutral();
		}

		bool HasHouseOrAllySensorV2(const HouseClass* pHouse, const CellClass* pCell, bool disguiseSensor) noexcept
		{
			if (!pHouse || !pCell)
				return false;

			if (pHouse->ArrayIndex >= 0 && pHouse->ArrayIndex < 0x18)
			{
				const unsigned int idx = static_cast<unsigned int>(pHouse->ArrayIndex);

				if (disguiseSensor ? pCell->DisguiseSensors_InclHouse(idx) : pCell->Sensors_InclHouse(idx))
					return true;
			}

			for (auto const pAlly : HouseClass::Array)
			{
				if (!pAlly || pAlly == pHouse || pAlly->Defeated || pAlly->IsNeutral()
					|| !pHouse->IsAlliedWith(pAlly) || pAlly->ArrayIndex < 0 || pAlly->ArrayIndex >= 0x18)
				{
					continue;
				}

				const unsigned int aIdx = static_cast<unsigned int>(pAlly->ArrayIndex);

				if (disguiseSensor ? pCell->DisguiseSensors_InclHouse(aIdx) : pCell->Sensors_InclHouse(aIdx))
					return true;
			}

			return false;
		}

		bool IsHostileTechnoHiddenV2(const HouseClass* pHouse, const TechnoClass* pTech) noexcept
		{
			if (!pHouse || !pTech)
				return true;

			const CellClass* const pCell = MapClass::Instance.TryGetCellAt(pTech->GetMapCoords());

			if (pTech->CloakState == CloakState::Cloaked && !HasHouseOrAllySensorV2(pHouse, pCell, false))
				return true;

			if (pTech->Disguised && !HasHouseOrAllySensorV2(pHouse, pCell, true))
				return true;

			return false;
		}

		inline bool IsFlyerFootV2(const FootClass* pFoot) noexcept
		{
			if (!pFoot)
				return false;

			if (pFoot->WhatAmI() == AbstractType::Aircraft)
				return true;

			auto const pType = pFoot->GetTechnoType();
			return pType && (pType->JumpJet || pType->ConsideredAircraft || pType->MovementZone == MovementZone::Fly);
		}

		inline bool IsSubterraneanFootV2(const FootClass* pFoot) noexcept
		{
			if (!pFoot)
				return false;

			auto const pType = pFoot->GetTechnoType();
			return pType && pType->MovementZone == MovementZone::Subterrannean;
		}

		inline bool IsTrueTeleporterTypeV2(const TechnoTypeClass* pType) noexcept
		{
			return pType && pType->Teleporter && pType->Locomotor == LocomotionClass::CLSIDs::Teleport;
		}

		inline bool IsSelfWaterCrosser(const TechnoTypeClass* pType) noexcept
		{
			if (!pType)
				return false;

			return pType->Naval
				|| pType->MovementZone == MovementZone::Amphibious
				|| pType->MovementZone == MovementZone::AmphibiousDestroyer
				|| pType->MovementZone == MovementZone::AmphibiousCrusher
				|| pType->MovementZone == MovementZone::Fly
				|| pType->SpeedType == SpeedType::Hover
				|| pType->SpeedType == SpeedType::Winged
				|| pType->JumpJet
				|| IsTrueTeleporterTypeV2(pType);
		}

		inline bool IsAmphibiousLandAndWaterV2(const TechnoTypeClass* pType) noexcept
		{
			if (!pType)
				return false;

			return pType->SpeedType == SpeedType::Amphibious
				|| pType->SpeedType == SpeedType::Hover
				|| pType->MovementZone == MovementZone::Amphibious
				|| pType->MovementZone == MovementZone::AmphibiousDestroyer
				|| pType->MovementZone == MovementZone::AmphibiousCrusher;
		}

		bool CanTechnoHitUnderwaterV2(const TechnoTypeClass* pType) noexcept
		{
			if (!pType)
				return false;

			auto hasUsableSlotWeapon = [&](int slot) -> bool
			{
				const WeaponTypeClass* const pW = pType->GetWeapon(slot, false).WeaponType;
				return pW != nullptr && !pW->NeverUse && !pW->Camera
					&& (GetEffectiveWeaponDamageV2(pW) > 0 || pW->Spawner);
			};

			switch (pType->NavalTargeting)
			{
			case NavalTargetingType::Underwater_Secondary:
			case NavalTargetingType::Organic_Secondary:
				return hasUsableSlotWeapon(1);
			case NavalTargetingType::SEAL_Special:
			{
				const bool hasC4 = pType->WhatAmI() == AbstractType::InfantryType
					&& static_cast<const InfantryTypeClass*>(pType)->C4;
				return hasUsableSlotWeapon(1) || hasC4;
			}
			case NavalTargetingType::Naval_Primary:
				return hasUsableSlotWeapon(0);
			case NavalTargetingType::Underwater_Only:
			case NavalTargetingType::Naval_All:
				return hasUsableSlotWeapon(0) || hasUsableSlotWeapon(1);
			case NavalTargetingType::Underwater_Never:
			case NavalTargetingType::Naval_None:
			default:
				return false;
			}
		}

		inline bool IsCoreHostileBuildingTypeV2(const BuildingTypeClass* pBldType) noexcept
		{
			if (!pBldType || pBldType->Insignificant || pBldType->InvisibleInGame)
				return false;

			return pBldType->ConstructionYard
				|| pBldType->Factory != AbstractType::None
				|| pBldType->Refinery
				|| pBldType->ResourceDestination
				|| pBldType->IsBaseDefense
				|| pBldType->SuperWeapon >= 0
				|| pBldType->SuperWeapon2 >= 0
				|| pBldType->PowerBonus > 0
				|| pBldType->TechLevel >= 0;
		}

		inline TechnoTypeClass* GetConvertSelfWaterCrosserTypeV2(const TechnoTypeClass* pType) noexcept
		{
			if (!pType)
				return nullptr;

			auto const pTypeExt = TechnoTypeExt::TryFetch(pType);

			if (!pTypeExt)
				return nullptr;

			TechnoTypeClass* const candidates[3] = {
				pTypeExt->Convert_Deploy.Get(),
				pTypeExt->Convert_Undeploy.Get(),
				pTypeExt->Convert_UniversalDeploy.Get()
			};

			for (TechnoTypeClass* const pAlt : candidates)
			{
				if (!pAlt || pAlt == pType || pAlt->WhatAmI() == AbstractType::BuildingType)
					continue;

				if (IsSelfWaterCrosser(pAlt))
					return pAlt;
			}

			return nullptr;
		}

		inline bool IsOrConvertsToSelfWaterCrosserV2(const TechnoTypeClass* pType) noexcept
		{
			return IsSelfWaterCrosser(pType) || GetConvertSelfWaterCrosserTypeV2(pType) != nullptr;
		}

		inline bool HasUndefeatedHostileV2(const HouseClass* pHouse) noexcept
		{
			if (!pHouse)
				return false;

			for (auto const pOther : HouseClass::Array)
			{
				if (!pOther || pOther == pHouse || pOther->Defeated || pOther->IsNeutral()
					|| pHouse->IsAlliedWith(pOther) || NeuralAI::IsSpectatorHouse(pOther)
					|| pOther->IsObserver() || pOther->IsInitiallyObserver())
				{
					continue;
				}

				return true;
			}

			return false;
		}

		inline bool IsRemnantHuntActiveV2(const HouseClass* pHouse, const V2SpatialGraph& graph) noexcept
		{
			if (!pHouse || pHouse->Buildings.Count < 3 || !HasUndefeatedHostileV2(pHouse))
				return false;

			// Never trigger endgame Remnant Hunt during early-game opening before any enemy base
			// has been destroyed or enough time/exploration has elapsed (prevents bloating early ScoutZone squads).
			const bool postOpeningEligible = (pHouse->TotalKilledBuildings >= 3)
				|| (Unsorted::CurrentFrame >= 7200 && graph.Intel.ExploredPctQ10 >= 410)
				|| (Unsorted::CurrentFrame >= 10800);

			if (!postOpeningEligible)
				return false;

			const uint8_t nCount = std::min<uint8_t>(graph.NodeCount, static_cast<uint8_t>(MAX_SPATIAL_NODES));
			bool anyNodeHasEnemyBld = false;

			for (uint8_t n = 0u; n < nCount; ++n)
			{
				if (graph.NodeStats[n].EnemyBuildingCost > 0)
				{
					anyNodeHasEnemyBld = true;
					break;
				}
			}

			if (!anyNodeHasEnemyBld)
				return true;

			for (auto const pBld : BuildingClass::Array)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type
					|| !IsHostileHouse(pHouse, pBld->Owner)
					|| !IsEnemyBuildingKnownToV2(pHouse, pBld))
				{
					continue;
				}

				if (IsCoreHostileBuildingTypeV2(pBld->Type))
					return false;
			}

			return true;
		}

		inline bool IsDeployerVehicle(const FootClass* pFoot) noexcept
		{
			if (!pFoot || pFoot->WhatAmI() != AbstractType::Unit)
				return false;

			auto const pUnit = static_cast<const UnitClass*>(pFoot);
			auto const pType = pUnit->Type;

			if (!pType || !pType->DeploysInto || pType->Harvester || pType->ResourceGatherer
				|| pType->Enslaves != nullptr || pType->DeploysInto->Insignificant
				|| pType->DeploysInto->InvisibleInGame)
			{
				return false;
			}

			if (pType->DeploysInto->ConstructionYard)
				return true;

			const auto* pW0 = pType->GetWeapon(0, false).WeaponType;
			const auto* pW1 = pType->GetWeapon(1, false).WeaponType;
			const bool hasWeapon = GetEffectiveWeaponDamageV2(pW0) > 0 || GetEffectiveWeaponDamageV2(pW1) > 0;
			return !hasWeapon;
		}

		inline bool IsWaterBuildingTypeV2(const BuildingTypeClass* pBldType) noexcept
		{
			return pBldType != nullptr
				&& (pBldType->Naval || pBldType->SpeedType == SpeedType::Float
					|| pBldType->MovementZone == MovementZone::Water);
		}

		inline bool IsWaterBuildingDeployerV2(const FootClass* pFoot) noexcept
		{
			if (!IsDeployerVehicle(pFoot))
				return false;

			auto const pUnit = static_cast<const UnitClass*>(pFoot);
			return pUnit->Type && IsWaterBuildingTypeV2(pUnit->Type->DeploysInto);
		}

		inline bool IsInfantryFactoryDeployerV2(const FootClass* pFoot) noexcept
		{
			if (!IsDeployerVehicle(pFoot))
				return false;

			auto const pUnit = static_cast<const UnitClass*>(pFoot);
			auto const pDep = pUnit->Type ? pUnit->Type->DeploysInto : nullptr;
			return pDep && pDep->Factory == AbstractType::InfantryType && !pDep->Naval
				&& !IsWaterBuildingTypeV2(pDep);
		}

		inline bool CanTechnoTypeShootAirV2(const TechnoTypeClass* pType) noexcept
		{
			if (!pType)
				return false;

			for (int slot = 0; slot < 2; ++slot)
			{
				const WeaponTypeClass* const pW = pType->GetWeapon(slot, false).WeaponType;

				if (GetEffectiveWeaponDamageV2(pW) > 0 && pW->Projectile && pW->Projectile->AA)
					return true;
			}

			return false;
		}

		int BuildingGroundZoneV2(const BuildingClass* pBld) noexcept
		{
			if (!pBld || !pBld->Type)
				return -1;

			const CellStruct cell = pBld->GetMapCoords();
			const int ownZone = MapClass::Instance.GetMovementZoneType(cell, MovementZone::Normal, pBld->OnBridge);

			if (ownZone > 1)
				return ownZone;

			const int width = std::max<int>(1, pBld->Type->GetFoundationWidth());
			const int height = std::max<int>(1, pBld->Type->GetFoundationHeight(false));

			for (int dy = -2; dy <= height + 1; ++dy)
			{
				for (int dx = -2; dx <= width + 1; ++dx)
				{
					if (dx >= 0 && dx < width && dy >= 0 && dy < height)
						continue;

					const CellStruct around {
						static_cast<short>(cell.X + dx),
						static_cast<short>(cell.Y + dy)
					};

					if (!MapClass::Instance.CoordinatesLegal(around))
						continue;

					const int zone = MapClass::Instance.GetMovementZoneType(around, MovementZone::Normal, false);

					if (zone > 1)
						return zone;
				}
			}

			return -1;
		}

		bool BuildingMatchesGroundZoneV2(const BuildingClass* pBld, int targetZone) noexcept
		{
			if (!pBld || !pBld->Type || targetZone <= 1)
				return false;

			const CellStruct cell = pBld->GetMapCoords();

			if (MapClass::Instance.GetMovementZoneType(cell, MovementZone::Normal, pBld->OnBridge) == targetZone)
				return true;

			const int width = std::max<int>(1, pBld->Type->GetFoundationWidth());
			const int height = std::max<int>(1, pBld->Type->GetFoundationHeight(false));

			for (int dy = -2; dy <= height + 1; ++dy)
			{
				for (int dx = -2; dx <= width + 1; ++dx)
				{
					if (dx >= 0 && dx < width && dy >= 0 && dy < height)
						continue;

					const CellStruct around {
						static_cast<short>(cell.X + dx),
						static_cast<short>(cell.Y + dy)
					};

					if (MapClass::Instance.CoordinatesLegal(around)
						&& MapClass::Instance.GetMovementZoneType(around, MovementZone::Normal, false) == targetZone)
					{
						return true;
					}
				}
			}

			return false;
		}

		bool IsFootSameGroundCellV2(const HouseClass* pHouse, const FootClass* pFoot, CellStruct targetCell,
			int normalFootZone, int normalGoalZone) noexcept
		{
			if (normalFootZone <= 1 || normalGoalZone <= 1 || normalFootZone == normalGoalZone)
				return true;

			if (pFoot)
			{
				if (auto const pType = pFoot->GetTechnoType())
				{
					const MovementZone mz = pType->MovementZone;

					if (mz != MovementZone::Normal && mz != MovementZone::Fly && mz != MovementZone::Water)
					{
						const bool footOnBridge = (mz != MovementZone::Subterrannean) && pFoot->OnBridge;
						const int ownZone = MapClass::Instance.GetMovementZoneType(pFoot->GetMapCoords(), mz, footOnBridge);

						if (ownZone > 1)
						{
							if (MapClass::Instance.CoordinatesLegal(targetCell)
								&& MapClass::Instance.GetMovementZoneType(targetCell, mz, false) == ownZone)
							{
								return true;
							}

							for (int dy = -1; dy <= 1; ++dy)
							{
								for (int dx = -1; dx <= 1; ++dx)
								{
									if (dx == 0 && dy == 0)
										continue;

									const CellStruct adj {
										static_cast<short>(targetCell.X + dx),
										static_cast<short>(targetCell.Y + dy)
									};

									if (MapClass::Instance.CoordinatesLegal(adj)
										&& MapClass::Instance.GetMovementZoneType(adj, mz, false) == ownZone)
									{
										return true;
									}
								}
							}
						}
					}
				}
			}

			return AreGroundZonesBridgeReachableV2(pHouse, normalFootZone, normalGoalZone);
		}

		bool BuildingMatchesFootGroundV2(const HouseClass* pHouse, const FootClass* pFoot,
			const BuildingClass* pBld, int normalFootZone) noexcept
		{
			if (!pBld || !pBld->Type)
				return false;

			if (normalFootZone <= 1 || BuildingMatchesGroundZoneV2(pBld, normalFootZone))
				return true;

			if (pFoot)
			{
				if (auto const pType = pFoot->GetTechnoType())
				{
					const MovementZone mz = pType->MovementZone;

					if (mz != MovementZone::Normal && mz != MovementZone::Fly && mz != MovementZone::Water)
					{
						const bool footOnBridge = (mz != MovementZone::Subterrannean) && pFoot->OnBridge;
						const int ownZone = MapClass::Instance.GetMovementZoneType(pFoot->GetMapCoords(), mz, footOnBridge);

						if (ownZone > 1)
						{
							const CellStruct cell = pBld->GetMapCoords();
							const bool bldOnBridge = (mz != MovementZone::Subterrannean) && pBld->OnBridge;

							if (MapClass::Instance.GetMovementZoneType(cell, mz, bldOnBridge) == ownZone)
								return true;

							const int width = std::max<int>(1, pBld->Type->GetFoundationWidth());
							const int height = std::max<int>(1, pBld->Type->GetFoundationHeight(false));

							for (int dy = -2; dy <= height + 1; ++dy)
							{
								for (int dx = -2; dx <= width + 1; ++dx)
								{
									if (dx >= 0 && dx < width && dy >= 0 && dy < height)
										continue;

									const CellStruct around {
										static_cast<short>(cell.X + dx),
										static_cast<short>(cell.Y + dy)
									};

									if (MapClass::Instance.CoordinatesLegal(around)
										&& MapClass::Instance.GetMovementZoneType(around, mz, false) == ownZone)
									{
										return true;
									}
								}
							}
						}
					}
				}
			}

			const int bldZone = BuildingGroundZoneV2(pBld);
			return bldZone <= 1 || AreGroundZonesBridgeReachableV2(pHouse, normalFootZone, bldZone);
		}

		inline bool IsEngineerEnteringOrCapturingV2(const InfantryClass* pInf) noexcept
		{
			return pInf
				&& (pInf->CurrentMission == Mission::Enter
					|| pInf->QueuedMission == Mission::Enter
					|| pInf->CurrentMission == Mission::Capture
					|| pInf->QueuedMission == Mission::Capture);
		}

		inline bool DeployerProvidesBuildRadiusV2(const UnitClass* pUnit) noexcept
		{
			if (!pUnit || !pUnit->Type || !pUnit->Type->DeploysInto)
				return false;

			auto const pDep = pUnit->Type->DeploysInto;
			return pDep->ConstructionYard || pDep->BaseNormal || BuildingTypeExt::IsAIBaseNormal(pDep);
		}

		bool HouseHasBuildHubInZoneV2(const HouseClass* pHouse, int zone) noexcept
		{
			if (!pHouse || zone <= 1)
				return false;

			for (auto const pBld : pHouse->Buildings)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type)
					continue;

				if (!pBld->Type->ConstructionYard && !pBld->Type->BaseNormal && !BuildingTypeExt::IsAIBaseNormal(pBld->Type))
					continue;

				if (MapClass::Instance.GetMovementZoneType(pBld->GetMapCoords(), MovementZone::Normal, pBld->OnBridge) == zone)
					return true;
			}

			return false;
		}

		bool HouseHasBarracksInZoneV2(const HouseClass* pHouse, int zone) noexcept
		{
			if (!pHouse || zone <= 1)
				return false;

			for (auto const pBld : pHouse->Buildings)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type)
					continue;

				if (pBld->Type->Factory != AbstractType::InfantryType || pBld->Type->Naval)
					continue;

				if (pBld->CurrentMission == Mission::Selling || pBld->QueuedMission == Mission::Selling)
					continue;

				if (BuildingMatchesGroundZoneV2(pBld, zone))
					return true;
			}

			return false;
		}

		bool NodeHasAllyBuildHubV2(const HouseClass* pHouse, const V2SpatialGraph& graph, uint8_t nodeId) noexcept
		{
			if (!pHouse || !GameModeOptionsClass::Instance.BuildOffAlly || nodeId >= graph.NodeCount)
				return false;

			if (graph.NodeStats[nodeId].AlliedPresenceVal <= 0)
				return false;

			const CellStruct nodeCell { graph.NodeMeta[nodeId].CellX, graph.NodeMeta[nodeId].CellY };
			const int nodeZone = graph.NodeMeta[nodeId].GroundZone;

			for (auto const pBld : BuildingClass::Array)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Owner || !pBld->Type)
					continue;

				if (pBld->Owner == pHouse || !pHouse->IsAlliedWith(pBld->Owner) || pBld->Owner->IsNeutral())
					continue;

				if (!pBld->Type->EligibileForAllyBuilding)
					continue;

				if (!pBld->Type->ConstructionYard && !pBld->Type->BaseNormal && !BuildingTypeExt::IsAIBaseNormal(pBld->Type))
					continue;

				const CellStruct bc = pBld->GetMapCoords();

				if (ManhattanDist(bc, nodeCell) > 16)
					continue;

				if (nodeZone > 1
					&& MapClass::Instance.GetMovementZoneType(bc, MovementZone::Normal, pBld->OnBridge) != nodeZone)
				{
					continue;
				}

				return true;
			}

			return false;
		}

		enum class V2EmptyOrderReason : uint8_t
		{
			InvalidContext = 0,
			NoTaskState = 1,
			EmptyRoleMask = 2,
			DuplicateTaskCooldown = 3,
			EmptyAnchorCell = 4,
			ReinforceNoRecruits = 5,
			NoUnitsRecruited = 6,
			AllAttachFailed = 7,
			SuperweaponDispatchFailed = 8,
			UnknownPrimitive = 9,
			AllMembersDetachedInDispatch = 10,
			Count = 11
		};

		constexpr const char* EmptyOrderReasonNameV2(V2EmptyOrderReason reason) noexcept
		{
			switch (reason)
			{
			case V2EmptyOrderReason::InvalidContext: return "invalid_ctx";
			case V2EmptyOrderReason::NoTaskState: return "no_state";
			case V2EmptyOrderReason::EmptyRoleMask: return "empty_role";
			case V2EmptyOrderReason::DuplicateTaskCooldown: return "dup_cd";
			case V2EmptyOrderReason::EmptyAnchorCell: return "empty_anchor";
			case V2EmptyOrderReason::ReinforceNoRecruits: return "reinf_empty";
			case V2EmptyOrderReason::NoUnitsRecruited: return "no_recruits";
			case V2EmptyOrderReason::AllAttachFailed: return "attach_fail";
			case V2EmptyOrderReason::SuperweaponDispatchFailed: return "sw_fail";
			case V2EmptyOrderReason::UnknownPrimitive: return "unknown_prim";
			case V2EmptyOrderReason::AllMembersDetachedInDispatch: return "detached_all";
			default: return "other";
			}
		}

		struct V2EmptyOrderHouseCounters
		{
			uint32_t TotalEmpty { 0u };
			uint32_t TotalIslandEmpty { 0u };
			uint32_t LoggedAtTotal { 0u };
			int32_t LastLogFrame { -10000 };
			std::array<std::array<uint32_t, static_cast<size_t>(V2EmptyOrderReason::Count)>, NUM_PRIMITIVES> ByPrimReason {};
			std::array<std::array<uint32_t, static_cast<size_t>(V2EmptyOrderReason::Count)>, NUM_PRIMITIVES> IslandByPrimReason {};
		};

		int32_t g_EmptyOrderMatchSerial = -1;
		std::array<V2EmptyOrderHouseCounters, MAX_HOUSES> g_EmptyOrderStats {};
		int32_t g_McvTimerMatchSerial = -1;
		std::unordered_map<DWORD, int32_t> g_McvUndeployedSinceFrame;
		std::unordered_map<DWORD, int32_t> g_LoadedTransIdleSinceFrame;
		std::unordered_map<uint32_t, int32_t> g_DefendQuietSinceFrame;
		int32_t g_GroundZoneAreaSerial = -1;
		std::unordered_map<int, int> g_GroundZoneLandCells;

		void ResetPrimitivesDiagnosticAndSafetyTimers(int32_t matchSerial) noexcept
		{
			g_EmptyOrderMatchSerial = matchSerial;
			g_EmptyOrderStats = {};
			g_McvTimerMatchSerial = matchSerial;
			g_McvUndeployedSinceFrame.clear();
			g_LoadedTransIdleSinceFrame.clear();
			g_DefendQuietSinceFrame.clear();
			g_GroundZoneAreaSerial = -1;
			g_GroundZoneLandCells.clear();
		}

		// Returns the cached passable land cell count of a Normal MovementZone (computed once per match).
		int GetGroundZoneLandCellsV2(int groundZone, int32_t matchSerial) noexcept
		{
			if (groundZone <= 1)
				return 0;

			if (g_GroundZoneAreaSerial != matchSerial || g_GroundZoneLandCells.empty())
			{
				g_GroundZoneAreaSerial = matchSerial;
				g_GroundZoneLandCells.clear();
				const LTRBStruct bounds = MapClass::Instance.MapCoordBounds;

				for (int32_t y = bounds.Top; y <= bounds.Bottom; ++y)
				{
					for (int32_t x = bounds.Left; x <= bounds.Right; ++x)
					{
						const CellStruct c { static_cast<short>(x), static_cast<short>(y) };

						if (!MapClass::Instance.IsWithinUsableArea(c, true))
							continue;

						const auto* const pCell = MapClass::Instance.TryGetCellAt(c);

						if (!pCell || pCell->LandType == LandType::Water || pCell->LandType == LandType::Rock
							|| pCell->LandType == LandType::Wall)
						{
							continue;
						}

						const int gz = MapClass::Instance.GetMovementZoneType(c, MovementZone::Normal, false);

						if (gz > 1)
							++g_GroundZoneLandCells[gz];
					}
				}
			}

			auto const it = g_GroundZoneLandCells.find(groundZone);
			return it != g_GroundZoneLandCells.end() ? it->second : 0;
		}

		// Proportional troop ceiling for small islands so ferry armadas never pack mini-islands solid.
		int GetIslandUnitCapacityV2(int targetZone, int32_t matchSerial, bool hasEnemyThreat) noexcept
		{
			const int landCells = GetGroundZoneLandCellsV2(targetZone, matchSerial);

			if (landCells <= 0 || landCells >= 260)
				return INT32_MAX;

			if (hasEnemyThreat)
				return std::clamp(landCells / 4, 4, 16);

			return std::clamp(landCells / 8, 2, 6);
		}

		// Counts live own non-naval ground combat units standing on targetZone plus in-flight
		// TransportOp units already bound for targetZone.
		int CountOwnGroundUnitsOnZoneV2(const HouseClass* pHouse, int targetZone) noexcept
		{
			if (!pHouse || targetZone <= 1)
				return 0;

			int count = 0;

			for (auto const pFoot : FootClass::Array)
			{
				if (!pFoot || pFoot->Owner != pHouse || !pFoot->IsAlive || pFoot->InLimbo)
					continue;

				if (pFoot->WhatAmI() == AbstractType::Aircraft)
					continue;

				auto const pType = pFoot->GetTechnoType();

				if (!pType || pType->Naval || pType->ResourceGatherer
					|| pType->Enslaves != nullptr || pFoot->SlaveOwner != nullptr)
				{
					continue;
				}

				if (pFoot->WhatAmI() == AbstractType::Unit)
				{
					auto const pUT = static_cast<const UnitClass*>(pFoot)->Type;

					if (pUT && (pUT->Harvester || pUT->Weeder))
						continue;
				}

				const int fz = MapClass::Instance.GetMovementZoneType(pFoot->GetMapCoords(), MovementZone::Normal, pFoot->OnBridge);

				if (fz == targetZone)
					++count;
			}

			if (auto const* const pState = GetHouseTaskStateConst(pHouse))
			{
				for (auto const& kv : pState->Leases.UnitLeases)
				{
					auto const& lease = kv.second;

					if (lease.Mode != V2LeaseMode::TransportOp || lease.AnchorCell == CellStruct::Empty)
						continue;

					const int az = MapClass::Instance.GetMovementZoneType(lease.AnchorCell, MovementZone::Normal, false);

					if (az == targetZone)
						++count;
				}
			}

			return count;
		}

		void RecordEmptyTacticalOrderV2(const HouseClass* pHouse, const V2SpatialGraph& graph,
			V2PrimitiveId primitive, uint8_t targetNodeId, V2EmptyOrderReason reason) noexcept
		{
			if (primitive == V2PrimitiveId::NoOp)
				return;

			if (g_EmptyOrderMatchSerial != graph.MatchSerial)
			{
				g_EmptyOrderMatchSerial = graph.MatchSerial;
				g_EmptyOrderStats = {};
			}

			const int32_t hSlot = pHouse ? pHouse->ArrayIndex : -1;

			if (hSlot < 0 || hSlot >= static_cast<int32_t>(MAX_HOUSES))
				return;

			const size_t pIdx = static_cast<size_t>(primitive);
			const size_t rIdx = static_cast<size_t>(reason);

			if (pIdx >= NUM_PRIMITIVES || rIdx >= static_cast<size_t>(V2EmptyOrderReason::Count))
				return;

			const bool isCrossIsland = targetNodeId > 0u
				&& targetNodeId < graph.NodeCount
				&& targetNodeId < MAX_SPATIAL_NODES
				&& graph.NodeMeta[targetNodeId].GroundZone > 1
				&& (graph.EdgeMatrix[0][targetNodeId] & (EdgeBit::SameGroundZone | EdgeBit::IntactBridge)) == 0u;

			auto& stats = g_EmptyOrderStats[static_cast<size_t>(hSlot)];
			stats.TotalEmpty++;
			stats.ByPrimReason[pIdx][rIdx]++;

			if (isCrossIsland)
			{
				stats.TotalIslandEmpty++;
				stats.IslandByPrimReason[pIdx][rIdx]++;
			}

			const int32_t now = Unsorted::CurrentFrame;

			if (stats.TotalEmpty > stats.LoggedAtTotal
				&& (now < stats.LastLogFrame || (now - stats.LastLogFrame) >= 3600))
			{
				stats.LastLogFrame = now;
				stats.LoggedAtTotal = stats.TotalEmpty;

				char buf[512] {};
				int pos = std::snprintf(buf, sizeof(buf),
					"[NeuralAIv2] H%d f=%d EmptyTacOrders total=%u island=%u:",
					hSlot, now, stats.TotalEmpty, stats.TotalIslandEmpty);

				for (size_t pi = 1u; pi < NUM_PRIMITIVES && pos > 0 && pos < 470; ++pi)
				{
					for (size_t ri = 0u; ri < static_cast<size_t>(V2EmptyOrderReason::Count) && pos > 0 && pos < 470; ++ri)
					{
						const uint32_t cnt = stats.ByPrimReason[pi][ri];

						if (cnt == 0u)
							continue;

						const uint32_t icnt = stats.IslandByPrimReason[pi][ri];
						const int wrote = std::snprintf(buf + pos, sizeof(buf) - static_cast<size_t>(pos),
							" P%u:%s=%u(%u)",
							static_cast<unsigned>(pi),
							EmptyOrderReasonNameV2(static_cast<V2EmptyOrderReason>(ri)),
							cnt, icnt);

						if (wrote <= 0)
							break;

						pos += wrote;
					}
				}

				Debug::Log("%s\n", buf);
			}
		}

		bool IsUnarmedCapturableTechBldV2(const BuildingTypeClass* pBldType) noexcept
		{
			if (!pBldType || !pBldType->Capturable || pBldType->IsBaseDefense)
				return false;

			const bool isTechLike = pBldType->Immune
				|| pBldType->ProduceCashAmount > 0
				|| pBldType->Hospital
				|| pBldType->Armory
				|| pBldType->TechLevel < 0;

			if (!isTechLike)
				return false;

			const auto* const pW0 = pBldType->GetWeapon(0, false).WeaponType;
			const auto* const pW1 = pBldType->GetWeapon(1, false).WeaponType;
			const bool hasDamageWeapon = GetEffectiveWeaponDamageV2(pW0) > 0 || GetEffectiveWeaponDamageV2(pW1) > 0;
			return !hasDamageWeapon;
		}

		bool HasHostileThreatNearCellV2(const HouseClass* pHouse, CellStruct cell, int radiusCells,
			bool includeAir = false, bool ignoreUnarmedCapturableTech = false) noexcept
		{
			if (!pHouse || cell == CellStruct::Empty)
				return false;

			for (auto const pEB : BuildingClass::Array)
			{
				if (!pEB || !pEB->IsAlive || pEB->InLimbo || !pEB->Type || pEB->Type->Insignificant
					|| pEB->Type->InvisibleInGame || !IsHostileHouse(pHouse, pEB->Owner)
					|| !IsEnemyBuildingKnownToV2(pHouse, pEB))
				{
					continue;
				}

				if (ignoreUnarmedCapturableTech && IsUnarmedCapturableTechBldV2(pEB->Type))
					continue;

				if (ManhattanDist(pEB->GetMapCoords(), cell) <= radiusCells)
					return true;
			}

			for (auto const pEF : FootClass::Array)
			{
				if (!pEF || !pEF->IsAlive || pEF->InLimbo
					|| (!includeAir && pEF->WhatAmI() == AbstractType::Aircraft)
					|| !IsHostileHouse(pHouse, pEF->Owner))
				{
					continue;
				}

				if (IsHostileTechnoHiddenV2(pHouse, pEF))
					continue;

				auto const pEType = pEF->GetTechnoType();

				if (!pEType || pEType->Insignificant)
					continue;

				const CellStruct ec = pEF->GetMapCoords();

				if (ManhattanDist(ec, cell) <= radiusCells && IsCellInSightOfV2(pHouse, ec))
					return true;
			}

			return false;
		}

		bool IsDefendNodeThreatenedV2(const HouseClass* pHouse, const V2SpatialGraph& graph,
			uint8_t nodeId, CellStruct nodeCell) noexcept
		{
			if (nodeId < graph.NodeCount && graph.NodeStats[nodeId].OwnUnderAttackUrgency > 0)
				return true;

			return HasHostileThreatNearCellV2(pHouse, nodeCell, 24, true, true);
		}

		bool NodeHasHostileCapturableTechOnlyV2(const HouseClass* pHouse, const V2SpatialGraph& graph,
			uint8_t nodeId, CellStruct nodeCell) noexcept
		{
			if (!pHouse || nodeId >= graph.NodeCount || nodeCell == CellStruct::Empty)
				return false;

			auto const& st = graph.NodeStats[nodeId];

			if (st.OwnUnderAttackUrgency > 0 || st.EnemyGroundArmyVal > 0 || st.EnemyAirVal > 0
				|| st.EnemyNavalVal > 0 || st.EnemyGroundDefVal > 0)
			{
				return false;
			}

			if (HasHostileThreatNearCellV2(pHouse, nodeCell, 24, true, true))
				return false;

			for (auto const pEB : BuildingClass::Array)
			{
				if (!pEB || !pEB->IsAlive || pEB->InLimbo || !pEB->Type
					|| pEB->Type->InvisibleInGame || !IsHostileHouse(pHouse, pEB->Owner)
					|| !IsEnemyBuildingKnownToV2(pHouse, pEB))
				{
					continue;
				}

				if (IsUnarmedCapturableTechBldV2(pEB->Type)
					&& ManhattanDist(pEB->GetMapCoords(), nodeCell) <= 20)
				{
					return true;
				}
			}

			return false;
		}

		size_t GetDefendNodeCapV2(const HouseClass* pHouse, const V2SpatialGraph& graph,
			uint8_t nodeId, CellStruct nodeCell, bool isUrgentThreat) noexcept
		{
			if (NodeHasHostileCapturableTechOnlyV2(pHouse, graph, nodeId, nodeCell))
				return 8u;

			if (!IsDefendNodeThreatenedV2(pHouse, graph, nodeId, nodeCell))
				return 12u;

			const bool noEnemyCombatAtNode = nodeId < graph.NodeCount
				&& nodeId < MAX_SPATIAL_NODES
				&& graph.NodeStats[nodeId].OwnUnderAttackUrgency == 0
				&& graph.NodeStats[nodeId].EnemyGroundArmyVal == 0
				&& graph.NodeStats[nodeId].EnemyAirVal == 0
				&& graph.NodeStats[nodeId].EnemyNavalVal == 0;

			if (noEnemyCombatAtNode && !isUrgentThreat)
				return 16u;

			return SIZE_MAX;
		}

		inline bool CanFootMeetDefendDistanceV2(bool defendHasThreat, bool isUrgentThreat,
			uint8_t targetNodeId, bool isReassignLease, int dist) noexcept
		{
			if (!defendHasThreat && dist > 40)
				return false;

			if (defendHasThreat && targetNodeId != 0u && !isUrgentThreat && dist > 75)
				return false;

			if (isReassignLease && !isUrgentThreat && dist > 45)
				return false;

			return true;
		}

		void ArmColonyBuildDirectiveV2(HouseClass* pHouse, uint16_t taskId, uint8_t targetNodeId,
			CellStruct anchorCell, int groundZone) noexcept
		{
			if (!pHouse || groundZone <= 1 || anchorCell == CellStruct::Empty)
				return;

			const V2SpatialGraph& graph = GetSpatialGraph(pHouse);
			const int homeZone = (graph.NodeCount > 0u) ? graph.NodeMeta[0].GroundZone : -1;
			const CellStruct homeAnchor = (graph.NodeCount > 0u)
				? CellStruct { graph.NodeMeta[0].CellX, graph.NodeMeta[0].CellY }
				: CellStruct::Empty;

			if (groundZone == homeZone
				&& homeAnchor != CellStruct::Empty
				&& ManhattanDist(anchorCell, homeAnchor) <= 18
				&& HouseHasBuildHubInZoneV2(pHouse, groundZone))
			{
				return;
			}

			uint8_t resolvedNodeId = targetNodeId;

			if ((resolvedNodeId == 0u || resolvedNodeId >= graph.NodeCount) && graph.NodeCount > 0u)
			{
				const uint8_t nearNode = FindNearestSpatialNode(graph, anchorCell);

				if (nearNode < graph.NodeCount)
					resolvedNodeId = nearNode;
			}

			const int now = Unsorted::CurrentFrame;
			ZoneBuildDirective colonyDir {};
			colonyDir.TaskId = taskId;
			colonyDir.TargetNodeId = resolvedNodeId;
			colonyDir.Kind = V2BuildDirectiveKind::ExpandBase;
			colonyDir.Priority = 4u;
			colonyDir.AnchorCell = anchorCell;
			colonyDir.GroundZone = groundZone;
			colonyDir.CreatedFrame = now;
			colonyDir.UntilFrame = now + 3600;
			colonyDir.BuildingsWanted = 6u;
			SetZoneBuildDirective(pHouse, colonyDir);
		}

		bool HouseHasUndeployedConYardMcvV2(const HouseClass* pHouse) noexcept
		{
			if (!pHouse)
				return false;

			for (auto const pUnit : UnitClass::Array)
			{
				if (pUnit && pUnit->Owner == pHouse && pUnit->IsAlive && !pUnit->InLimbo
					&& pUnit->Type && pUnit->Type->DeploysInto && pUnit->Type->DeploysInto->ConstructionYard)
				{
					return true;
				}
			}

			return false;
		}

		bool HouseBuildingQueueBusyV2(HouseClass* pHouse) noexcept
		{
			if (!pHouse)
				return false;

			FactoryClass* const pBldFac = pHouse->GetPrimaryFactory(AbstractType::BuildingType, false, BuildCat::DontCare);
			FactoryClass* const pDefFac = pHouse->GetPrimaryFactory(AbstractType::BuildingType, false, BuildCat::Combat);
			return (pBldFac && pBldFac->Object != nullptr) || (pDefFac && pDefFac->Object != nullptr);
		}

		BuildingClass* FindPackableNomadConYardV2(HouseClass* pHouse, const V2HouseRuntimeState* pState,
			const V2SpatialGraph& graph, CellStruct targetCell, int targetZone, bool checkTargetDistance) noexcept
		{
			if (!pHouse || !GameModeOptionsClass::Instance.MCVRedeploy || pHouse->ConYards.Count < 2)
				return nullptr;

			const int32_t now = Unsorted::CurrentFrame;

			if (pState && now >= pState->LastNomadPackFrame && (now - pState->LastNomadPackFrame) < 1800)
				return nullptr;

			if (HouseHasUndeployedConYardMcvV2(pHouse) || HouseBuildingQueueBusyV2(pHouse))
				return nullptr;

			if (checkTargetDistance && targetCell != CellStruct::Empty)
			{
				for (auto const pBld : pHouse->Buildings)
				{
					if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type)
						continue;

					const CellStruct bc = pBld->GetMapCoords();
					const int bz = MapClass::Instance.GetMovementZoneType(bc, MovementZone::Normal, pBld->OnBridge);

					if (targetZone > 1 && bz != targetZone)
						continue;

					if (pBld->Type->ConstructionYard && ManhattanDist(bc, targetCell) < 22)
						return nullptr;

					if ((pBld->Type->BaseNormal || BuildingTypeExt::IsAIBaseNormal(pBld->Type))
						&& ManhattanDist(bc, targetCell) <= 14)
					{
						return nullptr;
					}
				}
			}

			const CellStruct homeAnchor = graph.HomeAnchor;
			BuildingClass* pBest = nullptr;
			int32_t bestScore = INT32_MIN;
			DWORD bestUid = 0xFFFFFFFFu;

			for (int yi = 1; yi < pHouse->ConYards.Count; ++yi)
			{
				auto const pCy = pHouse->ConYards.GetItem(yi);

				if (!pCy || !pCy->IsAlive || pCy->InLimbo || !pCy->Type || !pCy->Type->ConstructionYard
					|| !pCy->Type->UndeploysInto || pCy->Type->ResourceGatherer || pCy->Type->Enslaves != nullptr)
				{
					continue;
				}

				if (pCy->CurrentMission == Mission::Construction || pCy->CurrentMission == Mission::Selling
					|| pCy->QueuedMission == Mission::Construction || pCy->QueuedMission == Mission::Selling)
				{
					continue;
				}

				// Never pack the sole standing ConYard of any owned faction/tech tree.
				if (pHouse->CountOwnedNow(pCy->Type) < 2)
					continue;

				if (pCy->HasBeenAttacked || HealthBelowPercent(pCy, 90))
					continue;

				const CellStruct cyc = pCy->GetMapCoords();

				if (homeAnchor != CellStruct::Empty && ManhattanDist(cyc, homeAnchor) <= 16)
					continue;

				if (HasHostileThreatNearCellV2(pHouse, cyc, 12))
					continue;

				const int cyZone = MapClass::Instance.GetMovementZoneType(cyc, MovementZone::Normal, pCy->OnBridge);
				int localStructs = 0;
				int localBuildHubs = 0;
				int localCore = 0;

				for (auto const pNear : pHouse->Buildings)
				{
					if (!pNear || pNear == pCy || !pNear->IsAlive || pNear->InLimbo || !pNear->Type
						|| pNear->Type->Insignificant || pNear->Type->InvisibleInGame)
					{
						continue;
					}

					const CellStruct nc = pNear->GetMapCoords();

					if (ManhattanDist(cyc, nc) > 18)
						continue;

					if (cyZone > 1 && MapClass::Instance.GetMovementZoneType(nc, MovementZone::Normal, pNear->OnBridge) != cyZone)
						continue;

					++localStructs;

					if (pNear->Type->BaseNormal || BuildingTypeExt::IsAIBaseNormal(pNear->Type))
						++localBuildHubs;

					if (pNear->Type->Refinery || pNear->Type->ResourceDestination
						|| pNear->Type->Factory != AbstractType::None || pNear->Type->IsBaseDefense)
					{
						++localCore;
					}
				}

				// Keep the ConYard until its outpost stands on its own with surviving build radius.
				if (localStructs < 4 || localBuildHubs < 1 || localCore < 2)
					continue;

				if (checkTargetDistance && targetCell != CellStruct::Empty && targetZone > 1 && cyZone > 1 && targetZone != cyZone)
				{
					auto const pMcvType = pCy->Type->UndeploysInto;

					if (!IsSelfWaterCrosser(pMcvType)
						&& !NeuralAIv1Muscles::CanHouseCarryNow(pHouse, pMcvType, cyc, targetCell))
					{
						continue;
					}
				}

				int32_t score = (homeAnchor != CellStruct::Empty) ? ManhattanDist(cyc, homeAnchor) * 10 : 0;

				if (targetCell != CellStruct::Empty)
					score -= ManhattanDist(cyc, targetCell) * 4;

				if (!pBest || score > bestScore || (score == bestScore && pCy->UniqueID < bestUid))
				{
					pBest = pCy;
					bestScore = score;
					bestUid = pCy->UniqueID;
				}
			}

			return pBest;
		}

		bool UndeployConYardToMcvV2(BuildingClass* pBld, CellStruct goalCoords) noexcept
		{
			if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || !pBld->Type->UndeploysInto
				|| pBld->Type->ResourceGatherer || pBld->Type->Enslaves != nullptr
				|| NeuralAI::IsCampaignRestricted(pBld->Owner))
			{
				return false;
			}

			if (pBld->CurrentMission == Mission::Construction || pBld->CurrentMission == Mission::Selling
				|| pBld->QueuedMission == Mission::Construction || pBld->QueuedMission == Mission::Selling)
			{
				return false;
			}

			const CellStruct bc = pBld->GetMapCoords();
			const int bZone = MapClass::Instance.GetMovementZoneType(bc, MovementZone::Normal, pBld->OnBridge);
			CellClass* pDestCell = nullptr;

			if (goalCoords != CellStruct::Empty && goalCoords != bc)
			{
				if (auto const pGC = MapClass::Instance.TryGetCellAt(goalCoords))
				{
					if (pGC->LandType != LandType::Water
						&& (bZone <= 1 || MapClass::Instance.GetMovementZoneType(goalCoords, MovementZone::Normal, false) == bZone))
					{
						pDestCell = pGC;
					}
				}
			}

			if (!pDestCell)
			{
				for (int dy = -3; dy <= 3 && !pDestCell; ++dy)
				{
					for (int dx = -3; dx <= 3 && !pDestCell; ++dx)
					{
						if (dx == 0 && dy == 0)
							continue;

						const CellStruct nc { static_cast<short>(bc.X + dx), static_cast<short>(bc.Y + dy) };

						if (auto const pNC = MapClass::Instance.TryGetCellAt(nc))
						{
							if (pNC->LandType != LandType::Water && !pNC->GetBuilding()
								&& (bZone <= 1 || MapClass::Instance.GetMovementZoneType(nc, MovementZone::Normal, false) == bZone))
							{
								pDestCell = pNC;
							}
						}
					}
				}
			}

			if (!pDestCell)
				pDestCell = pBld->GetCell();

			if (!pDestCell)
				return false;

			pBld->SetArchiveTarget(pDestCell);
			pBld->Sell(1);
			return true;
		}

		bool CanDeployMcvFootprintAtV2(const HouseClass* pHouse, const FootClass* pFoot,
			const BuildingTypeClass* pBldType, CellStruct centerCell) noexcept
		{
			if (!pHouse || !pFoot || !pBldType)
				return false;

			const bool waterBld = IsWaterBuildingTypeV2(pBldType);
			const CellStruct curCell = pFoot->GetMapCoords();

			// Exact YR UnitClass::TryToDeploy foundation offset (matches FindDeployFoundationNear).
			const int w = std::max<int>(1, pBldType->GetFoundationWidth());
			const int h = std::max<int>(1, pBldType->GetFoundationHeight(false));
			const CellStruct deployOffset = (w > 2 || h > 2) ? CellStruct { -1, -1 } : CellStruct { 0, 0 };
			const CellStruct topLeft {
				static_cast<short>(centerCell.X + deployOffset.X),
				static_cast<short>(centerCell.Y + deployOffset.Y)
			};

			if (!MapClass::Instance.CoordinatesLegal(centerCell) || !MapClass::Instance.CoordinatesLegal(topLeft))
				return false;

			auto const pCenterMapCell = MapClass::Instance.TryGetCellAt(centerCell);

			if (!pCenterMapCell)
				return false;

			if (centerCell != curCell && pFoot->WhatAmI() == AbstractType::Unit)
			{
				auto const pUnitType = static_cast<const UnitClass*>(pFoot)->Type;

				if (pUnitType && !pCenterMapCell->IsClearToMove(
					pUnitType->SpeedType, false, false, -1, pUnitType->MovementZone, -1, false))
				{
					return false;
				}
			}

			const int baseLevel = pCenterMapCell->Level;
			bool hasFriendlyScatterable = false;

			for (auto pFoundCell = pBldType->GetFoundationData(true);
				pFoundCell && *pFoundCell != CellStruct { 0x7FFF, 0x7FFF };
				++pFoundCell)
			{
				const CellStruct c {
					static_cast<short>(topLeft.X + pFoundCell->X),
					static_cast<short>(topLeft.Y + pFoundCell->Y)
				};

				if (!MapClass::Instance.IsWithinUsableArea(c, true))
					return false;

				auto const pCell = MapClass::Instance.TryGetCellAt(c);

				if (!pCell || pCell->SlopeIndex != 0 || pCell->Level != baseLevel
					|| pCell->OverlayTypeIndex >= 0 || pCell->ContainsBridge()
					|| pCell->GetBuilding() || pCell->GetContainedTiberiumValue() > 0)
				{
					return false;
				}

				if (waterBld)
				{
					if (pCell->LandType != LandType::Water || !NeuralAIv1Muscles::IsUsefulWaterCellForV2(c))
						return false;
				}
				else if (pCell->LandType != LandType::Clear && pCell->LandType != LandType::Road
					&& pCell->LandType != LandType::Rough)
				{
					return false;
				}

				for (auto pObj = pCell->FirstObject; pObj; pObj = pObj->NextObject)
				{
					if (pObj == pFoot)
						continue;

					if (pObj->WhatAmI() == AbstractType::Building
						|| pObj->WhatAmI() == AbstractType::Terrain)
					{
						return false;
					}

					if (auto const pOtherUnit = abstract_cast<UnitClass*>(pObj))
					{
						if (pOtherUnit->Owner != pHouse || !pOtherUnit->Type
							|| pOtherUnit->Type->DeploysInto != nullptr
							|| pOtherUnit->Type->Harvester
							|| pOtherUnit->Type->ResourceGatherer
							|| pOtherUnit->Type->Passengers > 0)
						{
							return false;
						}

						hasFriendlyScatterable = true;
					}
					else if (auto const pOtherFoot = abstract_cast<FootClass*>(pObj))
					{
						if (pOtherFoot->Owner != pHouse && !pHouse->IsAlliedWith(pOtherFoot->Owner))
							return false;

						hasFriendlyScatterable = true;
					}
				}
			}

			if (!hasFriendlyScatterable && pFoot->WhatAmI() == AbstractType::Unit)
			{
				UnitExt::Deployer = const_cast<UnitClass*>(static_cast<const UnitClass*>(pFoot));
				const bool engineOk = const_cast<BuildingTypeClass*>(pBldType)->CanCreateHere(
					topLeft, const_cast<HouseClass*>(pHouse));
				UnitExt::Deployer = nullptr;

				if (!engineOk)
					return false;
			}

			return true;
		}

		int ResolveGroundZoneNearV2(CellStruct cell, CellStruct& outGroundCell, int maxRadius = 4) noexcept
		{
			outGroundCell = cell;

			if (cell == CellStruct::Empty)
				return -1;

			const int directZone = MapClass::Instance.GetMovementZoneType(cell, MovementZone::Normal, false);

			if (directZone > 1)
				return directZone;

			for (int r = 1; r <= maxRadius; ++r)
			{
				for (int dy = -r; dy <= r; ++dy)
				{
					for (int dx = -r; dx <= r; ++dx)
					{
						if (std::abs(dx) != r && std::abs(dy) != r)
							continue;

						const CellStruct cand {
							static_cast<short>(cell.X + dx),
							static_cast<short>(cell.Y + dy)
						};

						if (!MapClass::Instance.IsWithinUsableArea(cand, true))
							continue;

						const int z = MapClass::Instance.GetMovementZoneType(cand, MovementZone::Normal, false);

						if (z > 1)
						{
							outGroundCell = cand;
							return z;
						}
					}
				}
			}

			return directZone;
		}

		CellStruct FindValidMcvDeployCellNearV2(const HouseClass* pHouse, const FootClass* pFoot,
			CellStruct anchor, CellStruct excludeCell = CellStruct::Empty) noexcept
		{
			if (!pHouse || !pFoot || pFoot->WhatAmI() != AbstractType::Unit || anchor == CellStruct::Empty)
				return anchor;

			auto const pUnit = static_cast<const UnitClass*>(pFoot);
			auto const pCyType = pUnit->Type ? pUnit->Type->DeploysInto : nullptr;

			if (!pCyType)
				return anchor;

			const CellStruct cur = pFoot->GetMapCoords();
			const bool waterBld = IsWaterBuildingTypeV2(pCyType);

			if (waterBld)
			{
				const MovementZone mz = pUnit->Type->MovementZone;
				const int curZone = MapClass::Instance.GetMovementZoneType(cur, mz, pFoot->OnBridge);

				auto tooCloseToSameWaterBld = [&](CellStruct cand) -> bool
				{
					for (auto const pOwnB : pHouse->Buildings)
					{
						if (pOwnB && pOwnB->IsAlive && !pOwnB->InLimbo && pOwnB->Type == pCyType
							&& ManhattanDist(pOwnB->GetMapCoords(), cand) < 6)
						{
							return true;
						}
					}

					return false;
				};

				if (cur != excludeCell && ManhattanDist(cur, anchor) <= 12
					&& !HasHostileThreatNearCellV2(pHouse, cur, 10)
					&& !tooCloseToSameWaterBld(cur)
					&& CanDeployMcvFootprintAtV2(pHouse, pFoot, pCyType, cur))
				{
					return cur;
				}

				auto searchWaterAround = [&](CellStruct origin, int maxRing, bool preferSafeSpread) -> CellStruct
				{
					for (int r = 0; r <= maxRing; ++r)
					{
						for (int dy = -r; dy <= r; ++dy)
						{
							for (int dx = -r; dx <= r; ++dx)
							{
								if (r > 0 && std::abs(dx) != r && std::abs(dy) != r)
									continue;

								const CellStruct cand {
									static_cast<short>(origin.X + dx),
									static_cast<short>(origin.Y + dy)
								};

								if (cand == excludeCell || !MapClass::Instance.IsWithinUsableArea(cand, true))
									continue;

								if (curZone > 1
									&& MapClass::Instance.GetMovementZoneType(cand, mz, false) != curZone)
								{
									continue;
								}

								if (!CanDeployMcvFootprintAtV2(pHouse, pFoot, pCyType, cand))
									continue;

								if (preferSafeSpread
									&& (HasHostileThreatNearCellV2(pHouse, cand, 10) || tooCloseToSameWaterBld(cand)))
								{
									continue;
								}

								return cand;
							}
						}
					}

					return CellStruct::Empty;
				};

				const CellStruct safeAnchor = searchWaterAround(anchor, 18, true);

				if (safeAnchor != CellStruct::Empty)
					return safeAnchor;

				const CellStruct anyAnchor = searchWaterAround(anchor, 18, false);

				if (anyAnchor != CellStruct::Empty)
					return anyAnchor;

				const CellStruct nearCur = searchWaterAround(cur, 18, false);

				if (nearCur != CellStruct::Empty)
					return nearCur;

				return CellStruct::Empty;
			}

			CellStruct groundAnchor = anchor;
			const int anchorZone = ResolveGroundZoneNearV2(anchor, groundAnchor);
			const int curZone = MapClass::Instance.GetMovementZoneType(cur, MovementZone::Normal, pFoot->OnBridge);
			const bool crossWaterTarget = anchorZone > 1 && curZone > 1 && anchorZone != curZone;

			if (!crossWaterTarget && cur != excludeCell && (anchorZone <= 1 || curZone == anchorZone)
				&& ManhattanDist(cur, groundAnchor) <= 10
				&& CanDeployMcvFootprintAtV2(pHouse, pFoot, pCyType, cur))
			{
				return cur;
			}

			auto searchAround = [&](CellStruct origin, int requiredZone, int maxRing) -> CellStruct
			{
				for (int r = 0; r <= maxRing; ++r)
				{
					for (int dy = -r; dy <= r; ++dy)
					{
						for (int dx = -r; dx <= r; ++dx)
						{
							if (r > 0 && std::abs(dx) != r && std::abs(dy) != r)
								continue;

							const CellStruct cand {
								static_cast<short>(origin.X + dx),
								static_cast<short>(origin.Y + dy)
							};

							if (cand == excludeCell || !MapClass::Instance.IsWithinUsableArea(cand, true))
								continue;

							if (requiredZone > 1
								&& MapClass::Instance.GetMovementZoneType(cand, MovementZone::Normal, false) != requiredZone)
							{
								continue;
							}

							if (CanDeployMcvFootprintAtV2(pHouse, pFoot, pCyType, cand))
								return cand;
						}
					}
				}

				return CellStruct::Empty;
			};

			const CellStruct nearAnchor = searchAround(groundAnchor, anchorZone, crossWaterTarget ? 20 : 18);

			if (nearAnchor != CellStruct::Empty)
				return nearAnchor;

			// Never fall back to home landmass (curZone) when the target is on another island:
			// return groundAnchor on the destination island so RequestCommanderTransport still ferries the MCV across!
			if (crossWaterTarget)
				return groundAnchor;

			if (curZone > 1)
			{
				const CellStruct nearCur = searchAround(cur, curZone, 24);

				if (nearCur != CellStruct::Empty)
					return nearCur;
			}

			const CellStruct wideAnchor = searchAround(groundAnchor, anchorZone, 26);

			if (wideAnchor != CellStruct::Empty)
				return wideAnchor;

			return CellStruct::Empty;
		}

		// A build-radius MCV set down on an uncolonized island unfolds on the nearest valid foundation
		// within 12 cells of where it landed instead of trekking to the node centre (Empty when none).
		CellStruct FindLandedColonyDeployCellV2(const HouseClass* pHouse, const FootClass* pFoot, int landedZone) noexcept
		{
			if (!pHouse || !pFoot || !IsDeployerVehicle(pFoot) || IsWaterBuildingDeployerV2(pFoot))
				return CellStruct::Empty;

			auto const pUnit = static_cast<const UnitClass*>(pFoot);

			if (!DeployerProvidesBuildRadiusV2(pUnit) || !pUnit->Type || !pUnit->Type->DeploysInto)
				return CellStruct::Empty;

			const CellStruct landedAt = pFoot->GetMapCoords();
			const int zone = landedZone > 1
				? landedZone
				: MapClass::Instance.GetMovementZoneType(landedAt, MovementZone::Normal, pFoot->OnBridge);

			if (zone <= 1 || HouseHasBuildHubInZoneV2(pHouse, zone))
				return CellStruct::Empty;

			const CellStruct spot = FindValidMcvDeployCellNearV2(pHouse, pFoot, landedAt);

			if (spot == CellStruct::Empty || ManhattanDist(spot, landedAt) > 12
				|| MapClass::Instance.GetMovementZoneType(spot, MovementZone::Normal, false) != zone
				|| !CanDeployMcvFootprintAtV2(pHouse, pFoot, pUnit->Type->DeploysInto, spot))
			{
				return CellStruct::Empty;
			}

			return spot;
		}

		bool TryUnpackDeployerV2(HouseClass* pHouse, UnitClass* pUnit) noexcept
		{
			if (!pHouse || !pUnit || !pUnit->IsAlive || pUnit->InLimbo || !pUnit->Type || !pUnit->Type->DeploysInto)
				return false;

			if (pUnit->IsDeploying)
				return true;

			auto const pCyType = pUnit->Type->DeploysInto;
			const int w = std::max<int>(1, pCyType->GetFoundationWidth());
			const int h = std::max<int>(1, pCyType->GetFoundationHeight(false));
			const CellStruct deployOffset = (w > 2 || h > 2) ? CellStruct { -1, -1 } : CellStruct { 0, 0 };
			const CellStruct here = pUnit->GetMapCoords();

			// Ask idle friendly non-harvester/non-deployer escorts standing on the foundation to step aside.
			for (auto pFoundCell = pCyType->GetFoundationData(true);
				pFoundCell && *pFoundCell != CellStruct { 0x7FFF, 0x7FFF };
				++pFoundCell)
			{
				const CellStruct fc {
					static_cast<short>(here.X + deployOffset.X + pFoundCell->X),
					static_cast<short>(here.Y + deployOffset.Y + pFoundCell->Y)
				};

				auto const pCell = MapClass::Instance.TryGetCellAt(fc);

				if (!pCell)
					continue;

				for (auto pObj = pCell->FirstObject; pObj; pObj = pObj->NextObject)
				{
					auto const pOther = abstract_cast<FootClass*>(pObj);

					if (!pOther || pOther == pUnit || !pOther->IsAlive || pOther->InLimbo)
						continue;

					if (pOther->Owner != pHouse && !pHouse->IsAlliedWith(pOther->Owner))
						continue;

					if (pOther->CurrentMission == Mission::Move)
						continue;

					if (auto const pOtherUnit = abstract_cast<UnitClass*>(pOther))
					{
						if (pOtherUnit->Type && (pOtherUnit->Type->Harvester || pOtherUnit->Type->ResourceGatherer))
							continue;

						if (pOtherUnit->Type && pOtherUnit->Type->DeploysInto != nullptr && pOtherUnit->UniqueID <= pUnit->UniqueID)
							continue;
					}

					pOther->Scatter(CoordStruct::Empty, true, false);
				}
			}

			if (!UnitExt::CanDeployIntoBuilding(pUnit))
				return false;

			// Exact engine-safe deploy sequence (UnitClass::TryToDeploy aborts if Destination != nullptr).
			const bool hadDest = (pUnit->Destination != nullptr);
			pUnit->SetDestination(nullptr, true);
			pUnit->ClearNavigationList();
			pUnit->SetTarget(nullptr);

			if (pUnit->CurrentMission != Mission::Unload)
			{
				pUnit->QueueMission(Mission::Unload, true);
			}
			else if (hadDest && !pUnit->IsDeploying)
			{
				pUnit->MissionStatus = 0;
			}

			return true;
		}

		void GuideAndDeployMcvOnSameLandmassV2(HouseClass* pHouse, UnitClass* pUnit,
			CellStruct anchorCell, uint16_t taskId, uint8_t targetNodeId) noexcept
		{
			if (!pHouse || !pUnit || !pUnit->IsAlive || pUnit->InLimbo || !pUnit->Type || !pUnit->Type->DeploysInto)
				return;

			const CellStruct here = pUnit->GetMapCoords();
			const bool waterBld = IsWaterBuildingDeployerV2(pUnit);
			const int mcvZone = waterBld
				? -1
				: MapClass::Instance.GetMovementZoneType(here, MovementZone::Normal, pUnit->OnBridge);
			const bool providesBuildRadius = DeployerProvidesBuildRadiusV2(pUnit);

			if (pUnit->IsDeploying)
			{
				if (providesBuildRadius && !waterBld)
					ArmColonyBuildDirectiveV2(pHouse, taskId, targetNodeId, here, mcvZone);

				return;
			}

			if (pUnit->CurrentMission == Mission::Unload && pUnit->Destination == nullptr)
			{
				if (providesBuildRadius && !waterBld)
					ArmColonyBuildDirectiveV2(pHouse, taskId, targetNodeId, here, mcvZone);

				return;
			}

			const CellStruct goal = (anchorCell != CellStruct::Empty) ? anchorCell : here;

			if (waterBld)
			{
				if (ManhattanDist(here, goal) <= 14
					&& CanDeployMcvFootprintAtV2(pHouse, pUnit, pUnit->Type->DeploysInto, here)
					&& TryUnpackDeployerV2(pHouse, pUnit))
				{
					return;
				}

				CellStruct deploySpot = FindValidMcvDeployCellNearV2(pHouse, pUnit, goal);

				if (deploySpot == CellStruct::Empty)
					return;

				if (here == deploySpot || (ManhattanDist(here, deploySpot) <= 1 && pUnit->CurrentMission != Mission::Move))
				{
					if (TryUnpackDeployerV2(pHouse, pUnit))
						return;

					const CellStruct altSpot = FindValidMcvDeployCellNearV2(pHouse, pUnit, goal, here);

					if (altSpot != CellStruct::Empty && altSpot != here)
						deploySpot = altSpot;
				}

				if (deploySpot != CellStruct::Empty && deploySpot != here)
				{
					const CellStruct curDest = pUnit->Destination
						? CellClass::Coord2Cell(pUnit->Destination->GetCoords())
						: CellStruct::Empty;
					const bool alreadyHeadingThere = (pUnit->CurrentMission == Mission::Move || pUnit->QueuedMission == Mission::Move)
						&& curDest != CellStruct::Empty && ManhattanDist(curDest, deploySpot) <= 4;

					if (!alreadyHeadingThere)
					{
						if (CellClass* const pDeployCell = MapClass::Instance.TryGetCellAt(deploySpot))
						{
							V2SyncArchiveTarget(pUnit, deploySpot);
							NeuralAIv1Muscles::IssueMoveOrder(pUnit, pDeployCell, 1);
						}
					}
				}

				return;
			}

			const int goalZone = MapClass::Instance.GetMovementZoneType(goal, MovementZone::Normal, false);
			const CellStruct searchAnchor = (mcvZone > 1 && goalZone == mcvZone) ? goal : here;

			// If already close to the target (or standing on a clean foundation on a newly colonized island), try unpacking immediately.
			const bool onUncolonizedIsland = (providesBuildRadius && mcvZone > 1 && !HouseHasBuildHubInZoneV2(pHouse, mcvZone));

			if ((ManhattanDist(here, searchAnchor) <= 10 || (onUncolonizedIsland && ManhattanDist(here, searchAnchor) > 28))
				&& TryUnpackDeployerV2(pHouse, pUnit))
			{
				if (providesBuildRadius)
					ArmColonyBuildDirectiveV2(pHouse, taskId, targetNodeId, here, mcvZone);

				return;
			}

			CellStruct deploySpot = FindValidMcvDeployCellNearV2(pHouse, pUnit, searchAnchor);

			if (deploySpot == CellStruct::Empty)
				deploySpot = FindValidMcvDeployCellNearV2(pHouse, pUnit, here);

			if (deploySpot != CellStruct::Empty
				&& (here == deploySpot || (ManhattanDist(here, deploySpot) <= 2 && pUnit->CurrentMission != Mission::Move)))
			{
				if (TryUnpackDeployerV2(pHouse, pUnit))
				{
					if (providesBuildRadius)
						ArmColonyBuildDirectiveV2(pHouse, taskId, targetNodeId, here, mcvZone);

					return;
				}

				// Engine refused the current cell or the MCV stopped short beside a blocked cell:
				// step to an alternative valid foundation cell nearby so it never loops on a blocked cell.
				CellStruct altSpot = FindValidMcvDeployCellNearV2(pHouse, pUnit, searchAnchor, deploySpot);

				if (altSpot == CellStruct::Empty || altSpot == here || altSpot == deploySpot)
					altSpot = FindValidMcvDeployCellNearV2(pHouse, pUnit, here, here);

				if (altSpot != CellStruct::Empty && altSpot != here)
					deploySpot = altSpot;
			}

			if (deploySpot != CellStruct::Empty && deploySpot != here)
			{
				const int totalDist = ManhattanDist(here, deploySpot);
				CellClass* pHopCell = (totalDist > 28)
					? NeuralAIv1Muscles::GetGroundRouteHopForV2(pUnit, deploySpot, 24)
					: nullptr;
				CellClass* const pMoveCell = pHopCell ? pHopCell : MapClass::Instance.TryGetCellAt(deploySpot);

				if (pMoveCell)
				{
					const CellStruct stepCoords = pMoveCell->MapCoords;
					const CellStruct curDest = pUnit->Destination
						? CellClass::Coord2Cell(pUnit->Destination->GetCoords())
						: CellStruct::Empty;
					const bool movingNow = (pUnit->CurrentMission == Mission::Move || pUnit->QueuedMission == Mission::Move)
						&& curDest != CellStruct::Empty;
					const bool keepCurrentLeg = movingNow
						&& (ManhattanDist(curDest, deploySpot) <= 4
							|| ManhattanDist(curDest, stepCoords) <= 6
							|| (ManhattanDist(here, curDest) > 4
								&& ManhattanDist(here, curDest) <= 30
								&& ManhattanDist(curDest, deploySpot) + 4 < totalDist));

					if (!keepCurrentLeg)
					{
						if (providesBuildRadius)
							ArmColonyBuildDirectiveV2(pHouse, taskId, targetNodeId, deploySpot, mcvZone);

						SetUnitLeaseRouteHop(pHouse, pUnit->UniqueID, stepCoords);
						V2SyncArchiveTarget(pUnit, deploySpot);
						NeuralAIv1Muscles::IssueMoveOrder(pUnit, pMoveCell, 1);
					}
				}
			}
		}

		inline bool IsHarvesterUnit(const FootClass* pFoot) noexcept
		{
			if (!pFoot || pFoot->WhatAmI() != AbstractType::Unit)
				return false;

			auto const pUnit = static_cast<const UnitClass*>(pFoot);
			return pUnit->Type && (pUnit->Type->Harvester || pUnit->Type->Weeder
				|| pUnit->Type->ResourceGatherer || pUnit->Type->Enslaves != nullptr);
		}

		inline bool IsSurfaceNavalSiegeShipV2(const TechnoTypeClass* pType) noexcept
		{
			if (!pType || pType->WhatAmI() != AbstractType::UnitType)
				return false;

			auto const pUT = static_cast<const UnitTypeClass*>(pType);

			if (!pUT->Naval || pUT->Underwater || pUT->Insignificant || pUT->Immune || pUT->Passengers > 0)
				return false;

			const WeaponTypeClass* const pPrimary = pUT->GetWeapon(0, false).WeaponType;

			if (pUT->Spawns != nullptr && pPrimary && pPrimary->Spawner)
				return true;

			if (pUT->LandTargeting == LandTargetingType::Land_Not_OK)
				return false;

			for (int slot = 0; slot < 2; ++slot)
			{
				if (pUT->LandTargeting == LandTargetingType::Land_Secondary && slot == 0)
					continue;

				const WeaponTypeClass* const pW = pUT->GetWeapon(slot, false).WeaponType;

				if (!pW || GetEffectiveWeaponDamageV2(pW) <= 1)
					continue;

				if (pW->Projectile && pW->Projectile->AA && !pW->Projectile->AG)
					continue;

				if (pW->Range >= 10 * Unsorted::LeptonsPerCell)
					return true;
			}

			return false;
		}

		// Returns true when a passenger-capable unit should be withheld from general combat sweeps:
		// unarmed APCs, water/air/sub transports, Carryalls, and currently loaded armed IFVs stay
		// withheld, while EMPTY armed ground combat IFVs (e.g. HTK Flak Track) fight normally.
		inline bool IsNonCombatTransportForSweepV2(const FootClass* pFoot, const TechnoTypeClass* pType) noexcept
		{
			if (!pFoot || !pType)
				return true;

			if (GetCachedRoleId(pType) == V2RoleId::TransportCarryall)
				return true;

			if (pType->Passengers <= 0 || pType->OpenTopped || pType->Gunner
				|| NeuralAIv1Muscles::HasNoManualTransportTags(pType))
			{
				return false;
			}

			if (pFoot->Passengers.NumPassengers > 0)
				return true;

			if (pType->Naval || NeuralAIv1Muscles::IsWaterOrAirPassengerTransportTypeForV2(pType))
				return true;

			for (int slot = 0; slot < 2; ++slot)
			{
				const WeaponTypeClass* const pW = pType->GetWeapon(slot, false).WeaponType;

				if (pW && !pW->NeverUse && !pW->Camera && !pW->Suicide
					&& GetEffectiveWeaponDamageV2(pW) > 1)
				{
					return false;
				}
			}

			return true;
		}

		inline bool IsClosedAssaultTransportTypeV2(const TechnoTypeClass* pType) noexcept
		{
			if (!pType || pType->OpenTopped || pType->Gunner || pType->Passengers <= 0 || pType->Naval)
				return false;

			if (NeuralAIv1Muscles::HasNoManualTransportTags(pType))
				return false;

			if (auto const pTypeExt = TechnoTypeExt::TryFetch(const_cast<TechnoTypeClass*>(pType)))
			{
				if (pTypeExt->NoManualUnload.Get(false) || pTypeExt->Carryall.Get())
					return false;
			}

			return true;
		}

		inline bool IsLoadedAssaultTransportV2(const HouseClass* pHouse, const FootClass* pFoot) noexcept
		{
			if (!pFoot || !pFoot->IsAlive || pFoot->InLimbo || pFoot->Passengers.NumPassengers <= 0)
				return false;

			auto const pType = pFoot->GetTechnoType();

			if (!IsClosedAssaultTransportTypeV2(pType))
				return false;

			if (IsDeployerVehicle(pFoot) || IsHarvesterUnit(pFoot))
				return false;

			const auto* const pState = GetHouseTaskStateConst(pHouse);
			int infCount = 0;

			for (FootClass* pPass = pFoot->Passengers.GetFirstPassenger();
				pPass != nullptr;
				pPass = abstract_cast<FootClass*>(pPass->NextObject))
			{
				if (pPass->WhatAmI() != AbstractType::Infantry)
					return false;

				if (pState)
				{
					if (auto const* pPassLease = FindUnitLeaseConst(*pState, pPass->UniqueID))
					{
						if (pPassLease->Mode == V2LeaseMode::TransportOp)
							return false;
					}
				}

				++infCount;
			}

			return infCount > 0;
		}

		void InspectLoadedTransportPassengersV2(const FootClass* pFoot,
			bool& outHasEng, bool& outHasSpy, bool& outHasArmedSpec) noexcept
		{
			outHasEng = false;
			outHasSpy = false;
			outHasArmedSpec = false;

			if (!pFoot || pFoot->Passengers.NumPassengers <= 0)
				return;

			for (FootClass* pPass = pFoot->Passengers.GetFirstPassenger();
				pPass != nullptr;
				pPass = abstract_cast<FootClass*>(pPass->NextObject))
			{
				if (auto const pInf = abstract_cast<const InfantryClass*>(pPass))
				{
					if (!pInf->Type)
						continue;

					if (pInf->Type->Engineer)
						outHasEng = true;
					else if (pInf->Type->Infiltrate && pInf->Type->Agent)
						outHasSpy = true;
					else if (pInf->Type->C4 || pInf->Type->VehicleThief)
						outHasArmedSpec = true;
				}
			}
		}

		inline bool IsLoadedTransportReadyToLaunchV2(const HouseClass* pHouse, const FootClass* pFoot) noexcept
		{
			if (!IsLoadedAssaultTransportV2(pHouse, pFoot))
				return false;

			auto const pType = pFoot->GetTechnoType();
			const int numPass = pFoot->Passengers.NumPassengers;
			const int maxPass = std::max<int>(1, pType->Passengers);

			if (numPass >= maxPass || numPass >= 3 || maxPass <= 2 || HealthBelowPercent(pFoot, 75))
				return true;

			bool hasEng = false;
			bool hasSpy = false;
			bool hasArmedSpec = false;
			InspectLoadedTransportPassengersV2(pFoot, hasEng, hasSpy, hasArmedSpec);

			return (hasEng || hasSpy || hasArmedSpec) && numPass >= 1;
		}

		CellStruct FindAssaultUnloadCellNearV2(const FootClass* pTrans, CellStruct anchor) noexcept
		{
			if (!pTrans || anchor == CellStruct::Empty)
				return anchor;

			auto const pType = pTrans->GetTechnoType();

			if (!pType)
				return anchor;

			const bool isSub = pType->MovementZone == MovementZone::Subterrannean;
			const bool isAir = pTrans->WhatAmI() == AbstractType::Aircraft;
			const int transZone = MapClass::Instance.GetMovementZoneType(pTrans->GetMapCoords(), pType->MovementZone, pTrans->OnBridge);
			const int anchorNormalZone = MapClass::Instance.GetMovementZoneType(anchor, MovementZone::Normal, false);

			auto tryRingRange = [&](int minR, int maxR) -> CellStruct
			{
				for (int r = minR; r <= maxR; ++r)
				{
					for (int dy = -r; dy <= r; ++dy)
					{
						for (int dx = -r; dx <= r; ++dx)
						{
							if (r > 0 && std::abs(dx) != r && std::abs(dy) != r)
								continue;

							const CellStruct cand {
								static_cast<short>(anchor.X + dx),
								static_cast<short>(anchor.Y + dy)
							};

							if (!MapClass::Instance.IsWithinUsableArea(cand, true))
								continue;

							auto const pCell = MapClass::Instance.TryGetCellAt(cand);

							if (!pCell || pCell->LandType == LandType::Water || pCell->LandType == LandType::Rock
								|| pCell->SlopeIndex != 0 || pCell->GetBuilding() || pCell->FirstObject != nullptr)
							{
								continue;
							}

							if (!pCell->IsClearToMove(SpeedType::Track, false, false, -1, MovementZone::Normal, -1, false))
								continue;

							if (!isAir
								&& !pCell->IsClearToMove(pType->SpeedType, true, true, -1, pType->MovementZone, -1, false))
							{
								continue;
							}

							if (isSub && transZone > 1)
							{
								if (MapClass::Instance.GetMovementZoneType(cand, MovementZone::Subterrannean, false) != transZone)
									continue;
							}
							else if (!isSub && !isAir && anchorNormalZone > 1)
							{
								if (MapClass::Instance.GetMovementZoneType(cand, MovementZone::Normal, false) != anchorNormalZone)
									continue;
							}

							return cand;
						}
					}
				}

				return CellStruct::Empty;
			};

			// Prefer ring 2..6 (close to target without trying to surface on top of a building), then fallback 0..10
			const CellStruct ideal = tryRingRange(2, 6);

			if (ideal != CellStruct::Empty)
				return ideal;

			const CellStruct fallback = tryRingRange(0, 10);
			return fallback != CellStruct::Empty ? fallback : anchor;
		}

		constexpr size_t MaxTrackedSwSlots = 64u;
		constexpr int32_t SwFailedLaunchBackoffFrames = 450;
		std::array<std::array<int32_t, MaxTrackedSwSlots>, MAX_HOUSES> g_SwFailCooldownUntil {};

		inline bool IsSwOnFailedLaunchCooldown(const HouseClass* pHouse, const SuperClass* pSuper) noexcept
		{
			if (!pHouse || !pSuper || !pSuper->Type)
				return false;

			const int hIdx = pHouse->ArrayIndex;
			const int swIdx = pSuper->Type->ArrayIndex;

			if (hIdx < 0 || hIdx >= static_cast<int>(MAX_HOUSES)
				|| swIdx < 0 || swIdx >= static_cast<int>(MaxTrackedSwSlots))
			{
				return false;
			}

			const int32_t now = Unsorted::CurrentFrame;
			const int32_t until = g_SwFailCooldownUntil[static_cast<size_t>(hIdx)][static_cast<size_t>(swIdx)];
			return until > now && (until - now) <= SwFailedLaunchBackoffFrames;
		}

		inline void MarkSwFailedLaunchCooldown(const HouseClass* pHouse, const SuperClass* pSuper) noexcept
		{
			if (!pHouse || !pSuper || !pSuper->Type)
				return;

			const int hIdx = pHouse->ArrayIndex;
			const int swIdx = pSuper->Type->ArrayIndex;

			if (hIdx < 0 || hIdx >= static_cast<int>(MAX_HOUSES)
				|| swIdx < 0 || swIdx >= static_cast<int>(MaxTrackedSwSlots))
			{
				return;
			}

			g_SwFailCooldownUntil[static_cast<size_t>(hIdx)][static_cast<size_t>(swIdx)] =
				Unsorted::CurrentFrame + SwFailedLaunchBackoffFrames;
		}

		inline void DischargeFiredSuperweaponV2(SuperClass* pSuper) noexcept
		{
			if (!pSuper)
				return;

			if (pSuper->IsOneTime)
				pSuper->Lose();
			else
				pSuper->Reset();
		}

		inline bool IsFirestormSuperweaponV2(const SuperWeaponTypeClass* pSwType) noexcept
		{
			if (!pSwType)
				return false;

			if (auto const pSwExt = SWTypeExt::TryFetch(pSwType))
			{
				if (pSwExt->TypeID.data() && _stricmp(pSwExt->TypeID.data(), "Firestorm") == 0)
					return true;
			}

			if (CCINIClass::INI_Rules)
			{
				char typeBuf[64] {};

				if (CCINIClass::INI_Rules->ReadString(pSwType->ID, "Type", "", typeBuf, sizeof(typeBuf)) > 0
					&& _stricmp(typeBuf, "Firestorm") == 0)
				{
					return true;
				}
			}

			return false;
		}

		inline bool IsReadyCombatSuperweapon(const HouseClass* pHouse, const SuperClass* pSuper) noexcept
		{
			if (!pHouse || !pSuper || !pSuper->IsReady || !pSuper->Type || !pSuper->CanFire())
				return false;

			if (IsSwOnFailedLaunchCooldown(pHouse, pSuper))
				return false;

			if (NeuralAI::PracticeBlocksSuperWeapons(pHouse))
				return false;

			if (!GameModeOptionsClass::Instance.SWAllowed && pSuper->Type->DisableableFromShell)
				return false;

			if (pSuper->Type->Type == SuperWeaponType::ChronoWarp
				|| pSuper->Type->Type == SuperWeaponType::ForceShield
				|| IsFirestormSuperweaponV2(pSuper->Type))
			{
				return false;
			}

			if (pSuper->Type->Type == SuperWeaponType::LightningStorm
				&& (LightningStorm::Active || LightningStorm::HasDeferment()))
			{
				return false;
			}

			if (pSuper->Type->Type == SuperWeaponType::PsychicDominator && PsyDom::Active())
				return false;

			if (pSuper->Type->Type == SuperWeaponType::ChronoSphere
				&& !pHouse->FindSuperWeapon(SuperWeaponType::ChronoWarp))
			{
				return false;
			}

			if (auto const pExt = SWTypeExt::Fetch(pSuper->Type))
			{
				if (pExt->SW_AutoFire || !pExt->SW_AllowAI)
					return false;

				if (pExt->Money_Amount < 0 && pHouse->Available_Money() < -pExt->Money_Amount)
					return false;

				if (!pExt->LimboDelivery_Types.empty() || !pExt->LimboKill_IDs.empty() || !pExt->Convert_Pairs.empty())
					return false;
			}

			return true;
		}

		bool HasReadyNonAutoFireSW(const HouseClass* pHouse) noexcept
		{
			if (!pHouse)
				return false;

			for (auto const pSuper : pHouse->Supers)
			{
				if (IsReadyCombatSuperweapon(pHouse, pSuper))
					return true;
			}

			return false;
		}

		bool IsAircraftReadyForSortie(const AircraftClass* pAir) noexcept
		{
			if (!pAir || !pAir->Type || !pAir->IsAlive || pAir->InLimbo || pAir->Type->Spawned)
				return false;

			if (pAir->Type->Ammo > 0 && pAir->Ammo < pAir->Type->Ammo)
				return false;

			return pAir->Ammo != 0;
		}

		int32_t UnitValueEstimate(const TechnoTypeClass* pType) noexcept
		{
			if (!pType)
				return 0;

			const int32_t combatVal = GetCombatValueV2(pType, false);
			const int32_t costVal = pType->Cost > 0 ? pType->Cost : 100;
			return combatVal > costVal ? combatVal : costVal;
		}

		TechnoClass* FindBestSurfaceNavalSiegeNearV2(HouseClass* pHouse, CellStruct anchorCell,
			CellStruct homeCell, int maxRange) noexcept
		{
			if (!pHouse || anchorCell == CellStruct::Empty)
				return nullptr;

			TechnoClass* pBest = nullptr;
			int32_t bestScore = INT32_MIN;
			DWORD bestUid = 0u;

			for (auto const pUnit : UnitClass::Array)
			{
				if (!pUnit || !pUnit->IsAlive || pUnit->InLimbo || !pUnit->Type
					|| !pUnit->Owner || !IsHostileHouse(pHouse, pUnit->Owner))
				{
					continue;
				}

				if (!IsSurfaceNavalSiegeShipV2(pUnit->Type))
					continue;

				if (IsHostileTechnoHiddenV2(pHouse, pUnit))
					continue;

				const CellStruct tc = pUnit->GetMapCoords();

				if (ManhattanDist(tc, anchorCell) > maxRange || !IsCellKnownToV2(pHouse, tc))
					continue;

				const bool nearHome = homeCell != CellStruct::Empty && ManhattanDist(tc, homeCell) <= 34;
				int32_t score = UnitValueEstimate(pUnit->Type) + (nearHome ? 7000 : 5500);
				score -= NeuralAIv1Muscles::AirStrikeRiskAt(pHouse, tc) * 16;
				score -= ManhattanDist(tc, anchorCell) * 16;

				if (!pBest || score > bestScore || (score == bestScore && pUnit->UniqueID < bestUid))
				{
					pBest = pUnit;
					bestScore = score;
					bestUid = pUnit->UniqueID;
				}
			}

			return pBest;
		}

		CellStruct SafeNodeCell(const V2SpatialGraph& graph, uint8_t nodeId) noexcept
		{
			if (nodeId >= graph.NodeCount)
				return CellStruct::Empty;

			auto const& meta = graph.NodeMeta[nodeId];
			return CellStruct { meta.CellX, meta.CellY };
		}

		void EmitTaskEvent(HouseClass* pHouse, const V2TacticalTask& task) noexcept
		{
			if (!pHouse || task.Primitive == V2PrimitiveId::NoOp)
				return;

			NeuralTacticalEvent ev {};
			ev.Frame = static_cast<uint32_t>(Unsorted::CurrentFrame > 0 ? Unsorted::CurrentFrame : 0);
			ev.EventKind = static_cast<uint8_t>(task.Primitive);
			ev.NodeIndex = task.TargetNodeId;
			ev.TargetOwner = task.TargetOwner;
			ev.PrimaryRole = task.PrimaryRole;
			ev.ValueCommitted = task.ValueCommitted;
			ev.ValueKilled = task.ValueKilled;
			ev.ValueLost = task.ValueLost;
			ev.OutcomeFlags = task.OutcomeFlags;
			ev.TaskId = task.TaskId;

			if ((ev.OutcomeFlags & (OutcomeSuccess | OutcomePartial | OutcomeFailed)) == 0u)
			{
				if (task.State == V2TaskState::Completed)
					ev.OutcomeFlags |= (task.ValueKilled >= task.ValueLost) ? OutcomeSuccess : OutcomePartial;
				else
					ev.OutcomeFlags |= (task.ValueKilled > 0) ? OutcomePartial : OutcomeFailed;
			}

			RecordTacticalEvent(pHouse, ev, task.AnchorCell);
		}

		void TerminateTask(HouseClass* pHouse, V2TacticalTask& task, V2TaskState finalState, uint16_t extraFlags) noexcept
		{
			task.State = finalState;
			task.OutcomeFlags |= extraFlags;
			const bool preserveHubDirective = (task.OutcomeFlags & OutcomeSuccess) != 0u;
			ClearBuildDirectivesForTask(pHouse, task.TaskId, preserveHubDirective);
			EmitTaskEvent(pHouse, task);
			ReleaseAllTaskMembers(pHouse, task);
		}

		BuildingClass* FindSpecOpsBuildingInNode(const HouseClass* pHouse, CellStruct anchorCell,
			uint8_t posture, const std::vector<DWORD>* pExcludeUids = nullptr) noexcept;

		std::vector<DWORD> CollectClaimedCapturableUidsV2(const HouseClass* pHouse,
			const V2HouseRuntimeState* pState, DWORD ignoreFootUid) noexcept;

		bool IsSpecialistOrDeployerForCrossWaterV2(const FootClass* pFoot) noexcept;
		bool HasSpareMcvWaitingOnHomeZoneV2(const HouseClass* pHouse) noexcept;

		bool NodeHasActiveThreatV2(const V2SpatialGraph& graph, uint8_t nodeId) noexcept
		{
			if (nodeId >= graph.NodeCount || nodeId >= MAX_SPATIAL_NODES)
				return false;

			auto const& st = graph.NodeStats[nodeId];
			return st.OwnUnderAttackUrgency > 0
				|| st.EnemyGroundArmyVal > 0
				|| st.EnemyAirVal > 0
				|| st.EnemyNavalVal > 0;
		}

		void EnforceActiveTaskCapacity(HouseClass* pHouse, V2HouseRuntimeState& state,
			const V2SpatialGraph& graph) noexcept
		{
			if (state.ActiveTasks.size() < V2MaxActiveTasks)
				return;

			int victimIdx = -1;
			int32_t oldestFrame = INT32_MAX;
			int victimTier = 4; // 0 = 0-unit directive/SW, 1 = routine combat, 2 = urgent defend/retreat, 3 = in-flight ferry/MCV/SpecOps

			const int32_t now = Unsorted::CurrentFrame;

			for (size_t i = 0; i < state.ActiveTasks.size(); ++i)
			{
				auto const& t = state.ActiveTasks[i];
				const bool freshLargeRetreat = t.Primitive == V2PrimitiveId::RetreatAndRegroup
					&& t.MemberUids.size() >= 4u && now >= t.CreatedFrame && (now - t.CreatedFrame) < 600;
				const bool urgentThreatDefend = t.Primitive == V2PrimitiveId::DefendOrInterceptZone
					&& t.Posture == static_cast<uint8_t>(V2Posture::HoldOrSpecial)
					&& NodeHasActiveThreatV2(graph, t.TargetNodeId);
				const bool urgent = freshLargeRetreat || urgentThreatDefend;
				const bool nonUnitDirective = t.MemberUids.empty()
					&& (t.Primitive == V2PrimitiveId::ExpandOrFortifyZone
						|| t.Primitive == V2PrimitiveId::SuperweaponStrikeZone);
				bool hasInFlightFerryOrDeploy = false;

				for (const DWORD uid : t.MemberUids)
				{
					if (auto const* pLease = FindUnitLeaseConst(state, uid))
					{
						if (pLease->Mode == V2LeaseMode::TransportOp || pLease->Mode == V2LeaseMode::EnterOrDeploy)
						{
							hasInFlightFerryOrDeploy = true;
							break;
						}
					}
				}

				const bool freshSpecOps = t.Primitive == V2PrimitiveId::SpecOpsZone
					&& now >= t.CreatedFrame && (now - t.CreatedFrame) < 1200;
				const bool protectedStrategicOp = !t.MemberUids.empty()
					&& (hasInFlightFerryOrDeploy
						|| freshSpecOps
						|| ((t.Primitive == V2PrimitiveId::ExpandOrFortifyZone
								|| t.Primitive == V2PrimitiveId::AmphibiousOrAirborneAssaultZone)
							&& (t.RoleMask & RoleBit(V2RoleId::HarvesterMCV)) != 0u));
				const int tier = nonUnitDirective ? 0 : (protectedStrategicOp ? 3 : (urgent ? 2 : 1));

				if (victimIdx < 0 || tier < victimTier
					|| (tier == victimTier && t.CreatedFrame < oldestFrame))
				{
					victimIdx = static_cast<int>(i);
					oldestFrame = t.CreatedFrame;
					victimTier = tier;
				}
			}

			if (victimIdx >= 0)
			{
				auto& victim = state.ActiveTasks[static_cast<size_t>(victimIdx)];
				TerminateTask(pHouse, victim, V2TaskState::Aborted, OutcomePartial);
				state.ActiveTasks.erase(state.ActiveTasks.begin() + victimIdx);
			}
		}

		struct RecruitCandidate
		{
			FootClass* Foot { nullptr };
			uint8_t RoleId { 0u };
			int Tier { 0 };
			int Dist { 0 };
			DWORD Uid { 0u };
			int32_t Value { 0 };
		};

		inline bool IsAmphibOrAirTransportTypeV2(const TechnoTypeClass* pType) noexcept
		{
			if (!pType)
				return false;

			if (pType->WhatAmI() == AbstractType::AircraftType)
			{
				auto const pAirType = static_cast<const AircraftTypeClass*>(pType);

				if (pAirType->Carryall)
					return true;

				auto const pAirExt = TechnoTypeExt::TryFetch(pAirType);

				if (pAirExt && pAirExt->Carryall)
					return true;

				return pAirType->Passengers > 0 && !pAirType->OpenTopped
					&& !NeuralAIv1Muscles::HasNoManualTransportTags(pAirType);
			}

			auto const pTypeExt = TechnoTypeExt::TryFetch(pType);

			if (pTypeExt && pTypeExt->Carryall)
				return true;

			if (pType->Passengers <= 0 || pType->OpenTopped || NeuralAIv1Muscles::HasNoManualTransportTags(pType))
				return false;

			return pType->Naval
				|| pType->MovementZone == MovementZone::Amphibious
				|| pType->MovementZone == MovementZone::AmphibiousDestroyer
				|| pType->MovementZone == MovementZone::AmphibiousCrusher
				|| pType->SpeedType == SpeedType::Hover
				|| pType->SpeedType == SpeedType::Winged
				|| pType->JumpJet;
		}

		inline bool IsFlyingTransportOrCarryallTypeV2(const TechnoTypeClass* pType) noexcept
		{
			if (!pType)
				return false;

			if (pType->WhatAmI() == AbstractType::AircraftType)
			{
				auto const pAirType = static_cast<const AircraftTypeClass*>(pType);

				if (pAirType->Carryall)
					return true;

				auto const pAirExt = TechnoTypeExt::TryFetch(pAirType);

				if (pAirExt && pAirExt->Carryall)
					return true;

				return pAirType->Passengers > 0 && !pAirType->OpenTopped
					&& !NeuralAIv1Muscles::HasNoManualTransportTags(pAirType);
			}

			auto const pTypeExt = TechnoTypeExt::TryFetch(pType);

			if (pTypeExt && pTypeExt->Carryall)
				return true;

			if (pType->Passengers <= 0 || pType->OpenTopped || NeuralAIv1Muscles::HasNoManualTransportTags(pType))
				return false;

			return pType->MovementZone == MovementZone::Fly
				|| pType->SpeedType == SpeedType::Winged
				|| pType->JumpJet;
		}

		inline bool IsRoutineDefendOrZoneHoldV2(const V2TaskLease* pLease) noexcept
		{
			return pLease && pLease->TaskId != V2TaskNone
				&& pLease->Mode != V2LeaseMode::TransportOp
				&& pLease->Priority <= V2TaskPriority::RoutineTask
				&& (pLease->Flags & V2LeaseFlag_InRepairDetour) == 0u
				&& (pLease->Mode == V2LeaseMode::ZoneHold
					|| pLease->PrimitiveId == static_cast<uint8_t>(V2PrimitiveId::DefendOrInterceptZone));
		}

		bool IsUnitEligibleForRetreatV2(const FootClass* pFoot, const V2HouseRuntimeState* pState,
			const V2TaskLease* pLease, const V2SpatialGraph& graph, CellStruct homeCell, int32_t now) noexcept
		{
			if (!pFoot)
				return false;

			if (pLease && pLease->TaskId != V2TaskNone)
			{
				if (pLease->Mode == V2LeaseMode::TransportOp
					|| (pLease->Flags & V2LeaseFlag_InRepairDetour) != 0u)
				{
					return false;
				}

				if (pLease->Priority > V2TaskPriority::RoutineTask)
					return false;

				if (pState)
				{
					if (auto const* const pTask = FindActiveTaskConst(*pState, pLease->TaskId))
					{
						if (pTask->Primitive == V2PrimitiveId::RetreatAndRegroup)
							return false;

						if ((pTask->Primitive == V2PrimitiveId::AttackZone || pTask->Primitive == V2PrimitiveId::HarassEcoZone)
							&& now >= pTask->CreatedFrame && (now - pTask->CreatedFrame) < 300
							&& !HealthBelowPercent(pFoot, 65))
						{
							return false;
						}
					}
				}
			}

			const CellStruct unitCell = pFoot->GetMapCoords();
			const int distHome = (homeCell != CellStruct::Empty)
				? ManhattanDist(unitCell, homeCell)
				: 0;

			if (distHome > 18 && HealthBelowPercent(pFoot, 65))
				return true;

			if (distHome <= 28)
				return false;

			// Healthy units (>=65% HP) away from home may only retreat when genuinely outnumbered
			// at their current spatial node — never merely because they are attacking an enemy base/building.
			const uint8_t nearNode = FindNearestSpatialNode(graph, unitCell);

			if (nearNode < graph.NodeCount && nearNode < MAX_SPATIAL_NODES)
			{
				auto const& st = graph.NodeStats[nearNode];
				const int32_t enemyCombat = st.EnemyGroundArmyVal + st.EnemyAirVal + st.EnemyNavalVal;
				const int32_t ownCombat = st.OwnGroundPower + st.OwnAirPower + st.OwnNavalPower;
				return enemyCombat > 0 && enemyCombat > (ownCombat * 5) / 4;
			}

			return false;
		}

		std::vector<RecruitCandidate> RecruitUnitsForTask(HouseClass* pHouse, V2HouseRuntimeState& state,
			const V2SpatialGraph& graph, V2PrimitiveId primitive, uint8_t targetNodeId, uint16_t roleMask, uint8_t forceFrac,
			CellStruct targetCell, CellStruct homeCell, bool allowPreemptRoutine, int32_t ownTransportCapacity)
		{
			std::vector<RecruitCandidate> pool;

			if (!pHouse || roleMask == 0u)
				return pool;

			const int32_t now = Unsorted::CurrentFrame;
			const bool defendHasThreat = primitive == V2PrimitiveId::DefendOrInterceptZone
				&& IsDefendNodeThreatenedV2(pHouse, graph, targetNodeId, targetCell);
			const bool defendTechOnlyNode = primitive == V2PrimitiveId::DefendOrInterceptZone
				&& NodeHasHostileCapturableTechOnlyV2(pHouse, graph, targetNodeId, targetCell);
			size_t existingNodeDefenders = 0u;
			size_t defendNodeCap = SIZE_MAX;
			size_t defendRoom = SIZE_MAX;

			if (primitive == V2PrimitiveId::DefendOrInterceptZone)
			{
				for (auto const& t : state.ActiveTasks)
				{
					if (t.Primitive == V2PrimitiveId::DefendOrInterceptZone
						&& t.TargetNodeId == targetNodeId
						&& t.State != V2TaskState::Completed
						&& t.State != V2TaskState::Aborted)
					{
						existingNodeDefenders += t.MemberUids.size();
					}
				}

				defendNodeCap = GetDefendNodeCapV2(pHouse, graph, targetNodeId, targetCell, allowPreemptRoutine);
				defendRoom = existingNodeDefenders < defendNodeCap ? (defendNodeCap - existingNodeDefenders) : 0u;

				if (defendRoom == 0u)
					return pool;
			}

			const bool isCrossWaterTarget = targetNodeId < graph.NodeCount
				&& targetNodeId > 0u
				&& (graph.EdgeMatrix[0][targetNodeId] & (EdgeBit::SameGroundZone | EdgeBit::IntactBridge)) == 0u
				&& graph.NodeMeta[targetNodeId].GroundZone > 1;
			const bool crossWaterSmallSquadThrottled = isCrossWaterTarget
				&& (NeuralAIv1Muscles::CountActiveCommanderTransportOpsForV2(pHouse) >= 2
					|| HasSpareMcvWaitingOnHomeZoneV2(pHouse));
			CellStruct carryTargetCell = targetCell;

			if (isCrossWaterTarget && carryTargetCell != CellStruct::Empty
				&& MapClass::Instance.GetMovementZoneType(carryTargetCell, MovementZone::Normal, false) <= 1)
			{
				CellStruct resolvedTarget = carryTargetCell;

				if (ResolveGroundZoneNearV2(carryTargetCell, resolvedTarget) > 1)
					carryTargetCell = resolvedTarget;
			}
			const bool isSameLandmassAmphibAir = primitive == V2PrimitiveId::AmphibiousOrAirborneAssaultZone
				&& targetNodeId < graph.NodeCount
				&& (targetNodeId == 0u
					|| (graph.EdgeMatrix[0][targetNodeId] & (EdgeBit::SameGroundZone | EdgeBit::IntactBridge)) != 0u);
			int maxSameLandAirliftSize = 0;

			if (isSameLandmassAmphibAir)
			{
				for (auto const pTrans : FootClass::Array)
				{
					if (!pTrans || pTrans->Owner != pHouse || !pTrans->IsAlive || pTrans->InLimbo
						|| pTrans->Deactivated || pTrans->IsUnderEMP())
					{
						continue;
					}

					auto const pTransType = pTrans->GetTechnoType();

					if (!IsFlyingTransportOrCarryallTypeV2(pTransType))
						continue;

					const bool isAirCarryall = pTransType->WhatAmI() == AbstractType::AircraftType
						&& static_cast<const AircraftTypeClass*>(pTransType)->Carryall;
					auto const pTransExt = TechnoTypeExt::TryFetch(pTransType);
					const bool isExtCarryall = pTransExt && pTransExt->Carryall;

					if (isAirCarryall || isExtCarryall)
						maxSameLandAirliftSize = std::max(maxSameLandAirliftSize, 3);
					else
						maxSameLandAirliftSize = std::max(maxSameLandAirliftSize, std::max(1, static_cast<int>(pTransType->SizeLimit)));
				}
			}

			const int targetGroundZone = (targetNodeId < graph.NodeCount && graph.NodeMeta[targetNodeId].GroundZone > 1)
				? graph.NodeMeta[targetNodeId].GroundZone
				: MapClass::Instance.GetMovementZoneType(targetCell, MovementZone::Normal, false);
			bool nodeHasHostileImmuneCap = false;

			if (primitive == V2PrimitiveId::AttackZone
				|| primitive == V2PrimitiveId::AmphibiousOrAirborneAssaultZone)
			{
				for (auto const pBld : BuildingClass::Array)
				{
					if (pBld && pBld->IsAlive && !pBld->InLimbo && pBld->Type
						&& pBld->Type->Immune && pBld->Type->Capturable && !pBld->Type->InvisibleInGame
						&& IsHostileHouse(pHouse, pBld->Owner)
						&& IsEnemyBuildingKnownToV2(pHouse, pBld)
						&& ManhattanDist(pBld->GetMapCoords(), targetCell) <= 18)
					{
						nodeHasHostileImmuneCap = true;
						break;
					}
				}
			}

			struct CarryCacheEntry
			{
				const TechnoTypeClass* Type { nullptr };
				int OriginZone { -1 };
				int OriginAmphibZone { -1 };
				bool OwnedCarry { false };
				bool NowCarry { false };
			};

			std::vector<CarryCacheEntry> carryCache;
			std::vector<const TechnoTypeClass*> notedUncarriableTypes;
			const bool campaignRestricted = NeuralAI::IsCampaignRestricted(pHouse);

			for (auto const pFoot : FootClass::Array)
			{
				if (!pFoot || pFoot->Owner != pHouse || !pFoot->IsAlive || pFoot->InLimbo
					|| pFoot->Transporter || pFoot->BunkerLinkedItem || pFoot->Deactivated || pFoot->IsUnderEMP())
				{
					continue;
				}

				if (campaignRestricted && pFoot->Team != nullptr)
					continue;

				if (IsFootLeavingFactory(pFoot) || NeuralAIv1Muscles::IsFootInLandTaxi(pHouse, pFoot->UniqueID))
					continue;

				auto const pType = pFoot->GetTechnoType();

				if (!pType || pFoot->SlaveOwner != nullptr || pType->Slaved)
					continue;

				const V2RoleId baseRole = GetCachedRoleId(pType);
				auto const* const pPreLease = FindUnitLeaseConst(state, pFoot->UniqueID);
				const bool loadedAssaultTrans = IsLoadedAssaultTransportV2(pHouse, pFoot)
					&& (!pPreLease || pPreLease->Mode != V2LeaseMode::TransportOp)
					&& IsLoadedTransportReadyToLaunchV2(pHouse, pFoot);

				if (loadedAssaultTrans && primitive == V2PrimitiveId::ScoutZone)
					continue;

				V2RoleId role = baseRole;
				uint16_t effectiveRoleMask = RoleBit(baseRole);

				if (loadedAssaultTrans)
				{
					bool hasEng = false;
					bool hasSpy = false;
					bool hasArmedSpec = false;
					InspectLoadedTransportPassengersV2(pFoot, hasEng, hasSpy, hasArmedSpec);
					const bool hasEngOrSpy = hasEng || hasSpy;
					const bool hasSpec = hasEngOrSpy || hasArmedSpec;
					effectiveRoleMask = hasEngOrSpy
						? RoleBit(V2RoleId::SpecOpsEngSpy)
						: (hasArmedSpec
							? static_cast<uint16_t>(RoleBit(V2RoleId::SpecOpsEngSpy) | RoleBit(V2RoleId::RaiderFast))
							: RoleBit(V2RoleId::RaiderFast));

					if (hasSpec && (roleMask & RoleBit(V2RoleId::SpecOpsEngSpy)) != 0u)
						role = V2RoleId::SpecOpsEngSpy;
					else
						role = V2RoleId::RaiderFast;
				}

				const bool sensorScoutOverride = (primitive == V2PrimitiveId::ScoutZone)
					&& (pType->Sensors || pType->SensorsSight > 0)
					&& !IsHarvesterUnit(pFoot)
					&& !IsDeployerVehicle(pFoot);

				if ((roleMask & effectiveRoleMask) == 0u && !sensorScoutOverride)
					continue;

				if (baseRole == V2RoleId::HarvesterMCV && IsHarvesterUnit(pFoot))
					continue;

				if (isSameLandmassAmphibAir)
				{
					const bool isFlyingUnit = IsFlyerFootV2(pFoot) || pFoot->WhatAmI() == AbstractType::Aircraft;

					if (!isFlyingUnit)
					{
						if (loadedAssaultTrans || IsDeployerVehicle(pFoot) || pType->Naval)
							continue;

						if (baseRole == V2RoleId::MBT
							|| baseRole == V2RoleId::ArtillerySiege
							|| baseRole == V2RoleId::HarvesterMCV)
						{
							continue;
						}

						const int footPassSize = std::max(1, static_cast<int>(pType->Size));
						const bool isInf = pFoot->WhatAmI() == AbstractType::Infantry;
						const bool isLightVehicle = pFoot->WhatAmI() == AbstractType::Unit
							&& footPassSize <= 3
							&& UnitValueEstimate(pType) <= 900;

						if ((!isInf && !isLightVehicle) || footPassSize > maxSameLandAirliftSize)
							continue;
					}
				}

				// Guard expansion MCVs: never interrupt an unfolding MCV, never pull an MCV off an
				// uncolonized island it already landed on, never unpack redundantly near an existing
				// ConYard on the same landmass, and never suicide-ferry into an active fortified enemy base.
				if (IsDeployerVehicle(pFoot))
				{
					auto const pUnitMcv = static_cast<const UnitClass*>(pFoot);

					if (pUnitMcv->IsDeploying || pUnitMcv->CurrentMission == Mission::Unload)
						continue;

					const int mcvZone = MapClass::Instance.GetMovementZoneType(pFoot->GetMapCoords(), MovementZone::Normal, pFoot->OnBridge);
					const int homeZone = graph.NodeCount > 0 ? graph.NodeMeta[0].GroundZone : -1;
					const bool allowCrossWaterHomeMcvRedirect = (primitive == V2PrimitiveId::ExpandOrFortifyZone
							|| primitive == V2PrimitiveId::AmphibiousOrAirborneAssaultZone)
						&& targetGroundZone > 1
						&& targetGroundZone != mcvZone
						&& mcvZone == homeZone
						&& pHouse->ConYards.Count >= 1;

					// Never hijack an MCV or structure deployer already driving toward a safe outpost site,
					// except when redirecting a spare homeZone MCV to a cross-water island colonization task.
					if (primitive != V2PrimitiveId::RetreatAndRegroup
						&& (pUnitMcv->CurrentMission == Mission::Move || pUnitMcv->QueuedMission == Mission::Move)
						&& pUnitMcv->Destination != nullptr)
					{
						const CellStruct movingDest = CellClass::Coord2Cell(pUnitMcv->Destination->GetCoords());
						const int movingDestZone = movingDest != CellStruct::Empty
							? MapClass::Instance.GetMovementZoneType(movingDest, MovementZone::Normal, false)
							: -1;
						const bool movingOnHomeZone = allowCrossWaterHomeMcvRedirect
							&& (movingDestZone <= 1 || movingDestZone == homeZone);

						if (!movingOnHomeZone
							&& movingDest != CellStruct::Empty
							&& ManhattanDist(pFoot->GetMapCoords(), movingDest) > 2
							&& !HasHostileThreatNearCellV2(pHouse, movingDest, 10))
						{
							continue;
						}
					}

					// A build-radius MCV standing on an uncolonized off-home island unfolds there (even beside a
					// lone enemy scout): no task may recruit it back across water while that island has no hub.
					if (DeployerProvidesBuildRadiusV2(pUnitMcv)
						&& mcvZone > 1 && mcvZone != homeZone && !HouseHasBuildHubInZoneV2(pHouse, mcvZone))
					{
						continue;
					}

					if (IsInfantryFactoryDeployerV2(pUnitMcv)
						&& mcvZone > 1 && mcvZone != homeZone && !HouseHasBarracksInZoneV2(pHouse, mcvZone)
						&& !HasHostileThreatNearCellV2(pHouse, pFoot->GetMapCoords(), 12))
					{
						continue;
					}

					if (primitive == V2PrimitiveId::ExpandOrFortifyZone
						|| primitive == V2PrimitiveId::AmphibiousOrAirborneAssaultZone)
					{
						if (IsWaterBuildingDeployerV2(pFoot))
						{
							const bool targetHasWater = targetNodeId < graph.NodeCount
								&& graph.NodeMeta[targetNodeId].WaterZone > 0;

							if (!targetHasWater)
								continue;
						}

						const int targetZone = (targetGroundZone > 1)
							? targetGroundZone
							: MapClass::Instance.GetMovementZoneType(targetCell, MovementZone::Normal, false);
						const bool crossWaterMcvTarget = targetZone > 1 && targetZone != mcvZone;
						bool blockedEnemyTarget = false;

						if (targetNodeId < graph.NodeCount)
						{
							auto const& tgtStats = graph.NodeStats[targetNodeId];

							if (tgtStats.EnemyBuildingCost > 0 || tgtStats.EnemyGroundArmyVal > 500)
								blockedEnemyTarget = true;
						}

						for (uint8_t ni = 0u; !blockedEnemyTarget && ni < graph.NodeCount; ++ni)
						{
							const CellStruct nodeCell { graph.NodeMeta[ni].CellX, graph.NodeMeta[ni].CellY };
							auto const& ns = graph.NodeStats[ni];
							const bool sameOffHomeIsland = crossWaterMcvTarget && graph.NodeMeta[ni].GroundZone == targetZone;
							const bool nearTargetCell = ManhattanDist(nodeCell, targetCell) <= 10;

							if ((nearTargetCell || sameOffHomeIsland)
								&& (ns.EnemyBuildingCost > 0 || ns.EnemyGroundArmyVal > 500))
							{
								blockedEnemyTarget = true;
								break;
							}
						}

						if (blockedEnemyTarget)
							continue;

						const bool isCyDeployer = pUnitMcv->Type && pUnitMcv->Type->DeploysInto
							&& pUnitMcv->Type->DeploysInto->ConstructionYard;
						bool isUnownedForeignCy = false;

						if (isCyDeployer)
						{
							bool alreadyOwnsThisCy = false;

							for (auto const pCy : pHouse->ConYards)
							{
								if (pCy && pCy->IsAlive && !pCy->InLimbo && pCy->Type == pUnitMcv->Type->DeploysInto)
								{
									alreadyOwnsThisCy = true;
									break;
								}
							}

							isUnownedForeignCy = !alreadyOwnsThisCy;
						}

						// Stolen foreign MCV already safe on home landmass whose tech tree isn't unlocked yet:
						// never risk ferrying it out across water! (If stranded on a remote island, extracting home is allowed.)
						if (isUnownedForeignCy && mcvZone == homeZone && targetZone > 1 && targetZone != mcvZone)
							continue;

						if (isCyDeployer && !isUnownedForeignCy && pHouse->ConYards.Count >= 1)
						{
							bool tooCloseToOwnCy = false;

							for (auto const pCy : pHouse->ConYards)
							{
								if (!pCy || !pCy->IsAlive || pCy->InLimbo)
									continue;

								const CellStruct cyCell = pCy->GetMapCoords();
								const int cyZone = MapClass::Instance.GetMovementZoneType(cyCell, MovementZone::Normal, false);
								const int minDist = (cyZone > 1 && targetZone == cyZone && mcvZone == cyZone) ? 16 : 14;

								if (ManhattanDist(cyCell, targetCell) <= minDist)
								{
									tooCloseToOwnCy = true;
									break;
								}
							}

							if (tooCloseToOwnCy)
								continue;
						}
					}
				}

				if (primitive == V2PrimitiveId::ExpandOrFortifyZone && role == V2RoleId::HarvesterMCV
					&& !IsDeployerVehicle(pFoot))
				{
					continue;
				}

				if (pFoot->WhatAmI() == AbstractType::Infantry)
				{
					auto const pInf = static_cast<const InfantryClass*>(pFoot);
					auto const pInfType = pInf->Type;

					const bool isSpyInf = pInfType && pInfType->Infiltrate && pInfType->Agent;
					const bool isEngInf = pInfType && pInfType->Engineer;
					const bool nodeHasKnownEnemyBlds = (targetNodeId < graph.NodeCount
						&& graph.NodeStats[targetNodeId].EnemyBuildingCost > 0)
						|| nodeHasHostileImmuneCap;
					bool allowEmbeddedWaveEng = isEngInf && nodeHasKnownEnemyBlds
						&& (primitive == V2PrimitiveId::AttackZone
							|| primitive == V2PrimitiveId::AmphibiousOrAirborneAssaultZone);

					// Never hijack an Engineer for enemy-base assault waves while free neutral tech landmarks
					// (Oil Derricks, Hospitals, etc.) remain uncaptured on the Engineer's own landmass (critical for S07 & early FULL).
					if (allowEmbeddedWaveEng)
					{
						const int engLandZone = MapClass::Instance.GetMovementZoneType(
							pInf->GetMapCoords(), MovementZone::Normal, pInf->OnBridge);

						for (auto const pBld : BuildingClass::Array)
						{
							if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type
								|| !pBld->Type->Capturable || pBld->Type->InvisibleInGame || pBld->Type->CanBeOccupied)
							{
								continue;
							}

							if (pBld->Owner && !pBld->Owner->IsNeutral())
								continue;

							if (!IsCellExploredByV2(pHouse, pBld->GetMapCoords()))
								continue;

							const bool isNeutralTech = !pBld->Type->ConstructionYard
								&& (pBld->Type->ProduceCashAmount > 0
									|| pBld->Type->Hospital
									|| pBld->Type->Armory
									|| pBld->Type->TechLevel < 0);

							if (!isNeutralTech)
								continue;

							const int techZone = BuildingGroundZoneV2(pBld);

							if (engLandZone <= 1 || techZone <= 1 || engLandZone == techZone
								|| BuildingMatchesFootGroundV2(pHouse, pInf, pBld, engLandZone))
							{
								allowEmbeddedWaveEng = false;
								break;
							}
						}
					}

					if ((primitive == V2PrimitiveId::ScoutZone && (isEngInf || isSpyInf))
						|| ((primitive == V2PrimitiveId::DefendOrInterceptZone
								|| primitive == V2PrimitiveId::HarassEcoZone
								|| primitive == V2PrimitiveId::ExpandOrFortifyZone)
							&& isEngInf)
						|| ((primitive == V2PrimitiveId::AttackZone
								|| primitive == V2PrimitiveId::AmphibiousOrAirborneAssaultZone)
							&& (isSpyInf || (isEngInf && !allowEmbeddedWaveEng))))
					{
						continue;
					}

					// Never pull an occupier infantry away while it is actively walking to or entering an urban garrison.
					if (pInfType && !pInfType->Engineer && pInfType->Occupier
						&& NeuralAIv1Muscles::IsInfantryInActiveUrbanGarrisonForV2(pHouse, pInf))
					{
						continue;
					}

					// Never pull an Engineer away from a capture already in progress, booked in a LandTaxi,
					// or onto a slow cross-water ferry while unclaimed neutral tech landmarks exist on its
					// current landmass.
					if (pInfType && pInfType->Engineer)
					{
						if (IsEngineerEnteringOrCapturingV2(pInf)
							|| NeuralAIv1Muscles::IsFootInLandTaxi(pHouse, pInf->UniqueID))
						{
							continue;
						}

						const CellStruct engCell = pInf->GetMapCoords();
						const int engZone = MapClass::Instance.GetMovementZoneType(engCell, MovementZone::Normal, pInf->OnBridge);
						const int targetZone = (targetNodeId < graph.NodeCount && graph.NodeMeta[targetNodeId].GroundZone > 1)
							? graph.NodeMeta[targetNodeId].GroundZone
							: MapClass::Instance.GetMovementZoneType(targetCell, MovementZone::Normal, false);
						const int homeZone = graph.NodeCount > 0 ? graph.NodeMeta[0].GroundZone : -1;
						const bool onOffHomeIsland = engZone > 1 && homeZone > 1 && engZone != homeZone;
						const bool pullsCrossWater = !IsFootSameGroundCellV2(pHouse, pInf, targetCell, engZone, targetZone);
						const int distToTask = ManhattanDist(engCell, targetCell);

						bool hasLocalIslandCap = false;

						if (BuildingClass* const pNearCap = FindSpecOpsBuildingInNode(pHouse, engCell, static_cast<uint8_t>(V2Posture::Standard)))
						{
							const int capZone = BuildingGroundZoneV2(pNearCap);
							const int distToNearCap = ManhattanDist(engCell, pNearCap->GetMapCoords());
							const bool sameLand = engZone <= 1 || capZone <= 1 || engZone == capZone
								|| BuildingMatchesFootGroundV2(pHouse, pInf, pNearCap, engZone);

							if (sameLand
								&& ((onOffHomeIsland && (distToTask > 18 || pullsCrossWater) && distToNearCap <= 18)
									|| (distToNearCap <= 10 && distToNearCap + 4 < distToTask)))
							{
								hasLocalIslandCap = true;
							}
						}

						// Never ferry an Engineer off an off-home island that still has an uncaptured local tech,
						// and on homeZone keep at least one Engineer capturing unclaimed same-land neutral tech
						// before sending ALL Engineers across water (parallel land + island Oil Derrick capture!).
						if (!hasLocalIslandCap && pullsCrossWater && engZone > 1)
						{
							const std::vector<DWORD> claimedNow = CollectClaimedCapturableUidsV2(pHouse, &state, pInf->UniqueID);
							bool anySameLandAlreadyClaimed = false;
							bool hasUnclaimedSameLandTech = false;

							for (auto const pBld : BuildingClass::Array)
							{
								if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type
									|| !pBld->Type->Capturable || pBld->Type->InvisibleInGame || pBld->Type->CanBeOccupied)
								{
									continue;
								}

								const bool neutral = !pBld->Owner || pBld->Owner->IsNeutral();
								const bool hostile = !neutral && IsHostileHouse(pHouse, pBld->Owner);

								if (!neutral && !(onOffHomeIsland && hostile && IsEnemyBuildingKnownToV2(pHouse, pBld)))
									continue;

								if (neutral)
								{
									if (!IsCellExploredByV2(pHouse, pBld->GetMapCoords()))
										continue;

									const bool isNeutralTech = !pBld->Type->ConstructionYard
										&& (pBld->Type->ProduceCashAmount > 0
											|| pBld->Type->Hospital
											|| pBld->Type->Armory
											|| pBld->Type->TechLevel < 0);

									if (!isNeutralTech)
										continue;
								}

								if (!BuildingMatchesFootGroundV2(pHouse, pInf, pBld, engZone))
									continue;

								if (std::find(claimedNow.begin(), claimedNow.end(), pBld->UniqueID) != claimedNow.end())
								{
									anySameLandAlreadyClaimed = true;
									continue;
								}

								if (!onOffHomeIsland || ManhattanDist(engCell, pBld->GetMapCoords()) <= 36)
									hasUnclaimedSameLandTech = true;
							}

							if (hasUnclaimedSameLandTech && (onOffHomeIsland || !anySameLandAlreadyClaimed))
								hasLocalIslandCap = true;
						}

						if (hasLocalIslandCap)
							continue;
					}
				}

				if (primitive == V2PrimitiveId::AirStrikeZone)
				{
					if (auto const pAir = abstract_cast<AircraftClass*>(pFoot))
					{
						if (!IsAircraftReadyForSortie(pAir))
							continue;
					}
					else if (!IsFlyerFootV2(pFoot))
					{
						continue;
					}
				}

				if (primitive == V2PrimitiveId::NavalStrikeZone
					&& NeuralAIv1Muscles::IsOutOfNavalReach(pFoot, targetCell, INT32_MAX))
				{
					continue;
				}

				// On an open-ocean enemy node with no shoreline ground zone within reach, only recruit
				// flyers / self-water-crossers so landlocked units are never wasted on open water.
				if (primitive == V2PrimitiveId::AttackZone && targetGroundZone <= 1)
				{
					const bool selfWaterOrAir = pFoot->WhatAmI() == AbstractType::Aircraft
						|| IsOrConvertsToSelfWaterCrosserV2(pType);

					if (!selfWaterOrAir)
						continue;
				}

				int tier = 0;
				auto const* const pLease = FindUnitLeaseConst(state, pFoot->UniqueID);
				bool isReassignLease = false;

				if (primitive == V2PrimitiveId::RetreatAndRegroup)
				{
					if (!IsUnitEligibleForRetreatV2(pFoot, &state, pLease, graph, homeCell, now))
						continue;

					if (pLease && pLease->TaskId != V2TaskNone)
						tier = 1;
				}
				else if (pLease && pLease->TaskId != V2TaskNone)
				{
					if (pLease->Mode == V2LeaseMode::TransportOp
						|| pLease->Mode == V2LeaseMode::EnterOrDeploy
						|| (pLease->Flags & V2LeaseFlag_InRepairDetour) != 0u)
					{
						continue;
					}

					const bool canReassignRoutine = IsRoutineDefendOrZoneHoldV2(pLease);

					if (pLease->Priority > V2TaskPriority::RoutineTask || (!allowPreemptRoutine && !canReassignRoutine))
						continue;

					isReassignLease = true;
					tier = 1;
				}

				if (primitive == V2PrimitiveId::DefendOrInterceptZone)
				{
					const int distToDefend = ManhattanDist(pFoot->GetMapCoords(), targetCell);

					if (!CanFootMeetDefendDistanceV2(defendHasThreat, allowPreemptRoutine, targetNodeId, isReassignLease, distToDefend))
						continue;
				}

				RecruitCandidate cand {};
				cand.Foot = pFoot;
				cand.RoleId = static_cast<uint8_t>(role);
				cand.Dist = ManhattanDist(pFoot->GetMapCoords(), targetCell);
				cand.Uid = pFoot->UniqueID;
				cand.Value = UnitValueEstimate(pType);
				const bool fortifiedAttack = primitive == V2PrimitiveId::AttackZone
					&& targetNodeId < graph.NodeCount
					&& graph.NodeStats[targetNodeId].EnemyGroundDefVal > 0;
				const bool airThreatDefend = primitive == V2PrimitiveId::DefendOrInterceptZone
					&& targetNodeId < graph.NodeCount
					&& (graph.NodeStats[targetNodeId].EnemyAirVal > 0
						|| (targetNodeId == 0u && graph.Intel.EnemyAirThreatVal > 0));
				int32_t effTier = tier;

				if (primitive == V2PrimitiveId::ScoutZone && (pType->Sensors || pType->SensorsSight > 0))
					effTier -= 2;
				else if (airThreatDefend
					&& (role == V2RoleId::AntiAir || role == V2RoleId::AirInterceptor || CanTechnoTypeShootAirV2(pType)))
				{
					effTier -= 2;
				}
				else if (fortifiedAttack && role == V2RoleId::ArtillerySiege)
					effTier -= 2;
				else if (fortifiedAttack && role == V2RoleId::MBT && cand.Value >= 1000)
					effTier -= 1;

				if (isCrossWaterTarget)
				{
					const bool isDirectCrossUnit = pFoot->WhatAmI() == AbstractType::Aircraft
						|| IsOrConvertsToSelfWaterCrosserV2(pType);

					if (isDirectCrossUnit)
					{
						effTier -= 3;
					}
					else
					{
						const CellStruct footCoords = pFoot->GetMapCoords();
						const int footZone = MapClass::Instance.GetMovementZoneType(footCoords, MovementZone::Normal, pFoot->OnBridge);

						if (footZone > 1 && footZone == targetGroundZone)
						{
							effTier -= 3;
						}
						else if (footZone > 1 && footZone != targetGroundZone)
						{
							if (crossWaterSmallSquadThrottled
								&& (primitive == V2PrimitiveId::HarassEcoZone || primitive == V2PrimitiveId::ScoutZone))
							{
								continue;
							}

							const int footAmphibZone = MapClass::Instance.GetMovementZoneType(footCoords, MovementZone::Amphibious, false);
							const CarryCacheEntry* pCached = nullptr;

							for (auto const& entry : carryCache)
							{
								if (entry.Type == pType && entry.OriginZone == footZone
									&& entry.OriginAmphibZone == footAmphibZone)
								{
									pCached = &entry;
									break;
								}
							}

							if (!pCached)
							{
								CarryCacheEntry fresh {};
								fresh.Type = pType;
								fresh.OriginZone = footZone;
								fresh.OriginAmphibZone = footAmphibZone;
								fresh.OwnedCarry = NeuralAIv1Muscles::CanHouseCarryWithOwnedTransport(pHouse, pType, footCoords, carryTargetCell);
								fresh.NowCarry = fresh.OwnedCarry || NeuralAIv1Muscles::CanHouseCarryNow(pHouse, pType, footCoords, carryTargetCell);
								carryCache.push_back(fresh);
								pCached = &carryCache.back();
							}

							if (!pCached->NowCarry)
							{
								if (std::find(notedUncarriableTypes.begin(), notedUncarriableTypes.end(), pType) == notedUncarriableTypes.end())
								{
									notedUncarriableTypes.push_back(pType);
									const int passSize = std::max(1, static_cast<int>(pType->Size));
									NeuralAIv1Muscles::NoteCommanderWaterDemandForV2(pHouse, footCoords, carryTargetCell, passSize, passSize);
								}

								effTier = std::max<int32_t>(effTier + 4, 4);
							}
							else if (pCached->OwnedCarry)
							{
								effTier -= 2;
							}
							else
							{
								effTier -= 1;
							}
						}
					}
				}

				cand.Tier = effTier;
				pool.push_back(cand);
			}

			if (isCrossWaterTarget && primitive != V2PrimitiveId::RetreatAndRegroup)
			{
				std::erase_if(pool, [](const RecruitCandidate& c)
				{
					return c.Tier >= 4;
				});
			}

			std::sort(pool.begin(), pool.end(), [](const RecruitCandidate& a, const RecruitCandidate& b)
			{
				if (a.Tier != b.Tier)
					return a.Tier < b.Tier;

				if (a.Dist != b.Dist)
					return a.Dist < b.Dist;

				return a.Uid < b.Uid;
			});

			if (pool.empty())
				return pool;

			const int fracNum = std::clamp(static_cast<int>(forceFrac) + 1, 1, 4);
			size_t keepCount = static_cast<size_t>((static_cast<int>(pool.size()) * fracNum + 3) / 4);

			if (keepCount < 1u)
				keepCount = 1u;

			if (primitive == V2PrimitiveId::ExpandOrFortifyZone)
			{
				// Never trap half the army escorting an ore expansion or lump 2 MCVs onto 1 island:
				// bring at most 1 ConYard deployer and at most 1 water-building deployer per task (so
				// multiple MCVs/naval cores fan out across distinct islands/water zones in parallel),
				// plus other support deployers and at most 8 combat escort units.
				std::vector<RecruitCandidate> kept;
				kept.reserve(std::min<size_t>(pool.size(), 12u));
				size_t escortCount = 0u;
				size_t waterBldDeployerCount = 0u;
				size_t conYardDeployerCount = 0u;
				const bool uncontestedExpandNode = targetNodeId < graph.NodeCount
					&& graph.NodeStats[targetNodeId].EnemyGroundArmyVal == 0;
				const size_t maxEscorts = std::min<size_t>(keepCount, uncontestedExpandNode ? 4u : 8u);

				for (auto const& c : pool)
				{
					if (IsWaterBuildingDeployerV2(c.Foot))
					{
						if (waterBldDeployerCount < 1u)
						{
							kept.push_back(c);
							++waterBldDeployerCount;
						}
					}
					else if (IsDeployerVehicle(c.Foot))
					{
						auto const pUnitDep = static_cast<const UnitClass*>(c.Foot);
						const bool isCyDep = pUnitDep->Type && pUnitDep->Type->DeploysInto
							&& pUnitDep->Type->DeploysInto->ConstructionYard;

						if (isCyDep)
						{
							if (conYardDeployerCount < 1u)
							{
								kept.push_back(c);
								++conYardDeployerCount;
							}
						}
						else
						{
							kept.push_back(c);
						}
					}
					else if (escortCount < maxEscorts)
					{
						kept.push_back(c);
						++escortCount;
					}
				}

				return kept;
			}

			if (primitive == V2PrimitiveId::ScoutZone)
			{
				const bool remnantHunt = IsRemnantHuntActiveV2(pHouse, graph);
				static constexpr size_t kMaxScoutsByFrac[4] = { 1u, 2u, 4u, 6u };
				static constexpr size_t kMaxRemnantScoutsByFrac[4] = { 4u, 8u, 14u, 24u };
				const size_t fracIdx = static_cast<size_t>(std::clamp(static_cast<int>(forceFrac), 0, 3));
				const size_t maxScouts = remnantHunt
					? kMaxRemnantScoutsByFrac[fracIdx]
					: kMaxScoutsByFrac[fracIdx];

				if (keepCount > maxScouts)
					keepCount = maxScouts;
			}

			auto isThrottledCrossGroundCand = [&](const RecruitCandidate& c) -> bool
			{
				if (!c.Foot || IsSpecialistOrDeployerForCrossWaterV2(c.Foot))
					return false;

				auto const pCType = c.Foot->GetTechnoType();

				if (!pCType || c.Foot->WhatAmI() == AbstractType::Aircraft || IsOrConvertsToSelfWaterCrosserV2(pCType))
					return false;

				const int cz = MapClass::Instance.GetMovementZoneType(c.Foot->GetMapCoords(), MovementZone::Normal, c.Foot->OnBridge);
				return !IsFootSameGroundCellV2(pHouse, c.Foot, targetCell, cz, targetGroundZone);
			};

			const bool targetNodeHasEnemy = targetNodeId < graph.NodeCount
				&& (graph.NodeStats[targetNodeId].EnemyGroundArmyVal > 0
					|| graph.NodeStats[targetNodeId].EnemyBuildingCost > 0
					|| graph.NodeStats[targetNodeId].EnemyGroundDefVal > 0);
			const int targetIslandLandCells = (isCrossWaterTarget && targetGroundZone > 1)
				? GetGroundZoneLandCellsV2(targetGroundZone, graph.MatchSerial)
				: 0;
			const int targetIslandCap = (isCrossWaterTarget && targetGroundZone > 1)
				? GetIslandUnitCapacityV2(targetGroundZone, graph.MatchSerial, targetNodeHasEnemy)
				: INT32_MAX;
			const int targetIslandOwnUnits = (targetIslandCap < INT32_MAX)
				? CountOwnGroundUnitsOnZoneV2(pHouse, targetGroundZone)
				: 0;
			const int targetIslandRoomLeft = (targetIslandCap < INT32_MAX)
				? std::max(0, targetIslandCap - targetIslandOwnUnits)
				: INT32_MAX;
			const bool blockQuietMiniIslandDefendFerry = primitive == V2PrimitiveId::DefendOrInterceptZone
				&& isCrossWaterTarget
				&& targetIslandLandCells > 0
				&& targetIslandLandCells < 260
				&& !targetNodeHasEnemy;

			auto trimToMiniIslandRoom = [&](std::vector<RecruitCandidate>& cands) noexcept
			{
				if (!blockQuietMiniIslandDefendFerry && targetIslandRoomLeft == INT32_MAX)
					return;

				const int maxCrossAllowed = blockQuietMiniIslandDefendFerry ? 0 : targetIslandRoomLeft;
				int crossKept = 0;

				std::erase_if(cands, [&](const RecruitCandidate& c)
				{
					if (!isThrottledCrossGroundCand(c))
						return false;

					if (crossKept < maxCrossAllowed)
					{
						++crossKept;
						return false;
					}

					return true;
				});
			};

			if (primitive == V2PrimitiveId::AttackZone
				&& NodeHasHostileCapturableTechOnlyV2(pHouse, graph, targetNodeId, targetCell)
				&& targetNodeId < graph.NodeCount
				&& graph.NodeStats[targetNodeId].EnemyGroundArmyVal == 0
				&& graph.NodeStats[targetNodeId].EnemyAirVal == 0
				&& graph.NodeStats[targetNodeId].EnemyNavalVal == 0)
			{
				// Invulnerable capturable objective (e.g. CTF flag) with no defenders needs an Engineer
				// plus a light escort, not the entire late-game army piled onto an immune building.
				if (keepCount > 8u)
					keepCount = 8u;
			}

			if (primitive == V2PrimitiveId::DefendOrInterceptZone)
			{
				if (defendRoom == 0u)
				{
					pool.clear();
					return pool;
				}

				if (!defendTechOnlyNode && !defendHasThreat)
				{
					// Never hoard an entire late-game army on a quiet zero-enemy node:
					// preserve neural ForceFrac scaling across 3/6/9/12 garrison units while leaving
					// active-threat intercepts uncapped.
					static constexpr size_t kMaxQuietDefendByFrac[4] = { 3u, 6u, 9u, 12u };
					const size_t maxQuietDefend = kMaxQuietDefendByFrac[std::clamp(static_cast<int>(forceFrac), 0, 3)];

					if (keepCount > maxQuietDefend)
						keepCount = maxQuietDefend;
				}

				if (keepCount > defendRoom)
					keepCount = defendRoom;
			}

			if (primitive == V2PrimitiveId::SpecOpsZone)
			{
				// Never vacuum all Engineers into a 1-derrick SpecOps task: cap unmounted Engineers at the
				// number of distinct capturable buildings/bridge-huts in this node so spare Engineers remain
				// free for parallel captures at other nodes! Also cap SpecOps squads at 6 units total.
				int distinctCapturable = 0;

				for (auto const pBld : BuildingClass::Array)
				{
					if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type
						|| !pBld->Type->Capturable || pBld->Type->InvisibleInGame)
					{
						continue;
					}

					const bool neutral = !pBld->Owner || pBld->Owner->IsNeutral();
					const bool hostile = IsHostileHouse(pHouse, pBld->Owner);

					if (!neutral && !hostile)
						continue;

					if (hostile && !IsEnemyBuildingKnownToV2(pHouse, pBld))
						continue;

					if (neutral && !IsCellExploredByV2(pHouse, pBld->GetMapCoords()))
						continue;

					if (ManhattanDist(pBld->GetMapCoords(), targetCell) <= 18)
						++distinctCapturable;
				}

				if (distinctCapturable == 0)
				{
					int bridgeSpan = -1;

					if (BuildingClass* const pHut = NeuralAIv1Muscles::PickBridgeRepairHut(pHouse, bridgeSpan))
					{
						if (ManhattanDist(pHut->GetMapCoords(), targetCell) <= 24)
							++distinctCapturable;
					}
				}

				const size_t maxEngineers = static_cast<size_t>(std::max(1, distinctCapturable));
				const size_t maxSpecTotal = std::min<size_t>(keepCount, 6u);
				std::vector<RecruitCandidate> kept;
				kept.reserve(maxSpecTotal);
				size_t keptEngineers = 0u;

				for (auto const& c : pool)
				{
					if (kept.size() >= maxSpecTotal)
						break;

					const bool isRawEng = !IsLoadedAssaultTransportV2(pHouse, c.Foot)
						&& c.Foot->WhatAmI() == AbstractType::Infantry
						&& static_cast<const InfantryClass*>(c.Foot)->Type
						&& static_cast<const InfantryClass*>(c.Foot)->Type->Engineer;

					if (isRawEng)
					{
						if (keptEngineers < maxEngineers)
						{
							kept.push_back(c);
							++keptEngineers;
						}

						continue;
					}

					const bool isPrimarySpec = IsLoadedAssaultTransportV2(pHouse, c.Foot)
						|| (c.Foot->WhatAmI() == AbstractType::Infantry
							&& static_cast<const InfantryClass*>(c.Foot)->Type
							&& (static_cast<const InfantryClass*>(c.Foot)->Type->Infiltrate
								|| static_cast<const InfantryClass*>(c.Foot)->Type->VehicleThief));

					if (isPrimarySpec)
						kept.push_back(c);
				}

				for (auto const& c : pool)
				{
					if (kept.size() >= maxSpecTotal)
						break;

					const bool isRawEng = !IsLoadedAssaultTransportV2(pHouse, c.Foot)
						&& c.Foot->WhatAmI() == AbstractType::Infantry
						&& static_cast<const InfantryClass*>(c.Foot)->Type
						&& static_cast<const InfantryClass*>(c.Foot)->Type->Engineer;

					if (isRawEng)
						continue;

					const bool already = std::any_of(kept.begin(), kept.end(), [&](const RecruitCandidate& k)
					{
						return k.Uid == c.Uid;
					});

					if (!already)
						kept.push_back(c);
				}

				return kept;
			}

			// Assault wave sizing & embedded Engineers (AttackZone / AmphibiousOrAirborneAssaultZone):
			// preserve all deployers on amphibious/airborne assaults, cap cross-water wave combat troops to
			// clamp(max(2x transport capacity, 16), 16..32), and allow 1-2 free Engineers alongside >= 4 armed escorts.
			if (primitive == V2PrimitiveId::AttackZone
				|| primitive == V2PrimitiveId::AmphibiousOrAirborneAssaultZone)
			{
				const bool isAmphibAssault = (primitive == V2PrimitiveId::AmphibiousOrAirborneAssaultZone);
				const size_t maxAssaultTroops = static_cast<size_t>(
					std::clamp(std::max(ownTransportCapacity * 2, 16), 16, 32));
				size_t combatCap = isAmphibAssault ? std::min(keepCount, maxAssaultTroops) : keepCount;
				const size_t maxSameLandAirliftGround = std::min<size_t>(keepCount, 10u);

				auto isRawEngineerCand = [&](const RecruitCandidate& c) -> bool
				{
					return !IsLoadedAssaultTransportV2(pHouse, c.Foot)
						&& c.Foot->WhatAmI() == AbstractType::Infantry
						&& static_cast<const InfantryClass*>(c.Foot)->Type
						&& static_cast<const InfantryClass*>(c.Foot)->Type->Engineer;
				};

				size_t armedEscorts = 0u;

				for (auto const& c : pool)
				{
					if (!isRawEngineerCand(c) && !IsDeployerVehicle(c.Foot))
						++armedEscorts;
				}

				if (armedEscorts >= 2u && combatCap < 2u)
					combatCap = 2u;

				const size_t maxWaveEng = armedEscorts >= 8u ? 2u : (armedEscorts >= 4u ? 1u : 0u);
				std::vector<RecruitCandidate> kept;
				kept.reserve(pool.size());
				size_t keptCombat = 0u;
				size_t keptSameLandGround = 0u;
				size_t keptEng = 0u;

				for (auto const& c : pool)
				{
					if (isAmphibAssault && !isSameLandmassAmphibAir && IsDeployerVehicle(c.Foot))
					{
						kept.push_back(c);
						continue;
					}

					if (isRawEngineerCand(c))
						continue;

					const bool isGroundAirliftMember = isSameLandmassAmphibAir
						&& !IsFlyerFootV2(c.Foot)
						&& c.Foot->WhatAmI() != AbstractType::Aircraft;

					if (isGroundAirliftMember && keptSameLandGround >= maxSameLandAirliftGround)
						continue;

					if (keptCombat < combatCap)
					{
						kept.push_back(c);
						++keptCombat;

						if (isGroundAirliftMember)
							++keptSameLandGround;
					}
				}

				if (maxWaveEng > 0u)
				{
					for (auto const& c : pool)
					{
						if (!isRawEngineerCand(c))
							continue;

						if (isSameLandmassAmphibAir && keptSameLandGround >= maxSameLandAirliftGround)
							break;

						if (keptEng < maxWaveEng)
						{
							kept.push_back(c);
							++keptEng;

							if (isSameLandmassAmphibAir)
								++keptSameLandGround;
						}
					}
				}

				if (crossWaterSmallSquadThrottled && !isSameLandmassAmphibAir)
				{
					bool keptHasExempt = false;
					size_t keptCrossGround = 0u;

					for (auto const& c : kept)
					{
						if (IsSpecialistOrDeployerForCrossWaterV2(c.Foot))
							keptHasExempt = true;
						else if (isThrottledCrossGroundCand(c))
							++keptCrossGround;
					}

					if (!keptHasExempt && keptCrossGround >= 1u && keptCrossGround < 3u)
					{
						size_t poolCrossGround = 0u;

						for (auto const& c : pool)
						{
							if (!isRawEngineerCand(c) && !IsDeployerVehicle(c.Foot) && isThrottledCrossGroundCand(c))
								++poolCrossGround;
						}

						if (poolCrossGround >= 3u)
						{
							for (auto const& c : pool)
							{
								if (keptCrossGround >= 3u)
									break;

								if (isRawEngineerCand(c) || IsDeployerVehicle(c.Foot) || !isThrottledCrossGroundCand(c))
									continue;

								const bool already = std::any_of(kept.begin(), kept.end(), [&](const RecruitCandidate& k)
								{
									return k.Uid == c.Uid;
								});

								if (!already)
								{
									kept.push_back(c);
									++keptCrossGround;
								}
							}
						}
						else if (kept.size() > keptCrossGround)
						{
							std::erase_if(kept, [&](const RecruitCandidate& c)
							{
								return isThrottledCrossGroundCand(c);
							});
						}
					}
				}

				trimToMiniIslandRoom(kept);
				return kept;
			}

			if (primitive == V2PrimitiveId::HarassEcoZone && keepCount > 16u)
				keepCount = 16u;

			// Anti-trickle cohesion floor: bring at least 2 units on Assault/NavalStrike when >= 2 eligible units exist
			if ((primitive == V2PrimitiveId::AttackZone || primitive == V2PrimitiveId::NavalStrikeZone)
				&& pool.size() >= 2u && keepCount < 2u)
			{
				keepCount = 2u;
			}

			if (primitive == V2PrimitiveId::DefendOrInterceptZone && crossWaterSmallSquadThrottled)
			{
				size_t keptCrossGround = 0u;
				const size_t initialKeep = std::min(keepCount, pool.size());

				for (size_t i = 0u; i < initialKeep; ++i)
				{
					if (isThrottledCrossGroundCand(pool[i]))
						++keptCrossGround;
				}

				if (keptCrossGround >= 1u && keptCrossGround < 3u)
				{
					size_t poolCrossGround = 0u;

					for (auto const& c : pool)
					{
						if (isThrottledCrossGroundCand(c))
							++poolCrossGround;
					}

					std::vector<RecruitCandidate> adjusted;
					adjusted.reserve(std::min(pool.size(), std::max(initialKeep, size_t { 3u })));

					for (size_t i = 0u; i < initialKeep; ++i)
						adjusted.push_back(pool[i]);

					if (poolCrossGround >= 3u && defendRoom >= 3u)
					{
						for (size_t i = initialKeep; i < pool.size() && keptCrossGround < 3u; ++i)
						{
							if (!isThrottledCrossGroundCand(pool[i]))
								continue;

							if (adjusted.size() >= defendRoom)
							{
								auto itDrop = std::find_if(adjusted.rbegin(), adjusted.rend(), [&](const RecruitCandidate& c)
								{
									return !isThrottledCrossGroundCand(c);
								});

								if (itDrop == adjusted.rend())
									break;

								adjusted.erase(itDrop.base() - 1);
							}

							adjusted.push_back(pool[i]);
							++keptCrossGround;
						}
					}
					else if (adjusted.size() > keptCrossGround)
					{
						std::erase_if(adjusted, [&](const RecruitCandidate& c)
						{
							return isThrottledCrossGroundCand(c);
						});
					}

					trimToMiniIslandRoom(adjusted);
					return adjusted;
				}
			}

			trimToMiniIslandRoom(pool);

			if (keepCount < pool.size())
				pool.resize(keepCount);

			return pool;
		}

		inline bool IsPositiveFiniteDoubleBits(double val) noexcept
		{
			uint64_t bits = 0u;
			std::memcpy(&bits, &val, sizeof(bits));
			return bits > 0u && bits < 0x7FF0000000000000ull;
		}

		bool WeaponCanDamageBuildingV2(const WeaponTypeClass* pW, const BuildingTypeClass* pBldType) noexcept
		{
			if (!pW || !pBldType || GetEffectiveWeaponDamageV2(pW) <= 0 || !pW->Warhead
				|| pW->Suicide || pW->NeverUse || pW->Camera || pW->DrainWeapon)
			{
				return false;
			}

			auto const pWH = pW->Warhead;

			if (pWH->MindControl || pWH->Parasite || pWH->Psychedelic
				|| pWH->BombDisarm || pWH->ElectricAssault)
			{
				return false;
			}

			if (pW->Projectile && !pW->Projectile->AG)
				return false;

			// Read via GeneralUtils::GetWarheadVersusArmor so all Ares/Phobos custom ArmorTypes (>= 11,
			// e.g. ConYards, Defenses, Shipyards, Tech buildings) and custom Verses are honored accurately.
			return IsPositiveFiniteDoubleBits(
				GeneralUtils::GetWarheadVersusArmor(const_cast<WarheadTypeClass*>(pWH), pBldType->Armor));
		}

		bool CanFootDamageBuildingV2(const FootClass* pFoot, const BuildingClass* pBld,
			int& outMaxRangeLeptons) noexcept
		{
			outMaxRangeLeptons = 0;

			if (!pFoot || !pBld || !pFoot->IsAlive || pFoot->InLimbo || !pBld->IsAlive || pBld->InLimbo)
				return false;

			if (!pBld->Type || pBld->Type->Immune
				|| (pBld->Type->Insignificant && !pBld->Type->Capturable)
				|| pBld->Type->InvisibleInGame)
			{
				return false;
			}

			if (pFoot->WhatAmI() == AbstractType::Aircraft)
				return false;

			auto const pType = pFoot->GetTechnoType();

			if (!pType || pType->Insignificant || IsDeployerVehicle(pFoot) || IsHarvesterUnit(pFoot)
				|| IsLoadedAssaultTransportV2(pFoot->Owner, pFoot))
			{
				return false;
			}

			if (pFoot->WhatAmI() == AbstractType::Infantry)
			{
				auto const pInf = static_cast<const InfantryClass*>(pFoot);

				if (!pInf->Type || pInf->Type->Engineer
					|| (pInf->Type->Infiltrate && pInf->Type->Agent)
					|| pInf->Type->VehicleThief)
				{
					return false;
				}

				if (pInf->Type->C4 && pBld->Type->CanC4)
				{
					outMaxRangeLeptons = 512;
					return true;
				}
			}

			bool canHit = false;

			for (int slot = 0; slot < 2; ++slot)
			{
				auto const pWS = pFoot->GetWeapon(slot);
				const WeaponTypeClass* const pW = pWS ? pWS->WeaponType : nullptr;

				if (WeaponCanDamageBuildingV2(pW, pBld->Type))
				{
					canHit = true;

					if (pW->Range > outMaxRangeLeptons)
						outMaxRangeLeptons = pW->Range;
				}
			}

			if (!canHit && pType->OpenTopped && pFoot->Passengers.NumPassengers > 0)
			{
				for (FootClass* pPass = pFoot->Passengers.GetFirstPassenger();
					pPass != nullptr;
					pPass = abstract_cast<FootClass*>(pPass->NextObject))
				{
					for (int slot = 0; slot < 2; ++slot)
					{
						auto const pWS = pPass->GetWeapon(slot);
						const WeaponTypeClass* const pW = pWS ? pWS->WeaponType : nullptr;

						if (WeaponCanDamageBuildingV2(pW, pBld->Type))
						{
							canHit = true;

							if (pW->Range > outMaxRangeLeptons)
								outMaxRangeLeptons = pW->Range;
						}
					}
				}
			}

			return canHit;
		}

		void OrderFootAttackBuildingV2(FootClass* pFoot, BuildingClass* pBld) noexcept
		{
			if (!pFoot || !pBld)
				return;

			auto const pType = pFoot->GetTechnoType();

			if (pType && pFoot->WhatAmI() != AbstractType::Aircraft
				&& !pType->Naval && !IsSelfWaterCrosser(pType)
				&& NeuralAIv1Muscles::IsBuildingInWaterForV2(pBld))
			{
				if (NeuralAIv1Muscles::OrderShoreFireForV2(pFoot, pBld))
					return;
			}

			NeuralAIv1Muscles::OrderFootAttack(pFoot, pBld);
		}

		bool WeaponCanDamageGroundTechnoV2(const WeaponTypeClass* pW, const TechnoTypeClass* pTargetType) noexcept
		{
			if (!pW || !pTargetType || GetEffectiveWeaponDamageV2(pW) <= 0 || !pW->Warhead
				|| pW->Suicide || pW->NeverUse || pW->Camera || pW->DrainWeapon)
			{
				return false;
			}

			auto const pWH = pW->Warhead;

			if (pWH->MindControl || pWH->Psychedelic
				|| pWH->BombDisarm || pWH->ElectricAssault)
			{
				return false;
			}

			if (pW->Projectile && !pW->Projectile->AG)
				return false;

			return IsPositiveFiniteDoubleBits(
				GeneralUtils::GetWarheadVersusArmor(const_cast<WarheadTypeClass*>(pWH), pTargetType->Armor));
		}

		bool CanFootDamageGroundUnitV2(const FootClass* pFoot, const UnitClass* pTarget,
			int& outMaxRangeLeptons) noexcept
		{
			outMaxRangeLeptons = 0;

			if (!pFoot || !pTarget || !pFoot->IsAlive || pFoot->InLimbo || !pTarget->IsAlive || pTarget->InLimbo)
				return false;

			if (!pTarget->Type || pTarget->Type->Immune || pTarget->Type->Insignificant)
				return false;

			auto const pType = pFoot->GetTechnoType();

			if (!pType || pType->Insignificant || IsDeployerVehicle(pFoot) || IsHarvesterUnit(pFoot)
				|| IsLoadedAssaultTransportV2(pFoot->Owner, pFoot))
			{
				return false;
			}

			if (pFoot->WhatAmI() == AbstractType::Infantry)
			{
				auto const pInf = static_cast<const InfantryClass*>(pFoot);

				if (!pInf->Type || pInf->Type->Engineer
					|| (pInf->Type->Infiltrate && pInf->Type->Agent)
					|| pInf->Type->VehicleThief || pInf->Type->Doggie)
				{
					return false;
				}
			}

			bool canHit = false;

			for (int slot = 0; slot < 2; ++slot)
			{
				auto const pWS = pFoot->GetWeapon(slot);
				const WeaponTypeClass* const pW = pWS ? pWS->WeaponType : nullptr;

				if (WeaponCanDamageGroundTechnoV2(pW, pTarget->Type))
				{
					canHit = true;

					if (pW->Range > outMaxRangeLeptons)
						outMaxRangeLeptons = pW->Range;
				}
			}

			if (!canHit && pType->OpenTopped && pFoot->Passengers.NumPassengers > 0)
			{
				for (FootClass* pPass = pFoot->Passengers.GetFirstPassenger();
					pPass != nullptr;
					pPass = abstract_cast<FootClass*>(pPass->NextObject))
				{
					for (int slot = 0; slot < 2; ++slot)
					{
						auto const pWS = pPass->GetWeapon(slot);
						const WeaponTypeClass* const pW = pWS ? pWS->WeaponType : nullptr;

						if (WeaponCanDamageGroundTechnoV2(pW, pTarget->Type))
						{
							canHit = true;

							if (pW->Range > outMaxRangeLeptons)
								outMaxRangeLeptons = pW->Range;
						}
					}
				}
			}

			return canHit;
		}

		inline bool CanLiveTechnoShootAirV2(const TechnoClass* pTech) noexcept
		{
			if (!pTech)
				return false;

			for (int slot = 0; slot < 2; ++slot)
			{
				auto const pWS = pTech->GetWeapon(slot);
				const WeaponTypeClass* const pW = pWS ? pWS->WeaponType : nullptr;

				if (GetEffectiveWeaponDamageV2(pW) > 0 && !pW->NeverUse && !pW->Camera
					&& pW->Projectile && pW->Projectile->AA)
				{
					return true;
				}
			}

			return false;
		}

		bool HasKnownHostilePoweredDefensesNearV2(const HouseClass* pHouse, CellStruct center, int radiusCells) noexcept
		{
			if (!pHouse || center == CellStruct::Empty || radiusCells <= 0)
				return false;

			for (auto const pBld : BuildingClass::Array)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type
					|| pBld->Type->InvisibleInGame
					|| !IsHostileHouse(pHouse, pBld->Owner)
					|| !pBld->Type->IsBaseDefense || !pBld->Type->Powered
					|| !IsEnemyBuildingKnownToV2(pHouse, pBld))
				{
					continue;
				}

				if (ManhattanDist(pBld->GetMapCoords(), center) <= radiusCells)
					return true;
			}

			return false;
		}

		int CountKnownEnemyAANearCellV2(const HouseClass* pHouse, CellStruct cell, int radiusCells) noexcept
		{
			if (!pHouse || cell == CellStruct::Empty || radiusCells <= 0)
				return 0;

			int count = 0;

			for (auto const pBld : BuildingClass::Array)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type
					|| pBld->Type->InvisibleInGame
					|| !IsHostileHouse(pHouse, pBld->Owner)
					|| !pBld->Type->IsBaseDefense
					|| !CanTechnoTypeShootAirV2(pBld->Type)
					|| !IsEnemyBuildingKnownToV2(pHouse, pBld))
				{
					continue;
				}

				if (ManhattanDist(pBld->GetMapCoords(), cell) <= radiusCells)
					++count;
			}

			for (auto const pFoot : FootClass::Array)
			{
				if (!pFoot || !pFoot->IsAlive || pFoot->InLimbo || !pFoot->Owner
					|| !IsHostileHouse(pHouse, pFoot->Owner)
					|| IsHarvesterUnit(pFoot) || IsDeployerVehicle(pFoot))
				{
					continue;
				}

				auto const pType = pFoot->GetTechnoType();

				if (!pType || pType->Insignificant || pType->Slaved || pFoot->SlaveOwner != nullptr)
					continue;

				const CellStruct fc = pFoot->GetMapCoords();

				if (ManhattanDist(fc, cell) > radiusCells || !IsCellKnownToV2(pHouse, fc)
					|| IsHostileTechnoHiddenV2(pHouse, pFoot))
				{
					continue;
				}

				bool canShootAir = CanLiveTechnoShootAirV2(pFoot);

				if (!canShootAir && pType->OpenTopped && pFoot->Passengers.NumPassengers > 0)
				{
					for (FootClass* pPass = pFoot->Passengers.GetFirstPassenger();
						pPass != nullptr;
						pPass = abstract_cast<FootClass*>(pPass->NextObject))
					{
						if (CanLiveTechnoShootAirV2(pPass))
						{
							canShootAir = true;
							break;
						}
					}
				}

				if (canShootAir)
					++count;
			}

			return count;
		}

		int CountKnownEnemyCombatNearCellV2(const HouseClass* pHouse, CellStruct cell, int radiusCells) noexcept
		{
			if (!pHouse || cell == CellStruct::Empty || radiusCells <= 0)
				return 0;

			int count = 0;

			for (auto const pFoot : FootClass::Array)
			{
				if (!pFoot || !pFoot->IsAlive || pFoot->InLimbo || !pFoot->Owner
					|| !IsHostileHouse(pHouse, pFoot->Owner)
					|| IsHarvesterUnit(pFoot) || IsDeployerVehicle(pFoot))
				{
					continue;
				}

				auto const pType = pFoot->GetTechnoType();

				if (!pType || pType->Insignificant || pType->Slaved || pFoot->SlaveOwner != nullptr)
					continue;

				const CellStruct fc = pFoot->GetMapCoords();

				if (ManhattanDist(fc, cell) > radiusCells || !IsCellKnownToV2(pHouse, fc)
					|| IsHostileTechnoHiddenV2(pHouse, pFoot))
				{
					continue;
				}

				bool isCombat = false;

				for (int slot = 0; slot < 2; ++slot)
				{
					auto const pWS = pFoot->GetWeapon(slot);
					const WeaponTypeClass* const pW = pWS ? pWS->WeaponType : nullptr;

					if (GetEffectiveWeaponDamageV2(pW) > 0 && !pW->NeverUse && !pW->Camera && !pW->DrainWeapon)
					{
						isCombat = true;
						break;
					}
				}

				if (!isCombat && pType->OpenTopped && pFoot->Passengers.NumPassengers > 0)
					isCombat = true;

				if (!isCombat && pFoot->WhatAmI() == AbstractType::Infantry)
				{
					auto const pInf = static_cast<const InfantryClass*>(pFoot);

					if (pInf->Type && pInf->Type->C4)
						isCombat = true;
				}

				if (isCombat)
					++count;
			}

			return count;
		}

		TechnoClass* FindBestEnemyEcoTargetV2(const HouseClass* pHouse, const FootClass* pFoot,
			CellStruct center, int radiusCells, bool allowCrossWater) noexcept
		{
			if (!pHouse || !pFoot || !pFoot->IsAlive || pFoot->InLimbo
				|| center == CellStruct::Empty || radiusCells <= 0)
			{
				return nullptr;
			}

			auto const pType = pFoot->GetTechnoType();

			if (!pType || pType->Insignificant || IsDeployerVehicle(pFoot) || IsHarvesterUnit(pFoot)
				|| IsLoadedAssaultTransportV2(pHouse, pFoot)
				|| GetCachedRoleId(pType) == V2RoleId::TransportCarryall)
			{
				return nullptr;
			}

			if (pFoot->WhatAmI() == AbstractType::Infantry)
			{
				auto const pInf = static_cast<const InfantryClass*>(pFoot);

				if (!pInf->Type || pInf->Type->Engineer
					|| (pInf->Type->Infiltrate && pInf->Type->Agent)
					|| pInf->Type->VehicleThief || pInf->Type->Doggie)
				{
					return nullptr;
				}
			}

			const CellStruct footCell = pFoot->GetMapCoords();
			const bool isAir = pFoot->WhatAmI() == AbstractType::Aircraft;
			const bool isFlyer = IsFlyerFootV2(pFoot);
			const bool isSub = IsSubterraneanFootV2(pFoot);
			const bool selfWater = isAir || isFlyer || IsSelfWaterCrosser(pType);
			const bool pureNaval = pType->Naval && !isFlyer && !IsAmphibiousLandAndWaterV2(pType);
			const int footZone = (!selfWater && !pureNaval && !isSub)
				? MapClass::Instance.GetMovementZoneType(footCell, MovementZone::Normal, pFoot->OnBridge)
				: 0;
			const int subZone = isSub
				? MapClass::Instance.GetMovementZoneType(footCell, MovementZone::Subterrannean, false)
				: 0;

			TechnoClass* pBest = nullptr;
			int32_t bestScore = INT32_MIN;
			DWORD bestUid = 0u;

			for (auto const pUnit : UnitClass::Array)
			{
				if (!pUnit || !pUnit->IsAlive || pUnit->InLimbo || !pUnit->Type
					|| !IsHostileHouse(pHouse, pUnit->Owner)
					|| !IsHarvesterUnit(pUnit)
					|| pUnit->Type->Immune || pUnit->Type->Insignificant)
				{
					continue;
				}

				if (pUnit->IsInAir() && !CanLiveTechnoShootAirV2(pFoot))
					continue;

				const CellStruct uc = pUnit->GetMapCoords();

				if (ManhattanDist(uc, center) > radiusCells)
					continue;

				if (IsHostileTechnoHiddenV2(pHouse, pUnit) || !IsCellKnownToV2(pHouse, uc))
					continue;

				int maxRangeLeptons = 0;

				if (!CanFootDamageGroundUnitV2(pFoot, pUnit, maxRangeLeptons))
					continue;

				const int dist = ManhattanDist(footCell, uc);
				const bool inRangeNow = (maxRangeLeptons > 0 && dist * 256 <= maxRangeLeptons);

				if (pureNaval)
				{
					if (!inRangeNow
						&& NeuralAIv1Muscles::IsOutOfNavalReach(const_cast<FootClass*>(pFoot), uc, maxRangeLeptons))
					{
						continue;
					}
				}
				else if (!inRangeNow && !selfWater && !allowCrossWater)
				{
					if (isSub)
					{
						const int targetSubZone = MapClass::Instance.GetMovementZoneType(uc, MovementZone::Subterrannean, false);

						if (subZone > 1 && targetSubZone > 1 && subZone != targetSubZone)
							continue;
					}
					else
					{
						const int targetZone = MapClass::Instance.GetMovementZoneType(uc, MovementZone::Normal, pUnit->OnBridge);

						if (footZone > 1 && targetZone > 1 && footZone != targetZone)
							continue;

						if (targetZone <= 1)
						{
							auto const pUCell = MapClass::Instance.TryGetCellAt(uc);

							if (pUCell && pUCell->LandType == LandType::Water && !pUnit->OnBridge)
								continue;
						}
					}
				}

				int32_t score = 5000 - dist * 60;

				if (HealthBelowPercent(pUnit, 75))
					score += 1200;

				if (!pBest || score > bestScore || (score == bestScore && pUnit->UniqueID < bestUid))
				{
					pBest = pUnit;
					bestScore = score;
					bestUid = pUnit->UniqueID;
				}
			}

			for (auto const pBld : BuildingClass::Array)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type
					|| !IsHostileHouse(pHouse, pBld->Owner)
					|| !IsEnemyBuildingKnownToV2(pHouse, pBld)
					|| pBld->Type->Immune || pBld->Type->InvisibleInGame)
				{
					continue;
				}

				if (!(pBld->Type->Refinery || pBld->Type->ResourceDestination || pBld->Type->ProduceCashAmount > 0))
					continue;

				const CellStruct bc = pBld->GetMapCoords();

				if (ManhattanDist(bc, center) > radiusCells)
					continue;

				int maxRangeLeptons = 0;

				if (isAir)
				{
					bool airCanHit = false;

					for (int slot = 0; slot < 2; ++slot)
					{
						auto const pWS = pFoot->GetWeapon(slot);
						const WeaponTypeClass* const pW = pWS ? pWS->WeaponType : nullptr;

						if (WeaponCanDamageBuildingV2(pW, pBld->Type))
						{
							airCanHit = true;

							if (pW->Range > maxRangeLeptons)
								maxRangeLeptons = pW->Range;
						}
					}

					if (!airCanHit)
						continue;
				}
				else if (!CanFootDamageBuildingV2(pFoot, pBld, maxRangeLeptons))
					continue;

				const int dist = ManhattanDist(footCell, bc);
				const bool inRangeNow = (maxRangeLeptons > 0 && dist * 256 <= maxRangeLeptons);

				if (pureNaval)
				{
					if (!inRangeNow
						&& NeuralAIv1Muscles::IsOutOfNavalReach(const_cast<FootClass*>(pFoot), bc, maxRangeLeptons))
					{
						continue;
					}
				}
				else if (!inRangeNow && !selfWater && !allowCrossWater)
				{
					if (NeuralAIv1Muscles::IsBuildingInWaterForV2(pBld))
					{
						if (!NeuralAIv1Muscles::HasShoreFiringCellForV2(const_cast<FootClass*>(pFoot), pBld))
							continue;
					}
					else if (isSub)
					{
						const int bldSubZone = MapClass::Instance.GetMovementZoneType(bc, MovementZone::Subterrannean, false);

						if (subZone > 1 && bldSubZone > 1 && subZone != bldSubZone)
							continue;
					}
					else
					{
						const int bldZone = BuildingGroundZoneV2(pBld);

						if (footZone > 1 && bldZone > 1 && footZone != bldZone)
							continue;
					}
				}

				const int32_t score = 3200 - dist * 50;

				if (!pBest || score > bestScore || (score == bestScore && pBld->UniqueID < bestUid))
				{
					pBest = pBld;
					bestScore = score;
					bestUid = pBld->UniqueID;
				}
			}

			return pBest;
		}

		BuildingClass* FindNearestDamageableEnemyBuildingV2(const HouseClass* pHouse, FootClass* pFoot,
			CellStruct center, int maxRadiusCells, bool preferBaseDefenses = false,
			bool prioritizeKeyStructures = false) noexcept
		{
			if (!pHouse || !pFoot || !pFoot->IsAlive || pFoot->InLimbo)
				return nullptr;

			auto const pType = pFoot->GetTechnoType();

			if (!pType)
				return nullptr;

			const CellStruct footCell = pFoot->GetMapCoords();
			const bool selfWater = IsSelfWaterCrosser(pType);
			const bool pureNaval = pType->Naval && !pType->JumpJet && pType->SpeedType != SpeedType::Hover
				&& pType->MovementZone != MovementZone::Amphibious
				&& pType->MovementZone != MovementZone::AmphibiousDestroyer
				&& pType->MovementZone != MovementZone::AmphibiousCrusher;
			const int footZone = (!selfWater && !pureNaval)
				? MapClass::Instance.GetMovementZoneType(footCell, MovementZone::Normal, pFoot->OnBridge)
				: 0;
			const bool hasPoweredDefs = HasKnownHostilePoweredDefensesNearV2(pHouse, center, std::max(maxRadiusCells, 22));

			BuildingClass* pBest = nullptr;
			int32_t bestScore = INT32_MIN;
			DWORD bestUid = 0u;

			for (auto const pBld : BuildingClass::Array)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type
					|| !IsHostileHouse(pHouse, pBld->Owner)
					|| !IsEnemyBuildingKnownToV2(pHouse, pBld))
				{
					continue;
				}

				const CellStruct bldCell = pBld->GetMapCoords();

				if (ManhattanDist(bldCell, center) > maxRadiusCells)
					continue;

				int maxRangeLeptons = 0;

				if (!CanFootDamageBuildingV2(pFoot, pBld, maxRangeLeptons))
					continue;

				const int distToFoot = ManhattanDist(footCell, bldCell);
				const bool inRangeNow = (maxRangeLeptons > 0 && distToFoot * 256 <= maxRangeLeptons);

				if (pureNaval)
				{
					if (!inRangeNow && NeuralAIv1Muscles::IsOutOfNavalReach(pFoot, bldCell, maxRangeLeptons))
						continue;
				}
				else if (!inRangeNow && !selfWater)
				{
					if (NeuralAIv1Muscles::IsBuildingInWaterForV2(pBld))
					{
						if (!NeuralAIv1Muscles::HasShoreFiringCellForV2(pFoot, pBld))
							continue;
					}
					else
					{
						const int bldZone = BuildingGroundZoneV2(pBld);

						if (footZone > 1 && bldZone > 1 && footZone != bldZone)
							continue;
					}
				}

				const int coalTarget = NeuralAIv1Muscles::GetCoalitionTargetHouseForV2(const_cast<HouseClass*>(pHouse));
				int32_t score = 4000 - distToFoot * (prioritizeKeyStructures ? 80 : 120);

				if (coalTarget >= 0 && pBld->Owner)
				{
					if (pBld->Owner->ArrayIndex == coalTarget)
						score += 1800;
					else if (NeuralAIv1Muscles::IsTacitTrucePartnerForV2(const_cast<HouseClass*>(pHouse), pBld->Owner))
						score -= 2500;
				}

				if (preferBaseDefenses && pBld->Type->IsBaseDefense)
				{
					score += inRangeNow ? 2200 : 1800;
				}
				else if (pBld->Type->ToProtect)
					score += prioritizeKeyStructures ? 3000 : 1200;
				else if (pBld->Type->ConstructionYard)
					score += prioritizeKeyStructures ? 2800 : 600;
				else if (pBld->Type->SuperWeapon != -1)
					score += prioritizeKeyStructures ? 2400 : 500;
				else if (hasPoweredDefs && pBld->Type->PowerBonus > pBld->Type->PowerDrain && !pBld->Type->IsBaseDefense)
					score += prioritizeKeyStructures ? 2200 : 1500;
				else if (pBld->Type->Factory != AbstractType::None)
					score += prioritizeKeyStructures ? 2000 : 350;
				else if (pBld->Type->Refinery || pBld->Type->ResourceDestination)
					score += prioritizeKeyStructures ? 1600 : 300;

				if (pBld->Occupants.Count > 0)
				{
					score += 900;

					for (int slot = 0; slot < 2; ++slot)
					{
						auto const pWS = pFoot->GetWeapon(slot);
						const WeaponTypeClass* const pW = pWS ? pWS->WeaponType : nullptr;

						if (pW && pW->Warhead
							&& (pW->Warhead->PenetratesBunker || pW->Warhead->Fire
								|| pW->Warhead->Radiation || pW->Warhead->Poison || pW->Warhead->Culling))
						{
							score += 1200;
							break;
						}
					}
				}

				if (!pBest || score > bestScore || (score == bestScore && pBld->UniqueID < bestUid))
				{
					pBest = pBld;
					bestScore = score;
					bestUid = pBld->UniqueID;
				}
			}

			return pBest;
		}

		TechnoClass* FindBestEnemyInNode(const HouseClass* pHouse, CellStruct anchorCell, int radiusCells,
			bool preferEco, bool preferKeyBuilding, bool requireAirborne) noexcept
		{
			TechnoClass* pBest = nullptr;
			int32_t bestScore = -1;
			DWORD bestUid = 0u;
			const bool hasPoweredDefs = (preferKeyBuilding || preferEco)
				&& HasKnownHostilePoweredDefensesNearV2(pHouse, anchorCell, 22);

			for (auto const pTech : TechnoClass::Array)
			{
				if (!pTech || !pTech->IsAlive || pTech->InLimbo || !IsHostileHouse(pHouse, pTech->Owner))
					continue;

				const CellStruct cell = pTech->GetMapCoords();

				if (ManhattanDist(cell, anchorCell) > radiusCells)
					continue;

				const bool isBuilding = pTech->WhatAmI() == AbstractType::Building;

				if (isBuilding)
				{
					auto const pBld = static_cast<const BuildingClass*>(pTech);

					if (!IsEnemyBuildingKnownToV2(pHouse, pBld))
						continue;
				}
				else
				{
					if (IsHostileTechnoHiddenV2(pHouse, pTech) || !IsCellKnownToV2(pHouse, cell))
						continue;
				}

				if (requireAirborne && (isBuilding || !pTech->IsInAir()))
					continue;

				auto const pType = pTech->GetTechnoType();

				if (!pType || pType->Immune)
					continue;

				if (isBuilding && static_cast<const BuildingTypeClass*>(pType)->InvisibleInGame)
					continue;

				int32_t score = UnitValueEstimate(pType);

				if (preferEco)
				{
					if (auto const pFootTech = abstract_cast<const FootClass*>(pTech);
						pFootTech && IsHarvesterUnit(pFootTech))
					{
						score += 4000;
					}
					else if (isBuilding)
					{
						auto const pBT = static_cast<const BuildingTypeClass*>(pType);

						if (pBT->Refinery || pBT->ResourceDestination || pBT->ProduceCashAmount > 0)
							score += 3200;
					}
				}

				if (preferKeyBuilding && !isBuilding)
				{
					if (auto const pFootTech = abstract_cast<const FootClass*>(pTech);
						pFootTech && IsHarvesterUnit(pFootTech)
						&& CountKnownEnemyAANearCellV2(pHouse, cell, 12) <= 1)
					{
						score += 3500;
					}
				}

				if (isBuilding)
				{
					auto const pBT = static_cast<const BuildingTypeClass*>(pType);

					if (pBT->ToProtect)
						score += 8000;

					if (preferKeyBuilding)
					{
						if (pBT->ConstructionYard)
							score += 6000;
						else if (pBT->SuperWeapon != -1)
							score += 5500;
						else if (pBT->Factory != AbstractType::None)
							score += 3500;
						else if (pBT->PowerBonus > pBT->PowerDrain)
							score += 2000;
					}

					if (hasPoweredDefs && pBT->PowerBonus > pBT->PowerDrain && !pBT->IsBaseDefense)
						score += 2400;
				}

				const int dist = ManhattanDist(cell, anchorCell);
				score -= dist * 16;

				if (!pBest || score > bestScore || (score == bestScore && pTech->UniqueID < bestUid))
				{
					pBest = pTech;
					bestScore = score;
					bestUid = pTech->UniqueID;
				}
			}

			return pBest;
		}

		BuildingClass* FindSpecOpsBuildingInNode(const HouseClass* pHouse, CellStruct anchorCell,
			uint8_t posture, const std::vector<DWORD>* pExcludeUids) noexcept
		{
			BuildingClass* pBest = nullptr;
			int32_t bestScore = -1;
			DWORD bestUid = 0u;

			for (auto const pBld : BuildingClass::Array)
			{
				// Capturable neutral tech landmarks (Oil Derricks, Hospitals, Airports, etc.) are marked Insignificant=yes
				// in RA2/YR/mods so owning them does not keep a defeated house alive; never skip Capturable buildings here.
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type
					|| (pBld->Type->Insignificant && !pBld->Type->Capturable)
					|| pBld->Type->InvisibleInGame)
				{
					continue;
				}

				if (pExcludeUids
					&& std::find(pExcludeUids->begin(), pExcludeUids->end(), pBld->UniqueID) != pExcludeUids->end())
				{
					continue;
				}

				const CellStruct cell = pBld->GetMapCoords();

				if (ManhattanDist(cell, anchorCell) > 18)
					continue;

				const bool neutral = !pBld->Owner || pBld->Owner->IsNeutral();
				const bool hostile = IsHostileHouse(pHouse, pBld->Owner);

				if (!neutral && !hostile)
					continue;

				if (hostile && !IsEnemyBuildingKnownToV2(pHouse, pBld))
					continue;

				if (neutral && !IsCellExploredByV2(pHouse, cell))
					continue;

				int32_t score = -1;

				if (posture == static_cast<uint8_t>(V2Posture::Standard))
				{
					if (!pBld->Type->Capturable)
						continue;

					score = pBld->Type->ProduceCashAmount > 0 ? 5000 : (neutral ? 3000 : 2500);

					if (hostile && pBld->Type->Immune && pBld->Type->Capturable && !pBld->Type->Insignificant)
						score += 9000;

					if (pBld->Type->ConstructionYard)
						score += 4000;
				}
				else if (posture == static_cast<uint8_t>(V2Posture::Cautious))
				{
					if (!hostile || !pBld->Type->Spyable)
						continue;

					score = 1500;

					if (pBld->Type->PowerBonus > pBld->Type->PowerDrain)
						score += 2500;
					else if (pBld->Type->Refinery || pBld->Type->ResourceDestination)
						score += 2200;
					else if (pBld->Type->Radar || pBld->Type->SpySat)
						score += 2000;
					else if (pBld->Type->Factory != AbstractType::None)
						score += 1800;
				}
				else
				{
					if (!hostile || (pBld->Type->Immune && !pBld->Type->CanC4))
						continue;

					score = pBld->Type->Cost > 0 ? pBld->Type->Cost : 600;

					if (pBld->Type->ToProtect)
						score += 6000;
					else if (pBld->Type->SuperWeapon != -1)
						score += 5000;
					else if (pBld->Type->ConstructionYard)
						score += 4500;
					else if (pBld->Type->Factory != AbstractType::None)
						score += 2500;
				}

				score -= ManhattanDist(cell, anchorCell) * 20;

				if (score > bestScore || (score == bestScore && pBld->UniqueID < bestUid))
				{
					pBest = pBld;
					bestScore = score;
					bestUid = pBld->UniqueID;
				}
			}

			return pBest;
		}

		UnitClass* FindStealableEnemyVehicleInNode(const HouseClass* pHouse, CellStruct anchorCell) noexcept
		{
			UnitClass* pBest = nullptr;
			int32_t bestScore = -1;
			DWORD bestUid = 0u;

			for (auto const pUnit : UnitClass::Array)
			{
				if (!pUnit || !pUnit->IsAlive || pUnit->InLimbo || !pUnit->Type || !IsHostileHouse(pHouse, pUnit->Owner))
					continue;

				if (pUnit->Type->Naval || pUnit->Type->JumpJet || pUnit->Type->ConsideredAircraft || pUnit->IsInAir())
					continue;

				if (IsHostileTechnoHiddenV2(pHouse, pUnit))
					continue;

				const CellStruct cell = pUnit->GetMapCoords();

				if (ManhattanDist(cell, anchorCell) > 18 || !IsCellKnownToV2(pHouse, cell))
					continue;

				int32_t score = std::max(200, pUnit->Type->Cost);

				if (pUnit->Type->DeploysInto && pUnit->Type->DeploysInto->ConstructionYard)
					score += 4000;
				else if (pUnit->Type->Harvester || pUnit->Type->ResourceGatherer)
					score += 1800;

				score -= ManhattanDist(cell, anchorCell) * 20;

				if (!pBest || score > bestScore || (score == bestScore && pUnit->UniqueID < bestUid))
				{
					pBest = pUnit;
					bestScore = score;
					bestUid = pUnit->UniqueID;
				}
			}

			return pBest;
		}

		std::vector<DWORD> CollectClaimedCapturableUidsV2(const HouseClass* pHouse,
			const V2HouseRuntimeState* pState, DWORD ignoreFootUid) noexcept
		{
			std::vector<DWORD> claimed;

			if (!pHouse)
				return claimed;

			for (auto const pOther : InfantryClass::Array)
			{
				if (!pOther || pOther->Owner != pHouse || !pOther->IsAlive || pOther->InLimbo
					|| !pOther->Type || !pOther->Type->Engineer || pOther->UniqueID == ignoreFootUid)
				{
					continue;
				}

				if (IsEngineerEnteringOrCapturingV2(pOther))
				{
					BuildingClass* pTargetBld = abstract_cast<BuildingClass*>(pOther->Destination);

					if (!pTargetBld)
						pTargetBld = abstract_cast<BuildingClass*>(pOther->ArchiveTarget);

					if (!pTargetBld)
						pTargetBld = abstract_cast<BuildingClass*>(pOther->Target);

					if (!pTargetBld)
						pTargetBld = abstract_cast<BuildingClass*>(pOther->GetNthLink(0));

					if (!pTargetBld && pOther->Destination)
					{
						const CellStruct dstCell = CellClass::Coord2Cell(pOther->Destination->GetCoords());

						for (auto const pBld : BuildingClass::Array)
						{
							if (pBld && pBld->IsAlive && !pBld->InLimbo && pBld->Type && pBld->Type->Capturable
								&& ManhattanDist(pBld->GetMapCoords(), dstCell) <= 4)
							{
								pTargetBld = pBld;
								break;
							}
						}
					}

					if (pTargetBld)
					{
						if (std::find(claimed.begin(), claimed.end(), pTargetBld->UniqueID) == claimed.end())
							claimed.push_back(pTargetBld->UniqueID);
					}

					continue;
				}

				const bool inRide = NeuralAIv1Muscles::IsFootInLandTaxi(pHouse, pOther->UniqueID)
					|| (pState && [&]() -> bool
					{
						auto const* pL = FindUnitLeaseConst(*pState, pOther->UniqueID);
						return pL && pL->Mode == V2LeaseMode::TransportOp;
					}());

				if (inRide && pOther->ArchiveTarget)
				{
					const CellStruct archCell = CellClass::Coord2Cell(pOther->ArchiveTarget->GetCoords());

					for (auto const pBld : BuildingClass::Array)
					{
						if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || !pBld->Type->Capturable)
							continue;

						if (ManhattanDist(pBld->GetMapCoords(), archCell) <= 2)
						{
							if (std::find(claimed.begin(), claimed.end(), pBld->UniqueID) == claimed.end())
								claimed.push_back(pBld->UniqueID);

							break;
						}
					}
				}
			}

			std::vector<DWORD> activeTransUids;
			std::vector<CellStruct> activeTransCells;
			NeuralAIv1Muscles::CollectActiveEngineerTargetClaimsForV2(pHouse, activeTransUids, activeTransCells);

			for (const DWORD uid : activeTransUids)
			{
				if (uid != 0u && std::find(claimed.begin(), claimed.end(), uid) == claimed.end())
					claimed.push_back(uid);
			}

			for (const CellStruct dropCell : activeTransCells)
			{
				BuildingClass* pNearestCap = nullptr;
				int bestDropDist = 7;

				for (auto const pBld : BuildingClass::Array)
				{
					if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || !pBld->Type->Capturable)
						continue;

					const int d = ManhattanDist(pBld->GetMapCoords(), dropCell);

					if (d < bestDropDist)
					{
						bestDropDist = d;
						pNearestCap = pBld;
					}
				}

				if (pNearestCap && std::find(claimed.begin(), claimed.end(), pNearestCap->UniqueID) == claimed.end())
					claimed.push_back(pNearestCap->UniqueID);
			}

			return claimed;
		}

		bool IsSpecialistOrDeployerForCrossWaterV2(const FootClass* pFoot) noexcept
		{
			if (!pFoot)
				return false;

			if (IsDeployerVehicle(pFoot))
				return true;

			if (pFoot->WhatAmI() == AbstractType::Infantry)
			{
				auto const pInf = static_cast<const InfantryClass*>(pFoot);
				auto const pInfType = pInf->Type;
				return pInfType != nullptr
					&& (pInfType->Engineer
						|| pInfType->Infiltrate
						|| pInfType->C4
						|| pInfType->VehicleThief);
			}

			return false;
		}

		bool HasSpareMcvWaitingOnHomeZoneV2(const HouseClass* pHouse) noexcept
		{
			if (!pHouse || pHouse->ConYards.Count < 1)
				return false;

			const V2SpatialGraph& graph = GetSpatialGraph(pHouse);
			const int homeZone = (graph.NodeCount > 0u) ? graph.NodeMeta[0].GroundZone : -1;

			if (homeZone <= 1)
				return false;

			bool hasSafeUncolonizedOffHomeIsland = false;

			for (uint8_t ni = 1u; ni < graph.NodeCount && ni < MAX_SPATIAL_NODES; ++ni)
			{
				const int nz = graph.NodeMeta[ni].GroundZone;
				auto const& ns = graph.NodeStats[ni];

				if (nz > 1 && nz != homeZone
					&& !HouseHasBuildHubInZoneV2(pHouse, nz)
					&& ns.EnemyBuildingCost == 0
					&& ns.EnemyGroundArmyVal <= 500)
				{
					hasSafeUncolonizedOffHomeIsland = true;
					break;
				}
			}

			auto const* const pState = GetHouseTaskStateConst(pHouse);

			for (auto const pUnit : UnitClass::Array)
			{
				if (!pUnit || pUnit->Owner != pHouse || !pUnit->IsAlive || pUnit->InLimbo
					|| pUnit->IsDeploying || pUnit->CurrentMission == Mission::Unload
					|| !IsDeployerVehicle(pUnit) || !DeployerProvidesBuildRadiusV2(pUnit))
				{
					continue;
				}

				const int uz = MapClass::Instance.GetMovementZoneType(pUnit->GetMapCoords(), MovementZone::Normal, pUnit->OnBridge);

				if (uz != homeZone)
					continue;

				auto const* const pLease = pState ? FindUnitLeaseConst(*pState, pUnit->UniqueID) : nullptr;

				if (!pLease || pLease->TaskId == V2TaskNone)
				{
					if (hasSafeUncolonizedOffHomeIsland)
						return true;
				}
				else if (pLease->Mode == V2LeaseMode::TransportOp)
				{
					return true;
				}
				else if (pLease->GoalCell != CellStruct::Empty)
				{
					const int gz = MapClass::Instance.GetMovementZoneType(pLease->GoalCell, MovementZone::Normal, false);

					if (gz > 1 && gz != homeZone)
						return true;
				}
			}

			return false;
		}

		bool ShouldThrottleSmallCrossWaterSquadV2(const HouseClass* pHouse, const V2TacticalTask& task,
			const FootClass* pFoot, int goalZone) noexcept
		{
			if (!pHouse || !pFoot || IsSpecialistOrDeployerForCrossWaterV2(pFoot))
				return false;

			auto const* const pState = GetHouseTaskStateConst(pHouse);

			if (!pState)
				return false;

			for (const DWORD uid : task.MemberUids)
			{
				if (auto const* const pLease = FindUnitLeaseConst(*pState, uid))
				{
					if (pLease->Mode == V2LeaseMode::TransportOp)
						return false;
				}
			}

			const int activeCmdOps = NeuralAIv1Muscles::CountActiveCommanderTransportOpsForV2(pHouse);
			const bool mcvWaiting = HasSpareMcvWaitingOnHomeZoneV2(pHouse);

			if (activeCmdOps < 2 && !mcvWaiting)
				return false;

			int crossCombatCount = 0;

			for (auto const pCand : FootClass::Array)
			{
				if (!pCand || pCand->Owner != pHouse || !pCand->IsAlive || pCand->InLimbo)
					continue;

				if (std::find(task.MemberUids.begin(), task.MemberUids.end(), pCand->UniqueID) == task.MemberUids.end())
					continue;

				if (IsSpecialistOrDeployerForCrossWaterV2(pCand))
					return false;

				auto const pCandType = pCand->GetTechnoType();

				if (!pCandType || pCand->WhatAmI() == AbstractType::Aircraft || IsOrConvertsToSelfWaterCrosserV2(pCandType))
					continue;

				const int cz = MapClass::Instance.GetMovementZoneType(pCand->GetMapCoords(), MovementZone::Normal, pCand->OnBridge);

				if (cz > 1 && goalZone > 1 && cz != goalZone)
					++crossCombatCount;
			}

			return crossCombatCount <= 2;
		}

		void IssueMemberGroundOrTransportOrder(HouseClass* pHouse, V2TacticalTask& task, FootClass* pFoot,
			CellStruct goalCell, bool useSafeMoveOnly, bool requestBackdoorStrike) noexcept;

		bool DispatchSpecOpsInfantryByCapability(HouseClass* pHouse, V2TacticalTask& task, InfantryClass* pInf,
			CellStruct anchorCell, BuildingClass* pDefaultBld, bool allowCrossWater,
			std::vector<DWORD>* pAssignedCapUids = nullptr) noexcept
		{
			if (!pHouse || !pInf || !pInf->Type)
				return false;

			auto const pInfType = pInf->Type;
			const int infZone = MapClass::Instance.GetMovementZoneType(pInf->GetMapCoords(), MovementZone::Normal, pInf->OnBridge);

			// 1. Spy (Infiltrate + Agent): always use v1 stealth disguise & dog-avoidance muscle on best Spyable enemy building
			if (pInfType->Infiltrate && pInfType->Agent)
			{
				BuildingClass* pSpyBld = (pDefaultBld && IsHostileHouse(pHouse, pDefaultBld->Owner) && pDefaultBld->Type && pDefaultBld->Type->Spyable)
					? pDefaultBld
					: FindSpecOpsBuildingInNode(pHouse, anchorCell, static_cast<uint8_t>(V2Posture::Cautious));

				if (pSpyBld)
				{
					const int bldZone = BuildingGroundZoneV2(pSpyBld);

					if (allowCrossWater && !IsSelfWaterCrosser(pInfType) && infZone > 1 && bldZone > 1 && infZone != bldZone)
					{
						IssueMemberGroundOrTransportOrder(pHouse, task, pInf, pSpyBld->GetMapCoords(), true, false);
						return true;
					}

					if (infZone > 1 && infZone == bldZone
						&& ManhattanDist(pInf->GetMapCoords(), pSpyBld->GetMapCoords()) >= 16
						&& NeuralAIv1Muscles::TryBookCommanderLandTaxi(pHouse, pInf, pSpyBld->GetMapCoords(), infZone, true))
					{
						return true;
					}

					CellStruct spyWallCell = CellStruct::Empty;
					NeuralAIv1Muscles::TryBreachWallAroundBuildingForV2(pHouse, pSpyBld, spyWallCell);
					NeuralAIv1Muscles::AdvanceSpyInfiltration(pHouse, pInf, pSpyBld);
					return true;
				}
			}

			// 2. VehicleThief (Hijacker): hijack highest-value stealable enemy vehicle in node
			if (pInfType->VehicleThief)
			{
				if (UnitClass* const pStealVeh = FindStealableEnemyVehicleInNode(pHouse, anchorCell))
				{
					const int vehZone = MapClass::Instance.GetMovementZoneType(pStealVeh->GetMapCoords(), MovementZone::Normal, pStealVeh->OnBridge);

					if (allowCrossWater && !IsSelfWaterCrosser(pInfType) && infZone > 1 && vehZone > 1 && infZone != vehZone)
					{
						IssueMemberGroundOrTransportOrder(pHouse, task, pInf, pStealVeh->GetMapCoords(), true, false);
						return true;
					}

					if (infZone > 1 && infZone == vehZone
						&& ManhattanDist(pInf->GetMapCoords(), pStealVeh->GetMapCoords()) >= 16
						&& NeuralAIv1Muscles::TryBookCommanderLandTaxi(pHouse, pInf, pStealVeh->GetMapCoords(), infZone, true))
					{
						return true;
					}

					if (NeuralAIv1Muscles::OrderFootToEnter(pInf, pStealVeh))
						return true;
				}
			}

			// 3. Engineer: capture neutral or enemy Capturable building, or repair a broken bridge hut
			if (pInfType->Engineer)
			{
				const bool defaultAlreadyClaimed = pDefaultBld && pAssignedCapUids
					&& std::find(pAssignedCapUids->begin(), pAssignedCapUids->end(), pDefaultBld->UniqueID) != pAssignedCapUids->end();
				BuildingClass* pCapBld = (!defaultAlreadyClaimed && pDefaultBld && pDefaultBld->Type && pDefaultBld->Type->Capturable)
					? pDefaultBld
					: FindSpecOpsBuildingInNode(pHouse, anchorCell, static_cast<uint8_t>(V2Posture::Standard), pAssignedCapUids);

				if (!pCapBld && !defaultAlreadyClaimed && pDefaultBld && pDefaultBld->Type && pDefaultBld->Type->Capturable)
					pCapBld = pDefaultBld;

				int bridgeSpan = -1;

				if (!pCapBld)
				{
					if (BuildingClass* const pHut = NeuralAIv1Muscles::PickBridgeRepairHut(pHouse, bridgeSpan))
					{
						if (ManhattanDist(pHut->GetMapCoords(), anchorCell) <= 24)
							pCapBld = pHut;
					}

					if (!pCapBld)
					{
						if (BuildingClass* const pShortcutHut = NeuralAIv1Muscles::PickShortcutBridgeRepairHutForV2(
							pHouse, pInf->GetMapCoords(), infZone, bridgeSpan))
						{
							if (ManhattanDist(pShortcutHut->GetMapCoords(), anchorCell) <= 32)
								pCapBld = pShortcutHut;
						}
					}
				}

				if (pCapBld)
				{
					auto noteEngClaim = [&](bool syncArchive)
					{
						if (syncArchive)
							V2SyncArchiveTarget(pInf, pCapBld->GetMapCoords());

						if (pAssignedCapUids
							&& std::find(pAssignedCapUids->begin(), pAssignedCapUids->end(), pCapBld->UniqueID) == pAssignedCapUids->end())
						{
							pAssignedCapUids->push_back(pCapBld->UniqueID);
						}

						if (bridgeSpan >= 0)
							NeuralAIv1Muscles::NoteBridgeRepairWorker(pHouse, bridgeSpan, pInf, true);
					};

					const int bldZone = BuildingGroundZoneV2(pCapBld);
					const bool sameNormalLandCap = infZone <= 1 || bldZone <= 1 || infZone == bldZone
						|| BuildingMatchesGroundZoneV2(pCapBld, infZone);
					const bool sameLandCap = sameNormalLandCap
						|| BuildingMatchesFootGroundV2(pHouse, pInf, pCapBld, infZone);

					if (allowCrossWater && !IsSelfWaterCrosser(pInfType) && !sameLandCap)
					{
						const CellStruct infCell = pInf->GetMapCoords();
						const CellStruct capCell = pCapBld->GetMapCoords();
						const int passSize = std::max(1, static_cast<int>(pInfType->TechnoTypeClass::Size));

						if (!NeuralAIv1Muscles::CanHouseCarryWithOwnedTransport(pHouse, pInfType, infCell, capCell))
							NeuralAIv1Muscles::NoteCommanderWaterDemandForV2(pHouse, infCell, capCell, passSize, passSize);

						const bool canCarryNow = NeuralAIv1Muscles::CanHouseCarryNow(pHouse, pInfType, infCell, capCell);

						if (canCarryNow
							&& NeuralAIv1Muscles::RequestCommanderTransport(pHouse, pInf, capCell,
								task.TaskId, task.TargetNodeId, task.Posture, pCapBld->UniqueID))
						{
							const int32_t neededDur = std::min<int32_t>(10800, (Unsorted::CurrentFrame - task.CreatedFrame) + 3600);

							if (neededDur > task.MaxDurationFrames)
								task.MaxDurationFrames = neededDur;

							SetUnitLeaseMode(pHouse, pInf->UniqueID, V2LeaseMode::TransportOp,
								V2TaskPriority::TransportOp, capCell);
							noteEngClaim(true);
							return true;
						}

						NeuralAIv1Muscles::NoteCommanderWaterDemandForV2(pHouse, infCell, capCell, passSize, passSize);

						if (pInf->MegaMission == Mission::AttackMove)
							pInf->ClearMegaMissionData();

						pInf->SetDestination(nullptr, true);

						if (pInf->CurrentMission != Mission::Guard && pInf->CurrentMission != Mission::Area_Guard)
							pInf->QueueMission(Mission::Guard, false);

						if (!canCarryNow)
						{
							DetachUnitFromTask(pHouse, pInf->UniqueID, task.TaskId);
							std::erase(task.MemberUids, pInf->UniqueID);
						}

						return true;
					}

					// Same landmass: prefer direct door-to-door LandTaxi when far (>= 12 cells), otherwise
					// walk straight in via OrderFootToEnter. Breach enclosing walls if present so Engineers reach walled landmarks.
					CellStruct capWallCell = CellStruct::Empty;
					NeuralAIv1Muscles::TryBreachWallAroundBuildingForV2(pHouse, pCapBld, capWallCell);

					if (infZone > 1 && sameNormalLandCap
						&& ManhattanDist(pInf->GetMapCoords(), pCapBld->GetMapCoords()) >= 12)
					{
						if (NeuralAIv1Muscles::TryBookCommanderLandTaxi(pHouse, pInf, pCapBld->GetMapCoords(), infZone, true))
						{
							noteEngClaim(true);
							return true;
						}
					}

					if (NeuralAIv1Muscles::OrderFootToEnter(pInf, pCapBld))
					{
						noteEngClaim(false);
						return true;
					}
				}
			}

			// 4. C4 / Commando / Other SpecOps infantry: enter/demolish key enemy building
			if (pDefaultBld)
			{
				const int bldZone = BuildingGroundZoneV2(pDefaultBld);

				if (allowCrossWater && !IsSelfWaterCrosser(pInfType) && infZone > 1 && bldZone > 1 && infZone != bldZone)
				{
					IssueMemberGroundOrTransportOrder(pHouse, task, pInf, pDefaultBld->GetMapCoords(), true, false);
					return true;
				}

				if (infZone > 1 && infZone == bldZone
					&& ManhattanDist(pInf->GetMapCoords(), pDefaultBld->GetMapCoords()) >= 12)
				{
					if (NeuralAIv1Muscles::TryBookCommanderLandTaxi(pHouse, pInf, pDefaultBld->GetMapCoords(), infZone, true))
						return true;
				}

				if (NeuralAIv1Muscles::OrderFootToEnter(pInf, pDefaultBld))
					return true;

				NeuralAIv1Muscles::OrderFootAttack(pInf, pDefaultBld);
				return true;
			}

			return false;
		}

		BuildingClass* FindOpenUrbanGarrisonNear(const HouseClass* pHouse, CellStruct anchorCell,
			bool ownPartialOnly = false, int maxDistCells = 16) noexcept
		{
			BuildingClass* pBest = nullptr;
			bool bestOwnPartial = false;
			int bestOccupants = -1;
			int bestDist = 9999;
			DWORD bestUid = 0u;

			for (auto const pBld : BuildingClass::Array)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || !pBld->Type->CanBeOccupied)
					continue;

				const CellStruct bc = pBld->GetMapCoords();

				if (pBld->Owner != pHouse && !IsCellExploredByV2(pHouse, bc))
					continue;

				const bool isOwnPartial = (pBld->Owner == pHouse && pBld->Occupants.Count > 0);

				if (ownPartialOnly && !isOwnPartial)
					continue;

				const bool known = (pBld->Owner == pHouse) || IsCellKnownToV2(pHouse, bc);

				if (known)
				{
					if (pBld->Owner && !pBld->Owner->IsNeutral() && pBld->Owner != pHouse)
						continue;

					const int maxOcc = std::clamp(pBld->Type->MaxNumberOccupants, 1, 20);

					if (pBld->Occupants.Count >= maxOcc)
						continue;

					if (HealthBelowPercent(pBld, 45))
						continue;
				}

				const int dist = ManhattanDist(bc, anchorCell);

				if (dist > maxDistCells)
					continue;

				// Always finish filling partially-occupied own garrisons up to MaxNumberOccupants first
				// (higher occupancy multiplies garrison firepower and prevents 1-soldier-per-building spread).
				const bool better = !pBest
					|| (isOwnPartial != bestOwnPartial ? isOwnPartial
						: (isOwnPartial && pBld->Occupants.Count != bestOccupants ? (pBld->Occupants.Count > bestOccupants)
							: (dist < bestDist || (dist == bestDist && pBld->UniqueID < bestUid))));

				if (better)
				{
					pBest = pBld;
					bestOwnPartial = isOwnPartial;
					bestOccupants = pBld->Occupants.Count;
					bestDist = dist;
					bestUid = pBld->UniqueID;
				}
			}

			return pBest;
		}

		void IssueMemberGroundOrTransportOrder(HouseClass* pHouse, V2TacticalTask& task, FootClass* pFoot,
			CellStruct goalCell, bool useSafeMoveOnly, bool requestBackdoorStrike) noexcept
		{
			if (!pHouse || !pFoot || !pFoot->IsAlive || pFoot->InLimbo || goalCell == CellStruct::Empty)
				return;

			auto pType = pFoot->GetTechnoType();

			if (!pType)
				return;

			V2SyncArchiveTarget(pFoot, task.AnchorCell);

			// Loaded subterranean/ground/air assault transports (e.g. TSSAPC with Commando/infantry):
			// burrow/drive/fly straight to a valid drop cell near goalCell under EnterOrDeploy lease.
			if (IsLoadedAssaultTransportV2(pHouse, pFoot))
			{
				const CellStruct dropCell = FindAssaultUnloadCellNearV2(pFoot, goalCell);
				const bool isSub = pType->MovementZone == MovementZone::Subterrannean;
				const bool isAir = pFoot->WhatAmI() == AbstractType::Aircraft;
				const int subFootZone = isSub
					? MapClass::Instance.GetMovementZoneType(pFoot->GetMapCoords(), MovementZone::Subterrannean, pFoot->OnBridge)
					: -1;
				const int subDropZone = isSub
					? MapClass::Instance.GetMovementZoneType(dropCell, MovementZone::Subterrannean, false)
					: -1;
				const int normFootZone = (!isSub && !isAir)
					? MapClass::Instance.GetMovementZoneType(pFoot->GetMapCoords(), MovementZone::Normal, pFoot->OnBridge)
					: -1;
				const int normDropZone = (!isSub && !isAir)
					? MapClass::Instance.GetMovementZoneType(dropCell, MovementZone::Normal, false)
					: -1;
				const bool sameLandmass = (!isSub && !isAir)
					&& IsFootSameGroundCellV2(pHouse, pFoot, dropCell, normFootZone, normDropZone);
				const bool canDirectDeliver = isAir || IsSelfWaterCrosser(pType) || sameLandmass
					|| (isSub && subFootZone > 1 && subDropZone == subFootZone);

				if (canDirectDeliver)
				{
					SetUnitLeaseMode(pHouse, pFoot->UniqueID, V2LeaseMode::EnterOrDeploy, V2TaskPriority::RoutineTask, dropCell);

					if (CellClass* const pDropCell = MapClass::Instance.TryGetCellAt(dropCell))
						NeuralAIv1Muscles::IssueMoveOrder(pFoot, pDropCell, 2.0);

					return;
				}

				goalCell = dropCell;
				useSafeMoveOnly = true;
			}

			const CellStruct footCoords = pFoot->GetMapCoords();
			const int footZone = MapClass::Instance.GetMovementZoneType(footCoords, MovementZone::Normal, pFoot->OnBridge);
			CellStruct resolvedGoal = goalCell;
			int goalZone = ResolveGroundZoneNearV2(goalCell, resolvedGoal);

			if (goalZone <= 1)
				goalZone = ResolveGroundZoneNearV2(goalCell, resolvedGoal, 10);

			if (goalZone > 1 && MapClass::Instance.GetMovementZoneType(goalCell, MovementZone::Normal, false) <= 1)
				goalCell = resolvedGoal;

			if (!IsSelfWaterCrosser(pType))
			{
				if (TechnoTypeClass* const pFlyForm = GetConvertSelfWaterCrosserTypeV2(pType))
				{
					const bool diffZone = (footZone > 1 && goalZone > 1 && footZone != goalZone)
						|| MapClass::Instance.GetMovementZoneType(footCoords, pType->MovementZone, pFoot->OnBridge)
							!= MapClass::Instance.GetMovementZoneType(goalCell, pType->MovementZone, false);

					if ((diffZone || ManhattanDist(footCoords, goalCell) >= 10)
						&& !pFoot->IsUnderEMP() && !pFoot->IsParalyzed()
						&& TechnoExt::CanTechnoExistOnCell(pFoot, pFlyForm, pFoot->GetCell())
						&& TechnoExt::ConvertToType(pFoot, pFlyForm))
					{
						if (auto const pUnit = abstract_cast<UnitClass*>(pFoot))
						{
							pUnit->Deployed = false;
							pUnit->Deploying = false;
							pUnit->Undeploying = false;
						}

						pType = pFoot->GetTechnoType();

						if (!pType)
							return;
					}
				}
			}

			const bool isAirFoot = pFoot->WhatAmI() == AbstractType::Aircraft;
			const bool needsCrossing = !isAirFoot && !IsSelfWaterCrosser(pType)
				&& !IsFootSameGroundCellV2(pHouse, pFoot, goalCell, footZone, goalZone);
			const int passSize = std::max(1, static_cast<int>(pType->Size));

			const bool isCanine = pFoot->WhatAmI() == AbstractType::Infantry
				&& static_cast<const InfantryClass*>(pFoot)->Type
				&& static_cast<const InfantryClass*>(pFoot)->Type->Doggie;

			if (needsCrossing
				&& !NeuralAIv1Muscles::CanHouseCarryWithOwnedTransport(pHouse, pType, footCoords, goalCell))
			{
				NeuralAIv1Muscles::NoteCommanderWaterDemandForV2(pHouse, footCoords, goalCell, passSize, passSize);
			}

			if (requestBackdoorStrike && !isAirFoot && !IsSelfWaterCrosser(pType) && !isCanine)
			{
				const bool crossBackdoor = footZone > 1 && goalZone > 1 && footZone != goalZone;

				if (!crossBackdoor || !ShouldThrottleSmallCrossWaterSquadV2(pHouse, task, pFoot, goalZone))
				{
					const CellStruct landing = NeuralAIv1Muscles::FindSafeLandingCell(pHouse, goalCell, goalZone, true);

					if (landing != CellStruct::Empty
						&& ManhattanDist(footCoords, landing) >= 18
						&& NeuralAIv1Muscles::CanHouseCarryNow(pHouse, pType, footCoords, landing)
						&& NeuralAIv1Muscles::RequestCommanderStrikeTransport(pHouse, pFoot, landing, goalCell,
							task.TaskId, task.TargetNodeId, task.Posture, task.FocusTargetUid))
					{
						const int32_t neededDur = std::min<int32_t>(10800, (Unsorted::CurrentFrame - task.CreatedFrame) + 3600);

						if (neededDur > task.MaxDurationFrames)
							task.MaxDurationFrames = neededDur;

						SetUnitLeaseMode(pHouse, pFoot->UniqueID, V2LeaseMode::TransportOp, V2TaskPriority::TransportOp, landing);
						return;
					}
				}
			}

			if (needsCrossing)
			{
				bool miniIslandSaturated = false;

				if (goalZone > 1 && !IsSpecialistOrDeployerForCrossWaterV2(pFoot))
				{
					const bool goalThreat = HasHostileThreatNearCellV2(pHouse, goalCell, 16);
					const int islCap = GetIslandUnitCapacityV2(goalZone, g_EmptyOrderMatchSerial, goalThreat);

					if (islCap < INT32_MAX && CountOwnGroundUnitsOnZoneV2(pHouse, goalZone) >= islCap)
						miniIslandSaturated = true;
				}

				const bool throttleSmallOp = miniIslandSaturated
					|| ShouldThrottleSmallCrossWaterSquadV2(pHouse, task, pFoot, goalZone);
				const bool canCarryNow = !throttleSmallOp
					&& NeuralAIv1Muscles::CanHouseCarryNow(pHouse, pType, footCoords, goalCell);

				if (canCarryNow
					&& NeuralAIv1Muscles::RequestCommanderTransport(pHouse, pFoot, goalCell,
						task.TaskId, task.TargetNodeId, task.Posture, task.FocusTargetUid))
				{
					const int32_t neededDur = std::min<int32_t>(10800, (Unsorted::CurrentFrame - task.CreatedFrame) + 3600);

					if (neededDur > task.MaxDurationFrames)
						task.MaxDurationFrames = neededDur;

					SetUnitLeaseMode(pHouse, pFoot->UniqueID, V2LeaseMode::TransportOp, V2TaskPriority::TransportOp, goalCell);
					return;
				}

				// Never issue a cross-water Move or AttackMove when transport booking fails, as marching toward
				// another landmass jams vehicles along the home shoreline.
				if (!throttleSmallOp)
					NeuralAIv1Muscles::NoteCommanderWaterDemandForV2(pHouse, footCoords, goalCell, passSize, passSize);

				if (pFoot->MegaMission == Mission::AttackMove)
					pFoot->ClearMegaMissionData();

				pFoot->SetDestination(nullptr, true);

				if (pFoot->CurrentMission != Mission::Guard && pFoot->CurrentMission != Mission::Area_Guard)
					pFoot->QueueMission(Mission::Guard, false);

				if (!canCarryNow)
				{
					DetachUnitFromTask(pHouse, pFoot->UniqueID, task.TaskId);
					std::erase(task.MemberUids, pFoot->UniqueID);
				}

				return;
			}

			if (CellClass* const pCell = MapClass::Instance.TryGetCellAt(goalCell))
			{
				if (!isAirFoot && !IsSelfWaterCrosser(pType) && goalZone <= 1 && pCell->LandType == LandType::Water)
				{
					if (BuildingClass* const pShoreBld = FindNearestDamageableEnemyBuildingV2(
						pHouse, pFoot, goalCell, 16, false, true))
					{
						V2SyncArchiveTarget(pFoot, pShoreBld->GetMapCoords());
						OrderFootAttackBuildingV2(pFoot, pShoreBld);
						return;
					}

					if (pFoot->MegaMission == Mission::AttackMove)
						pFoot->ClearMegaMissionData();

					pFoot->SetDestination(nullptr, true);

					if (pFoot->CurrentMission != Mission::Guard && pFoot->CurrentMission != Mission::Area_Guard)
						pFoot->QueueMission(Mission::Guard, false);

					DetachUnitFromTask(pHouse, pFoot->UniqueID, task.TaskId);
					std::erase(task.MemberUids, pFoot->UniqueID);
					return;
				}

				SetUnitLeaseRouteHop(pHouse, pFoot->UniqueID, (goalCell != task.AnchorCell) ? goalCell : CellStruct::Empty);
				V2SyncArchiveTarget(pFoot, goalCell);

				if (useSafeMoveOnly)
					NeuralAIv1Muscles::IssueMoveOrder(pFoot, pCell, 2.0);
				else
					NeuralAIv1Muscles::OrderFootToAttackMove(pFoot, pCell);
			}
		}

		CellStruct FindNearestSafeOwnHubCellV2(const HouseClass* pHouse, const V2SpatialGraph& graph,
			CellStruct refCell, int requiredZone, bool requireSafe) noexcept
		{
			if (!pHouse)
				return CellStruct::Empty;

			CellStruct bestCell = CellStruct::Empty;
			int bestDist = INT32_MAX;
			DWORD bestUid = UINT32_MAX;

			for (auto const pBld : pHouse->Buildings)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type)
					continue;

				if (!pBld->Type->ConstructionYard && !pBld->Type->BaseNormal && !BuildingTypeExt::IsAIBaseNormal(pBld->Type))
					continue;

				if (pBld->CurrentMission == Mission::Selling || pBld->QueuedMission == Mission::Selling)
					continue;

				const CellStruct bc = pBld->GetMapCoords();

				if (requiredZone > 1 && !BuildingMatchesGroundZoneV2(pBld, requiredZone))
					continue;

				if (requireSafe && HasHostileThreatNearCellV2(pHouse, bc, 12))
					continue;

				const int d = ((refCell != CellStruct::Empty) ? ManhattanDist(bc, refCell) : 0)
					+ (NeuralAIv1Muscles::IsPassageMouthCellForV2(bc) ? 40 : 0);

				if (bestCell == CellStruct::Empty || d < bestDist || (d == bestDist && pBld->UniqueID < bestUid))
				{
					bestCell = bc;
					bestDist = d;
					bestUid = pBld->UniqueID;
				}
			}

			if (bestCell != CellStruct::Empty)
				return bestCell;

			const CellStruct homeCell = SafeNodeCell(graph, 0u);

			if (homeCell != CellStruct::Empty)
			{
				if (requiredZone <= 1
					|| MapClass::Instance.GetMovementZoneType(homeCell, MovementZone::Normal, false) == requiredZone)
				{
					return homeCell;
				}
			}

			return CellStruct::Empty;
		}

		CellStruct PickForwardStagingCellV2(const HouseClass* pHouse, const V2SpatialGraph& graph,
			CellStruct anchorCell, int targetGroundZone) noexcept
		{
			if (!pHouse || anchorCell == CellStruct::Empty || targetGroundZone <= 1)
				return CellStruct::Empty;

			const CellStruct originCell = FindNearestSafeOwnHubCellV2(pHouse, graph, anchorCell, targetGroundZone, false);

			if (originCell == CellStruct::Empty)
				return CellStruct::Empty;

			const int totalDist = ManhattanDist(originCell, anchorCell);

			if (totalDist <= 28)
				return CellStruct::Empty;

			const int dx = static_cast<int>(anchorCell.X) - static_cast<int>(originCell.X);
			const int dy = static_cast<int>(anchorCell.Y) - static_cast<int>(originCell.Y);
			const int primaryDist = std::clamp(std::min(24, totalDist - 16), 20, 28);
			const int tryDists[3] = { primaryDist, std::min(16, totalDist - 16), 10 };

			for (const int stepDist : tryDists)
			{
				if (stepDist < 8)
					continue;

				const int baseX = static_cast<int>(originCell.X) + (dx * stepDist) / totalDist;
				const int baseY = static_cast<int>(originCell.Y) + (dy * stepDist) / totalDist;

				for (int radius = 0; radius <= 8; radius += 2)
				{
					for (int oy = -radius; oy <= radius; oy += 2)
					{
						for (int ox = -radius; ox <= radius; ox += 2)
						{
							if (radius > 0 && std::abs(ox) != radius && std::abs(oy) != radius)
								continue;

							const CellStruct cand {
								static_cast<short>(baseX + ox),
								static_cast<short>(baseY + oy)
							};

							if (!MapClass::Instance.IsWithinUsableArea(cand, true))
								continue;

							auto const* const pCell = MapClass::Instance.TryGetCellAt(cand);

							if (!pCell || pCell->GetBuilding()
								|| pCell->LandType == LandType::Water
								|| pCell->LandType == LandType::Rock
								|| pCell->LandType == LandType::Wall)
							{
								continue;
							}

							if (MapClass::Instance.GetMovementZoneType(cand, MovementZone::Normal, false) != targetGroundZone)
								continue;

							if (HasHostileThreatNearCellV2(pHouse, cand, 12))
								continue;

							return cand;
						}
					}
				}
			}

			return CellStruct::Empty;
		}

		bool IsUnitAheadOfOrAtStagingV2(CellStruct unitCell, CellStruct stageCell, CellStruct anchorCell) noexcept
		{
			if (stageCell == CellStruct::Empty)
				return true;

			if (ManhattanDist(unitCell, stageCell) <= 14)
				return true;

			if (anchorCell != CellStruct::Empty)
			{
				const int unitToAnchor = ManhattanDist(unitCell, anchorCell);
				const int stageToAnchor = ManhattanDist(stageCell, anchorCell);

				if (unitToAnchor <= stageToAnchor + 6)
					return true;
			}

			return false;
		}

		void DispatchAttackZoneRallyOrdersV2(HouseClass* pHouse, V2TacticalTask& task,
			const std::vector<FootClass*>& members) noexcept
		{
			if (!pHouse || task.StagingCell == CellStruct::Empty)
				return;

			for (FootClass* const pFoot : members)
			{
				if (!pFoot || !pFoot->IsAlive || pFoot->InLimbo)
					continue;

				const CellStruct unitCell = pFoot->GetMapCoords();
				const int distToStage = ManhattanDist(unitCell, task.StagingCell);

				if (distToStage <= 10 || IsUnitAheadOfOrAtStagingV2(unitCell, task.StagingCell, task.AnchorCell))
				{
					V2SyncArchiveTarget(pFoot, distToStage <= 10 ? task.StagingCell : unitCell);

					if (!pFoot->Target && pFoot->CurrentMission != Mission::Area_Guard)
						pFoot->QueueMission(Mission::Area_Guard, false);

					continue;
				}

				if (!IsFlyerFootV2(pFoot)
					&& !IsSubterraneanFootV2(pFoot)
					&& pFoot->WhatAmI() != AbstractType::Aircraft
					&& distToStage > 24)
				{
					if (CellClass* const pHop = NeuralAIv1Muscles::GetGroundRouteHopForV2(pFoot, task.StagingCell, 20))
					{
						SetUnitLeaseRouteHop(pHouse, pFoot->UniqueID, pHop->MapCoords);
						V2SyncArchiveTarget(pFoot, pHop->MapCoords);
						NeuralAIv1Muscles::OrderFootToAttackMove(pFoot, pHop);
						continue;
					}
				}

				IssueMemberGroundOrTransportOrder(pHouse, task, pFoot, task.StagingCell, false, false);
			}
		}

		void DispatchAttackZoneMarchOrdersV2(HouseClass* pHouse, V2HouseRuntimeState& state, V2TacticalTask& task,
			const std::vector<FootClass*>& members, bool replanRoute) noexcept
		{
			if (!pHouse || members.empty() || task.AnchorCell == CellStruct::Empty)
				return;

			const CellStruct anchorCell = task.AnchorCell;
			const bool isAggressive = task.Posture == static_cast<uint8_t>(V2Posture::Aggressive);
			const bool isCautious = task.Posture == static_cast<uint8_t>(V2Posture::Cautious);

			if (replanRoute)
			{
				task.RouteWaypoints.clear();
				task.WaypointCursor = 0u;
				FootClass* pRouteLead = nullptr;

				for (FootClass* const pFoot : members)
				{
					if (pFoot && pFoot->IsAlive && !pFoot->InLimbo
						&& !IsFlyerFootV2(pFoot) && !IsSubterraneanFootV2(pFoot)
						&& !IsSelfWaterCrosser(pFoot->GetTechnoType())
						&& pFoot->WhatAmI() != AbstractType::Aircraft)
					{
						pRouteLead = pFoot;
						break;
					}
				}

				const int routeDistFloor = isAggressive ? 60 : 34;

				if (pRouteLead
					&& (isCautious || ManhattanDist(pRouteLead->GetMapCoords(), anchorCell) >= routeDistFloor))
				{
					int danger = 0;
					int straightDanger = 0;
					NeuralAIv1Muscles::PlanSafeGroundRoute(pHouse, pRouteLead, anchorCell,
						task.RouteWaypoints, danger, straightDanger);
				}
			}

			const CellStruct firstGoal = !task.RouteWaypoints.empty() ? task.RouteWaypoints[0] : anchorCell;
			CellStruct resolvedFirstGoal = firstGoal;
			int firstGoalZone = ResolveGroundZoneNearV2(firstGoal, resolvedFirstGoal);

			if (firstGoalZone <= 1)
				firstGoalZone = ResolveGroundZoneNearV2(firstGoal, resolvedFirstGoal, 10);

			const CellStruct marchGoal = (firstGoalZone > 1
					&& MapClass::Instance.GetMovementZoneType(firstGoal, MovementZone::Normal, false) <= 1)
				? resolvedFirstGoal
				: firstGoal;
			std::vector<DWORD> waveCapUids = CollectClaimedCapturableUidsV2(pHouse, &state, 0u);

			for (FootClass* const pFoot : members)
			{
				if (!pFoot || !pFoot->IsAlive || pFoot->InLimbo)
					continue;

				if (pFoot->WhatAmI() == AbstractType::Infantry)
				{
					auto const pInf = static_cast<InfantryClass*>(pFoot);

					if (pInf->Type && pInf->Type->Engineer)
					{
						if (ManhattanDist(pInf->GetMapCoords(), anchorCell) <= 24)
						{
							if (BuildingClass* const pCap = FindSpecOpsBuildingInNode(pHouse, anchorCell,
								static_cast<uint8_t>(V2Posture::Standard), &waveCapUids))
							{
								if (DispatchSpecOpsInfantryByCapability(pHouse, task, pInf, pCap->GetMapCoords(),
									pCap, false, &waveCapUids))
								{
									waveCapUids.push_back(pCap->UniqueID);
									continue;
								}
							}
						}

						IssueMemberGroundOrTransportOrder(pHouse, task, pInf, firstGoal, true, false);
						continue;
					}
				}

				const auto* const pRecType = pFoot->GetTechnoType();
				const bool isArtySiege = GetCachedRoleId(pRecType) == V2RoleId::ArtillerySiege;

				if (isArtySiege)
				{
					if (auto* const pArtyLease = FindUnitLease(state, pFoot->UniqueID))
						pArtyLease->Flags |= V2LeaseFlag_StandoffArtillery;

					if (task.RouteWaypoints.empty()
						&& ManhattanDist(pFoot->GetMapCoords(), anchorCell) <= 28)
					{
						if (BuildingClass* const pSiegeBld = FindNearestDamageableEnemyBuildingV2(
							pHouse, pFoot, anchorCell, 22, !isAggressive, isAggressive))
						{
							V2SyncArchiveTarget(pFoot, pSiegeBld->GetMapCoords());
							OrderFootAttackBuildingV2(pFoot, pSiegeBld);
							continue;
						}
					}
				}

				const int directAttackDist = isAggressive ? 22 : 16;

				if (task.RouteWaypoints.empty()
					&& ManhattanDist(pFoot->GetMapCoords(), anchorCell) <= directAttackDist)
				{
					if (BuildingClass* const pNearBld = FindNearestDamageableEnemyBuildingV2(
						pHouse, pFoot, anchorCell, directAttackDist, isArtySiege && !isAggressive, isAggressive))
					{
						V2SyncArchiveTarget(pFoot, pNearBld->GetMapCoords());
						OrderFootAttackBuildingV2(pFoot, pNearBld);
						continue;
					}
				}

				const CellStruct recCoords = pFoot->GetMapCoords();
				const int recZone = (!IsFlyerFootV2(pFoot) && pFoot->WhatAmI() != AbstractType::Aircraft)
					? MapClass::Instance.GetMovementZoneType(recCoords, MovementZone::Normal, pFoot->OnBridge)
					: -1;
				const bool sameGroundLandmass = recZone > 1 && firstGoalZone > 1 && recZone == firstGoalZone;

				if ((sameGroundLandmass || IsSelfWaterCrosser(pRecType))
					&& !IsFlyerFootV2(pFoot)
					&& !IsSubterraneanFootV2(pFoot)
					&& pFoot->WhatAmI() != AbstractType::Aircraft
					&& !IsLoadedAssaultTransportV2(pHouse, pFoot)
					&& GetConvertSelfWaterCrosserTypeV2(pRecType) == nullptr
					&& (ManhattanDist(recCoords, anchorCell) >= 34 || ManhattanDist(recCoords, marchGoal) > 24))
				{
					if (CellClass* const pHop = NeuralAIv1Muscles::GetGroundRouteHopForV2(pFoot, marchGoal, 24))
					{
						SetUnitLeaseRouteHop(pHouse, pFoot->UniqueID, pHop->MapCoords);
						V2SyncArchiveTarget(pFoot, pHop->MapCoords);
						NeuralAIv1Muscles::OrderFootToAttackMove(pFoot, pHop);
						continue;
					}
				}

				IssueMemberGroundOrTransportOrder(pHouse, task, pFoot, marchGoal, false, false);
			}
		}

		bool DoesForceShieldAffectInfantryV2(const SuperWeaponTypeClass* pSwType) noexcept
		{
			if (!pSwType || !CCINIClass::INI_Rules)
				return false;

			char buf[128] {};
			const int len = CCINIClass::INI_Rules->ReadString(pSwType->ID, "SW.AffectsTarget", "", buf, sizeof(buf));

			if (len <= 0)
				return false;

			for (int i = 0; i < len && buf[i] != '\0'; ++i)
			{
				if (buf[i] >= 'A' && buf[i] <= 'Z')
					buf[i] = static_cast<char>(buf[i] - 'A' + 'a');
			}

			return std::strstr(buf, "infantry") != nullptr
				|| std::strstr(buf, "all") != nullptr
				|| std::strstr(buf, "units") != nullptr;
		}

		bool WouldShieldKillFriendlyInfantryV2(const HouseClass* pHouse, CellStruct center, bool isForceShield,
			const SuperWeaponTypeClass* pSwType = nullptr) noexcept
		{
			if (isForceShield && !DoesForceShieldAffectInfantryV2(pSwType))
				return false;

			auto const pRules = RulesExt::Global();

			for (auto const pInf : InfantryClass::Array)
			{
				if (!pInf || !pInf->IsAlive || pInf->InLimbo || !pInf->Owner || !pInf->Type)
					continue;

				if (!pHouse->IsAlliedWith(pInf->Owner) || pInf->Owner->IsNeutral())
					continue;

				if (ManhattanDist(pInf->GetMapCoords(), center) > 2)
					continue;

				auto const pTypeExt = TechnoTypeExt::TryFetch(pInf->Type);
				const IronCurtainEffect eff = isForceShield
					? (pTypeExt && pTypeExt->ForceShield_Effect.isset()
						? pTypeExt->ForceShield_Effect.Get()
						: (pInf->Type->Organic ? pRules->ForceShield_EffectOnOrganics.Get() : IronCurtainEffect::Invulnerable))
					: (pTypeExt && pTypeExt->IronCurtain_Effect.isset()
						? pTypeExt->IronCurtain_Effect.Get()
						: (pInf->Type->Organic ? pRules->IronCurtain_EffectOnOrganics.Get() : IronCurtainEffect::Invulnerable));

				if (eff == IronCurtainEffect::Kill)
					return true;
			}

			return false;
		}

		bool IsSuicideArmoredVehicleV2(const UnitTypeClass* pType) noexcept
		{
			if (!pType || pType->Organic || pType->Harvester || pType->ResourceGatherer)
				return false;

			if (pType->DeathWeapon && pType->DeathWeapon->Damage >= 100)
				return true;

			for (int w = 0; w < 2; ++w)
			{
				const WeaponTypeClass* const pW = pType->GetWeapon(w, false).WeaponType;

				if (pW && pW->Suicide && pW->Damage >= 100)
					return true;
			}

			return false;
		}

		bool IsParasiteArmoredVehicleV2(const UnitTypeClass* pType) noexcept
		{
			if (!pType || pType->Organic || pType->Harvester || pType->ResourceGatherer)
				return false;

			for (int w = 0; w < 2; ++w)
			{
				const WeaponTypeClass* const pW = pType->GetWeapon(w, false).WeaponType;

				if (pW && pW->Warhead && pW->Warhead->Parasite)
					return true;
			}

			return false;
		}

		bool HasKnownEnemyContactNearCellV2(const HouseClass* pHouse, CellStruct cell, int radiusCells) noexcept
		{
			for (auto const pBld : BuildingClass::Array)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || !pBld->Owner
					|| pBld->Type->Insignificant || pBld->Type->InvisibleInGame || pBld->Type->Wall
					|| !IsHostileHouse(pHouse, pBld->Owner)
					|| !IsEnemyBuildingKnownToV2(pHouse, pBld))
				{
					continue;
				}

				if (ManhattanDist(pBld->GetMapCoords(), cell) <= radiusCells)
					return true;
			}

			for (auto const pFoot : FootClass::Array)
			{
				if (!pFoot || !pFoot->IsAlive || pFoot->InLimbo || pFoot->Health <= 0 || !pFoot->Owner
					|| !IsHostileHouse(pHouse, pFoot->Owner)
					|| IsHostileTechnoHiddenV2(pHouse, pFoot))
				{
					continue;
				}

				const CellStruct fc = pFoot->GetMapCoords();

				if (ManhattanDist(fc, cell) <= radiusCells && IsCellInSightOfV2(pHouse, fc))
					return true;
			}

			return false;
		}

		CellStruct FindBestArmoredClusterCellV2(const HouseClass* pHouse, CellStruct anchor, int maxRadiusCells,
			bool ownOnly, bool checkShieldSafety, bool requireEnemyContact = false,
			bool preferSuicideOrRaider = false, int32_t* outBestScore = nullptr) noexcept
		{
			CellStruct bestCell = CellStruct::Empty;
			int32_t bestScore = 0;
			DWORD bestUid = UINT32_MAX;

			for (auto const pU : UnitClass::Array)
			{
				if (!pU || !pU->IsAlive || pU->InLimbo || !pU->Owner || !pU->Type || pU->IsIronCurtained()
					|| pU->IsInAir())
				{
					continue;
				}

				if (ownOnly ? (pU->Owner != pHouse) : (!pHouse->IsAlliedWith(pU->Owner) || pU->Owner->IsNeutral()))
					continue;

				if (pU->Type->Organic || pU->Type->Harvester || pU->Type->ResourceGatherer || IsDeployerVehicle(pU))
					continue;

				const CellStruct uc = pU->GetMapCoords();

				if (maxRadiusCells > 0 && anchor != CellStruct::Empty && ManhattanDist(uc, anchor) > maxRadiusCells)
					continue;

				if (checkShieldSafety && WouldShieldKillFriendlyInfantryV2(pHouse, uc, false))
					continue;

				const bool isSuicide = IsSuicideArmoredVehicleV2(pU->Type);
				const bool isParasite = IsParasiteArmoredVehicleV2(pU->Type);
				bool clusterHasContact = !requireEnemyContact;

				if (requireEnemyContact)
				{
					const int contactRadius = isSuicide ? 26 : (isParasite ? 22 : 16);

					if (pU->Target != nullptr
						|| HealthBelowPercent(pU, 85)
						|| HasKnownEnemyContactNearCellV2(pHouse, uc, contactRadius))
					{
						clusterHasContact = true;
					}
				}

				int32_t score = UnitValueEstimate(pU->Type);

				if (preferSuicideOrRaider && isSuicide)
					score += 2500;
				else if (preferSuicideOrRaider && isParasite)
					score += 1200;

				if (pU->Target != nullptr)
					score += 500;

				if (HealthBelowPercent(pU, 85))
					score += 350;

				for (auto const pOther : UnitClass::Array)
				{
					if (!pOther || pOther == pU || !pOther->IsAlive || pOther->InLimbo || !pOther->Owner
						|| !pOther->Type || pOther->IsInAir() || pOther->IsIronCurtained())
					{
						continue;
					}

					if (ownOnly ? (pOther->Owner != pHouse) : (!pHouse->IsAlliedWith(pOther->Owner) || pOther->Owner->IsNeutral()))
						continue;

					if (pOther->Type->Organic || pOther->Type->Harvester || pOther->Type->ResourceGatherer || IsDeployerVehicle(pOther))
						continue;

					if (ManhattanDist(pOther->GetMapCoords(), uc) <= 2)
					{
						score += UnitValueEstimate(pOther->Type);

						if (preferSuicideOrRaider && IsSuicideArmoredVehicleV2(pOther->Type))
							score += 2000;
						else if (preferSuicideOrRaider && IsParasiteArmoredVehicleV2(pOther->Type))
							score += 1000;

						if (!clusterHasContact && (pOther->Target != nullptr || HealthBelowPercent(pOther, 85)))
							clusterHasContact = true;
					}
				}

				if (!clusterHasContact)
					continue;

				if (score > bestScore || (score == bestScore && pU->UniqueID < bestUid))
				{
					bestScore = score;
					bestCell = uc;
					bestUid = pU->UniqueID;
				}
			}

			if (outBestScore)
				*outBestScore = bestScore;

			return bestCell;
		}

		bool IsCellInhibitedForSwV2(const HouseClass* pHouse, const SuperWeaponTypeClass* pSwType,
			CellStruct cell) noexcept;

		CellStruct FindClearLandDropCellNearV2(const HouseClass* pHouse, const SuperWeaponTypeClass* pSwType,
			CellStruct target, int minDist, int maxDist, bool avoidEnemyDefs, bool avoidEnemyAA,
			SpeedType speedType, MovementZone moveZone, int32_t* outSafetyPenalty = nullptr) noexcept
		{
			if (target == CellStruct::Empty)
				return CellStruct::Empty;

			CellStruct bestCell = CellStruct::Empty;
			int32_t bestScore = INT32_MIN;
			int32_t bestPenalty = 0;

			for (int dy = -maxDist; dy <= maxDist; ++dy)
			{
				for (int dx = -maxDist; dx <= maxDist; ++dx)
				{
					const int d = std::abs(dx) + std::abs(dy);

					if (d < minDist || d > maxDist)
						continue;

					const CellStruct c {
						static_cast<short>(target.X + dx),
						static_cast<short>(target.Y + dy)
					};

					if (!MapClass::Instance.IsWithinUsableArea(c, true))
						continue;

					auto const pCell = MapClass::Instance.TryGetCellAt(c);

					if (!pCell || pCell->GetBuilding() != nullptr || pCell->FirstObject != nullptr
						|| pCell->LandType == LandType::Water || pCell->LandType == LandType::Rock
						|| pCell->LandType == LandType::Wall || pCell->SlopeIndex != 0)
					{
						continue;
					}

					if (!pCell->IsClearToMove(speedType, false, false, -1, moveZone, -1, false))
						continue;

					if (pSwType && IsCellInhibitedForSwV2(pHouse, pSwType, c))
						continue;

					int32_t penalty = d * 60;

					if (avoidEnemyDefs)
					{
						for (auto const pDef : BuildingClass::Array)
						{
							if (!pDef || !pDef->IsAlive || pDef->InLimbo || !pDef->Type || !pDef->Owner
								|| !pDef->Type->IsBaseDefense || !IsHostileHouse(pHouse, pDef->Owner)
								|| !IsEnemyBuildingKnownToV2(pHouse, pDef))
							{
								continue;
							}

							if (ManhattanDist(pDef->GetMapCoords(), c) <= 8)
								penalty += 3000;
						}

						for (auto const pHostile : FootClass::Array)
						{
							if (!pHostile || !pHostile->IsAlive || pHostile->InLimbo || !pHostile->Owner
								|| !IsHostileHouse(pHouse, pHostile->Owner)
								|| IsHostileTechnoHiddenV2(pHouse, pHostile))
							{
								continue;
							}

							if (ManhattanDist(pHostile->GetMapCoords(), c) <= 7
								&& IsCellInSightOfV2(pHouse, pHostile->GetMapCoords()))
							{
								penalty += 1000;
							}
						}
					}

					if (avoidEnemyAA)
						penalty += CountKnownEnemyAANearCellV2(pHouse, c, 12) * 2500;

					const int32_t score = -penalty;

					if (score > bestScore)
					{
						bestScore = score;
						bestPenalty = penalty;
						bestCell = c;
					}
				}
			}

			if (outSafetyPenalty)
				*outSafetyPenalty = bestPenalty;

			return bestCell;
		}

		void OrderArmoredSquadChargeEnemyCoreV2(HouseClass* pHouse, CellStruct squadCenter,
			BuildingClass* pPreferredBld) noexcept
		{
			if (!pHouse || squadCenter == CellStruct::Empty)
				return;

			for (auto const pU : UnitClass::Array)
			{
				if (!pU || pU->Owner != pHouse || !pU->IsAlive || pU->InLimbo || !pU->Type
					|| pU->Type->Organic || pU->Type->Harvester || pU->Type->ResourceGatherer
					|| IsDeployerVehicle(pU) || pU->IsInAir())
				{
					continue;
				}

				if (ManhattanDist(pU->GetMapCoords(), squadCenter) > 4)
					continue;

				if (IsParasiteArmoredVehicleV2(pU->Type))
				{
					UnitClass* pBestVeh = nullptr;
					int32_t bestVehScore = 0;

					for (auto const pEnemyU : UnitClass::Array)
					{
						if (!pEnemyU || !pEnemyU->IsAlive || pEnemyU->InLimbo || !pEnemyU->Type || !pEnemyU->Owner
							|| pEnemyU->IsInAir() || pEnemyU->Type->Organic || pEnemyU->IsIronCurtained()
							|| !IsHostileHouse(pHouse, pEnemyU->Owner)
							|| IsHostileTechnoHiddenV2(pHouse, pEnemyU)
							|| !IsCellInSightOfV2(pHouse, pEnemyU->GetMapCoords()))
						{
							continue;
						}

						const int d = ManhattanDist(pU->GetMapCoords(), pEnemyU->GetMapCoords());

						if (d > 30)
							continue;

						const int32_t sc = UnitValueEstimate(pEnemyU->Type)
							+ ((pEnemyU->Type->Harvester || pEnemyU->Type->ResourceGatherer) ? 1500 : 0) - d * 35;

						if (sc > bestVehScore)
						{
							bestVehScore = sc;
							pBestVeh = pEnemyU;
						}
					}

					if (pBestVeh)
					{
						V2SyncArchiveTarget(pU, pBestVeh->GetMapCoords());
						NeuralAIv1Muscles::OrderFootAttack(pU, pBestVeh);
						continue;
					}
				}

				BuildingClass* pTargetBld = pPreferredBld;

				if (!pTargetBld || !pTargetBld->IsAlive || pTargetBld->InLimbo)
					pTargetBld = FindNearestDamageableEnemyBuildingV2(pHouse, pU, squadCenter, 36, false, true);

				if (pTargetBld)
				{
					V2SyncArchiveTarget(pU, pTargetBld->GetMapCoords());
					NeuralAIv1Muscles::OrderFootAttack(pU, pTargetBld);
				}
			}
		}

		bool IsCellInhibitedForSwV2(const HouseClass* pHouse, const SuperWeaponTypeClass* pSwType,
			CellStruct cell) noexcept
		{
			if (!pHouse || !pSwType || cell == CellStruct::Empty)
				return false;

			auto const* const pSwExt = SWTypeExt::TryFetch(pSwType);

			if (!pSwExt || (!pSwExt->SW_AnyInhibitor && pSwExt->SW_Inhibitors.empty()))
				return false;

			for (auto const pInhibBld : BuildingClass::Array)
			{
				if (!pInhibBld || !pInhibBld->IsAlive || pInhibBld->Health <= 0 || pInhibBld->InLimbo
					|| pInhibBld->Deactivated || !pInhibBld->Type || !pInhibBld->Owner
					|| pHouse->IsAlliedWith(pInhibBld->Owner) || !pInhibBld->IsPowerOnline()
					|| !IsEnemyBuildingKnownToV2(pHouse, pInhibBld))
				{
					continue;
				}

				if (!pSwExt->SW_AnyInhibitor && !pSwExt->SW_Inhibitors.Contains(pInhibBld->Type))
					continue;

				auto const* const pInhibExt = TechnoTypeExt::TryFetch(pInhibBld->Type);
				const int fallbackRange = pInhibBld->Type->Sight > 0
					? pInhibBld->Type->Sight
					: (pInhibBld->Type->Adjacent > 0 ? pInhibBld->Type->Adjacent : 12);
				const int range = pInhibExt ? pInhibExt->InhibitorRange.Get(fallbackRange) : fallbackRange;

				if (range <= 0)
					continue;

				const CellStruct center = CellClass::Coord2Cell(pInhibBld->GetCenterCoords());
				const int dx = static_cast<int>(cell.X) - static_cast<int>(center.X);
				const int dy = static_cast<int>(cell.Y) - static_cast<int>(center.Y);

				if (dx * dx + dy * dy <= range * range)
					return true;
			}

			return false;
		}

		bool DispatchSuperweaponStrike(HouseClass* pHouse, V2TacticalTask& task, const V2SpatialGraph& graph) noexcept
		{
			if (!pHouse || task.TargetNodeId >= graph.NodeCount)
				return false;

			SuperClass* pChosen = nullptr;
			SuperClass* pAnyReady = nullptr;
			SuperClass* pChronoWarp = pHouse->FindSuperWeapon(SuperWeaponType::ChronoWarp);
			const auto posture = static_cast<V2Posture>(task.Posture);

			for (auto const pSuper : pHouse->Supers)
			{
				if (!IsReadyCombatSuperweapon(pHouse, pSuper))
					continue;

				if (!pAnyReady)
					pAnyReady = pSuper;

				const SuperWeaponType swt = pSuper->Type->Type;

				if (posture == V2Posture::HoldOrSpecial)
				{
					if (swt == SuperWeaponType::IronCurtain)
					{
						pChosen = pSuper;
						break;
					}
				}
				else if (posture == V2Posture::Cautious)
				{
					if (swt == SuperWeaponType::PsychicReveal || swt == SuperWeaponType::SpyPlane)
					{
						pChosen = pSuper;
						break;
					}
				}
				else if (posture == V2Posture::Aggressive)
				{
					if (swt == SuperWeaponType::ChronoSphere && pChronoWarp)
					{
						pChosen = pSuper;
						break;
					}
				}

				if (!pChosen && swt != SuperWeaponType::ChronoSphere
					&& swt != SuperWeaponType::IronCurtain)
				{
					pChosen = pSuper;
				}
			}

			if (!pChosen)
				pChosen = pAnyReady;

			if (!pChosen)
				return false;

			const SuperWeaponType chosenSwt = pChosen->Type->Type;
			const Action chosenAct = pChosen->Type->Action;
			auto const* const pSwExt = SWTypeExt::TryFetch(pChosen->Type);
			const char* const pNewSwId = pSwExt ? pSwExt->TypeID.data() : "";
			const bool isSonarPulse = pNewSwId && _stricmp(pNewSwId, "SonarPulse") == 0;
			const bool isReconSw = chosenSwt == SuperWeaponType::PsychicReveal
				|| chosenSwt == SuperWeaponType::SpyPlane
				|| chosenAct == Action::PsychicReveal
				|| chosenAct == Action::SpyPlane;
			char aiTargetBuf[64] {};

			if (CCINIClass::INI_Rules)
				CCINIClass::INI_Rules->ReadString(pChosen->Type->ID, "SW.AITargeting", "", aiTargetBuf, sizeof(aiTargetBuf));

			const bool isOrbitalDropPod = (pNewSwId && _stricmp(pNewSwId, "DropPod") == 0)
				|| _stricmp(aiTargetBuf, "ParaDrop") == 0;
			const bool isPlaneDropSw = chosenSwt == SuperWeaponType::ParaDrop
				|| chosenSwt == SuperWeaponType::AmerParaDrop
				|| chosenAct == Action::ParaDrop
				|| chosenAct == Action::AmerParaDrop;
			const bool isDropSw = isPlaneDropSw || isOrbitalDropPod;
			const bool isGeneticMutator = chosenSwt == SuperWeaponType::GeneticMutator
				|| chosenAct == Action::GeneticConverter
				|| (pNewSwId && _stricmp(pNewSwId, "GeneticMutator") == 0);
			const bool isPsychicDom = chosenSwt == SuperWeaponType::PsychicDominator
				|| chosenAct == Action::PsychicDominator
				|| (pNewSwId && _stricmp(pNewSwId, "Dominator") == 0);
			const bool isEmPulseSw = pSwExt
				&& ((pNewSwId && _stricmp(pNewSwId, "EMPulse") == 0) || !pSwExt->EMPulse_Cannons.empty());
			bool isTacticalParalyzerEmp = false;

			if (isEmPulseSw)
			{
				const int empWpnIdx = std::max(0, pSwExt->EMPulse_WeaponIndex.Get());

				for (auto const pOwnBld : pHouse->Buildings)
				{
					if (!pOwnBld || !pOwnBld->IsAlive || pOwnBld->InLimbo || !pOwnBld->Type
						|| !pOwnBld->IsPowerOnline())
					{
						continue;
					}

					const bool matchesCannon = pSwExt->EMPulse_Cannons.empty()
						? (pOwnBld->Type->SuperWeapon == pChosen->Type->ArrayIndex
							|| pOwnBld->Type->SuperWeapon2 == pChosen->Type->ArrayIndex)
						: pSwExt->EMPulse_Cannons.Contains(pOwnBld->Type);

					if (!matchesCannon)
						continue;

					const auto pWS = pOwnBld->GetWeapon(empWpnIdx);
					const WeaponTypeClass* const pW = pWS ? pWS->WeaponType : nullptr;

					if (pW && (pW->Damage <= 25
						|| (pW->Warhead && (pW->Warhead->EMEffect
							|| (CCINIClass::INI_Rules
								&& CCINIClass::INI_Rules->ReadInteger(pW->Warhead->ID, "EMP.Duration", 0) > 0)))))
					{
						isTacticalParalyzerEmp = true;
						break;
					}
				}
			}

			auto canOffensiveSwHitCell = [&](CellStruct c) noexcept -> bool
			{
				if (c == CellStruct::Empty
					|| !MapClass::Instance.CoordinatesLegal(c)
					|| !NeuralAIv1Muscles::MaySuperweaponHitForV2(pHouse, c)
					|| IsCellInhibitedForSwV2(pHouse, pChosen->Type, c))
				{
					return false;
				}

				if (isEmPulseSw && pSwExt && pSwExt->GetEMPulseCannons(pHouse, c).empty())
					return false;

				return true;
			};

			// Helper: pick highest-value known enemy building + clear walkable drop cell next to it
			auto findBestEnemyCoreBuildingAndDrop = [&](const SuperWeaponTypeClass* pSwCheck, bool avoidDefs,
				bool avoidAA, SpeedType sp, MovementZone mz, BuildingClass*& outBld) noexcept -> CellStruct
			{
				outBld = nullptr;
				CellStruct bestDrop = CellStruct::Empty;
				int32_t bestVal = INT32_MIN;
				DWORD bestUid = UINT32_MAX;

				for (auto const pBld : BuildingClass::Array)
				{
					if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type
						|| pBld->Type->Insignificant || pBld->Type->InvisibleInGame || pBld->Type->Immune
						|| pBld->Type->Wall || pBld->Type->FirestormWall || pBld->Type->IsBaseDefense
						|| !IsHostileHouse(pHouse, pBld->Owner)
						|| NeuralAIv1Muscles::IsTacitTrucePartnerForV2(pHouse, pBld->Owner)
						|| !IsEnemyBuildingKnownToV2(pHouse, pBld))
					{
						continue;
					}

					int32_t bldVal = UnitValueEstimate(pBld->Type);

					if (pBld->Type->ToProtect)
						bldVal += 6500;
					else if (pBld->Type->ConstructionYard)
						bldVal += 6000;
					else if (pBld->Type->SuperWeapon != -1)
						bldVal += 5500;
					else if (pBld->Type->Factory != AbstractType::None)
						bldVal += 3500;
					else if (pBld->Type->TechLevel >= 6)
						bldVal += 3000;
					else if (pBld->Type->PowerBonus > pBld->Type->PowerDrain || pBld->Type->Refinery)
						bldVal += 2500;

					int32_t dropPenalty = 0;
					const CellStruct drop = FindClearLandDropCellNearV2(
						pHouse, pSwCheck, pBld->GetMapCoords(), 2, 6, avoidDefs, avoidAA, sp, mz, &dropPenalty);

					if (drop == CellStruct::Empty)
						continue;

					const int32_t net = bldVal - dropPenalty;

					if (net > bestVal || (net == bestVal && pBld->UniqueID < bestUid))
					{
						bestVal = net;
						bestUid = pBld->UniqueID;
						bestDrop = drop;
						outBld = pBld;
					}
				}

				return bestDrop;
			};

			CellStruct targetCell = CellStruct::Empty;
			CellStruct chronoSrcCell = CellStruct::Empty;
			CellStruct chronoDstCell = CellStruct::Empty;
			SuperClass* pComboIronCurtain = nullptr;
			SuperClass* pComboChronoSphere = nullptr;
			BuildingClass* pChargeFocusBld = nullptr;
			bool shouldChargeShiftedSquad = false;
			bool ironCurtainAntiInfantry = false;

			if (chosenSwt == SuperWeaponType::IronCurtain)
			{
				// Mode 0: Iron Curtain + Chrono Sphere instant-teleport combo (suicide trucks or heavy tanks)!
				SuperClass* pReadyChrono = pHouse->FindSuperWeapon(SuperWeaponType::ChronoSphere);

				if (pReadyChrono && pChronoWarp && IsReadyCombatSuperweapon(pHouse, pReadyChrono))
				{
					int32_t comboScore = 0;
					const CellStruct ownSrc = FindBestArmoredClusterCellV2(
						pHouse, CellStruct::Empty, 0, true, true, false, true, &comboScore);

					if (ownSrc != CellStruct::Empty && comboScore >= 2000
						&& !IsCellInhibitedForSwV2(pHouse, pChosen->Type, ownSrc)
						&& !IsCellInhibitedForSwV2(pHouse, pReadyChrono->Type, ownSrc))
					{
						BuildingClass* pCoreBld = nullptr;
						const CellStruct coreDrop = findBestEnemyCoreBuildingAndDrop(
							pReadyChrono->Type, false, false, SpeedType::Track, MovementZone::Normal, pCoreBld);

						if (coreDrop != CellStruct::Empty
							&& NeuralAIv1Muscles::MaySuperweaponHitForV2(pHouse, coreDrop))
						{
							pComboChronoSphere = pReadyChrono;
							chronoSrcCell = ownSrc;
							chronoDstCell = coreDrop;
							targetCell = ownSrc;
							pChargeFocusBld = pCoreBld;
							shouldChargeShiftedSquad = true;
						}
					}
				}

				// Mode 1: Active armored push in real enemy contact (prioritizing suicide trucks / parasite raiders / fighting tanks).
				// NEVER waste brief Iron Curtain invulnerability on idle tanks parked safely at home!
				if (targetCell == CellStruct::Empty)
				{
					int32_t contactScore = 0;
					CellStruct icCell = FindBestArmoredClusterCellV2(
						pHouse, task.AnchorCell, 24, false, true, true, true, &contactScore);

					if (icCell == CellStruct::Empty || contactScore < 1200)
					{
						icCell = FindBestArmoredClusterCellV2(
							pHouse, CellStruct::Empty, 0, false, true, true, true, &contactScore);
					}

					if (icCell != CellStruct::Empty && contactScore >= 1200
						&& !IsCellInhibitedForSwV2(pHouse, pChosen->Type, icCell))
					{
						targetCell = icCell;
						shouldChargeShiftedSquad = true;
					}
				}

				// Mode 2: Critical own/allied building emergency save (< 70% HP).
				if (targetCell == CellStruct::Empty)
				{
					for (auto const pFriendlyBld : BuildingClass::Array)
					{
						if (!pFriendlyBld || pFriendlyBld->InLimbo || !pFriendlyBld->IsAlive || !pFriendlyBld->Owner
							|| !pFriendlyBld->Type || pFriendlyBld->IsIronCurtained())
						{
							continue;
						}

						if (!pHouse->IsAlliedWith(pFriendlyBld->Owner) || pFriendlyBld->Owner->IsNeutral())
							continue;

						const bool isCrit = pFriendlyBld->Type->ToProtect
							|| pFriendlyBld->Type->ConstructionYard
							|| pFriendlyBld->Type->Factory == AbstractType::UnitType
							|| pFriendlyBld->Type->SuperWeapon != -1;

						if (isCrit && HealthBelowPercent(pFriendlyBld, 70)
							&& !WouldShieldKillFriendlyInfantryV2(pHouse, pFriendlyBld->GetMapCoords(), false, pChosen->Type)
							&& !IsCellInhibitedForSwV2(pHouse, pChosen->Type, pFriendlyBld->GetMapCoords()))
						{
							targetCell = pFriendlyBld->GetMapCoords();
							break;
						}
					}
				}

				// Mode 3: Offensive anti-infantry wipe when IronCurtain kills organics (>= 4 visible enemy organic infantry).
				if (targetCell == CellStruct::Empty
					&& RulesExt::Global()->IronCurtain_EffectOnOrganics.Get() == IronCurtainEffect::Kill)
				{
					std::vector<InfantryClass*> killableInf;

					for (auto const pInf : InfantryClass::Array)
					{
						if (!pInf || !pInf->IsAlive || pInf->InLimbo || pInf->Health <= 0 || !pInf->Type
							|| !pInf->Type->Organic || pInf->Type->Cyborg || pInf->IsIronCurtained()
							|| IsHostileTechnoHiddenV2(pHouse, pInf)
							|| !IsHostileHouse(pHouse, pInf->Owner)
							|| NeuralAIv1Muscles::IsTacitTrucePartnerForV2(pHouse, pInf->Owner)
							|| !IsCellInSightOfV2(pHouse, pInf->GetMapCoords()))
						{
							continue;
						}

						auto const pInfExt = TechnoTypeExt::TryFetch(pInf->Type);

						if (pInfExt && pInfExt->IronCurtain_Effect.isset()
							&& pInfExt->IronCurtain_Effect.Get() != IronCurtainEffect::Kill)
						{
							continue;
						}

						killableInf.push_back(pInf);
					}

					CellStruct bestInfCell = CellStruct::Empty;
					int bestInfCount = 3;
					DWORD bestInfUid = UINT32_MAX;

					for (auto const pCenter : killableInf)
					{
						const CellStruct cc = pCenter->GetMapCoords();

						if (!canOffensiveSwHitCell(cc) || WouldShieldKillFriendlyInfantryV2(pHouse, cc, false, pChosen->Type))
							continue;

						bool enemyVehInside = false;

						for (auto const pEU : UnitClass::Array)
						{
							if (pEU && pEU->IsAlive && !pEU->InLimbo && pEU->Type && !pEU->Type->Organic
								&& IsHostileHouse(pHouse, pEU->Owner)
								&& ManhattanDist(pEU->GetMapCoords(), cc) <= 2)
							{
								enemyVehInside = true;
								break;
							}
						}

						if (enemyVehInside)
							continue;

						int cnt = 0;

						for (auto const pOther : killableInf)
						{
							if (ManhattanDist(pOther->GetMapCoords(), cc) <= 2)
								++cnt;
						}

						if (cnt > bestInfCount || (cnt == bestInfCount && pCenter->UniqueID < bestInfUid))
						{
							bestInfCount = cnt;
							bestInfCell = cc;
							bestInfUid = pCenter->UniqueID;
						}
					}

					if (bestInfCell != CellStruct::Empty)
					{
						targetCell = bestInfCell;
						ironCurtainAntiInfantry = true;
					}
				}

				if (targetCell == CellStruct::Empty)
					return false;
			}
			else if (chosenSwt == SuperWeaponType::ChronoSphere && pChronoWarp)
			{
				auto const pIni = CCINIClass::INI_Rules;
				auto isShiftable = [pIni](const TechnoTypeClass* pT) noexcept -> bool
				{
					return pT && (!pIni || pIni->ReadBool(pT->ID, "Chronoshift.Allow", true));
				};
				auto hasFriendlyNear = [pHouse](CellStruct cell) noexcept -> bool
				{
					for (auto const pTech : TechnoClass::Array)
					{
						if (pTech && pTech->IsAlive && !pTech->InLimbo && pTech->Owner
							&& pHouse->IsAlliedWith(pTech->Owner)
							&& pTech->WhatAmI() != AbstractType::Building
							&& ManhattanDist(pTech->GetMapCoords(), cell) <= 2)
						{
							return true;
						}
					}

					return false;
				};

				// Mode 1: Iron-Curtained (or simultaneous Iron Curtain + Chrono combo) armored/suicide push straight to enemy core!
				SuperClass* pReadyIC = pHouse->FindSuperWeapon(SuperWeaponType::IronCurtain);
				const bool canComboIC = pReadyIC && IsReadyCombatSuperweapon(pHouse, pReadyIC);
				CellStruct icOrComboSrc = CellStruct::Empty;

				for (auto const pU : UnitClass::Array)
				{
					if (!pU || pU->Owner != pHouse || !pU->IsAlive || pU->InLimbo || !pU->Type
						|| !pU->IsIronCurtained() || pU->Type->Organic || pU->Type->Harvester
						|| pU->Type->ResourceGatherer || pU->IsInAir() || !isShiftable(pU->Type))
					{
						continue;
					}

					if (!IsCellInhibitedForSwV2(pHouse, pChosen->Type, pU->GetMapCoords()))
					{
						icOrComboSrc = pU->GetMapCoords();
						break;
					}
				}

				if (icOrComboSrc == CellStruct::Empty && canComboIC)
				{
					int32_t comboScore = 0;
					const CellStruct candSrc = FindBestArmoredClusterCellV2(
						pHouse, CellStruct::Empty, 0, true, true, false, true, &comboScore);

					if (candSrc != CellStruct::Empty && comboScore >= 2000
						&& !IsCellInhibitedForSwV2(pHouse, pChosen->Type, candSrc)
						&& !IsCellInhibitedForSwV2(pHouse, pReadyIC->Type, candSrc))
					{
						icOrComboSrc = candSrc;
						pComboIronCurtain = pReadyIC;
					}
				}

				if (icOrComboSrc != CellStruct::Empty)
				{
					BuildingClass* pCoreBld = nullptr;
					const CellStruct coreDrop = findBestEnemyCoreBuildingAndDrop(
						pChosen->Type, false, false, SpeedType::Track, MovementZone::Normal, pCoreBld);

					if (coreDrop != CellStruct::Empty
						&& ManhattanDist(icOrComboSrc, coreDrop) >= 16
						&& NeuralAIv1Muscles::MaySuperweaponHitForV2(pHouse, coreDrop))
					{
						chronoSrcCell = icOrComboSrc;
						chronoDstCell = coreDrop;
						targetCell = coreDrop;
						pChargeFocusBld = pCoreBld;
						shouldChargeShiftedSquad = true;
					}
					else
					{
						pComboIronCurtain = nullptr;
					}
				}

				// Mode 2 & 3: Instant-kill enemy ground MCV/tanks into Water/Rock OR beach enemy naval ships onto dry Clear land!
				if (chronoSrcCell == CellStruct::Empty)
				{
					const CellStruct homeAnchor = SafeNodeCell(graph, 0u);
					CellStruct knownWaterCell = CellStruct::Empty;
					CellStruct knownRockCell = CellStruct::Empty;
					CellStruct knownDryLandCell = CellStruct::Empty;

					if (homeAnchor != CellStruct::Empty)
					{
						const int mapL = graph.MapLeft;
						const int mapT = graph.MapTop;
						const int mapR = mapL + graph.MapWidth;
						const int mapB = mapT + graph.MapHeight;

						for (int y = mapT + 2; y < mapB - 2; y += 4)
						{
							for (int x = mapL + 2; x < mapR - 2; x += 4)
							{
								const CellStruct tc { static_cast<short>(x), static_cast<short>(y) };

								if (!MapClass::Instance.IsWithinUsableArea(tc, true)
									|| !IsCellExploredByV2(pHouse, tc))
								{
									continue;
								}

								auto const pC = MapClass::Instance.TryGetCellAt(tc);

								if (!pC || pC->GetBuilding() != nullptr || pC->FirstObject != nullptr
									|| IsCellInhibitedForSwV2(pHouse, pChosen->Type, tc))
								{
									continue;
								}

								if (knownWaterCell == CellStruct::Empty && pC->LandType == LandType::Water
									&& !pC->ContainsBridge())
								{
									knownWaterCell = tc;
								}
								else if (knownRockCell == CellStruct::Empty && pC->LandType == LandType::Rock)
								{
									knownRockCell = tc;
								}
								else if (knownDryLandCell == CellStruct::Empty && pC->LandType == LandType::Clear
									&& ManhattanDist(tc, homeAnchor) >= 12)
								{
									knownDryLandCell = tc;
								}
							}

							if (knownWaterCell != CellStruct::Empty && knownDryLandCell != CellStruct::Empty)
								break;
						}
					}

					const CellStruct groundDeathCell = (knownWaterCell != CellStruct::Empty) ? knownWaterCell : knownRockCell;
					int32_t bestKillScore = 0;
					DWORD bestKillUid = UINT32_MAX;

					for (auto const pEU : UnitClass::Array)
					{
						if (!pEU || !pEU->IsAlive || pEU->InLimbo || pEU->Health <= 0 || !pEU->Owner || !pEU->Type
							|| pEU->IsIronCurtained() || pEU->IsInAir() || pEU->Type->Organic
							|| pEU->Type->Teleporter || !isShiftable(pEU->Type)
							|| !IsHostileHouse(pHouse, pEU->Owner)
							|| NeuralAIv1Muscles::IsTacitTrucePartnerForV2(pHouse, pEU->Owner)
							|| IsHostileTechnoHiddenV2(pHouse, pEU))
						{
							continue;
						}

						const CellStruct ec = pEU->GetMapCoords();

						if (!IsCellInSightOfV2(pHouse, ec) || hasFriendlyNear(ec)
							|| IsCellInhibitedForSwV2(pHouse, pChosen->Type, ec))
						{
							continue;
						}

						const bool isPureGround = !pEU->Type->Naval && pEU->Type->SpeedType != SpeedType::Hover
							&& !IsAmphibiousLandAndWaterV2(pEU->Type) && !pEU->Type->JumpJet;
						const bool isPureNaval = pEU->Type->Naval && pEU->Type->SpeedType != SpeedType::Hover
							&& !IsAmphibiousLandAndWaterV2(pEU->Type);
						const bool isMcv = pEU->Type->DeploysInto && pEU->Type->DeploysInto->ConstructionYard;

						CellStruct killDst = CellStruct::Empty;

						if (isPureGround && groundDeathCell != CellStruct::Empty)
							killDst = groundDeathCell;
						else if (isPureNaval && knownDryLandCell != CellStruct::Empty)
							killDst = knownDryLandCell;
						else
							continue;

						int32_t clusterVal = UnitValueEstimate(pEU->Type) + (isMcv ? 3500 : 0);

						for (auto const pOther : UnitClass::Array)
						{
							if (!pOther || pOther == pEU || !pOther->IsAlive || pOther->InLimbo || !pOther->Type
								|| pOther->IsInAir() || pOther->IsIronCurtained() || pOther->Type->Organic
								|| !IsHostileHouse(pHouse, pOther->Owner) || !isShiftable(pOther->Type))
							{
								continue;
							}

							if (ManhattanDist(pOther->GetMapCoords(), ec) <= 2)
								clusterVal += UnitValueEstimate(pOther->Type);
						}

						if (!isMcv && clusterVal < 1200)
							continue;

						if (clusterVal > bestKillScore || (clusterVal == bestKillScore && pEU->UniqueID < bestKillUid))
						{
							bestKillScore = clusterVal;
							bestKillUid = pEU->UniqueID;
							chronoSrcCell = ec;
							chronoDstCell = killDst;
							targetCell = killDst;
						}
					}

					// Mode 4: FFA Enemy-vs-Enemy Chaos — shift Hostile A's tanks right next to Hostile B's base!
					if (chronoSrcCell == CellStruct::Empty)
					{
						for (auto const pEU : UnitClass::Array)
						{
							if (!pEU || !pEU->IsAlive || pEU->InLimbo || !pEU->Owner || !pEU->Type
								|| pEU->IsIronCurtained() || pEU->IsInAir() || pEU->Type->Organic
								|| pEU->Type->Harvester || !isShiftable(pEU->Type)
								|| !IsHostileHouse(pHouse, pEU->Owner)
								|| IsHostileTechnoHiddenV2(pHouse, pEU)
								|| !IsCellInSightOfV2(pHouse, pEU->GetMapCoords())
								|| hasFriendlyNear(pEU->GetMapCoords()))
							{
								continue;
							}

							if (UnitValueEstimate(pEU->Type) < 1000)
								continue;

							for (auto const pRivalBld : BuildingClass::Array)
							{
								if (!pRivalBld || !pRivalBld->IsAlive || pRivalBld->InLimbo || !pRivalBld->Owner
									|| !pRivalBld->Type || pRivalBld->Type->Immune || pRivalBld->Type->Insignificant
									|| pRivalBld->Owner == pEU->Owner || pEU->Owner->IsAlliedWith(pRivalBld->Owner)
									|| !IsHostileHouse(pHouse, pRivalBld->Owner)
									|| !IsEnemyBuildingKnownToV2(pHouse, pRivalBld))
								{
									continue;
								}

								const CellStruct drop = FindClearLandDropCellNearV2(
									pHouse, pChosen->Type, pRivalBld->GetMapCoords(), 2, 5, false, false,
									SpeedType::Track, MovementZone::Normal);

								if (drop != CellStruct::Empty && ManhattanDist(pEU->GetMapCoords(), drop) >= 20)
								{
									chronoSrcCell = pEU->GetMapCoords();
									chronoDstCell = drop;
									targetCell = drop;
									break;
								}
							}

							if (chronoSrcCell != CellStruct::Empty)
								break;
						}
					}
				}

				// Mode 5: Own spare Expansion MCV island jump OR Own Heavy Armored Backdoor Drop onto a CLEAR cell!
				if (chronoSrcCell == CellStruct::Empty)
				{
					const CellStruct homeAnchor = SafeNodeCell(graph, 0u);
					int32_t ownSquadScore = 0;
					CellStruct ownSrc = FindBestArmoredClusterCellV2(
						pHouse, homeAnchor, 32, true, true, false, false, &ownSquadScore);

					if (ownSrc == CellStruct::Empty)
					{
						ownSrc = FindBestArmoredClusterCellV2(
							pHouse, CellStruct::Empty, 0, true, true, false, false, &ownSquadScore);
					}

					if (ownSrc != CellStruct::Empty && ownSquadScore >= 2500
						&& !IsCellInhibitedForSwV2(pHouse, pChosen->Type, ownSrc))
					{
						BuildingClass* pCoreBld = nullptr;
						const CellStruct safeRearDrop = findBestEnemyCoreBuildingAndDrop(
							pChosen->Type, true, false, SpeedType::Track, MovementZone::Normal, pCoreBld);

						if (safeRearDrop != CellStruct::Empty
							&& ManhattanDist(ownSrc, safeRearDrop) >= 20
							&& NeuralAIv1Muscles::MaySuperweaponHitForV2(pHouse, safeRearDrop))
						{
							chronoSrcCell = ownSrc;
							chronoDstCell = safeRearDrop;
							targetCell = safeRearDrop;
							pChargeFocusBld = pCoreBld;
							shouldChargeShiftedSquad = true;
						}
					}
				}

				if (chronoSrcCell == CellStruct::Empty || chronoDstCell == CellStruct::Empty)
					return false;
			}
			else if (isSonarPulse)
			{
				// Sonar Pulse Pro: target explored WATER near damaged own ships/Shipyards, enemy Shipyards, or sea lanes!
				CellStruct bestWater = CellStruct::Empty;
				int32_t bestWaterScore = 0;

				for (auto const pBld : BuildingClass::Array)
				{
					if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || !pBld->Owner)
						continue;

					const bool isNavalSite = pBld->Type->Naval || pBld->Type->SpeedType == SpeedType::Float;

					if (!isNavalSite)
						continue;

					const bool isHostileYard = IsHostileHouse(pHouse, pBld->Owner) && IsEnemyBuildingKnownToV2(pHouse, pBld);
					const bool isOwnDamagedYard = (pBld->Owner == pHouse || pHouse->IsAlliedWith(pBld->Owner))
						&& HealthBelowPercent(pBld, 90);

					if (!isHostileYard && !isOwnDamagedYard)
						continue;

					const CellStruct bc = pBld->GetMapCoords();

					if (!IsCellExploredByV2(pHouse, bc) || IsCellInhibitedForSwV2(pHouse, pChosen->Type, bc))
						continue;

					const int32_t sc = isOwnDamagedYard ? 5000 : 3500;

					if (sc > bestWaterScore)
					{
						bestWaterScore = sc;
						bestWater = bc;
					}
				}

				for (auto const pShip : UnitClass::Array)
				{
					if (!pShip || !pShip->IsAlive || pShip->InLimbo || !pShip->Type || !pShip->Owner
						|| !pShip->Type->Naval)
					{
						continue;
					}

					const CellStruct scCell = pShip->GetMapCoords();
					const bool ownHit = pShip->Owner == pHouse && HealthBelowPercent(pShip, 90);
					const bool enemySub = IsHostileHouse(pHouse, pShip->Owner) && pShip->Type->Underwater
						&& IsCellInSightOfV2(pHouse, scCell);

					if (!ownHit && !enemySub)
						continue;

					if (!IsCellExploredByV2(pHouse, scCell) || IsCellInhibitedForSwV2(pHouse, pChosen->Type, scCell))
						continue;

					const int32_t sc = enemySub ? 6000 : 4500;

					if (sc > bestWaterScore)
					{
						bestWaterScore = sc;
						bestWater = scCell;
					}
				}

				if (bestWater == CellStruct::Empty && task.AnchorCell != CellStruct::Empty)
				{
					for (int r = 0; r <= 12 && bestWater == CellStruct::Empty; r += 3)
					{
						for (int dy = -r; dy <= r && bestWater == CellStruct::Empty; dy += 3)
						{
							for (int dx = -r; dx <= r; dx += 3)
							{
								const CellStruct tc {
									static_cast<short>(task.AnchorCell.X + dx),
									static_cast<short>(task.AnchorCell.Y + dy)
								};
								auto const pC = MapClass::Instance.TryGetCellAt(tc);

								if (pC && pC->LandType == LandType::Water && IsCellExploredByV2(pHouse, tc)
									&& !IsCellInhibitedForSwV2(pHouse, pChosen->Type, tc))
								{
									bestWater = tc;
									break;
								}
							}
						}
					}
				}

				if (bestWater == CellStruct::Empty)
					return false;

				targetCell = bestWater;
			}
			else if (isReconSw)
			{
				targetCell = task.AnchorCell;

				if (targetCell == CellStruct::Empty
					|| !MapClass::Instance.CoordinatesLegal(targetCell)
					|| IsCellInhibitedForSwV2(pHouse, pChosen->Type, targetCell))
				{
					return false;
				}
			}
			else if (isDropSw)
			{
				// ParaDrop / American ParaDrop / GDI Drop Pod Pro:
				// find a clear walkable cell beside undefended high-value enemy rear structures (Power, Refinery,
				// Tech, Factory, Superweapon), avoiding enemy ground defenses and (for plane drops) heavy AA!
				BuildingClass* pDropFocusBld = nullptr;
				CellStruct safeDrop = findBestEnemyCoreBuildingAndDrop(
					pChosen->Type, true, isPlaneDropSw, SpeedType::Foot, MovementZone::Infantry, pDropFocusBld);

				if (safeDrop == CellStruct::Empty && task.AnchorCell != CellStruct::Empty)
				{
					safeDrop = FindClearLandDropCellNearV2(
						pHouse, pChosen->Type, task.AnchorCell, 0, 8, true, isPlaneDropSw,
						SpeedType::Foot, MovementZone::Infantry);
				}

				if (safeDrop == CellStruct::Empty || !NeuralAIv1Muscles::MaySuperweaponHitForV2(pHouse, safeDrop))
					return false;

				targetCell = safeDrop;
			}
			else if (isTacticalParalyzerEmp)
			{
				// EMP Cannon Pro (GAPULS / NAPULS, Range=30, EMP warhead):
				// 1) Defensive EMP on enemy armored/naval threats approaching own/allied base (<= 22 cells).
				// 2) Offensive Push-Sync EMP on enemy defenses & mechanized units right where our army is engaging (<= 16 cells).
				// 3) Fallback only on dense enemy Harvester/Refinery cluster (>= 3000) within actual cannon range!
				CellStruct bestEmpCell = CellStruct::Empty;
				int32_t bestEmpScore = 0;
				DWORD bestEmpUid = UINT32_MAX;

				auto nearOwnBase = [pHouse](CellStruct c, int rad) noexcept -> bool
				{
					for (auto const pOwnB : BuildingClass::Array)
					{
						if (pOwnB && pOwnB->IsAlive && !pOwnB->InLimbo && pOwnB->Owner
							&& pHouse->IsAlliedWith(pOwnB->Owner) && !pOwnB->Owner->IsNeutral()
							&& ManhattanDist(pOwnB->GetMapCoords(), c) <= rad)
						{
							return true;
						}
					}

					return false;
				};

				auto nearOwnCombatUnits = [pHouse](CellStruct c, int rad) noexcept -> bool
				{
					for (auto const pOwnF : FootClass::Array)
					{
						if (!pOwnF || pOwnF->Owner != pHouse || !pOwnF->IsAlive || pOwnF->InLimbo
							|| pOwnF->WhatAmI() == AbstractType::Aircraft || IsHarvesterUnit(pOwnF))
						{
							continue;
						}

						if (ManhattanDist(pOwnF->GetMapCoords(), c) <= rad)
							return true;
					}

					return false;
				};

				// Candidate centers: visible non-organic enemy vehicles/ships & known active enemy base defenses
				for (auto const pEU : UnitClass::Array)
				{
					if (!pEU || !pEU->IsAlive || pEU->InLimbo || pEU->Health <= 0 || !pEU->Type || !pEU->Owner
						|| pEU->Type->Organic || pEU->IsInAir() || pEU->IsUnderEMP() || pEU->IsIronCurtained()
						|| !IsHostileHouse(pHouse, pEU->Owner)
						|| NeuralAIv1Muscles::IsTacitTrucePartnerForV2(pHouse, pEU->Owner)
						|| IsHostileTechnoHiddenV2(pHouse, pEU))
					{
						continue;
					}

					const CellStruct uc = pEU->GetMapCoords();

					if (!IsCellInSightOfV2(pHouse, uc) || !canOffensiveSwHitCell(uc))
						continue;

					const bool threatAtBase = nearOwnBase(uc, 22);
					const bool pushClash = nearOwnCombatUnits(uc, 16);

					int32_t sc = 0;

					for (auto const pOth : UnitClass::Array)
					{
						if (pOth && pOth->IsAlive && !pOth->InLimbo && pOth->Type && !pOth->Type->Organic
							&& !pOth->IsInAir() && !pOth->IsUnderEMP() && IsHostileHouse(pHouse, pOth->Owner)
							&& ManhattanDist(pOth->GetMapCoords(), uc) <= 5)
						{
							sc += UnitValueEstimate(pOth->Type);
						}
					}

					for (auto const pEB : BuildingClass::Array)
					{
						if (pEB && pEB->IsAlive && !pEB->InLimbo && pEB->Type && pEB->Type->IsBaseDefense
							&& !pEB->IsUnderEMP() && IsHostileHouse(pHouse, pEB->Owner)
							&& IsEnemyBuildingKnownToV2(pHouse, pEB)
							&& ManhattanDist(pEB->GetMapCoords(), uc) <= 5)
						{
							sc += UnitValueEstimate(pEB->Type) + 800;
						}
					}

					if (threatAtBase)
						sc += 4500;
					else if (pushClash)
						sc += 3500;
					else if (sc < 3000)
						continue;

					if (sc > bestEmpScore || (sc == bestEmpScore && pEU->UniqueID < bestEmpUid))
					{
						bestEmpScore = sc;
						bestEmpUid = pEU->UniqueID;
						bestEmpCell = uc;
					}
				}

				for (auto const pEB : BuildingClass::Array)
				{
					if (!pEB || !pEB->IsAlive || pEB->InLimbo || !pEB->Type || !pEB->Owner
						|| !pEB->Type->IsBaseDefense || pEB->IsUnderEMP() || pEB->IsIronCurtained()
						|| !IsHostileHouse(pHouse, pEB->Owner)
						|| NeuralAIv1Muscles::IsTacitTrucePartnerForV2(pHouse, pEB->Owner)
						|| !IsEnemyBuildingKnownToV2(pHouse, pEB))
					{
						continue;
					}

					const CellStruct bc = pEB->GetMapCoords();

					if (!canOffensiveSwHitCell(bc) || !nearOwnCombatUnits(bc, 16))
						continue;

					int32_t sc = 3500;

					for (auto const pOthB : BuildingClass::Array)
					{
						if (pOthB && pOthB->IsAlive && !pOthB->InLimbo && pOthB->Type && pOthB->Type->IsBaseDefense
							&& !pOthB->IsUnderEMP() && IsHostileHouse(pHouse, pOthB->Owner)
							&& IsEnemyBuildingKnownToV2(pHouse, pOthB)
							&& ManhattanDist(pOthB->GetMapCoords(), bc) <= 5)
						{
							sc += UnitValueEstimate(pOthB->Type) + 900;
						}
					}

					if (sc > bestEmpScore || (sc == bestEmpScore && pEB->UniqueID < bestEmpUid))
					{
						bestEmpScore = sc;
						bestEmpUid = pEB->UniqueID;
						bestEmpCell = bc;
					}
				}

				if (bestEmpCell == CellStruct::Empty)
					return false;

				targetCell = bestEmpCell;
			}
			else if (isGeneticMutator)
			{
				std::vector<InfantryClass*> visHostileInf;

				for (auto const pInf : InfantryClass::Array)
				{
					if (!pInf || !pInf->IsAlive || pInf->InLimbo || pInf->Health <= 0 || !pInf->Type
						|| pInf->Type->Cyborg || !pInf->Type->Organic || IsHostileTechnoHiddenV2(pHouse, pInf)
						|| !IsHostileHouse(pHouse, pInf->Owner)
						|| NeuralAIv1Muscles::IsTacitTrucePartnerForV2(pHouse, pInf->Owner))
					{
						continue;
					}

					const CellStruct ic = pInf->GetMapCoords();

					if (IsCellInSightOfV2(pHouse, ic))
						visHostileInf.push_back(pInf);
				}

				auto pickMutatorCell = [&](bool nearAnchorOnly) noexcept -> CellStruct
				{
					CellStruct bestCell = CellStruct::Empty;
					int bestCount = 0;
					DWORD bestUid = UINT32_MAX;

					for (auto const pCenter : visHostileInf)
					{
						const CellStruct cc = pCenter->GetMapCoords();

						if (nearAnchorOnly && task.AnchorCell != CellStruct::Empty
							&& ManhattanDist(cc, task.AnchorCell) > 22)
						{
							continue;
						}

						if (!canOffensiveSwHitCell(cc))
							continue;

						int count = 0;

						for (auto const pOther : visHostileInf)
						{
							if (ManhattanDist(pOther->GetMapCoords(), cc) <= 3)
								++count;
						}

						if (count > bestCount || (count == bestCount && pCenter->UniqueID < bestUid))
						{
							bestCount = count;
							bestCell = cc;
							bestUid = pCenter->UniqueID;
						}
					}

					return bestCount >= 3 ? bestCell : CellStruct::Empty;
				};

				targetCell = pickMutatorCell(true);

				if (targetCell == CellStruct::Empty)
					targetCell = pickMutatorCell(false);

				if (targetCell == CellStruct::Empty)
					return false;
			}
			else if (isPsychicDom)
			{
				std::vector<FootClass*> visHostileUnits;

				for (auto const pUnit : UnitClass::Array)
				{
					if (!pUnit || !pUnit->IsAlive || pUnit->InLimbo || pUnit->Health <= 0 || !pUnit->Type
						|| pUnit->Type->Insignificant || pUnit->Type->ImmuneToPsionics || pUnit->IsInAir()
						|| IsHostileTechnoHiddenV2(pHouse, pUnit)
						|| !IsHostileHouse(pHouse, pUnit->Owner)
						|| NeuralAIv1Muscles::IsTacitTrucePartnerForV2(pHouse, pUnit->Owner))
					{
						continue;
					}

					if (IsCellInSightOfV2(pHouse, pUnit->GetMapCoords()))
						visHostileUnits.push_back(pUnit);
				}

				for (auto const pInf : InfantryClass::Array)
				{
					if (!pInf || !pInf->IsAlive || pInf->InLimbo || pInf->Health <= 0 || !pInf->Type
						|| pInf->Type->Insignificant || pInf->Type->ImmuneToPsionics || pInf->IsInAir()
						|| IsHostileTechnoHiddenV2(pHouse, pInf)
						|| !IsHostileHouse(pHouse, pInf->Owner)
						|| NeuralAIv1Muscles::IsTacitTrucePartnerForV2(pHouse, pInf->Owner))
					{
						continue;
					}

					if (IsCellInSightOfV2(pHouse, pInf->GetMapCoords()))
						visHostileUnits.push_back(pInf);
				}

				auto pickDomCluster = [&](bool nearAnchorOnly, int minUnits) noexcept -> CellStruct
				{
					CellStruct bestCell = CellStruct::Empty;
					int32_t bestScore = 0;
					DWORD bestUid = UINT32_MAX;

					for (auto const pCenter : visHostileUnits)
					{
						const CellStruct cc = pCenter->GetMapCoords();

						if (nearAnchorOnly && task.AnchorCell != CellStruct::Empty
							&& ManhattanDist(cc, task.AnchorCell) > 20)
						{
							continue;
						}

						if (!canOffensiveSwHitCell(cc))
							continue;

						int count = 0;
						int vehCount = 0;
						int32_t score = 0;

						for (auto const pOther : visHostileUnits)
						{
							if (ManhattanDist(pOther->GetMapCoords(), cc) <= 3)
							{
								++count;
								const bool isVeh = pOther->WhatAmI() == AbstractType::Unit;

								if (isVeh)
									++vehCount;

								score += UnitValueEstimate(pOther->GetTechnoType()) * (isVeh ? 2 : 1);
							}
						}

						if (count < minUnits || (minUnits >= 2 && vehCount == 0 && count < 3))
							continue;

						if (score > bestScore || (score == bestScore && pCenter->UniqueID < bestUid))
						{
							bestScore = score;
							bestCell = cc;
							bestUid = pCenter->UniqueID;
						}
					}

					return bestCell;
				};

				auto pickDomBuilding = [&](bool nearAnchorOnly) noexcept -> CellStruct
				{
					CellStruct bestCell = CellStruct::Empty;
					int32_t bestScore = 0;
					DWORD bestUid = UINT32_MAX;

					for (auto const pBld : BuildingClass::Array)
					{
						if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type
							|| pBld->Type->Insignificant || pBld->Type->InvisibleInGame || pBld->Type->Immune
							|| !IsHostileHouse(pHouse, pBld->Owner)
							|| NeuralAIv1Muscles::IsTacitTrucePartnerForV2(pHouse, pBld->Owner)
							|| !IsEnemyBuildingKnownToV2(pHouse, pBld))
						{
							continue;
						}

						const CellStruct bc = pBld->GetMapCoords();

						if (nearAnchorOnly && task.AnchorCell != CellStruct::Empty
							&& ManhattanDist(bc, task.AnchorCell) > 20)
						{
							continue;
						}

						if (!canOffensiveSwHitCell(bc))
							continue;

						int32_t sc = UnitValueEstimate(pBld->Type);

						if (pBld->Type->ConstructionYard || pBld->Type->SuperWeapon != -1)
							sc += 4000;
						else if (pBld->Type->Factory != AbstractType::None)
							sc += 2500;

						if (sc > bestScore || (sc == bestScore && pBld->UniqueID < bestUid))
						{
							bestScore = sc;
							bestCell = bc;
							bestUid = pBld->UniqueID;
						}
					}

					return bestCell;
				};

				targetCell = pickDomCluster(true, 2);

				if (targetCell == CellStruct::Empty)
					targetCell = pickDomCluster(false, 2);

				if (targetCell == CellStruct::Empty)
					targetCell = pickDomBuilding(true);

				if (targetCell == CellStruct::Empty)
					targetCell = pickDomBuilding(false);

				if (targetCell == CellStruct::Empty)
					targetCell = pickDomCluster(true, 1);

				if (targetCell == CellStruct::Empty)
					targetCell = pickDomCluster(false, 1);

				if (targetCell == CellStruct::Empty)
					return false;
			}
			else
			{
				std::vector<BuildingClass*> knownHostileBlds;
				std::vector<FootClass*> visHostileUnits;

				for (auto const pBld : BuildingClass::Array)
				{
					if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type
						|| pBld->Type->Insignificant || pBld->Type->InvisibleInGame || pBld->Type->Immune
						|| !IsHostileHouse(pHouse, pBld->Owner)
						|| NeuralAIv1Muscles::IsTacitTrucePartnerForV2(pHouse, pBld->Owner)
						|| !IsEnemyBuildingKnownToV2(pHouse, pBld))
					{
						continue;
					}

					knownHostileBlds.push_back(pBld);
				}

				for (auto const pFoot : FootClass::Array)
				{
					if (!pFoot || !pFoot->IsAlive || pFoot->InLimbo || pFoot->Health <= 0
						|| pFoot->IsInAir() || pFoot->WhatAmI() == AbstractType::Aircraft
						|| IsHostileTechnoHiddenV2(pHouse, pFoot)
						|| !IsHostileHouse(pHouse, pFoot->Owner)
						|| NeuralAIv1Muscles::IsTacitTrucePartnerForV2(pHouse, pFoot->Owner))
					{
						continue;
					}

					auto const pFT = pFoot->GetTechnoType();

					if (!pFT || pFT->Insignificant)
						continue;

					if (IsCellInSightOfV2(pHouse, pFoot->GetMapCoords()))
						visHostileUnits.push_back(pFoot);
				}

				auto scoreHostileBld = [](const BuildingClass* pBld) noexcept -> int32_t
				{
					int32_t sc = UnitValueEstimate(pBld->Type);

					if (pBld->Type->ToProtect)
						sc += 7000;
					else if (pBld->Type->ConstructionYard)
						sc += 6000;
					else if (pBld->Type->SuperWeapon != -1)
						sc += 5500;
					else if (pBld->Type->Factory != AbstractType::None)
						sc += 3500;
					else if (pBld->Type->TechLevel >= 7)
						sc += 3000;
					else if (pBld->Type->PowerBonus > pBld->Type->PowerDrain || pBld->Type->Refinery)
						sc += 2000;

					return sc;
				};

				auto pickBlastTarget = [&](bool nearAnchorOnly) noexcept -> CellStruct
				{
					CellStruct bestCell = CellStruct::Empty;
					int32_t bestScore = 0;
					DWORD bestUid = UINT32_MAX;

					for (auto const pCenterBld : knownHostileBlds)
					{
						const CellStruct bc = pCenterBld->GetMapCoords();

						if (nearAnchorOnly && task.AnchorCell != CellStruct::Empty
							&& ManhattanDist(bc, task.AnchorCell) > 22)
						{
							continue;
						}

						if (!canOffensiveSwHitCell(bc))
							continue;

						int32_t clusterScore = 0;

						for (auto const pOtherBld : knownHostileBlds)
						{
							if (ManhattanDist(pOtherBld->GetMapCoords(), bc) <= 4)
								clusterScore += scoreHostileBld(pOtherBld);
						}

						for (auto const pOtherU : visHostileUnits)
						{
							if (ManhattanDist(pOtherU->GetMapCoords(), bc) <= 4)
								clusterScore += UnitValueEstimate(pOtherU->GetTechnoType());
						}

						if (clusterScore > bestScore
							|| (clusterScore == bestScore && pCenterBld->UniqueID < bestUid))
						{
							bestScore = clusterScore;
							bestCell = bc;
							bestUid = pCenterBld->UniqueID;
						}
					}

					for (auto const pCenterU : visHostileUnits)
					{
						const CellStruct uc = pCenterU->GetMapCoords();

						if (nearAnchorOnly && task.AnchorCell != CellStruct::Empty
							&& ManhattanDist(uc, task.AnchorCell) > 22)
						{
							continue;
						}

						if (!canOffensiveSwHitCell(uc))
							continue;

						int unitClusterCount = 0;
						int32_t clusterScore = 0;

						for (auto const pOtherU : visHostileUnits)
						{
							if (ManhattanDist(pOtherU->GetMapCoords(), uc) <= 4)
							{
								++unitClusterCount;
								clusterScore += UnitValueEstimate(pOtherU->GetTechnoType());
							}
						}

						if (unitClusterCount < 3)
							continue;

						for (auto const pOtherBld : knownHostileBlds)
						{
							if (ManhattanDist(pOtherBld->GetMapCoords(), uc) <= 4)
								clusterScore += scoreHostileBld(pOtherBld);
						}

						if (clusterScore > bestScore
							|| (clusterScore == bestScore && pCenterU->UniqueID < bestUid))
						{
							bestScore = clusterScore;
							bestCell = uc;
							bestUid = pCenterU->UniqueID;
						}
					}

					return bestCell;
				};

				targetCell = pickBlastTarget(true);

				if (targetCell == CellStruct::Empty)
					targetCell = pickBlastTarget(false);

				if (targetCell == CellStruct::Empty)
					return false;

				int nearbyKnownBlds = 0;
				int nearbyVisibleUnits = 0;

				for (auto const pBld : knownHostileBlds)
				{
					if (ManhattanDist(pBld->GetMapCoords(), targetCell) <= 4)
						++nearbyKnownBlds;
				}

				for (auto const pU : visHostileUnits)
				{
					if (ManhattanDist(pU->GetMapCoords(), targetCell) <= 4)
						++nearbyVisibleUnits;
				}

				if (nearbyKnownBlds == 0 && nearbyVisibleUnits == 0)
					return false;
			}

			if (targetCell == CellStruct::Empty || !MapClass::Instance.CoordinatesLegal(targetCell))
				return false;

			const bool isFriendlyOrIntelSw = ((chosenSwt == SuperWeaponType::IronCurtain && !ironCurtainAntiInfantry)
				|| chosenSwt == SuperWeaponType::ForceShield
				|| isReconSw
				|| isSonarPulse);

			if (!isFriendlyOrIntelSw && !NeuralAIv1Muscles::MaySuperweaponHitForV2(pHouse, targetCell))
				return false;

			if (chosenSwt == SuperWeaponType::ChronoSphere && pChronoWarp)
			{
				if (chronoSrcCell == CellStruct::Empty || chronoDstCell == CellStruct::Empty)
					return false;

				if (pComboIronCurtain)
				{
					pComboIronCurtain->Launch(chronoSrcCell, false);
					DischargeFiredSuperweaponV2(pComboIronCurtain);
				}

				pChosen->ChronoMapCoords = chronoSrcCell;
				pChronoWarp->ChronoMapCoords = chronoSrcCell;
				pChosen->Launch(chronoSrcCell, false);
				pChronoWarp->Launch(chronoDstCell, false);
				DischargeFiredSuperweaponV2(pChosen);
				DischargeFiredSuperweaponV2(pChronoWarp);

				if (shouldChargeShiftedSquad)
					OrderArmoredSquadChargeEnemyCoreV2(pHouse, chronoDstCell, pChargeFocusBld);
			}
			else if (chosenSwt == SuperWeaponType::IronCurtain && pComboChronoSphere && pChronoWarp
				&& chronoSrcCell != CellStruct::Empty && chronoDstCell != CellStruct::Empty)
			{
				pChosen->Launch(chronoSrcCell, false);
				DischargeFiredSuperweaponV2(pChosen);
				pComboChronoSphere->ChronoMapCoords = chronoSrcCell;
				pChronoWarp->ChronoMapCoords = chronoSrcCell;
				pComboChronoSphere->Launch(chronoSrcCell, false);
				pChronoWarp->Launch(chronoDstCell, false);
				DischargeFiredSuperweaponV2(pComboChronoSphere);
				DischargeFiredSuperweaponV2(pChronoWarp);
				OrderArmoredSquadChargeEnemyCoreV2(pHouse, chronoDstCell, pChargeFocusBld);
			}
			else
			{
				pChosen->Launch(targetCell, false);
				DischargeFiredSuperweaponV2(pChosen);

				if (chosenSwt == SuperWeaponType::IronCurtain && shouldChargeShiftedSquad)
					OrderArmoredSquadChargeEnemyCoreV2(pHouse, targetCell, pChargeFocusBld);
			}

			task.State = V2TaskState::Executing;
			task.StateEnteredFrame = Unsorted::CurrentFrame;
			task.MaxDurationFrames = 240;

			if (isReconSw || isSonarPulse)
				task.OutcomeFlags |= OutcomeIntelRevealed | OutcomeSuccess;

			return true;
		}
	}

	bool PrimitiveRequiresUnits(V2PrimitiveId primitive) noexcept
	{
		switch (primitive)
		{
		case V2PrimitiveId::NoOp:
		case V2PrimitiveId::ExpandOrFortifyZone:
		case V2PrimitiveId::SuperweaponStrikeZone:
			return false;
		default:
			return true;
		}
	}

	namespace
	{
		bool IsUrgentOwnThreatNodeV2(const V2SpatialGraph& graph, uint8_t nodeId) noexcept
		{
			if (nodeId >= graph.NodeCount || nodeId >= MAX_SPATIAL_NODES)
				return false;

			auto const& stats = graph.NodeStats[nodeId];

			if (stats.OwnUnderAttackUrgency > 0)
				return true;

			const bool isOwnBaseOrStruct = nodeId == 0u || stats.OwnBuildingCost > 0 || stats.OwnConYardOrMcvCount > 0;
			const bool hasImmediateEnemy = stats.EnemyGroundArmyVal > 0 || stats.EnemyAirVal > 0;
			return isOwnBaseOrStruct && hasImmediateEnemy;
		}
	}

	void BuildTacticalLegalityMasks(const HouseClass* pHouse, const V2SpatialGraph& graph,
		const V2OwnForceSummary& force, V2TacticalLegalityMasks& outMasks) noexcept
	{
		outMasks = V2TacticalLegalityMasks {};
		outMasks.LegalPrimitiveMask = 1u;

		if (!pHouse || graph.NodeCount == 0u)
			return;

		// Deterministic single pass: merge unleased and passive ZoneHold/Defend RoutineTask units into eligible offensive roles,
		// detect true air/amphibious transports, and compute strict preemptable and retreat eligibility
		uint16_t reassignableRoles = 0u;
		uint16_t strictPreemptableRoles = 0u;
		uint16_t retreatEligibleRoles = 0u;
		bool hasAmphibOrAirTransport = false;
		bool backdoorAirCapable = false;
		bool hasEligibleEngineer = false;
		bool hasEligibleSpy = false;
		bool hasEligibleHijacker = false;
		bool hasEligibleArmedSpecOps = false;
		bool hasEligibleMcv = false;
		bool hasEligibleSelfWaterDeployer = false;
		bool hasEligibleWaterBldDeployer = false;
		int maxSameLandAirliftSize = 0;

		struct EligibleMaskFootV2
		{
			CellStruct Cell { CellStruct::Empty };
			const TechnoTypeClass* Type { nullptr };
			int GroundZone { -1 };
			uint16_t RoleBit { 0u };
			bool IsIdleOrZoneHold { false };
			bool IsPreemptable { false };
			bool IsReassignLease { false };
			bool IsSelfWaterOrAir { false };
			bool IsAssaultEligible { false };
			bool IsDeployer { false };
			bool IsSpecialistOrDeployer { false };
			bool IsScoutEligible { false };
			bool IsSameLandAirlift { false };
			bool IsFlyerOrAir { false };
			int PassSize { 1 };
		};

		std::vector<EligibleMaskFootV2> eligibleMaskFoots;
		std::vector<FootClass*> eligibleNavalUnits;
		std::vector<const TechnoTypeClass*> eligibleGroundDeployerTypes;
		const CellStruct homeCell = SafeNodeCell(graph, 0u);
		const int homeGroundZone = (graph.NodeCount > 0u && graph.NodeMeta[0].GroundZone > 1)
			? graph.NodeMeta[0].GroundZone
			: (homeCell != CellStruct::Empty
				? MapClass::Instance.GetMovementZoneType(homeCell, MovementZone::Normal, false)
				: -1);
		int strandedMaxSize = 0;
		int strandedMinSize = 0;
		int strandedTotalSize = 0;
		const int32_t now = Unsorted::CurrentFrame;
		auto const* const pTaskState = GetHouseTaskStateConst(pHouse);
		const bool campaignRestricted = NeuralAI::IsCampaignRestricted(pHouse);

		for (auto const pFoot : FootClass::Array)
		{
			if (!pFoot || pFoot->Owner != pHouse || !pFoot->IsAlive || pFoot->InLimbo
				|| pFoot->Transporter || pFoot->BunkerLinkedItem || pFoot->Deactivated || pFoot->IsUnderEMP())
			{
				continue;
			}

			if (campaignRestricted && pFoot->Team != nullptr)
				continue;

			if (IsFootLeavingFactory(pFoot) || NeuralAIv1Muscles::IsFootInLandTaxi(pHouse, pFoot->UniqueID))
				continue;

			auto const pType = pFoot->GetTechnoType();

			if (!pType || pFoot->SlaveOwner != nullptr || pType->Slaved)
				continue;

			if (IsAmphibOrAirTransportTypeV2(pType))
			{
				hasAmphibOrAirTransport = true;

				if (IsFlyingTransportOrCarryallTypeV2(pType))
				{
					backdoorAirCapable = true;
					const bool isAirCarryall = pType->WhatAmI() == AbstractType::AircraftType
						&& static_cast<const AircraftTypeClass*>(pType)->Carryall;
					auto const pTransExt = TechnoTypeExt::TryFetch(pType);
					const bool isExtCarryall = pTransExt && pTransExt->Carryall;

					if (isAirCarryall || isExtCarryall)
						maxSameLandAirliftSize = std::max(maxSameLandAirliftSize, 3);
					else
						maxSameLandAirliftSize = std::max(maxSameLandAirliftSize, std::max(1, static_cast<int>(pType->SizeLimit)));
				}
			}

			const V2RoleId role = GetCachedRoleId(pType);

			if (role == V2RoleId::HarvesterMCV && IsHarvesterUnit(pFoot))
				continue;

			const V2TaskLease* const pLease = pTaskState ? FindUnitLeaseConst(*pTaskState, pFoot->UniqueID) : nullptr;
			const bool isUnleased = !pLease || pLease->TaskId == V2TaskNone;
			const bool loadedAssaultTrans = IsLoadedAssaultTransportV2(pHouse, pFoot)
				&& (!pLease || pLease->Mode != V2LeaseMode::TransportOp)
				&& IsLoadedTransportReadyToLaunchV2(pHouse, pFoot);

			uint16_t roleBit = RoleBit(role);
			bool loadedTransEng = false;
			bool loadedTransSpy = false;
			bool loadedTransArmedSpec = false;

			if (loadedAssaultTrans)
			{
				InspectLoadedTransportPassengersV2(pFoot, loadedTransEng, loadedTransSpy, loadedTransArmedSpec);
				const bool hasEngOrSpy = loadedTransEng || loadedTransSpy;
				roleBit = hasEngOrSpy
					? RoleBit(V2RoleId::SpecOpsEngSpy)
					: (loadedTransArmedSpec
						? static_cast<uint16_t>(RoleBit(V2RoleId::SpecOpsEngSpy) | RoleBit(V2RoleId::RaiderFast))
						: RoleBit(V2RoleId::RaiderFast));
			}

			const bool isRoutinePreemptable = isUnleased
				|| (pLease->Mode != V2LeaseMode::TransportOp
					&& pLease->Mode != V2LeaseMode::EnterOrDeploy
					&& (pLease->Flags & V2LeaseFlag_InRepairDetour) == 0u
					&& pLease->Priority <= V2TaskPriority::RoutineTask);

			const bool canIdleOrZoneHold = isUnleased || IsRoutineDefendOrZoneHoldV2(pLease);
			bool preemptAirOk = false;

			if (isRoutinePreemptable)
			{
				preemptAirOk = true;

				if (pFoot->WhatAmI() == AbstractType::Aircraft && !loadedAssaultTrans)
				{
					auto const pAir = static_cast<const AircraftClass*>(pFoot);
					preemptAirOk = IsAircraftReadyForSortie(pAir);
				}

				if (preemptAirOk)
					strictPreemptableRoles |= roleBit;
			}

			bool idleAirOk = false;

			if (canIdleOrZoneHold)
			{
				idleAirOk = true;

				if (pFoot->WhatAmI() == AbstractType::Aircraft && !loadedAssaultTrans)
				{
					auto const pAir = static_cast<const AircraftClass*>(pFoot);
					idleAirOk = IsAircraftReadyForSortie(pAir);
				}
			}

			if (preemptAirOk || idleAirOk)
			{
				const bool isAirUnit = pFoot->WhatAmI() == AbstractType::Aircraft;
				const bool selfWaterUnit = isAirUnit || IsOrConvertsToSelfWaterCrosserV2(pType);
				const CellStruct footCoordsLocal = pFoot->GetMapCoords();
				const int footZoneLocal = selfWaterUnit
					? -1
					: MapClass::Instance.GetMovementZoneType(footCoordsLocal, MovementZone::Normal, pFoot->OnBridge);
				bool assaultEligibleType = (roleBit & GroundCombatRoles) != 0u;

				if (!assaultEligibleType && (roleBit & RoleBit(V2RoleId::SpecOpsEngSpy)) != 0u)
				{
					if (loadedAssaultTrans)
					{
						assaultEligibleType = loadedTransArmedSpec;
					}
					else if (auto const pInf = abstract_cast<const InfantryClass*>(pFoot))
					{
						assaultEligibleType = pInf->Type
							&& !pInf->Type->Engineer
							&& !(pInf->Type->Infiltrate && pInf->Type->Agent);
					}
					else
					{
						assaultEligibleType = true;
					}
				}

				bool scoutEligibleUnit = (roleBit & ScoutRoles) != 0u;

				if (scoutEligibleUnit && !loadedAssaultTrans)
				{
					if (auto const pInf = abstract_cast<const InfantryClass*>(pFoot))
					{
						if (pInf->Type && (pInf->Type->Engineer || (pInf->Type->Infiltrate && pInf->Type->Agent)))
							scoutEligibleUnit = false;
					}
				}

				if (!scoutEligibleUnit && (pType->Sensors || pType->SensorsSight > 0)
					&& !IsHarvesterUnit(pFoot) && !IsDeployerVehicle(pFoot))
				{
					scoutEligibleUnit = true;
				}

				if (loadedAssaultTrans)
					scoutEligibleUnit = false;

				const bool isFlyerUnit = isAirUnit || IsFlyerFootV2(pFoot);
				const int passSizeLocal = std::max(1, static_cast<int>(pType->Size));
				bool sameLandAirliftCand = isFlyerUnit;

				if (!sameLandAirliftCand && !loadedAssaultTrans && !IsDeployerVehicle(pFoot) && !pType->Naval
					&& role != V2RoleId::MBT && role != V2RoleId::ArtillerySiege && role != V2RoleId::HarvesterMCV)
				{
					const bool isInfLocal = pFoot->WhatAmI() == AbstractType::Infantry;
					const bool isLightVehLocal = pFoot->WhatAmI() == AbstractType::Unit
						&& passSizeLocal <= 3 && UnitValueEstimate(pType) <= 900;
					sameLandAirliftCand = (isInfLocal || isLightVehLocal)
						&& !(isInfLocal && static_cast<const InfantryClass*>(pFoot)->Type
							&& (static_cast<const InfantryClass*>(pFoot)->Type->Engineer
								|| (static_cast<const InfantryClass*>(pFoot)->Type->Infiltrate
									&& static_cast<const InfantryClass*>(pFoot)->Type->Agent)));
				}

				EligibleMaskFootV2 rec {};
				rec.Cell = footCoordsLocal;
				rec.Type = pType;
				rec.GroundZone = footZoneLocal;
				rec.RoleBit = roleBit;
				rec.IsIdleOrZoneHold = idleAirOk;
				rec.IsPreemptable = preemptAirOk;
				rec.IsReassignLease = !isUnleased;
				rec.IsSelfWaterOrAir = selfWaterUnit;
				rec.IsAssaultEligible = assaultEligibleType;
				rec.IsDeployer = isUnleased && IsDeployerVehicle(pFoot) && !IsWaterBuildingDeployerV2(pFoot);
				rec.IsSpecialistOrDeployer = IsSpecialistOrDeployerForCrossWaterV2(pFoot);
				rec.IsScoutEligible = scoutEligibleUnit;
				rec.IsSameLandAirlift = sameLandAirliftCand;
				rec.IsFlyerOrAir = isFlyerUnit;
				rec.PassSize = passSizeLocal;
				eligibleMaskFoots.push_back(rec);
			}

			if (idleAirOk)
			{
				reassignableRoles |= roleBit;

				if ((roleBit & NavalRoles) != 0u)
					eligibleNavalUnits.push_back(pFoot);

				if (isUnleased && IsDeployerVehicle(pFoot))
				{
					hasEligibleMcv = true;

					if (IsOrConvertsToSelfWaterCrosserV2(pType))
					{
						hasEligibleSelfWaterDeployer = true;
					}
					else if (!IsWaterBuildingDeployerV2(pFoot)
						&& std::find(eligibleGroundDeployerTypes.begin(), eligibleGroundDeployerTypes.end(), pType) == eligibleGroundDeployerTypes.end())
					{
						eligibleGroundDeployerTypes.push_back(pType);
					}

					if (IsWaterBuildingDeployerV2(pFoot))
						hasEligibleWaterBldDeployer = true;
				}

				if (homeCell != CellStruct::Empty
					&& homeGroundZone > 1
					&& pFoot->WhatAmI() != AbstractType::Aircraft
					&& !IsOrConvertsToSelfWaterCrosserV2(pType)
					&& ((roleBit & (GroundCombatRoles | RoleBit(V2RoleId::SpecOpsEngSpy))) != 0u
						|| (isUnleased && IsDeployerVehicle(pFoot) && !IsWaterBuildingDeployerV2(pFoot))))
				{
					const int footZone = MapClass::Instance.GetMovementZoneType(pFoot->GetMapCoords(), MovementZone::Normal, pFoot->OnBridge);

					if (footZone == homeGroundZone)
					{
						const int passSize = std::clamp(static_cast<int>(pType->Size), 1, 15);

						if (passSize > strandedMaxSize)
							strandedMaxSize = passSize;

						if (strandedMinSize == 0 || passSize < strandedMinSize)
							strandedMinSize = passSize;

						if (strandedTotalSize < 72)
							strandedTotalSize += passSize;
					}
				}

				if (loadedAssaultTrans)
				{
					if (loadedTransEng)
						hasEligibleEngineer = true;

					if (loadedTransSpy)
						hasEligibleSpy = true;

					if (loadedTransArmedSpec)
						hasEligibleArmedSpecOps = true;
				}
				else if (role == V2RoleId::SpecOpsEngSpy)
				{
					if (auto const pInf = abstract_cast<const InfantryClass*>(pFoot))
					{
						if (pInf->Type && pInf->Type->Engineer)
							hasEligibleEngineer = true;
						else if (pInf->Type && pInf->Type->Infiltrate && pInf->Type->Agent)
							hasEligibleSpy = true;
						else if (pInf->Type && pInf->Type->VehicleThief)
							hasEligibleHijacker = true;
						else
							hasEligibleArmedSpecOps = true;
					}
					else
					{
						hasEligibleArmedSpecOps = true;
					}
				}
			}

			if ((roleBit & RetreatRoles) != 0u
				&& IsUnitEligibleForRetreatV2(pFoot, pTaskState, pLease, graph, homeCell, now))
			{
				retreatEligibleRoles |= roleBit;
			}
		}

		outMasks.RoleHasEligibleUnitMask = reassignableRoles;
		outMasks.RoleHasPreemptableMask = strictPreemptableRoles;
		outMasks.RoleHasRetreatEligibleMask = retreatEligibleRoles;

		outMasks.HasReadySuperweapon = HasReadyNonAutoFireSW(pHouse);
		outMasks.HasAnyTransport = force.OwnTransportCapacity > 0
			|| force.Roles[static_cast<size_t>(V2RoleId::TransportCarryall)].TotalCount > 0;
		outMasks.HasOwnMcvOrDeployer = hasEligibleMcv;
		outMasks.HasArmedSpecOps = hasEligibleArmedSpecOps || hasEligibleHijacker;

		const uint8_t nCount = graph.NodeCount <= MAX_SPATIAL_NODES ? graph.NodeCount : MAX_SPATIAL_NODES;

		const uint16_t scoutEligibleRoles = outMasks.HasArmedSpecOps
			? outMasks.RoleHasEligibleUnitMask
			: static_cast<uint16_t>(outMasks.RoleHasEligibleUnitMask & ~RoleBit(V2RoleId::SpecOpsEngSpy));

		const bool hasGround = (outMasks.RoleHasEligibleUnitMask & GroundCombatRoles) != 0u;
		const bool hasHarass = (outMasks.RoleHasEligibleUnitMask & HarassRoles) != 0u;
		const bool hasRetreat = (outMasks.RoleHasRetreatEligibleMask & RetreatRoles) != 0u;
		const bool hasScout = (scoutEligibleRoles & ScoutRoles) != 0u;
		const bool hasAir = (outMasks.RoleHasEligibleUnitMask & AirRoles) != 0u;
		const bool hasNaval = (outMasks.RoleHasEligibleUnitMask & NavalRoles) != 0u;
		const bool hasSpecOps = (outMasks.RoleHasEligibleUnitMask & RoleBit(V2RoleId::SpecOpsEngSpy)) != 0u;

		uint32_t attackNodes = 0u;
		uint32_t probeAttackNodes = 0u;
		uint32_t harassNodes = 0u;
		uint32_t probeHarassNodes = 0u;
		uint32_t defendNodes = 0u;
		uint32_t urgentDefendNodes = 0u;
		uint32_t retreatNodes = 0u;
		uint32_t scoutNodes = 0u;
		uint32_t assaultNodes = 0u;
		uint32_t airNodes = 0u;
		uint32_t navalNodes = 0u;
		uint32_t probeNavalNodes = 0u;
		uint32_t specOpsNodes = 0u;
		uint32_t expandNodes = 0u;
		uint32_t swNodes = 0u;
		bool hasWaterCrossNode = false;
		int activeRetreatCount = 0;
		uint32_t activeRetreatNodeMask = 0u;
		int activeQuietDefendCount = 0;
		uint32_t activeDefendNodeMask = 0u;
		std::array<uint8_t, MAX_SPATIAL_NODES> activeDefendCountByNode {};
		std::array<size_t, MAX_SPATIAL_NODES> activeDefendMembersByNode {};
		int activeScoutCount = 0;
		uint32_t activeScoutNodeMask = 0u;
		int activeHarassCount = 0;
		uint32_t activeHarassNodeMask = 0u;
		int activeAmphibCount = 0;
		uint32_t activeAmphibNodeMask = 0u;
		int activeAirCount = 0;
		uint32_t activeAirNodeMask = 0u;
		int activeNavalCount = 0;
		uint32_t activeNavalNodeMask = 0u;
		int activeSpecOpsCount = 0;
		uint32_t activeSpecOpsNodeMask = 0u;
		int activeExpandCount = 0;
		int activeExpandWithUnitsCount = 0;
		uint32_t activeExpandUnitsNodeMask = 0u;
		std::array<uint8_t, MAX_SPATIAL_NODES> activeAttackCountByNode {};

		if (pTaskState)
		{
			for (auto const& t : pTaskState->ActiveTasks)
			{
				if (t.Primitive == V2PrimitiveId::ExpandOrFortifyZone)
				{
					++activeExpandCount;

					if (!t.MemberUids.empty())
					{
						++activeExpandWithUnitsCount;

						if (t.TargetNodeId < MAX_SPATIAL_NODES)
							activeExpandUnitsNodeMask |= (1u << t.TargetNodeId);
					}

					continue;
				}

				if (t.MemberUids.empty())
					continue;

				const uint32_t nBit = t.TargetNodeId < MAX_SPATIAL_NODES ? (1u << t.TargetNodeId) : 0u;

				switch (t.Primitive)
				{
				case V2PrimitiveId::AttackZone:
					if (t.TargetNodeId < MAX_SPATIAL_NODES)
						++activeAttackCountByNode[t.TargetNodeId];
					break;
				case V2PrimitiveId::RetreatAndRegroup:
					++activeRetreatCount;
					activeRetreatNodeMask |= nBit;
					break;
				case V2PrimitiveId::DefendOrInterceptZone:
					activeDefendNodeMask |= nBit;

					if (t.TargetNodeId < MAX_SPATIAL_NODES)
					{
						++activeDefendCountByNode[t.TargetNodeId];
						activeDefendMembersByNode[t.TargetNodeId] += t.MemberUids.size();
					}

					if (!NodeHasActiveThreatV2(graph, t.TargetNodeId))
						++activeQuietDefendCount;

					break;
				case V2PrimitiveId::ScoutZone:
					++activeScoutCount;
					activeScoutNodeMask |= nBit;
					break;
				case V2PrimitiveId::HarassEcoZone:
					++activeHarassCount;
					activeHarassNodeMask |= nBit;
					break;
				case V2PrimitiveId::AmphibiousOrAirborneAssaultZone:
					++activeAmphibCount;
					activeAmphibNodeMask |= nBit;
					break;
				case V2PrimitiveId::AirStrikeZone:
					++activeAirCount;
					activeAirNodeMask |= nBit;
					break;
				case V2PrimitiveId::NavalStrikeZone:
					++activeNavalCount;
					activeNavalNodeMask |= nBit;
					break;
				case V2PrimitiveId::SpecOpsZone:
					++activeSpecOpsCount;
					activeSpecOpsNodeMask |= nBit;
					break;
				default:
					break;
				}
			}
		}

		bool anyKnownEnemyBuilding = false;
		bool anyKnownEnemyOnHomeLand = false;

		for (uint8_t n = 0u; n < nCount; ++n)
		{
			if (graph.NodeStats[n].EnemyBuildingCost > 0)
			{
				anyKnownEnemyBuilding = true;

				if ((graph.EdgeMatrix[0][n] & (EdgeBit::SameGroundZone | EdgeBit::IntactBridge)) != 0u)
					anyKnownEnemyOnHomeLand = true;
			}
		}

		const bool hasUndefeatedHostile = HasUndefeatedHostileV2(pHouse);
		const bool remnantHuntMode = IsRemnantHuntActiveV2(pHouse, graph);
		const bool homeClearedEnemyRemains = hasUndefeatedHostile && !anyKnownEnemyOnHomeLand
			&& pHouse->Buildings.Count >= 3
			&& (remnantHuntMode
				|| (anyKnownEnemyBuilding
					&& (pHouse->TotalKilledBuildings >= 3 || Unsorted::CurrentFrame >= 5400)));
		const int maxSimultaneousScouts = remnantHuntMode
			? 8
			: (anyKnownEnemyBuilding ? (homeClearedEnemyRemains ? 4 : 2) : 4);
		const int maxSimultaneousAmphib = homeClearedEnemyRemains ? 3 : 2;
		const int maxSimultaneousAir = homeClearedEnemyRemains ? 3 : 2;
		const int maxSimultaneousNaval = remnantHuntMode ? 4 : (homeClearedEnemyRemains ? 3 : 2);
		BuildingClass* const pNomadMaskCy = !hasEligibleMcv
			? FindPackableNomadConYardV2(const_cast<HouseClass*>(pHouse), pTaskState, graph, CellStruct::Empty, -1, false)
			: nullptr;
		const bool hasNomadPackableCy = pNomadMaskCy != nullptr;
		const bool hasNomadSelfWaterCy = pNomadMaskCy != nullptr
			&& IsSelfWaterCrosser(pNomadMaskCy->Type->UndeploysInto);

		if (pNomadMaskCy && !hasNomadSelfWaterCy && pNomadMaskCy->Type && pNomadMaskCy->Type->UndeploysInto)
		{
			auto const pNomadMcvType = pNomadMaskCy->Type->UndeploysInto;

			if (std::find(eligibleGroundDeployerTypes.begin(), eligibleGroundDeployerTypes.end(), pNomadMcvType) == eligibleGroundDeployerTypes.end())
				eligibleGroundDeployerTypes.push_back(pNomadMcvType);
		}

		const bool macroSaturated = ((pHouse->ConYards.Count >= 4 && pHouse->NumWarFactories >= 6)
				|| pHouse->Buildings.Count >= 55)
			&& anyKnownEnemyBuilding;
		const int maxSimultaneousExpands = macroSaturated
			? 1
			: ((hasEligibleMcv || hasNomadPackableCy) ? 3 : 2);
		const bool baseCanDeployerCrossWater = hasEligibleSelfWaterDeployer || hasNomadSelfWaterCy;

		uint32_t hostileImmuneCapturableNodeMask = 0u;
		uint32_t hostileDamageableBldNodeMask = 0u;

		for (auto const pBld : BuildingClass::Array)
		{
			if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type
				|| pBld->Type->InvisibleInGame
				|| !IsHostileHouse(pHouse, pBld->Owner) || !IsEnemyBuildingKnownToV2(pHouse, pBld))
			{
				continue;
			}

			const bool isImmuneCap = pBld->Type->Immune && pBld->Type->Capturable && !pBld->Type->Insignificant;
			const bool isDamageableBld = !pBld->Type->Immune && !pBld->Type->Insignificant
				&& !pBld->Type->Wall && !pBld->Type->FirestormWall && !pBld->Type->Gate
				&& !pBld->Type->LaserFence && !pBld->Type->LaserFencePost;

			if (!isImmuneCap && !isDamageableBld)
				continue;

			const CellStruct bc = pBld->GetMapCoords();

			for (uint8_t ni = 1u; ni < nCount; ++ni)
			{
				const CellStruct nc { graph.NodeMeta[ni].CellX, graph.NodeMeta[ni].CellY };

				if (ManhattanDist(bc, nc) <= 18)
				{
					if (isImmuneCap)
						hostileImmuneCapturableNodeMask |= (1u << ni);

					if (isDamageableBld)
						hostileDamageableBldNodeMask |= (1u << ni);
				}
			}
		}

		// Mark coastal/home nodes within air-strike reach of known enemy surface naval siege/spawner ships
		uint32_t enemySurfaceSiegeAirNodeMask = 0u;

		if (hasAir)
		{
			for (auto const pUnit : UnitClass::Array)
			{
				if (!pUnit || !pUnit->IsAlive || pUnit->InLimbo || !pUnit->Type
					|| !pUnit->Owner || !IsHostileHouse(pHouse, pUnit->Owner))
				{
					continue;
				}

				if (!IsSurfaceNavalSiegeShipV2(pUnit->Type) || IsHostileTechnoHiddenV2(pHouse, pUnit))
					continue;

				const CellStruct uc = pUnit->GetMapCoords();

				if (!IsCellKnownToV2(pHouse, uc))
					continue;

				uint8_t bestNode = V2InvalidNode;
				int bestDist = 29;

				for (uint8_t ni = 0u; ni < nCount; ++ni)
				{
					const CellStruct nc { graph.NodeMeta[ni].CellX, graph.NodeMeta[ni].CellY };
					const int d = ManhattanDist(uc, nc);

					if (d < bestDist)
					{
						bestDist = d;
						bestNode = ni;
					}
				}

				if (bestNode < nCount)
					enemySurfaceSiegeAirNodeMask |= (1u << bestNode);
			}
		}

		uint32_t anyKnownEnemyNodeMask = 0u;
		uint32_t reachableNonHomeAttackNodes = 0u;
		uint32_t reachableNonHomeScoutNodes = 0u;
		CellStruct firstCrossWaterGoalCell = CellStruct::Empty;
		bool firstCrossWaterHasEnemy = false;

		const bool crossWaterSmallSquadThrottled =
			NeuralAIv1Muscles::CountActiveCommanderTransportOpsForV2(pHouse) >= 2
			|| HasSpareMcvWaitingOnHomeZoneV2(pHouse);
		const int minCarriableCrossCombat = crossWaterSmallSquadThrottled ? 3 : 1;

		for (uint8_t n = 0u; n < nCount; ++n)
		{
			const uint32_t bit = 1u << n;
			auto const& meta = graph.NodeMeta[n];
			auto const& stats = graph.NodeStats[n];
			const CellStruct nodeCell { meta.CellX, meta.CellY };
			const uint16_t edgeFromHome = graph.EdgeMatrix[0][n];
			const bool hasEnemy = stats.EnemyBuildingCost > 0 || stats.EnemyGroundArmyVal > 0
				|| stats.EnemyNavalVal > 0 || stats.EnemyAirVal > 0
				|| (meta.AnchorFlags & AnchorEnemyBase) != 0u
				|| (hostileImmuneCapturableNodeMask & bit) != 0u;

			if (n > 0u && hasEnemy)
				anyKnownEnemyNodeMask |= bit;

			const bool groundReach = (edgeFromHome & (EdgeBit::SameGroundZone | EdgeBit::IntactBridge)) != 0u;
			const bool waterCross = (edgeFromHome & (EdgeBit::UsefulWaterCrossing | EdgeBit::BrokenBridge)) != 0u;
			const bool isCrossWaterIslandNode = n > 0u && !groundReach && meta.GroundZone > 1;
			const bool isWaterOnlyEnemyNode = n > 0u && hasEnemy && !groundReach && meta.GroundZone <= 1;

			if (n > 0u && (waterCross || isCrossWaterIslandNode))
				hasWaterCrossNode = true;

			struct ZoneCarryCacheEntry
			{
				const TechnoTypeClass* Type { nullptr };
				int OriginZone { -1 };
				int OriginAmphibZone { -1 };
				bool CanCarry { false };
			};

			CellStruct carryNodeCell = nodeCell;

			if (isCrossWaterIslandNode && carryNodeCell != CellStruct::Empty
				&& MapClass::Instance.GetMovementZoneType(carryNodeCell, MovementZone::Normal, false) <= 1)
			{
				CellStruct resolvedNode = carryNodeCell;

				if (ResolveGroundZoneNearV2(carryNodeCell, resolvedNode) > 1)
					carryNodeCell = resolvedNode;
			}

			std::vector<ZoneCarryCacheEntry> nodeCarryCache;
			auto canCarryTypeFromOriginToNode = [&](const TechnoTypeClass* pQueryType, CellStruct originCell, int originZone) -> bool
			{
				if (!pQueryType || carryNodeCell == CellStruct::Empty || originCell == CellStruct::Empty)
					return false;

				const int originAmphibZone = MapClass::Instance.GetMovementZoneType(originCell, MovementZone::Amphibious, false);

				for (auto const& kv : nodeCarryCache)
				{
					if (kv.Type == pQueryType && kv.OriginZone == originZone
						&& kv.OriginAmphibZone == originAmphibZone)
					{
						return kv.CanCarry;
					}
				}

				const bool ok = NeuralAIv1Muscles::CanHouseCarryNow(
					const_cast<HouseClass*>(pHouse), pQueryType, originCell, carryNodeCell);
				nodeCarryCache.push_back(ZoneCarryCacheEntry { pQueryType, originZone, originAmphibZone, ok });
				return ok;
			};

			auto canCarryTypeNowToNode = [&](const TechnoTypeClass* pQueryType) -> bool
			{
				if (!isCrossWaterIslandNode)
					return false;

				return canCarryTypeFromOriginToNode(pQueryType, homeCell, homeGroundZone);
			};

			auto anyTypeCanCarryNowToNode = [&](const std::vector<const TechnoTypeClass*>& types) -> bool
			{
				if (!isCrossWaterIslandNode || homeCell == CellStruct::Empty)
					return false;

				for (auto const pQueryType : types)
				{
					if (canCarryTypeNowToNode(pQueryType))
						return true;
				}

				return false;
			};

			const bool exploredEmptyOrOwn = !hasEnemy && stats.EnemyEcoVal == 0
				&& (stats.OwnBuildingCost > 0 || stats.VisionStateQ10 >= 1024);

			bool canDeployerCrossWater = baseCanDeployerCrossWater;

			if (!canDeployerCrossWater && isCrossWaterIslandNode)
				canDeployerCrossWater = anyTypeCanCarryNowToNode(eligibleGroundDeployerTypes);

			int directAttackReach = 0;
			int exemptAttackReach = 0;
			std::array<int, NUM_FORCE_ROLES> carriableAttackByRole {};
			int directHarassReach = 0;
			int carriableHarassCount = 0;
			int directAssaultReach = 0;
			int exemptAssaultReach = 0;
			std::array<int, NUM_FORCE_ROLES> carriableAssaultByRole {};
			int directSpecOpsReach = 0;
			int exemptSpecOpsReach = 0;
			int carriableSpecOpsCount = 0;
			int directScoutReach = 0;
			int carriableScoutCount = 0;
			int directDeployerUnitReach = 0;
			int carriableDeployerUnitCount = 0;
			bool hasSameLandAirliftReach = false;

			auto addRoleBitsCount = [](std::array<int, NUM_FORCE_ROLES>& counts, uint16_t mask) noexcept
			{
				for (uint8_t r = 0u; r < NUM_FORCE_ROLES; ++r)
				{
					if ((mask & static_cast<uint16_t>(1u << r)) != 0u)
						++counts[r];
				}
			};

			auto anyRoleAtLeast = [](const std::array<int, NUM_FORCE_ROLES>& counts, int minVal) noexcept -> bool
			{
				for (uint8_t r = 0u; r < NUM_FORCE_ROLES; ++r)
				{
					if (counts[r] >= minVal)
						return true;
				}

				return false;
			};

			const uint16_t attackRoleFilter = outMasks.HasArmedSpecOps
				? static_cast<uint16_t>(AssaultRoles | RoleBit(V2RoleId::AirStrike))
				: static_cast<uint16_t>(GroundCombatRoles | RoleBit(V2RoleId::AirStrike));

			if (isCrossWaterIslandNode)
			{
				for (auto const& u : eligibleMaskFoots)
				{
					if (!u.IsIdleOrZoneHold)
						continue;

					const bool directHere = u.IsSelfWaterOrAir || (u.GroundZone > 1 && u.GroundZone == meta.GroundZone);
					bool carryOk = false;

					if (!directHere && u.GroundZone > 1)
						carryOk = canCarryTypeFromOriginToNode(u.Type, u.Cell, u.GroundZone);

					const uint16_t attackMatchBits = static_cast<uint16_t>(u.RoleBit & attackRoleFilter);

					if (attackMatchBits != 0u && (u.IsAssaultEligible || (u.RoleBit & RoleBit(V2RoleId::AirStrike)) != 0u))
					{
						if (directHere)
							++directAttackReach;
						else if (carryOk)
						{
							if (u.IsSpecialistOrDeployer)
								++exemptAttackReach;
							else
								addRoleBitsCount(carriableAttackByRole, attackMatchBits);
						}
					}

					if ((u.RoleBit & HarassRoles) != 0u)
					{
						if (directHere)
							++directHarassReach;
						else if (carryOk)
							++carriableHarassCount;
					}

					if (u.IsAssaultEligible)
					{
						const uint16_t assaultMatchBits = static_cast<uint16_t>(u.RoleBit & AssaultRoles);

						if (directHere)
							++directAssaultReach;
						else if (carryOk)
						{
							if (u.IsSpecialistOrDeployer)
								++exemptAssaultReach;
							else
								addRoleBitsCount(carriableAssaultByRole, assaultMatchBits);
						}
					}

					if ((u.RoleBit & RoleBit(V2RoleId::SpecOpsEngSpy)) != 0u)
					{
						if (directHere)
							++directSpecOpsReach;
						else if (carryOk)
						{
							if (u.IsSpecialistOrDeployer)
								++exemptSpecOpsReach;
							else
								++carriableSpecOpsCount;
						}
					}

					if (u.IsScoutEligible && (u.RoleBit & ScoutRoles) != 0u)
					{
						if (directHere)
							++directScoutReach;
						else if (carryOk)
							++carriableScoutCount;
					}

					if (u.IsDeployer)
					{
						if (directHere)
							++directDeployerUnitReach;
						else if (carryOk)
							++carriableDeployerUnitCount;
					}
				}
			}
			else if (isWaterOnlyEnemyNode)
			{
				for (auto const& u : eligibleMaskFoots)
				{
					if (!u.IsIdleOrZoneHold || !u.IsSelfWaterOrAir)
						continue;

					const uint16_t attackMatchBits = static_cast<uint16_t>(u.RoleBit & attackRoleFilter);

					if (attackMatchBits != 0u && (u.IsAssaultEligible || (u.RoleBit & RoleBit(V2RoleId::AirStrike)) != 0u))
						++directAttackReach;
				}
			}
			else if (groundReach && backdoorAirCapable && hasEnemy && (meta.AnchorFlags & AnchorEnemyBase) != 0u)
			{
				for (auto const& u : eligibleMaskFoots)
				{
					if (!u.IsIdleOrZoneHold || !u.IsSameLandAirlift)
						continue;

					if (u.IsFlyerOrAir)
					{
						hasSameLandAirliftReach = true;
						break;
					}

					if (u.PassSize <= maxSameLandAirliftSize
						&& canCarryTypeFromOriginToNode(u.Type, u.Cell, u.GroundZone))
					{
						hasSameLandAirliftReach = true;
						break;
					}
				}
			}

			const bool canAttackReach = groundReach
				|| (isWaterOnlyEnemyNode && directAttackReach > 0)
				|| (isCrossWaterIslandNode
					&& (directAttackReach > 0
						|| exemptAttackReach > 0
						|| anyRoleAtLeast(carriableAttackByRole, minCarriableCrossCombat)));
			const bool canHarassReach = groundReach
				|| (isCrossWaterIslandNode
					&& (directHarassReach > 0 || (!crossWaterSmallSquadThrottled && carriableHarassCount >= 1)));
			const bool canSpecOpsReach = groundReach
				|| (isCrossWaterIslandNode
					&& (directSpecOpsReach > 0
						|| exemptSpecOpsReach > 0
						|| carriableSpecOpsCount >= minCarriableCrossCombat));
			const bool canScoutReach = groundReach
				|| (isCrossWaterIslandNode
					&& (directScoutReach > 0 || (!crossWaterSmallSquadThrottled && carriableScoutCount >= 1)));

			const bool immuneOnlyClearNode = (hostileImmuneCapturableNodeMask & bit) != 0u
				&& (hostileDamageableBldNodeMask & bit) == 0u
				&& stats.EnemyGroundArmyVal == 0 && stats.EnemyAirVal == 0 && stats.EnemyNavalVal == 0;

			if (n > 0u && canAttackReach && !immuneOnlyClearNode)
			{
				const bool immuneCapOnlyQuiet = NodeHasHostileCapturableTechOnlyV2(pHouse, graph, n, nodeCell)
					&& stats.EnemyGroundArmyVal == 0 && stats.EnemyAirVal == 0 && stats.EnemyNavalVal == 0;

				if (!immuneCapOnlyQuiet || activeAttackCountByNode[n] == 0u)
				{
					reachableNonHomeAttackNodes |= bit;

					if (hasEnemy)
						attackNodes |= bit;
					else if (remnantHuntMode && (stats.VisionStateQ10 < 1024 || stats.IntelStalenessQ10 >= 128
						|| (meta.AnchorFlags & AnchorUnscoutedSt) != 0u))
						attackNodes |= bit;
					else if (!exploredEmptyOrOwn && (meta.AnchorFlags & (AnchorFrontline | AnchorBridge | AnchorOreField)) != 0u)
						probeAttackNodes |= bit;
				}
			}

			if (n > 0u && canHarassReach && !immuneOnlyClearNode && activeHarassCount < 2 && (activeHarassNodeMask & bit) == 0u)
			{
				if (stats.EnemyEcoVal > 0 || stats.EnemyBuildingCost > 0 || (meta.AnchorFlags & AnchorEnemyBase) != 0u)
					harassNodes |= bit;
				else if (!exploredEmptyOrOwn && (meta.AnchorFlags & (AnchorOreField | AnchorTechBuilding)) != 0u)
					probeHarassNodes |= bit;
			}

			const bool isOwnNode = n == 0u || stats.OwnBuildingCost > 0 || stats.OwnConYardOrMcvCount > 0;
			const bool isUrgentThreat = IsUrgentOwnThreatNodeV2(graph, n);
			const bool defendHasThreat = IsDefendNodeThreatenedV2(pHouse, graph, n, nodeCell);
			const size_t existingDefendMembers = activeDefendMembersByNode[n];

			auto hasRecruitableDefendUnitForNode = [&](bool urgentMode) -> bool
			{
				const size_t defendCap = GetDefendNodeCapV2(pHouse, graph, n, nodeCell, urgentMode);
				const size_t defendRoom = existingDefendMembers < defendCap ? (defendCap - existingDefendMembers) : 0u;

				if (defendRoom == 0u)
					return false;

				std::array<int, NUM_FORCE_ROLES> carriableDefendersByRole {};

				for (auto const& u : eligibleMaskFoots)
				{
					const uint16_t defMatchBits = static_cast<uint16_t>(u.RoleBit & DefendRoles);

					if (defMatchBits == 0u)
						continue;

					if (urgentMode ? !u.IsPreemptable : !u.IsIdleOrZoneHold)
						continue;

					const int dist = ManhattanDist(u.Cell, nodeCell);

					if (!CanFootMeetDefendDistanceV2(defendHasThreat, urgentMode, n, u.IsReassignLease, dist))
						continue;

					if (!isCrossWaterIslandNode || u.IsSelfWaterOrAir
						|| (u.GroundZone > 1 && u.GroundZone == meta.GroundZone))
					{
						return true;
					}

					if (defendRoom >= static_cast<size_t>(minCarriableCrossCombat)
						&& u.GroundZone > 1 && canCarryTypeFromOriginToNode(u.Type, u.Cell, u.GroundZone))
					{
						addRoleBitsCount(carriableDefendersByRole, defMatchBits);

						if (anyRoleAtLeast(carriableDefendersByRole, minCarriableCrossCombat))
							return true;
					}
				}

				return false;
			};

			if (isUrgentThreat && activeDefendCountByNode[n] < 2u && hasRecruitableDefendUnitForNode(true))
				urgentDefendNodes |= bit;

			if (defendHasThreat
				&& activeDefendCountByNode[n] < 2u
				&& (isOwnNode || isUrgentThreat || (meta.AnchorFlags & AnchorEnemyBase) == 0u)
				&& hasRecruitableDefendUnitForNode(isUrgentThreat))
			{
				defendNodes |= bit;
			}
			else if (!defendHasThreat
				&& activeQuietDefendCount < 2
				&& (activeDefendNodeMask & bit) == 0u
				&& (isOwnNode || ((meta.AnchorFlags & (AnchorFrontline | AnchorBridge)) != 0u))
				&& hasRecruitableDefendUnitForNode(false))
			{
				defendNodes |= bit;
			}

			if (activeRetreatCount < 2 && (activeRetreatNodeMask & bit) == 0u
				&& (stats.OwnBuildingCost > 0 || stats.OwnConYardOrMcvCount > 0 || n == 0u))
			{
				retreatNodes |= bit;
			}

			if (n > 0u && canScoutReach)
			{
				reachableNonHomeScoutNodes |= bit;

				if (activeScoutCount < maxSimultaneousScouts && (activeScoutNodeMask & bit) == 0u
					&& (stats.IntelStalenessQ10 >= (remnantHuntMode ? 128 : 256) || stats.VisionStateQ10 < 1024
						|| (meta.AnchorFlags & AnchorUnscoutedSt) != 0u))
				{
					scoutNodes |= bit;
				}
			}

			const bool isUnownedIslandLand = (n > 0u && meta.GroundZone > 1 && !groundReach
				&& stats.OwnBuildingCost == 0 && stats.OwnConYardOrMcvCount == 0);

			if (isCrossWaterIslandNode && (hasEnemy || isUnownedIslandLand || !exploredEmptyOrOwn))
			{
				if (firstCrossWaterGoalCell == CellStruct::Empty || (hasEnemy && !firstCrossWaterHasEnemy))
				{
					firstCrossWaterGoalCell = nodeCell;
					firstCrossWaterHasEnemy = hasEnemy;
				}
			}

			const bool enemyOccupiedForMcv = stats.EnemyBuildingCost > 0 || stats.EnemyGroundArmyVal > 500
				|| (meta.AnchorFlags & AnchorEnemyBase) != 0u;
			const bool hasNeutralTech = stats.NeutralTechScore > 0 || (meta.AnchorFlags & AnchorTechBuilding) != 0u;
			const bool deferBareIslandForHomeOre = pHouse->ConYards.Count < 2
				&& !outMasks.HasAnyTransport
				&& !hasEligibleSelfWaterDeployer
				&& !hasNomadSelfWaterCy
				&& (graph.Intel.FreeOreHomeCount > 0
					|| (Unsorted::CurrentFrame < 2700 && graph.Intel.ExploredPctQ10 < 512));
			const bool allowMcvInAssault = outMasks.HasAnyTransport
				|| graph.Intel.FreeOreHomeCount <= 0
				|| pHouse->ConYards.Count >= 2;
			const bool canDeployerReachAssault = allowMcvInAssault
				&& !enemyOccupiedForMcv
				&& !deferBareIslandForHomeOre
				&& (directDeployerUnitReach > 0 || carriableDeployerUnitCount >= 1);
			const bool islandColonizeOrTech = isUnownedIslandLand
				&& (canDeployerReachAssault || (hasNeutralTech && canSpecOpsReach));
			const bool crossWaterAssaultLegal = isCrossWaterIslandNode
				&& (directAssaultReach > 0
					|| exemptAssaultReach > 0
					|| anyRoleAtLeast(carriableAssaultByRole, minCarriableCrossCombat)
					|| canDeployerReachAssault);
			const bool sameLandAirBackdoorLegal = groundReach
				&& backdoorAirCapable
				&& hasEnemy
				&& (meta.AnchorFlags & AnchorEnemyBase) != 0u
				&& hasSameLandAirliftReach;

			if (n > 0u && !immuneOnlyClearNode && activeAmphibCount < maxSimultaneousAmphib && (activeAmphibNodeMask & bit) == 0u
				&& meta.GroundZone > 1 && (!exploredEmptyOrOwn || islandColonizeOrTech)
				&& (crossWaterAssaultLegal || sameLandAirBackdoorLegal))
			{
				assaultNodes |= bit;
			}

			if (!immuneOnlyClearNode && activeAirCount < maxSimultaneousAir && (activeAirNodeMask & bit) == 0u
				&& (hasEnemy || stats.OwnUnderAttackUrgency > 0 || (enemySurfaceSiegeAirNodeMask & bit) != 0u))
			{
				airNodes |= bit;
			}

			if (activeNavalCount < maxSimultaneousNaval && (activeNavalNodeMask & bit) == 0u
				&& (meta.WaterZone > 0 || (meta.AnchorFlags & AnchorNavalOrIsland) != 0u
					|| stats.EnemyNavalVal > 0 || (n > 0u && hasEnemy)))
			{
				const bool navalThreatAtHome = (n == 0u) && (stats.EnemyNavalVal > 0 || stats.OwnUnderAttackUrgency > 0);
				const bool navalHasTargetOrFog = (n > 0u) && (hasEnemy || !exploredEmptyOrOwn);

				if (navalThreatAtHome || navalHasTargetOrFog || n > 0u)
				{
					bool anyShipReaches = false;

					for (auto const pShip : eligibleNavalUnits)
					{
						if (!NeuralAIv1Muscles::IsOutOfNavalReach(pShip, nodeCell, INT32_MAX))
						{
							anyShipReaches = true;
							break;
						}
					}

					if (anyShipReaches)
					{
						if (navalThreatAtHome || navalHasTargetOrFog)
							navalNodes |= bit;
						else
							probeNavalNodes |= bit;
					}
				}
			}

			const int maxSimultaneousSpecOps =
				(graph.Intel.NeutralTechHomeCount + graph.Intel.NeutralTechIslandCount >= 4
					|| hostileImmuneCapturableNodeMask != 0u)
				? 6
				: 4;

			if (n > 0u && activeSpecOpsCount < maxSimultaneousSpecOps && (activeSpecOpsNodeMask & bit) == 0u
				&& canSpecOpsReach)
			{
				const bool hasTechTarget = stats.NeutralTechScore > 0
					|| (meta.AnchorFlags & AnchorTechBuilding) != 0u;
				const bool hasBrokenBridge = (edgeFromHome & EdgeBit::BrokenBridge) != 0u;
				const bool hasHostileImmuneCap = (hostileImmuneCapturableNodeMask & bit) != 0u;
				const bool hasEnemyBld = stats.EnemyBuildingCost > 0
					|| (meta.AnchorFlags & AnchorEnemyBase) != 0u
					|| hasHostileImmuneCap;
				const bool unguardedEnemyBld = hasEnemyBld
					&& stats.EnemyGroundDefVal == 0 && stats.EnemyGroundArmyVal <= 300;
				const bool specMatch = (hasEligibleEngineer && (hasTechTarget || hasBrokenBridge || unguardedEnemyBld || hasHostileImmuneCap))
					|| (hasEligibleSpy && hasEnemyBld)
					|| (hasEligibleHijacker && stats.EnemyGroundArmyVal > 0)
					|| (hasEligibleArmedSpecOps && (hasEnemyBld || stats.EnemyGroundArmyVal > 0))
					|| (!hasEligibleEngineer && !hasEligibleSpy && !hasEligibleHijacker && !hasEligibleArmedSpecOps
						&& (hasTechTarget || hasEnemyBld || stats.EnemyGroundArmyVal > 0));

				if (specMatch)
					specOpsNodes |= bit;
			}

			const bool allyBuildOffNode = NodeHasAllyBuildHubV2(pHouse, graph, n);
			const int maxUnitExpands = macroSaturated
				? 1
				: ((hasEligibleWaterBldDeployer || hasEligibleMcv) ? 3 : 2);
			const bool mcvExpandSlotOpen = (hasEligibleMcv || hasNomadPackableCy)
				&& activeExpandWithUnitsCount < maxUnitExpands
				&& (!macroSaturated || activeExpandCount < maxSimultaneousExpands);
			const bool expandSlotOpen = activeExpandCount < maxSimultaneousExpands || mcvExpandSlotOpen;
			const bool waterDeployNode = hasEligibleWaterBldDeployer && meta.WaterZone > 0
				&& !enemyOccupiedForMcv;
			const bool allowOffHomeMcvExpand = canDeployerCrossWater && !enemyOccupiedForMcv && !deferBareIslandForHomeOre;
			const bool validExpandTarget = (!macroSaturated || stats.OwnBuildingCost == 0)
				&& (stats.OwnBuildingCost > 0
					|| allyBuildOffNode
					|| waterDeployNode
					|| ((meta.AnchorFlags & (AnchorOreField | AnchorNavalOrIsland | AnchorFrontline | AnchorTechBuilding)) != 0u
						&& (groundReach || stats.OwnBuildingCost > 0 || allowOffHomeMcvExpand))
					|| (isUnownedIslandLand && allowOffHomeMcvExpand));

			if (expandSlotOpen && validExpandTarget)
			{
				const bool canReachExpand = groundReach || stats.OwnBuildingCost > 0
					|| allyBuildOffNode
					|| waterDeployNode
					|| allowOffHomeMcvExpand;

				if (canReachExpand)
				{
					V2BuildDirectiveKind existingDirKind = V2BuildDirectiveKind::None;
					const bool alreadyHasDir = HasActiveBuildDirectiveForNode(pHouse, n, existingDirKind);
					const bool alreadyExpandingWithUnits = (activeExpandUnitsNodeMask & bit) != 0u;

					if (((activeExpandCount < maxSimultaneousExpands) && !alreadyHasDir && !alreadyExpandingWithUnits)
						|| (mcvExpandSlotOpen && !alreadyExpandingWithUnits))
					{
						expandNodes |= bit;
					}
				}
			}

			if (hasEnemy || stats.OwnBuildingCost > 0 || stats.IntelStalenessQ10 >= 512)
				swNodes |= bit;

			(void)groundReach;
		}

		// Proactively signal cross-water transport demand whenever enemy or uncolonized islands exist across water
		// while ground forces on homeGroundZone lack transport capacity, unlocking Naval Yard / Hovercraft / Carryall production immediately.
		if (hasWaterCrossNode
			&& homeCell != CellStruct::Empty
			&& firstCrossWaterGoalCell != CellStruct::Empty
			&& strandedMaxSize > 0
			&& (!hasAmphibOrAirTransport || (strandedTotalSize >= 6 && force.OwnTransportCapacity < strandedTotalSize)))
		{
			if (strandedMinSize > 0 && strandedMinSize < strandedMaxSize)
			{
				NeuralAIv1Muscles::NoteCommanderCrossingNeed(const_cast<HouseClass*>(pHouse),
					homeCell, firstCrossWaterGoalCell, strandedMinSize);
			}

			NeuralAIv1Muscles::NoteCommanderWaterDemandForV2(const_cast<HouseClass*>(pHouse),
				homeCell, firstCrossWaterGoalCell, strandedMaxSize, std::min(36, strandedTotalSize));
		}

		// Never fall back AttackZone to explored-empty land nodes while a known enemy already exists
		// elsewhere on the map (e.g. a coastal/open-water Shipyard); doing so piles the whole army onto
		// an empty bridge/chokepoint and steals flyers away from AirStrike.
		if (attackNodes == 0u)
		{
			attackNodes = probeAttackNodes != 0u
				? probeAttackNodes
				: (anyKnownEnemyNodeMask == 0u ? reachableNonHomeAttackNodes : 0u);
		}

		if (harassNodes == 0u)
			harassNodes = probeHarassNodes;

		if (scoutNodes == 0u && activeScoutCount < maxSimultaneousScouts)
			scoutNodes = reachableNonHomeScoutNodes & ~activeScoutNodeMask;

		if (navalNodes == 0u)
			navalNodes = probeNavalNodes;

		if (hasGround && attackNodes != 0u)
		{
			outMasks.LegalPrimitiveMask |= static_cast<uint16_t>(1u << static_cast<uint8_t>(V2PrimitiveId::AttackZone));
			outMasks.LegalNodeMaskByPrim[static_cast<size_t>(V2PrimitiveId::AttackZone)] = attackNodes;
		}

		if (hasHarass && harassNodes != 0u)
		{
			outMasks.LegalPrimitiveMask |= static_cast<uint16_t>(1u << static_cast<uint8_t>(V2PrimitiveId::HarassEcoZone));
			outMasks.LegalNodeMaskByPrim[static_cast<size_t>(V2PrimitiveId::HarassEcoZone)] = harassNodes;
		}

		const uint32_t legalDefendNodes = defendNodes | urgentDefendNodes;

		if (legalDefendNodes != 0u)
		{
			outMasks.LegalPrimitiveMask |= static_cast<uint16_t>(1u << static_cast<uint8_t>(V2PrimitiveId::DefendOrInterceptZone));
			outMasks.LegalNodeMaskByPrim[static_cast<size_t>(V2PrimitiveId::DefendOrInterceptZone)] = legalDefendNodes;
		}

		if (hasRetreat && retreatNodes != 0u)
		{
			outMasks.LegalPrimitiveMask |= static_cast<uint16_t>(1u << static_cast<uint8_t>(V2PrimitiveId::RetreatAndRegroup));
			outMasks.LegalNodeMaskByPrim[static_cast<size_t>(V2PrimitiveId::RetreatAndRegroup)] = retreatNodes;
		}

		if (hasScout && scoutNodes != 0u)
		{
			outMasks.LegalPrimitiveMask |= static_cast<uint16_t>(1u << static_cast<uint8_t>(V2PrimitiveId::ScoutZone));
			outMasks.LegalNodeMaskByPrim[static_cast<size_t>(V2PrimitiveId::ScoutZone)] = scoutNodes;
		}

		const bool deferMcvAssaultForHomeOre = pHouse->ConYards.Count < 2
			&& !outMasks.HasAnyTransport
			&& !hasEligibleSelfWaterDeployer
			&& !hasNomadSelfWaterCy
			&& (graph.Intel.FreeOreHomeCount > 0
				|| (Unsorted::CurrentFrame < 2700 && graph.Intel.ExploredPctQ10 < 512));
		const uint16_t amphibEligibleMask = deferMcvAssaultForHomeOre
			? AssaultRoles
			: static_cast<uint16_t>(AssaultRoles | RoleBit(V2RoleId::HarvesterMCV));

		if ((scoutEligibleRoles & amphibEligibleMask) != 0u
			&& assaultNodes != 0u)
		{
			outMasks.LegalPrimitiveMask |= static_cast<uint16_t>(1u << static_cast<uint8_t>(V2PrimitiveId::AmphibiousOrAirborneAssaultZone));
			outMasks.LegalNodeMaskByPrim[static_cast<size_t>(V2PrimitiveId::AmphibiousOrAirborneAssaultZone)] = assaultNodes;
		}

		if (hasAir && airNodes != 0u)
		{
			outMasks.LegalPrimitiveMask |= static_cast<uint16_t>(1u << static_cast<uint8_t>(V2PrimitiveId::AirStrikeZone));
			outMasks.LegalNodeMaskByPrim[static_cast<size_t>(V2PrimitiveId::AirStrikeZone)] = airNodes;
		}

		if (hasNaval && navalNodes != 0u)
		{
			outMasks.LegalPrimitiveMask |= static_cast<uint16_t>(1u << static_cast<uint8_t>(V2PrimitiveId::NavalStrikeZone));
			outMasks.LegalNodeMaskByPrim[static_cast<size_t>(V2PrimitiveId::NavalStrikeZone)] = navalNodes;
		}

		if (hasSpecOps && specOpsNodes != 0u)
		{
			outMasks.LegalPrimitiveMask |= static_cast<uint16_t>(1u << static_cast<uint8_t>(V2PrimitiveId::SpecOpsZone));
			outMasks.LegalNodeMaskByPrim[static_cast<size_t>(V2PrimitiveId::SpecOpsZone)] = specOpsNodes;
		}

		if (!campaignRestricted && expandNodes != 0u
			&& (outMasks.HasOwnMcvOrDeployer || hasNomadPackableCy
				|| (pHouse->ConYards.Count > 0 && CountActiveBuildDirectives(pHouse) < 2)))
		{
			outMasks.LegalPrimitiveMask |= static_cast<uint16_t>(1u << static_cast<uint8_t>(V2PrimitiveId::ExpandOrFortifyZone));
			outMasks.LegalNodeMaskByPrim[static_cast<size_t>(V2PrimitiveId::ExpandOrFortifyZone)] = expandNodes;
		}

		if (outMasks.HasReadySuperweapon && swNodes != 0u)
		{
			outMasks.LegalPrimitiveMask |= static_cast<uint16_t>(1u << static_cast<uint8_t>(V2PrimitiveId::SuperweaponStrikeZone));
			outMasks.LegalNodeMaskByPrim[static_cast<size_t>(V2PrimitiveId::SuperweaponStrikeZone)] = swNodes;
		}
	}

	uint16_t ComputeLegalRoleMask(const HouseClass* pHouse, const V2SpatialGraph& graph,
		const V2OwnForceSummary& force, const V2TacticalLegalityMasks& baseMasks,
		V2PrimitiveId primitive, uint8_t targetNodeId) noexcept
	{
		(void)force;

		const uint16_t idleRoles = baseMasks.RoleHasEligibleUnitMask;
		const uint16_t nonEngSpyIdleRoles = baseMasks.HasArmedSpecOps
			? idleRoles
			: static_cast<uint16_t>(idleRoles & ~RoleBit(V2RoleId::SpecOpsEngSpy));
		const uint16_t preemptRoles = baseMasks.RoleHasPreemptableMask;
		uint16_t baseRoleMask = 0u;

		switch (primitive)
		{
		case V2PrimitiveId::AttackZone:
			baseRoleMask = static_cast<uint16_t>(nonEngSpyIdleRoles & (AssaultRoles | RoleBit(V2RoleId::AirStrike)));
			break;
		case V2PrimitiveId::HarassEcoZone:
			baseRoleMask = static_cast<uint16_t>(idleRoles & HarassRoles);
			break;
		case V2PrimitiveId::DefendOrInterceptZone:
			baseRoleMask = static_cast<uint16_t>(
				(IsUrgentOwnThreatNodeV2(graph, targetNodeId) ? preemptRoles : idleRoles) & DefendRoles);
			break;
		case V2PrimitiveId::RetreatAndRegroup:
			return static_cast<uint16_t>(baseMasks.RoleHasRetreatEligibleMask & RetreatRoles);
		case V2PrimitiveId::ScoutZone:
			baseRoleMask = static_cast<uint16_t>(nonEngSpyIdleRoles & ScoutRoles);
			break;
		case V2PrimitiveId::AmphibiousOrAirborneAssaultZone:
		{
			const bool allowMcvInAssault = baseMasks.HasAnyTransport
				|| graph.Intel.FreeOreHomeCount <= 0
				|| (pHouse && pHouse->ConYards.Count >= 2);
			const uint16_t mask = allowMcvInAssault
				? static_cast<uint16_t>(AssaultRoles | RoleBit(V2RoleId::HarvesterMCV))
				: AssaultRoles;
			baseRoleMask = static_cast<uint16_t>(nonEngSpyIdleRoles & mask);
			break;
		}
		case V2PrimitiveId::AirStrikeZone:
			return static_cast<uint16_t>(idleRoles & AirRoles);
		case V2PrimitiveId::NavalStrikeZone:
			return static_cast<uint16_t>(idleRoles & NavalRoles);
		case V2PrimitiveId::SpecOpsZone:
			baseRoleMask = static_cast<uint16_t>(idleRoles & RoleBit(V2RoleId::SpecOpsEngSpy));
			break;
		case V2PrimitiveId::ExpandOrFortifyZone:
			return static_cast<uint16_t>(idleRoles & ExpandRoles);
		case V2PrimitiveId::SuperweaponStrikeZone:
		case V2PrimitiveId::NoOp:
		default:
			return 0u;
		}

		if (!pHouse || baseRoleMask == 0u || targetNodeId >= graph.NodeCount || targetNodeId >= MAX_SPATIAL_NODES)
			return baseRoleMask;

		auto const& meta = graph.NodeMeta[targetNodeId];
		const CellStruct nodeCell { meta.CellX, meta.CellY };
		const bool groundReach = targetNodeId == 0u
			|| (graph.EdgeMatrix[0][targetNodeId] & (EdgeBit::SameGroundZone | EdgeBit::IntactBridge)) != 0u;
		const bool isCrossWaterIslandNode = targetNodeId > 0u && !groundReach && meta.GroundZone > 1;
		const bool isWaterOnlyAttackNode = primitive == V2PrimitiveId::AttackZone
			&& targetNodeId > 0u && !groundReach && meta.GroundZone <= 1;
		const bool isSameLandAmphib = primitive == V2PrimitiveId::AmphibiousOrAirborneAssaultZone && groundReach;

		if (primitive != V2PrimitiveId::DefendOrInterceptZone && !isCrossWaterIslandNode
			&& !isWaterOnlyAttackNode && !isSameLandAmphib)
		{
			return baseRoleMask;
		}

		const CellStruct homeCell = SafeNodeCell(graph, 0u);
		const int homeGroundZone = (graph.NodeCount > 0u && graph.NodeMeta[0].GroundZone > 1)
			? graph.NodeMeta[0].GroundZone
			: -1;
		const bool isUrgentThreat = primitive == V2PrimitiveId::DefendOrInterceptZone
			&& IsUrgentOwnThreatNodeV2(graph, targetNodeId);
		const bool defendHasThreat = primitive == V2PrimitiveId::DefendOrInterceptZone
			&& IsDefendNodeThreatenedV2(pHouse, graph, targetNodeId, nodeCell);
		const bool enemyOccupiedForMcv = graph.NodeStats[targetNodeId].EnemyBuildingCost > 0
			|| graph.NodeStats[targetNodeId].EnemyGroundArmyVal > 500
			|| (meta.AnchorFlags & AnchorEnemyBase) != 0u;
		const bool campaignRestricted = NeuralAI::IsCampaignRestricted(pHouse);
		auto const* const pTaskState = GetHouseTaskStateConst(pHouse);
		const bool crossWaterSmallSquadThrottled = isCrossWaterIslandNode
			&& (NeuralAIv1Muscles::CountActiveCommanderTransportOpsForV2(pHouse) >= 2
				|| HasSpareMcvWaitingOnHomeZoneV2(pHouse));
		size_t defendRoom = SIZE_MAX;

		if (primitive == V2PrimitiveId::DefendOrInterceptZone)
		{
			size_t existingDefendMembers = 0u;

			if (pTaskState)
			{
				for (auto const& t : pTaskState->ActiveTasks)
				{
					if (t.Primitive == V2PrimitiveId::DefendOrInterceptZone
						&& t.TargetNodeId == targetNodeId
						&& t.State != V2TaskState::Completed
						&& t.State != V2TaskState::Aborted)
					{
						existingDefendMembers += t.MemberUids.size();
					}
				}
			}

			const size_t defendCap = GetDefendNodeCapV2(pHouse, graph, targetNodeId, nodeCell, isUrgentThreat);
			defendRoom = existingDefendMembers < defendCap ? (defendCap - existingDefendMembers) : 0u;
		}

		CellStruct carryNodeCell = nodeCell;

		if (isCrossWaterIslandNode && carryNodeCell != CellStruct::Empty
			&& MapClass::Instance.GetMovementZoneType(carryNodeCell, MovementZone::Normal, false) <= 1)
		{
			CellStruct resolvedNode = carryNodeCell;

			if (ResolveGroundZoneNearV2(carryNodeCell, resolvedNode) > 1)
				carryNodeCell = resolvedNode;
		}

		int maxSameLandAirliftSize = 0;

		if (isSameLandAmphib)
		{
			for (auto const pTrans : FootClass::Array)
			{
				if (!pTrans || pTrans->Owner != pHouse || !pTrans->IsAlive || pTrans->InLimbo
					|| pTrans->Deactivated || pTrans->IsUnderEMP())
				{
					continue;
				}

				auto const pTransType = pTrans->GetTechnoType();

				if (!IsFlyingTransportOrCarryallTypeV2(pTransType))
					continue;

				const bool isAirCarryall = pTransType->WhatAmI() == AbstractType::AircraftType
					&& static_cast<const AircraftTypeClass*>(pTransType)->Carryall;
				auto const pTransExt = TechnoTypeExt::TryFetch(pTransType);
				const bool isExtCarryall = pTransExt && pTransExt->Carryall;

				if (isAirCarryall || isExtCarryall)
					maxSameLandAirliftSize = std::max(maxSameLandAirliftSize, 3);
				else
					maxSameLandAirliftSize = std::max(maxSameLandAirliftSize, std::max(1, static_cast<int>(pTransType->SizeLimit)));
			}
		}

		struct RoleCarryCacheEntry
		{
			const TechnoTypeClass* Type { nullptr };
			int OriginZone { -1 };
			int OriginAmphibZone { -1 };
			bool CanCarry { false };
		};

		std::vector<RoleCarryCacheEntry> carryCache;
		auto canCarryRoleUnit = [&](const TechnoTypeClass* pType, CellStruct originCell, int originZone) -> bool
		{
			if (!pType || carryNodeCell == CellStruct::Empty || originCell == CellStruct::Empty)
				return false;

			const int originAmphibZone = MapClass::Instance.GetMovementZoneType(originCell, MovementZone::Amphibious, false);

			for (auto const& kv : carryCache)
			{
				if (kv.Type == pType && kv.OriginZone == originZone
					&& kv.OriginAmphibZone == originAmphibZone)
				{
					return kv.CanCarry;
				}
			}

			const bool ok = NeuralAIv1Muscles::CanHouseCarryNow(
				const_cast<HouseClass*>(pHouse), pType, originCell, carryNodeCell);
			carryCache.push_back(RoleCarryCacheEntry { pType, originZone, originAmphibZone, ok });
			return ok;
		};

		uint16_t reachableRoleMask = 0u;
		std::array<int, NUM_FORCE_ROLES> directRoleCount {};
		std::array<int, NUM_FORCE_ROLES> exemptRoleCount {};
		std::array<int, NUM_FORCE_ROLES> carriableRoleCount {};

		for (auto const pFoot : FootClass::Array)
		{
			if (!pFoot || pFoot->Owner != pHouse || !pFoot->IsAlive || pFoot->InLimbo
				|| pFoot->Transporter || pFoot->BunkerLinkedItem || pFoot->Deactivated || pFoot->IsUnderEMP())
			{
				continue;
			}

			if (campaignRestricted && pFoot->Team != nullptr)
				continue;

			if (IsFootLeavingFactory(pFoot) || NeuralAIv1Muscles::IsFootInLandTaxi(pHouse, pFoot->UniqueID))
				continue;

			auto const pType = pFoot->GetTechnoType();

			if (!pType || pFoot->SlaveOwner != nullptr || pType->Slaved)
				continue;

			const V2RoleId baseRole = GetCachedRoleId(pType);

			if (baseRole == V2RoleId::HarvesterMCV && IsHarvesterUnit(pFoot))
				continue;

			const V2TaskLease* const pLease = pTaskState ? FindUnitLeaseConst(*pTaskState, pFoot->UniqueID) : nullptr;
			const bool isUnleased = !pLease || pLease->TaskId == V2TaskNone;
			const bool loadedAssaultTrans = IsLoadedAssaultTransportV2(pHouse, pFoot)
				&& (!pLease || pLease->Mode != V2LeaseMode::TransportOp)
				&& IsLoadedTransportReadyToLaunchV2(pHouse, pFoot);

			if (loadedAssaultTrans && primitive == V2PrimitiveId::ScoutZone)
				continue;

			uint16_t unitRoleBits = RoleBit(baseRole);

			if (loadedAssaultTrans)
			{
				bool hasEng = false;
				bool hasSpy = false;
				bool hasArmedSpec = false;
				InspectLoadedTransportPassengersV2(pFoot, hasEng, hasSpy, hasArmedSpec);
				unitRoleBits = (hasEng || hasSpy)
					? RoleBit(V2RoleId::SpecOpsEngSpy)
					: (hasArmedSpec
						? static_cast<uint16_t>(RoleBit(V2RoleId::SpecOpsEngSpy) | RoleBit(V2RoleId::RaiderFast))
						: RoleBit(V2RoleId::RaiderFast));
			}

			const uint16_t matchingBits = static_cast<uint16_t>(unitRoleBits & baseRoleMask);

			if (matchingBits == 0u)
				continue;

			if (!loadedAssaultTrans
				&& (primitive == V2PrimitiveId::ScoutZone
					|| primitive == V2PrimitiveId::AttackZone
					|| primitive == V2PrimitiveId::AmphibiousOrAirborneAssaultZone))
			{
				if (auto const pInf = abstract_cast<const InfantryClass*>(pFoot))
				{
					if (pInf->Type && (pInf->Type->Engineer || (pInf->Type->Infiltrate && pInf->Type->Agent)))
						continue;
				}
			}

			if (!isUnleased)
			{
				if (pLease->Mode == V2LeaseMode::TransportOp
					|| pLease->Mode == V2LeaseMode::EnterOrDeploy
					|| (pLease->Flags & V2LeaseFlag_InRepairDetour) != 0u
					|| pLease->Priority > V2TaskPriority::RoutineTask)
				{
					continue;
				}

				if (!isUrgentThreat && !IsRoutineDefendOrZoneHoldV2(pLease))
					continue;
			}

			if (pFoot->WhatAmI() == AbstractType::Aircraft && !loadedAssaultTrans)
			{
				if (!IsAircraftReadyForSortie(static_cast<const AircraftClass*>(pFoot)))
					continue;
			}

			const CellStruct fc = pFoot->GetMapCoords();

			if (primitive == V2PrimitiveId::DefendOrInterceptZone)
			{
				const int dist = ManhattanDist(fc, nodeCell);

				if (!CanFootMeetDefendDistanceV2(defendHasThreat, isUrgentThreat, targetNodeId, !isUnleased, dist))
					continue;
			}

			if (isSameLandAmphib)
			{
				const bool isFlyingUnit = IsFlyerFootV2(pFoot) || pFoot->WhatAmI() == AbstractType::Aircraft;

				if (!isFlyingUnit)
				{
					if (loadedAssaultTrans || IsDeployerVehicle(pFoot) || pType->Naval
						|| baseRole == V2RoleId::MBT || baseRole == V2RoleId::ArtillerySiege
						|| baseRole == V2RoleId::HarvesterMCV)
					{
						continue;
					}

					const int passSize = std::max(1, static_cast<int>(pType->Size));
					const bool isInf = pFoot->WhatAmI() == AbstractType::Infantry;
					const bool isLightVeh = pFoot->WhatAmI() == AbstractType::Unit
						&& passSize <= 3 && UnitValueEstimate(pType) <= 900;

					if ((!isInf && !isLightVeh) || passSize > maxSameLandAirliftSize)
						continue;
				}
			}

			if (primitive == V2PrimitiveId::AmphibiousOrAirborneAssaultZone && IsDeployerVehicle(pFoot)
				&& enemyOccupiedForMcv)
			{
				continue;
			}

			bool directCrossUnit = true;

			if (isWaterOnlyAttackNode)
			{
				const bool selfWater = pFoot->WhatAmI() == AbstractType::Aircraft
					|| IsOrConvertsToSelfWaterCrosserV2(pType);

				if (!selfWater)
					continue;
			}
			else if (isCrossWaterIslandNode)
			{
				const bool selfWater = pFoot->WhatAmI() == AbstractType::Aircraft
					|| IsOrConvertsToSelfWaterCrosserV2(pType);

				if (!selfWater)
				{
					const int fz = MapClass::Instance.GetMovementZoneType(fc, MovementZone::Normal, pFoot->OnBridge);

					if (fz <= 1)
						continue;

					if (fz != meta.GroundZone)
					{
						if (!canCarryRoleUnit(pType, fc, fz))
							continue;

						directCrossUnit = false;
					}
				}
			}

			reachableRoleMask |= matchingBits;

			if (isCrossWaterIslandNode && crossWaterSmallSquadThrottled)
			{
				const bool isExempt = IsSpecialistOrDeployerForCrossWaterV2(pFoot);

				for (uint8_t r = 0u; r < NUM_FORCE_ROLES; ++r)
				{
					if ((matchingBits & static_cast<uint16_t>(1u << r)) == 0u)
						continue;

					if (directCrossUnit)
						++directRoleCount[r];
					else if (isExempt)
						++exemptRoleCount[r];
					else
						++carriableRoleCount[r];
				}
			}
		}

		if (isCrossWaterIslandNode && crossWaterSmallSquadThrottled)
		{
			uint16_t throttledRoleMask = 0u;
			const bool blockGroundOnly = primitive == V2PrimitiveId::HarassEcoZone
				|| primitive == V2PrimitiveId::ScoutZone;

			for (uint8_t r = 0u; r < NUM_FORCE_ROLES; ++r)
			{
				const uint16_t rBit = static_cast<uint16_t>(1u << r);

				if ((reachableRoleMask & rBit) == 0u)
					continue;

				if (blockGroundOnly)
				{
					if (directRoleCount[r] > 0)
						throttledRoleMask |= rBit;
				}
				else if (primitive == V2PrimitiveId::DefendOrInterceptZone)
				{
					if (directRoleCount[r] > 0 || (defendRoom >= 3u && carriableRoleCount[r] >= 3))
						throttledRoleMask |= rBit;
				}
				else if (directRoleCount[r] > 0 || exemptRoleCount[r] > 0 || carriableRoleCount[r] >= 3)
				{
					throttledRoleMask |= rBit;
				}
			}

			if (throttledRoleMask != 0u)
				return throttledRoleMask;
		}

		return reachableRoleMask != 0u ? reachableRoleMask : baseRoleMask;
	}

	uint8_t ComputeLegalForceFracMask(V2PrimitiveId primitive, uint16_t roleMask) noexcept
	{
		if (primitive == V2PrimitiveId::NoOp || primitive == V2PrimitiveId::SuperweaponStrikeZone)
			return 0x01u;

		if (primitive == V2PrimitiveId::ExpandOrFortifyZone && roleMask == 0u)
			return 0x01u;

		return 0x0Fu;
	}

	uint8_t ComputeLegalPostureMask(const HouseClass* pHouse, const V2SpatialGraph& graph,
		V2PrimitiveId primitive, uint8_t targetNodeId) noexcept
	{
		(void)pHouse;
		(void)graph;
		(void)targetNodeId;

		if (primitive == V2PrimitiveId::NoOp)
			return 0x01u;

		return 0x0Fu;
	}

	uint16_t ExecuteTacticalAction(HouseClass* pHouse, const V2SpatialGraph& graph,
		const V2OwnForceSummary& force, V2TacticalAction& inOutAction) noexcept
	{
		inOutAction.IssuedTaskId = V2TaskNone;
		const auto primitive = static_cast<V2PrimitiveId>(inOutAction.PrimitiveId);

		if (primitive == V2PrimitiveId::NoOp)
			return V2TaskNone;

		if (!pHouse || inOutAction.TargetNodeId >= graph.NodeCount)
		{
			RecordEmptyTacticalOrderV2(pHouse, graph, primitive, inOutAction.TargetNodeId, V2EmptyOrderReason::InvalidContext);
			return V2TaskNone;
		}

		auto* const pState = GetHouseTaskState(pHouse);

		if (!pState)
		{
			RecordEmptyTacticalOrderV2(pHouse, graph, primitive, inOutAction.TargetNodeId, V2EmptyOrderReason::NoTaskState);
			return V2TaskNone;
		}

		if (PrimitiveRequiresUnits(primitive) && inOutAction.RoleMask == 0u)
		{
			RecordEmptyTacticalOrderV2(pHouse, graph, primitive, inOutAction.TargetNodeId, V2EmptyOrderReason::EmptyRoleMask);
			return V2TaskNone;
		}

		// Prevent fragmenting NavalStrikeZone into duplicate identical-role micro-tasks
		if (primitive == V2PrimitiveId::NavalStrikeZone)
		{
			const int32_t nowFrame = Unsorted::CurrentFrame;

			for (auto const& existing : pState->ActiveTasks)
			{
				if (existing.Primitive == primitive
					&& existing.TargetNodeId == inOutAction.TargetNodeId
					&& existing.RoleMask == inOutAction.RoleMask
					&& existing.MemberUids.size() >= 4u
					&& nowFrame >= existing.CreatedFrame
					&& (nowFrame - existing.CreatedFrame) < 300)
				{
					RecordEmptyTacticalOrderV2(pHouse, graph, primitive, inOutAction.TargetNodeId, V2EmptyOrderReason::DuplicateTaskCooldown);
					return V2TaskNone;
				}
			}
		}

		CellStruct anchorCell = SafeNodeCell(graph, inOutAction.TargetNodeId);

		if (anchorCell == CellStruct::Empty)
		{
			RecordEmptyTacticalOrderV2(pHouse, graph, primitive, inOutAction.TargetNodeId, V2EmptyOrderReason::EmptyAnchorCell);
			return V2TaskNone;
		}

		const CellStruct homeCell = SafeNodeCell(graph, 0u);
		const int homeZone = (graph.NodeCount > 0u) ? graph.NodeMeta[0].GroundZone : -1;

		// Only reinforce an existing AttackZone wave while it is still Forming at its staging cell.
		// Once a wave is Moving or Executing, let a fresh Forming wave spawn instead of trickling units solo.
		if (primitive == V2PrimitiveId::AttackZone)
		{
			V2TacticalTask* pReinforceTask = nullptr;

			for (auto& existing : pState->ActiveTasks)
			{
				if (existing.Primitive != V2PrimitiveId::AttackZone
					|| existing.TargetNodeId != inOutAction.TargetNodeId
					|| existing.State != V2TaskState::Forming
					|| existing.StagingCell == CellStruct::Empty)
				{
					continue;
				}

				if (!pReinforceTask || existing.TaskId < pReinforceTask->TaskId)
					pReinforceTask = &existing;
			}

			if (pReinforceTask)
			{
				std::vector<RecruitCandidate> extraRecruits = RecruitUnitsForTask(
					pHouse, *pState, graph, primitive, inOutAction.TargetNodeId, inOutAction.RoleMask,
					inOutAction.ForceFrac, anchorCell, homeCell, false, force.OwnTransportCapacity);
				std::vector<FootClass*> attachedFoots;
				attachedFoots.reserve(extraRecruits.size());

				for (auto const& r : extraRecruits)
				{
					if (!r.Foot)
						continue;

					if (std::find(pReinforceTask->MemberUids.begin(), pReinforceTask->MemberUids.end(),
							r.Foot->UniqueID) != pReinforceTask->MemberUids.end())
					{
						continue;
					}

					if (!AttachUnitToTask(pHouse, *pReinforceTask, r.Foot, V2TaskPriority::RoutineTask,
							V2LeaseMode::Transit, r.RoleId, r.Value))
					{
						continue;
					}

					pReinforceTask->ValueCommitted += r.Value;
					pReinforceTask->InitialMemberCount += 1;
					pReinforceTask->RoleMask |= static_cast<uint16_t>(1u << r.RoleId);
					attachedFoots.push_back(r.Foot);
				}

				if (attachedFoots.empty())
				{
					RecordEmptyTacticalOrderV2(pHouse, graph, primitive, inOutAction.TargetNodeId, V2EmptyOrderReason::ReinforceNoRecruits);
					return V2TaskNone;
				}

				pReinforceTask->LastProgressFrame = Unsorted::CurrentFrame;
				DispatchAttackZoneRallyOrdersV2(pHouse, *pReinforceTask, attachedFoots);
				inOutAction.IssuedTaskId = pReinforceTask->TaskId;
				return pReinforceTask->TaskId;
			}
		}

		// Redirect distant (> 110 cells) uncolonized island MCV voyages to a nearby (< 65 cells) safe uncolonized ore island first.
		if ((primitive == V2PrimitiveId::ExpandOrFortifyZone
				|| primitive == V2PrimitiveId::AmphibiousOrAirborneAssaultZone)
			&& (inOutAction.RoleMask & RoleBit(V2RoleId::HarvesterMCV)) != 0u
			&& homeCell != CellStruct::Empty
			&& homeZone > 1)
		{
			const int reqZone = graph.NodeMeta[inOutAction.TargetNodeId].GroundZone;
			auto const& reqStats = graph.NodeStats[inOutAction.TargetNodeId];

			if (reqZone > 1 && reqZone != homeZone
				&& !HouseHasBuildHubInZoneV2(pHouse, reqZone)
				&& reqStats.EnemyBuildingCost == 0
				&& reqStats.EnemyGroundArmyVal <= 500
				&& ManhattanDist(homeCell, anchorCell) > 110)
			{
				uint8_t bestNearOreNode = V2InvalidNode;
				CellStruct bestNearOreCell = CellStruct::Empty;
				int bestNearOreScore = INT32_MIN;

				for (uint8_t ni = 1u; ni < graph.NodeCount && ni < MAX_SPATIAL_NODES; ++ni)
				{
					const int nz = graph.NodeMeta[ni].GroundZone;

					if (nz <= 1 || nz == homeZone || HouseHasBuildHubInZoneV2(pHouse, nz))
						continue;

					if ((graph.EdgeMatrix[0][ni] & (EdgeBit::SameGroundZone | EdgeBit::IntactBridge)) != 0u)
						continue;

					auto const& ns = graph.NodeStats[ni];

					if (ns.OwnBuildingCost > 0 || ns.OwnConYardOrMcvCount > 0
						|| ns.EnemyBuildingCost > 0 || ns.EnemyGroundArmyVal >= 400
						|| (graph.NodeMeta[ni].AnchorFlags & AnchorEnemyBase) != 0u)
					{
						continue;
					}

					const bool isOreIsland = ns.FogFairOreVal > 0
						|| (graph.NodeMeta[ni].AnchorFlags & AnchorOreField) != 0u;

					if (!isOreIsland)
						continue;

					const CellStruct nc = SafeNodeCell(graph, ni);

					if (nc == CellStruct::Empty || HasHostileThreatNearCellV2(pHouse, nc, 14))
						continue;

					const int d = ManhattanDist(homeCell, nc);

					if (d >= 65)
						continue;

					bool alreadyClaimedByMcvTask = false;

					for (auto const& t : pState->ActiveTasks)
					{
						if (t.State != V2TaskState::Completed && t.State != V2TaskState::Aborted
							&& !t.MemberUids.empty()
							&& (t.RoleMask & RoleBit(V2RoleId::HarvesterMCV)) != 0u
							&& t.TargetGroundZone == nz)
						{
							alreadyClaimedByMcvTask = true;
							break;
						}
					}

					if (alreadyClaimedByMcvTask)
						continue;

					const int sc = std::min(1500, ns.FogFairOreVal / 4) - d * 16;

					if (sc > bestNearOreScore)
					{
						bestNearOreScore = sc;
						bestNearOreNode = ni;
						bestNearOreCell = nc;
					}
				}

				if (bestNearOreNode != V2InvalidNode && bestNearOreCell != CellStruct::Empty)
				{
					inOutAction.TargetNodeId = bestNearOreNode;
					anchorCell = bestNearOreCell;
				}
			}
		}

		const bool allowPreempt = primitive == V2PrimitiveId::RetreatAndRegroup
			|| (primitive == V2PrimitiveId::DefendOrInterceptZone
				&& IsUrgentOwnThreatNodeV2(graph, inOutAction.TargetNodeId));
		const V2TaskPriority taskPrio = allowPreempt ? V2TaskPriority::UrgentTask : V2TaskPriority::RoutineTask;

		std::vector<RecruitCandidate> recruits;

		if (inOutAction.RoleMask != 0u)
		{
			recruits = RecruitUnitsForTask(pHouse, *pState, graph, primitive, inOutAction.TargetNodeId, inOutAction.RoleMask,
				inOutAction.ForceFrac, anchorCell, homeCell, allowPreempt, force.OwnTransportCapacity);
		}

		if (PrimitiveRequiresUnits(primitive) && recruits.empty())
		{
			RecordEmptyTacticalOrderV2(pHouse, graph, primitive, inOutAction.TargetNodeId, V2EmptyOrderReason::NoUnitsRecruited);
			return V2TaskNone;
		}

		V2TacticalTask task {};
		task.TaskId = AllocateTaskId(*pState);
		task.Primitive = primitive;
		task.TargetNodeId = inOutAction.TargetNodeId;
		task.Posture = inOutAction.Posture;
		task.RoleMask = inOutAction.RoleMask;
		task.State = V2TaskState::Moving;
		task.TargetOwner = graph.NodeMeta[inOutAction.TargetNodeId].PrimaryOwner;
		task.AnchorCell = anchorCell;
		task.StagingCell = SafeNodeCell(graph, 0u);
		task.TargetGroundZone = graph.NodeMeta[inOutAction.TargetNodeId].GroundZone;
		task.CreatedFrame = Unsorted::CurrentFrame;
		task.StateEnteredFrame = Unsorted::CurrentFrame;
		task.LastProgressFrame = Unsorted::CurrentFrame;
		task.MaxDurationFrames = (primitive == V2PrimitiveId::AmphibiousOrAirborneAssaultZone) ? 7200
			: ((primitive == V2PrimitiveId::SpecOpsZone) ? 5400
				: ((primitive == V2PrimitiveId::SuperweaponStrikeZone) ? 180
					: ((primitive == V2PrimitiveId::ExpandOrFortifyZone && recruits.empty()) ? 900
						: ((primitive == V2PrimitiveId::ScoutZone || primitive == V2PrimitiveId::RetreatAndRegroup) ? 1800 : 3600))));

		V2LeaseMode initialMode = V2LeaseMode::Transit;

		if (primitive == V2PrimitiveId::AirStrikeZone)
			initialMode = V2LeaseMode::AirSortie;
		else if (primitive == V2PrimitiveId::SpecOpsZone)
			initialMode = V2LeaseMode::EnterOrDeploy;

		int32_t maxRoleVal = -1;
		std::array<int32_t, NUM_FORCE_ROLES> roleValSum {};

		std::erase_if(recruits, [&](const RecruitCandidate& r)
		{
			if (!AttachUnitToTask(pHouse, task, r.Foot, taskPrio, initialMode, r.RoleId, r.Value))
				return true;

			task.ValueCommitted += r.Value;
			roleValSum[r.RoleId] += r.Value;

			if (roleValSum[r.RoleId] > maxRoleVal)
			{
				maxRoleVal = roleValSum[r.RoleId];
				task.PrimaryRole = r.RoleId;
			}

			return false;
		});

		task.InitialMemberCount = static_cast<int32_t>(task.MemberUids.size());

		if (PrimitiveRequiresUnits(primitive) && task.MemberUids.empty())
		{
			RecordEmptyTacticalOrderV2(pHouse, graph, primitive, inOutAction.TargetNodeId, V2EmptyOrderReason::AllAttachFailed);
			return V2TaskNone;
		}

		// Primitive-specific initial order dispatch
		switch (primitive)
		{
		case V2PrimitiveId::AttackZone:
		{
			std::vector<FootClass*> memberFoots;
			memberFoots.reserve(recruits.size());

			for (auto const& r : recruits)
			{
				if (r.Foot)
					memberFoots.push_back(r.Foot);
			}

			const bool isCloseOrUrgentDefense = inOutAction.TargetNodeId == 0u
				|| graph.NodeStats[inOutAction.TargetNodeId].OwnUnderAttackUrgency > 0
				|| graph.NodeStats[inOutAction.TargetNodeId].OwnBuildingCost > 0;
			const bool sameGroundTarget = (graph.EdgeMatrix[0][inOutAction.TargetNodeId]
				& (EdgeBit::SameGroundZone | EdgeBit::IntactBridge)) != 0u;
			CellStruct stageCell = CellStruct::Empty;

			if (memberFoots.size() >= 4u && !isCloseOrUrgentDefense && sameGroundTarget)
				stageCell = PickForwardStagingCellV2(pHouse, graph, anchorCell, task.TargetGroundZone);

			if (stageCell != CellStruct::Empty)
			{
				task.StagingCell = stageCell;
				int32_t alreadyStagedOrAhead = 0;

				for (FootClass* const pFoot : memberFoots)
				{
					if (IsUnitAheadOfOrAtStagingV2(pFoot->GetMapCoords(), stageCell, anchorCell))
						++alreadyStagedOrAhead;
				}

				if (memberFoots.size() < 18u
					&& alreadyStagedOrAhead * 2 < static_cast<int32_t>(memberFoots.size()))
				{
					task.State = V2TaskState::Forming;
					DispatchAttackZoneRallyOrdersV2(pHouse, task, memberFoots);
					break;
				}
			}

			DispatchAttackZoneMarchOrdersV2(pHouse, *pState, task, memberFoots, true);
			break;
		}
		case V2PrimitiveId::HarassEcoZone:
		{
			const bool crossWaterHarass = inOutAction.TargetNodeId > 0u
				&& inOutAction.TargetNodeId < graph.NodeCount
				&& (graph.EdgeMatrix[0][inOutAction.TargetNodeId] & (EdgeBit::SameGroundZone | EdgeBit::IntactBridge)) == 0u
				&& task.TargetGroundZone > 1;

			if (!recruits.empty() && !crossWaterHarass)
			{
				FootClass* pHarassLead = nullptr;

				for (auto const& r : recruits)
				{
					if (r.Foot && !IsFlyerFootV2(r.Foot) && !IsSubterraneanFootV2(r.Foot)
						&& !IsSelfWaterCrosser(r.Foot->GetTechnoType())
						&& r.Foot->WhatAmI() != AbstractType::Aircraft)
					{
						pHarassLead = r.Foot;
						break;
					}
				}

				if (pHarassLead)
				{
					int danger = 0;
					int straightDanger = 0;
					NeuralAIv1Muscles::PlanSafeGroundRoute(pHouse, pHarassLead, anchorCell,
						task.RouteWaypoints, danger, straightDanger);
				}
			}

			TechnoClass* const pEco = FindBestEnemyInNode(pHouse, anchorCell, 16, true, false, false);

			if (pEco)
				task.FocusTargetUid = pEco->UniqueID;

			CellStruct goal = !task.RouteWaypoints.empty() ? task.RouteWaypoints[0] : anchorCell;

			if (task.RouteWaypoints.empty() && pEco)
			{
				const CellStruct ecoCell = pEco->GetMapCoords();
				CellStruct resolvedEco = ecoCell;
				const int ecoZone = ResolveGroundZoneNearV2(ecoCell, resolvedEco);

				if (!crossWaterHarass || ecoZone == task.TargetGroundZone)
					goal = ecoCell;
			}

			for (auto const& r : recruits)
			{
				if (IsLoadedAssaultTransportV2(pHouse, r.Foot))
				{
					IssueMemberGroundOrTransportOrder(pHouse, task, r.Foot, goal, true, false);
				}
				else if (auto* const pAir = abstract_cast<AircraftClass*>(r.Foot))
				{
					if (pEco)
						NeuralAIv1Muscles::OrderAircraftAttack(pAir, pEco);
				}
				else
				{
					auto const pRecType = r.Foot->GetTechnoType();
					const int recFootZone = !IsSelfWaterCrosser(pRecType)
						? MapClass::Instance.GetMovementZoneType(r.Foot->GetMapCoords(), MovementZone::Normal, r.Foot->OnBridge)
						: -1;
					const bool waitingCrossWater = recFootZone > 1
						&& task.TargetGroundZone > 1
						&& recFootZone != task.TargetGroundZone;

					if (!waitingCrossWater)
					{
						if (TechnoClass* const pDirectEco = FindBestEnemyEcoTargetV2(pHouse, r.Foot, anchorCell, 16, false))
						{
							const int distToEco = ManhattanDist(r.Foot->GetMapCoords(), pDirectEco->GetMapCoords());

							if (distToEco <= 22 || task.RouteWaypoints.empty())
							{
								if (r.Foot->MegaMission == Mission::AttackMove)
									r.Foot->ClearMegaMissionData();

								task.FocusTargetUid = pDirectEco->UniqueID;
								V2SyncArchiveTarget(r.Foot, pDirectEco->GetMapCoords());

								if (auto* const pEcoBld = abstract_cast<BuildingClass*>(pDirectEco))
									OrderFootAttackBuildingV2(r.Foot, pEcoBld);
								else
									NeuralAIv1Muscles::OrderFootAttack(r.Foot, pDirectEco);

								continue;
							}
						}
					}

					IssueMemberGroundOrTransportOrder(pHouse, task, r.Foot, goal, false, false);
				}
			}

			break;
		}
		case V2PrimitiveId::DefendOrInterceptZone:
		{
			const bool allowEmptyUrban = (task.Posture != static_cast<uint8_t>(V2Posture::Aggressive));
			BuildingClass* pUrban = FindOpenUrbanGarrisonNear(pHouse, anchorCell, !allowEmptyUrban, 16);
			int urbanSlots = pUrban ? std::clamp(pUrban->Type->MaxNumberOccupants - pUrban->Occupants.Count, 0, 20) : 0;

			for (auto const& r : recruits)
			{
				if (auto* const pAir = abstract_cast<AircraftClass*>(r.Foot))
				{
					if (TechnoClass* const pAirThreat = FindBestEnemyInNode(pHouse, anchorCell, 22, false, false, true))
						NeuralAIv1Muscles::OrderAircraftAttack(pAir, pAirThreat);
					else
						NeuralAIv1Muscles::AssignAirPatrolAround(pHouse, pAir, anchorCell);

					continue;
				}

				if (pUrban && urbanSlots > 0 && r.Foot->WhatAmI() == AbstractType::Infantry)
				{
					auto const pInf = static_cast<InfantryClass*>(r.Foot);

					if (pInf->Type && pInf->Type->Occupier
						&& NeuralAIv1Muscles::OrderInfantryGarrisonCaptureForV2(pHouse, pInf, pUrban))
					{
						SetUnitLeaseMode(pHouse, pInf->UniqueID, V2LeaseMode::EnterOrDeploy, taskPrio, pUrban->GetMapCoords());
						--urbanSlots;
						continue;
					}
				}

				IssueMemberGroundOrTransportOrder(pHouse, task, r.Foot, anchorCell, false, false);
			}

			break;
		}
		case V2PrimitiveId::RetreatAndRegroup:
		{
			auto findRepairStation = [&](FootClass* pFoot) -> BuildingClass*
			{
				if (!pFoot || !HealthBelowPercent(pFoot, 70))
					return nullptr;

				const bool isUnit = pFoot->WhatAmI() == AbstractType::Unit;
				const bool isInf = pFoot->WhatAmI() == AbstractType::Infantry;

				if (!isUnit && !isInf)
					return nullptr;

				const int footZone = MapClass::Instance.GetMovementZoneType(pFoot->GetMapCoords(), MovementZone::Normal, pFoot->OnBridge);
				BuildingClass* pBest = nullptr;
				int bestDist = INT32_MAX;

				for (auto const pBld : pHouse->Buildings)
				{
					if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type)
						continue;

					const bool matches = isUnit
						? (pBld->Type->UnitRepair && !pBld->Type->Naval && !pBld->HasAnyLink())
						: pBld->Type->Hospital;

					if (!matches)
						continue;

					const CellStruct bc = pBld->GetMapCoords();
					const int bldZone = MapClass::Instance.GetMovementZoneType(bc, MovementZone::Normal, false);

					if (footZone > 1 && bldZone > 1 && footZone != bldZone)
						continue;

					const int d = ManhattanDist(pFoot->GetMapCoords(), bc);

					if (d < bestDist || (d == bestDist && pBest && pBld->UniqueID < pBest->UniqueID))
					{
						bestDist = d;
						pBest = pBld;
					}
				}

				return pBest;
			};

			for (auto const& r : recruits)
			{
				if (auto* const pAir = abstract_cast<AircraftClass*>(r.Foot))
				{
					if (!NeuralAIv1Muscles::FlyAircraftHomeSafely(pHouse, pAir))
						NeuralAIv1Muscles::WaitOnAirPad(pHouse, pAir);

					continue;
				}

				r.Foot->ClearMegaMissionData();
				r.Foot->SetTarget(nullptr);

				if (BuildingClass* const pRepairBld = findRepairStation(r.Foot))
				{
					V2SyncArchiveTarget(r.Foot, pRepairBld->GetMapCoords());

					if (NeuralAIv1Muscles::OrderFootToEnter(r.Foot, pRepairBld))
						continue;
				}

				V2SyncArchiveTarget(r.Foot, anchorCell);

				if (CellClass* const pCell = MapClass::Instance.TryGetCellAt(anchorCell))
					NeuralAIv1Muscles::IssueMoveOrder(r.Foot, pCell, 3.0);
			}

			break;
		}
		case V2PrimitiveId::ScoutZone:
		{
			CellStruct goal = anchorCell;

			if (task.Posture == static_cast<uint8_t>(V2Posture::Cautious) && homeCell != CellStruct::Empty)
			{
				const CellStruct standoff = NeuralAIv1Muscles::ScoutStandoffCell(pHouse, anchorCell, homeCell);

				if (standoff != CellStruct::Empty)
				{
					CellStruct resolvedStandoff = standoff;
					const int standoffZone = ResolveGroundZoneNearV2(standoff, resolvedStandoff);

					if (task.TargetGroundZone <= 1 || standoffZone == task.TargetGroundZone)
					{
						goal = (standoffZone > 1
							&& MapClass::Instance.GetMovementZoneType(standoff, MovementZone::Normal, false) <= 1)
							? resolvedStandoff
							: standoff;
					}
				}
			}

			for (auto const& r : recruits)
				IssueMemberGroundOrTransportOrder(pHouse, task, r.Foot, goal, true, false);

			break;
		}
		case V2PrimitiveId::AmphibiousOrAirborneAssaultZone:
		{
			const bool sameLandAirborne = task.TargetNodeId < graph.NodeCount
				&& (graph.EdgeMatrix[0][task.TargetNodeId] & (EdgeBit::SameGroundZone | EdgeBit::IntactBridge)) != 0u;
			const bool backdoor = (task.Posture == static_cast<uint8_t>(V2Posture::Aggressive)) || sameLandAirborne;
			bool hasRecruitedDeployer = false;
			std::vector<DWORD> waveCapUids = CollectClaimedCapturableUidsV2(pHouse, pState, 0u);

			for (auto const& r : recruits)
			{
				if (IsDeployerVehicle(r.Foot))
				{
					hasRecruitedDeployer = true;
					auto const pUnitMcv = static_cast<UnitClass*>(r.Foot);
					const CellStruct deploySpot = FindValidMcvDeployCellNearV2(pHouse, r.Foot, anchorCell);

					if (IsWaterBuildingDeployerV2(r.Foot) && IsSelfWaterCrosser(pUnitMcv->Type))
					{
						if (deploySpot != CellStruct::Empty)
						{
							SetUnitLeaseMode(pHouse, r.Foot->UniqueID, V2LeaseMode::EnterOrDeploy, taskPrio, deploySpot);
							GuideAndDeployMcvOnSameLandmassV2(pHouse, pUnitMcv, anchorCell, task.TaskId, task.TargetNodeId);
						}
					}
					else if (deploySpot != CellStruct::Empty)
					{
						IssueMemberGroundOrTransportOrder(pHouse, task, r.Foot, deploySpot, true, false);
					}
				}
				else
				{
					if (r.Foot->WhatAmI() == AbstractType::Infantry)
					{
						auto const pInf = static_cast<InfantryClass*>(r.Foot);

						if (pInf->Type && pInf->Type->Engineer)
						{
							if (ManhattanDist(pInf->GetMapCoords(), anchorCell) <= 24)
							{
								if (BuildingClass* const pCap = FindSpecOpsBuildingInNode(pHouse, anchorCell,
									static_cast<uint8_t>(V2Posture::Standard), &waveCapUids))
								{
									if (DispatchSpecOpsInfantryByCapability(pHouse, task, pInf, pCap->GetMapCoords(),
										pCap, false, &waveCapUids))
									{
										waveCapUids.push_back(pCap->UniqueID);
										continue;
									}
								}
							}

							IssueMemberGroundOrTransportOrder(pHouse, task, pInf, anchorCell, true, backdoor);
							continue;
						}
					}

					IssueMemberGroundOrTransportOrder(pHouse, task, r.Foot, anchorCell, false, backdoor);
				}
			}

			const bool isUnownedIslandBeachhead = task.TargetNodeId < graph.NodeCount
				&& graph.NodeMeta[task.TargetNodeId].GroundZone > 1
				&& graph.NodeStats[task.TargetNodeId].OwnBuildingCost == 0
				&& graph.NodeStats[task.TargetNodeId].OwnConYardOrMcvCount == 0
				&& !((graph.NodeMeta[task.TargetNodeId].AnchorFlags & AnchorEnemyBase) != 0u
					&& graph.NodeStats[task.TargetNodeId].EnemyBuildingCost > 0);

			if (!hasRecruitedDeployer
				&& (task.Posture == static_cast<uint8_t>(V2Posture::HoldOrSpecial) || isUnownedIslandBeachhead))
			{
				if (BuildingClass* const pNomadCy = FindPackableNomadConYardV2(pHouse, pState, graph, anchorCell, task.TargetGroundZone, true))
				{
					if (UndeployConYardToMcvV2(pNomadCy, anchorCell))
					{
						pState->LastNomadPackFrame = Unsorted::CurrentFrame;
						AttachPackingBuildingToTask(pHouse, task, pNomadCy, taskPrio, anchorCell);
					}
				}
			}

			if (task.Posture == static_cast<uint8_t>(V2Posture::HoldOrSpecial) && !task.MemberUids.empty())
			{
				const bool offHomeColony = task.TargetGroundZone > 1 && task.TargetGroundZone != homeZone;
				ZoneBuildDirective dir {};
				dir.TaskId = task.TaskId;
				dir.TargetNodeId = task.TargetNodeId;
				dir.Kind = V2BuildDirectiveKind::ExpandBase;
				dir.Priority = offHomeColony ? 4u : 2u;
				dir.AnchorCell = anchorCell;
				dir.GroundZone = task.TargetGroundZone;
				dir.CreatedFrame = Unsorted::CurrentFrame;
				dir.UntilFrame = Unsorted::CurrentFrame + 3600;
				dir.BuildingsWanted = offHomeColony ? 6u : 2u;
				SetZoneBuildDirective(pHouse, dir);
			}

			break;
		}
		case V2PrimitiveId::AirStrikeZone:
		{
			std::unordered_map<DWORD, int32_t> damageAssigned;
			const bool alphaSnipe = task.Posture == static_cast<uint8_t>(V2Posture::Aggressive);
			const bool nodeHasEnemyAir = task.TargetNodeId < graph.NodeCount
				&& graph.NodeStats[task.TargetNodeId].EnemyAirVal > 0;
			const bool capPatrol = task.Posture == static_cast<uint8_t>(V2Posture::HoldOrSpecial)
				&& (task.TargetNodeId == 0u || nodeHasEnemyAir);
			const bool aaCautious = task.Posture == static_cast<uint8_t>(V2Posture::Cautious);
			const bool hasPoweredDefs = !capPatrol
				&& HasKnownHostilePoweredDefensesNearV2(pHouse, anchorCell, 22);

			auto pickAirStrikeTarget = [&](bool skipSaturated, bool strictZeroAA) -> TechnoClass*
			{
				TechnoClass* pBest = nullptr;
				int32_t bestScore = INT32_MIN;
				DWORD bestUid = 0u;

				for (auto const pTech : TechnoClass::Array)
				{
					if (!pTech || !pTech->IsAlive || pTech->InLimbo || !pTech->Owner || !IsHostileHouse(pHouse, pTech->Owner))
						continue;

					auto const pType = pTech->GetTechnoType();
					const bool isBuilding = pTech->WhatAmI() == AbstractType::Building;

					if (!pType || pType->Immune)
						continue;

					if (pType->Insignificant && !(isBuilding && static_cast<const BuildingTypeClass*>(pType)->Capturable))
						continue;

					if (isBuilding && static_cast<const BuildingTypeClass*>(pType)->InvisibleInGame)
						continue;

					if (capPatrol && !pTech->IsInAir())
						continue;

					if (!capPatrol && pTech->IsInAir())
						continue;

					const bool isHarvUnit = !isBuilding && pTech->WhatAmI() == AbstractType::Unit
						&& IsHarvesterUnit(static_cast<const FootClass*>(pTech));
					const bool isSurfaceNavalSiege = !isBuilding && !isHarvUnit && IsSurfaceNavalSiegeShipV2(pType);
					const CellStruct tc = pTech->GetMapCoords();
					const int maxRange = isSurfaceNavalSiege ? 28 : (isHarvUnit ? 20 : 18);

					if (ManhattanDist(tc, anchorCell) > maxRange)
						continue;

					if (isBuilding && !IsEnemyBuildingKnownToV2(pHouse, static_cast<const BuildingClass*>(pTech)))
						continue;

					if ((isHarvUnit || isSurfaceNavalSiege) && !IsCellKnownToV2(pHouse, tc))
						continue;

					if (!isBuilding && !isHarvUnit && !isSurfaceNavalSiege && !IsCellInSightOfV2(pHouse, tc))
						continue;

					if (!isBuilding && IsHostileTechnoHiddenV2(pHouse, pTech))
						continue;

					if (skipSaturated)
					{
						auto const it = damageAssigned.find(pTech->UniqueID);

						if (it != damageAssigned.end() && it->second >= pTech->Health + pTech->Health / 4)
							continue;
					}

					const int aaRisk = NeuralAIv1Muscles::AirStrikeRiskAt(pHouse, tc);

					if (strictZeroAA && aaRisk > 0)
						continue;

					int32_t score = UnitValueEstimate(pType);

					if (isBuilding)
					{
						auto const pBT = static_cast<const BuildingTypeClass*>(pType);

						if (pBT->ToProtect)
							score += 8000;
						else if (pBT->ConstructionYard)
							score += 6000;
						else if (pBT->SuperWeapon != -1)
							score += 5500;
						else if (pBT->PowerBonus > pBT->PowerDrain)
							score += (hasPoweredDefs && !pBT->IsBaseDefense) ? 5600 : 4000;
						else if (pBT->Factory != AbstractType::None)
							score += 3500;
						else if (pBT->Refinery || pBT->ResourceDestination || pBT->ProduceCashAmount > 0)
							score += 3000;
					}
					else if (isSurfaceNavalSiege)
					{
						const bool nearHomeBase = homeCell != CellStruct::Empty && ManhattanDist(tc, homeCell) <= 34;
						score += nearHomeBase ? 7000 : 5500;
					}
					else if (isHarvUnit)
					{
						score += 2800;

						if (CountKnownEnemyAANearCellV2(pHouse, tc, 12) <= 1)
							score += 2400;
					}

					// Penalize dense AA coverage so sorties favor exposed high-value targets in the chosen node
					score -= aaRisk * (alphaSnipe ? 6 : (aaCautious ? 36 : 16));
					score -= ManhattanDist(tc, anchorCell) * 16;

					if (!pBest || score > bestScore || (score == bestScore && pTech->UniqueID < bestUid))
					{
						pBest = pTech;
						bestScore = score;
						bestUid = pTech->UniqueID;
					}
				}

				return pBest;
			};

			TechnoClass* pPrimary = pickAirStrikeTarget(false, aaCautious);

			if (!pPrimary && aaCautious)
				pPrimary = pickAirStrikeTarget(false, false);

			for (auto const& r : recruits)
			{
				if (auto* const pAir = abstract_cast<AircraftClass*>(r.Foot))
				{
					if (capPatrol && !pPrimary)
					{
						NeuralAIv1Muscles::AssignAirPatrolAround(pHouse, pAir, anchorCell);
						continue;
					}

					TechnoClass* pTarget = alphaSnipe ? pPrimary : pickAirStrikeTarget(true, aaCautious);

					if (!pTarget && aaCautious && !alphaSnipe)
						pTarget = pickAirStrikeTarget(true, false);

					if (!pTarget)
						pTarget = pPrimary;

					if (pTarget)
					{
						NeuralAIv1Muscles::OrderAircraftAttack(pAir, pTarget);
						damageAssigned[pTarget->UniqueID] += NeuralAIv1Muscles::AirSortieDamageVs(pAir, pTarget);
						task.FocusTargetUid = pTarget->UniqueID;
					}
					else
					{
						NeuralAIv1Muscles::WaitOnAirPad(pHouse, pAir);
					}

					continue;
				}

				if (!IsFlyerFootV2(r.Foot))
					continue;

				TechnoClass* pTarget = alphaSnipe ? pPrimary : pickAirStrikeTarget(true, aaCautious);

				if (!pTarget && aaCautious && !alphaSnipe)
					pTarget = pickAirStrikeTarget(true, false);

				if (!pTarget)
					pTarget = pPrimary;

				if (pTarget)
				{
					V2SyncArchiveTarget(r.Foot, pTarget->GetMapCoords());
					NeuralAIv1Muscles::OrderFootAttack(r.Foot, pTarget);
					damageAssigned[pTarget->UniqueID] += 250;
					task.FocusTargetUid = pTarget->UniqueID;
				}
				else if (CellClass* const pAirGoal = MapClass::Instance.TryGetCellAt(anchorCell))
				{
					V2SyncArchiveTarget(r.Foot, anchorCell);
					NeuralAIv1Muscles::OrderFootToAttackMove(r.Foot, pAirGoal);
				}
			}

			task.State = V2TaskState::Executing;
			break;
		}
		case V2PrimitiveId::NavalStrikeZone:
		{
			TechnoClass* pNavalEnemy = nullptr;
			int32_t bestNavalScore = INT32_MIN;
			DWORD bestNavalUid = 0u;

			for (auto const pTech : TechnoClass::Array)
			{
				if (!pTech || !pTech->IsAlive || pTech->InLimbo || !IsHostileHouse(pHouse, pTech->Owner))
					continue;

				const CellStruct tc = pTech->GetMapCoords();

				if (ManhattanDist(tc, anchorCell) > 20)
					continue;

				bool isNavalAsset = false;

				if (pTech->WhatAmI() == AbstractType::Unit)
				{
					auto const pU = static_cast<const UnitClass*>(pTech);

					if (pU->Type && pU->Type->Naval && !IsHostileTechnoHiddenV2(pHouse, pU) && IsCellKnownToV2(pHouse, tc))
						isNavalAsset = true;
				}
				else if (pTech->WhatAmI() == AbstractType::Building)
				{
					auto const pB = static_cast<const BuildingClass*>(pTech);

					if (pB->Type && pB->Type->Naval && IsEnemyBuildingKnownToV2(pHouse, pB))
						isNavalAsset = true;
				}

				if (!isNavalAsset)
					continue;

				int32_t sc = UnitValueEstimate(pTech->GetTechnoType()) - ManhattanDist(tc, anchorCell) * 24;

				if (pTech->WhatAmI() == AbstractType::Building)
					sc += 1500;

				if (!pNavalEnemy || sc > bestNavalScore || (sc == bestNavalScore && pTech->UniqueID < bestNavalUid))
				{
					pNavalEnemy = pTech;
					bestNavalScore = sc;
					bestNavalUid = pTech->UniqueID;
				}
			}

			if (pNavalEnemy)
				task.FocusTargetUid = pNavalEnemy->UniqueID;

			for (auto const& r : recruits)
			{
				CellStruct seaLaneBridge = CellStruct::Empty;
				bool isSeaLane = false;

				if (NeuralAIv1Muscles::PickBridgeDemolitionForUnitV2(pHouse, r.Foot, seaLaneBridge, isSeaLane) && isSeaLane)
				{
					if (CellClass* const pBridgeCell = MapClass::Instance.TryGetCellAt(seaLaneBridge))
					{
						V2SyncArchiveTarget(r.Foot, seaLaneBridge);
						NeuralAIv1Muscles::OrderFootAttack(r.Foot, pBridgeCell);
						continue;
					}
				}

				BuildingClass* const pCoastalBld = FindNearestDamageableEnemyBuildingV2(pHouse, r.Foot, anchorCell, 18);

				if (pCoastalBld && r.RoleId == static_cast<uint8_t>(V2RoleId::NavalSiege))
				{
					task.FocusTargetUid = pCoastalBld->UniqueID;
					V2SyncArchiveTarget(r.Foot, pCoastalBld->GetMapCoords());
					NeuralAIv1Muscles::OrderFootAttack(r.Foot, pCoastalBld);
					continue;
				}

				if (pNavalEnemy)
				{
					V2SyncArchiveTarget(r.Foot, pNavalEnemy->GetMapCoords());
					NeuralAIv1Muscles::OrderFootAttack(r.Foot, pNavalEnemy);
					continue;
				}

				if (pCoastalBld)
				{
					task.FocusTargetUid = pCoastalBld->UniqueID;
					V2SyncArchiveTarget(r.Foot, pCoastalBld->GetMapCoords());
					NeuralAIv1Muscles::OrderFootAttack(r.Foot, pCoastalBld);
					continue;
				}

				if (CellClass* const pNavalCell = NeuralAIv1Muscles::NearestReachableNavalCell(r.Foot, anchorCell))
				{
					SetUnitLeaseRouteHop(pHouse, r.Foot->UniqueID, pNavalCell->MapCoords);
					V2SyncArchiveTarget(r.Foot, pNavalCell->MapCoords);
					NeuralAIv1Muscles::OrderFootToAttackMove(r.Foot, pNavalCell);
				}
			}

			break;
		}
		case V2PrimitiveId::SpecOpsZone:
		{
			std::vector<DWORD> assignedCapUids = CollectClaimedCapturableUidsV2(pHouse, pState, 0u);
			BuildingClass* const pSpecTarget = FindSpecOpsBuildingInNode(pHouse, anchorCell, task.Posture, &assignedCapUids);
			BuildingClass* pFallbackTarget = pSpecTarget
				? pSpecTarget
				: FindSpecOpsBuildingInNode(pHouse, anchorCell, task.Posture);

			if (!pFallbackTarget && task.Posture != static_cast<uint8_t>(V2Posture::Standard))
			{
				for (auto const& r : recruits)
				{
					auto const* const pInfCand = abstract_cast<const InfantryClass*>(r.Foot);

					if (pInfCand && pInfCand->Type && pInfCand->Type->Engineer)
					{
						pFallbackTarget = FindSpecOpsBuildingInNode(pHouse, anchorCell,
							static_cast<uint8_t>(V2Posture::Standard), &assignedCapUids);

						if (!pFallbackTarget)
							pFallbackTarget = FindSpecOpsBuildingInNode(pHouse, anchorCell, static_cast<uint8_t>(V2Posture::Standard));

						break;
					}
				}
			}

			if (pFallbackTarget)
				task.FocusTargetUid = pFallbackTarget->UniqueID;

			for (auto const& r : recruits)
			{
				if (IsLoadedAssaultTransportV2(pHouse, r.Foot))
				{
					IssueMemberGroundOrTransportOrder(pHouse, task, r.Foot,
						pFallbackTarget ? pFallbackTarget->GetMapCoords() : anchorCell, true, false);
					continue;
				}

				if (r.RoleId == static_cast<uint8_t>(V2RoleId::SpecOpsEngSpy))
				{
					if (auto* const pInf = abstract_cast<InfantryClass*>(r.Foot))
					{
						if (DispatchSpecOpsInfantryByCapability(pHouse, task, pInf, anchorCell, pFallbackTarget, true, &assignedCapUids))
							continue;

						// Unarmed Engineers/Spies heading to a still-shrouded neutral tech landmark must move safely (not AttackMove)
						if (pInf->Type && (pInf->Type->Engineer || (pInf->Type->Infiltrate && pInf->Type->Agent)))
						{
							const CellStruct fallbackGoal = pFallbackTarget ? pFallbackTarget->GetMapCoords() : anchorCell;
							const CellStruct infCell = pInf->GetMapCoords();
							const int infZ = MapClass::Instance.GetMovementZoneType(infCell, MovementZone::Normal, pInf->OnBridge);
							CellStruct resolvedFallback = fallbackGoal;
							const int goalZ = pFallbackTarget
								? BuildingGroundZoneV2(pFallbackTarget)
								: ResolveGroundZoneNearV2(fallbackGoal, resolvedFallback);

							if (!IsSelfWaterCrosser(pInf->Type) && infZ > 1 && goalZ > 1 && infZ != goalZ)
							{
								const CellStruct crossGoal = (!pFallbackTarget
									&& MapClass::Instance.GetMovementZoneType(fallbackGoal, MovementZone::Normal, false) <= 1)
									? resolvedFallback
									: fallbackGoal;
								const int passSize = std::max(1, static_cast<int>(pInf->Type->TechnoTypeClass::Size));

								if (!NeuralAIv1Muscles::CanHouseCarryWithOwnedTransport(pHouse, pInf->Type, infCell, crossGoal))
									NeuralAIv1Muscles::NoteCommanderWaterDemandForV2(pHouse, infCell, crossGoal, passSize, passSize);

								const bool canCarryNow = NeuralAIv1Muscles::CanHouseCarryNow(pHouse, pInf->Type, infCell, crossGoal);

								if (canCarryNow
									&& NeuralAIv1Muscles::RequestCommanderTransport(pHouse, pInf, crossGoal,
										task.TaskId, task.TargetNodeId, task.Posture, task.FocusTargetUid))
								{
									const int32_t neededDur = std::min<int32_t>(10800, (Unsorted::CurrentFrame - task.CreatedFrame) + 3600);

									if (neededDur > task.MaxDurationFrames)
										task.MaxDurationFrames = neededDur;

									SetUnitLeaseMode(pHouse, pInf->UniqueID, V2LeaseMode::TransportOp,
										V2TaskPriority::TransportOp, crossGoal);
								}
								else
								{
									NeuralAIv1Muscles::NoteCommanderWaterDemandForV2(pHouse, infCell, crossGoal, passSize, passSize);

									if (pInf->MegaMission == Mission::AttackMove)
										pInf->ClearMegaMissionData();

									pInf->SetDestination(nullptr, true);

									if (pInf->CurrentMission != Mission::Guard && pInf->CurrentMission != Mission::Area_Guard)
										pInf->QueueMission(Mission::Guard, false);

									if (!canCarryNow)
									{
										DetachUnitFromTask(pHouse, pInf->UniqueID, task.TaskId);
										std::erase(task.MemberUids, pInf->UniqueID);
									}
								}

								continue;
							}

							IssueMemberGroundOrTransportOrder(pHouse, task, r.Foot, fallbackGoal, true, false);
							continue;
						}
					}

					if (pFallbackTarget)
					{
						const int footZ = MapClass::Instance.GetMovementZoneType(r.Foot->GetMapCoords(), MovementZone::Normal, r.Foot->OnBridge);
						const int bldZ = BuildingGroundZoneV2(pFallbackTarget);
						const bool sameLandFallback = IsSelfWaterCrosser(r.Foot->GetTechnoType())
							|| footZ <= 1 || bldZ <= 1 || footZ == bldZ
							|| BuildingMatchesFootGroundV2(pHouse, r.Foot, pFallbackTarget, footZ);

						if (sameLandFallback)
						{
							NeuralAIv1Muscles::OrderFootAttack(r.Foot, pFallbackTarget);
							continue;
						}
					}
				}

				IssueMemberGroundOrTransportOrder(pHouse, task, r.Foot,
					pFallbackTarget ? pFallbackTarget->GetMapCoords() : anchorCell, false, false);
			}

			break;
		}
		case V2PrimitiveId::ExpandOrFortifyZone:
		{
			ZoneBuildDirective dir {};
			dir.TaskId = task.TaskId;
			dir.TargetNodeId = task.TargetNodeId;
			dir.AnchorCell = anchorCell;
			dir.GroundZone = task.TargetGroundZone;
			dir.CreatedFrame = Unsorted::CurrentFrame;
			const bool isOffHomeIsland = task.TargetGroundZone > 1 && task.TargetGroundZone != homeZone;
			dir.UntilFrame = Unsorted::CurrentFrame + (isOffHomeIsland ? 3600 : 1800);
			const bool isOreTarget = (graph.NodeMeta[task.TargetNodeId].AnchorFlags & AnchorOreField) != 0u
				|| graph.NodeStats[task.TargetNodeId].FogFairOreVal > 0;
			dir.Priority = isOffHomeIsland ? 4u : (isOreTarget ? 3u : 2u);

			if (isOreTarget && anchorCell != CellStruct::Empty)
				NeuralAIv1Muscles::PublishTeamExpansionSiteForV2(pHouse, anchorCell);

			if (task.Posture == static_cast<uint8_t>(V2Posture::Standard))
			{
				dir.Kind = V2BuildDirectiveKind::ExpandBase;
				dir.BuildingsWanted = isOffHomeIsland ? 6u : (isOreTarget ? 2u : 1u);
			}
			else if (task.Posture == static_cast<uint8_t>(V2Posture::Aggressive))
			{
				dir.Kind = V2BuildDirectiveKind::ForwardFactory;
				dir.BuildingsWanted = 1u;
			}
			else if (task.Posture == static_cast<uint8_t>(V2Posture::Cautious))
			{
				const bool needsAA = graph.NodeStats[task.TargetNodeId].EnemyAirVal > graph.NodeStats[task.TargetNodeId].OwnAADefVal;
				dir.Kind = needsAA ? V2BuildDirectiveKind::FortifyAA : V2BuildDirectiveKind::FortifyGround;
				dir.BuildingsWanted = 2u;
			}
			else
			{
				const bool isNavalNode = graph.NodeMeta[task.TargetNodeId].WaterZone > 0
					&& (graph.NodeMeta[task.TargetNodeId].AnchorFlags & AnchorNavalOrIsland) != 0u;
				dir.Kind = isNavalNode ? V2BuildDirectiveKind::NavalYard : V2BuildDirectiveKind::ForwardRepair;
				dir.BuildingsWanted = 1u;
			}

			SetZoneBuildDirective(pHouse, dir);

			bool hasRecruitedDeployer = false;

			for (auto const& r : recruits)
			{
				if (IsDeployerVehicle(r.Foot))
				{
					hasRecruitedDeployer = true;
					auto const pUnitMcv = static_cast<UnitClass*>(r.Foot);
					const CellStruct deploySpot = FindValidMcvDeployCellNearV2(pHouse, r.Foot, anchorCell);

					if (IsWaterBuildingDeployerV2(r.Foot) && IsSelfWaterCrosser(pUnitMcv->Type))
					{
						if (deploySpot != CellStruct::Empty)
						{
							task.MaxDurationFrames = 7200;
							SetUnitLeaseMode(pHouse, r.Foot->UniqueID, V2LeaseMode::EnterOrDeploy, taskPrio, deploySpot);
							GuideAndDeployMcvOnSameLandmassV2(pHouse, pUnitMcv, anchorCell, task.TaskId, task.TargetNodeId);
						}
					}
					else
					{
						const int mcvZone = MapClass::Instance.GetMovementZoneType(r.Foot->GetMapCoords(), MovementZone::Normal, r.Foot->OnBridge);
						CellStruct resolvedTargetCell = anchorCell;
						const int resolvedTargetZone = (task.TargetGroundZone > 1)
							? task.TargetGroundZone
							: ResolveGroundZoneNearV2(anchorCell, resolvedTargetCell);

						if (resolvedTargetZone > 1 && mcvZone != resolvedTargetZone)
						{
							task.MaxDurationFrames = 7200;
							const CellStruct crossGoal = (deploySpot != CellStruct::Empty
								&& MapClass::Instance.GetMovementZoneType(deploySpot, MovementZone::Normal, false) == resolvedTargetZone)
								? deploySpot
								: resolvedTargetCell;
							SetUnitLeaseMode(pHouse, r.Foot->UniqueID, V2LeaseMode::EnterOrDeploy, taskPrio, crossGoal);
							IssueMemberGroundOrTransportOrder(pHouse, task, r.Foot, crossGoal, true, false);
						}
						else if (deploySpot != CellStruct::Empty)
						{
							task.MaxDurationFrames = 7200;
							SetUnitLeaseMode(pHouse, r.Foot->UniqueID, V2LeaseMode::EnterOrDeploy, taskPrio, deploySpot);
							GuideAndDeployMcvOnSameLandmassV2(pHouse, pUnitMcv, anchorCell, task.TaskId, task.TargetNodeId);
						}
					}
				}
				else
				{
					IssueMemberGroundOrTransportOrder(pHouse, task, r.Foot, anchorCell, false, false);
				}
			}

			// Neural-demand nomadic ConYard hop (MCVRedeploy=yes): only fold a spare established duplicate
			// ConYard when explicitly requested via HoldOrSpecial posture, so ordinary ExpandOrFortify
			// directives never fold a working ConYard as a side effect.
			const bool activeEnemyCore = task.TargetNodeId < graph.NodeCount
				&& (graph.NodeMeta[task.TargetNodeId].AnchorFlags & AnchorEnemyBase) != 0u
				&& graph.NodeStats[task.TargetNodeId].EnemyBuildingCost > 0;

			if (!hasRecruitedDeployer && !activeEnemyCore
				&& task.Posture == static_cast<uint8_t>(V2Posture::HoldOrSpecial))
			{
				if (BuildingClass* const pNomadCy = FindPackableNomadConYardV2(pHouse, pState, graph, anchorCell, task.TargetGroundZone, true))
				{
					if (UndeployConYardToMcvV2(pNomadCy, anchorCell))
					{
						pState->LastNomadPackFrame = Unsorted::CurrentFrame;
						task.MaxDurationFrames = 7200;
						AttachPackingBuildingToTask(pHouse, task, pNomadCy, taskPrio, anchorCell);
					}
				}
			}

			task.State = task.MemberUids.empty() ? V2TaskState::Executing : V2TaskState::Moving;
			break;
		}
		case V2PrimitiveId::SuperweaponStrikeZone:
		{
			if (!DispatchSuperweaponStrike(pHouse, task, graph))
			{
				ReleaseAllTaskMembers(pHouse, task);
				RecordEmptyTacticalOrderV2(pHouse, graph, primitive, inOutAction.TargetNodeId, V2EmptyOrderReason::SuperweaponDispatchFailed);
				return V2TaskNone;
			}

			break;
		}
		default:
			ReleaseAllTaskMembers(pHouse, task);
			RecordEmptyTacticalOrderV2(pHouse, graph, primitive, inOutAction.TargetNodeId, V2EmptyOrderReason::UnknownPrimitive);
			return V2TaskNone;
		}

		if (PrimitiveRequiresUnits(primitive) && task.MemberUids.empty())
		{
			RecordEmptyTacticalOrderV2(pHouse, graph, primitive, inOutAction.TargetNodeId, V2EmptyOrderReason::AllMembersDetachedInDispatch);
			return V2TaskNone;
		}

		// Replace any duplicate 0-unit ExpandOrFortifyZone task on the same node in-place instead of flooding ActiveTasks
		if (primitive == V2PrimitiveId::ExpandOrFortifyZone && task.MemberUids.empty())
		{
			for (size_t i = 0; i < pState->ActiveTasks.size(); ++i)
			{
				auto& existing = pState->ActiveTasks[i];

				if (existing.Primitive == V2PrimitiveId::ExpandOrFortifyZone
					&& existing.TargetNodeId == inOutAction.TargetNodeId
					&& existing.MemberUids.empty())
				{
					TerminateTask(pHouse, existing, V2TaskState::Completed, OutcomePartial);
					pState->ActiveTasks.erase(pState->ActiveTasks.begin() + static_cast<ptrdiff_t>(i));
					break;
				}
			}
		}

		EnforceActiveTaskCapacity(pHouse, *pState, graph);

		if (task.Primitive == V2PrimitiveId::AttackZone
			|| task.Primitive == V2PrimitiveId::HarassEcoZone
			|| task.Primitive == V2PrimitiveId::AmphibiousOrAirborneAssaultZone
			|| task.Primitive == V2PrimitiveId::AirStrikeZone
			|| task.Primitive == V2PrimitiveId::NavalStrikeZone)
		{
			const int coalTarget = NeuralAIv1Muscles::GetCoalitionTargetHouseForV2(pHouse);

			if (coalTarget >= 0 && anchorCell != CellStruct::Empty)
			{
				bool hitsCoalTarget = false;

				for (auto const pBld : BuildingClass::Array)
				{
					if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Owner || pBld->Owner->ArrayIndex != coalTarget)
						continue;

					if (IsEnemyBuildingKnownToV2(pHouse, pBld) && ManhattanDist(pBld->GetMapCoords(), anchorCell) <= 22)
					{
						hitsCoalTarget = true;
						break;
					}
				}

				if (!hitsCoalTarget)
				{
					for (auto const pFoot : FootClass::Array)
					{
						if (!pFoot || !pFoot->IsAlive || pFoot->InLimbo || !pFoot->Owner || pFoot->Owner->ArrayIndex != coalTarget)
							continue;

						if (IsCellKnownToV2(pHouse, pFoot->GetMapCoords())
							&& ManhattanDist(pFoot->GetMapCoords(), anchorCell) <= 22)
						{
							hitsCoalTarget = true;
							break;
						}
					}
				}

				if (hitsCoalTarget)
					NeuralAIv1Muscles::NoteCoalitionWaveForV2(pHouse, coalTarget);
			}
		}

		inOutAction.IssuedTaskId = task.TaskId;
		pState->ActiveTasks.push_back(std::move(task));
		return inOutAction.IssuedTaskId;
	}

	void ResetPrimitivesSuperweaponState() noexcept
	{
		for (auto& houseRow : g_SwFailCooldownUntil)
			houseRow.fill(0);

		ResetPrimitivesDiagnosticAndSafetyTimers(-1);
	}

	namespace
	{
		uint8_t RemapNodeIdByAnchorV2(const V2SpatialGraph& graph, CellStruct anchorCell,
			int32_t groundZone, uint8_t currentId) noexcept
		{
			if (anchorCell == CellStruct::Empty || graph.NodeCount == 0u)
				return currentId;

			uint8_t bestNode = currentId;
			int bestScore = INT32_MAX;

			for (uint8_t ni = 0u; ni < graph.NodeCount; ++ni)
			{
				const CellStruct nc = SafeNodeCell(graph, ni);

				if (nc == CellStruct::Empty)
					continue;

				const int d = ManhattanDist(nc, anchorCell);

				if (d > 24)
					continue;

				const int nz = graph.NodeMeta[ni].GroundZone;
				const bool zoneMismatch = groundZone > 1 && nz > 1 && nz != groundZone;
				const int sc = d + (zoneMismatch ? 40 : 0);

				if (sc < bestScore || (sc == bestScore && ni == currentId))
				{
					bestScore = sc;
					bestNode = ni;
				}
			}

			return bestNode;
		}

		CellStruct ResolveUnitNextRouteGoalV2(const V2TacticalTask& task, CellStruct unitCell,
			uint8_t& outCursorIdx) noexcept
		{
			const size_t nWp = task.RouteWaypoints.size();

			if (nWp == 0u || task.AnchorCell == CellStruct::Empty)
			{
				outCursorIdx = 0u;
				return task.AnchorCell;
			}

			size_t bestIdx = nWp;
			int bestDist = ManhattanDist(unitCell, task.AnchorCell);

			for (size_t i = 0u; i < nWp; ++i)
			{
				const CellStruct wp = task.RouteWaypoints[i];

				if (wp == CellStruct::Empty)
					continue;

				const int d = ManhattanDist(unitCell, wp);

				if (d <= bestDist)
				{
					bestDist = d;
					bestIdx = i;
				}
			}

			if (bestIdx >= nWp)
			{
				outCursorIdx = static_cast<uint8_t>(nWp);
				return task.AnchorCell;
			}

			size_t targetIdx = bestIdx;

			while (targetIdx < nWp
				&& task.RouteWaypoints[targetIdx] != CellStruct::Empty
				&& ManhattanDist(unitCell, task.RouteWaypoints[targetIdx]) <= 7)
			{
				++targetIdx;
			}

			if (targetIdx == bestIdx)
			{
				const CellStruct curWp = task.RouteWaypoints[bestIdx];
				const CellStruct nextPt = (bestIdx + 1u < nWp && task.RouteWaypoints[bestIdx + 1u] != CellStruct::Empty)
					? task.RouteWaypoints[bestIdx + 1u]
					: task.AnchorCell;

				if (nextPt != CellStruct::Empty
					&& ManhattanDist(unitCell, nextPt) < ManhattanDist(curWp, nextPt))
				{
					targetIdx = bestIdx + 1u;
				}
			}

			outCursorIdx = static_cast<uint8_t>(std::min<size_t>(targetIdx, 255u));

			if (targetIdx >= nWp || task.RouteWaypoints[targetIdx] == CellStruct::Empty)
				return task.AnchorCell;

			return task.RouteWaypoints[targetIdx];
		}
	}

	void TickAllActiveTasks(HouseClass* pHouse, const V2SpatialGraph& graph) noexcept
	{
		auto* const pState = GetHouseTaskState(pHouse);

		if (!pState)
			return;

		// Remap active tasks, unit leases, and ZoneBuildDirectives by AnchorCell before reading shifted NodeStats
		if (graph.NodeCount > 0u)
		{
			for (auto& d : pState->BuildDirectives)
			{
				if (d.Kind != V2BuildDirectiveKind::None && d.AnchorCell != CellStruct::Empty)
					d.TargetNodeId = RemapNodeIdByAnchorV2(graph, d.AnchorCell, d.GroundZone, d.TargetNodeId);
			}

			for (auto& task : pState->ActiveTasks)
			{
				if (task.State == V2TaskState::Completed || task.State == V2TaskState::Aborted)
					continue;

				if (task.AnchorCell != CellStruct::Empty)
				{
					task.TargetNodeId = RemapNodeIdByAnchorV2(graph, task.AnchorCell, task.TargetGroundZone, task.TargetNodeId);

					for (const DWORD uid : task.MemberUids)
					{
						if (auto* const pLease = FindUnitLease(*pState, uid))
							pLease->TargetNodeId = task.TargetNodeId;
					}
				}
			}
		}

		ClearSpatialActiveTaskPresence(pHouse);
		PruneExpiredBuildDirectives(pHouse);

		const int32_t now = Unsorted::CurrentFrame;

		if (g_McvTimerMatchSerial != graph.MatchSerial)
		{
			g_McvTimerMatchSerial = graph.MatchSerial;
			g_McvUndeployedSinceFrame.clear();
			g_LoadedTransIdleSinceFrame.clear();
			g_DefendQuietSinceFrame.clear();
		}
		std::unordered_map<DWORD, FootClass*> liveFoots;

		if (!pState->ActiveTasks.empty())
		{
			for (auto const pFoot : FootClass::Array)
			{
				if (pFoot && pFoot->Owner == pHouse && pFoot->IsAlive && pFoot->Health > 0)
					liveFoots[pFoot->UniqueID] = pFoot;
			}
		}

		const bool runUrbanTopupThisTick = (now < pState->LastUrbanTopupFrame || now - pState->LastUrbanTopupFrame >= 45);

		if (runUrbanTopupThisTick)
			pState->LastUrbanTopupFrame = now;

		for (auto& task : pState->ActiveTasks)
		{
			if (task.State == V2TaskState::Completed || task.State == V2TaskState::Aborted)
				continue;

			if (task.AnchorCell != CellStruct::Empty && graph.NodeCount > 0u)
			{
				task.TargetNodeId = RemapNodeIdByAnchorV2(graph, task.AnchorCell, task.TargetGroundZone, task.TargetNodeId);
			}
			else if (task.TargetNodeId < graph.NodeCount)
			{
				const CellStruct freshAnchor = SafeNodeCell(graph, task.TargetNodeId);

				if (freshAnchor != CellStruct::Empty)
				{
					task.AnchorCell = freshAnchor;
					task.TargetGroundZone = graph.NodeMeta[task.TargetNodeId].GroundZone;
				}
			}

			// Self-heal orphaned TransportOp leases and stale V2LeaseFlag_InRepairDetour flags before pruning
			for (const DWORD uid : task.MemberUids)
			{
				if (auto* const pLease = FindUnitLease(*pState, uid))
				{
					if (pLease->Mode == V2LeaseMode::TransportOp
						&& !NeuralAIv1Muscles::IsFootInTransportOp(pHouse, uid))
					{
						pLease->Mode = V2LeaseMode::Transit;
						pLease->Priority = V2TaskPriority::RoutineTask;
						pLease->RouteHopCell = CellStruct::Empty;
					}

					if ((pLease->Flags & V2LeaseFlag_InRepairDetour) != 0u
						&& !NeuralAIv1Muscles::IsFootOnRepairTrip(pHouse, uid))
					{
						pLease->Flags &= static_cast<uint8_t>(~V2LeaseFlag_InRepairDetour);
					}
				}
			}

			// Prune dead members while preserving units inside transports or deployed buildings
			int32_t aliveCount = 0;
			int32_t inZoneCount = 0;
			int32_t inTransitCount = 0;
			int32_t airStillFlying = 0;
			int32_t aliveDeployerCount = 0;
			int32_t commitPower = 0;
			int32_t minMemberDist = INT32_MAX;
			int32_t nearStagingCount = 0;
			bool stagingEngaged = false;
			int32_t homeZoneWaitingConYardMcvs = 0;
			int32_t totalNonMcvMembers = 0;
			const int tickHomeZone = graph.NodeCount > 0u ? graph.NodeMeta[0].GroundZone : -1;
			bool anyActiveProgress = false;
			bool specHasEngineer = false;
			bool specHasSpy = false;
			bool specHasHijacker = false;
			bool specHasArmedOrC4 = false;

			auto isPackingBuildingMember = [&](DWORD uid) -> bool
			{
				auto const itTrace = pState->Leases.DeployTraces.find(uid);
				return itTrace != pState->Leases.DeployTraces.end()
					&& itTrace->second.PrevType != nullptr
					&& itTrace->second.PrevType->WhatAmI() == AbstractType::BuildingType
					&& now >= itTrace->second.LastFrame
					&& (now - itTrace->second.LastFrame) <= 300;
			};

			std::erase_if(task.MemberUids, [&](DWORD uid)
			{
				auto const it = liveFoots.find(uid);

				if (it == liveFoots.end())
				{
					auto const* const pLease = FindUnitLeaseConst(*pState, uid);

					if ((pLease && pLease->Mode == V2LeaseMode::TransportOp) || isPackingBuildingMember(uid))
						return false;

					if (pLease && pLease->CommitValue > 0)
						task.ValueLost += pLease->CommitValue;

					pState->Leases.UnitLeases.erase(uid);
					return true;
				}

				return false;
			});

			std::vector<DWORD> emptyTransportsToDetach;
			std::vector<CellStruct> unloadedDropSpots;
			std::vector<DWORD> tickAssignedCapUids = (task.Primitive == V2PrimitiveId::SpecOpsZone)
				? CollectClaimedCapturableUidsV2(pHouse, pState, 0u)
				: std::vector<DWORD> {};

			const std::vector<DWORD> memberSnapshot = task.MemberUids;

			for (const DWORD uid : memberSnapshot)
			{
				auto const it = liveFoots.find(uid);

				if (it == liveFoots.end())
				{
					++inTransitCount;

					if (isPackingBuildingMember(uid))
						++aliveDeployerCount;

					continue;
				}

				FootClass* const pFoot = it->second;
				++aliveCount;
				commitPower += UnitValueEstimate(pFoot->GetTechnoType());

				auto* const pLease = FindUnitLease(*pState, uid);

				if (!pLease)
					continue;

				pLease->AnchorCell = task.AnchorCell;

				if (pLease->Mode == V2LeaseMode::TransportOp || (pLease->Flags & V2LeaseFlag_InRepairDetour) != 0u)
				{
					++inTransitCount;

					if (pLease->Mode == V2LeaseMode::TransportOp
						&& !pFoot->InLimbo && !pFoot->Transporter
						&& tickHomeZone > 1
						&& task.TargetGroundZone > 1
						&& task.TargetGroundZone != tickHomeZone
						&& IsDeployerVehicle(pFoot))
					{
						auto const pU = static_cast<const UnitClass*>(pFoot);

						if (pU->Type && pU->Type->DeploysInto && pU->Type->DeploysInto->ConstructionYard
							&& MapClass::Instance.GetMovementZoneType(pFoot->GetMapCoords(), MovementZone::Normal, pFoot->OnBridge) == tickHomeZone)
						{
							++homeZoneWaitingConYardMcvs;
						}
					}
					else
					{
						++totalNonMcvMembers;
					}

					continue;
				}

				if (pFoot->InLimbo)
				{
					++inTransitCount;
					++totalNonMcvMembers;
					continue;
				}

				if (IsDeployerVehicle(pFoot))
				{
					auto const pU = static_cast<const UnitClass*>(pFoot);

					if (pU->Type && pU->Type->DeploysInto && pU->Type->DeploysInto->ConstructionYard
						&& !pFoot->Transporter
						&& tickHomeZone > 1
						&& task.TargetGroundZone > 1
						&& task.TargetGroundZone != tickHomeZone
						&& MapClass::Instance.GetMovementZoneType(pFoot->GetMapCoords(), MovementZone::Normal, pFoot->OnBridge) == tickHomeZone)
					{
						++homeZoneWaitingConYardMcvs;
					}
					else
					{
						++totalNonMcvMembers;
					}
				}
				else
				{
					++totalNonMcvMembers;
				}

				// While an AttackZone wave is in Forming state, rally trailing members up to StagingCell
				// without ever pulling forward units backwards toward own base.
				if (task.Primitive == V2PrimitiveId::AttackZone
					&& task.State == V2TaskState::Forming
					&& task.StagingCell != CellStruct::Empty)
				{
					const CellStruct unitCell = pFoot->GetMapCoords();
					const int distToStage = ManhattanDist(unitCell, task.StagingCell);
					const bool aheadOrAtStage = IsUnitAheadOfOrAtStagingV2(unitCell, task.StagingCell, task.AnchorCell);

					if (aheadOrAtStage)
						++nearStagingCount;

					if (pFoot->Target != nullptr || pFoot->IsFiring || pFoot->CurrentMission == Mission::Attack)
						stagingEngaged = true;

					if (!aheadOrAtStage && distToStage > 10 && !pFoot->Target
						&& (pFoot->CurrentMission == Mission::Guard || pFoot->CurrentMission == Mission::Area_Guard))
					{
						const bool heldStill = NeuralAIv1Muscles::IsFootHeldStillForV2(pHouse, pFoot, 150);

						if (!IsFlyerFootV2(pFoot)
							&& !IsSubterraneanFootV2(pFoot)
							&& pFoot->WhatAmI() != AbstractType::Aircraft
							&& (distToStage > 24 || heldStill))
						{
							if (CellClass* const pHop = NeuralAIv1Muscles::GetGroundRouteHopForV2(pFoot, task.StagingCell, heldStill ? 10 : 20))
							{
								SetUnitLeaseRouteHop(pHouse, pFoot->UniqueID, pHop->MapCoords);
								V2SyncArchiveTarget(pFoot, pHop->MapCoords);
								NeuralAIv1Muscles::OrderFootToAttackMove(pFoot, pHop);
								anyActiveProgress = true;
								continue;
							}
						}

						IssueMemberGroundOrTransportOrder(pHouse, task, pFoot, task.StagingCell, false, false);
					}
					else if (aheadOrAtStage)
					{
						V2SyncArchiveTarget(pFoot, distToStage <= 10 ? task.StagingCell : unitCell);

						if (!pFoot->Target && pFoot->CurrentMission == Mission::Guard)
						{
							if (pFoot->MegaMission == Mission::AttackMove)
								pFoot->ClearMegaMissionData();

							if (pFoot->Destination != nullptr)
								pFoot->SetDestination(nullptr, true);

							pFoot->QueueMission(Mission::Area_Guard, false);
						}
					}

					anyActiveProgress = true;
					continue;
				}

				if (pFoot->GetHeight() < 0 && task.Primitive != V2PrimitiveId::RetreatAndRegroup)
				{
					anyActiveProgress = true;
					continue;
				}

				const auto* const pMemberType = pFoot->GetTechnoType();
				const int memberFootZone = (pFoot->WhatAmI() != AbstractType::Aircraft && !IsSelfWaterCrosser(pMemberType))
					? MapClass::Instance.GetMovementZoneType(pFoot->GetMapCoords(), MovementZone::Normal, pFoot->OnBridge)
					: -1;
				const bool waitingCrossWater = memberFootZone > 1
					&& task.TargetGroundZone > 1
					&& memberFootZone != task.TargetGroundZone;

				const int distToAnchor = ManhattanDist(pFoot->GetMapCoords(), task.AnchorCell);
				bool memberInZone = !waitingCrossWater && distToAnchor <= 10;

				if (!memberInZone && task.Primitive == V2PrimitiveId::NavalStrikeZone)
				{
					if (distToAnchor <= 22)
					{
						memberInZone = true;
					}
					else if (CellClass* const pNearNaval = NeuralAIv1Muscles::NearestReachableNavalCell(pFoot, task.AnchorCell))
					{
						if (ManhattanDist(pFoot->GetMapCoords(), pNearNaval->MapCoords) <= 6)
							memberInZone = true;
					}
				}

				if (memberInZone)
					++inZoneCount;

				minMemberDist = std::min<int32_t>(minMemberDist, distToAnchor);

				if (pFoot->Target != nullptr
					|| pFoot->IsFiring
					|| pFoot->CurrentMission == Mission::Attack
					|| pFoot->CurrentMission == Mission::Enter
					|| pFoot->CurrentMission == Mission::Unload)
				{
					anyActiveProgress = true;
				}

				if (task.Primitive == V2PrimitiveId::AirStrikeZone)
				{
					if (auto* const pAir = abstract_cast<AircraftClass*>(pFoot))
					{
						const bool airportBound = pAir->Type && pAir->Type->AirportBound;
						const bool activelyFlying = pAir->IsInAir()
							&& (airportBound || pAir->Target != nullptr
								|| pAir->CurrentMission == Mission::Attack
								|| pAir->CurrentMission == Mission::Move
								|| pAir->CurrentMission == Mission::Enter);

						if (activelyFlying)
						{
							++airStillFlying;

							if (pAir->Ammo == 0)
								NeuralAIv1Muscles::FlyAircraftHomeSafely(pHouse, pAir);
						}
					}
					else if (IsFlyerFootV2(pFoot))
					{
						if (pFoot->CurrentMission == Mission::Guard || pFoot->CurrentMission == Mission::Area_Guard)
						{
							BuildingClass* const pNearBld = FindNearestDamageableEnemyBuildingV2(pHouse, pFoot, task.AnchorCell, 18, false, true);
							const bool isTopKeyBld = pNearBld && pNearBld->Type
								&& (pNearBld->Type->ToProtect
									|| pNearBld->Type->ConstructionYard
									|| pNearBld->Type->SuperWeapon != -1);
							TechnoClass* pSiegeShip = nullptr;
							TechnoClass* pExposedHarv = nullptr;

							if (!isTopKeyBld)
							{
								pSiegeShip = FindBestSurfaceNavalSiegeNearV2(pHouse, task.AnchorCell, SafeNodeCell(graph, 0u), 28);

								if (!pSiegeShip)
								{
									if (TechnoClass* const pEcoCand = FindBestEnemyEcoTargetV2(pHouse, pFoot, task.AnchorCell, 20, true))
									{
										if (pEcoCand->WhatAmI() == AbstractType::Unit
											&& CountKnownEnemyAANearCellV2(pHouse, pEcoCand->GetMapCoords(), 12) <= 1)
										{
											pExposedHarv = pEcoCand;
										}
									}
								}
							}

							if (pSiegeShip)
							{
								V2SyncArchiveTarget(pFoot, pSiegeShip->GetMapCoords());
								NeuralAIv1Muscles::OrderFootAttack(pFoot, pSiegeShip);
								++airStillFlying;
								anyActiveProgress = true;
							}
							else if (pExposedHarv)
							{
								V2SyncArchiveTarget(pFoot, pExposedHarv->GetMapCoords());
								NeuralAIv1Muscles::OrderFootAttack(pFoot, pExposedHarv);
								++airStillFlying;
								anyActiveProgress = true;
							}
							else if (pNearBld)
							{
								V2SyncArchiveTarget(pFoot, pNearBld->GetMapCoords());
								NeuralAIv1Muscles::OrderFootAttack(pFoot, pNearBld);
								++airStillFlying;
								anyActiveProgress = true;
							}
							else if (TechnoClass* const pNearEnemy = FindBestEnemyInNode(pHouse, task.AnchorCell, 20, false, true, false))
							{
								V2SyncArchiveTarget(pFoot, pNearEnemy->GetMapCoords());
								NeuralAIv1Muscles::OrderFootAttack(pFoot, pNearEnemy);
								++airStillFlying;
								anyActiveProgress = true;
							}
							else if (distToAnchor > 12)
							{
								if (CellClass* const pGoalCell = MapClass::Instance.TryGetCellAt(task.AnchorCell))
								{
									NeuralAIv1Muscles::OrderFootToAttackMove(pFoot, pGoalCell);
									++airStillFlying;
									anyActiveProgress = true;
								}
							}
						}
						else if (distToAnchor > 12 || pFoot->Target != nullptr)
						{
							++airStillFlying;
						}
					}

					continue;
				}

				if (task.Primitive == V2PrimitiveId::ScoutZone)
				{
					const bool remnantHunt = IsRemnantHuntActiveV2(pHouse, graph);

					if (distToAnchor <= 6 || IsCellInSightOfV2(pHouse, task.AnchorCell))
					{
						task.OutcomeFlags |= OutcomeIntelRevealed | OutcomeSuccess;

						if (!remnantHunt)
							NeuralAIv1Muscles::SendScoutHome(pHouse, pFoot);

						task.State = V2TaskState::Completed;
					}
					else if (!remnantHunt && task.Posture == static_cast<uint8_t>(V2Posture::Cautious) && HealthBelowPercent(pFoot, 55))
					{
						NeuralAIv1Muscles::SendScoutHome(pHouse, pFoot);
						task.State = V2TaskState::Aborted;
					}

					continue;
				}

				if (task.Primitive == V2PrimitiveId::SpecOpsZone)
				{
					if (IsLoadedAssaultTransportV2(pHouse, pFoot))
					{
						bool transEng = false;
						bool transSpy = false;
						bool transArmed = false;
						InspectLoadedTransportPassengersV2(pFoot, transEng, transSpy, transArmed);
						specHasEngineer = specHasEngineer || transEng;
						specHasSpy = specHasSpy || transSpy;
						specHasArmedOrC4 = specHasArmedOrC4 || transArmed;
					}
					else if (auto* const pInf = abstract_cast<InfantryClass*>(pFoot))
					{
						if (pInf->Type)
						{
							if (pInf->Type->Engineer)
								specHasEngineer = true;
							else if (pInf->Type->Infiltrate && pInf->Type->Agent)
								specHasSpy = true;
							else if (pInf->Type->VehicleThief)
								specHasHijacker = true;
							else
								specHasArmedOrC4 = true;
						}

						if (NeuralAIv1Muscles::IsFootInLandTaxi(pHouse, pInf->UniqueID))
						{
							++inTransitCount;
							continue;
						}

						const bool isEnterSpecialist = pInf->Type
							&& (pInf->Type->Engineer || (pInf->Type->Infiltrate && pInf->Type->Agent) || pInf->Type->VehicleThief);
						const bool alreadyEntering = (pInf->Type && pInf->Type->Engineer)
							? IsEngineerEnteringOrCapturingV2(pInf)
							: (pFoot->CurrentMission == Mission::Enter || pFoot->QueuedMission == Mission::Enter);
						const bool needsSpecDispatch = (pFoot->CurrentMission == Mission::Guard
								|| pFoot->CurrentMission == Mission::Area_Guard)
							|| (isEnterSpecialist && !alreadyEntering);

						if (needsSpecDispatch)
						{
							const uint8_t specPosture = (pInf->Type && pInf->Type->Engineer)
								? static_cast<uint8_t>(V2Posture::Standard)
								: task.Posture;
							BuildingClass* pSpecTarget = FindSpecOpsBuildingInNode(pHouse, task.AnchorCell, specPosture, &tickAssignedCapUids);

							if (!pSpecTarget && pInf->Type && pInf->Type->Engineer)
								pSpecTarget = FindSpecOpsBuildingInNode(pHouse, pInf->GetMapCoords(), static_cast<uint8_t>(V2Posture::Standard), &tickAssignedCapUids);

							if (!pSpecTarget && !(pInf->Type && pInf->Type->Engineer))
								pSpecTarget = FindSpecOpsBuildingInNode(pHouse, task.AnchorCell, specPosture);

							if (DispatchSpecOpsInfantryByCapability(pHouse, task, pInf, task.AnchorCell, pSpecTarget, true, &tickAssignedCapUids))
								continue;
						}
					}
					else
					{
						specHasArmedOrC4 = true;
					}
				}

				// Loaded subterranean/ground/air assault transports (e.g. TSSAPC with Commando/infantry):
				// guide to the drop cell, unload on arrival (or under heavy fire), and return empty transport home.
				if (IsLoadedAssaultTransportV2(pHouse, pFoot))
				{
					++aliveDeployerCount;
					const CellStruct here = pFoot->GetMapCoords();
					const CellStruct dropCell = FindAssaultUnloadCellNearV2(pFoot, task.AnchorCell);
					const int distToDrop = ManhattanDist(here, dropCell);
					const bool isAir = pFoot->WhatAmI() == AbstractType::Aircraft;
					const bool arrivedAtDrop = isAir
						? (distToDrop <= 2 || HealthBelowPercent(pFoot, 45))
						: (distToDrop <= 4 || distToAnchor <= 8 || HealthBelowPercent(pFoot, 45));
					auto const pCurCell = MapClass::Instance.TryGetCellAt(here);
					const bool onValidLand = pCurCell && pCurCell->LandType != LandType::Water
						&& pCurCell->LandType != LandType::Rock && pCurCell->SlopeIndex == 0
						&& !pCurCell->GetBuilding();

					if (arrivedAtDrop && onValidLand && pFoot->GetHeight() >= -16)
					{
						auto const pFootType = pFoot->GetTechnoType();

						if (!isAir && !pFoot->OnBridge && pFootType
							&& pFootType->SpeedType == SpeedType::Hover
							&& NeuralAIv1Muscles::PutAshoreNowForV2(pFoot, -1) > 0)
						{
							pFoot->SetDestination(nullptr, true);
							pFoot->ClearNavigationList();
							pFoot->SetTarget(nullptr);
							pFoot->QueueMission(Mission::Guard, false);
						}
						else if (pFoot->CurrentMission != Mission::Unload)
						{
							pFoot->SetDestination(nullptr, true);
							pFoot->ClearNavigationList();
							pFoot->SetTarget(nullptr);
							pFoot->QueueMission(Mission::Unload, true);
						}
					}
					else if (pFoot->CurrentMission == Mission::Guard || pFoot->CurrentMission == Mission::Area_Guard)
					{
						IssueMemberGroundOrTransportOrder(pHouse, task, pFoot, dropCell, true, false);
					}

					continue;
				}

				if (pLease->Mode == V2LeaseMode::EnterOrDeploy
					&& IsClosedAssaultTransportTypeV2(pFoot->GetTechnoType())
					&& pFoot->Passengers.NumPassengers == 0
					&& !IsDeployerVehicle(pFoot)
					&& !IsHarvesterUnit(pFoot)
					&& task.Primitive != V2PrimitiveId::RetreatAndRegroup)
				{
					unloadedDropSpots.push_back(pFoot->GetMapCoords());
					auto const pTransType = pFoot->GetTechnoType();
					const auto* pTW0 = pTransType ? pTransType->GetWeapon(0, false).WeaponType : nullptr;
					const auto* pTW1 = pTransType ? pTransType->GetWeapon(1, false).WeaponType : nullptr;
					const bool hasCombatWeapon = GetEffectiveWeaponDamageV2(pTW0) > 0 || GetEffectiveWeaponDamageV2(pTW1) > 0;
					const bool escortAfterDrop = hasCombatWeapon
						&& task.Primitive != V2PrimitiveId::SpecOpsZone
						&& !HealthBelowPercent(pFoot, 65);

					if (escortAfterDrop)
					{
						pLease->Mode = V2LeaseMode::Transit;

						if (CellClass* const pGoalCell = MapClass::Instance.TryGetCellAt(task.AnchorCell))
							NeuralAIv1Muscles::OrderFootToAttackMove(pFoot, pGoalCell);
					}
					else
					{
						const CellStruct homeBack = SafeNodeCell(graph, 0u);

						if (homeBack != CellStruct::Empty)
						{
							if (CellClass* const pHomeCell = MapClass::Instance.TryGetCellAt(homeBack))
								NeuralAIv1Muscles::IssueMoveOrder(pFoot, pHomeCell, 3.0);
						}

						emptyTransportsToDetach.push_back(pFoot->UniqueID);
					}

					continue;
				}

				if ((task.Primitive == V2PrimitiveId::ExpandOrFortifyZone
						|| task.Primitive == V2PrimitiveId::AmphibiousOrAirborneAssaultZone)
					&& IsDeployerVehicle(pFoot))
				{
					++aliveDeployerCount;
					auto const pUnitMcv = static_cast<UnitClass*>(pFoot);

					if (IsWaterBuildingDeployerV2(pFoot) && IsSelfWaterCrosser(pUnitMcv->Type))
					{
						GuideAndDeployMcvOnSameLandmassV2(pHouse, pUnitMcv, task.AnchorCell, task.TaskId, task.TargetNodeId);
						continue;
					}

					const int mcvZone = MapClass::Instance.GetMovementZoneType(pFoot->GetMapCoords(), MovementZone::Normal, pFoot->OnBridge);
					CellStruct resolvedTargetCell = task.AnchorCell;
					const int targetZone = (task.TargetGroundZone > 1)
						? task.TargetGroundZone
						: ResolveGroundZoneNearV2(task.AnchorCell, resolvedTargetCell);

					if (targetZone > 1 && mcvZone != targetZone)
					{
						if (pFoot->CurrentMission == Mission::Guard || pFoot->CurrentMission == Mission::Area_Guard)
						{
							const CellStruct deploySpot = FindValidMcvDeployCellNearV2(pHouse, pFoot, resolvedTargetCell);
							const CellStruct crossGoal = (deploySpot != CellStruct::Empty
								&& MapClass::Instance.GetMovementZoneType(deploySpot, MovementZone::Normal, false) == targetZone)
								? deploySpot
								: resolvedTargetCell;

							if (crossGoal != CellStruct::Empty)
								IssueMemberGroundOrTransportOrder(pHouse, task, pFoot, crossGoal, true, false);
						}
					}
					else
					{
						GuideAndDeployMcvOnSameLandmassV2(pHouse, pUnitMcv, task.AnchorCell, task.TaskId, task.TargetNodeId);
					}

					continue;
				}

				// Advance multi-waypoint safe route per-unit so fast scouts never skip waypoints for trailing tanks
				if (!task.RouteWaypoints.empty())
				{
					uint8_t memberCursor = 0u;
					const CellStruct unitNextGoal = ResolveUnitNextRouteGoalV2(task, pFoot->GetMapCoords(), memberCursor);

					if (memberCursor > task.WaypointCursor && memberCursor <= task.RouteWaypoints.size())
						task.WaypointCursor = memberCursor;

					if (pLease->RouteHopCell != CellStruct::Empty
						&& ManhattanDist(pFoot->GetMapCoords(), pLease->RouteHopCell) <= 7
						&& unitNextGoal != pLease->RouteHopCell)
					{
						IssueMemberGroundOrTransportOrder(pHouse, task, pFoot, unitNextGoal, false, false);
						continue;
					}
				}

				// In YR, AttackMove drops into Guard/Area_Guard on arrival and NEVER auto-fires at
				// unarmed/passive enemy buildings (NAHAND, NANRCT, ConYards, Refineries, Power Plants).
				// Explicitly engage nearby known damageable enemy buildings with OrderFootAttack!
				const bool isCombatTask = task.Primitive == V2PrimitiveId::AttackZone
					|| task.Primitive == V2PrimitiveId::HarassEcoZone
					|| task.Primitive == V2PrimitiveId::AmphibiousOrAirborneAssaultZone
					|| task.Primitive == V2PrimitiveId::DefendOrInterceptZone
					|| task.Primitive == V2PrimitiveId::NavalStrikeZone;

				if ((task.Primitive == V2PrimitiveId::AttackZone
						|| task.Primitive == V2PrimitiveId::AmphibiousOrAirborneAssaultZone)
					&& pFoot->WhatAmI() == AbstractType::Infantry)
				{
					auto const pWaveInf = static_cast<InfantryClass*>(pFoot);

					if (pWaveInf->Type && pWaveInf->Type->Engineer)
					{
						if (pWaveInf->CurrentMission == Mission::Enter)
						{
							anyActiveProgress = true;
							continue;
						}

						BuildingClass* pWaveCap = FindSpecOpsBuildingInNode(pHouse, pWaveInf->GetMapCoords(),
							static_cast<uint8_t>(V2Posture::Standard), &tickAssignedCapUids);

						if (!pWaveCap && distToAnchor <= 24)
						{
							pWaveCap = FindSpecOpsBuildingInNode(pHouse, task.AnchorCell,
								static_cast<uint8_t>(V2Posture::Standard), &tickAssignedCapUids);
						}

						if (pWaveCap
							&& DispatchSpecOpsInfantryByCapability(pHouse, task, pWaveInf,
								pWaveCap->GetMapCoords(), pWaveCap, false, &tickAssignedCapUids))
						{
							tickAssignedCapUids.push_back(pWaveCap->UniqueID);
							anyActiveProgress = true;
							continue;
						}

						if (distToAnchor > 10
							&& (pWaveInf->CurrentMission == Mission::Guard || pWaveInf->CurrentMission == Mission::Area_Guard))
						{
							IssueMemberGroundOrTransportOrder(pHouse, task, pWaveInf, task.AnchorCell, true, false);
						}

						continue;
					}
				}

				const bool isStandoffArty = ((pLease->Flags & V2LeaseFlag_StandoffArtillery) != 0u)
					|| (GetCachedRoleId(pFoot->GetTechnoType()) == V2RoleId::ArtillerySiege);

				const bool aggressiveKeyPriority = task.Primitive == V2PrimitiveId::AttackZone
					&& task.Posture == static_cast<uint8_t>(V2Posture::Aggressive);

				if (isStandoffArty
					&& (task.Primitive == V2PrimitiveId::AttackZone
						|| task.Primitive == V2PrimitiveId::AmphibiousOrAirborneAssaultZone)
					&& !pFoot->Target
					&& distToAnchor <= 26
					&& (pFoot->CurrentMission == Mission::Guard || pFoot->CurrentMission == Mission::Area_Guard
						|| pFoot->CurrentMission == Mission::AttackMove || pFoot->CurrentMission == Mission::Move))
				{
					BuildingClass* pSiegeBld = FindNearestDamageableEnemyBuildingV2(
						pHouse, pFoot, task.AnchorCell, 22, !aggressiveKeyPriority, aggressiveKeyPriority);

					if (!pSiegeBld)
					{
						pSiegeBld = FindNearestDamageableEnemyBuildingV2(
							pHouse, pFoot, pFoot->GetMapCoords(), 18, !aggressiveKeyPriority, aggressiveKeyPriority);
					}

					if (pSiegeBld)
					{
						V2SyncArchiveTarget(pFoot, pSiegeBld->GetMapCoords());
						OrderFootAttackBuildingV2(pFoot, pSiegeBld);
						anyActiveProgress = true;
						continue;
					}
				}

				if ((task.Primitive == V2PrimitiveId::NavalStrikeZone
						|| task.Primitive == V2PrimitiveId::AttackZone
						|| task.Primitive == V2PrimitiveId::DefendOrInterceptZone)
					&& !pFoot->Target
					&& pFoot->WhatAmI() != AbstractType::Aircraft
					&& !IsDeployerVehicle(pFoot) && !IsHarvesterUnit(pFoot))
				{
					CellStruct demoBridgeCell = CellStruct::Empty;
					bool demoSeaLane = false;

					if (NeuralAIv1Muscles::PickBridgeDemolitionForUnitV2(pHouse, pFoot, demoBridgeCell, demoSeaLane))
					{
						if (CellClass* const pBridgeCell = MapClass::Instance.TryGetCellAt(demoBridgeCell))
						{
							V2SyncArchiveTarget(pFoot, demoBridgeCell);
							NeuralAIv1Muscles::OrderFootAttack(pFoot, pBridgeCell);
							anyActiveProgress = true;
							continue;
						}
					}
				}

				// HarassEcoZone active focus-fire: keep raiders locked onto visible reachable enemy
				// Harvesters and Refineries instead of getting distracted by walls or stray infantry.
				if (task.Primitive == V2PrimitiveId::HarassEcoZone
					&& task.Posture != static_cast<uint8_t>(V2Posture::HoldOrSpecial)
					&& !waitingCrossWater
					&& distToAnchor <= 22
					&& pFoot->WhatAmI() != AbstractType::Aircraft
					&& pMemberType != nullptr
					&& !IsDeployerVehicle(pFoot)
					&& !IsHarvesterUnit(pFoot)
					&& !IsLoadedAssaultTransportV2(pHouse, pFoot)
					&& GetCachedRoleId(pMemberType) != V2RoleId::TransportCarryall
					&& !HealthBelowPercent(pFoot, 35)
					&& !NeuralAIv1Muscles::IsFootOnRepairTrip(pHouse, pFoot->UniqueID))
				{
					bool skipNonCombatInf = false;

					if (pFoot->WhatAmI() == AbstractType::Infantry)
					{
						auto const pInf = static_cast<const InfantryClass*>(pFoot);

						if (!pInf->Type || pInf->Type->Engineer
							|| (pInf->Type->Infiltrate && pInf->Type->Agent)
							|| pInf->Type->VehicleThief || pInf->Type->Doggie)
						{
							skipNonCombatInf = true;
						}
					}

					const bool harassOrderEligible = !skipNonCombatInf
						&& (pFoot->MegaMission == Mission::AttackMove
							|| pFoot->CurrentMission == Mission::AttackMove
							|| pFoot->CurrentMission == Mission::Guard
							|| pFoot->CurrentMission == Mission::Area_Guard
							|| pFoot->CurrentMission == Mission::Attack);

					if (harassOrderEligible)
					{
						bool targetingEco = false;
						bool engagedPointBlank = false;

						if (pFoot->Target != nullptr)
						{
							if (auto const pTargetUnit = abstract_cast<UnitClass*>(pFoot->Target))
							{
								if (IsHarvesterUnit(pTargetUnit))
									targetingEco = true;
							}
							else if (auto const pTargetBld = abstract_cast<BuildingClass*>(pFoot->Target))
							{
								if (pTargetBld->Type && (pTargetBld->Type->Refinery
									|| pTargetBld->Type->ResourceDestination
									|| pTargetBld->Type->ProduceCashAmount > 0))
								{
									targetingEco = true;
								}
							}

							if (!targetingEco && pFoot->IsFiring)
							{
								const CellStruct tgtCell = CellClass::Coord2Cell(pFoot->Target->GetCoords());

								if (ManhattanDist(pFoot->GetMapCoords(), tgtCell) <= 4)
									engagedPointBlank = true;
							}
						}

						if (!targetingEco && !engagedPointBlank)
						{
							TechnoClass* pEco = FindBestEnemyEcoTargetV2(pHouse, pFoot, pFoot->GetMapCoords(), 16, false);

							if (!pEco)
								pEco = FindBestEnemyEcoTargetV2(pHouse, pFoot, task.AnchorCell, 16, false);

							if (pEco && pFoot->Target != pEco)
							{
								if (pFoot->MegaMission == Mission::AttackMove)
									pFoot->ClearMegaMissionData();

								V2SyncArchiveTarget(pFoot, pEco->GetMapCoords());

								if (auto* const pEcoBld = abstract_cast<BuildingClass*>(pEco))
									OrderFootAttackBuildingV2(pFoot, pEcoBld);
								else
									NeuralAIv1Muscles::OrderFootAttack(pFoot, pEco);

								task.FocusTargetUid = pEco->UniqueID;
								anyActiveProgress = true;
								continue;
							}
						}
					}
				}

				if (isCombatTask && !pFoot->Target
					&& (pFoot->CurrentMission == Mission::Guard || pFoot->CurrentMission == Mission::Area_Guard))
				{
					const int selfBldRadius = (task.Primitive == V2PrimitiveId::NavalStrikeZone) ? 20 : 26;
					const int anchorBldRadius = aggressiveKeyPriority ? 28 : 24;
					BuildingClass* pTargetBld = (distToAnchor <= anchorBldRadius)
						? FindNearestDamageableEnemyBuildingV2(
							pHouse, pFoot, task.AnchorCell, aggressiveKeyPriority ? 26 : 22,
							isStandoffArty && !aggressiveKeyPriority, aggressiveKeyPriority)
						: nullptr;

					if (!pTargetBld)
					{
						pTargetBld = FindNearestDamageableEnemyBuildingV2(
							pHouse, pFoot, pFoot->GetMapCoords(), selfBldRadius,
							isStandoffArty && !aggressiveKeyPriority, aggressiveKeyPriority);
					}

					if (pTargetBld)
					{
						V2SyncArchiveTarget(pFoot, pTargetBld->GetMapCoords());
						OrderFootAttackBuildingV2(pFoot, pTargetBld);
						anyActiveProgress = true;
						continue;
					}

					if (task.Primitive == V2PrimitiveId::NavalStrikeZone)
					{
						UnitClass* pNavalShip = nullptr;
						int bestNavDist = INT32_MAX;
						DWORD bestNavUid = 0u;

						for (auto const pU : UnitClass::Array)
						{
							if (!pU || !pU->IsAlive || pU->InLimbo || !pU->Type || !pU->Type->Naval
								|| IsHostileTechnoHiddenV2(pHouse, pU) || !IsHostileHouse(pHouse, pU->Owner))
							{
								continue;
							}

							const CellStruct uc = pU->GetMapCoords();

							if (ManhattanDist(uc, task.AnchorCell) > 22 || !IsCellKnownToV2(pHouse, uc))
								continue;

							if (NeuralAIv1Muscles::IsOutOfNavalReach(pFoot, uc, INT32_MAX))
								continue;

							const int d = ManhattanDist(pFoot->GetMapCoords(), uc);

							if (!pNavalShip || d < bestNavDist || (d == bestNavDist && pU->UniqueID < bestNavUid))
							{
								pNavalShip = pU;
								bestNavDist = d;
								bestNavUid = pU->UniqueID;
							}
						}

						if (pNavalShip)
						{
							V2SyncArchiveTarget(pFoot, pNavalShip->GetMapCoords());
							NeuralAIv1Muscles::OrderFootAttack(pFoot, pNavalShip);
							anyActiveProgress = true;
							continue;
						}
					}
				}

				// Transition arrived units into ZoneHold with synced ArchiveTarget (ZERO 3-cell lease expiry!)
				// ExpandOrFortifyZone non-deployer escorts also enter ZoneHold so real combat tasks can recruit them.
				// NavalStrikeZone never enters passive ZoneHold on HoldOrSpecial so fleets keep engaging coastal targets.
				const bool isHoldPrimitive = task.Primitive == V2PrimitiveId::DefendOrInterceptZone
					|| task.Primitive == V2PrimitiveId::RetreatAndRegroup
					|| task.Primitive == V2PrimitiveId::ExpandOrFortifyZone
					|| (task.Primitive == V2PrimitiveId::AttackZone && task.Posture == static_cast<uint8_t>(V2Posture::HoldOrSpecial))
					|| (task.Primitive == V2PrimitiveId::HarassEcoZone && task.Posture == static_cast<uint8_t>(V2Posture::HoldOrSpecial));

				if (isHoldPrimitive && !waitingCrossWater && distToAnchor <= 10)
				{
					if (pLease->Mode != V2LeaseMode::ZoneHold)
					{
						pLease->Mode = V2LeaseMode::ZoneHold;
						pLease->RouteHopCell = CellStruct::Empty;

						if (pFoot->MegaMission == Mission::AttackMove)
							pFoot->ClearMegaMissionData();

						if (pFoot->Destination != nullptr)
							pFoot->SetDestination(nullptr, true);

						V2SyncArchiveTarget(pFoot, task.AnchorCell);
						pFoot->QueueMission(Mission::Area_Guard, false);
					}
				}
				else if ((distToAnchor > 10 || waitingCrossWater) && !pFoot->Target
					&& (pFoot->CurrentMission == Mission::Guard || pFoot->CurrentMission == Mission::Area_Guard))
				{
					uint8_t memberCursor = 0u;
					const CellStruct legGoal = !task.RouteWaypoints.empty()
						? ResolveUnitNextRouteGoalV2(task, pFoot->GetMapCoords(), memberCursor)
						: task.AnchorCell;
					const bool isGroundTransitTask = task.Primitive == V2PrimitiveId::AttackZone
						|| task.Primitive == V2PrimitiveId::HarassEcoZone
						|| task.Primitive == V2PrimitiveId::AmphibiousOrAirborneAssaultZone
						|| task.Primitive == V2PrimitiveId::DefendOrInterceptZone
						|| (task.Primitive == V2PrimitiveId::ExpandOrFortifyZone && !IsDeployerVehicle(pFoot));

					if (task.Primitive == V2PrimitiveId::NavalStrikeZone)
					{
						if (CellClass* const pNavalCell = NeuralAIv1Muscles::NearestReachableNavalCell(pFoot, task.AnchorCell))
						{
							SetUnitLeaseRouteHop(pHouse, pFoot->UniqueID, pNavalCell->MapCoords);
							V2SyncArchiveTarget(pFoot, pNavalCell->MapCoords);
							NeuralAIv1Muscles::OrderFootToAttackMove(pFoot, pNavalCell);
						}
					}
					else if (isGroundTransitTask && pLease->Mode == V2LeaseMode::Transit && !waitingCrossWater)
					{
						const bool heldStill = NeuralAIv1Muscles::IsFootHeldStillForV2(pHouse, pFoot, 150);
						const int distToLeg = ManhattanDist(pFoot->GetMapCoords(), legGoal);
						CellClass* const pHop = (!IsFlyerFootV2(pFoot)
								&& !IsSubterraneanFootV2(pFoot)
								&& pFoot->WhatAmI() != AbstractType::Aircraft
								&& (distToLeg > 24 || (heldStill && distToLeg > 8)))
							? NeuralAIv1Muscles::GetGroundRouteHopForV2(pFoot, legGoal, heldStill ? 10 : 20)
							: nullptr;

						if (pHop != nullptr)
						{
							SetUnitLeaseRouteHop(pHouse, pFoot->UniqueID, pHop->MapCoords);
							V2SyncArchiveTarget(pFoot, pHop->MapCoords);
							NeuralAIv1Muscles::OrderFootToAttackMove(pFoot, pHop);
						}
						else
						{
							IssueMemberGroundOrTransportOrder(pHouse, task, pFoot, legGoal, false, false);
						}
					}
					else
					{
						const bool moveOnly = task.Primitive == V2PrimitiveId::RetreatAndRegroup
							|| task.Primitive == V2PrimitiveId::SpecOpsZone
							|| (task.Primitive == V2PrimitiveId::ScoutZone && !IsRemnantHuntActiveV2(pHouse, graph));
						const bool sameLandAirborne = task.Primitive == V2PrimitiveId::AmphibiousOrAirborneAssaultZone
							&& task.TargetNodeId < graph.NodeCount
							&& (graph.EdgeMatrix[0][task.TargetNodeId] & (EdgeBit::SameGroundZone | EdgeBit::IntactBridge)) != 0u;
						const bool backdoor = task.Primitive == V2PrimitiveId::AmphibiousOrAirborneAssaultZone
							&& (task.Posture == static_cast<uint8_t>(V2Posture::Aggressive) || sameLandAirborne);
						IssueMemberGroundOrTransportOrder(pHouse, task, pFoot, legGoal, moveOnly, backdoor);
					}
				}
			}

			for (const DWORD detachUid : emptyTransportsToDetach)
				DetachUnitFromTask(pHouse, detachUid, task.TaskId);

			// Immediately hand off just-unloaded passengers to the SAME neural task so Commandos,
			// Engineers, Spies, and assault infantry act on the drop zone with zero idle delay.
			if (!unloadedDropSpots.empty()
				&& task.State != V2TaskState::Completed
				&& task.State != V2TaskState::Aborted)
			{
				for (auto const pCandInf : InfantryClass::Array)
				{
					if (!pCandInf || pCandInf->Owner != pHouse || pCandInf->InLimbo || !pCandInf->IsAlive || pCandInf->Health <= 0)
						continue;

					if (!pCandInf->Type || pCandInf->SlaveOwner != nullptr || pCandInf->Type->Slaved)
						continue;

					if (auto const* pExisting = FindUnitLeaseConst(*pState, pCandInf->UniqueID);
						pExisting && pExisting->TaskId != V2TaskNone)
					{
						continue;
					}

					const CellStruct infCell = pCandInf->GetMapCoords();
					bool nearDrop = false;

					for (const CellStruct& spot : unloadedDropSpots)
					{
						if (ManhattanDist(infCell, spot) <= 5)
						{
							nearDrop = true;
							break;
						}
					}

					if (!nearDrop)
						continue;

					const V2RoleId infRole = GetCachedRoleId(pCandInf->Type);
					const bool isSpecInf = pCandInf->Type->Engineer
						|| (pCandInf->Type->Infiltrate && pCandInf->Type->Agent)
						|| pCandInf->Type->C4 || pCandInf->Type->VehicleThief;

					if (pCandInf->Type->Engineer
						&& task.Primitive != V2PrimitiveId::SpecOpsZone
						&& task.Primitive != V2PrimitiveId::AttackZone
						&& task.Primitive != V2PrimitiveId::AmphibiousOrAirborneAssaultZone)
					{
						continue;
					}

					if (task.Primitive == V2PrimitiveId::DefendOrInterceptZone)
					{
						const bool urgentDef = IsUrgentOwnThreatNodeV2(graph, task.TargetNodeId);
						const size_t defCap = GetDefendNodeCapV2(pHouse, graph, task.TargetNodeId, task.AnchorCell, urgentDef);

						if (task.MemberUids.size() >= defCap)
							continue;
					}

					if (!AttachUnitToTask(pHouse, task, pCandInf, V2TaskPriority::RoutineTask,
						isSpecInf ? V2LeaseMode::EnterOrDeploy : V2LeaseMode::Transit,
						static_cast<uint8_t>(infRole), UnitValueEstimate(pCandInf->Type), 0u))
					{
						continue;
					}

					++aliveCount;

					if (isSpecInf || task.Primitive == V2PrimitiveId::SpecOpsZone)
					{
						const uint8_t dropPosture = pCandInf->Type->Engineer
							? static_cast<uint8_t>(V2Posture::Standard)
							: task.Posture;
						BuildingClass* pSpecTarget = FindSpecOpsBuildingInNode(pHouse, task.AnchorCell, dropPosture, &tickAssignedCapUids);

						if (!pSpecTarget)
							pSpecTarget = FindSpecOpsBuildingInNode(pHouse, infCell, static_cast<uint8_t>(V2Posture::Standard), &tickAssignedCapUids);

						if (!pSpecTarget)
							pSpecTarget = FindSpecOpsBuildingInNode(pHouse, task.AnchorCell, dropPosture);

						if (!DispatchSpecOpsInfantryByCapability(pHouse, task, pCandInf, task.AnchorCell, pSpecTarget, true, &tickAssignedCapUids))
						{
							if (CellClass* const pGoal = MapClass::Instance.TryGetCellAt(task.AnchorCell))
								NeuralAIv1Muscles::OrderFootToAttackMove(pCandInf, pGoal);
						}
					}
					else if (CellClass* const pGoal = MapClass::Instance.TryGetCellAt(task.AnchorCell))
					{
						NeuralAIv1Muscles::OrderFootToAttackMove(pCandInf, pGoal);
					}
				}
			}

			if (task.TargetNodeId < graph.NodeCount && commitPower > 0)
				NoteSpatialActiveTaskPresence(pHouse, task.TargetNodeId, commitPower);

			const bool nodeHasEnemy = task.TargetNodeId < graph.NodeCount
				&& (graph.NodeStats[task.TargetNodeId].EnemyBuildingCost > 0
					|| graph.NodeStats[task.TargetNodeId].EnemyGroundArmyVal > 0
					|| graph.NodeStats[task.TargetNodeId].EnemyEcoVal > 0
					|| (task.Primitive == V2PrimitiveId::NavalStrikeZone
						&& graph.NodeStats[task.TargetNodeId].EnemyNavalVal > 0));

			if (minMemberDist < task.BestMinDistToAnchor)
			{
				task.BestMinDistToAnchor = minMemberDist;
				anyActiveProgress = true;
			}

			if (inZoneCount > 0 && nodeHasEnemy)
				anyActiveProgress = true;

			if (anyActiveProgress || airStillFlying > 0)
				task.LastProgressFrame = now;

			const int32_t elapsed = now - task.CreatedFrame;

			if (inTransitCount > 0 && elapsed >= 0
				&& now >= task.LastProgressFrame && (now - task.LastProgressFrame) < 600)
			{
				const int32_t neededDur = std::min<int32_t>(10800, elapsed + 2700);

				if (neededDur > task.MaxDurationFrames)
					task.MaxDurationFrames = neededDur;
			}

			if (task.State == V2TaskState::Completed || task.State == V2TaskState::Aborted)
				continue;

			if (elapsed < 0 || (elapsed >= task.MaxDurationFrames
				&& (inTransitCount == 0 || elapsed >= task.MaxDurationFrames + 3600)))
			{
				const bool timedSuccess = task.Primitive == V2PrimitiveId::DefendOrInterceptZone
					|| task.Primitive == V2PrimitiveId::SuperweaponStrikeZone
					|| task.ValueKilled > task.ValueLost;
				task.State = timedSuccess ? V2TaskState::Completed : V2TaskState::Aborted;
				continue;
			}

			if (PrimitiveRequiresUnits(task.Primitive) && aliveCount == 0 && inTransitCount == 0)
			{
				task.State = V2TaskState::Aborted;
				continue;
			}

			// Hard 900-frame timeout for an MCV waiting on homeZone for a cross-water ferry:
			// release the stalled crossing task so the MCV expands/deploys locally instead of starving.
			if ((task.Primitive == V2PrimitiveId::ExpandOrFortifyZone
					|| task.Primitive == V2PrimitiveId::AmphibiousOrAirborneAssaultZone)
				&& elapsed >= 900
				&& homeZoneWaitingConYardMcvs > 0
				&& totalNonMcvMembers == 0
				&& pHouse->ConYards.Count >= 1)
			{
				task.OutcomeFlags |= OutcomeAbortedPath;
				task.State = V2TaskState::Aborted;
				pState->McvTransportWaitStartFrame = -1;
				pState->McvTransportWaitCooldownUntilFrame = now + 900;
				continue;
			}

			// Forming -> Moving transition for AttackZone waves once >= 75% gather near StagingCell,
			// forming timeout expires, or enemies engage near StagingCell.
			if (task.Primitive == V2PrimitiveId::AttackZone && task.State == V2TaskState::Forming)
			{
				const int32_t formingElapsed = now - task.StateEnteredFrame;
				const int32_t formingTimeout = (task.Posture == static_cast<uint8_t>(V2Posture::Aggressive)) ? 135 : 270;
				const bool waveGathered = aliveCount > 0 && (nearStagingCount * 4 >= aliveCount * 3);
				const bool formingTimedOut = formingElapsed < 0 || formingElapsed >= formingTimeout;
				const bool threatAtStaging = stagingEngaged
					|| (task.StagingCell != CellStruct::Empty && HasHostileThreatNearCellV2(pHouse, task.StagingCell, 12));

				if (task.StagingCell == CellStruct::Empty || waveGathered || formingTimedOut || threatAtStaging)
				{
					task.State = V2TaskState::Moving;
					task.StateEnteredFrame = now;
					task.LastProgressFrame = now;
					std::vector<FootClass*> marchMembers;
					marchMembers.reserve(task.MemberUids.size());

					for (const DWORD uid : task.MemberUids)
					{
						auto const it = liveFoots.find(uid);

						if (it == liveFoots.end())
							continue;

						FootClass* const pFoot = it->second;

						if (!pFoot || pFoot->InLimbo)
							continue;

						auto const* const pLease = FindUnitLeaseConst(*pState, uid);

						if (pLease && (pLease->Mode == V2LeaseMode::TransportOp
							|| (pLease->Flags & V2LeaseFlag_InRepairDetour) != 0u))
						{
							continue;
						}

						marchMembers.push_back(pFoot);
					}

					DispatchAttackZoneMarchOrdersV2(pHouse, *pState, task, marchMembers, true);
				}

				continue;
			}

			// Loss-threshold abort & retreat: pull surviving assault units home when heavy losses mount against active resistance
			if ((task.Primitive == V2PrimitiveId::AttackZone
					|| task.Primitive == V2PrimitiveId::HarassEcoZone
					|| task.Primitive == V2PrimitiveId::AmphibiousOrAirborneAssaultZone)
				&& aliveDeployerCount == 0
				&& task.ValueCommitted > 0
				&& nodeHasEnemy)
			{
				const int32_t lossThresholdPct = (task.Posture == static_cast<uint8_t>(V2Posture::Cautious))
					? 50
					: ((task.Posture == static_cast<uint8_t>(V2Posture::Aggressive)) ? 85 : 75);
				const bool highLossRatio = static_cast<int64_t>(task.ValueLost) * 100LL
					>= static_cast<int64_t>(task.ValueCommitted) * static_cast<int64_t>(lossThresholdPct);
				const bool losingTrade = static_cast<int64_t>(task.ValueKilled) * 2LL
					< static_cast<int64_t>(task.ValueLost);

				if (highLossRatio && losingTrade)
				{
					const CellStruct fallbackHome = SafeNodeCell(graph, 0u);

					for (const DWORD uid : task.MemberUids)
					{
						auto const it = liveFoots.find(uid);

						if (it == liveFoots.end())
							continue;

						FootClass* const pFoot = it->second;

						if (!pFoot || !pFoot->IsAlive || pFoot->InLimbo)
							continue;

						auto const* const pLease = FindUnitLeaseConst(*pState, uid);

						if (pLease && (pLease->Mode == V2LeaseMode::TransportOp
							|| (pLease->Flags & V2LeaseFlag_InRepairDetour) != 0u))
						{
							continue;
						}

						if (auto* const pAir = abstract_cast<AircraftClass*>(pFoot))
						{
							if (!NeuralAIv1Muscles::FlyAircraftHomeSafely(pHouse, pAir))
								NeuralAIv1Muscles::WaitOnAirPad(pHouse, pAir);

							continue;
						}

						const auto* const pRetType = pFoot->GetTechnoType();
						const int footZone = (!IsSelfWaterCrosser(pRetType) && !IsFlyerFootV2(pFoot))
							? MapClass::Instance.GetMovementZoneType(pFoot->GetMapCoords(), MovementZone::Normal, pFoot->OnBridge)
							: -1;
						CellStruct retreatCell = FindNearestSafeOwnHubCellV2(pHouse, graph, pFoot->GetMapCoords(), footZone, true);

						if (retreatCell == CellStruct::Empty)
							retreatCell = FindNearestSafeOwnHubCellV2(pHouse, graph, pFoot->GetMapCoords(), footZone, false);

						if (retreatCell == CellStruct::Empty && (footZone <= 1 || IsSelfWaterCrosser(pRetType)))
							retreatCell = fallbackHome;

						pFoot->ClearMegaMissionData();
						pFoot->SetTarget(nullptr);

						if (retreatCell != CellStruct::Empty)
						{
							V2SyncArchiveTarget(pFoot, retreatCell);

							if (CellClass* const pRetCell = MapClass::Instance.TryGetCellAt(retreatCell))
								NeuralAIv1Muscles::IssueMoveOrder(pFoot, pRetCell, 3.0);
						}
					}

					task.OutcomeFlags &= static_cast<uint16_t>(~OutcomeSuccess);
					task.OutcomeFlags |= OutcomeFailed;
					task.State = V2TaskState::Aborted;
					continue;
				}
			}

			if (task.Primitive == V2PrimitiveId::SuperweaponStrikeZone && elapsed >= 150)
			{
				task.OutcomeFlags |= OutcomeSuccess;
				task.State = V2TaskState::Completed;
				continue;
			}

			if (task.Primitive == V2PrimitiveId::ExpandOrFortifyZone && aliveDeployerCount == 0 && inTransitCount == 0 && elapsed >= 60)
			{
				V2BuildDirectiveKind dirKind = V2BuildDirectiveKind::None;
				const bool dirDone = !HasActiveBuildDirectiveForNode(pHouse, task.TargetNodeId, dirKind);
				const bool nodeClear = task.TargetNodeId < graph.NodeCount
					&& graph.NodeStats[task.TargetNodeId].EnemyGroundArmyVal == 0
					&& graph.NodeStats[task.TargetNodeId].EnemyBuildingCost == 0;

				if ((task.MemberUids.empty() && dirDone) || (elapsed >= 180 && dirDone && nodeClear))
				{
					task.OutcomeFlags |= OutcomeSuccess;
					task.State = V2TaskState::Completed;
					continue;
				}

				if (elapsed >= 900 && !dirDone)
				{
					task.State = V2TaskState::Aborted;
					continue;
				}
			}

			if (task.Primitive == V2PrimitiveId::AirStrikeZone && elapsed >= 90 && airStillFlying == 0)
			{
				task.State = V2TaskState::Completed;
				continue;
			}

			if (task.Primitive == V2PrimitiveId::RetreatAndRegroup && aliveCount > 0
				&& (inZoneCount * 5 >= aliveCount * 4 || (elapsed >= 450 && inZoneCount > 0)))
			{
				task.OutcomeFlags |= OutcomeSuccess;
				task.State = V2TaskState::Completed;
				continue;
			}

			if (task.Primitive == V2PrimitiveId::SpecOpsZone && elapsed >= 90 && inTransitCount == 0
				&& (inZoneCount > 0 || IsCellExploredByV2(pHouse, task.AnchorCell)))
			{
				bool hasValidSpecTarget = false;

				if (specHasEngineer)
				{
					if (FindSpecOpsBuildingInNode(pHouse, task.AnchorCell, static_cast<uint8_t>(V2Posture::Standard)) != nullptr)
					{
						hasValidSpecTarget = true;
					}
					else
					{
						int bridgeSpan = -1;

						if (BuildingClass* const pHut = NeuralAIv1Muscles::PickBridgeRepairHut(pHouse, bridgeSpan))
						{
							if (ManhattanDist(pHut->GetMapCoords(), task.AnchorCell) <= 24)
								hasValidSpecTarget = true;
						}
					}
				}

				if (!hasValidSpecTarget && specHasSpy)
					hasValidSpecTarget = FindSpecOpsBuildingInNode(pHouse, task.AnchorCell, static_cast<uint8_t>(V2Posture::Cautious)) != nullptr;

				if (!hasValidSpecTarget && specHasHijacker)
					hasValidSpecTarget = FindStealableEnemyVehicleInNode(pHouse, task.AnchorCell) != nullptr;

				if (!hasValidSpecTarget && specHasArmedOrC4)
					hasValidSpecTarget = FindSpecOpsBuildingInNode(pHouse, task.AnchorCell, static_cast<uint8_t>(V2Posture::Aggressive)) != nullptr;

				if (!hasValidSpecTarget && !specHasEngineer && !specHasSpy && !specHasHijacker && !specHasArmedOrC4)
					hasValidSpecTarget = FindSpecOpsBuildingInNode(pHouse, task.AnchorCell, task.Posture) != nullptr;

				if (!hasValidSpecTarget)
				{
					task.OutcomeFlags |= OutcomeSuccess;
					task.State = V2TaskState::Completed;
					continue;
				}
			}

			if (task.Primitive == V2PrimitiveId::DefendOrInterceptZone)
			{
				// Periodically top up partially-filled own garrisons (and open urban strongholds on non-aggressive
				// defends) using idle occupier infantry assigned to this DefendOrInterceptZone task via Mission::Capture.
				if (task.AnchorCell != CellStruct::Empty && runUrbanTopupThisTick)
				{
					const bool allowEmpty = (task.Posture != static_cast<uint8_t>(V2Posture::Aggressive));

					if (BuildingClass* const pUrban = FindOpenUrbanGarrisonNear(pHouse, task.AnchorCell, !allowEmpty, 16))
					{
						int room = std::clamp(pUrban->Type->MaxNumberOccupants - pUrban->Occupants.Count, 0, 20);

						for (const DWORD uid : task.MemberUids)
						{
							if (room <= 0)
								break;

							auto const itFoot = liveFoots.find(uid);

							if (itFoot == liveFoots.end() || !itFoot->second || itFoot->second->InLimbo
								|| itFoot->second->WhatAmI() != AbstractType::Infantry)
							{
								continue;
							}

							auto const pInf = static_cast<InfantryClass*>(itFoot->second);

							if (!pInf->Type || !pInf->Type->Occupier || pInf->Target != nullptr
								|| pInf->CurrentMission == Mission::Capture || pInf->QueuedMission == Mission::Capture)
							{
								continue;
							}

							if (pInf->CurrentMission != Mission::Guard && pInf->CurrentMission != Mission::Area_Guard)
								continue;

							if (NeuralAIv1Muscles::OrderInfantryGarrisonCaptureForV2(pHouse, pInf, pUrban))
							{
								SetUnitLeaseMode(pHouse, pInf->UniqueID, V2LeaseMode::EnterOrDeploy,
									V2TaskPriority::RoutineTask, pUrban->GetMapCoords());
								--room;
							}
						}
					}
				}

				const uint32_t defendQuietKey = (static_cast<uint32_t>(pHouse->ArrayIndex & 0xFFFF) << 16u)
					| static_cast<uint32_t>(task.TaskId);
				const bool defendQuietNow = !IsDefendNodeThreatenedV2(pHouse, graph, task.TargetNodeId, task.AnchorCell);

				if (!defendQuietNow)
				{
					g_DefendQuietSinceFrame.erase(defendQuietKey);
				}
				else
				{
					auto [itQuiet, inserted] = g_DefendQuietSinceFrame.try_emplace(defendQuietKey, now);

					if (!inserted && now < itQuiet->second)
						itQuiet->second = now;

					const int32_t quietFrames = now - itQuiet->second;
					const bool defendTechOnlyNow = NodeHasHostileCapturableTechOnlyV2(pHouse, graph, task.TargetNodeId, task.AnchorCell);
					const size_t quietCap = defendTechOnlyNow ? 8u : 16u;

					if (quietFrames >= 180 && task.MemberUids.size() > quietCap)
					{
						struct DefendKeepCand
						{
							DWORD Uid { 0u };
							int Priority { 0 };
							int Dist { INT32_MAX };
						};

						std::vector<DefendKeepCand> keepOrder;
						keepOrder.reserve(task.MemberUids.size());

						for (const DWORD uid : task.MemberUids)
						{
							DefendKeepCand cand {};
							cand.Uid = uid;
							auto const* const pLease = FindUnitLeaseConst(*pState, uid);
							auto const itFoot = liveFoots.find(uid);

							if (itFoot == liveFoots.end()
								|| !itFoot->second
								|| itFoot->second->InLimbo
								|| (pLease && (pLease->Mode == V2LeaseMode::TransportOp
									|| (pLease->Flags & V2LeaseFlag_InRepairDetour) != 0u)))
							{
								cand.Priority = 0;
								cand.Dist = 0;
							}
							else
							{
								cand.Priority = 1;
								cand.Dist = (task.AnchorCell != CellStruct::Empty)
									? ManhattanDist(itFoot->second->GetMapCoords(), task.AnchorCell)
									: 0;
							}

							keepOrder.push_back(cand);
						}

						std::sort(keepOrder.begin(), keepOrder.end(), [](const DefendKeepCand& a, const DefendKeepCand& b)
						{
							if (a.Priority != b.Priority)
								return a.Priority < b.Priority;

							if (a.Dist != b.Dist)
								return a.Dist < b.Dist;

							return a.Uid < b.Uid;
						});

						for (size_t idx = quietCap; idx < keepOrder.size(); ++idx)
						{
							if (keepOrder[idx].Priority == 0)
								continue;

							DetachUnitFromTask(pHouse, keepOrder[idx].Uid, task.TaskId);
						}
					}

					if (((elapsed >= 240 && inTransitCount == 0) || elapsed >= 480)
						&& task.TargetNodeId < graph.NodeCount)
					{
						task.OutcomeFlags |= OutcomeSuccess;
						task.State = V2TaskState::Completed;
						continue;
					}
				}
			}

			if (inZoneCount > 0 && task.State == V2TaskState::Moving)
			{
				task.State = V2TaskState::Executing;
				task.StateEnteredFrame = now;
				task.LastProgressFrame = now;
			}

			if ((task.Primitive == V2PrimitiveId::AttackZone || task.Primitive == V2PrimitiveId::HarassEcoZone
				|| task.Primitive == V2PrimitiveId::AmphibiousOrAirborneAssaultZone
				|| task.Primitive == V2PrimitiveId::NavalStrikeZone)
				&& aliveDeployerCount == 0)
			{
				const bool isHoldPosture = task.Posture == static_cast<uint8_t>(V2Posture::HoldOrSpecial)
					&& task.Primitive != V2PrimitiveId::HarassEcoZone;
				const int32_t emptyClearFrames = isHoldPosture ? 450 : 180;
				const bool canClearEmptyNode = (inTransitCount == 0 || inZoneCount > 0);
				const bool executingCleared = canClearEmptyNode
					&& task.State == V2TaskState::Executing
					&& (now - task.StateEnteredFrame) >= emptyClearFrames;
				const bool visibleEmptyStall = task.TargetNodeId < graph.NodeCount
					&& graph.NodeStats[task.TargetNodeId].VisionStateQ10 >= 1024
					&& ((inZoneCount > 0 && elapsed >= 450) || (inTransitCount == 0 && elapsed >= 600));

				const int32_t stallPatienceFrames = (inTransitCount > 0) ? 600 : 240;
				const bool idleCombatStall = !isHoldPosture
					&& elapsed >= 360
					&& now >= task.LastProgressFrame
					&& (now - task.LastProgressFrame) >= stallPatienceFrames;

				if (!nodeHasEnemy && (executingCleared || visibleEmptyStall))
				{
					task.OutcomeFlags |= OutcomeSuccess;
					task.State = V2TaskState::Completed;
				}
				else if (idleCombatStall)
				{
					if (nodeHasEnemy)
					{
						task.State = V2TaskState::Aborted;
					}
					else
					{
						task.OutcomeFlags |= OutcomeSuccess;
						task.State = V2TaskState::Completed;
					}
				}
			}
		}

		// Finalize and erase terminal tasks cleanly
		std::erase_if(pState->ActiveTasks, [pHouse](V2TacticalTask& task)
		{
			if (task.State == V2TaskState::Completed || task.State == V2TaskState::Aborted)
			{
				if (task.Primitive == V2PrimitiveId::DefendOrInterceptZone)
				{
					const uint32_t defendQuietKey = (static_cast<uint32_t>(pHouse->ArrayIndex & 0xFFFF) << 16u)
						| static_cast<uint32_t>(task.TaskId);
					g_DefendQuietSinceFrame.erase(defendQuietKey);
				}

				TerminateTask(pHouse, task, task.State, 0u);
				return true;
			}

			return false;
		});

		if (g_DefendQuietSinceFrame.size() > 128u)
		{
			std::erase_if(g_DefendQuietSinceFrame, [now](const auto& entry)
			{
				return now < entry.second || (now - entry.second) > 7200;
			});
		}

		if (g_McvUndeployedSinceFrame.size() > 128u)
		{
			std::erase_if(g_McvUndeployedSinceFrame, [now](const auto& entry)
			{
				return now < entry.second || (now - entry.second) > 7200;
			});
		}

		if (g_LoadedTransIdleSinceFrame.size() > 128u)
		{
			std::erase_if(g_LoadedTransIdleSinceFrame, [now](const auto& entry)
			{
				return now < entry.second || (now - entry.second) > 7200;
			});
		}

		// Island-colonization & MCV-evacuation safety sweep: any free build-radius deployer on an
		// uncolonized non-home island unpacks there when safe; if packed under hostile fire on a
		// non-home island (MCVRedeploy evacuation), extract it back home instead of re-unpacking in place.
		const int homeZone = graph.NodeCount > 0 ? graph.NodeMeta[0].GroundZone : -1;
		const CellStruct homeAnchor = SafeNodeCell(graph, 0u);
		const bool campaignRestricted = NeuralAI::IsCampaignRestricted(pHouse);
		bool anyHomeMcvWaitingTransport = false;

		for (auto const pUnit : UnitClass::Array)
		{
			if (campaignRestricted)
				break;

			if (!pUnit || pUnit->Owner != pHouse || !pUnit->IsAlive
				|| !IsDeployerVehicle(pUnit) || !DeployerProvidesBuildRadiusV2(pUnit))
			{
				continue;
			}

			if (pUnit->Transporter != nullptr)
			{
				g_McvUndeployedSinceFrame[pUnit->UniqueID] = now;
				continue;
			}

			if (pUnit->InLimbo)
				continue;

			if (auto const* pLease = FindUnitLease(*pState, pUnit->UniqueID))
			{
				if (pLease->Mode == V2LeaseMode::TransportOp)
					continue;
			}

			const CellStruct here = pUnit->GetMapCoords();
			const int mcvZone = MapClass::Instance.GetMovementZoneType(here, MovementZone::Normal, pUnit->OnBridge);

			if (mcvZone <= 1)
				continue;

			const bool isConYardMcv = pUnit->Type && pUnit->Type->DeploysInto
				&& pUnit->Type->DeploysInto->ConstructionYard;

			if (isConYardMcv && !pUnit->IsDeploying && pUnit->CurrentMission != Mission::Unload)
			{
				auto [itSince, inserted] = g_McvUndeployedSinceFrame.try_emplace(pUnit->UniqueID, now);

				if (!inserted && now < itSince->second)
					itSince->second = now;

				const bool activelyFerried = NeuralAIv1Muscles::IsFootInTransportOp(pHouse, pUnit->UniqueID);

				if (!activelyFerried && (now - itSince->second) >= 900 && !HealthBelowPercent(pUnit, 35))
				{
					// 900-frame auto-redeploy safety fallback: if a folded or expansion MCV has wandered
					// or stalled for >= 900 frames without deploying, detach any stale task lease and
					// deploy it on the nearest legal build cell on its current landmass.
					if (auto const* const pStaleLease = FindUnitLease(*pState, pUnit->UniqueID);
						pStaleLease && pStaleLease->TaskId != V2TaskNone)
					{
						const uint16_t staleTaskId = pStaleLease->TaskId;
						DetachUnitFromTask(pHouse, pUnit->UniqueID, staleTaskId);

						if (auto* const pStaleTask = FindActiveTask(*pState, staleTaskId))
							std::erase(pStaleTask->MemberUids, pUnit->UniqueID);
					}

					if (CanDeployMcvFootprintAtV2(pHouse, pUnit, pUnit->Type->DeploysInto, here)
						&& TryUnpackDeployerV2(pHouse, pUnit))
					{
						continue;
					}

					const CellStruct emergencySpot = FindValidMcvDeployCellNearV2(pHouse, pUnit, here);

					if (emergencySpot != CellStruct::Empty)
					{
						if (CellClass* const pSpotCell = MapClass::Instance.TryGetCellAt(emergencySpot))
						{
							const bool alreadyGoingThere = pUnit->CurrentMission == Mission::Move
								&& pUnit->Destination != nullptr
								&& ManhattanDist(CellClass::Coord2Cell(pUnit->Destination->GetCoords()), emergencySpot) <= 1;

							if (!alreadyGoingThere)
							{
								pUnit->ClearMegaMissionData();
								pUnit->SetTarget(nullptr);
								V2SyncArchiveTarget(pUnit, emergencySpot);
								NeuralAIv1Muscles::IssueMoveOrder(pUnit, pSpotCell, 0.5);
							}
						}
					}

					continue;
				}
			}

			// Sole-ConYard recovery: if the house owns zero Construction Yards anywhere on the map,
			// immediately unpack any free ConYard MCV on its current safe ground (including homeZone)
			// so building production resumes instead of stalling with floating cash.
			if (pHouse->ConYards.Count == 0 && isConYardMcv)
			{
				if (pUnit->CurrentMission != Mission::Move && pUnit->QueuedMission != Mission::Move)
					GuideAndDeployMcvOnSameLandmassV2(pHouse, pUnit, here, 0u, 0u);

				continue;
			}

			if (mcvZone == homeZone)
			{
				// Backup (Plan B) & Expansion home-zone auto-deploy: if a free, unleased ConYard MCV is
				// sitting idle on homeZone while the house already has >= 1 ConYard, send it to a safe
				// uncolonized ore/expansion node on the same landmass (or a safe anti-snipe offset spot
				// >= 12 cells away from existing ConYards) and unpack it so Q0 build speed scales up.
				auto const* const pHomeMcvLease = FindUnitLease(*pState, pUnit->UniqueID);
				const bool unleasedIdleConYardMcv = (!pHomeMcvLease || pHomeMcvLease->TaskId == V2TaskNone)
					&& pUnit->Type && pUnit->Type->DeploysInto && pUnit->Type->DeploysInto->ConstructionYard
					&& !pUnit->IsDeploying
					&& (pUnit->CurrentMission == Mission::Guard || pUnit->CurrentMission == Mission::Area_Guard)
					&& pUnit->QueuedMission != Mission::Move;

				if (unleasedIdleConYardMcv && !HasHostileThreatNearCellV2(pHouse, here, 10))
				{
					auto cellHasUsefulWaterWithin = [](CellStruct center, int radiusCells) noexcept -> bool
					{
						if (center == CellStruct::Empty)
							return false;

						for (int dy = -radiusCells; dy <= radiusCells; ++dy)
						{
							const int rem = radiusCells - std::abs(dy);

							for (int dx = -rem; dx <= rem; ++dx)
							{
								const CellStruct wc {
									static_cast<short>(center.X + dx),
									static_cast<short>(center.Y + dy)
								};
								auto const pWC = MapClass::Instance.TryGetCellAt(wc);

								if (pWC && pWC->LandType == LandType::Water
									&& NeuralAIv1Muscles::IsUsefulWaterCellForV2(wc))
								{
									return true;
								}
							}
						}

						return false;
					};

					bool mapNeedsCoastalNavalYard = false;

					if (pHouse->NumShipyards == 0)
					{
						bool anyCrossWaterNode = false;

						for (uint8_t ni = 1u; ni < graph.NodeCount && ni < MAX_SPATIAL_NODES; ++ni)
						{
							if ((graph.EdgeMatrix[0][ni] & (EdgeBit::SameGroundZone | EdgeBit::IntactBridge)) == 0u
								&& (graph.NodeMeta[ni].GroundZone > 1 || graph.NodeMeta[ni].WaterZone > 0))
							{
								anyCrossWaterNode = true;
								break;
							}
						}

						if (anyCrossWaterNode)
						{
							bool existingCyNearWater = false;

							for (auto const pCy : pHouse->ConYards)
							{
								if (pCy && pCy->IsAlive && !pCy->InLimbo
									&& cellHasUsefulWaterWithin(pCy->GetMapCoords(), 18))
								{
									existingCyNearWater = true;
									break;
								}
							}

							mapNeedsCoastalNavalYard = !existingCyNearWater;
						}
					}

					bool hasConYardOnHomeZone = false;

					for (auto const pCy : pHouse->ConYards)
					{
						if (pCy && pCy->IsAlive && !pCy->InLimbo && BuildingMatchesGroundZoneV2(pCy, homeZone))
						{
							hasConYardOnHomeZone = true;
							break;
						}
					}

					const int mcvPassSize = std::max(1, static_cast<int>(pUnit->GetTechnoType()->Size));
					bool hasOwnedMcvTransport = IsOrConvertsToSelfWaterCrosserV2(pUnit->Type);

					for (auto const pTrans : FootClass::Array)
					{
						if (hasOwnedMcvTransport)
							break;

						if (!pTrans || pTrans->Owner != pHouse || !pTrans->IsAlive || pTrans->InLimbo
							|| pTrans->Deactivated || pTrans->IsUnderEMP())
						{
							continue;
						}

						auto const pTransType = pTrans->GetTechnoType();

						if (!IsAmphibOrAirTransportTypeV2(pTransType))
							continue;

						const bool isAirCarryall = pTransType->WhatAmI() == AbstractType::AircraftType
							&& static_cast<const AircraftTypeClass*>(pTransType)->Carryall;
						auto const pTransExt = TechnoTypeExt::TryFetch(pTransType);
						const bool isExtCarryall = pTransExt && pTransExt->Carryall;

						if (isAirCarryall || isExtCarryall
							|| (!pTransType->OpenTopped
								&& pTransType->Passengers >= mcvPassSize
								&& static_cast<int>(pTransType->SizeLimit) >= mcvPassSize))
						{
							hasOwnedMcvTransport = true;
						}
					}

					bool anySafeOffHomeIsland = false;
					uint8_t bestOffHomeNode = V2InvalidNode;
					CellStruct bestOffHomeCell = CellStruct::Empty;
					int bestOffHomeZone = -1;
					int bestOffHomeScore = INT32_MIN;

					if (hasConYardOnHomeZone)
					{
						std::vector<int> enemyIslandZoneIds;
						std::vector<int> enemyIslandOwnArmy;

						for (uint8_t ni = 1u; ni < graph.NodeCount && ni < MAX_SPATIAL_NODES; ++ni)
						{
							const int nz = graph.NodeMeta[ni].GroundZone;

							if (nz <= 1 || nz == homeZone)
								continue;

							if ((graph.EdgeMatrix[0][ni] & (EdgeBit::SameGroundZone | EdgeBit::IntactBridge)) != 0u)
								continue;

							if (graph.NodeStats[ni].EnemyBuildingCost > 0
								|| (graph.NodeMeta[ni].AnchorFlags & AnchorEnemyBase) != 0u)
							{
								if (std::find(enemyIslandZoneIds.begin(), enemyIslandZoneIds.end(), nz) == enemyIslandZoneIds.end())
								{
									enemyIslandZoneIds.push_back(nz);
									enemyIslandOwnArmy.push_back(0);
								}
							}
						}

						if (!enemyIslandZoneIds.empty())
						{
							for (uint8_t ni = 1u; ni < graph.NodeCount && ni < MAX_SPATIAL_NODES; ++ni)
							{
								const int nz = graph.NodeMeta[ni].GroundZone;

								for (size_t ei = 0u; ei < enemyIslandZoneIds.size(); ++ei)
								{
									if (enemyIslandZoneIds[ei] == nz)
									{
										enemyIslandOwnArmy[ei] += graph.NodeStats[ni].OwnGroundPower;
										break;
									}
								}
							}
						}

						for (uint8_t ni = 1u; ni < graph.NodeCount && ni < MAX_SPATIAL_NODES; ++ni)
						{
							const int nz = graph.NodeMeta[ni].GroundZone;

							if (nz <= 1 || nz == homeZone || HouseHasBuildHubInZoneV2(pHouse, nz))
								continue;

							if ((graph.EdgeMatrix[0][ni] & (EdgeBit::SameGroundZone | EdgeBit::IntactBridge)) != 0u)
								continue;

							auto const& ns = graph.NodeStats[ni];
							bool isEnemyIslandZone = false;
							int islandOwnCombatVal = 0;

							for (size_t ei = 0u; ei < enemyIslandZoneIds.size(); ++ei)
							{
								if (enemyIslandZoneIds[ei] == nz)
								{
									isEnemyIslandZone = true;
									islandOwnCombatVal = enemyIslandOwnArmy[ei];
									break;
								}
							}

							const bool clearedEnemyBeachhead = isEnemyIslandZone && ns.EnemyBuildingCost == 0;

							if (ns.OwnBuildingCost > 0 || ns.OwnConYardOrMcvCount > 0
								|| ns.EnemyBuildingCost > 0 || ns.EnemyGroundArmyVal >= 400
								|| (!clearedEnemyBeachhead && (graph.NodeMeta[ni].AnchorFlags & AnchorEnemyBase) != 0u))
							{
								continue;
							}

							const CellStruct nc = SafeNodeCell(graph, ni);

							if (nc == CellStruct::Empty || HasHostileThreatNearCellV2(pHouse, nc, 14))
								continue;

							anySafeOffHomeIsland = true;

							bool claimedByOtherMcv = false;

							for (auto const& t : pState->ActiveTasks)
							{
								if (t.State != V2TaskState::Completed && t.State != V2TaskState::Aborted
									&& !t.MemberUids.empty()
									&& (t.RoleMask & RoleBit(V2RoleId::HarvesterMCV)) != 0u
									&& t.TargetGroundZone == nz)
								{
									claimedByOtherMcv = true;
									break;
								}
							}

							if (claimedByOtherMcv)
								continue;

							const int dist = ManhattanDist(here, nc);
							const bool hasOre = ns.FogFairOreVal > 0
								|| (graph.NodeMeta[ni].AnchorFlags & AnchorOreField) != 0u;
							const int oreScore = hasOre ? (1800 + std::min(1200, ns.FogFairOreVal / 4)) : 0;
							const int techScore = (ns.NeutralTechScore > 0
								|| (graph.NodeMeta[ni].AnchorFlags & AnchorTechBuilding) != 0u) ? 400 : 0;
							const int beachheadScore = isEnemyIslandZone
								? ((islandOwnCombatVal >= 1000) ? 2800 : 900)
								: 0;
							const int distScore = (dist < 75)
								? (1500 - dist * 16)
								: ((dist <= 120) ? (-dist * 24) : (-3000 - dist * 32));
							const int sc = oreScore + techScore + beachheadScore + distScore;

							if (sc > bestOffHomeScore)
							{
								bestOffHomeScore = sc;
								bestOffHomeNode = ni;
								bestOffHomeCell = nc;
								bestOffHomeZone = nz;
							}
						}
					}

					const bool canCarryOffHomeNow = bestOffHomeCell != CellStruct::Empty
						&& (IsOrConvertsToSelfWaterCrosserV2(pUnit->Type)
							|| NeuralAIv1Muscles::CanHouseCarryNow(pHouse, pUnit->Type, here, bestOffHomeCell));
					const bool canBuildOrOwnsMcvTrans = hasOwnedMcvTransport || canCarryOffHomeNow;

					bool homeLandHasExpansionRoom = graph.Intel.FreeOreHomeCount > 0;

					if (!homeLandHasExpansionRoom && now < 2700 && graph.Intel.ExploredPctQ10 < 512)
					{
						for (uint8_t ni = 1u; ni < graph.NodeCount && ni < MAX_SPATIAL_NODES; ++ni)
						{
							if (graph.NodeMeta[ni].GroundZone == mcvZone
								&& ManhattanDist(SafeNodeCell(graph, ni), homeAnchor) >= 20)
							{
								homeLandHasExpansionRoom = true;
								break;
							}
						}
					}

					const bool deferSweepIslandForHomeOre = pHouse->ConYards.Count < 2
						&& !hasOwnedMcvTransport
						&& homeLandHasExpansionRoom;
					const bool mcvWaitOnCooldown = now < pState->McvTransportWaitCooldownUntilFrame;

					// Archipelago colonization priority: hold a spare home-zone MCV for an off-home island only when
					// the house actually owns or can build an MCV-capable carrier, capped at a hard 900-frame wait timeout.
					if (hasConYardOnHomeZone
						&& anySafeOffHomeIsland
						&& canBuildOrOwnsMcvTrans
						&& !deferSweepIslandForHomeOre
						&& !mcvWaitOnCooldown
						&& !(mapNeedsCoastalNavalYard && !hasOwnedMcvTransport && !canCarryOffHomeNow && pHouse->NumShipyards == 0))
					{
						if (pState->McvTransportWaitStartFrame < 0 || now < pState->McvTransportWaitStartFrame)
							pState->McvTransportWaitStartFrame = now;

						const bool mcvWaitTimedOut = (now - pState->McvTransportWaitStartFrame) >= 900;

						if (!mcvWaitTimedOut)
						{
							anyHomeMcvWaitingTransport = true;

							if (bestOffHomeNode != V2InvalidNode && bestOffHomeCell != CellStruct::Empty && bestOffHomeZone > 1)
							{
								if (canCarryOffHomeNow)
								{
									const CellStruct offDeploySpot = FindValidMcvDeployCellNearV2(pHouse, pUnit, bestOffHomeCell);
									const CellStruct crossGoal = (offDeploySpot != CellStruct::Empty
										&& MapClass::Instance.GetMovementZoneType(offDeploySpot, MovementZone::Normal, false) == bestOffHomeZone)
										? offDeploySpot
										: bestOffHomeCell;

									EnforceActiveTaskCapacity(pHouse, *pState, graph);

									if (pState->ActiveTasks.size() < V2MaxActiveTasks)
									{
										V2TacticalTask colTask {};
										colTask.TaskId = AllocateTaskId(*pState);
										colTask.Primitive = V2PrimitiveId::ExpandOrFortifyZone;
										colTask.TargetNodeId = bestOffHomeNode;
										colTask.Posture = static_cast<uint8_t>(V2Posture::Standard);
										colTask.RoleMask = RoleBit(V2RoleId::HarvesterMCV);
										colTask.PrimaryRole = static_cast<uint8_t>(V2RoleId::HarvesterMCV);
										colTask.State = V2TaskState::Moving;
										colTask.AnchorCell = crossGoal;
										colTask.StagingCell = homeAnchor;
										colTask.TargetGroundZone = bestOffHomeZone;
										colTask.CreatedFrame = now;
										colTask.StateEnteredFrame = now;
										colTask.LastProgressFrame = now;
										colTask.MaxDurationFrames = 7200;
										const int32_t mcvVal = UnitValueEstimate(pUnit->Type);

										if (AttachUnitToTask(pHouse, colTask, pUnit, V2TaskPriority::RoutineTask,
												V2LeaseMode::EnterOrDeploy, static_cast<uint8_t>(V2RoleId::HarvesterMCV), mcvVal))
										{
											colTask.ValueCommitted = mcvVal;
											colTask.InitialMemberCount = 1;
											SetUnitLeaseMode(pHouse, pUnit->UniqueID, V2LeaseMode::EnterOrDeploy,
												V2TaskPriority::RoutineTask, crossGoal);
											ArmColonyBuildDirectiveV2(pHouse, colTask.TaskId, bestOffHomeNode, crossGoal, bestOffHomeZone);
											pState->ActiveTasks.push_back(std::move(colTask));
											IssueMemberGroundOrTransportOrder(pHouse, pState->ActiveTasks.back(), pUnit, crossGoal, true, false);
										}
									}
								}
								else
								{
									NeuralAIv1Muscles::NoteCommanderWaterDemandForV2(pHouse, here, bestOffHomeCell, mcvPassSize, mcvPassSize);
								}
							}

							continue;
						}

						pState->McvTransportWaitStartFrame = -1;
						pState->McvTransportWaitCooldownUntilFrame = now + 900;
					}

					CellStruct expandGoal = CellStruct::Empty;
					uint8_t expandNodeId = 0u;
					bool coastalBeachheadChosen = false;

					// Preserve committed multi-hop destination across intermediate GroundRouteHop legs so the MCV
					// finishes reaching and unpacking at its chosen outpost instead of recalculating mid-journey.
					if (pUnit->ArchiveTarget)
					{
						const CellStruct committedCell = CellClass::Coord2Cell(pUnit->ArchiveTarget->GetCoords());

						if (committedCell != CellStruct::Empty
							&& MapClass::Instance.IsWithinUsableArea(committedCell, true)
							&& MapClass::Instance.GetMovementZoneType(committedCell, MovementZone::Normal, false) == mcvZone
							&& !HasHostileThreatNearCellV2(pHouse, committedCell, 12))
						{
							int minCyDistToCommitted = INT32_MAX;

							for (auto const pCy : pHouse->ConYards)
							{
								if (pCy && pCy->IsAlive && !pCy->InLimbo)
									minCyDistToCommitted = std::min(minCyDistToCommitted, ManhattanDist(committedCell, pCy->GetMapCoords()));
							}

							const bool committedHasCoast = !mapNeedsCoastalNavalYard
								|| cellHasUsefulWaterWithin(committedCell, 6);

							if (minCyDistToCommitted >= 12 && committedHasCoast)
							{
								expandGoal = committedCell;
								coastalBeachheadChosen = mapNeedsCoastalNavalYard;
							}
						}
					}

					if (expandGoal == CellStruct::Empty && mapNeedsCoastalNavalYard)
					{
						LTRBStruct bounds = MapClass::Instance.MapCoordBounds;

						if (bounds.Right <= bounds.Left || bounds.Bottom <= bounds.Top)
							bounds = LTRBStruct { 0, 0, 255, 255 };

						int bestCoastDist = INT32_MAX;

						for (int y = std::max(4, bounds.Top + 4); y <= bounds.Bottom - 4; y += 3)
						{
							for (int x = std::max(4, bounds.Left + 4); x <= bounds.Right - 4; x += 3)
							{
								const CellStruct cand { static_cast<short>(x), static_cast<short>(y) };

								if (!MapClass::Instance.IsWithinUsableArea(cand, true))
									continue;

								if (MapClass::Instance.GetMovementZoneType(cand, MovementZone::Normal, false) != mcvZone)
									continue;

								const int approxDist = ManhattanDist(here, cand);

								if (approxDist >= bestCoastDist + 10)
									continue;

								if (!cellHasUsefulWaterWithin(cand, 6))
									continue;

								int minCyDist = INT32_MAX;

								for (auto const pCy : pHouse->ConYards)
								{
									if (pCy && pCy->IsAlive && !pCy->InLimbo)
										minCyDist = std::min(minCyDist, ManhattanDist(cand, pCy->GetMapCoords()));
								}

								if (minCyDist < 12 || HasHostileThreatNearCellV2(pHouse, cand, 14))
									continue;

								const CellStruct spot = FindValidMcvDeployCellNearV2(pHouse, pUnit, cand);

								if (spot == CellStruct::Empty
									|| MapClass::Instance.GetMovementZoneType(spot, MovementZone::Normal, false) != mcvZone
									|| !cellHasUsefulWaterWithin(spot, 6)
									|| HasHostileThreatNearCellV2(pHouse, spot, 12))
								{
									continue;
								}

								const int spotDist = ManhattanDist(here, spot);

								if (spotDist < bestCoastDist)
								{
									bestCoastDist = spotDist;
									expandGoal = spot;
									coastalBeachheadChosen = true;
								}
							}
						}

						if (coastalBeachheadChosen && expandGoal != CellStruct::Empty)
						{
							const uint8_t nearCoastNode = FindNearestSpatialNode(graph, expandGoal);

							if (nearCoastNode > 0u && nearCoastNode < graph.NodeCount
								&& graph.NodeMeta[nearCoastNode].GroundZone == mcvZone
								&& ManhattanDist(SafeNodeCell(graph, nearCoastNode), expandGoal) <= 22)
							{
								expandNodeId = nearCoastNode;
							}
						}
					}

					int bestScore = INT32_MIN;

					for (uint8_t ni = 1u; expandGoal == CellStruct::Empty && ni < graph.NodeCount && ni < MAX_SPATIAL_NODES; ++ni)
					{
						if (graph.NodeMeta[ni].GroundZone != mcvZone)
							continue;

						auto const& ns = graph.NodeStats[ni];

						if (ns.OwnBuildingCost > 0 || ns.EnemyBuildingCost > 0 || ns.EnemyGroundArmyVal >= 400)
							continue;

						const CellStruct nc = SafeNodeCell(graph, ni);

						if (nc == CellStruct::Empty || HasHostileThreatNearCellV2(pHouse, nc, 12))
							continue;

						int minCyDist = INT32_MAX;

						for (auto const pCy : pHouse->ConYards)
						{
							if (pCy && pCy->IsAlive && !pCy->InLimbo)
								minCyDist = std::min(minCyDist, ManhattanDist(nc, pCy->GetMapCoords()));
						}

						if (minCyDist < 14)
							continue;

						const bool isOreNode = ns.FogFairOreVal > 0 || (graph.NodeMeta[ni].AnchorFlags & AnchorOreField) != 0u;
						const int oreBonus = isOreNode ? (400 + std::min(1200, static_cast<int>(ns.FogFairOreVal) / 6)) : 0;
						const int techBonus = (ns.NeutralTechScore >= 40) ? 350 : 0;
						const int sc = oreBonus + techBonus - ManhattanDist(here, nc) * 2;

						if (sc > bestScore)
						{
							bestScore = sc;
							expandGoal = nc;
							expandNodeId = ni;
						}
					}

					if (expandGoal == CellStruct::Empty)
					{
						// Safe anti-snipe backup offset around home base (12..20 cells from existing ConYards)
						const CellStruct refCell = (pHouse->ConYards.Count > 0 && pHouse->ConYards[0])
							? pHouse->ConYards[0]->GetMapCoords()
							: here;
						static constexpr int Offsets[8][2] = {
							{ 14, 0 }, { -14, 0 }, { 0, 14 }, { 0, -14 },
							{ 12, 12 }, { -12, 12 }, { 12, -12 }, { -12, -12 }
						};
						int bestOffDist = INT32_MAX;

						for (int oi = 0; oi < 8; ++oi)
						{
							const CellStruct cand {
								static_cast<short>(refCell.X + Offsets[oi][0]),
								static_cast<short>(refCell.Y + Offsets[oi][1])
							};

							if (!MapClass::Instance.IsWithinUsableArea(cand, true))
								continue;

							if (MapClass::Instance.GetMovementZoneType(cand, MovementZone::Normal, false) != mcvZone)
								continue;

							if (HasHostileThreatNearCellV2(pHouse, cand, 12))
								continue;

							const CellStruct spot = FindValidMcvDeployCellNearV2(pHouse, pUnit, cand);

							if (spot == CellStruct::Empty)
								continue;

							const int d = ManhattanDist(here, spot);

							if (d < bestOffDist)
							{
								bestOffDist = d;
								expandGoal = spot;
							}
						}
					}

					const CellStruct finalMcvGoal = (expandGoal != CellStruct::Empty) ? expandGoal : here;
					const CellStruct deploySpot = FindValidMcvDeployCellNearV2(pHouse, pUnit, finalMcvGoal);
					uint16_t mcvIssuedTaskId = 0u;

					if (expandNodeId != 0u
						&& pState->ActiveTasks.size() < V2MaxActiveTasks
						&& deploySpot != CellStruct::Empty
						&& ManhattanDist(here, deploySpot) > 8)
					{
						V2TacticalTask mcvTask {};
						mcvTask.TaskId = AllocateTaskId(*pState);
						mcvTask.Primitive = V2PrimitiveId::ExpandOrFortifyZone;
						mcvTask.TargetNodeId = expandNodeId;
						mcvTask.Posture = static_cast<uint8_t>(V2Posture::Standard);
						mcvTask.RoleMask = RoleBit(V2RoleId::HarvesterMCV);
						mcvTask.PrimaryRole = static_cast<uint8_t>(V2RoleId::HarvesterMCV);
						mcvTask.State = V2TaskState::Moving;
						mcvTask.AnchorCell = finalMcvGoal;
						mcvTask.StagingCell = homeAnchor;
						mcvTask.TargetGroundZone = mcvZone;
						mcvTask.CreatedFrame = now;
						mcvTask.StateEnteredFrame = now;
						mcvTask.LastProgressFrame = now;
						mcvTask.MaxDurationFrames = 7200;
						const int32_t mcvVal = UnitValueEstimate(pUnit->Type);

						if (AttachUnitToTask(pHouse, mcvTask, pUnit, V2TaskPriority::RoutineTask,
								V2LeaseMode::EnterOrDeploy, static_cast<uint8_t>(V2RoleId::HarvesterMCV), mcvVal))
						{
							mcvTask.ValueCommitted = mcvVal;
							mcvTask.InitialMemberCount = 1;
							SetUnitLeaseMode(pHouse, pUnit->UniqueID, V2LeaseMode::EnterOrDeploy,
								V2TaskPriority::RoutineTask, deploySpot);
							pState->ActiveTasks.push_back(std::move(mcvTask));
							mcvIssuedTaskId = pState->ActiveTasks.back().TaskId;
						}
					}

					if (coastalBeachheadChosen && deploySpot != CellStruct::Empty)
					{
						ZoneBuildDirective navalDir {};
						navalDir.TaskId = mcvIssuedTaskId;
						navalDir.TargetNodeId = expandNodeId;
						navalDir.Kind = V2BuildDirectiveKind::NavalYard;
						navalDir.Priority = 4u;
						navalDir.AnchorCell = deploySpot;
						navalDir.GroundZone = mcvZone;
						navalDir.CreatedFrame = now;
						navalDir.UntilFrame = now + 3600;
						navalDir.BuildingsWanted = 1u;
						SetZoneBuildDirective(pHouse, navalDir);
					}

					GuideAndDeployMcvOnSameLandmassV2(pHouse, pUnit, finalMcvGoal,
						mcvIssuedTaskId, (mcvIssuedTaskId != 0u) ? expandNodeId : 0u);
				}

				continue;
			}

			// An MCV that reached an uncolonized off-home island never crosses back: it unfolds on the
			// nearest valid foundation where it stands instead of waiting for a ferry home under fire.
			const bool uncolonizedOffHome = !HouseHasBuildHubInZoneV2(pHouse, mcvZone);
			const bool underHostileThreat = !uncolonizedOffHome
				&& (HealthBelowPercent(pUnit, 65) || HasHostileThreatNearCellV2(pHouse, here, 12));

			if (underHostileThreat)
			{
				if (homeAnchor != CellStruct::Empty
					&& pUnit->CurrentMission != Mission::Move
					&& pUnit->QueuedMission != Mission::Move
					&& !pUnit->IsDeploying)
				{
					if (IsSelfWaterCrosser(pUnit->Type))
					{
						if (CellClass* const pHomeCell = MapClass::Instance.TryGetCellAt(homeAnchor))
							NeuralAIv1Muscles::IssueMoveOrder(pUnit, pHomeCell, 3.0);
					}
					else if (!NeuralAIv1Muscles::IsFootInTransportOp(pHouse, pUnit->UniqueID))
					{
						const int passSize = std::max(1, static_cast<int>(pUnit->Type->TechnoTypeClass::Size));

						if (!NeuralAIv1Muscles::CanHouseCarryWithOwnedTransport(pHouse, pUnit->Type, here, homeAnchor))
							NeuralAIv1Muscles::NoteCommanderWaterDemandForV2(pHouse, here, homeAnchor, passSize, passSize);

						if (NeuralAIv1Muscles::CanHouseCarryNow(pHouse, pUnit->Type, here, homeAnchor))
						{
							NeuralAIv1Muscles::RequestCommanderTransport(pHouse, pUnit, homeAnchor,
								0u, 0u, static_cast<uint8_t>(V2Posture::Cautious), 0u);
						}
					}
				}

				continue;
			}

			if (pUnit->CurrentMission == Mission::Move || pUnit->QueuedMission == Mission::Move)
				continue;

			if (!uncolonizedOffHome)
				continue;

			// A live task that targets this very island already guides the MCV onto its foundation.
			if (auto const* const pIslandLease = FindUnitLease(*pState, pUnit->UniqueID);
				pIslandLease && pIslandLease->TaskId != V2TaskNone)
			{
				auto const* const pIslandTask = FindActiveTask(*pState, pIslandLease->TaskId);

				if (pIslandTask && pIslandTask->TargetGroundZone == mcvZone
					&& (pIslandTask->Primitive == V2PrimitiveId::ExpandOrFortifyZone
						|| pIslandTask->Primitive == V2PrimitiveId::AmphibiousOrAirborneAssaultZone))
				{
					continue;
				}
			}

			GuideAndDeployMcvOnSameLandmassV2(pHouse, pUnit, here, 0u, 0u);
		}

		if (!anyHomeMcvWaitingTransport)
			pState->McvTransportWaitStartFrame = -1;

		// Water-building deployer safety sweep: unpack any free unleased water-building deployer
		// already floating on safe open water, or rescue an idle deployer when 0 buildings of that
		// type exist (routing away from a besieged home island toward a safe distant water zone).
		for (auto const pUnit : UnitClass::Array)
		{
			if (campaignRestricted)
				break;

			if (!pUnit || pUnit->Owner != pHouse || !pUnit->IsAlive || pUnit->InLimbo
				|| !IsWaterBuildingDeployerV2(pUnit) || pUnit->IsDeploying
				|| pUnit->CurrentMission == Mission::Move || pUnit->QueuedMission == Mission::Move
				|| pUnit->CurrentMission == Mission::Unload)
			{
				continue;
			}

			if (auto const* pLease = FindUnitLease(*pState, pUnit->UniqueID);
				pLease && pLease->TaskId != V2TaskNone)
			{
				continue;
			}

			auto const pDep = pUnit->Type ? pUnit->Type->DeploysInto : nullptr;

			if (!pDep)
				continue;

			const CellStruct here = pUnit->GetMapCoords();
			auto const pHereCell = MapClass::Instance.TryGetCellAt(here);
			const bool onWaterNow = pHereCell && pHereCell->LandType == LandType::Water;

			if (onWaterNow && !HasHostileThreatNearCellV2(pHouse, here, 10)
				&& CanDeployMcvFootprintAtV2(pHouse, pUnit, pDep, here))
			{
				TryUnpackDeployerV2(pHouse, pUnit);
				continue;
			}

			const int ownedSameWaterBld = BuildingTypeExt::CountOwnedNowWithDeployOrUpgrade(pDep, pHouse);

			if (!onWaterNow && ownedSameWaterBld > 0)
				continue;

			const bool homeSieged = (graph.NodeCount > 0u && graph.NodeStats[0].OwnUnderAttackUrgency > 0)
				|| HasHostileThreatNearCellV2(pHouse, here, 16);
			CellStruct chosenAnchor = here;
			int bestNodeDist = homeSieged ? -1 : INT32_MAX;

			for (uint8_t ni = 0u; ni < graph.NodeCount && ni < MAX_SPATIAL_NODES; ++ni)
			{
				if (graph.NodeMeta[ni].WaterZone <= 0)
					continue;

				if ((graph.NodeMeta[ni].AnchorFlags & AnchorEnemyBase) != 0u
					&& graph.NodeStats[ni].EnemyBuildingCost > 0)
				{
					continue;
				}

				const CellStruct nc = SafeNodeCell(graph, ni);

				if (nc == CellStruct::Empty || HasHostileThreatNearCellV2(pHouse, nc, 12))
					continue;

				const int dist = ManhattanDist(here, nc);

				if (homeSieged ? (dist > bestNodeDist) : (dist < bestNodeDist))
				{
					bestNodeDist = dist;
					chosenAnchor = nc;
				}
			}

			GuideAndDeployMcvOnSameLandmassV2(pHouse, pUnit, chosenAnchor, 0u, 0u);
		}

		// Deployable-Barracks island conquest sweep (100% mod-agnostic, e.g. DeploysInto->Factory == InfantryType):
		// unpack any free deployable Barracks already on a safe off-home island lacking an own Barracks, or route/ferry
		// an idle deployable Barracks directly onto an explored island with uncaptured tech buildings so local Engineers
		// spawn on-island without risking single-engineer water crossings.
		for (auto const pUnit : UnitClass::Array)
		{
			if (campaignRestricted)
				break;

			if (!pUnit || pUnit->Owner != pHouse || !pUnit->IsAlive || pUnit->InLimbo
				|| !IsInfantryFactoryDeployerV2(pUnit) || pUnit->IsDeploying
				|| pUnit->CurrentMission == Mission::Move || pUnit->QueuedMission == Mission::Move
				|| pUnit->CurrentMission == Mission::Unload
				|| NeuralAIv1Muscles::IsFootInTransportOp(pHouse, pUnit->UniqueID))
			{
				continue;
			}

			if (auto const* pLease = FindUnitLease(*pState, pUnit->UniqueID);
				pLease && pLease->TaskId != V2TaskNone)
			{
				continue;
			}

			const CellStruct here = pUnit->GetMapCoords();
			const int unitZone = MapClass::Instance.GetMovementZoneType(here, MovementZone::Normal, pUnit->OnBridge);

			if (unitZone <= 1)
				continue;

			if (unitZone != homeZone
				&& !HouseHasBarracksInZoneV2(pHouse, unitZone)
				&& !HasHostileThreatNearCellV2(pHouse, here, 10))
			{
				GuideAndDeployMcvOnSameLandmassV2(pHouse, pUnit, here, 0u, 0u);
				continue;
			}

			CellStruct bestTechCell = CellStruct::Empty;
			int bestTechZone = -1;
			int bestTechScore = INT32_MIN;

			for (auto const pBld : BuildingClass::Array)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type
					|| !pBld->Type->Capturable || pBld->Type->InvisibleInGame || pBld->Type->CanBeOccupied)
				{
					continue;
				}

				const bool neutral = !pBld->Owner || pBld->Owner->IsNeutral();
				const bool hostile = !neutral && IsHostileHouse(pHouse, pBld->Owner);

				if (!neutral && !(hostile && IsEnemyBuildingKnownToV2(pHouse, pBld)))
					continue;

				const CellStruct tc = pBld->GetMapCoords();

				if (neutral && !IsCellExploredByV2(pHouse, tc))
					continue;

				const int tz = BuildingGroundZoneV2(pBld);

				if (tz <= 1 || tz == homeZone || tz == unitZone || HouseHasBarracksInZoneV2(pHouse, tz))
					continue;

				if (HasHostileThreatNearCellV2(pHouse, tc, 10))
					continue;

				bool otherBarracksDeployerBound = false;

				for (auto const pOther : UnitClass::Array)
				{
					if (!pOther || pOther == pUnit || pOther->Owner != pHouse || !pOther->IsAlive
						|| !IsInfantryFactoryDeployerV2(pOther))
					{
						continue;
					}

					if (!pOther->InLimbo
						&& MapClass::Instance.GetMovementZoneType(pOther->GetMapCoords(), MovementZone::Normal, pOther->OnBridge) == tz)
					{
						otherBarracksDeployerBound = true;
						break;
					}

					if (auto const* pOLease = FindUnitLease(*pState, pOther->UniqueID);
						pOLease && pOLease->GoalCell != CellStruct::Empty
						&& MapClass::Instance.GetMovementZoneType(pOLease->GoalCell, MovementZone::Normal, false) == tz)
					{
						otherBarracksDeployerBound = true;
						break;
					}
				}

				if (otherBarracksDeployerBound)
					continue;

				if (!IsSelfWaterCrosser(pUnit->Type)
					&& !NeuralAIv1Muscles::CanHouseCarryNow(pHouse, pUnit->Type, here, tc))
				{
					continue;
				}

				const int cashWorth = (pBld->Type->ProduceCashAmount > 0 || pBld->Type->ProduceCashStartup > 0) ? 800 : 350;
				const int sc = cashWorth - ManhattanDist(here, tc) * 2;

				if (sc > bestTechScore)
				{
					bestTechScore = sc;
					bestTechCell = tc;
					bestTechZone = tz;
				}
			}

			if (bestTechCell == CellStruct::Empty || bestTechZone <= 1)
				continue;

			const CellStruct deploySpot = FindValidMcvDeployCellNearV2(pHouse, pUnit, bestTechCell);
			const CellStruct crossGoal = (deploySpot != CellStruct::Empty
				&& MapClass::Instance.GetMovementZoneType(deploySpot, MovementZone::Normal, false) == bestTechZone)
				? deploySpot
				: bestTechCell;

			uint8_t bestNodeId = 0u;
			int bestNodeDist = INT32_MAX;

			for (uint8_t ni = 1u; ni < graph.NodeCount && ni < MAX_SPATIAL_NODES; ++ni)
			{
				if (graph.NodeMeta[ni].GroundZone != bestTechZone)
					continue;

				const CellStruct nc = SafeNodeCell(graph, ni);

				if (nc == CellStruct::Empty)
					continue;

				const int nd = ManhattanDist(nc, crossGoal);

				if (nd < bestNodeDist)
				{
					bestNodeDist = nd;
					bestNodeId = ni;
				}
			}

			if (pState->ActiveTasks.size() < V2MaxActiveTasks)
			{
				V2TacticalTask barTask {};
				barTask.TaskId = AllocateTaskId(*pState);
				barTask.Primitive = V2PrimitiveId::ExpandOrFortifyZone;
				barTask.TargetNodeId = bestNodeId;
				barTask.Posture = static_cast<uint8_t>(V2Posture::Standard);
				barTask.RoleMask = RoleBit(V2RoleId::HarvesterMCV);
				barTask.PrimaryRole = static_cast<uint8_t>(V2RoleId::HarvesterMCV);
				barTask.State = V2TaskState::Moving;
				barTask.AnchorCell = crossGoal;
				barTask.StagingCell = homeAnchor;
				barTask.TargetGroundZone = bestTechZone;
				barTask.CreatedFrame = now;
				barTask.StateEnteredFrame = now;
				barTask.LastProgressFrame = now;
				barTask.MaxDurationFrames = 7200;
				const int32_t barVal = UnitValueEstimate(pUnit->Type);

				if (AttachUnitToTask(pHouse, barTask, pUnit, V2TaskPriority::RoutineTask,
						V2LeaseMode::EnterOrDeploy, static_cast<uint8_t>(V2RoleId::HarvesterMCV), barVal))
				{
					barTask.ValueCommitted = barVal;
					barTask.InitialMemberCount = 1;
					SetUnitLeaseMode(pHouse, pUnit->UniqueID, V2LeaseMode::EnterOrDeploy,
						V2TaskPriority::RoutineTask, crossGoal);
					pState->ActiveTasks.push_back(std::move(barTask));
					IssueMemberGroundOrTransportOrder(pHouse, pState->ActiveTasks.back(), pUnit, crossGoal, true, false);
					continue;
				}
			}

			if (IsSelfWaterCrosser(pUnit->Type))
			{
				if (CellClass* const pGoalCell = MapClass::Instance.TryGetCellAt(crossGoal))
				{
					V2SyncArchiveTarget(pUnit, crossGoal);
					NeuralAIv1Muscles::IssueMoveOrder(pUnit, pGoalCell, 1);
				}
			}
			else
			{
				NeuralAIv1Muscles::RequestCommanderTransport(pHouse, pUnit, crossGoal,
					0u, bestNodeId, static_cast<uint8_t>(V2Posture::Standard), 0u);
			}
		}

		// Orphaned & stalled loaded transport recovery sweep: if a hovercraft, carryall, or vehicle-carrying
		// transport is idle in Guard/Sleep with passengers aboard (e.g. miners, MCVs, or vehicles trapped
		// after an ended/stalled transport op or failed beach-lip unload), drive it to flat clear shore
		// with open adjacent land and unload so cargo is never permanently entombed.
		if (now < pState->LastOrphanTransSweepFrame || now - pState->LastOrphanTransSweepFrame >= 15)
		{
			pState->LastOrphanTransSweepFrame = now;

			auto rescueOrphanTransport = [&](FootClass* pTrans) noexcept
			{
				if (!pTrans || pTrans->Owner != pHouse || !pTrans->IsAlive || pTrans->InLimbo
					|| pTrans->Passengers.NumPassengers <= 0
					|| pTrans->Deactivated || pTrans->IsUnderEMP())
				{
					return;
				}

				auto const pType = pTrans->GetTechnoType();

				if (!pType || pType->OpenTopped || pType->Gunner || pType->Passengers <= 0
					|| pType->ResourceGatherer || pType->Enslaves != nullptr
					|| pType->Spawns != nullptr || IsDeployerVehicle(pTrans) || IsHarvesterUnit(pTrans)
					|| NeuralAIv1Muscles::HasNoManualTransportTags(pType))
				{
					return;
				}

				auto const pTypeExt = TechnoTypeExt::TryFetch(const_cast<TechnoTypeClass*>(pType));

				if (pTypeExt && pTypeExt->NoManualUnload.Get(false))
					return;

				if (NeuralAIv1Muscles::IsFootInLandTaxi(pHouse, pTrans->UniqueID))
				{
					g_LoadedTransIdleSinceFrame.erase(pTrans->UniqueID);
					return;
				}

				// Non-naval closed transports carrying only infantry are recruited by V2's neural tasks.
				if (IsLoadedAssaultTransportV2(pHouse, pTrans))
				{
					g_LoadedTransIdleSinceFrame.erase(pTrans->UniqueID);
					return;
				}

				const Mission m = pTrans->CurrentMission;
				const bool isIdleMission = (m == Mission::Guard || m == Mission::Area_Guard || m == Mission::Sleep);
				const bool isHover = pType->SpeedType == SpeedType::Hover;
				// HoverLocomotionClass keeps Is_Moving() true while floating/bobbing in place;
				// rely on mission + Destination check for hovercrafts so stranded cargo still recovers.
				const bool movingNow = !isHover && pTrans->Locomotor && pTrans->Locomotor->Is_Moving();
				const CellStruct here = pTrans->GetMapCoords();
				const bool hasActiveDest = pTrans->Destination != nullptr
					&& ManhattanDist(here, CellClass::Coord2Cell(pTrans->Destination->GetCoords())) > 2;

				if (!isIdleMission || movingNow || hasActiveDest)
				{
					g_LoadedTransIdleSinceFrame.erase(pTrans->UniqueID);
					return;
				}

				auto [itIdle, inserted] = g_LoadedTransIdleSinceFrame.try_emplace(pTrans->UniqueID, now);

				if (!inserted && now < itIdle->second)
					itIdle->second = now;

				const int32_t idleFrames = now - itIdle->second;
				const bool inTransportOp = NeuralAIv1Muscles::IsFootInTransportOp(pHouse, pTrans->UniqueID);
				auto const* const pLease = FindUnitLease(*pState, pTrans->UniqueID);
				const bool hasActiveLease = pLease && pLease->TaskId != V2TaskNone;

				// Unleased orphaned transports recover immediately; transports still marked inside
				// a TransportOp or task lease recover if they sit stationary in Guard for >= 240 frames.
				if ((inTransportOp || hasActiveLease) && idleFrames < 240)
					return;

				if (inTransportOp && !NeuralAIv1Muscles::ReleaseStalledTransportForV2(pHouse, pTrans->UniqueID, idleFrames))
					return;

				const bool isAir = pTrans->WhatAmI() == AbstractType::Aircraft;
				const bool isAirCarryall = isAir && static_cast<const AircraftTypeClass*>(pType)->Carryall;
				const bool isExtCarryall = pTypeExt && pTypeExt->Carryall.Get();
				const bool isCarryall = isAirCarryall || isExtCarryall;

				const TechnoTypeClass* pPassType = nullptr;
				bool hasHarvesterOrMinerCargo = false;
				int heaviestPassSize = -1;

				for (FootClass* pPass = pTrans->Passengers.GetFirstPassenger();
					pPass != nullptr;
					pPass = abstract_cast<FootClass*>(pPass->NextObject))
				{
					const TechnoTypeClass* const pPT = pPass->GetTechnoType();

					if (!pPT)
						continue;

					if (IsHarvesterUnit(pPass) || pPT->Enslaves != nullptr)
						hasHarvesterOrMinerCargo = true;

					const int passWeight = static_cast<int>(pPT->Size)
						+ ((pPass->WhatAmI() == AbstractType::Unit) ? 100 : 0);

					if (!pPassType || passWeight > heaviestPassSize)
					{
						pPassType = pPT;
						heaviestPassSize = passWeight;
					}
				}

				const bool cargoNeedsWater = pPassType != nullptr && pPassType->Naval
					&& pPassType->SpeedType != SpeedType::Hover
					&& pPassType->SpeedType != SpeedType::Amphibious
					&& pPassType->MovementZone != MovementZone::Amphibious
					&& pPassType->MovementZone != MovementZone::AmphibiousDestroyer
					&& pPassType->MovementZone != MovementZone::AmphibiousCrusher;
				const int transZone = isAir
					? -1
					: MapClass::Instance.GetMovementZoneType(here, pType->MovementZone, pTrans->OnBridge);

				auto isPassClearAtCell = [&](CellStruct c, bool allowOccupied) noexcept -> bool
				{
					if (!MapClass::Instance.IsWithinUsableArea(c, true))
						return false;

					auto const pCell = MapClass::Instance.TryGetCellAt(c);

					if (!pCell || pCell->GetBuilding() || pCell->LandType == LandType::Rock
						|| pCell->LandType == LandType::Wall || pCell->SlopeIndex != 0)
					{
						return false;
					}

					if (!allowOccupied && pCell->FirstObject != nullptr)
						return false;

					if (cargoNeedsWater)
					{
						if (pCell->LandType != LandType::Water)
							return false;
					}
					else if (pCell->LandType == LandType::Water)
					{
						return false;
					}

					if (pPassType && !pCell->IsClearToMove(pPassType->SpeedType, false, false, -1, pPassType->MovementZone, -1, false))
						return false;

					return true;
				};

				auto hasAdjacentUnloadCell = [&](CellStruct center, bool allowOccupied) noexcept -> bool
				{
					for (int dy = -1; dy <= 1; ++dy)
					{
						for (int dx = -1; dx <= 1; ++dx)
						{
							if (dx == 0 && dy == 0)
								continue;

							const CellStruct adj {
								static_cast<short>(center.X + dx),
								static_cast<short>(center.Y + dy)
							};

							if (isPassClearAtCell(adj, allowOccupied))
								return true;
						}
					}

					return false;
				};

				auto hasClearAdjacentUnloadCell = [&](CellStruct center) noexcept -> bool
				{
					return hasAdjacentUnloadCell(center, false);
				};

				auto isValidDropCell = [&](CellStruct c, bool allowOccupied) noexcept -> CellClass*
				{
					if (!isPassClearAtCell(c, allowOccupied))
						return nullptr;

					auto const pCell = MapClass::Instance.TryGetCellAt(c);

					if (!pCell)
						return nullptr;

					if (!isAir)
					{
						if (!pCell->IsClearToMove(pType->SpeedType, false, false, -1, pType->MovementZone, -1, false))
							return nullptr;

						if (transZone > 0 && MapClass::Instance.GetMovementZoneType(c, pType->MovementZone, false) != transZone)
							return nullptr;
					}

					return pCell;
				};

				if (!isCarryall && !pTrans->OnBridge && pTrans->GetHeight() >= -16
					&& hasAdjacentUnloadCell(here, true)
					&& (isValidDropCell(here, true) != nullptr || isHover))
				{
					// UnitClass::Mission_Unload waits for Locomotor->Is_Moving() == false, which
					// hovercrafts never report while floating; put cargo ashore directly first.
					if (!isAir && NeuralAIv1Muscles::PutAshoreNowForV2(pTrans, -1) > 0)
					{
						pTrans->SetDestination(nullptr, true);
						pTrans->ClearNavigationList();
						pTrans->QueueMission(Mission::Guard, false);
						itIdle->second = now;
						return;
					}

					if (hasClearAdjacentUnloadCell(here) && isValidDropCell(here, true) != nullptr)
					{
						pTrans->SetDestination(nullptr, true);
						pTrans->ClearNavigationList();
						pTrans->QueueMission(Mission::Unload, true);
						itIdle->second = now;
						return;
					}
				}

				CellClass* pDropCell = nullptr;

				auto scanRadialDrop = [&](int rStart, int rEnd, int step) noexcept
				{
					for (int r = rStart; r <= rEnd && !pDropCell; r += step)
					{
						for (int dy = -r; dy <= r && !pDropCell; dy += step)
						{
							for (int dx = -r; dx <= r && !pDropCell; dx += step)
							{
								if (std::abs(dx) < r && std::abs(dy) < r)
									continue;

								const CellStruct cand {
									static_cast<short>(here.X + dx),
									static_cast<short>(here.Y + dy)
								};
								CellClass* const pCand = isValidDropCell(cand, false);

								if (pCand && (isCarryall || hasClearAdjacentUnloadCell(cand)))
									pDropCell = pCand;
							}
						}
					}
				};

				scanRadialDrop(1, 24, 1);

				if (!pDropCell)
					scanRadialDrop(26, 56, 2);

				// Long-range fallback for offshore hovercraft / carryalls far from local shore:
				// pick the best reachable landmass node (preferring own/ore nodes for harvester/miner cargo).
				if (!pDropCell && !cargoNeedsWater)
				{
					int bestNodeScore = INT32_MIN;

					for (uint8_t ni = 0u; ni < graph.NodeCount && ni < MAX_SPATIAL_NODES; ++ni)
					{
						auto const& meta = graph.NodeMeta[ni];

						if (meta.GroundZone <= 1)
							continue;

						const CellStruct nc = SafeNodeCell(graph, ni);

						if (nc == CellStruct::Empty)
							continue;

						const CellStruct land = NeuralAIv1Muscles::FindSafeLandingCell(pHouse, nc, meta.GroundZone, isAir);

						if (land == CellStruct::Empty)
							continue;

						CellClass* const pCand = isValidDropCell(land, false);

						if (!pCand || (!isCarryall && !hasClearAdjacentUnloadCell(land)))
							continue;

						auto const& ns = graph.NodeStats[ni];
						int sc = -ManhattanDist(here, land) * 4;

						if (hasHarvesterOrMinerCargo)
						{
							if (ni == 0u || ns.OwnBuildingCost > 0)
								sc += 400;

							if (ns.FogFairOreVal > 0 || (meta.AnchorFlags & AnchorOreField) != 0u)
								sc += 300;
						}

						if (ns.EnemyGroundArmyVal > 0 || ns.EnemyGroundDefVal > 0)
							sc -= 500;

						if (sc > bestNodeScore)
						{
							bestNodeScore = sc;
							pDropCell = pCand;
						}
					}
				}

				if (pDropCell)
				{
					bool ordered = false;

					if (isCarryall)
					{
						pTrans->SetDestination(pDropCell, true);
						pTrans->QueueMission(Mission::Move, true);
						ordered = true;
					}
					else
					{
						ordered = NeuralAIv1Muscles::IssueMoveOrder(pTrans, pDropCell, 1.0);
					}

					if (ordered)
						itIdle->second = now;
				}
			};

			for (auto const pUnit : UnitClass::Array)
				rescueOrphanTransport(pUnit);

			for (auto const pAir : AircraftClass::Array)
				rescueOrphanTransport(pAir);
		}

		// Landed-Engineer capture safety sweep: any free Engineer already standing next to an
		// uncaptured capturable building on the same landmass finishes the capture instead of idling.
		std::vector<DWORD> sweepClaimedCapUids = CollectClaimedCapturableUidsV2(pHouse, pState, 0u);
		std::vector<DWORD> sweepClaimedRepairUids;

		for (auto const pInf : InfantryClass::Array)
		{
			if (!pInf || pInf->Owner != pHouse || !pInf->IsAlive || pInf->InLimbo
				|| !pInf->Type || !pInf->Type->Engineer || IsEngineerEnteringOrCapturingV2(pInf)
				|| NeuralAIv1Muscles::IsFootInLandTaxi(pHouse, pInf->UniqueID)
				|| NeuralAIv1Muscles::IsFootInTransportOp(pHouse, pInf->UniqueID))
			{
				continue;
			}

			if (auto const* pLease = FindUnitLease(*pState, pInf->UniqueID))
			{
				if (pLease->Mode == V2LeaseMode::TransportOp)
					continue;
			}

			const CellStruct here = pInf->GetMapCoords();
			const int engZone = MapClass::Instance.GetMovementZoneType(here, MovementZone::Normal, pInf->OnBridge);
			const auto* const pEngLease = FindUnitLease(*pState, pInf->UniqueID);
			const bool hasActiveTaskLease = pEngLease && pEngLease->TaskId != 0u;
			const bool isIdleEngineer = pInf->CurrentMission == Mission::Guard
				|| pInf->CurrentMission == Mission::Area_Guard
				|| pInf->CurrentMission == Mission::Sleep
				|| pInf->CurrentMission == Mission::None;
			bool hasPendingCaptureTarget = false;

			BuildingClass* const pNearCap = FindSpecOpsBuildingInNode(pHouse, here, static_cast<uint8_t>(V2Posture::Standard), &sweepClaimedCapUids);
			bool hasSameLandNearCap = false;
			bool nearCapIsHostileFlag = false;

			if (pNearCap)
			{
				const int capZone = BuildingGroundZoneV2(pNearCap);
				const bool sameLandNear = engZone <= 1 || capZone <= 1 || engZone == capZone
					|| BuildingMatchesFootGroundV2(pHouse, pInf, pNearCap, engZone);

				if (ManhattanDist(here, pNearCap->GetMapCoords()) <= 11 && sameLandNear)
				{
					hasSameLandNearCap = true;
					nearCapIsHostileFlag = pNearCap->Owner != nullptr
						&& IsHostileHouse(pHouse, pNearCap->Owner)
						&& !NeuralAIv1Muscles::IsTacitTrucePartnerForV2(pHouse, pNearCap->Owner)
						&& pNearCap->Type->Immune && pNearCap->Type->Capturable && !pNearCap->Type->Insignificant;
				}
			}

			// Immediate capture for a same-zone hostile objective flag already adjacent to the Engineer.
			if (hasSameLandNearCap && nearCapIsHostileFlag)
			{
				CellStruct nearWall = CellStruct::Empty;
				NeuralAIv1Muscles::TryBreachWallAroundBuildingForV2(pHouse, pNearCap, nearWall);

				if (NeuralAIv1Muscles::OrderFootToEnter(pInf, pNearCap))
				{
					if (std::find(sweepClaimedCapUids.begin(), sweepClaimedCapUids.end(), pNearCap->UniqueID) == sweepClaimedCapUids.end())
						sweepClaimedCapUids.push_back(pNearCap->UniqueID);
				}

				continue;
			}

			// Hostile Objective Flag Priority (e.g. CTF CAFLAG or Immune Derrick):
			// allow up to 2 Engineers simultaneously to pursue an enemy Immune+Capturable objective,
			// even diverting an Engineer currently walking toward a lower-priority neutral building.
			bool alreadyTargetingHostileFlag = false;

			if (auto* const pTgtBld = abstract_cast<BuildingClass*>(pInf->Target))
			{
				alreadyTargetingHostileFlag = pTgtBld->IsAlive && !pTgtBld->InLimbo && pTgtBld->Type && pTgtBld->Owner
					&& pTgtBld->Type->Immune && pTgtBld->Type->Capturable && !pTgtBld->Type->Insignificant
					&& IsHostileHouse(pHouse, pTgtBld->Owner);
			}

			if (!alreadyTargetingHostileFlag && pInf->Destination != nullptr)
			{
				const CellStruct dstC = CellClass::Coord2Cell(pInf->Destination->GetCoords());

				if (auto* const pDstCell = MapClass::Instance.TryGetCellAt(dstC))
				{
					if (auto* const pDstBld = pDstCell->GetBuilding();
						pDstBld && pDstBld->IsAlive && !pDstBld->InLimbo && pDstBld->Type && pDstBld->Owner
						&& pDstBld->Type->Immune && pDstBld->Type->Capturable && !pDstBld->Type->Insignificant
						&& IsHostileHouse(pHouse, pDstBld->Owner))
					{
						alreadyTargetingHostileFlag = true;
					}
				}
			}

			if (!alreadyTargetingHostileFlag && (!hasActiveTaskLease || isIdleEngineer)
				&& !IsFootLeavingFactory(pInf)
				&& !NeuralAIv1Muscles::IsFootInTransportOp(pHouse, pInf->UniqueID))
			{
				BuildingClass* pBestFlagTarget = nullptr;
				int bestFlagDist = INT32_MAX;
				DWORD bestFlagUid = UINT32_MAX;

				for (auto const pBld : BuildingClass::Array)
				{
					if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || !pBld->Owner
						|| !pBld->Type->Immune || !pBld->Type->Capturable || pBld->Type->Insignificant
						|| pBld->Type->InvisibleInGame || pBld->Type->CanBeOccupied)
					{
						continue;
					}

					if (!IsHostileHouse(pHouse, pBld->Owner)
						|| NeuralAIv1Muscles::IsTacitTrucePartnerForV2(pHouse, pBld->Owner)
						|| !IsEnemyBuildingKnownToV2(pHouse, pBld))
					{
						continue;
					}

					const int existingFlagClaims = static_cast<int>(
						std::count(sweepClaimedCapUids.begin(), sweepClaimedCapUids.end(), pBld->UniqueID));

					if (existingFlagClaims >= 2)
						continue;

					const int capZone = BuildingGroundZoneV2(pBld);
					const bool sameLandFlag = engZone <= 1 || capZone <= 1 || engZone == capZone
						|| BuildingMatchesFootGroundV2(pHouse, pInf, pBld, engZone);

					if (!sameLandFlag)
						continue;

					const int dist = ManhattanDist(here, pBld->GetMapCoords());

					if (dist < bestFlagDist || (dist == bestFlagDist && pBld->UniqueID < bestFlagUid))
					{
						bestFlagDist = dist;
						bestFlagUid = pBld->UniqueID;
						pBestFlagTarget = pBld;
					}
				}

				if (pBestFlagTarget)
				{
					hasPendingCaptureTarget = true;
					const CellStruct flagCell = pBestFlagTarget->GetMapCoords();
					CellStruct flagWall = CellStruct::Empty;
					NeuralAIv1Muscles::TryBreachWallAroundBuildingForV2(pHouse, pBestFlagTarget, flagWall);

					const bool sameNormalFlag = engZone > 1 && BuildingMatchesGroundZoneV2(pBestFlagTarget, engZone);
					const bool dispatched = (sameNormalFlag && ManhattanDist(here, flagCell) >= 12
						&& NeuralAIv1Muscles::TryBookCommanderLandTaxi(pHouse, pInf, flagCell, engZone, true))
						|| NeuralAIv1Muscles::OrderFootToEnter(pInf, pBestFlagTarget);

					if (dispatched)
					{
						sweepClaimedCapUids.push_back(pBestFlagTarget->UniqueID);
						continue;
					}
				}
			}

			// Same-zone broken bridge repair (both isolating bridges and frontline shortcut bridges)
			// takes priority over ordinary captures so islands reopen direct attack routes instead of
			// detouring across the map or funneling armies through a single 2-cell bridge.
			if (!hasActiveTaskLease && !IsFootLeavingFactory(pInf))
			{
				int bridgeSpan = -1;
				BuildingClass* pBridgeHut = NeuralAIv1Muscles::PickBridgeRepairHut(pHouse, bridgeSpan);

				if (!pBridgeHut)
					pBridgeHut = NeuralAIv1Muscles::PickShortcutBridgeRepairHutForV2(pHouse, here, engZone, bridgeSpan);

				if (pBridgeHut)
				{
					const CellStruct hutCell = pBridgeHut->GetMapCoords();
					const int hutZone = MapClass::Instance.GetMovementZoneType(hutCell, MovementZone::Normal, false);
					const bool sameNormalHut = engZone <= 1 || hutZone <= 1 || engZone == hutZone
						|| BuildingMatchesGroundZoneV2(pBridgeHut, engZone);
					const bool sameFootHut = sameNormalHut
						|| BuildingMatchesFootGroundV2(pHouse, pInf, pBridgeHut, engZone);

					if (sameFootHut)
					{
						const bool dispatched = (engZone > 1 && sameNormalHut && ManhattanDist(here, hutCell) >= 16
							&& NeuralAIv1Muscles::TryBookCommanderLandTaxi(pHouse, pInf, hutCell, engZone, true))
							|| NeuralAIv1Muscles::OrderFootToEnter(pInf, pBridgeHut);

						if (dispatched)
						{
							NeuralAIv1Muscles::NoteBridgeRepairWorker(pHouse, bridgeSpan, pInf, true);
							continue;
						}
					}
				}
			}

			if (hasSameLandNearCap)
			{
				CellStruct nearWall = CellStruct::Empty;
				NeuralAIv1Muscles::TryBreachWallAroundBuildingForV2(pHouse, pNearCap, nearWall);

				if (NeuralAIv1Muscles::OrderFootToEnter(pInf, pNearCap))
				{
					if (std::find(sweepClaimedCapUids.begin(), sweepClaimedCapUids.end(), pNearCap->UniqueID) == sweepClaimedCapUids.end())
						sweepClaimedCapUids.push_back(pNearCap->UniqueID);
				}

				continue;
			}

			// Idle unassigned Engineer capture & enemy-tech recapture sweep (v1 parity for S07 & FULL):
			// if an Engineer has NO active V2 task lease and is idling in Guard/Area_Guard/Sleep/None,
			// dispatch it (via LandTaxi on land if >= 12 cells, or transport op across water) to the best
			// unclaimed neutral tech landmark (tier 0) or known enemy-captured tech landmark /
			// undefended strategic building (tier 1, fog-fair & truce-safe).
			if (!hasActiveTaskLease && isIdleEngineer)
			{
				auto countVisibleHostileDefendersNear = [&](CellStruct center, int radius) -> int
				{
					int threat = 0;

					for (auto const pUnit : UnitClass::Array)
					{
						if (!pUnit || !pUnit->IsAlive || pUnit->InLimbo || !pUnit->Type || !pUnit->Owner
							|| !IsHostileHouse(pHouse, pUnit->Owner))
						{
							continue;
						}

						if (pUnit->Type->Harvester || pUnit->Type->ResourceGatherer || pUnit->Type->DeploysInto)
							continue;

						if (IsHostileTechnoHiddenV2(pHouse, pUnit))
							continue;

						if (ManhattanDist(pUnit->GetMapCoords(), center) <= radius
							&& IsCellInSightOfV2(pHouse, pUnit->GetMapCoords()))
						{
							threat++;
						}
					}

					for (auto const pEnemyInf : InfantryClass::Array)
					{
						if (!pEnemyInf || !pEnemyInf->IsAlive || pEnemyInf->InLimbo || !pEnemyInf->Type
							|| !pEnemyInf->Owner || !IsHostileHouse(pHouse, pEnemyInf->Owner)
							|| pEnemyInf->Type->Engineer)
						{
							continue;
						}

						if (IsHostileTechnoHiddenV2(pHouse, pEnemyInf))
							continue;

						if (ManhattanDist(pEnemyInf->GetMapCoords(), center) <= radius
							&& IsCellInSightOfV2(pHouse, pEnemyInf->GetMapCoords()))
						{
							threat++;
						}
					}

					for (auto const pDef : BuildingClass::Array)
					{
						if (!pDef || !pDef->IsAlive || pDef->InLimbo || !pDef->Type || !pDef->Owner
							|| !IsHostileHouse(pHouse, pDef->Owner) || !pDef->Type->IsBaseDefense)
						{
							continue;
						}

						if (ManhattanDist(pDef->GetMapCoords(), center) <= radius
							&& IsEnemyBuildingKnownToV2(pHouse, pDef))
						{
							threat += 2;
						}
					}

					return threat;
				};

				int sameLandNeutralClaimed = 0;

				for (auto const pBld : BuildingClass::Array)
				{
					if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || !pBld->Type->Capturable
						|| pBld->Type->InvisibleInGame || pBld->Type->CanBeOccupied)
					{
						continue;
					}

					if ((!pBld->Owner || pBld->Owner->IsNeutral())
						&& std::find(sweepClaimedCapUids.begin(), sweepClaimedCapUids.end(), pBld->UniqueID) != sweepClaimedCapUids.end()
						&& (engZone <= 1 || BuildingMatchesGroundZoneV2(pBld, engZone)))
					{
						++sameLandNeutralClaimed;
					}
				}

				BuildingClass* pBestCapTarget = nullptr;
				int bestTier = INT32_MAX;
				int bestDist = INT32_MAX;
				DWORD bestUid = UINT32_MAX;
				bool bestCrossIsland = false;

				for (auto const pBld : BuildingClass::Array)
				{
					if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || !pBld->Type->Capturable
						|| pBld->Type->InvisibleInGame || pBld->Type->CanBeOccupied)
					{
						continue;
					}

					const bool isNeutral = !pBld->Owner || pBld->Owner->IsNeutral();
					const bool isHostile = !isNeutral && IsHostileHouse(pHouse, pBld->Owner);

					if (!isNeutral && !isHostile)
						continue;

					if (isNeutral && !IsCellExploredByV2(pHouse, pBld->GetMapCoords()))
						continue;

					if (isHostile)
					{
						if (NeuralAIv1Muscles::IsTacitTrucePartnerForV2(pHouse, pBld->Owner))
							continue;

						if (!IsEnemyBuildingKnownToV2(pHouse, pBld))
							continue;
					}

					const bool isObjectiveFlag = isHostile && pBld->Type->Immune
						&& pBld->Type->Capturable && !pBld->Type->Insignificant;
					const bool isTechLandmark = isObjectiveFlag
						|| (!pBld->Type->ConstructionYard
							&& (pBld->Type->ProduceCashAmount > 0
								|| pBld->Type->Hospital
								|| pBld->Type->Armory
								|| pBld->Type->TechLevel < 0));
					const bool isStrategicAsset = pBld->Type->ConstructionYard
						|| pBld->Type->Refinery
						|| pBld->Type->ResourceDestination
						|| pBld->Type->Factory != AbstractType::None
						|| pBld->Type->TechLevel >= 6;

					if (isNeutral && !isTechLandmark)
						continue;

					if (isHostile && !isTechLandmark && !isStrategicAsset)
						continue;

					if (std::find(sweepClaimedCapUids.begin(), sweepClaimedCapUids.end(), pBld->UniqueID) != sweepClaimedCapUids.end())
						continue;

					const CellStruct capCell = pBld->GetMapCoords();
					const int dist = ManhattanDist(here, capCell);
					const int capZone = BuildingGroundZoneV2(pBld);
					const bool crossIsland = engZone > 1 && !BuildingMatchesFootGroundV2(pHouse, pInf, pBld, engZone)
						&& capZone > 1 && engZone != capZone;

					if (crossIsland)
					{
						if (!isTechLandmark
							|| !NeuralAIv1Muscles::CanHouseCarryNow(pHouse, pInf->Type, here, capCell))
						{
							continue;
						}
					}

					if (isHostile && !isObjectiveFlag)
					{
						if (!isTechLandmark && dist > 32)
							continue;

						int32_t sweepOreVal = 0;
						int32_t sweepTrees = 0;
						int32_t sweepOreBlocks = 0;
						QueryFogFairOreScarcityV2(pHouse, sweepOreVal, sweepTrees, sweepOreBlocks);
						const bool sweepOreScarcity = sweepOreVal <= 600 && sweepTrees == 0
							&& (graph.Intel.ExploredPctQ10 >= 150 || Unsorted::CurrentFrame >= 2700 || sweepOreBlocks > 0);
						const bool isCashGen = pBld->Type->ProduceCashAmount > 0 || pBld->Type->ProduceCashStartup > 0;
						const int danger = countVisibleHostileDefendersNear(capCell, 8);
						const int maxDanger = isTechLandmark
							? ((sweepOreScarcity && isCashGen) ? 2 : (crossIsland ? 1 : 2))
							: 0;

						if (danger > maxDanger)
							continue;
					}

					// Priority tiers: 0 = same-land neutral tech (or parallel island cash derrick once
					// >= 1 same-land neutral tech is already claimed so Hovercrafts don't sit idle while
					// all Engineers walk on foot!), 1 = same-land enemy tech/strategic theft,
					// 2 = other cross-island neutral tech, 3 = cross-island enemy tech recapture.
					const bool parallelCashIsland = crossIsland && isNeutral
						&& sameLandNeutralClaimed >= 1 && pBld->Type->ProduceCashAmount > 0;
					const int tier = isObjectiveFlag ? 0
						: (parallelCashIsland ? 0 : ((crossIsland ? 2 : 0) + (isNeutral ? 0 : 1)));
					int32_t effOreVal = 0;
					int32_t effTrees = 0;
					int32_t effOreBlocks = 0;
					QueryFogFairOreScarcityV2(pHouse, effOreVal, effTrees, effOreBlocks);
					const bool scarcityCashBoost = (pBld->Type->ProduceCashAmount > 0 || pBld->Type->ProduceCashStartup > 0)
						&& effOreVal <= 600 && effTrees == 0
						&& (graph.Intel.ExploredPctQ10 >= 150 || Unsorted::CurrentFrame >= 2700 || effOreBlocks > 0);
					const int effDist = scarcityCashBoost
						? (dist / 4)
						: ((pBld->Type->ProduceCashAmount > 0 || isObjectiveFlag) ? (dist / 2) : dist);

					if (tier < bestTier
						|| (tier == bestTier && (effDist < bestDist || (effDist == bestDist && pBld->UniqueID < bestUid))))
					{
						bestTier = tier;
						bestDist = effDist;
						bestUid = pBld->UniqueID;
						pBestCapTarget = pBld;
						bestCrossIsland = crossIsland;
					}
				}

				if (pBestCapTarget)
				{
					hasPendingCaptureTarget = true;
					const CellStruct techCell = pBestCapTarget->GetMapCoords();
					CellStruct techWall = CellStruct::Empty;
					NeuralAIv1Muscles::TryBreachWallAroundBuildingForV2(pHouse, pBestCapTarget, techWall);

					bool dispatched = false;

					if (bestCrossIsland)
					{
						const int passSize = std::max(1, static_cast<int>(pInf->Type->TechnoTypeClass::Size));

						if (!NeuralAIv1Muscles::CanHouseCarryWithOwnedTransport(pHouse, pInf->Type, here, techCell))
							NeuralAIv1Muscles::NoteCommanderWaterDemandForV2(pHouse, here, techCell, passSize, passSize);

						dispatched = NeuralAIv1Muscles::RequestCommanderTransport(pHouse, pInf, techCell,
							0u, 255u, static_cast<uint8_t>(V2Posture::Standard), pBestCapTarget->UniqueID);
					}
					else
					{
						const bool sameNormalCap = engZone > 1 && BuildingMatchesGroundZoneV2(pBestCapTarget, engZone);
						dispatched = (sameNormalCap && ManhattanDist(here, techCell) >= 12
							&& NeuralAIv1Muscles::TryBookCommanderLandTaxi(pHouse, pInf, techCell, engZone, true))
							|| NeuralAIv1Muscles::OrderFootToEnter(pInf, pBestCapTarget);
					}

					if (dispatched)
					{
						sweepClaimedCapUids.push_back(pBestCapTarget->UniqueID);
						continue;
					}
				}
			}

			// Fallback for idle Engineers with nothing to capture or bridge-repair:
			// instant-heal critically damaged own buildings (or held garrisons) on the same ground zone.
			if (!hasActiveTaskLease && isIdleEngineer && !hasPendingCaptureTarget && engZone > 1)
			{
				BuildingClass* pBestRepairTarget = nullptr;
				int bestRepairTier = INT32_MAX;
				int bestRepairDist = INT32_MAX;
				DWORD bestRepairUid = UINT32_MAX;
				bool bestRepairIsGarrison = false;

				for (auto const pBld : BuildingClass::Array)
				{
					if (!pBld || !pBld->IsAlive || pBld->InLimbo || pBld->Health <= 0 || !pBld->Type
						|| pBld->Type->InvisibleInGame || pBld->Type->Immune || pBld->Type->BridgeRepairHut)
					{
						continue;
					}

					if (pBld->Type->Insignificant && !pBld->Type->CanBeOccupied)
						continue;

					if (pBld->CurrentMission == Mission::Selling || pBld->QueuedMission == Mission::Selling
						|| pBld->CurrentMission == Mission::Construction)
					{
						continue;
					}

					if (!pBld->Type->ClickRepairable && !pBld->Type->Repairable)
						continue;

					const bool isHeldGarrison = pBld->Type->CanBeOccupied
						&& pBld->Occupants.Count > 0
						&& pBld->Occupants.GetItem(0) != nullptr
						&& pBld->Occupants.GetItem(0)->Owner == pHouse;

					if (isHeldGarrison)
					{
						if (!HealthBelowPercent(pBld, 50))
							continue;
					}
					else
					{
						if (pBld->Owner != pHouse || pBld->Type->CanBeOccupied || !HealthBelowPercent(pBld, 45))
							continue;
					}

					const int bldZone = BuildingGroundZoneV2(pBld);

					if (bldZone != engZone && !BuildingMatchesFootGroundV2(pHouse, pInf, pBld, engZone))
						continue;

					if (std::find(sweepClaimedRepairUids.begin(), sweepClaimedRepairUids.end(), pBld->UniqueID) != sweepClaimedRepairUids.end())
						continue;

					bool alreadyTargeted = false;

					for (auto const pOtherEng : InfantryClass::Array)
					{
						if (!pOtherEng || pOtherEng == pInf || pOtherEng->Owner != pHouse
							|| !pOtherEng->IsAlive || pOtherEng->InLimbo
							|| !pOtherEng->Type || !pOtherEng->Type->Engineer)
						{
							continue;
						}

						if (IsEngineerEnteringOrCapturingV2(pOtherEng)
							&& (pOtherEng->Target == pBld || pOtherEng->Destination == pBld
								|| pOtherEng->ArchiveTarget == pBld))
						{
							alreadyTargeted = true;
							break;
						}
					}

					if (alreadyTargeted)
						continue;

					int tier = 5;

					if (pBld->Type->ConstructionYard)
						tier = 0;
					else if (pBld->Type->SuperWeapon != -1 || pBld->Type->SuperWeapon2 != -1)
						tier = 1;
					else if (pBld->Type->Refinery || pBld->Type->ResourceDestination)
						tier = 2;
					else if (pBld->Type->Factory != AbstractType::None)
						tier = 3;
					else if (isHeldGarrison)
						tier = 4;

					const int dist = ManhattanDist(here, pBld->GetMapCoords());

					if (tier < bestRepairTier
						|| (tier == bestRepairTier && (dist < bestRepairDist
							|| (dist == bestRepairDist && pBld->UniqueID < bestRepairUid))))
					{
						bestRepairTier = tier;
						bestRepairDist = dist;
						bestRepairUid = pBld->UniqueID;
						pBestRepairTarget = pBld;
						bestRepairIsGarrison = isHeldGarrison;
					}
				}

				if (pBestRepairTarget)
				{
					const CellStruct repCell = pBestRepairTarget->GetMapCoords();
					bool dispatched = false;

					if (ManhattanDist(here, repCell) >= 12)
						dispatched = NeuralAIv1Muscles::TryBookCommanderLandTaxi(pHouse, pInf, repCell, engZone, true);

					if (!dispatched && pBestRepairTarget->GetCell() != nullptr)
					{
						pInf->ClearMegaMissionData();
						dispatched = pInf->ClickedMission(Mission::Capture, pBestRepairTarget,
							pBestRepairTarget->GetCell(), nullptr);

						if (!dispatched && !bestRepairIsGarrison)
							dispatched = NeuralAIv1Muscles::OrderFootToEnter(pInf, pBestRepairTarget);
					}

					if (dispatched)
						sweepClaimedRepairUids.push_back(pBestRepairTarget->UniqueID);
				}
			}
		}

		// Force Shield pure survival reflex: shield critical own/allied buildings against incoming
		// hostile offensive superweapons or imminent destruction (< 65% HP).
		if (!NeuralAI::PracticeBlocksSuperWeapons(pHouse))
		{
			SuperClass* pForceShield = nullptr;

			for (auto const pSuper : pHouse->Supers)
			{
				if (pSuper && pSuper->IsReady && pSuper->Type
					&& pSuper->Type->Type == SuperWeaponType::ForceShield
					&& pSuper->CanFire() && !IsSwOnFailedLaunchCooldown(pHouse, pSuper))
				{
					pForceShield = pSuper;
					break;
				}
			}

			if (pForceShield)
			{
				const bool incomingSw = pState->IncomingHostileSwCell != CellStruct::Empty
					&& now >= pState->IncomingHostileSwFrame
					&& (now - pState->IncomingHostileSwFrame) <= 180;
				CellStruct shieldCell = CellStruct::Empty;
				int32_t bestShieldScore = -1;

				for (auto const pBld : BuildingClass::Array)
				{
					if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Owner || !pBld->Type
						|| pBld->IsIronCurtained())
					{
						continue;
					}

					if (!pHouse->IsAlliedWith(pBld->Owner) || pBld->Owner->IsNeutral())
						continue;

					const CellStruct bc = pBld->GetMapCoords();
					const bool nearIncomingSw = incomingSw && ManhattanDist(bc, pState->IncomingHostileSwCell) <= 8;
					const bool isCritical = pBld->Type->ToProtect
						|| pBld->Type->ConstructionYard
						|| pBld->Type->SuperWeapon != -1
						|| pBld->Type->Factory == AbstractType::UnitType;
					const bool lowHpCrit = isCritical && HealthBelowPercent(pBld, 65);

					if (!nearIncomingSw && !lowHpCrit)
						continue;

					const bool allowInfRisk = nearIncomingSw && (pBld->Type->ToProtect || pBld->Type->ConstructionYard || pBld->Type->SuperWeapon != -1);

					if (!allowInfRisk && WouldShieldKillFriendlyInfantryV2(pHouse, bc, true, pForceShield->Type))
						continue;

					int32_t score = pBld->Type->Cost > 0 ? pBld->Type->Cost : 500;

					if (pBld->Type->ToProtect)
						score += 10000;
					else if (pBld->Type->ConstructionYard)
						score += 6000;
					else if (pBld->Type->SuperWeapon != -1)
						score += 5500;

					if (nearIncomingSw)
						score += 5000;

					if (score > bestShieldScore)
					{
						bestShieldScore = score;
						shieldCell = bc;
					}
				}

				if (shieldCell != CellStruct::Empty && MapClass::Instance.CoordinatesLegal(shieldCell))
				{
					pForceShield->Launch(shieldCell, false);
					DischargeFiredSuperweaponV2(pForceShield);
					pState->IncomingHostileSwFrame = -100000;
				}
			}

			// Firestorm Defense automatic survival reflex (GDI GAFIRE / UseChargeDrain=true):
			// engage Firestorm shield automatically when an incoming superweapon, enemy strike aircraft,
			// or ground assault threatens own base buildings!
			if (!pHouse->FirestormActive)
			{
				SuperClass* pFirestorm = nullptr;

				for (auto const pSuper : pHouse->Supers)
				{
					if (pSuper && pSuper->Type && IsFirestormSuperweaponV2(pSuper->Type)
						&& (pSuper->IsReady || pSuper->ChargeDrainState == ChargeDrainState::Ready)
						&& pSuper->ChargeDrainState != ChargeDrainState::Draining
						&& pSuper->CanFire() && !IsSwOnFailedLaunchCooldown(pHouse, pSuper))
					{
						pFirestorm = pSuper;
						break;
					}
				}

				if (pFirestorm)
				{
					const bool incomingSw = pState->IncomingHostileSwCell != CellStruct::Empty
						&& now >= pState->IncomingHostileSwFrame
						&& (now - pState->IncomingHostileSwFrame) <= 180;
					bool firestormNeeded = false;
					CellStruct fsCell = SafeNodeCell(graph, 0u);

					if (incomingSw)
					{
						for (auto const pOwnB : pHouse->Buildings)
						{
							if (pOwnB && pOwnB->IsAlive && !pOwnB->InLimbo && pOwnB->Type
								&& !pOwnB->Type->Wall && !pOwnB->Type->FirestormWall
								&& ManhattanDist(pOwnB->GetMapCoords(), pState->IncomingHostileSwCell) <= 14)
							{
								firestormNeeded = true;
								fsCell = pOwnB->GetMapCoords();
								break;
							}
						}
					}

					if (!firestormNeeded)
					{
						int threatsNearBase = 0;

						for (auto const pHostile : FootClass::Array)
						{
							if (!pHostile || !pHostile->IsAlive || pHostile->InLimbo || pHostile->Health <= 0
								|| !pHostile->Owner || !IsHostileHouse(pHouse, pHostile->Owner)
								|| IsHostileTechnoHiddenV2(pHouse, pHostile))
							{
								continue;
							}

							const CellStruct hc = pHostile->GetMapCoords();

							if (!IsCellInSightOfV2(pHouse, hc))
								continue;

							const bool isAirStrike = pHostile->WhatAmI() == AbstractType::Aircraft
								&& pHostile->Target != nullptr;

							for (auto const pOwnB : pHouse->Buildings)
							{
								if (pOwnB && pOwnB->IsAlive && !pOwnB->InLimbo && pOwnB->Type
									&& !pOwnB->Type->Wall && !pOwnB->Type->FirestormWall
									&& ManhattanDist(pOwnB->GetMapCoords(), hc) <= 14)
								{
									threatsNearBase += isAirStrike ? 2 : 1;

									if (fsCell == CellStruct::Empty)
										fsCell = pOwnB->GetMapCoords();

									break;
								}
							}

							if (threatsNearBase >= 2)
							{
								firestormNeeded = true;
								break;
							}
						}
					}

					if (firestormNeeded && fsCell != CellStruct::Empty && MapClass::Instance.CoordinatesLegal(fsCell))
						pFirestorm->Launch(fsCell, false);
				}
			}
		}

		// Multiplayer Team Board Sync & Autonomous Ally SOS Rescue (v1 Team.inl parity; O(1) no-op in 1v1):
		// Publishes V2's army/SOS report to the shared alliance board (works with both human and v1/v2 AI allies)
		// and sends idle unassigned reflex-eligible combat units when an ally's base calls for emergency rescue.
		{
			CellStruct allyHelpCell = CellStruct::Empty;
			CellStruct teamTargetCell = CellStruct::Empty;
			NeuralAIv1Muscles::SyncTeamBoardForV2(pHouse, allyHelpCell, teamTargetCell);

			if (allyHelpCell != CellStruct::Empty && !IsUrgentOwnThreatNodeV2(graph, 0u))
			{
				const int helpZone = MapClass::Instance.GetMovementZoneType(allyHelpCell, MovementZone::Normal, false);
				std::vector<FootClass*> helpers;

				for (auto const pFoot : FootClass::Array)
				{
					if (!pFoot || pFoot->Owner != pHouse || !pFoot->IsAlive || pFoot->InLimbo
						|| pFoot->Transporter || pFoot->BunkerLinkedItem || pFoot->Deactivated
						|| pFoot->IsUnderEMP() || pFoot->WhatAmI() == AbstractType::Aircraft)
					{
						continue;
					}

					auto const pType = pFoot->GetTechnoType();

					if (!pType || pType->Insignificant || pType->Naval || IsHarvesterUnit(pFoot)
						|| IsDeployerVehicle(pFoot) || IsLoadedAssaultTransportV2(pHouse, pFoot))
					{
						continue;
					}

					if (pFoot->WhatAmI() == AbstractType::Infantry)
					{
						auto const pInf = static_cast<const InfantryClass*>(pFoot);

						if (!pInf->Type || pInf->Type->Engineer || pInf->Type->Infiltrate || pInf->Type->VehicleThief)
							continue;
					}

					if (!MayApplyLocalCombatReflex(pHouse, pFoot))
						continue;

					const bool idleNow = (pFoot->CurrentMission == Mission::Guard
						|| pFoot->CurrentMission == Mission::Area_Guard) && pFoot->Target == nullptr;

					if (!idleNow)
						continue;

					const auto* const pW0 = pFoot->GetWeapon(0) ? pFoot->GetWeapon(0)->WeaponType : nullptr;
					const auto* const pW1 = pFoot->GetWeapon(1) ? pFoot->GetWeapon(1)->WeaponType : nullptr;

					if ((GetEffectiveWeaponDamageV2(pW0) <= 0 || pW0->NeverUse) && (GetEffectiveWeaponDamageV2(pW1) <= 0 || pW1->NeverUse))
						continue;

					if (!IsSelfWaterCrosser(pType))
					{
						const int unitZone = MapClass::Instance.GetMovementZoneType(pFoot->GetMapCoords(), MovementZone::Normal, pFoot->OnBridge);

						if (unitZone > 1 && helpZone > 1 && unitZone != helpZone)
							continue;
					}

					helpers.push_back(pFoot);
				}

				if (helpers.size() >= 2u)
				{
					std::stable_sort(helpers.begin(), helpers.end(), [&](const FootClass* a, const FootClass* b)
					{
						const int da = ManhattanDist(a->GetMapCoords(), allyHelpCell);
						const int db = ManhattanDist(b->GetMapCoords(), allyHelpCell);
						return da < db || (da == db && a->UniqueID < b->UniqueID);
					});

					const size_t sendCount = std::min<size_t>(12u, std::max<size_t>(2u, helpers.size() / 2u));

					if (CellClass* const pHelpCell = MapClass::Instance.TryGetCellAt(allyHelpCell))
					{
						for (size_t i = 0u; i < sendCount; ++i)
							NeuralAIv1Muscles::OrderFootToAttackMove(helpers[i], pHelpCell);
					}
				}
			}
		}

		// Immune-Building Ceasefire & Capture-Corridor Clearance (100% generic, fog-fair, deterministic):
		// 1) Strip useless attack orders against Immune=yes buildings (e.g. CTF CAFLAG or Immune Derricks)
		//    so splash/toxin units (BIO, VIRUS, DESO, FLAMETANK, DISK, etc.) never team-kill friendly
		//    Engineers trying to capture them.
		// 2) Once the area around a hostile Immune+Capturable building has 0 visible enemy defenders and
		//    0 damageable enemy buildings, step friendly combat units out of the <= 5-cell ring to 8-11c
		//    standoff cells so Engineers have an unblocked path straight into the capture door.
		if (now < pState->LastImmuneClearFrame || now - pState->LastImmuneClearFrame >= 30)
		{
			pState->LastImmuneClearFrame = now;

			auto findStandoffCellFrom = [&](FootClass* pUnit, CellStruct avoidCell) noexcept -> CellClass*
			{
				if (!pUnit)
					return nullptr;

				auto const pUT = pUnit->GetTechnoType();

				if (!pUT)
					return nullptr;

				const CellStruct cur = pUnit->GetMapCoords();
				const bool canCross = IsAmphibiousLandAndWaterV2(pUT) || IsFlyerFootV2(pUnit);
				const int uZone = canCross
					? -1
					: MapClass::Instance.GetMovementZoneType(cur, MovementZone::Normal, pUnit->OnBridge);
				int dirX = static_cast<int>(cur.X) - static_cast<int>(avoidCell.X);
				int dirY = static_cast<int>(cur.Y) - static_cast<int>(avoidCell.Y);

				if (dirX == 0 && dirY == 0)
				{
					dirX = (static_cast<int>(pUnit->UniqueID % 3u) - 1);
					dirY = (static_cast<int>((pUnit->UniqueID / 3u) % 3u) - 1);

					if (dirX == 0 && dirY == 0)
						dirX = 1;
				}

				const int mag = std::max(1, std::abs(dirX) + std::abs(dirY));
				const int prefX = static_cast<int>(avoidCell.X) + (dirX * 10) / mag;
				const int prefY = static_cast<int>(avoidCell.Y) + (dirY * 10) / mag;
				CellClass* pBest = nullptr;
				int bestScore = INT32_MAX;

				for (int ring = 8; ring <= 11 && !pBest; ++ring)
				{
					for (int dy = -ring; dy <= ring; dy += 2)
					{
						for (int dx = -ring; dx <= ring; dx += 2)
						{
							const int md = std::abs(dx) + std::abs(dy);

							if (md < ring || md > ring + 2)
								continue;

							const CellStruct cand {
								static_cast<short>(avoidCell.X + dx),
								static_cast<short>(avoidCell.Y + dy)
							};

							if (!MapClass::Instance.IsWithinUsableArea(cand, true))
								continue;

							auto const pCell = MapClass::Instance.TryGetCellAt(cand);

							if (!pCell || pCell->GetBuilding() != nullptr || pCell->LandType == LandType::Rock)
								continue;

							if (!canCross && pCell->LandType == LandType::Water)
								continue;

							if (!canCross && uZone > 1)
							{
								const int cz = MapClass::Instance.GetMovementZoneType(cand, MovementZone::Normal, false);

								if (cz < 0 || !IsFootSameGroundCellV2(pHouse, pUnit, cand, uZone, cz))
									continue;
							}

							const int score = std::abs(static_cast<int>(cand.X) - prefX)
								+ std::abs(static_cast<int>(cand.Y) - prefY);

							if (score < bestScore)
							{
								bestScore = score;
								pBest = pCell;
							}
						}
					}
				}

				return pBest;
			};

			std::vector<BuildingClass*> clearImmuneCaps;

			for (auto const pBld : BuildingClass::Array)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || !pBld->Owner
					|| !pBld->Type->Immune || !pBld->Type->Capturable || pBld->Type->Insignificant
					|| pBld->Type->InvisibleInGame || pBld->Type->CanBeOccupied)
				{
					continue;
				}

				if (!IsHostileHouse(pHouse, pBld->Owner) || !IsEnemyBuildingKnownToV2(pHouse, pBld))
					continue;

				const CellStruct bc = pBld->GetMapCoords();
				bool hasNearHostileDefenderOrBld = false;

				for (auto const pOtherBld : BuildingClass::Array)
				{
					if (!pOtherBld || pOtherBld == pBld || !pOtherBld->IsAlive || pOtherBld->InLimbo
						|| !pOtherBld->Type || pOtherBld->Type->Immune || pOtherBld->Type->Insignificant
						|| !IsHostileHouse(pHouse, pOtherBld->Owner) || !IsEnemyBuildingKnownToV2(pHouse, pOtherBld))
					{
						continue;
					}

					if (ManhattanDist(pOtherBld->GetMapCoords(), bc) <= 14)
					{
						hasNearHostileDefenderOrBld = true;
						break;
					}
				}

				if (!hasNearHostileDefenderOrBld)
				{
					for (auto const pET : TechnoClass::Array)
					{
						if (!pET || !pET->IsAlive || pET->InLimbo || !pET->Owner
							|| pET->WhatAmI() == AbstractType::Building
							|| !IsHostileHouse(pHouse, pET->Owner)
							|| IsHostileTechnoHiddenV2(pHouse, pET))
						{
							continue;
						}

						if (ManhattanDist(pET->GetMapCoords(), bc) <= 14)
						{
							hasNearHostileDefenderOrBld = true;
							break;
						}
					}
				}

				if (!hasNearHostileDefenderOrBld)
					clearImmuneCaps.push_back(pBld);
			}

			int clearedFromRings = 0;

			for (auto const pFoot : FootClass::Array)
			{
				if (!pFoot || pFoot->Owner != pHouse || !pFoot->IsAlive || pFoot->InLimbo
					|| pFoot->Transporter || pFoot->BunkerLinkedItem || pFoot->Deactivated
					|| pFoot->IsUnderEMP() || pFoot->WhatAmI() == AbstractType::Aircraft)
				{
					continue;
				}

				auto const pFT = pFoot->GetTechnoType();

				if (!pFT)
					continue;

				if (pFoot->WhatAmI() == AbstractType::Infantry)
				{
					auto const pInfT = static_cast<const InfantryTypeClass*>(pFT);

					if (pInfT->Engineer || (pInfT->Infiltrate && pInfT->Agent) || pInfT->VehicleThief)
						continue;
				}

				bool steppedBack = false;

				if (auto* const pTgtBld = abstract_cast<BuildingClass*>(pFoot->Target);
					pTgtBld && pTgtBld->Type && pTgtBld->Type->Immune && !pTgtBld->Type->BridgeRepairHut)
				{
					const bool isC4OnC4Bld = pFoot->WhatAmI() == AbstractType::Infantry
						&& static_cast<const InfantryTypeClass*>(pFT)->C4
						&& pTgtBld->Type->CanC4;

					if (!isC4OnC4Bld)
					{
						pFoot->SetTarget(nullptr);

						if (pTgtBld->Type->Capturable
							&& ManhattanDist(pFoot->GetMapCoords(), pTgtBld->GetMapCoords()) <= 6
							&& clearedFromRings < 32)
						{
							if (CellClass* const pStand = findStandoffCellFrom(pFoot, pTgtBld->GetMapCoords()))
							{
								pFoot->ClearMegaMissionData();
								V2SyncArchiveTarget(pFoot, pStand->MapCoords);
								NeuralAIv1Muscles::IssueMoveOrder(pFoot, pStand, 1.5);
								++clearedFromRings;
								steppedBack = true;
							}
						}
						else if (pFoot->CurrentMission == Mission::Attack)
						{
							pFoot->QueueMission(Mission::Guard, false);
						}
					}
				}

				if (steppedBack || clearedFromRings >= 32 || clearImmuneCaps.empty()
					|| IsHarvesterUnit(pFoot) || IsDeployerVehicle(pFoot))
				{
					continue;
				}

				if (pFoot->Target != nullptr)
					continue;

				const CellStruct fc = pFoot->GetMapCoords();

				for (auto const pImmCap : clearImmuneCaps)
				{
					if (ManhattanDist(fc, pImmCap->GetMapCoords()) <= 5)
					{
						if (CellClass* const pStand = findStandoffCellFrom(pFoot, pImmCap->GetMapCoords()))
						{
							pFoot->ClearMegaMissionData();
							V2SyncArchiveTarget(pFoot, pStand->MapCoords);
							NeuralAIv1Muscles::IssueMoveOrder(pFoot, pStand, 1.5);
							++clearedFromRings;
						}

						break;
					}
				}
			}
		}

		// Local unarmed-building finisher reflex + Endgame Remnant Search & Hunt (v1 parity, 100% fog-fair):
		// Idle combat units near a known enemy building immediately engage instead of staring in Area_Guard;
		// once no enemy core/production/defense buildings remain (even if a lone neutral tech like an Oil Derrick
		// is still enemy-held), sweep shrouded land & water pockets, run fog-fair sonar sweeps for cloaked subs,
		// and finish off visible remnant airborne/afloat/underwater/landed-aircraft stragglers.
		bool hasKnownHostileBuilding = false;
		bool hasKnownHostileCoreBuilding = false;
		bool hasKnownHostileWaterBuilding = false;
		int knownHostileBuildingCount = 0;

		for (auto const pBld : BuildingClass::Array)
		{
			if (pBld && pBld->IsAlive && !pBld->InLimbo && pBld->Type
				&& !pBld->Type->Immune && !pBld->Type->Insignificant && !pBld->Type->InvisibleInGame
				&& IsHostileHouse(pHouse, pBld->Owner)
				&& IsEnemyBuildingKnownToV2(pHouse, pBld))
			{
				hasKnownHostileBuilding = true;
				++knownHostileBuildingCount;

				if (IsCoreHostileBuildingTypeV2(pBld->Type))
					hasKnownHostileCoreBuilding = true;

				if (NeuralAIv1Muscles::IsBuildingInWaterForV2(pBld))
					hasKnownHostileWaterBuilding = true;
			}
		}

		if (hasKnownHostileCoreBuilding)
		{
			pState->LastKnownHostileBldFrame = now;
			NeuralAIv1Muscles::NoteRemnantLeadsForV2(pHouse);
		}

		// Track last frame any hostile building or visible hostile unit was observed (100% fog-fair),
		// driving progressive remnant sensor-sweep scaling.
		bool hasAnyVisibleHostile = hasKnownHostileBuilding;

		if (!hasAnyVisibleHostile)
		{
			for (auto const pTech : TechnoClass::Array)
			{
				if (!pTech || pTech->InLimbo || !pTech->IsAlive || !pTech->Owner
					|| pTech->WhatAmI() == AbstractType::Building
					|| !IsHostileHouse(pHouse, pTech->Owner)
					|| IsHostileTechnoHiddenV2(pHouse, pTech))
				{
					continue;
				}

				if (IsCellKnownToV2(pHouse, pTech->GetMapCoords()))
				{
					hasAnyVisibleHostile = true;
					break;
				}
			}
		}

		if (hasAnyVisibleHostile)
			pState->LastKnownHostileAnyFrame = now;

		// Honorable helpless surrender (skirmish/multiplayer only, never in campaign):
		// if a V2 house has 0 buildings, 0 MCV/deployers, 0 armed units, and 0 engineers/spies/thieves/C4
		// (only unarmed units such as cloaked harvesters sitting in Harvest with no refinery), first send
		// them to any visible reachable crate when Crates are enabled; if Crates are off (after 20s) or
		// no reachable visible crate exists for 60s, call FlagToDie() so HouseClass::AI cleanly executes
		// Blowup_All + MPlayer_Defeated deterministically on all clients.
		if (!SessionClass::IsCampaign() && !pHouse->Defeated && !pHouse->IsNeutral()
			&& !pHouse->IsHumanPlayer && !pHouse->IsInitiallyObserver() && now >= 1800
			&& (now < pState->LastHelplessCheckFrame || now - pState->LastHelplessCheckFrame >= 60)
			&& HasUndefeatedHostileV2(pHouse))
		{
			pState->LastHelplessCheckFrame = now;
			bool hasAliveBuilding = false;

			for (auto const pBld : pHouse->Buildings)
			{
				if (pBld && pBld->IsAlive && !pBld->InLimbo && pBld->Type && !pBld->Type->Insignificant)
				{
					hasAliveBuilding = true;
					break;
				}
			}

			bool hasDeployer = false;

			if (!hasAliveBuilding)
			{
				for (auto const pUnit : UnitClass::Array)
				{
					if (pUnit && pUnit->Owner == pHouse && pUnit->IsAlive && pUnit->Type && pUnit->Type->DeploysInto)
					{
						hasDeployer = true;
						break;
					}
				}
			}

			bool hasCapableUnit = false;
			std::vector<FootClass*> helplessUnarmedUnits;

			if (!hasAliveBuilding && !hasDeployer)
			{
				for (auto const pFoot : FootClass::Array)
				{
					if (!pFoot || pFoot->Owner != pHouse || !pFoot->IsAlive)
						continue;

					auto const pFT = pFoot->GetTechnoType();

					if (!pFT || pFT->Insignificant)
						continue;

					if (pFoot->WhatAmI() == AbstractType::Infantry)
					{
						auto const pInfT = static_cast<const InfantryTypeClass*>(pFT);

						if (pInfT->Engineer || pInfT->VehicleThief || (pInfT->Infiltrate && pInfT->Agent) || pInfT->C4)
						{
							hasCapableUnit = true;
							break;
						}
					}

					if (!IsHarvesterUnit(pFoot))
					{
						for (int w = 0; w < 2; ++w)
						{
							const WeaponTypeClass* const pW = pFT->GetWeapon(w, false).WeaponType;

							if (pW && !pW->NeverUse && !pW->Camera
								&& (GetEffectiveWeaponDamageV2(pW) > 0 || pW->Spawner
									|| (pW->Warhead && (pW->Warhead->MindControl || pW->Warhead->IvanBomb))))
							{
								hasCapableUnit = true;
								break;
							}
						}
					}

					if (hasCapableUnit)
						break;

					if (!pFoot->InLimbo && !pFoot->Transporter && pFoot->WhatAmI() != AbstractType::Aircraft)
						helplessUnarmedUnits.push_back(pFoot);
				}
			}

			if (!hasAliveBuilding && !hasDeployer && !hasCapableUnit && !helplessUnarmedUnits.empty())
			{
				bool anyHeadingToCrate = false;

				if (GameModeOptionsClass::Instance.Crates)
				{
					std::vector<CellClass*> visibleCrates;

					for (auto const& crate : MapClass::Instance.Crates)
					{
						auto const pCrateCell = MapClass::Instance.TryGetCellAt(crate.Location);

						if (!pCrateCell || pCrateCell->OverlayTypeIndex < 0
							|| pCrateCell->OverlayTypeIndex >= OverlayTypeClass::Array.Count
							|| !IsCellExploredByV2(pHouse, crate.Location))
						{
							continue;
						}

						if (auto const pOvl = OverlayTypeClass::Array.GetItem(pCrateCell->OverlayTypeIndex);
							pOvl && pOvl->Crate
							&& std::find(visibleCrates.begin(), visibleCrates.end(), pCrateCell) == visibleCrates.end())
						{
							visibleCrates.push_back(pCrateCell);
						}
					}

					std::sort(visibleCrates.begin(), visibleCrates.end(), [](const CellClass* a, const CellClass* b)
					{
						if (a->MapCoords.Y != b->MapCoords.Y)
							return a->MapCoords.Y < b->MapCoords.Y;

						return a->MapCoords.X < b->MapCoords.X;
					});

					std::sort(helplessUnarmedUnits.begin(), helplessUnarmedUnits.end(), [](const FootClass* a, const FootClass* b)
					{
						return a->UniqueID < b->UniqueID;
					});

					std::vector<CellClass*> claimedCrates;

					for (auto const pUnit : helplessUnarmedUnits)
					{
						auto const pUT = pUnit->GetTechnoType();

						if (!pUT)
							continue;

						if (pUnit->Destination != nullptr)
						{
							const CellStruct dstC = CellClass::Coord2Cell(pUnit->Destination->GetCoords());

							if (auto const pDstCell = MapClass::Instance.TryGetCellAt(dstC);
								pDstCell && pDstCell->OverlayTypeIndex >= 0
								&& pDstCell->OverlayTypeIndex < OverlayTypeClass::Array.Count)
							{
								if (auto const pDstOvl = OverlayTypeClass::Array.GetItem(pDstCell->OverlayTypeIndex);
									pDstOvl && pDstOvl->Crate)
								{
									anyHeadingToCrate = true;
									claimedCrates.push_back(pDstCell);
									continue;
								}
							}
						}

						const bool canCross = IsAmphibiousLandAndWaterV2(pUT) || IsFlyerFootV2(pUnit);
						const CellStruct cur = pUnit->GetMapCoords();
						const int uZone = canCross
							? -1
							: MapClass::Instance.GetMovementZoneType(cur, MovementZone::Normal, pUnit->OnBridge);
						CellClass* pBestCrate = nullptr;
						int bestDist = INT32_MAX;

						for (auto const pCrateCell : visibleCrates)
						{
							if (std::find(claimedCrates.begin(), claimedCrates.end(), pCrateCell) != claimedCrates.end())
								continue;

							if (pUT->Naval && !IsAmphibiousLandAndWaterV2(pUT))
							{
								if (pCrateCell->LandType != LandType::Water
									|| NeuralAIv1Muscles::IsOutOfNavalReach(pUnit, pCrateCell->MapCoords, INT32_MAX))
								{
									continue;
								}
							}
							else if (!canCross)
							{
								if (pCrateCell->LandType == LandType::Water)
									continue;

								const int cZone = MapClass::Instance.GetMovementZoneType(
									pCrateCell->MapCoords, MovementZone::Normal, false);

								if (cZone < 0 || !IsFootSameGroundCellV2(pHouse, pUnit, pCrateCell->MapCoords, uZone, cZone))
									continue;
							}

							const int d = ManhattanDist(cur, pCrateCell->MapCoords);

							if (d < bestDist)
							{
								bestDist = d;
								pBestCrate = pCrateCell;
							}
						}

						if (pBestCrate)
						{
							claimedCrates.push_back(pBestCrate);
							pUnit->ClearMegaMissionData();
							pUnit->SetDestination(pBestCrate, true);
							pUnit->QueueMission(Mission::Move, false);
							anyHeadingToCrate = true;
						}
					}
				}

				if (anyHeadingToCrate)
				{
					pState->HelplessSinceFrame = -1;
				}
				else
				{
					if (pState->HelplessSinceFrame < 0)
						pState->HelplessSinceFrame = now;

					const int resignGraceFrames = GameModeOptionsClass::Instance.Crates ? 900 : 300;

					if (now >= pState->HelplessSinceFrame
						&& now - pState->HelplessSinceFrame >= resignGraceFrames)
					{
						Debug::Log("[NeuralAIv2] House %d helpless resign (0 buildings, 0 deployers, 0 armed/specialist units, %d unarmed units, crates=%d) at frame %d.\n",
							pHouse->ArrayIndex, static_cast<int>(helplessUnarmedUnits.size()),
							GameModeOptionsClass::Instance.Crates ? 1 : 0, now);
						pHouse->FlagToDie();
						return;
					}
				}
			}
			else
			{
				pState->HelplessSinceFrame = -1;
			}
		}

		if (hasKnownHostileBuilding)
		{
			const int scanRadius = (knownHostileBuildingCount <= 16)
				? 56
				: (hasKnownHostileWaterBuilding ? 34 : 30);
			int finishOrdersIssued = 0;

			for (auto const pFoot : FootClass::Array)
			{
				if (finishOrdersIssued >= 96)
					break;

				if (!pFoot || pFoot->Owner != pHouse || !pFoot->IsAlive || pFoot->InLimbo
					|| pFoot->Transporter || pFoot->BunkerLinkedItem || pFoot->Deactivated
					|| pFoot->IsUnderEMP() || pFoot->Target != nullptr
					|| pFoot->WhatAmI() == AbstractType::Aircraft)
				{
					continue;
				}

				if (pFoot->CurrentMission != Mission::Guard && pFoot->CurrentMission != Mission::Area_Guard)
					continue;

				if (IsFootLeavingFactory(pFoot) || IsHarvesterUnit(pFoot) || IsDeployerVehicle(pFoot)
					|| NeuralAIv1Muscles::IsFootInLandTaxi(pHouse, pFoot->UniqueID)
					|| NeuralAIv1Muscles::IsFootInTransportOp(pHouse, pFoot->UniqueID))
				{
					continue;
				}

				if (auto const* pLease = FindUnitLeaseConst(*pState, pFoot->UniqueID))
				{
					if (pLease->PrimitiveId == static_cast<uint8_t>(V2PrimitiveId::RetreatAndRegroup)
						|| pLease->PrimitiveId == static_cast<uint8_t>(V2PrimitiveId::SpecOpsZone)
						|| pLease->PrimitiveId == static_cast<uint8_t>(V2PrimitiveId::ScoutZone)
						|| (pLease->Flags & V2LeaseFlag_InRepairDetour) != 0u)
					{
						continue;
					}

					const bool idleArrivedAssault = pLease->Mode == V2LeaseMode::Transit
						&& pFoot->Destination == nullptr
						&& (pLease->PrimitiveId == static_cast<uint8_t>(V2PrimitiveId::AttackZone)
							|| pLease->PrimitiveId == static_cast<uint8_t>(V2PrimitiveId::AmphibiousOrAirborneAssaultZone)
							|| pLease->PrimitiveId == static_cast<uint8_t>(V2PrimitiveId::HarassEcoZone));

					if (pLease->TaskId != V2TaskNone && pLease->Mode != V2LeaseMode::ZoneHold && !idleArrivedAssault)
						continue;
				}

				if (BuildingClass* const pNearBld = FindNearestDamageableEnemyBuildingV2(pHouse, pFoot, pFoot->GetMapCoords(), scanRadius))
				{
					V2SyncArchiveTarget(pFoot, pNearBld->GetMapCoords());
					OrderFootAttackBuildingV2(pFoot, pNearBld);
					++finishOrdersIssued;
				}
			}
		}

		if (!hasKnownHostileCoreBuilding)
		{
			const bool hasUndefeatedHostile = HasUndefeatedHostileV2(pHouse);
			const bool remnantHuntNow = IsRemnantHuntActiveV2(pHouse, graph);

			// Only activate endgame remnant sweep after previously known enemy core buildings are gone
			// (or after 12 minutes with zero enemy core buildings ever spotted), never on Frame 1!
			const bool remnantPhaseActive = remnantHuntNow
				|| (pState->LastKnownHostileBldFrame >= 0
					&& now >= pState->LastKnownHostileBldFrame
					&& now - pState->LastKnownHostileBldFrame >= 180)
				|| now >= 10800;

			if (remnantHuntNow && pState->LastKnownHostileAnyFrame < 0)
			{
				pState->LastKnownHostileAnyFrame = (pState->LastKnownHostileBldFrame >= 0)
					? pState->LastKnownHostileBldFrame
					: now;
			}

			const int remnantDryFrames = (remnantHuntNow && !hasAnyVisibleHostile
				&& pState->LastKnownHostileAnyFrame >= 0 && now >= pState->LastKnownHostileAnyFrame)
				? (now - pState->LastKnownHostileAnyFrame)
				: 0;
			const int sweepCadenceFrames = (remnantDryFrames >= 1800) ? 90 : 120;

			if (hasUndefeatedHostile && remnantPhaseActive
				&& (now < pState->LastRemnantSweepFrame || now - pState->LastRemnantSweepFrame >= sweepCadenceFrames))
			{
				pState->LastRemnantSweepFrame = now;

				// Sweep shrouded map cells cleanly:
				// 1) Flyers (JumpJet/BalloonHover/Flying vehicles) & idle armed Aircraft recon sweep
				//    unexplored shrouded pockets across the ENTIRE map (including across broken bridges/rivers/cliffs).
				// 2) Ground searchers only receive shrouded cells actually reachable on foot (IsFootSameGroundCellV2)
				//    so ground armies never pile up at destroyed bridge lips trying to walk to unreachable corners.
				std::vector<FootClass*> landSearchers;
				std::vector<FootClass*> flyerSearchers;
				std::vector<FootClass*> waterOrFlyerSearchers;
				std::vector<AircraftClass*> airReconSearchers;

				for (auto const pFoot : FootClass::Array)
				{
					if (!pFoot || pFoot->Owner != pHouse || !pFoot->IsAlive || pFoot->InLimbo
						|| pFoot->Transporter || pFoot->BunkerLinkedItem || pFoot->Deactivated
						|| pFoot->IsUnderEMP() || pFoot->Target != nullptr)
					{
						continue;
					}

					if (pFoot->WhatAmI() == AbstractType::Aircraft)
					{
						if (remnantHuntNow)
						{
							auto const pAir = static_cast<AircraftClass*>(pFoot);

							if (pAir->Type && !pAir->Type->Carryall && pAir->Type->Passengers <= 0
								&& IsAircraftReadyForSortie(pAir)
								&& (pAir->CurrentMission == Mission::Guard
									|| pAir->CurrentMission == Mission::Area_Guard
									|| pAir->CurrentMission == Mission::Sleep))
							{
								auto const* const pLease = FindUnitLeaseConst(*pState, pAir->UniqueID);

								if (!pLease || pLease->TaskId == V2TaskNone || pLease->Mode == V2LeaseMode::ZoneHold)
									airReconSearchers.push_back(pAir);
							}
						}

						continue;
					}

					const bool isFlyerUnit = IsFlyerFootV2(pFoot);
					const bool stalledMoveInPlace = isFlyerUnit
						&& (pFoot->CurrentMission == Mission::Move || pFoot->CurrentMission == Mission::AttackMove)
						&& (!pFoot->Destination
							|| ManhattanDist(pFoot->GetMapCoords(), CellClass::Coord2Cell(pFoot->Destination->GetCoords())) <= 2);

					if (pFoot->CurrentMission != Mission::Guard && pFoot->CurrentMission != Mission::Area_Guard
						&& !stalledMoveInPlace)
					{
						// During endgame remnant hunt with 0 known enemy core buildings, unjam ground units
						// stuck in Move/AttackMove toward an unreachable cell across a destroyed bridge/river.
						if (remnantHuntNow && !isFlyerUnit && pFoot->Destination != nullptr
							&& (pFoot->CurrentMission == Mission::Move || pFoot->CurrentMission == Mission::AttackMove))
						{
							const CellStruct dstC = CellClass::Coord2Cell(pFoot->Destination->GetCoords());
							const int footZone = MapClass::Instance.GetMovementZoneType(
								pFoot->GetMapCoords(), MovementZone::Normal, pFoot->OnBridge);
							const int dstZone = (dstC != CellStruct::Empty && MapClass::Instance.CoordinatesLegal(dstC))
								? MapClass::Instance.GetMovementZoneType(dstC, MovementZone::Normal, false)
								: -1;

							if (footZone > 1 && dstZone > 1
								&& !IsFootSameGroundCellV2(pHouse, pFoot, dstC, footZone, dstZone))
							{
								auto const* const pLease = FindUnitLeaseConst(*pState, pFoot->UniqueID);

								if (!pLease || pLease->TaskId == V2TaskNone || pLease->Mode == V2LeaseMode::ZoneHold)
								{
									pFoot->ClearMegaMissionData();
									pFoot->SetDestination(nullptr, true);
									pFoot->ClearNavigationList();
									pFoot->QueueMission(Mission::Guard, false);
								}
							}
						}

						continue;
					}

					if (IsFootLeavingFactory(pFoot) || IsHarvesterUnit(pFoot) || IsDeployerVehicle(pFoot)
						|| NeuralAIv1Muscles::IsFootInLandTaxi(pHouse, pFoot->UniqueID)
						|| NeuralAIv1Muscles::IsFootInTransportOp(pHouse, pFoot->UniqueID))
					{
						continue;
					}

					auto const pType = pFoot->GetTechnoType();

					if (!pType || pFoot->SlaveOwner != nullptr || pType->Slaved)
						continue;

					// Never hijack troop/amphibious/airborne transports into solo remnant sweeping
					if (IsNonCombatTransportForSweepV2(pFoot, pType))
					{
						continue;
					}

					if (pFoot->WhatAmI() == AbstractType::Infantry)
					{
						auto const pInfT = static_cast<const InfantryTypeClass*>(pType);

						if (pInfT->Engineer || (pInfT->Infiltrate && pInfT->Agent) || pInfT->VehicleThief)
							continue;
					}

					if (auto const* pLease = FindUnitLeaseConst(*pState, pFoot->UniqueID))
					{
						if (pLease->TaskId != V2TaskNone && pLease->Mode != V2LeaseMode::ZoneHold)
							continue;
					}

					if (isFlyerUnit)
						flyerSearchers.push_back(pFoot);

					if (pType->Naval || IsSelfWaterCrosser(pType))
						waterOrFlyerSearchers.push_back(pFoot);

					if (!isFlyerUnit && (!pType->Naval || IsSelfWaterCrosser(pType)))
						landSearchers.push_back(pFoot);
				}

				auto sortFastest = [](FootClass* a, FootClass* b)
				{
					const int sa = a->GetTechnoType() ? a->GetTechnoType()->Speed : 0;
					const int sb = b->GetTechnoType() ? b->GetTechnoType()->Speed : 0;

					if (sa != sb)
						return sa > sb;

					return a->UniqueID < b->UniqueID;
				};

				LTRBStruct bounds = MapClass::Instance.MapCoordBounds;

				if (bounds.Right <= bounds.Left || bounds.Bottom <= bounds.Top)
					bounds = LTRBStruct { 0, 0, 255, 255 };

				// Step 1: Collect unexplored shrouded land pockets across the ENTIRE map (incl. corners/edges
				// unreachable on foot due to broken bridges or rivers) for flyers & aircraft recon.
				std::vector<CellStruct> shroudedMapPockets;

				if (!flyerSearchers.empty() || !airReconSearchers.empty())
				{
					for (int y = std::max(4, bounds.Top + 4); y <= bounds.Bottom - 4; y += 10)
					{
						for (int x = std::max(4, bounds.Left + 4); x <= bounds.Right - 4; x += 10)
						{
							const CellStruct c { static_cast<short>(x), static_cast<short>(y) };

							if (!MapClass::Instance.IsWithinUsableArea(c, true) || IsCellExploredByV2(pHouse, c))
								continue;

							auto const pCell = MapClass::Instance.TryGetCellAt(c);

							if (!pCell || pCell->LandType == LandType::Water || pCell->LandType == LandType::Rock)
								continue;

							shroudedMapPockets.push_back(c);
						}
					}
				}

				std::vector<CellStruct> claimedShroudCells;
				auto pickSpreadShroudPocket = [&](CellStruct fromCell, bool preferFar) noexcept -> CellStruct
				{
					CellStruct best = CellStruct::Empty;
					int bestScore = INT32_MIN;

					for (auto const& c : shroudedMapPockets)
					{
						bool tooClose = false;

						for (auto const& taken : claimedShroudCells)
						{
							if (ManhattanDist(taken, c) < 18)
							{
								tooClose = true;
								break;
							}
						}

						if (tooClose)
							continue;

						const int d = ManhattanDist(fromCell, c);
						const int sc = preferFar ? d : -d;

						if (sc > bestScore)
						{
							bestScore = sc;
							best = c;
						}
					}

					if (best != CellStruct::Empty)
						claimedShroudCells.push_back(best);

					return best;
				};

				// Dispatch JumpJet / BalloonHover / Flying units to shroud corners first (can fly over broken bridges!)
				if (!flyerSearchers.empty() && !shroudedMapPockets.empty())
				{
					std::sort(flyerSearchers.begin(), flyerSearchers.end(), sortFastest);
					const size_t flyerBudget = std::min<size_t>(flyerSearchers.size(), remnantHuntNow ? 12u : 4u);

					for (size_t i = 0u; i < flyerBudget; ++i)
					{
						FootClass* const pFlyer = flyerSearchers[i];
						const CellStruct pocket = pickSpreadShroudPocket(pFlyer->GetMapCoords(), (i % 2u) == 0u);

						if (pocket == CellStruct::Empty)
							break;

						if (CellClass* const pPlace = MapClass::Instance.TryGetCellAt(pocket))
						{
							V2SyncArchiveTarget(pFlyer, pocket);
							NeuralAIv1Muscles::OrderFootToAttackMove(pFlyer, pPlace);
							NeuralAIv1Muscles::NoteRemnantSearcherForV2(pHouse, pFlyer, pocket);
						}
					}
				}

				// Dispatch up to 4 idle armed Aircraft on fog-fair recon flyovers to reveal corner shroud pockets
				if (!airReconSearchers.empty() && !shroudedMapPockets.empty())
				{
					std::sort(airReconSearchers.begin(), airReconSearchers.end(),
						[](AircraftClass* a, AircraftClass* b) { return a->UniqueID < b->UniqueID; });
					const size_t airBudget = std::min<size_t>(airReconSearchers.size(), 4u);

					for (size_t i = 0u; i < airBudget; ++i)
					{
						AircraftClass* const pAir = airReconSearchers[i];
						const CellStruct pocket = pickSpreadShroudPocket(pAir->GetMapCoords(), true);

						if (pocket == CellStruct::Empty)
							break;

						if (CellClass* const pPlace = MapClass::Instance.TryGetCellAt(pocket))
						{
							pAir->SetTarget(nullptr);
							pAir->SetDestination(pPlace, true);
							pAir->QueueMission(Mission::Move, true);
						}
					}
				}

				// Step 2: Dispatch ground searchers ONLY to shrouded cells actually reachable on foot
				std::sort(landSearchers.begin(), landSearchers.end(), sortFastest);
				const size_t landBudget = std::min<size_t>(landSearchers.size(), remnantHuntNow ? 10u : 6u);

				if (landBudget > 0u)
				{
					const std::vector<CellStruct> places = NeuralAIv1Muscles::FindRemnantSearchCellsForV2(pHouse, landBudget * 2u);
					size_t landSent = 0u;

					for (size_t pi = 0u; pi < places.size() && landSent < landBudget; ++pi)
					{
						const CellStruct place = places[pi];
						const int placeZone = (place != CellStruct::Empty && MapClass::Instance.CoordinatesLegal(place))
							? MapClass::Instance.GetMovementZoneType(place, MovementZone::Normal, false)
							: -1;

						if (placeZone <= 1)
							continue;

						FootClass* pChosenScout = nullptr;

						for (size_t si = 0u; si < landSearchers.size(); ++si)
						{
							FootClass* const pCand = landSearchers[si];

							if (!pCand)
								continue;

							const int candZone = MapClass::Instance.GetMovementZoneType(
								pCand->GetMapCoords(), MovementZone::Normal, pCand->OnBridge);

							if (candZone > 1 && IsFootSameGroundCellV2(pHouse, pCand, place, candZone, placeZone))
							{
								pChosenScout = pCand;
								landSearchers[si] = nullptr;
								break;
							}
						}

						if (!pChosenScout)
							continue;

						if (CellClass* const pPlace = MapClass::Instance.TryGetCellAt(place))
						{
							V2SyncArchiveTarget(pChosenScout, place);
							NeuralAIv1Muscles::OrderFootToAttackMove(pChosenScout, pPlace);
							NeuralAIv1Muscles::NoteRemnantSearcherForV2(pHouse, pChosenScout, place);
							++landSent;
						}
					}
				}

				// Sweep shrouded useful water pockets with up to 2 idle ships/hovercraft/flyers
				if (!waterOrFlyerSearchers.empty())
				{
					std::sort(waterOrFlyerSearchers.begin(), waterOrFlyerSearchers.end(), sortFastest);
					int waterSent = 0;

					for (auto const pWaterScout : waterOrFlyerSearchers)
					{
						if (waterSent >= 2)
							break;

						if (pWaterScout->CurrentMission == Mission::Move || pWaterScout->CurrentMission == Mission::AttackMove
							|| pWaterScout->QueuedMission == Mission::Move || pWaterScout->QueuedMission == Mission::AttackMove)
						{
							continue;
						}

						auto const pType = pWaterScout->GetTechnoType();
						const bool canCrossLand = IsAmphibiousLandAndWaterV2(pType) || IsFlyerFootV2(pWaterScout);
						CellStruct bestWater = CellStruct::Empty;
						int bestDist = INT32_MAX;
						const CellStruct cur = pWaterScout->GetMapCoords();

						for (int y = std::max(4, bounds.Top + 4); y <= bounds.Bottom - 4; y += 12)
						{
							for (int x = std::max(4, bounds.Left + 4); x <= bounds.Right - 4; x += 12)
							{
								const CellStruct c { static_cast<short>(x), static_cast<short>(y) };

								if (!MapClass::Instance.IsWithinUsableArea(c, true) || IsCellExploredByV2(pHouse, c))
									continue;

								auto const pCell = MapClass::Instance.TryGetCellAt(c);

								if (!pCell || pCell->LandType != LandType::Water || pCell->ContainsBridge()
									|| !NeuralAIv1Muscles::IsUsefulWaterCellForV2(c))
								{
									continue;
								}

								if (!canCrossLand && pType->Naval
									&& NeuralAIv1Muscles::IsOutOfNavalReach(pWaterScout, c, INT32_MAX))
								{
									continue;
								}

								const int d = ManhattanDist(cur, c);

								if (d < bestDist)
								{
									bestDist = d;
									bestWater = c;
								}
							}
						}

						if (bestWater != CellStruct::Empty)
						{
							if (CellClass* const pWC = MapClass::Instance.TryGetCellAt(bestWater))
							{
								V2SyncArchiveTarget(pWaterScout, bestWater);
								NeuralAIv1Muscles::OrderFootToAttackMove(pWaterScout, pWC);
								++waterSent;
							}
						}
					}
				}

				// Fog-fair underwater/cloak sonar sweep + progressive explored-land stealth/disguise sensor sweep:
				// escalates sensor count, grid density, and idle-task reclamation over remnantDryFrames so hidden
				// cloaked/disguised remnants across large maps are uncovered rapidly.
				if (remnantHuntNow)
				{
					auto getEffectiveCloakSensorRadius = [](const TechnoTypeClass* pT) noexcept -> int
					{
						if (!pT)
							return 0;

						if (pT->SensorsSight > 0)
							return pT->SensorsSight;

						if (pT->Sensors)
							return std::max(1, pT->Sight);

						return 0;
					};

					const bool allowReclaimIdleTaskSensors = (remnantDryFrames >= 900);
					const int maxSonarSent = (remnantDryFrames >= 4500) ? 24
						: ((remnantDryFrames >= 3150) ? 16
							: ((remnantDryFrames >= 1800) ? 12
								: ((remnantDryFrames >= 900) ? 8 : 4)));
					const int sonarTargetSpacing = (remnantDryFrames >= 3150) ? 8
						: ((remnantDryFrames >= 1800) ? 10 : 14);
					const int maxLandSensors = (remnantDryFrames >= 4500) ? 48
						: ((remnantDryFrames >= 3150) ? 32
							: ((remnantDryFrames >= 1800) ? 20
								: ((remnantDryFrames >= 900) ? 12 : 6)));
					const int landGridStep = (remnantDryFrames >= 4500) ? 4
						: ((remnantDryFrames >= 3150) ? 5
							: ((remnantDryFrames >= 1800) ? 6
								: ((remnantDryFrames >= 900) ? 7 : 8)));
					const int landTargetSpacing = (remnantDryFrames >= 4500) ? 6
						: ((remnantDryFrames >= 3150) ? 7
							: ((remnantDryFrames >= 1800) ? 9
								: ((remnantDryFrames >= 900) ? 11 : 14)));

					std::vector<DWORD> dispatchedSonarIds;
					std::vector<int> ownCoveredWaterZones;
					std::vector<CellStruct> chosenSonarTargets;
					std::vector<CellStruct> chosenLandSensorTargets;

					for (auto const pBld : pHouse->Buildings)
					{
						if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type
							|| pBld->Type->Factory != AbstractType::UnitType || !pBld->Type->Naval)
						{
							continue;
						}

						const int wz = MapClass::Instance.GetMovementZoneType(pBld->GetMapCoords(), MovementZone::Water, false);

						if (wz >= 0 && std::find(ownCoveredWaterZones.begin(), ownCoveredWaterZones.end(), wz) == ownCoveredWaterZones.end())
							ownCoveredWaterZones.push_back(wz);
					}

					// Pre-seed target lists with in-transit own sensor destinations so consecutive waves
					// fan out into uncovered regions instead of sending multiple sensors to the same sector.
					std::vector<FootClass*> sonarSensors;

					for (auto const pFoot : FootClass::Array)
					{
						if (!pFoot || pFoot->Owner != pHouse || !pFoot->IsAlive || pFoot->InLimbo
							|| pFoot->Transporter || pFoot->BunkerLinkedItem || pFoot->WhatAmI() == AbstractType::Aircraft)
						{
							continue;
						}

						auto const pHT = pFoot->GetTechnoType();

						if (!pHT || pFoot->SlaveOwner != nullptr || pHT->Slaved)
							continue;

						if (pHT->Naval && !IsAmphibiousLandAndWaterV2(pHT))
						{
							const int swz = MapClass::Instance.GetMovementZoneType(pFoot->GetMapCoords(), MovementZone::Water, false);

							if (swz >= 0 && std::find(ownCoveredWaterZones.begin(), ownCoveredWaterZones.end(), swz) == ownCoveredWaterZones.end())
								ownCoveredWaterZones.push_back(swz);
						}

						const bool footHasAnySensor = pHT->Sensors || pHT->SensorsSight > 0
							|| pHT->DetectDisguise || pHT->DetectDisguiseRange > 0;

						if (footHasAnySensor && pFoot->Destination != nullptr
							&& (pFoot->CurrentMission == Mission::Move || pFoot->CurrentMission == Mission::AttackMove))
						{
							const CellStruct dstC = CellClass::Coord2Cell(pFoot->Destination->GetCoords());

							if (auto const pDstCell = MapClass::Instance.TryGetCellAt(dstC))
							{
								if (pDstCell->LandType == LandType::Water)
									chosenSonarTargets.push_back(dstC);
								else
									chosenLandSensorTargets.push_back(dstC);
							}
						}

						if (pFoot->Deactivated || pFoot->IsUnderEMP() || pFoot->Target != nullptr)
							continue;

						if (pFoot->CurrentMission != Mission::Guard && pFoot->CurrentMission != Mission::Area_Guard)
							continue;

						if (pFoot->Destination != nullptr
							|| pFoot->QueuedMission == Mission::Move || pFoot->QueuedMission == Mission::AttackMove)
						{
							continue;
						}

						if (IsFootLeavingFactory(pFoot) || IsHarvesterUnit(pFoot) || IsDeployerVehicle(pFoot)
							|| NeuralAIv1Muscles::IsFootInLandTaxi(pHouse, pFoot->UniqueID)
							|| NeuralAIv1Muscles::IsFootInTransportOp(pHouse, pFoot->UniqueID))
						{
							continue;
						}

						if (IsNonCombatTransportForSweepV2(pFoot, pHT))
						{
							continue;
						}

						if (pFoot->WhatAmI() == AbstractType::Infantry)
						{
							auto const pInfT = static_cast<const InfantryTypeClass*>(pHT);

							if (pInfT->Engineer || (pInfT->Infiltrate && pInfT->Agent) || pInfT->VehicleThief)
								continue;
						}

						if (!pHT->Sensors && pHT->SensorsSight <= 0)
							continue;

						const bool canSonarWater = IsAmphibiousLandAndWaterV2(pHT) || pHT->Naval || IsFlyerFootV2(pFoot);

						if (!canSonarWater)
							continue;

						if (auto const* pLease = FindUnitLeaseConst(*pState, pFoot->UniqueID))
						{
							if (pLease->TaskId != V2TaskNone
								&& !IsRoutineDefendOrZoneHoldV2(pLease)
								&& !allowReclaimIdleTaskSensors)
							{
								continue;
							}
						}

						sonarSensors.push_back(pFoot);
					}

					std::sort(sonarSensors.begin(), sonarSensors.end(), [&](FootClass* a, FootClass* b)
					{
						auto const pTA = a->GetTechnoType();
						auto const pTB = b->GetTechnoType();
						const bool crossA = IsAmphibiousLandAndWaterV2(pTA) || IsFlyerFootV2(a);
						const bool crossB = IsAmphibiousLandAndWaterV2(pTB) || IsFlyerFootV2(b);

						if (crossA != crossB)
							return crossA;

						const int radA = getEffectiveCloakSensorRadius(pTA);
						const int radB = getEffectiveCloakSensorRadius(pTB);

						if (radA != radB)
							return radA > radB;

						const int sa = pTA ? pTA->Speed : 0;
						const int sb = pTB ? pTB->Speed : 0;

						if (sa != sb)
							return sa > sb;

						return a->UniqueID < b->UniqueID;
					});

					const int spanX = std::max(1, bounds.Right - bounds.Left);
					const int spanY = std::max(1, bounds.Bottom - bounds.Top);
					int sonarSent = 0;

					for (auto const pSensor : sonarSensors)
					{
						if (sonarSent >= maxSonarSent)
							break;

						auto const pHT = pSensor->GetTechnoType();
						const bool pureNavalSensor = pHT->Naval && !IsAmphibiousLandAndWaterV2(pHT);
						const bool crossBasinSensor = IsAmphibiousLandAndWaterV2(pHT) || IsFlyerFootV2(pSensor);
						const int phase = (now / sweepCadenceFrames) + pHouse->ArrayIndex * 3 + sonarSent * 13;
						const int offsetX = ((phase * 3) % 8 + 8) % 8;
						const int offsetY = ((phase * 5) % 8 + 8) % 8;
						const int qIdx = ((phase % 64) + 64) % 64;
						const CellStruct sweepPivot {
							static_cast<short>(bounds.Left + (spanX * ((qIdx % 8) * 2 + 1)) / 16),
							static_cast<short>(bounds.Top + (spanY * ((qIdx / 8) * 2 + 1)) / 16)
						};
						const CellStruct cur = pSensor->GetMapCoords();
						CellStruct bestSonarCell = CellStruct::Empty;
						int bestTier = INT32_MAX;
						int bestPivotDist = INT32_MAX;

						for (int y = std::max(2, bounds.Top + 2) + offsetY; y <= bounds.Bottom - 2; y += 8)
						{
							for (int x = std::max(2, bounds.Left + 2) + offsetX; x <= bounds.Right - 2; x += 8)
							{
								const CellStruct c { static_cast<short>(x), static_cast<short>(y) };

								if (!MapClass::Instance.IsWithinUsableArea(c, true) || !IsCellExploredByV2(pHouse, c))
									continue;

								if (ManhattanDist(cur, c) < 8)
									continue;

								auto const pCell = MapClass::Instance.TryGetCellAt(c);

								if (!pCell || pCell->LandType != LandType::Water || pCell->ContainsBridge())
									continue;

								const int wz = MapClass::Instance.GetMovementZoneType(c, MovementZone::Water, false);

								if (wz < 0)
									continue;

								if (HasHouseOrAllySensorV2(pHouse, pCell, false))
									continue;

								if (pureNavalSensor && NeuralAIv1Muscles::IsOutOfNavalReach(pSensor, c, INT32_MAX))
									continue;

								bool tooCloseToOther = false;

								for (const CellStruct& prev : chosenSonarTargets)
								{
									if (ManhattanDist(c, prev) < sonarTargetSpacing)
									{
										tooCloseToOther = true;
										break;
									}
								}

								if (tooCloseToOther)
									continue;

								int tier = 1;

								if (crossBasinSensor
									&& std::find(ownCoveredWaterZones.begin(), ownCoveredWaterZones.end(), wz) == ownCoveredWaterZones.end())
								{
									tier = 0;
								}

								const int pivotDist = ManhattanDist(c, sweepPivot);

								if (tier < bestTier
									|| (tier == bestTier && (pivotDist < bestPivotDist
										|| (pivotDist == bestPivotDist && (c.Y < bestSonarCell.Y
											|| (c.Y == bestSonarCell.Y && c.X < bestSonarCell.X))))))
								{
									bestTier = tier;
									bestPivotDist = pivotDist;
									bestSonarCell = c;
								}
							}
						}

						if (bestSonarCell != CellStruct::Empty)
						{
							if (CellClass* const pSC = MapClass::Instance.TryGetCellAt(bestSonarCell))
							{
								if (auto const* pLease = FindUnitLeaseConst(*pState, pSensor->UniqueID);
									pLease && pLease->TaskId != V2TaskNone)
								{
									DetachUnitFromTask(pHouse, pSensor->UniqueID, pLease->TaskId);
								}

								V2SyncArchiveTarget(pSensor, bestSonarCell);
								NeuralAIv1Muscles::OrderFootToAttackMove(pSensor, pSC);
								chosenSonarTargets.push_back(bestSonarCell);
								dispatchedSonarIds.push_back(pSensor->UniqueID);
								++sonarSent;
							}
						}
					}

					// Fog-fair explored-land stealth & disguise sensor sweep: once shroud is cleared,
					// patrol explored passable land cells not currently covered by friendly/allied
					// sensors/disguise-detectors, escalating progressively from 6 up to 48 sweepers
					// so cloaked or disguised land remnants cannot stall endgame victory.
					std::vector<FootClass*> landSensors;

					for (auto const pFoot : FootClass::Array)
					{
						if (!pFoot || pFoot->Owner != pHouse || !pFoot->IsAlive || pFoot->InLimbo
							|| pFoot->Transporter || pFoot->BunkerLinkedItem || pFoot->WhatAmI() == AbstractType::Aircraft)
						{
							continue;
						}

						if (std::find(dispatchedSonarIds.begin(), dispatchedSonarIds.end(), pFoot->UniqueID) != dispatchedSonarIds.end())
							continue;

						auto const pHT = pFoot->GetTechnoType();

						if (!pHT || pFoot->SlaveOwner != nullptr || pHT->Slaved)
							continue;

						if (pFoot->Deactivated || pFoot->IsUnderEMP() || pFoot->Target != nullptr)
							continue;

						if (pFoot->CurrentMission != Mission::Guard && pFoot->CurrentMission != Mission::Area_Guard)
							continue;

						if (pFoot->Destination != nullptr
							|| pFoot->QueuedMission == Mission::Move || pFoot->QueuedMission == Mission::AttackMove)
						{
							continue;
						}

						if (IsFootLeavingFactory(pFoot) || IsHarvesterUnit(pFoot) || IsDeployerVehicle(pFoot)
							|| NeuralAIv1Muscles::IsFootInLandTaxi(pHouse, pFoot->UniqueID)
							|| NeuralAIv1Muscles::IsFootInTransportOp(pHouse, pFoot->UniqueID))
						{
							continue;
						}

						if (IsNonCombatTransportForSweepV2(pFoot, pHT))
						{
							continue;
						}

						if (pFoot->WhatAmI() == AbstractType::Infantry)
						{
							auto const pInfT = static_cast<const InfantryTypeClass*>(pHT);

							if (pInfT->Engineer || (pInfT->Infiltrate && pInfT->Agent) || pInfT->VehicleThief)
								continue;
						}

						const bool hasCloakSensor = pHT->Sensors || pHT->SensorsSight > 0;
						const bool hasDisguiseSensor = pHT->DetectDisguise || pHT->DetectDisguiseRange > 0;

						if (!hasCloakSensor && !hasDisguiseSensor)
							continue;

						const bool canTraverseLand = !pHT->Naval || IsAmphibiousLandAndWaterV2(pHT) || IsFlyerFootV2(pFoot);

						if (!canTraverseLand)
							continue;

						if (auto const* pLease = FindUnitLeaseConst(*pState, pFoot->UniqueID))
						{
							if (pLease->TaskId != V2TaskNone
								&& !IsRoutineDefendOrZoneHoldV2(pLease)
								&& !allowReclaimIdleTaskSensors)
							{
								continue;
							}
						}

						landSensors.push_back(pFoot);
					}

					std::sort(landSensors.begin(), landSensors.end(), [&](FootClass* a, FootClass* b)
					{
						auto const pTA = a->GetTechnoType();
						auto const pTB = b->GetTechnoType();
						const bool disgA = pTA && (pTA->DetectDisguise || pTA->DetectDisguiseRange > 0);
						const bool disgB = pTB && (pTB->DetectDisguise || pTB->DetectDisguiseRange > 0);

						if (disgA != disgB)
							return disgA;

						const bool crossA = IsAmphibiousLandAndWaterV2(pTA) || IsFlyerFootV2(a);
						const bool crossB = IsAmphibiousLandAndWaterV2(pTB) || IsFlyerFootV2(b);

						if (crossA != crossB)
							return crossA;

						const int radA = std::max(getEffectiveCloakSensorRadius(pTA), pTA ? pTA->DetectDisguiseRange : 0);
						const int radB = std::max(getEffectiveCloakSensorRadius(pTB), pTB ? pTB->DetectDisguiseRange : 0);

						if (radA != radB)
							return radA > radB;

						const int sa = pTA ? pTA->Speed : 0;
						const int sb = pTB ? pTB->Speed : 0;

						if (sa != sb)
							return sa > sb;

						return a->UniqueID < b->UniqueID;
					});

					std::vector<int> sweptGroundZones;
					std::vector<DWORD> dispatchedLandSensorIds;
					int landSensorSent = 0;

					// Pass 0 ensures each distinct occupied ground island gets at least one sweeper
					// alongside cross-water sensors; Pass 1 fills remaining progressive sweep slots.
					for (int pass = 0; pass < 2 && landSensorSent < maxLandSensors; ++pass)
					{
						for (auto const pSensor : landSensors)
						{
							if (landSensorSent >= maxLandSensors)
								break;

							if (std::find(dispatchedLandSensorIds.begin(), dispatchedLandSensorIds.end(), pSensor->UniqueID) != dispatchedLandSensorIds.end())
								continue;

							auto const pHT = pSensor->GetTechnoType();
							const bool canCrossWater = IsAmphibiousLandAndWaterV2(pHT) || IsFlyerFootV2(pSensor);
							const CellStruct cur = pSensor->GetMapCoords();
							const int footZone = canCrossWater
								? -1
								: MapClass::Instance.GetMovementZoneType(cur, MovementZone::Normal, pSensor->OnBridge);

							if (pass == 0 && !canCrossWater && footZone >= 0
								&& std::find(sweptGroundZones.begin(), sweptGroundZones.end(), footZone) != sweptGroundZones.end())
							{
								continue;
							}

							const bool hasCloakSensor = pHT->Sensors || pHT->SensorsSight > 0;
							const bool hasDisguiseSensor = pHT->DetectDisguise || pHT->DetectDisguiseRange > 0;
							const int phase = (now / sweepCadenceFrames) * 7 + pHouse->ArrayIndex * 5 + landSensorSent * 13;
							const int offsetX = ((phase * 3) % landGridStep + landGridStep) % landGridStep;
							const int offsetY = ((phase * 5) % landGridStep + landGridStep) % landGridStep;
							const int qIdx = ((phase % 64) + 64) % 64;
							const CellStruct sweepPivot {
								static_cast<short>(bounds.Left + (spanX * ((qIdx % 8) * 2 + 1)) / 16),
								static_cast<short>(bounds.Top + (spanY * ((qIdx / 8) * 2 + 1)) / 16)
							};
							CellStruct bestLandCell = CellStruct::Empty;
							int bestPivotDist = INT32_MAX;

							for (int y = std::max(2, bounds.Top + 2) + offsetY; y <= bounds.Bottom - 2; y += landGridStep)
							{
								for (int x = std::max(2, bounds.Left + 2) + offsetX; x <= bounds.Right - 2; x += landGridStep)
								{
									const CellStruct c { static_cast<short>(x), static_cast<short>(y) };

									if (!MapClass::Instance.IsWithinUsableArea(c, true) || !IsCellExploredByV2(pHouse, c))
										continue;

									if (ManhattanDist(cur, c) < 6)
										continue;

									auto const pCell = MapClass::Instance.TryGetCellAt(c);

									if (!pCell || pCell->LandType == LandType::Water || pCell->LandType == LandType::Rock
										|| pCell->GetBuilding() != nullptr)
									{
										continue;
									}

									const int cellZone = MapClass::Instance.GetMovementZoneType(c, MovementZone::Normal, false);

									if (cellZone < 0)
										continue;

									if (!canCrossWater && !IsFootSameGroundCellV2(pHouse, pSensor, c, footZone, cellZone))
										continue;

									const bool coveredCloak = hasCloakSensor && HasHouseOrAllySensorV2(pHouse, pCell, false);
									const bool coveredDisguise = hasDisguiseSensor && HasHouseOrAllySensorV2(pHouse, pCell, true);

									if (hasCloakSensor && hasDisguiseSensor)
									{
										if (coveredCloak && coveredDisguise)
											continue;
									}
									else if (hasDisguiseSensor)
									{
										if (coveredDisguise)
											continue;
									}
									else if (coveredCloak)
									{
										continue;
									}

									bool tooCloseToOther = false;

									for (const CellStruct& prev : chosenLandSensorTargets)
									{
										if (ManhattanDist(c, prev) < landTargetSpacing)
										{
											tooCloseToOther = true;
											break;
										}
									}

									if (tooCloseToOther)
										continue;

									const int pivotDist = ManhattanDist(c, sweepPivot);

									if (pivotDist < bestPivotDist
										|| (pivotDist == bestPivotDist && (c.Y < bestLandCell.Y
											|| (c.Y == bestLandCell.Y && c.X < bestLandCell.X))))
									{
										bestPivotDist = pivotDist;
										bestLandCell = c;
									}
								}
							}

							if (bestLandCell != CellStruct::Empty)
							{
								if (CellClass* const pLC = MapClass::Instance.TryGetCellAt(bestLandCell))
								{
									if (auto const* pLease = FindUnitLeaseConst(*pState, pSensor->UniqueID);
										pLease && pLease->TaskId != V2TaskNone)
									{
										DetachUnitFromTask(pHouse, pSensor->UniqueID, pLease->TaskId);
									}

									bool sensorArmed = false;

									for (int w = 0; w < 2; ++w)
									{
										const WeaponTypeClass* const pW = pHT->GetWeapon(w, false).WeaponType;

										if (GetEffectiveWeaponDamageV2(pW) > 0 && !pW->NeverUse && !pW->Camera)
										{
											sensorArmed = true;
											break;
										}
									}

									V2SyncArchiveTarget(pSensor, bestLandCell);

									if (sensorArmed)
										NeuralAIv1Muscles::OrderFootToAttackMove(pSensor, pLC);
									else
										NeuralAIv1Muscles::IssueMoveOrder(pSensor, pLC, 1.5);

									chosenLandSensorTargets.push_back(bestLandCell);
									dispatchedLandSensorIds.push_back(pSensor->UniqueID);

									if (!canCrossWater && footZone >= 0
										&& std::find(sweptGroundZones.begin(), sweptGroundZones.end(), footZone) == sweptGroundZones.end())
									{
										sweptGroundZones.push_back(footZone);
									}

									++landSensorSent;
								}
							}
						}
					}
				}

				// Finish off visible remnant airborne, afloat, underwater, landed-aircraft, or revealed
				// ground enemy stragglers (100% fog-fair; selects nearest reachable hunters deterministically)
				auto canHitTargetLayer = [](const TechnoTypeClass* pT, bool targetAir) -> bool
				{
					if (!pT)
						return false;

					for (int w = 0; w < 2; ++w)
					{
						const WeaponTypeClass* const pW = pT->GetWeapon(w, false).WeaponType;

						if (GetEffectiveWeaponDamageV2(pW) > 0 && pW->Projectile && !pW->NeverUse && !pW->Camera
							&& (targetAir ? pW->Projectile->AA : pW->Projectile->AG))
						{
							return true;
						}
					}

					return false;
				};

				for (auto const pRem : TechnoClass::Array)
				{
					if (!pRem || pRem->InLimbo || !pRem->IsAlive || !pRem->Owner
						|| pRem->WhatAmI() == AbstractType::Building || !IsHostileHouse(pHouse, pRem->Owner)
						|| IsHostileTechnoHiddenV2(pHouse, pRem))
					{
						continue;
					}

					const CellStruct rc = pRem->GetMapCoords();

					if (!IsCellKnownToV2(pHouse, rc))
						continue;

					const auto* const pRemType = pRem->GetTechnoType();
					const bool remUnderwater = pRemType && pRemType->Underwater;
					const bool remAir = pRem->IsInAir();
					auto const pRemCell = remAir ? nullptr : MapClass::Instance.TryGetCellAt(rc);
					const bool remAfloat = pRemCell && pRemCell->LandType == LandType::Water && !pRem->OnBridge;
					const bool remLandedAir = !remAir && pRem->WhatAmI() == AbstractType::Aircraft;
					const bool remGround = remnantHuntNow && !remAir && !remAfloat && !remLandedAir && !remUnderwater;

					if (!remAir && !remAfloat && !remLandedAir && !remUnderwater && !remGround)
						continue;

					const int remGroundZone = remGround
						? MapClass::Instance.GetMovementZoneType(rc, MovementZone::Normal, pRem->OnBridge)
						: -1;

					std::vector<std::pair<int, FootClass*>> hunterCands;

					for (auto const pHunter : FootClass::Array)
					{
						if (!pHunter || pHunter->Owner != pHouse || !pHunter->IsAlive || pHunter->InLimbo
							|| pHunter->Transporter || pHunter->Deactivated
							|| pHunter->IsUnderEMP() || pHunter->Target != nullptr)
						{
							continue;
						}

						if (IsFootLeavingFactory(pHunter) || IsHarvesterUnit(pHunter) || IsDeployerVehicle(pHunter))
							continue;

						auto const pHT = pHunter->GetTechnoType();

						if (!pHT)
							continue;

						const bool canHit = remUnderwater
							? CanTechnoHitUnderwaterV2(pHT)
							: canHitTargetLayer(pHT, remAir);

						if (!canHit)
							continue;

						const int rawDist = ManhattanDist(pHunter->GetMapCoords(), rc);

						if (auto* const pAirHunter = abstract_cast<AircraftClass*>(pHunter))
						{
							if (IsAircraftReadyForSortie(pAirHunter))
								hunterCands.emplace_back(rawDist / 2, pHunter);

							continue;
						}

						if (pHunter->CurrentMission != Mission::Guard && pHunter->CurrentMission != Mission::Area_Guard)
							continue;

						const auto* const pLease = FindUnitLeaseConst(*pState, pHunter->UniqueID);

						if (pLease && pLease->TaskId != V2TaskNone)
						{
							const bool canUseLease = (remUnderwater || remAfloat || remGround)
								? IsRoutineDefendOrZoneHoldV2(pLease)
								: (pLease->Mode == V2LeaseMode::ZoneHold);

							if (!canUseLease)
								continue;
						}

						if (remAfloat || remUnderwater)
						{
							if (pHT->Naval && !IsAmphibiousLandAndWaterV2(pHT))
							{
								if (NeuralAIv1Muscles::IsOutOfNavalReach(pHunter, rc, INT32_MAX))
									continue;
							}
							else if (!IsAmphibiousLandAndWaterV2(pHT) && !IsFlyerFootV2(pHunter))
							{
								if (remUnderwater || rawDist > 12)
									continue;
							}
						}
						else if (remGround)
						{
							if (pHT->Naval && !IsAmphibiousLandAndWaterV2(pHT) && !IsFlyerFootV2(pHunter))
								continue;

							if (!IsAmphibiousLandAndWaterV2(pHT) && !IsFlyerFootV2(pHunter))
							{
								const int hZone = MapClass::Instance.GetMovementZoneType(
									pHunter->GetMapCoords(), MovementZone::Normal, pHunter->OnBridge);

								if (remGroundZone >= 0
									&& !IsFootSameGroundCellV2(pHouse, pHunter, rc, hZone, remGroundZone))
								{
									continue;
								}
							}
						}

						hunterCands.emplace_back(rawDist, pHunter);
					}

					std::sort(hunterCands.begin(), hunterCands.end(), [](const auto& a, const auto& b)
					{
						if (a.first != b.first)
							return a.first < b.first;

						return a.second->UniqueID < b.second->UniqueID;
					});

					int huntersAssigned = 0;

					for (const auto& cand : hunterCands)
					{
						if (huntersAssigned >= 6)
							break;

						FootClass* const pHunter = cand.second;

						if (auto* const pAirHunter = abstract_cast<AircraftClass*>(pHunter))
						{
							NeuralAIv1Muscles::OrderAircraftAttack(pAirHunter, pRem);
							++huntersAssigned;
							continue;
						}

						if (const auto* const pLease = FindUnitLeaseConst(*pState, pHunter->UniqueID);
							pLease && pLease->TaskId != V2TaskNone && (remUnderwater || remAfloat || remGround))
						{
							DetachUnitFromTask(pHouse, pHunter->UniqueID, pLease->TaskId);
						}

						V2SyncArchiveTarget(pHunter, rc);
						NeuralAIv1Muscles::OrderFootAttack(pHunter, pRem);
						++huntersAssigned;
					}
				}
			}
		}

		// Autonomous overwhelming-army multi-front assault surge (100% fog-fair):
		// when macro production accumulates >= 24 idle/reassignable combat units while < 2 offensive
		// waves are active and home base is safe, launch aggressive multi-front AttackZone waves against
		// the highest-value reachable known enemy base nodes.
		if (now > 0 && (now < pState->LastArmySurgeFrame || now - pState->LastArmySurgeFrame >= 90)
			&& pState->ActiveTasks.size() < V2MaxActiveTasks
			&& !IsUrgentOwnThreatNodeV2(graph, 0u))
		{
			pState->LastArmySurgeFrame = now;
			bool anyKnownEnemyNodeBld = false;

			for (uint8_t ni = 1u; ni < graph.NodeCount && ni < MAX_SPATIAL_NODES; ++ni)
			{
				if (graph.NodeStats[ni].EnemyBuildingCost > 0)
				{
					anyKnownEnemyNodeBld = true;
					break;
				}
			}

			if (anyKnownEnemyNodeBld)
			{
				int activeOffensiveTasks = 0;
				uint32_t activeOffNodeMask = 0u;

				for (auto const& t : pState->ActiveTasks)
				{
					if (t.State == V2TaskState::Completed || t.State == V2TaskState::Aborted || t.MemberUids.empty())
						continue;

					if (t.Primitive == V2PrimitiveId::AttackZone
						|| t.Primitive == V2PrimitiveId::HarassEcoZone
						|| t.Primitive == V2PrimitiveId::AmphibiousOrAirborneAssaultZone)
					{
						const bool targetsEnemyBld = t.TargetNodeId < graph.NodeCount
							&& graph.NodeStats[t.TargetNodeId].EnemyBuildingCost > 0;

						if (targetsEnemyBld)
						{
							++activeOffensiveTasks;

							if (t.TargetNodeId < MAX_SPATIAL_NODES)
								activeOffNodeMask |= (1u << t.TargetNodeId);
						}
					}
				}

				if (activeOffensiveTasks < 6)
				{
					const int surgeHomeZone = (graph.NodeCount > 0u) ? graph.NodeMeta[0].GroundZone : -1;
					int idleCombatUnits = 0;
					int idleStrandedHomeUnits = 0;
					bool hasIdleSelfWaterUnit = false;
					std::vector<const TechnoTypeClass*> idleGroundCombatTypes;
					std::vector<const TechnoTypeClass*> idleStrandedHomeTypes;
					std::vector<int> idleUnitGroundZones;

					for (auto const pFoot : FootClass::Array)
					{
						if (!pFoot || pFoot->Owner != pHouse || !pFoot->IsAlive || pFoot->InLimbo
							|| pFoot->Health <= 0 || pFoot->Transporter || pFoot->BunkerLinkedItem
							|| pFoot->Deactivated || pFoot->IsUnderEMP() || pFoot->Target != nullptr)
						{
							continue;
						}

						if (pFoot->CurrentMission != Mission::Guard && pFoot->CurrentMission != Mission::Area_Guard)
							continue;

						if (IsFootLeavingFactory(pFoot) || IsHarvesterUnit(pFoot) || IsDeployerVehicle(pFoot)
							|| NeuralAIv1Muscles::IsFootInLandTaxi(pHouse, pFoot->UniqueID)
							|| NeuralAIv1Muscles::IsFootInTransportOp(pHouse, pFoot->UniqueID))
						{
							continue;
						}

						auto const pType = pFoot->GetTechnoType();

						if (!pType || pFoot->SlaveOwner != nullptr || pType->Slaved || pType->Insignificant)
							continue;

						const V2RoleId role = GetCachedRoleId(pType);

						if (role == V2RoleId::TransportCarryall || role == V2RoleId::HarvesterMCV
							|| (RoleBit(role) & (AssaultRoles | RoleBit(V2RoleId::AirStrike))) == 0u)
						{
							continue;
						}

						if (IsNonCombatTransportForSweepV2(pFoot, pType))
						{
							continue;
						}

						if (pFoot->WhatAmI() == AbstractType::Infantry)
						{
							auto const pInf = static_cast<const InfantryClass*>(pFoot);

							if (!pInf->Type || pInf->Type->Engineer
								|| (pInf->Type->Infiltrate && pInf->Type->Agent)
								|| pInf->Type->VehicleThief)
							{
								continue;
							}
						}
						else if (auto const pAir = abstract_cast<const AircraftClass*>(pFoot))
						{
							if (!IsAircraftReadyForSortie(pAir))
								continue;
						}

						auto const* const pLease = FindUnitLeaseConst(*pState, pFoot->UniqueID);

						if (pLease && pLease->TaskId != V2TaskNone && !IsRoutineDefendOrZoneHoldV2(pLease))
							continue;

						++idleCombatUnits;

						if (pFoot->WhatAmI() == AbstractType::Aircraft || IsOrConvertsToSelfWaterCrosserV2(pType))
						{
							hasIdleSelfWaterUnit = true;
						}
						else
						{
							if (std::find(idleGroundCombatTypes.begin(), idleGroundCombatTypes.end(), pType) == idleGroundCombatTypes.end())
								idleGroundCombatTypes.push_back(pType);

							const int fz = MapClass::Instance.GetMovementZoneType(pFoot->GetMapCoords(), MovementZone::Normal, pFoot->OnBridge);

							if (fz > 1 && std::find(idleUnitGroundZones.begin(), idleUnitGroundZones.end(), fz) == idleUnitGroundZones.end())
								idleUnitGroundZones.push_back(fz);

							if (surgeHomeZone > 1 && fz == surgeHomeZone)
							{
								++idleStrandedHomeUnits;

								if (std::find(idleStrandedHomeTypes.begin(), idleStrandedHomeTypes.end(), pType) == idleStrandedHomeTypes.end())
									idleStrandedHomeTypes.push_back(pType);
							}
						}
					}

					const bool normalSurgeReady = activeOffensiveTasks < 2 && idleCombatUnits >= 24;
					const bool sameLandIdleFinisherSurge = activeOffensiveTasks >= 2 && activeOffensiveTasks < 5
						&& idleCombatUnits >= 20;
					const bool strandedSealiftSurge = activeOffensiveTasks >= 2
						&& idleStrandedHomeUnits >= 16
						&& !idleStrandedHomeTypes.empty()
						&& homeAnchor != CellStruct::Empty;

					if (normalSurgeReady || sameLandIdleFinisherSurge || strandedSealiftSurge)
					{
						struct SurgeTargetCand
						{
							uint8_t NodeId { 0u };
							bool AlreadyTargeted { false };
							int32_t Score { INT32_MIN };
						};

						std::vector<SurgeTargetCand> surgeCands;

						for (uint8_t ni = 1u; ni < graph.NodeCount && ni < MAX_SPATIAL_NODES; ++ni)
						{
							if (graph.NodeStats[ni].EnemyBuildingCost <= 0)
								continue;

							const CellStruct nc = SafeNodeCell(graph, ni);

							if (nc == CellStruct::Empty)
								continue;

							const int nodeZone = graph.NodeMeta[ni].GroundZone;
							const bool groundReach = (graph.EdgeMatrix[0][ni] & (EdgeBit::SameGroundZone | EdgeBit::IntactBridge)) != 0u;
							const bool idleAlreadyOnNodeLand = nodeZone > 1
								&& std::find(idleUnitGroundZones.begin(), idleUnitGroundZones.end(), nodeZone) != idleUnitGroundZones.end();
							const bool directLocalReach = groundReach || idleAlreadyOnNodeLand || hasIdleSelfWaterUnit;

							if (!normalSurgeReady)
							{
								bool acceptedExtraSurge = false;

								if (sameLandIdleFinisherSurge && directLocalReach)
									acceptedExtraSurge = true;

								if (!acceptedExtraSurge && strandedSealiftSurge && !groundReach && nodeZone > 1)
								{
									for (auto const pIdleType : idleStrandedHomeTypes)
									{
										if (NeuralAIv1Muscles::CanHouseCarryWithOwnedTransport(pHouse, pIdleType, homeAnchor, nc))
										{
											acceptedExtraSurge = true;
											break;
										}
									}
								}

								if (!acceptedExtraSurge)
									continue;
							}
							else
							{
								bool ferryReach = false;

								if (!directLocalReach && homeAnchor != CellStruct::Empty)
								{
									for (auto const pIdleType : idleGroundCombatTypes)
									{
										if (NeuralAIv1Muscles::CanHouseCarryNow(pHouse, pIdleType, homeAnchor, nc))
										{
											ferryReach = true;
											break;
										}
									}
								}

								if (!directLocalReach && !ferryReach)
									continue;
							}

							const int dist = (homeAnchor != CellStruct::Empty) ? ManhattanDist(homeAnchor, nc) : 0;
							const int32_t baseBonus = ((graph.NodeMeta[ni].AnchorFlags & AnchorEnemyBase) != 0u) ? 5000 : 0;
							SurgeTargetCand cand {};
							cand.NodeId = ni;
							cand.AlreadyTargeted = (activeOffNodeMask & (1u << ni)) != 0u;
							cand.Score = graph.NodeStats[ni].EnemyBuildingCost + baseBonus
								+ (idleAlreadyOnNodeLand ? 3000 : 0) - dist * 20;
							surgeCands.push_back(cand);
						}

						std::sort(surgeCands.begin(), surgeCands.end(), [](const SurgeTargetCand& a, const SurgeTargetCand& b)
						{
							if (a.AlreadyTargeted != b.AlreadyTargeted)
								return !a.AlreadyTargeted;

							if (a.Score != b.Score)
								return a.Score > b.Score;

							return a.NodeId < b.NodeId;
						});

						const int maxWavesToLaunch = normalSurgeReady ? (2 - activeOffensiveTasks) : 1;
						int wavesLaunched = 0;
						V2SpatialGraph& mutGraph = GetSpatialGraphMutable(pHouse);

						for (auto const& cand : surgeCands)
						{
							if (wavesLaunched >= maxWavesToLaunch || pState->ActiveTasks.size() >= V2MaxActiveTasks)
								break;

							UpdateOwnForceSummary(pHouse, mutGraph);
							const V2OwnForceSummary& force = GetForceSummary(pHouse);

							V2TacticalAction surgeAction {};
							surgeAction.PrimitiveId = static_cast<uint8_t>(V2PrimitiveId::AttackZone);
							surgeAction.TargetNodeId = cand.NodeId;
							surgeAction.RoleMask = static_cast<uint16_t>(AssaultRoles | RoleBit(V2RoleId::AirStrike));
							surgeAction.ForceFrac = static_cast<uint8_t>(V2ForceFrac::Pct75);
							surgeAction.Posture = static_cast<uint8_t>(V2Posture::Aggressive);
							surgeAction.IssuedTaskId = V2TaskNone;

							if (ExecuteTacticalAction(pHouse, mutGraph, force, surgeAction) != V2TaskNone)
								++wavesLaunched;
						}
					}
				}
			}
		}

		// Autonomous naval fleet strike surge (100% fog-fair):
		// wait until a cohesive fleet (>= 7 combat warships with >= 80% parity vs known enemy navy,
		// or >= 12 idle warships) is assembled while 0 NavalStrikeZone tasks are active, then commit
		// the full fleet (Pct100) rather than feeding 4 stragglers piecemeal into defending fleets.
		if (now >= 450 && (now < pState->LastNavalSurgeFrame || now - pState->LastNavalSurgeFrame >= 90)
			&& pState->ActiveTasks.size() < V2MaxActiveTasks)
		{
			pState->LastNavalSurgeFrame = now;
			int activeNavalTasks = 0;

			for (auto const& t : pState->ActiveTasks)
			{
				if (t.State == V2TaskState::Completed || t.State == V2TaskState::Aborted || t.MemberUids.empty())
					continue;

				if (t.Primitive == V2PrimitiveId::NavalStrikeZone)
					++activeNavalTasks;
			}

			if (activeNavalTasks == 0)
			{
				int idleNavalShips = 0;
				int32_t idleNavalValue = 0;
				FootClass* pSampleShip = nullptr;

				for (auto const pFoot : FootClass::Array)
				{
					if (!pFoot || pFoot->Owner != pHouse || !pFoot->IsAlive || pFoot->InLimbo
						|| pFoot->Health <= 0 || pFoot->Transporter || pFoot->BunkerLinkedItem
						|| pFoot->Deactivated || pFoot->IsUnderEMP() || pFoot->Target != nullptr)
					{
						continue;
					}

					if (pFoot->WhatAmI() != AbstractType::Unit || IsFootLeavingFactory(pFoot)
						|| IsHarvesterUnit(pFoot) || IsDeployerVehicle(pFoot))
					{
						continue;
					}

					auto const pType = pFoot->GetTechnoType();

					if (!pType || !pType->Naval || pFoot->SlaveOwner != nullptr || pType->Slaved || pType->Insignificant)
						continue;

					if (IsNonCombatTransportForSweepV2(pFoot, pType))
					{
						continue;
					}

					const V2RoleId role = GetCachedRoleId(pType);

					if ((RoleBit(role) & NavalRoles) == 0u)
						continue;

					auto const* const pLease = FindUnitLeaseConst(*pState, pFoot->UniqueID);

					if (pLease && pLease->TaskId != V2TaskNone && !IsRoutineDefendOrZoneHoldV2(pLease))
						continue;

					const bool stuckDefendNavalMove = pLease && pLease->TaskId != V2TaskNone
						&& IsRoutineDefendOrZoneHoldV2(pLease)
						&& pFoot->CurrentMission == Mission::Move;

					if (pFoot->CurrentMission != Mission::Guard && pFoot->CurrentMission != Mission::Area_Guard
						&& !stuckDefendNavalMove)
					{
						continue;
					}

					++idleNavalShips;
					idleNavalValue += UnitValueEstimate(pType);

					if (!pSampleShip)
						pSampleShip = pFoot;
				}

				const int32_t knownEnemyFleetVal = std::max<int32_t>(0, graph.Intel.EnemyCategoryVal[3]);
				const bool hasNavalMass = (idleNavalShips >= 12)
					|| (idleNavalShips >= 7 && (knownEnemyFleetVal == 0 || idleNavalValue * 5 >= knownEnemyFleetVal * 4));

				if (hasNavalMass && pSampleShip != nullptr)
				{
					uint8_t bestNavalNode = V2InvalidNode;
					int32_t bestNavalScore = INT32_MIN;
					uint8_t bestFogNode = V2InvalidNode;
					int32_t bestFogDist = -1;

					for (uint8_t ni = 1u; ni < graph.NodeCount && ni < MAX_SPATIAL_NODES; ++ni)
					{
						auto const& meta = graph.NodeMeta[ni];
						auto const& stats = graph.NodeStats[ni];
						const bool nodeHasEnemy = stats.EnemyNavalVal > 0 || stats.EnemyBuildingCost > 0
							|| stats.EnemyGroundArmyVal > 0 || (meta.AnchorFlags & AnchorEnemyBase) != 0u;
						const bool nodeIsWater = meta.WaterZone > 0 || (meta.AnchorFlags & AnchorNavalOrIsland) != 0u;

						if (!nodeHasEnemy && !nodeIsWater)
							continue;

						const CellStruct nc = SafeNodeCell(graph, ni);

						if (nc == CellStruct::Empty || NeuralAIv1Muscles::IsOutOfNavalReach(pSampleShip, nc, INT32_MAX))
							continue;

						const int dist = (homeAnchor != CellStruct::Empty) ? ManhattanDist(homeAnchor, nc) : 0;

						if (nodeHasEnemy)
						{
							const int32_t sc = stats.EnemyNavalVal * 2 + stats.EnemyBuildingCost
								+ ((meta.AnchorFlags & AnchorEnemyBase) != 0u ? 4000 : 0) - dist * 12;

							if (bestNavalNode == V2InvalidNode || sc > bestNavalScore)
							{
								bestNavalScore = sc;
								bestNavalNode = ni;
							}
						}
						else if (stats.OwnBuildingCost == 0 && stats.VisionStateQ10 < 1024)
						{
							if (dist > bestFogDist)
							{
								bestFogDist = dist;
								bestFogNode = ni;
							}
						}
					}

					const uint8_t chosenNode = (bestNavalNode != V2InvalidNode)
						? bestNavalNode
						: ((now >= 600) ? bestFogNode : V2InvalidNode);

					if (chosenNode != V2InvalidNode)
					{
						V2SpatialGraph& mutGraph = GetSpatialGraphMutable(pHouse);
						UpdateOwnForceSummary(pHouse, mutGraph);
						const V2OwnForceSummary& force = GetForceSummary(pHouse);

						V2TacticalAction navalSurge {};
						navalSurge.PrimitiveId = static_cast<uint8_t>(V2PrimitiveId::NavalStrikeZone);
						navalSurge.TargetNodeId = chosenNode;
						navalSurge.RoleMask = NavalRoles;
						navalSurge.ForceFrac = static_cast<uint8_t>(V2ForceFrac::Pct100);
						navalSurge.Posture = static_cast<uint8_t>(V2Posture::Aggressive);
						navalSurge.IssuedTaskId = V2TaskNone;
						ExecuteTacticalAction(pHouse, mutGraph, force, navalSurge);
					}
				}
			}
		}

		// Opportunistic exposed enemy Harvester sniping (100% fog-fair, deterministic):
		// when home base is not under urgent threat, send idle attack aircraft or fast raiders
		// to punish exposed enemy harvesters operating away from heavy escort or base defenses.
		if (now >= 1200 && (now < pState->LastHarvSnipeFrame || now - pState->LastHarvSnipeFrame >= 90)
			&& !IsUrgentOwnThreatNodeV2(graph, 0u))
		{
			pState->LastHarvSnipeFrame = now;
			const int coalTarget = NeuralAIv1Muscles::GetCoalitionTargetHouseForV2(pHouse);
			UnitClass* pExposedHarv = nullptr;
			int32_t bestHarvScore = INT32_MIN;
			DWORD bestHarvUid = 0u;
			int bestHarvAA = 0;

			for (auto const pHarv : UnitClass::Array)
			{
				if (!pHarv || !pHarv->IsAlive || pHarv->InLimbo || !pHarv->Type || !pHarv->Owner
					|| !IsHostileHouse(pHouse, pHarv->Owner)
					|| !IsHarvesterUnit(pHarv)
					|| pHarv->Type->Immune || pHarv->Type->Insignificant
					|| pHarv->IsInAir())
				{
					continue;
				}

				if (NeuralAIv1Muscles::IsTacitTrucePartnerForV2(pHouse, pHarv->Owner))
					continue;

				if (IsHostileTechnoHiddenV2(pHouse, pHarv))
					continue;

				const CellStruct hc = pHarv->GetMapCoords();

				if (!IsCellKnownToV2(pHouse, hc))
					continue;

				const int enemyCombatNear = CountKnownEnemyCombatNearCellV2(pHouse, hc, 10);

				if (enemyCombatNear > 2)
					continue;

				int enemyDefsNear = 0;

				for (auto const pDef : BuildingClass::Array)
				{
					if (!pDef || !pDef->IsAlive || pDef->InLimbo || !pDef->Type
						|| pDef->Type->InvisibleInGame
						|| !IsHostileHouse(pHouse, pDef->Owner)
						|| !pDef->Type->IsBaseDefense
						|| !IsEnemyBuildingKnownToV2(pHouse, pDef))
					{
						continue;
					}

					if (ManhattanDist(pDef->GetMapCoords(), hc) <= 10)
						++enemyDefsNear;
				}

				if (enemyDefsNear >= 2)
					continue;

				const int aaNear = CountKnownEnemyAANearCellV2(pHouse, hc, 12);
				const int distHome = (homeAnchor != CellStruct::Empty) ? ManhattanDist(homeAnchor, hc) : 0;
				int32_t score = 4000 - enemyCombatNear * 900 - enemyDefsNear * 1100 - aaNear * 300 - distHome * 25;

				if (HealthBelowPercent(pHarv, 75))
					score += 1000;

				if (coalTarget >= 0 && pHarv->Owner->ArrayIndex == coalTarget)
					score += 800;

				if (!pExposedHarv || score > bestHarvScore || (score == bestHarvScore && pHarv->UniqueID < bestHarvUid))
				{
					pExposedHarv = pHarv;
					bestHarvScore = score;
					bestHarvUid = pHarv->UniqueID;
					bestHarvAA = aaNear;
				}
			}

			if (pExposedHarv != nullptr)
			{
				const CellStruct harvCell = pExposedHarv->GetMapCoords();
				int ownTargetingHarv = 0;
				int ownAirTargetingHarv = 0;

				for (auto const pOwn : FootClass::Array)
				{
					if (!pOwn || pOwn->Owner != pHouse || !pOwn->IsAlive || pOwn->InLimbo)
						continue;

					if (pOwn->Target == pExposedHarv)
					{
						++ownTargetingHarv;

						if (pOwn->WhatAmI() == AbstractType::Aircraft)
							++ownAirTargetingHarv;
					}
				}

				// Air snipe: send up to 2 ready attack aircraft when local AA coverage is minimal
				if (bestHarvAA <= 1 && ownAirTargetingHarv < 2 && ownTargetingHarv < 3)
				{
					struct AirSnipeCand
					{
						AircraftClass* Air { nullptr };
						uint16_t DetachTaskId { V2TaskNone };
						int Dist { INT32_MAX };
						DWORD Uid { 0u };
					};

					std::vector<AirSnipeCand> airCands;

					for (auto const pAir : AircraftClass::Array)
					{
						if (!pAir || pAir->Owner != pHouse || !pAir->IsAlive || pAir->InLimbo
							|| pAir->Health <= 0 || pAir->Deactivated || pAir->IsUnderEMP()
							|| pAir->Target != nullptr || !IsAircraftReadyForSortie(pAir)
							|| HealthBelowPercent(pAir, 45))
						{
							continue;
						}

						if (pAir->CurrentMission == Mission::Attack
							|| pAir->CurrentMission == Mission::Move
							|| pAir->CurrentMission == Mission::Unload)
						{
							continue;
						}

						auto const pAirType = pAir->Type;

						if (!pAirType || pAirType->Insignificant || IsFlyingTransportOrCarryallTypeV2(pAirType))
							continue;

						if (pAirType->Passengers > 0 && !pAirType->OpenTopped && !pAirType->Gunner
							&& !NeuralAIv1Muscles::HasNoManualTransportTags(pAirType))
						{
							continue;
						}

						int airRangeLeptons = 0;

						if (!CanFootDamageGroundUnitV2(pAir, pExposedHarv, airRangeLeptons))
							continue;

						uint16_t detachTaskId = V2TaskNone;
						auto const* const pLease = FindUnitLeaseConst(*pState, pAir->UniqueID);

						if (pLease && pLease->TaskId != V2TaskNone)
						{
							if (pLease->PrimitiveId == static_cast<uint8_t>(V2PrimitiveId::AirStrikeZone)
								|| !IsRoutineDefendOrZoneHoldV2(pLease))
							{
								continue;
							}

							if (pLease->PrimitiveId == static_cast<uint8_t>(V2PrimitiveId::DefendOrInterceptZone))
							{
								if (auto const* const pDefTask = FindActiveTaskConst(*pState, pLease->TaskId))
								{
									if (IsDefendNodeThreatenedV2(pHouse, graph, pDefTask->TargetNodeId, pDefTask->AnchorCell))
										continue;
								}
							}

							detachTaskId = pLease->TaskId;
						}

						AirSnipeCand cand {};
						cand.Air = pAir;
						cand.DetachTaskId = detachTaskId;
						cand.Dist = ManhattanDist(pAir->GetMapCoords(), harvCell);
						cand.Uid = pAir->UniqueID;
						airCands.push_back(cand);
					}

					std::sort(airCands.begin(), airCands.end(), [](const AirSnipeCand& a, const AirSnipeCand& b)
					{
						const bool aLeased = a.DetachTaskId != V2TaskNone;
						const bool bLeased = b.DetachTaskId != V2TaskNone;

						if (aLeased != bLeased)
							return !aLeased;

						if (a.Dist != b.Dist)
							return a.Dist < b.Dist;

						return a.Uid < b.Uid;
					});

					const int airBudget = std::min(2 - ownAirTargetingHarv, 3 - ownTargetingHarv);

					for (int i = 0; i < airBudget && static_cast<size_t>(i) < airCands.size(); ++i)
					{
						auto const& cand = airCands[static_cast<size_t>(i)];

						if (cand.DetachTaskId != V2TaskNone)
							DetachUnitFromTask(pHouse, cand.Uid, cand.DetachTaskId);

						NeuralAIv1Muscles::OrderAircraftAttack(cand.Air, pExposedHarv);
						++ownAirTargetingHarv;
						++ownTargetingHarv;
					}
				}

				// Raider / fast combat snipe: send up to 4 mobile combat units if < 3 units already target it
				if (ownTargetingHarv < 3)
				{
					const int harvGroundZone = MapClass::Instance.GetMovementZoneType(
						harvCell, MovementZone::Normal, pExposedHarv->OnBridge);
					const int harvSubZone = MapClass::Instance.GetMovementZoneType(
						harvCell, MovementZone::Subterrannean, false);
					auto const pHarvCell = MapClass::Instance.TryGetCellAt(harvCell);
					const bool harvOnWater = pHarvCell && pHarvCell->LandType == LandType::Water && !pExposedHarv->OnBridge;

					struct RaiderSnipeCand
					{
						FootClass* Foot { nullptr };
						uint16_t DetachTaskId { V2TaskNone };
						int Dist { INT32_MAX };
						DWORD Uid { 0u };
					};

					std::vector<RaiderSnipeCand> raiderCands;

					for (auto const pFoot : FootClass::Array)
					{
						if (!pFoot || pFoot->Owner != pHouse || !pFoot->IsAlive || pFoot->InLimbo
							|| pFoot->Health <= 0 || pFoot->WhatAmI() == AbstractType::Aircraft
							|| pFoot->Transporter || pFoot->BunkerLinkedItem || pFoot->Deactivated || pFoot->IsUnderEMP()
							|| pFoot->Target != nullptr || HealthBelowPercent(pFoot, 50))
						{
							continue;
						}

						if (pFoot->CurrentMission != Mission::Guard && pFoot->CurrentMission != Mission::Area_Guard)
							continue;

						if (IsFootLeavingFactory(pFoot) || IsHarvesterUnit(pFoot) || IsDeployerVehicle(pFoot)
							|| IsLoadedAssaultTransportV2(pHouse, pFoot)
							|| NeuralAIv1Muscles::IsFootInLandTaxi(pHouse, pFoot->UniqueID)
							|| NeuralAIv1Muscles::IsFootInTransportOp(pHouse, pFoot->UniqueID)
							|| NeuralAIv1Muscles::IsFootOnRepairTrip(pHouse, pFoot->UniqueID))
						{
							continue;
						}

						auto const pType = pFoot->GetTechnoType();

						if (!pType || pFoot->SlaveOwner != nullptr || pType->Slaved || pType->Insignificant)
							continue;

						const V2RoleId role = GetCachedRoleId(pType);

						if (role == V2RoleId::TransportCarryall
							|| role == V2RoleId::HarvesterMCV
							|| role == V2RoleId::SpecOpsEngSpy)
						{
							continue;
						}

						if (IsNonCombatTransportForSweepV2(pFoot, pType))
						{
							continue;
						}

						if (pFoot->WhatAmI() == AbstractType::Infantry)
						{
							auto const pInf = static_cast<const InfantryClass*>(pFoot);

							if (!pInf->Type || pInf->Type->Engineer
								|| (pInf->Type->Infiltrate && pInf->Type->Agent)
								|| pInf->Type->VehicleThief || pInf->Type->Doggie)
							{
								continue;
							}
						}

						const bool isFlyer = IsFlyerFootV2(pFoot);
						const bool isAmphib = IsAmphibiousLandAndWaterV2(pType);

						if (pType->Naval && !isAmphib && !isFlyer)
							continue;

						const bool fastOrMobileCombat = pType->Speed >= 5
							|| role == V2RoleId::RaiderFast
							|| role == V2RoleId::MBT
							|| role == V2RoleId::AirStrike;

						if (!fastOrMobileCombat)
							continue;

						const CellStruct fc = pFoot->GetMapCoords();
						const int dist = ManhattanDist(fc, harvCell);

						if (dist > 48)
							continue;

						int maxRangeLeptons = 0;

						if (!CanFootDamageGroundUnitV2(pFoot, pExposedHarv, maxRangeLeptons))
							continue;

						if (!isFlyer && !isAmphib && !IsSelfWaterCrosser(pType))
						{
							if (IsSubterraneanFootV2(pFoot))
							{
								const int uSubZone = MapClass::Instance.GetMovementZoneType(fc, MovementZone::Subterrannean, false);

								if (uSubZone > 1 && harvSubZone > 1 && uSubZone != harvSubZone)
									continue;
							}
							else
							{
								if (harvOnWater)
									continue;

								const int uZone = MapClass::Instance.GetMovementZoneType(fc, MovementZone::Normal, pFoot->OnBridge);

								if (uZone > 1 && harvGroundZone > 1 && uZone != harvGroundZone)
									continue;
							}
						}

						uint16_t detachTaskId = V2TaskNone;
						auto const* const pLease = FindUnitLeaseConst(*pState, pFoot->UniqueID);

						if (pLease && pLease->TaskId != V2TaskNone)
						{
							if (!IsRoutineDefendOrZoneHoldV2(pLease))
								continue;

							if (pLease->PrimitiveId == static_cast<uint8_t>(V2PrimitiveId::DefendOrInterceptZone))
							{
								if (auto const* const pDefTask = FindActiveTaskConst(*pState, pLease->TaskId))
								{
									if (IsDefendNodeThreatenedV2(pHouse, graph, pDefTask->TargetNodeId, pDefTask->AnchorCell))
										continue;
								}
							}

							detachTaskId = pLease->TaskId;
						}

						RaiderSnipeCand cand {};
						cand.Foot = pFoot;
						cand.DetachTaskId = detachTaskId;
						cand.Dist = dist;
						cand.Uid = pFoot->UniqueID;
						raiderCands.push_back(cand);
					}

					std::sort(raiderCands.begin(), raiderCands.end(), [](const RaiderSnipeCand& a, const RaiderSnipeCand& b)
					{
						const bool aLeased = a.DetachTaskId != V2TaskNone;
						const bool bLeased = b.DetachTaskId != V2TaskNone;

						if (aLeased != bLeased)
							return !aLeased;

						if (a.Dist != b.Dist)
							return a.Dist < b.Dist;

						return a.Uid < b.Uid;
					});

					const int raiderBudget = std::min(4, 4 - ownTargetingHarv);

					for (int i = 0; i < raiderBudget && static_cast<size_t>(i) < raiderCands.size(); ++i)
					{
						auto const& cand = raiderCands[static_cast<size_t>(i)];

						if (cand.DetachTaskId != V2TaskNone)
							DetachUnitFromTask(pHouse, cand.Uid, cand.DetachTaskId);

						if (cand.Foot->MegaMission == Mission::AttackMove)
							cand.Foot->ClearMegaMissionData();

						V2SyncArchiveTarget(cand.Foot, harvCell);
						NeuralAIv1Muscles::OrderFootAttack(cand.Foot, pExposedHarv);
						++ownTargetingHarv;
					}
				}
			}
		}

		// Periodic bridge demolition sweep (100% fog-fair, deterministic):
		// dispatches C4 commandos or bridge-destroying specialists to the bridge repair hut, or
		// coordinates idle/routine-defend combat units and ready attack aircraft to drop the bridge deck.
		if (now > 0 && (now < pState->LastBridgeDemoFrame || now - pState->LastBridgeDemoFrame >= 45))
		{
			pState->LastBridgeDemoFrame = now;
			CellStruct deckCell = CellStruct::Empty;
			BuildingClass* pHut = nullptr;
			bool isLow = false;
			bool isSeaLane = false;
			bool isAmbushOrMoat = false;
			int demoSpan = -1;

			if (NeuralAIv1Muscles::QueryBridgeDemolitionTargetV2(
				pHouse, deckCell, pHut, isLow, isSeaLane, isAmbushOrMoat, demoSpan))
			{
				bool hutDemolisherDispatched = false;

				if (pHut != nullptr && pHut->IsAlive && !pHut->InLimbo)
				{
					bool hutAlreadyTargeted = false;

					for (auto const pOwn : FootClass::Array)
					{
						if (!pOwn || pOwn->Owner != pHouse || !pOwn->IsAlive || pOwn->InLimbo)
							continue;

						if (pOwn->Target == pHut || pOwn->Destination == pHut)
						{
							hutAlreadyTargeted = true;
							break;
						}
					}

					if (!hutAlreadyTargeted)
					{
						const CellStruct hutCell = pHut->GetMapCoords();
						const int hutZone = BuildingGroundZoneV2(pHut);
						const int hutSubZone = MapClass::Instance.GetMovementZoneType(hutCell, MovementZone::Subterrannean, false);

						FootClass* pBestHutDemo = nullptr;
						uint16_t bestHutDetachTaskId = V2TaskNone;
						int bestHutDist = INT32_MAX;
						DWORD bestHutUid = UINT32_MAX;
						bool bestUseFakeEng = false;
						bool bestUseHutC4 = false;

						for (auto const pFoot : FootClass::Array)
						{
							if (!pFoot || pFoot->Owner != pHouse || !pFoot->IsAlive || pFoot->InLimbo
								|| pFoot->Health <= 0 || pFoot->WhatAmI() == AbstractType::Aircraft
								|| pFoot->Transporter || pFoot->BunkerLinkedItem || pFoot->Deactivated || pFoot->IsUnderEMP()
								|| pFoot->OnBridge || pFoot->Target != nullptr)
							{
								continue;
							}

							if (pFoot->CurrentMission != Mission::Guard
								&& pFoot->CurrentMission != Mission::Area_Guard
								&& pFoot->CurrentMission != Mission::Sleep)
							{
								continue;
							}

							if (IsFootLeavingFactory(pFoot) || IsHarvesterUnit(pFoot) || IsDeployerVehicle(pFoot)
								|| NeuralAIv1Muscles::IsFootInTransportOp(pHouse, pFoot->UniqueID)
								|| NeuralAIv1Muscles::IsFootInLandTaxi(pHouse, pFoot->UniqueID)
								|| NeuralAIv1Muscles::IsFootOnRepairTrip(pHouse, pFoot->UniqueID))
							{
								continue;
							}

							auto const pType = pFoot->GetTechnoType();

							if (!pType || pFoot->SlaveOwner != nullptr || pType->Slaved || pType->Insignificant)
								continue;

							uint16_t detachTaskId = V2TaskNone;
							auto const* const pLease = FindUnitLeaseConst(*pState, pFoot->UniqueID);

							if (pLease && pLease->TaskId != V2TaskNone)
							{
								if (!IsRoutineDefendOrZoneHoldV2(pLease))
									continue;

								detachTaskId = pLease->TaskId;
							}

							bool useHutC4 = false;
							bool useFakeEngHut = false;

							if (!NeuralAIv1Muscles::CanUnitDemolishBridgeV2(pFoot, pHut, isLow, useHutC4, useFakeEngHut)
								|| (!useFakeEngHut && !useHutC4))
							{
								continue;
							}

							const CellStruct fc = pFoot->GetMapCoords();
							const int dist = ManhattanDist(fc, hutCell);
							const bool isFlyer = IsFlyerFootV2(pFoot);
							const bool isAmphib = IsAmphibiousLandAndWaterV2(pType);

							if (pType->Naval && !isAmphib && !isFlyer)
								continue;

							const int maxDist = useFakeEngHut ? 36 : 28;

							if (dist > maxDist)
								continue;

							if (!isAmphib && !isFlyer && !IsSelfWaterCrosser(pType))
							{
								if (useFakeEngHut && IsSubterraneanFootV2(pFoot))
								{
									const int uSub = MapClass::Instance.GetMovementZoneType(fc, MovementZone::Subterrannean, false);

									if (uSub > 1 && hutSubZone > 1 && uSub != hutSubZone)
										continue;
								}
								else
								{
									const int uZone = MapClass::Instance.GetMovementZoneType(fc, MovementZone::Normal, pFoot->OnBridge);

									if (uZone > 1 && hutZone > 1 && uZone != hutZone && !BuildingMatchesFootGroundV2(pHouse, pFoot, pHut, uZone))
										continue;
								}
							}

							if (dist < bestHutDist || (dist == bestHutDist && pFoot->UniqueID < bestHutUid))
							{
								pBestHutDemo = pFoot;
								bestHutDetachTaskId = detachTaskId;
								bestHutDist = dist;
								bestHutUid = pFoot->UniqueID;
								bestUseFakeEng = useFakeEngHut;
								bestUseHutC4 = useHutC4;
							}
						}

						if (pBestHutDemo != nullptr)
						{
							if (bestHutDetachTaskId != V2TaskNone)
								DetachUnitFromTask(pHouse, pBestHutDemo->UniqueID, bestHutDetachTaskId);

							if (bestUseFakeEng)
							{
								if (pBestHutDemo->MegaMission == Mission::AttackMove)
									pBestHutDemo->ClearMegaMissionData();

								V2SyncArchiveTarget(pBestHutDemo, hutCell);
								NeuralAIv1Muscles::OrderFootAttack(pBestHutDemo, pHut);
								NeuralAIv1Muscles::NoteBridgeDemolitionOrderedV2(pHouse, demoSpan);
								hutDemolisherDispatched = true;
							}
							else if (bestUseHutC4)
							{
								pBestHutDemo->ClearMegaMissionData();
								pBestHutDemo->SetTarget(pHut);
								pBestHutDemo->SetDestination(pHut, true);
								pBestHutDemo->QueueMission(Mission::Sabotage, true);
								V2SyncArchiveTarget(pBestHutDemo, hutCell);
								NeuralAIv1Muscles::NoteBridgeDemolitionOrderedV2(pHouse, demoSpan);
								hutDemolisherDispatched = true;
							}
						}
					}
				}

				if (!hutDemolisherDispatched && deckCell != CellStruct::Empty)
				{
					if (CellClass* const pDeckCell = MapClass::Instance.TryGetCellAt(deckCell))
					{
						int alreadyTargetingDeck = 0;
						int airTargetingDeck = 0;

						for (auto const pOwn : FootClass::Array)
						{
							if (!pOwn || pOwn->Owner != pHouse || !pOwn->IsAlive || pOwn->InLimbo)
								continue;

							if (pOwn->Target == pDeckCell)
							{
								++alreadyTargetingDeck;

								if (pOwn->WhatAmI() == AbstractType::Aircraft)
									++airTargetingDeck;
							}
						}

						const int wanted = isSeaLane ? 6 : 4;

						if (isAmbushOrMoat && alreadyTargetingDeck < wanted && airTargetingDeck < 2
							&& CountKnownEnemyAANearCellV2(pHouse, deckCell, 12) <= 2)
						{
							struct BridgeAirCand
							{
								AircraftClass* Air { nullptr };
								uint16_t DetachTaskId { V2TaskNone };
								int Dist { INT32_MAX };
								DWORD Uid { 0u };
							};

							std::vector<BridgeAirCand> airCands;

							for (auto const pAir : AircraftClass::Array)
							{
								if (!pAir || pAir->Owner != pHouse || !pAir->IsAlive || pAir->InLimbo
									|| pAir->Health <= 0 || pAir->Deactivated || pAir->IsUnderEMP()
									|| pAir->Target != nullptr || !IsAircraftReadyForSortie(pAir)
									|| HealthBelowPercent(pAir, 45))
								{
									continue;
								}

								if (pAir->CurrentMission == Mission::Attack
									|| pAir->CurrentMission == Mission::Move
									|| pAir->CurrentMission == Mission::Unload)
								{
									continue;
								}

								auto const pAirType = pAir->Type;

								if (!pAirType || pAirType->Insignificant || IsFlyingTransportOrCarryallTypeV2(pAirType))
									continue;

								if (pAirType->Passengers > 0 && !pAirType->OpenTopped && !pAirType->Gunner
									&& !NeuralAIv1Muscles::HasNoManualTransportTags(pAirType))
								{
									continue;
								}

								uint16_t detachTaskId = V2TaskNone;
								auto const* const pLease = FindUnitLeaseConst(*pState, pAir->UniqueID);

								if (pLease && pLease->TaskId != V2TaskNone)
								{
									if (pLease->PrimitiveId == static_cast<uint8_t>(V2PrimitiveId::AirStrikeZone)
										|| !IsRoutineDefendOrZoneHoldV2(pLease))
									{
										continue;
									}

									detachTaskId = pLease->TaskId;
								}

								bool u1 = false;
								bool u2 = false;

								if (!NeuralAIv1Muscles::CanUnitDemolishBridgeV2(pAir, nullptr, isLow, u1, u2))
									continue;

								BridgeAirCand cand {};
								cand.Air = pAir;
								cand.DetachTaskId = detachTaskId;
								cand.Dist = ManhattanDist(pAir->GetMapCoords(), deckCell);
								cand.Uid = pAir->UniqueID;
								airCands.push_back(cand);
							}

							std::sort(airCands.begin(), airCands.end(), [](const BridgeAirCand& a, const BridgeAirCand& b)
							{
								const bool aLeased = a.DetachTaskId != V2TaskNone;
								const bool bLeased = b.DetachTaskId != V2TaskNone;

								if (aLeased != bLeased)
									return !aLeased;

								if (a.Dist != b.Dist)
									return a.Dist < b.Dist;

								return a.Uid < b.Uid;
							});

							const int airBudget = std::min(2 - airTargetingDeck, wanted - alreadyTargetingDeck);

							for (int i = 0; i < airBudget && static_cast<size_t>(i) < airCands.size(); ++i)
							{
								auto const& cand = airCands[static_cast<size_t>(i)];

								if (cand.DetachTaskId != V2TaskNone)
									DetachUnitFromTask(pHouse, cand.Uid, cand.DetachTaskId);

								NeuralAIv1Muscles::OrderAircraftAttack(cand.Air, pDeckCell);
								NeuralAIv1Muscles::NoteBridgeDemolitionOrderedV2(pHouse, demoSpan);
								++airTargetingDeck;
								++alreadyTargetingDeck;
							}
						}

						if (alreadyTargetingDeck < wanted)
						{
							const int fleetZone = isSeaLane ? NeuralAIv1Muscles::GetBridgeDemolitionFleetZoneV2(pHouse) : -1;
							int deckGroundZone = MapClass::Instance.GetMovementZoneType(
								deckCell, MovementZone::Normal, pDeckCell->ContainsBridge());

							if (deckGroundZone <= 1 && pHut != nullptr)
								deckGroundZone = BuildingGroundZoneV2(pHut);

							if (deckGroundZone <= 1)
							{
								CellStruct resolvedDeck = deckCell;
								deckGroundZone = ResolveGroundZoneNearV2(deckCell, resolvedDeck);
							}

							const int deckSubZone = MapClass::Instance.GetMovementZoneType(
								deckCell, MovementZone::Subterrannean, false);

							struct BridgeDemoCand
							{
								FootClass* Foot { nullptr };
								uint16_t DetachTaskId { V2TaskNone };
								int Dist { INT32_MAX };
								DWORD Uid { 0u };
							};

							std::vector<BridgeDemoCand> demoCands;

							for (auto const pFoot : FootClass::Array)
							{
								if (!pFoot || pFoot->Owner != pHouse || !pFoot->IsAlive || pFoot->InLimbo
									|| pFoot->Health <= 0 || pFoot->WhatAmI() == AbstractType::Aircraft
									|| pFoot->Transporter || pFoot->BunkerLinkedItem || pFoot->Deactivated || pFoot->IsUnderEMP()
									|| pFoot->OnBridge || pFoot->Target != nullptr)
								{
									continue;
								}

								if (pFoot->CurrentMission != Mission::Guard && pFoot->CurrentMission != Mission::Area_Guard)
									continue;

								if (IsFootLeavingFactory(pFoot) || IsHarvesterUnit(pFoot) || IsDeployerVehicle(pFoot)
									|| IsLoadedAssaultTransportV2(pHouse, pFoot)
									|| NeuralAIv1Muscles::IsFootInLandTaxi(pHouse, pFoot->UniqueID)
									|| NeuralAIv1Muscles::IsFootInTransportOp(pHouse, pFoot->UniqueID)
									|| NeuralAIv1Muscles::IsFootOnRepairTrip(pHouse, pFoot->UniqueID))
								{
									continue;
								}

								auto const pType = pFoot->GetTechnoType();

								if (!pType || pFoot->SlaveOwner != nullptr || pType->Slaved || pType->Insignificant)
									continue;

								const V2RoleId role = GetCachedRoleId(pType);

								if (role == V2RoleId::TransportCarryall || role == V2RoleId::HarvesterMCV)
									continue;

								if (IsNonCombatTransportForSweepV2(pFoot, pType))
								{
									continue;
								}

								if (pFoot->WhatAmI() == AbstractType::Infantry)
								{
									auto const pInf = static_cast<const InfantryClass*>(pFoot);

									if (!pInf->Type || pInf->Type->Engineer
										|| (pInf->Type->Infiltrate && pInf->Type->Agent)
										|| pInf->Type->VehicleThief || pInf->Type->Doggie)
									{
										continue;
									}
								}

								uint16_t detachTaskId = V2TaskNone;
								auto const* const pLease = FindUnitLeaseConst(*pState, pFoot->UniqueID);

								if (pLease && pLease->TaskId != V2TaskNone)
								{
									if (!IsRoutineDefendOrZoneHoldV2(pLease))
										continue;

									detachTaskId = pLease->TaskId;
								}

								bool u1 = false;
								bool u2 = false;

								if (!NeuralAIv1Muscles::CanUnitDemolishBridgeV2(pFoot, nullptr, isLow, u1, u2)
									|| u1 || u2)
								{
									continue;
								}

								const CellStruct fc = pFoot->GetMapCoords();
								const int dist = ManhattanDist(fc, deckCell);
								const bool isFlyer = IsFlyerFootV2(pFoot);
								const bool isAmphib = IsAmphibiousLandAndWaterV2(pType);
								const bool isPureNaval = pType->Naval && !isAmphib && !isFlyer;

								if (isSeaLane)
								{
									if (isPureNaval)
									{
										const int shipWaterZone = MapClass::Instance.GetMovementZoneType(fc, MovementZone::Water, false);

										if (fleetZone <= 1 || shipWaterZone != fleetZone)
											continue;
									}
									else
									{
										if (dist > 24)
											continue;

										if (!isFlyer && !isAmphib && !IsSelfWaterCrosser(pType))
										{
											if (IsSubterraneanFootV2(pFoot))
											{
												const int uSub = MapClass::Instance.GetMovementZoneType(fc, MovementZone::Subterrannean, false);

												if (uSub > 1 && deckSubZone > 1 && uSub != deckSubZone)
													continue;
											}
											else
											{
												const int uZone = MapClass::Instance.GetMovementZoneType(fc, MovementZone::Normal, pFoot->OnBridge);

												if (uZone > 1 && deckGroundZone > 1 && uZone != deckGroundZone)
													continue;
											}
										}
									}
								}
								else
								{
									if (dist > 24)
										continue;

									if (isPureNaval)
									{
										int maxRangeLeptons = 0;

										for (int w = 0; w < 2; ++w)
										{
											auto const pWS = pFoot->GetWeapon(w);
											const WeaponTypeClass* const pW = pWS ? pWS->WeaponType : nullptr;

											if (GetEffectiveWeaponDamageV2(pW) > 0 && !pW->NeverUse && !pW->Camera
												&& (!pW->Projectile || pW->Projectile->AG)
												&& pW->Range > maxRangeLeptons)
											{
												maxRangeLeptons = pW->Range;
											}
										}

										if (maxRangeLeptons <= 0 || NeuralAIv1Muscles::IsOutOfNavalReach(pFoot, deckCell, maxRangeLeptons))
											continue;
									}
									else if (!isFlyer && !isAmphib && !IsSelfWaterCrosser(pType))
									{
										if (IsSubterraneanFootV2(pFoot))
										{
											const int uSub = MapClass::Instance.GetMovementZoneType(fc, MovementZone::Subterrannean, false);

											if (uSub > 1 && deckSubZone > 1 && uSub != deckSubZone)
												continue;
										}
										else
										{
											const int uZone = MapClass::Instance.GetMovementZoneType(fc, MovementZone::Normal, pFoot->OnBridge);

											if (uZone > 1 && deckGroundZone > 1 && uZone != deckGroundZone)
												continue;
										}
									}
								}

								BridgeDemoCand cand {};
								cand.Foot = pFoot;
								cand.DetachTaskId = detachTaskId;
								cand.Dist = dist;
								cand.Uid = pFoot->UniqueID;
								demoCands.push_back(cand);
							}

							std::sort(demoCands.begin(), demoCands.end(), [](const BridgeDemoCand& a, const BridgeDemoCand& b)
							{
								const bool aLeased = a.DetachTaskId != V2TaskNone;
								const bool bLeased = b.DetachTaskId != V2TaskNone;

								if (aLeased != bLeased)
									return !aLeased;

								if (a.Dist != b.Dist)
									return a.Dist < b.Dist;

								return a.Uid < b.Uid;
							});

							const int demoBudget = wanted - alreadyTargetingDeck;

							for (int i = 0; i < demoBudget && static_cast<size_t>(i) < demoCands.size(); ++i)
							{
								auto const& cand = demoCands[static_cast<size_t>(i)];

								if (cand.DetachTaskId != V2TaskNone)
									DetachUnitFromTask(pHouse, cand.Uid, cand.DetachTaskId);

								if (cand.Foot->MegaMission == Mission::AttackMove)
									cand.Foot->ClearMegaMissionData();

								V2SyncArchiveTarget(cand.Foot, deckCell);
								NeuralAIv1Muscles::OrderFootAttack(cand.Foot, pDeckCell);
								NeuralAIv1Muscles::NoteBridgeDemolitionOrderedV2(pHouse, demoSpan);
								++alreadyTargetingDeck;
							}
						}
					}
				}
			}
		}

		// Active Subterranean transport backline tunnel raids (100% fog-fair, deterministic):
		// loads eligible subterranean APCs with C4 commandos, Engineers, or anti-structure strike teams
		// and tunnels them under enemy frontlines to unload beside undefended rear structures.
		if (now >= 1800 && (now < pState->LastSubRaidFrame || now - pState->LastSubRaidFrame >= 90)
			&& !IsUrgentOwnThreatNodeV2(graph, 0u))
		{
			pState->LastSubRaidFrame = now;
			struct SubTransEntry
			{
				UnitClass* Unit { nullptr };
				uint16_t DetachTaskId { V2TaskNone };
				DWORD Uid { 0u };
			};

			std::vector<SubTransEntry> subTransports;

			for (auto const pUnit : UnitClass::Array)
			{
				if (!pUnit || pUnit->Owner != pHouse || !pUnit->IsAlive || pUnit->InLimbo
					|| pUnit->Health <= 0 || pUnit->Transporter || pUnit->BunkerLinkedItem
					|| pUnit->Deactivated || pUnit->IsUnderEMP()
					|| HealthBelowPercent(pUnit, 40))
				{
					continue;
				}

				auto const pType = pUnit->Type;

				if (!pType || pType->MovementZone != MovementZone::Subterrannean
					|| pType->Passengers < 2 || pType->OpenTopped || pType->Gunner || pType->Naval
					|| pType->Insignificant || pUnit->SlaveOwner != nullptr || pType->Slaved
					|| IsDeployerVehicle(pUnit) || IsHarvesterUnit(pUnit)
					|| NeuralAIv1Muscles::HasNoManualTransportTags(pType)
					|| NeuralAIv1Muscles::IsFootInTransportOp(pHouse, pUnit->UniqueID)
					|| NeuralAIv1Muscles::IsFootInLandTaxi(pHouse, pUnit->UniqueID)
					|| NeuralAIv1Muscles::IsFootOnRepairTrip(pHouse, pUnit->UniqueID)
					|| IsFootLeavingFactory(pUnit))
				{
					continue;
				}

				uint16_t transDetachTaskId = V2TaskNone;
				auto const* const pLease = FindUnitLeaseConst(*pState, pUnit->UniqueID);

				if (pLease && pLease->TaskId != V2TaskNone)
				{
					if (!IsRoutineDefendOrZoneHoldV2(pLease))
						continue;

					transDetachTaskId = pLease->TaskId;
				}

				SubTransEntry entry {};
				entry.Unit = pUnit;
				entry.DetachTaskId = transDetachTaskId;
				entry.Uid = pUnit->UniqueID;
				subTransports.push_back(entry);
			}

			if (!subTransports.empty())
			{
				std::sort(subTransports.begin(), subTransports.end(), [](const SubTransEntry& a, const SubTransEntry& b)
				{
					return a.Uid < b.Uid;
				});

				std::vector<CellStruct> knownEnemyDefCells;

				for (auto const pDef : BuildingClass::Array)
				{
					if (!pDef || !pDef->IsAlive || pDef->InLimbo || !pDef->Type
						|| pDef->Type->InvisibleInGame
						|| !IsHostileHouse(pHouse, pDef->Owner)
						|| !pDef->Type->IsBaseDefense
						|| !IsEnemyBuildingKnownToV2(pHouse, pDef))
					{
						continue;
					}

					knownEnemyDefCells.push_back(pDef->GetMapCoords());
				}

				struct RearBldCand
				{
					BuildingClass* Bld { nullptr };
					CellStruct Cell { CellStruct::Empty };
					int32_t Score { INT32_MIN };
					DWORD Uid { 0u };
				};

				std::vector<RearBldCand> rearBlds;

				for (auto const pBld : BuildingClass::Array)
				{
					if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || !pBld->Owner)
						continue;

					if (!IsHostileHouse(pHouse, pBld->Owner)
						|| NeuralAIv1Muscles::IsTacitTrucePartnerForV2(pHouse, pBld->Owner)
						|| !IsEnemyBuildingKnownToV2(pHouse, pBld))
					{
						continue;
					}

					auto const pBldType = pBld->Type;

					if (pBldType->Wall || pBldType->FirestormWall || pBldType->Gate
						|| pBldType->LaserFence || pBldType->LaserFencePost || pBldType->InvisibleInGame
						|| (pBldType->Insignificant && !pBldType->Capturable)
						|| (pBldType->Immune && !pBldType->Capturable))
					{
						continue;
					}

					const CellStruct bc = pBld->GetMapCoords();
					int nearEnemyDefs = 0;

					for (const CellStruct& dc : knownEnemyDefCells)
					{
						if (ManhattanDist(dc, bc) <= 10)
							++nearEnemyDefs;
					}

					const int nearEnemyCombat = CountKnownEnemyCombatNearCellV2(pHouse, bc, 10);
					const int distHome = (homeAnchor != CellStruct::Empty) ? ManhattanDist(homeAnchor, bc) : 0;
					const int32_t score = (pBldType->Immune && pBldType->Capturable ? 9000 : 0)
						+ (pBldType->ConstructionYard ? 6000 : 0)
						+ (pBldType->HasSuperWeapon() ? 5500 : 0)
						+ ((pBldType->Refinery || pBldType->ResourceDestination) ? 4000 : 0)
						+ (pBldType->Factory != AbstractType::None ? 3500 : 0)
						+ (pBldType->TechLevel >= 6 ? 3000 : 0)
						+ std::min<int32_t>(2500, distHome * 18)
						- nearEnemyDefs * 2500
						- nearEnemyCombat * 1500;

					RearBldCand cand {};
					cand.Bld = pBld;
					cand.Cell = bc;
					cand.Score = score;
					cand.Uid = pBld->UniqueID;
					rearBlds.push_back(cand);
				}

				if (!rearBlds.empty())
				{
					std::sort(rearBlds.begin(), rearBlds.end(), [](const RearBldCand& a, const RearBldCand& b)
					{
						if (a.Score != b.Score)
							return a.Score > b.Score;

						return a.Uid < b.Uid;
					});

					auto findSubDropCellNear = [](const UnitTypeClass* pTransType, CellStruct anchor, int transSubZone) noexcept -> CellStruct
					{
						if (!pTransType || anchor == CellStruct::Empty || transSubZone <= 1)
							return CellStruct::Empty;

						CellStruct bestCell = CellStruct::Empty;
						int bestDist = INT32_MAX;

						for (int r = 2; r <= 6; ++r)
						{
							for (int dy = -r; dy <= r; ++dy)
							{
								for (int dx = -r; dx <= r; ++dx)
								{
									if (std::abs(dx) != r && std::abs(dy) != r)
										continue;

									const CellStruct cand {
										static_cast<short>(anchor.X + dx),
										static_cast<short>(anchor.Y + dy)
									};

									if (!MapClass::Instance.IsWithinUsableArea(cand, true))
										continue;

									auto const pCell = MapClass::Instance.TryGetCellAt(cand);

									if (!pCell || pCell->LandType == LandType::Water || pCell->LandType == LandType::Rock
										|| pCell->SlopeIndex != 0 || pCell->GetBuilding() || pCell->ContainsBridge())
									{
										continue;
									}

									if (!pCell->IsClearToMove(SpeedType::Track, true, true, -1, MovementZone::Normal, -1, false)
										|| !pCell->IsClearToMove(pTransType->SpeedType, true, true, -1, MovementZone::Subterrannean, -1, false))
									{
										continue;
									}

									if (MapClass::Instance.GetMovementZoneType(cand, MovementZone::Subterrannean, false) != transSubZone)
										continue;

									const int dist = ManhattanDist(cand, anchor);

									if (dist < bestDist)
									{
										bestDist = dist;
										bestCell = cand;
									}
								}
							}

							if (bestCell != CellStruct::Empty)
								return bestCell;
						}

						return CellStruct::Empty;
					};

					std::vector<DWORD> claimedInfUids;

					for (auto const& subEntry : subTransports)
					{
						UnitClass* const pTrans = subEntry.Unit;
						const UnitTypeClass* const pTransType = pTrans->Type;
						const CellStruct transCell = pTrans->GetMapCoords();
						const int transSubZone = MapClass::Instance.GetMovementZoneType(
							transCell, MovementZone::Subterrannean, false);

						if (transSubZone <= 1)
							continue;

						BuildingClass* pBestRearBld = nullptr;
						CellStruct dropCell = CellStruct::Empty;

						for (auto const& cand : rearBlds)
						{
							const CellStruct foundDrop = findSubDropCellNear(pTransType, cand.Cell, transSubZone);

							if (foundDrop != CellStruct::Empty)
							{
								pBestRearBld = cand.Bld;
								dropCell = foundDrop;
								break;
							}
						}

						if (!pBestRearBld || dropCell == CellStruct::Empty)
							continue;

						int boardingTotal = 0;
						int boardingNearby = 0;

						for (auto const pInf : InfantryClass::Array)
						{
							if (!pInf || pInf->Owner != pHouse || !pInf->IsAlive || pInf->InLimbo)
								continue;

							const bool headingToTrans = pInf->Destination == pTrans
								|| pInf->ArchiveTarget == pTrans
								|| pInf->ContainsLink(pTrans)
								|| ((pInf->CurrentMission == Mission::Enter || pInf->QueuedMission == Mission::Enter)
									&& pInf->Target == pTrans);

							if (headingToTrans)
							{
								++boardingTotal;

								if (ManhattanDist(pInf->GetMapCoords(), transCell) <= 16)
									++boardingNearby;
							}
						}

						if (pTrans->Passengers.NumPassengers > 0)
						{
							const int distToDrop = ManhattanDist(transCell, dropCell);
							auto const pCurCell = MapClass::Instance.TryGetCellAt(transCell);
							const bool curLandOk = pCurCell && pCurCell->LandType != LandType::Water
								&& pCurCell->LandType != LandType::Rock && pCurCell->SlopeIndex == 0
								&& !pCurCell->GetBuilding() && !pCurCell->ContainsBridge();

							if (distToDrop <= 5 && curLandOk && pTrans->GetHeight() >= -16)
							{
								if (!pTrans->OnBridge && pTransType->SpeedType == SpeedType::Hover
									&& NeuralAIv1Muscles::PutAshoreNowForV2(pTrans, -1) > 0)
								{
									if (subEntry.DetachTaskId != V2TaskNone)
										DetachUnitFromTask(pHouse, pTrans->UniqueID, subEntry.DetachTaskId);

									pTrans->ClearMegaMissionData();
									pTrans->QueueMission(Mission::Guard, false);
								}
								else if (pTrans->CurrentMission != Mission::Unload)
								{
									if (subEntry.DetachTaskId != V2TaskNone)
										DetachUnitFromTask(pHouse, pTrans->UniqueID, subEntry.DetachTaskId);

									pTrans->ClearMegaMissionData();
									pTrans->QueueMission(Mission::Unload, true);
								}
							}
							else
							{
								const int maxRaidPass = std::min(5, static_cast<int>(pTransType->Passengers));

								if (pTrans->Passengers.NumPassengers < maxRaidPass
									&& boardingNearby > 0 && distToDrop > 10)
								{
									continue;
								}

								const bool isIdle = pTrans->CurrentMission == Mission::Guard
									|| pTrans->CurrentMission == Mission::Area_Guard;
								const bool destNearDrop = pTrans->Destination != nullptr
									&& ManhattanDist(CellClass::Coord2Cell(pTrans->Destination->GetCoords()), dropCell) <= 5;

								if (isIdle || !destNearDrop)
								{
									if (CellClass* const pDropCell = MapClass::Instance.TryGetCellAt(dropCell))
									{
										if (subEntry.DetachTaskId != V2TaskNone)
											DetachUnitFromTask(pHouse, pTrans->UniqueID, subEntry.DetachTaskId);

										pTrans->ClearMegaMissionData();
										pTrans->SetDestination(pDropCell, true);
										pTrans->QueueMission(Mission::Move, true);
										V2SyncArchiveTarget(pTrans, dropCell);
									}
								}
							}

							continue;
						}

						if ((pTrans->CurrentMission != Mission::Guard && pTrans->CurrentMission != Mission::Area_Guard)
							|| pTrans->GetHeight() < -16 || pTrans->OnBridge)
						{
							continue;
						}

						if (boardingTotal >= 1)
							continue;

						// Return an empty transport that already unloaded in the enemy backline back home to reload.
						if (ManhattanDist(transCell, dropCell) <= 14
							&& homeAnchor != CellStruct::Empty
							&& ManhattanDist(transCell, homeAnchor) > 18)
						{
							CellStruct returnCell = findSubDropCellNear(pTransType, homeAnchor, transSubZone);

							if (returnCell == CellStruct::Empty)
								returnCell = homeAnchor;

							if (CellClass* const pReturnCell = MapClass::Instance.TryGetCellAt(returnCell))
							{
								if (subEntry.DetachTaskId != V2TaskNone)
									DetachUnitFromTask(pHouse, pTrans->UniqueID, subEntry.DetachTaskId);

								pTrans->ClearMegaMissionData();
								pTrans->SetDestination(pReturnCell, true);
								pTrans->QueueMission(Mission::Move, true);
								V2SyncArchiveTarget(pTrans, returnCell);
							}

							continue;
						}

						const int transGroundZone = MapClass::Instance.GetMovementZoneType(
							transCell, MovementZone::Normal, pTrans->OnBridge);
						const int transSizeLimit = static_cast<int>(pTransType->SizeLimit);
						const bool targetCapturable = pBestRearBld->Type->Capturable;

						struct SubRaidInfCand
						{
							InfantryClass* Inf { nullptr };
							uint16_t DetachTaskId { V2TaskNone };
							int Tier { 3 };
							int Cost { 0 };
							int Dist { INT32_MAX };
							int PassSize { 1 };
							DWORD Uid { 0u };
						};

						std::vector<SubRaidInfCand> infCands;

						for (auto const pInf : InfantryClass::Array)
						{
							if (!pInf || pInf->Owner != pHouse || !pInf->IsAlive || pInf->InLimbo
								|| pInf->Health <= 0 || pInf->Transporter
								|| pInf->Deactivated || pInf->IsUnderEMP() || pInf->Target != nullptr)
							{
								continue;
							}

							if (pInf->CurrentMission != Mission::Guard && pInf->CurrentMission != Mission::Area_Guard)
								continue;

							auto const pInfType = pInf->Type;

							if (!pInfType || pInfType->Insignificant || pInf->SlaveOwner != nullptr || pInfType->Slaved)
								continue;

							if ((!pInfType->Engineer && pInfType->Infiltrate) || pInfType->Doggie || pInfType->VehicleThief)
								continue;

							if (IsFootLeavingFactory(pInf) || IsEngineerEnteringOrCapturingV2(pInf)
								|| NeuralAIv1Muscles::IsFootInTransportOp(pHouse, pInf->UniqueID)
								|| NeuralAIv1Muscles::IsFootInLandTaxi(pHouse, pInf->UniqueID)
								|| NeuralAIv1Muscles::IsFootOnRepairTrip(pHouse, pInf->UniqueID))
							{
								continue;
							}

							if (std::find(claimedInfUids.begin(), claimedInfUids.end(), pInf->UniqueID) != claimedInfUids.end())
								continue;

							const int passSize = std::max(1, static_cast<int>(pInfType->TechnoTypeClass::Size));

							if (passSize > transSizeLimit)
								continue;

							const CellStruct ic = pInf->GetMapCoords();
							const int dist = ManhattanDist(transCell, ic);

							if (dist > 36 || ManhattanDist(ic, dropCell) <= 14)
								continue;

							const int infZone = MapClass::Instance.GetMovementZoneType(ic, MovementZone::Normal, pInf->OnBridge);

							if (transGroundZone > 1 && infZone > 1 && infZone != transGroundZone)
								continue;

							uint16_t infDetachTaskId = V2TaskNone;
							auto const* const pInfLease = FindUnitLeaseConst(*pState, pInf->UniqueID);

							if (pInfLease && pInfLease->TaskId != V2TaskNone)
							{
								if (!IsRoutineDefendOrZoneHoldV2(pInfLease))
									continue;

								infDetachTaskId = pInfLease->TaskId;
							}

							const bool isC4 = pInfType->C4 || pInf->HasAbility(Ability::C4);
							const bool isEng = pInfType->Engineer;
							int raidTier = -1;

							if (isC4 && !isEng)
							{
								raidTier = 0;
							}
							else if (isEng)
							{
								if (!targetCapturable)
									continue;

								raidTier = 1;
							}
							else
							{
								int bldRangeLeptons = 0;

								if (CanFootDamageBuildingV2(pInf, pBestRearBld, bldRangeLeptons))
								{
									raidTier = 2;
								}
								else
								{
									bool hasGroundWeapon = false;

									for (int w = 0; w < 2; ++w)
									{
										auto const pWS = pInf->GetWeapon(w);
										const WeaponTypeClass* const pW = pWS ? pWS->WeaponType : nullptr;

										if (GetEffectiveWeaponDamageV2(pW) > 0 && !pW->NeverUse && !pW->Camera
											&& (!pW->Projectile || pW->Projectile->AG))
										{
											hasGroundWeapon = true;
											break;
										}
									}

									if (!hasGroundWeapon)
										continue;

									raidTier = 3;
								}
							}

							SubRaidInfCand cand {};
							cand.Inf = pInf;
							cand.DetachTaskId = infDetachTaskId;
							cand.Tier = raidTier;
							cand.Cost = pInfType->Cost;
							cand.Dist = dist;
							cand.PassSize = passSize;
							cand.Uid = pInf->UniqueID;
							infCands.push_back(cand);
						}

						if (infCands.empty())
							continue;

						std::sort(infCands.begin(), infCands.end(), [](const SubRaidInfCand& a, const SubRaidInfCand& b)
						{
							if (a.Tier != b.Tier)
								return a.Tier < b.Tier;

							if (a.Tier >= 2 && a.Cost != b.Cost)
								return a.Cost > b.Cost;

							if (a.Tier < 2 && a.Dist != b.Dist)
								return a.Dist < b.Dist;

							return a.Uid < b.Uid;
						});

						auto const pTransExt = TechnoTypeExt::TryFetch(const_cast<UnitTypeClass*>(pTransType));
						const bool bySize = !pTransExt || pTransExt->Passengers_BySize.Get();
						const int maxCap = static_cast<int>(pTransType->Passengers);
						const int maxCount = std::min(5, maxCap);
						int usedCap = 0;
						int selectedEngineers = 0;
						int vipCount = 0;
						int combatCount = 0;
						std::vector<SubRaidInfCand> selected;

						for (auto const& cand : infCands)
						{
							if (static_cast<int>(selected.size()) >= maxCount)
								break;

							if (cand.Tier == 1 && selectedEngineers >= 2)
								continue;

							const int seatCost = bySize ? cand.PassSize : 1;

							if (usedCap + seatCost > maxCap)
								continue;

							usedCap += seatCost;

							if (cand.Tier == 1)
								++selectedEngineers;

							if (cand.Tier <= 1)
								++vipCount;
							else
								++combatCount;

							selected.push_back(cand);
						}

						if (vipCount >= 1 || combatCount >= 2)
						{
							if (subEntry.DetachTaskId != V2TaskNone)
								DetachUnitFromTask(pHouse, pTrans->UniqueID, subEntry.DetachTaskId);

							for (auto const& cand : selected)
							{
								if (cand.DetachTaskId != V2TaskNone)
									DetachUnitFromTask(pHouse, cand.Uid, cand.DetachTaskId);

								if (NeuralAIv1Muscles::OrderFootToEnter(cand.Inf, pTrans))
									claimedInfUids.push_back(cand.Uid);
							}
						}
					}
				}
			}
		}

		// Fog-fair deterministic Crate Hunting Sweep ("Oxygen Mode" under extreme ore scarcity):
		// scans MapClass::Instance.Crates for visible crates and dispatches the best reachable idle
		// (or under extreme ore scarcity, map-wide Scout/ZoneHold) unit per crate without interrupting combat.
		{
			int32_t crateOreVal = 0;
			int32_t crateTrees = 0;
			int32_t crateOreBlocks = 0;
			QueryFogFairOreScarcityV2(pHouse, crateOreVal, crateTrees, crateOreBlocks);
			const bool oreDepletedNoTrees = crateOreVal <= 600
				&& crateTrees == 0
				&& (graph.Intel.ExploredPctQ10 >= 150
					|| Unsorted::CurrentFrame >= 2700
					|| crateOreBlocks > 0);
			const bool lowCashEmergency = pHouse->Available_Money() < 500
				&& crateOreVal <= 600 && crateTrees == 0;
			const bool oxygenCrateMode = oreDepletedNoTrees || lowCashEmergency;
			const int crateCadence = oxygenCrateMode ? 30 : 45;

			if (now < pState->LastCrateSweepFrame || now - pState->LastCrateSweepFrame >= crateCadence)
			{
				pState->LastCrateSweepFrame = now;
				std::vector<CellStruct> visibleCrates;
				const bool fogMatch = IsFogOfWarMatchV2();

				for (auto const& crate : MapClass::Instance.Crates)
				{
					const CellStruct cc = crate.Location;

					if (cc == CellStruct::Empty || !MapClass::Instance.CoordinatesLegal(cc))
						continue;

					auto const pCell = MapClass::Instance.TryGetCellAt(cc);

					if (!pCell || pCell->OverlayTypeIndex < 0
						|| pCell->OverlayTypeIndex >= OverlayTypeClass::Array.Count)
					{
						continue;
					}

					auto const pOvl = OverlayTypeClass::Array.GetItem(pCell->OverlayTypeIndex);

					if (!pOvl || !pOvl->Crate)
						continue;

					if (!(IsCellInSightOfV2(pHouse, cc) || (!fogMatch && IsCellExploredByV2(pHouse, cc))))
						continue;

					if (std::find(visibleCrates.begin(), visibleCrates.end(), cc) == visibleCrates.end())
						visibleCrates.push_back(cc);
				}

				if (!visibleCrates.empty())
				{
					std::sort(visibleCrates.begin(), visibleCrates.end(), [](const CellStruct& a, const CellStruct& b)
					{
						if (a.Y != b.Y)
							return a.Y < b.Y;

						return a.X < b.X;
					});

					std::vector<DWORD> usedHunterUids;
					const int maxRadius = INT32_MAX;

					for (auto const cc : visibleCrates)
					{
						auto const pCrateCell = MapClass::Instance.TryGetCellAt(cc);

						if (!pCrateCell)
							continue;

						// Skip if one of our units is already moving straight to this crate.
						bool alreadyClaimed = false;

						for (auto const pOwn : FootClass::Array)
						{
							if (!pOwn || pOwn->Owner != pHouse || !pOwn->IsAlive || pOwn->InLimbo
								|| pOwn->WhatAmI() == AbstractType::Aircraft)
							{
								continue;
							}

							if (pOwn->Destination != nullptr
								&& ManhattanDist(CellClass::Coord2Cell(pOwn->Destination->GetCoords()), cc) <= 1)
							{
								alreadyClaimed = true;
								usedHunterUids.push_back(pOwn->UniqueID);
								break;
							}
						}

						if (alreadyClaimed)
							continue;

						// Fog-fair safety check: skip crates guarded by heavy known enemy defenses/forces.
						int crateDanger = 0;

						for (auto const pDef : BuildingClass::Array)
						{
							if (!pDef || !pDef->IsAlive || pDef->InLimbo || !pDef->Type || !pDef->Owner
								|| !pDef->Type->IsBaseDefense || !IsHostileHouse(pHouse, pDef->Owner)
								|| !IsEnemyBuildingKnownToV2(pHouse, pDef))
							{
								continue;
							}

							if (ManhattanDist(pDef->GetMapCoords(), cc) <= 8)
								crateDanger += 2;
						}

						if (crateDanger <= 2)
						{
							for (auto const pHostile : FootClass::Array)
							{
								if (!pHostile || !pHostile->IsAlive || pHostile->InLimbo || !pHostile->Owner
									|| !IsHostileHouse(pHouse, pHostile->Owner)
									|| IsHostileTechnoHiddenV2(pHouse, pHostile))
								{
									continue;
								}

								if (ManhattanDist(pHostile->GetMapCoords(), cc) <= 7
									&& IsCellInSightOfV2(pHouse, pHostile->GetMapCoords()))
								{
									++crateDanger;
								}
							}
						}

						const int maxCrateDanger = oxygenCrateMode ? 2 : 1;

						if (crateDanger > maxCrateDanger)
							continue;

						const bool crateOnWater = (pCrateCell->LandType == LandType::Water);
						const int crateNormalZone = crateOnWater
							? -1
							: MapClass::Instance.GetMovementZoneType(cc, MovementZone::Normal, false);
						const int crateWaterZone = crateOnWater
							? MapClass::Instance.GetMovementZoneType(cc, MovementZone::Water, false)
							: -1;

						FootClass* pBestHunter = nullptr;
						uint16_t bestDetachTaskId = V2TaskNone;
						int bestScore = INT32_MAX;
						DWORD bestUid = UINT32_MAX;

						for (auto const pFoot : FootClass::Array)
						{
							if (!pFoot || pFoot->Owner != pHouse || !pFoot->IsAlive || pFoot->InLimbo
								|| pFoot->Health <= 0 || pFoot->Transporter || pFoot->BunkerLinkedItem
								|| pFoot->Deactivated || pFoot->IsUnderEMP()
								|| pFoot->WhatAmI() == AbstractType::Aircraft)
							{
								continue;
							}

							if (pFoot->Target != nullptr
								|| pFoot->CurrentMission == Mission::Attack
								|| pFoot->CurrentMission == Mission::Enter
								|| pFoot->CurrentMission == Mission::Capture
								|| pFoot->CurrentMission == Mission::Sabotage
								|| pFoot->CurrentMission == Mission::Unload)
							{
								continue;
							}

							if (pFoot->WhatAmI() == AbstractType::Infantry
								&& NeuralAIv1Muscles::IsInfantryInActiveUrbanGarrisonForV2(pHouse, static_cast<const InfantryClass*>(pFoot)))
							{
								continue;
							}

							auto const pType = pFoot->GetTechnoType();

							if (!pType || pType->Insignificant || pFoot->SlaveOwner != nullptr || pType->Slaved)
								continue;

							if (IsHarvesterUnit(pFoot) || IsDeployerVehicle(pFoot)
								|| IsLoadedAssaultTransportV2(pHouse, pFoot)
								|| IsFootLeavingFactory(pFoot)
								|| NeuralAIv1Muscles::IsFootInTransportOp(pHouse, pFoot->UniqueID)
								|| NeuralAIv1Muscles::IsFootInLandTaxi(pHouse, pFoot->UniqueID)
								|| NeuralAIv1Muscles::IsFootOnRepairTrip(pHouse, pFoot->UniqueID))
							{
								continue;
							}

							if (auto const pInf = abstract_cast<const InfantryClass*>(pFoot))
							{
								if (pInf->Type && (pInf->Type->Engineer || (pInf->Type->Infiltrate && pInf->Type->Agent)))
									continue;
							}

							if (std::find(usedHunterUids.begin(), usedHunterUids.end(), pFoot->UniqueID) != usedHunterUids.end())
								continue;

							const bool isIdleMission = pFoot->CurrentMission == Mission::Guard
								|| pFoot->CurrentMission == Mission::Area_Guard
								|| pFoot->CurrentMission == Mission::Sleep
								|| pFoot->CurrentMission == Mission::None;
							uint16_t detachTaskId = V2TaskNone;
							auto const* const pLease = FindUnitLeaseConst(*pState, pFoot->UniqueID);

							if (pLease && pLease->TaskId != V2TaskNone)
							{
								const auto* const pTask = FindActiveTask(*pState, pLease->TaskId);
								const bool canBorrowInOxygen = oxygenCrateMode
									&& pTask != nullptr
									&& (pTask->Primitive == V2PrimitiveId::ScoutZone
										|| pTask->Primitive == V2PrimitiveId::DefendOrInterceptZone
										|| pLease->Mode == V2LeaseMode::ZoneHold);

								if (!canBorrowInOxygen && !IsRoutineDefendOrZoneHoldV2(pLease))
									continue;

								if (!isIdleMission && !(oxygenCrateMode && pTask && pTask->Primitive == V2PrimitiveId::ScoutZone))
									continue;

								detachTaskId = pLease->TaskId;
							}
							else if (!isIdleMission)
							{
								continue;
							}

							const CellStruct fc = pFoot->GetMapCoords();
							const int dist = ManhattanDist(fc, cc);

							if (dist > maxRadius)
								continue;

							const bool isNavalOnly = (pType->Naval || pType->SpeedType == SpeedType::Float)
								&& !IsAmphibiousLandAndWaterV2(pType) && !IsFlyerFootV2(pFoot);
							const bool canCrossBoth = IsAmphibiousLandAndWaterV2(pType) || IsFlyerFootV2(pFoot);
							const bool isTeleporter = IsTrueTeleporterTypeV2(pType);

							if (isNavalOnly && !crateOnWater)
								continue;

							if (!canCrossBoth && !isNavalOnly && crateOnWater)
								continue;

							if (!pCrateCell->IsClearToMove(pType->SpeedType, false, false, -1, pType->MovementZone, -1, false))
								continue;

							if (isNavalOnly)
							{
								const int fwz = MapClass::Instance.GetMovementZoneType(fc, MovementZone::Water, false);

								if (fwz > 1 && crateWaterZone > 1 && fwz != crateWaterZone)
									continue;
							}
							else if (!canCrossBoth && !isTeleporter)
							{
								const int fnz = MapClass::Instance.GetMovementZoneType(fc, MovementZone::Normal, pFoot->OnBridge);

								if (!IsFootSameGroundCellV2(pHouse, pFoot, cc, fnz, crateNormalZone))
									continue;
							}

							// Prefer teleporters (Chrono Legionnaire, instant island/cliff reach!) and fast
							// scout/raider units over slow heavy siege tanks.
							const int speed = std::max(1, static_cast<int>(pType->Speed));
							const int effScore = isTeleporter
								? std::max(1, (dist * 10) / 18)
								: ((dist * 10) / std::clamp(speed, 3, 12));

							if (effScore < bestScore
								|| (effScore == bestScore && pFoot->UniqueID < bestUid))
							{
								pBestHunter = pFoot;
								bestDetachTaskId = detachTaskId;
								bestScore = effScore;
								bestUid = pFoot->UniqueID;
							}
						}

						if (pBestHunter != nullptr)
						{
							if (bestDetachTaskId != V2TaskNone)
								DetachUnitFromTask(pHouse, pBestHunter->UniqueID, bestDetachTaskId);

							pBestHunter->ClearMegaMissionData();
							pBestHunter->SetTarget(nullptr);
							pBestHunter->SetDestination(pCrateCell, true);
							pBestHunter->QueueMission(Mission::Move, true);
							V2SyncArchiveTarget(pBestHunter, cc);
							usedHunterUids.push_back(pBestHunter->UniqueID);
						}
					}
				}
			}
		}

		// Generic INI-driven tactical micro for Cloakable ground raiders (e.g. TSSTNK, AVATAR5..8,
		// NODCOMMANDO), DeployFire combat vehicles (e.g. CAOS, MOBILEMP/CMOBILEMP), and manual-fire
		// (!CanPassiveAquire) combat units (e.g. TSSTNK, TELE, V3, DRED, CARRIER, MSUB):
		//  1) Cloakable ground units retreat on low HP or detector exposure to re-cloak & self-heal,
		//     approach silently (Move instead of AttackMove) outside known detectors, and prefer
		//     unguarded backline targets / ambush AA intercepts.
		//  2) DeployFire vehicles trigger Mission::Unload when enemy clusters enter blast radius
		//     without gassing friendly armies (AffectsAllies check).
		//  3) Armed !CanPassiveAquire units receive explicit Mission::Attack + AssignTarget against
		//     the highest-value visible enemy unit/aircraft/building within engagement range.
		{
			const CellStruct microHomeCell = (graph.NodeCount > 0u)
				? CellStruct { graph.NodeMeta[0].CellX, graph.NodeMeta[0].CellY }
				: pHouse->BaseCenter;

			for (auto const pFoot : FootClass::Array)
			{
				if (!pFoot || pFoot->Owner != pHouse || !pFoot->IsAlive || pFoot->InLimbo
					|| pFoot->Health <= 0 || pFoot->Transporter || pFoot->BunkerLinkedItem
					|| pFoot->Deactivated || pFoot->IsUnderEMP()
					|| pFoot->WhatAmI() == AbstractType::Aircraft)
				{
					continue;
				}

				auto const pType = pFoot->GetTechnoType();

				if (!pType || pType->Insignificant || pFoot->SlaveOwner != nullptr || pType->Slaved)
					continue;

				if (IsHarvesterUnit(pFoot) || IsDeployerVehicle(pFoot)
					|| IsLoadedAssaultTransportV2(pHouse, pFoot)
					|| IsFootLeavingFactory(pFoot)
					|| NeuralAIv1Muscles::IsFootInTransportOp(pHouse, pFoot->UniqueID)
					|| NeuralAIv1Muscles::IsFootInLandTaxi(pHouse, pFoot->UniqueID)
					|| NeuralAIv1Muscles::IsFootOnRepairTrip(pHouse, pFoot->UniqueID))
				{
					continue;
				}

				if (pFoot->WhatAmI() == AbstractType::Infantry)
				{
					auto const pInf = static_cast<const InfantryClass*>(pFoot);

					if (!pInf->Type || pInf->Type->Engineer
						|| (pInf->Type->Infiltrate && pInf->Type->Agent)
						|| pInf->Type->Thief || pInf->Type->VehicleThief
						|| NeuralAIv1Muscles::IsInfantryInActiveUrbanGarrisonForV2(pHouse, pInf))
					{
						continue;
					}
				}

				// Exclude transports & suicide units from manual-fire acquisition.
				if (IsNonCombatTransportForSweepV2(pFoot, pType))
					continue;

				auto const pW0 = pType->GetWeapon(0, false).WeaponType;
				auto const pW1 = pType->GetWeapon(1, false).WeaponType;

				if ((pW0 && pW0->Suicide) || (pW1 && pW1->Suicide))
					continue;

				const bool isVehicle = pFoot->WhatAmI() == AbstractType::Unit;
				const bool isNaval = pType->Naval;
				const bool isGroundCloakRaider = !isNaval && pType->Cloakable
					&& !IsFlyerFootV2(pFoot)
					&& ((pW0 && (GetEffectiveWeaponDamageV2(pW0) > 0 || pW0->Spawner))
						|| (pW1 && (GetEffectiveWeaponDamageV2(pW1) > 0 || pW1->Spawner)));

				const bool isDeployFireVeh = isVehicle && !isNaval && !IsFlyerFootV2(pFoot)
					&& pType->DeployFire
					&& (pType->Ammo <= 0 || pFoot->Ammo > 0);
				const bool isManualFireCombat = !pType->CanPassiveAquire
					&& !isDeployFireVeh
					&& ((pW0 && (GetEffectiveWeaponDamageV2(pW0) > 0 || pW0->Spawner || (pW0->Warhead && pW0->Warhead->IsLocomotor)))
						|| (pW1 && (GetEffectiveWeaponDamageV2(pW1) > 0 || pW1->Spawner || (pW1->Warhead && pW1->Warhead->IsLocomotor))));

				if (!isGroundCloakRaider && !isDeployFireVeh && !isManualFireCombat)
					continue;

				const CellStruct fc = pFoot->GetMapCoords();
				const double hpPct = pFoot->GetHealthPercentage();

				// 1) Cloakable ground raiders: hit-and-run retreat when damaged or spotted by a known detector
				if (isGroundCloakRaider && microHomeCell != CellStruct::Empty)
				{
					const bool watchedByDetector = NeuralAIv1Muscles::IsCellWatchedByKnownCloakDetectorForV2(pHouse, fc, 2);
					const bool shouldDisengage = (hpPct < 0.60)
						|| (watchedByDetector && hpPct < 0.82 && pFoot->HasBeenAttacked);

					if (shouldDisengage && ManhattanDist(fc, microHomeCell) > 10)
					{
						if (pFoot->CurrentMission != Mission::Move || pFoot->Target != nullptr)
						{
							const int dx = static_cast<int>(microHomeCell.X) - static_cast<int>(fc.X);
							const int dy = static_cast<int>(microHomeCell.Y) - static_cast<int>(fc.Y);
							const int dist = std::max(1, std::abs(dx) + std::abs(dy));
							const int step = std::min(14, dist);
							const CellStruct retreatCell {
								static_cast<short>(fc.X + (dx * step) / dist),
								static_cast<short>(fc.Y + (dy * step) / dist)
							};
							const CellStruct destCell = (MapClass::Instance.IsWithinUsableArea(retreatCell, true)
								&& !NeuralAIv1Muscles::IsCellWatchedByKnownCloakDetectorForV2(pHouse, retreatCell, 1))
								? retreatCell
								: microHomeCell;

							if (CellClass* const pRetCell = MapClass::Instance.TryGetCellAt(destCell))
							{
								pFoot->ClearMegaMissionData();
								pFoot->SetTarget(nullptr);
								NeuralAIv1Muscles::IssueMoveOrder(pFoot, pRetCell, 2.0);
								V2SyncArchiveTarget(pFoot, destCell);
							}
						}

						continue;
					}

					// Silent transit: convert long-distance AttackMove into cloaked Move while clear of detectors
					if (pFoot->MegaMission == Mission::AttackMove && pFoot->Target == nullptr
						&& pFoot->Destination != nullptr && !watchedByDetector)
					{
						const CellStruct dstC = CellClass::Coord2Cell(pFoot->Destination->GetCoords());

						if (ManhattanDist(fc, dstC) > 9)
						{
							if (CellClass* const pDstCell = MapClass::Instance.TryGetCellAt(dstC))
							{
								pFoot->ClearMegaMissionData();
								NeuralAIv1Muscles::IssueMoveOrder(pFoot, pDstCell, 2.0);
								V2SyncArchiveTarget(pFoot, dstC);
							}
						}
					}
				}

				// 2) DeployFire combat vehicles (e.g. CAOS, charged CMOBILEMP)
				if (isDeployFireVeh)
				{
					const WeaponTypeClass* const pDeployWep = pW0;

					const int fireRadiusCells = std::clamp(
						(pDeployWep ? std::max(pDeployWep->Range / Unsorted::LeptonsPerCell,
							(pDeployWep->Warhead ? static_cast<int>(pDeployWep->Warhead->CellSpread) : 0)) : 4),
						3, 7);
					const bool affectsAllies = pDeployWep && pDeployWep->Warhead && pDeployWep->Warhead->AffectsAllies;

					int enemyValInRadius = 0;
					int ownValInRadius = 0;
					int enemyValNear = 0;
					TechnoClass* pClosestEnemy = nullptr;
					int bestEnemyDist = INT32_MAX;

					for (auto const pTech : TechnoClass::Array)
					{
						if (!pTech || !pTech->IsAlive || pTech->InLimbo || pTech == pFoot || !pTech->Owner)
							continue;

						auto const pTT = pTech->GetTechnoType();

						if (!pTT || pTT->Insignificant || pTT->Immune)
							continue;

						const int d = ManhattanDist(fc, pTech->GetMapCoords());

						if (d > fireRadiusCells + 8)
							continue;

						if (pTech->Owner == pHouse || pHouse->IsAlliedWith(pTech->Owner))
						{
							if (d <= fireRadiusCells + 1 && pTech->WhatAmI() != AbstractType::Building)
								ownValInRadius += std::max(100, pTT->Cost);

							continue;
						}

						if (!IsHostileHouse(pHouse, pTech->Owner) || IsHostileTechnoHiddenV2(pHouse, pTech))
							continue;

						if (pTech->WhatAmI() == AbstractType::Building)
						{
							if (!IsEnemyBuildingKnownToV2(pHouse, static_cast<const BuildingClass*>(pTech)))
								continue;
						}
						else if (!IsCellInSightOfV2(pHouse, pTech->GetMapCoords()))
						{
							continue;
						}

						const int val = std::max(150, pTT->Cost);

						if (d <= fireRadiusCells + 1)
							enemyValInRadius += val;

						if (d <= fireRadiusCells + 7)
						{
							enemyValNear += val;

							if (d < bestEnemyDist)
							{
								bestEnemyDist = d;
								pClosestEnemy = pTech;
							}
						}
					}

					const bool safeFriendly = !affectsAllies || enemyValInRadius >= ownValInRadius * 2;

					if (enemyValInRadius >= 600 && safeFriendly)
					{
						if (pFoot->CurrentMission != Mission::Unload)
						{
							pFoot->ClearMegaMissionData();
							pFoot->SetTarget(nullptr);
							pFoot->QueueMission(Mission::Unload, true);
						}

						continue;
					}

					if (enemyValNear >= 800 && pClosestEnemy
						&& (pFoot->CurrentMission == Mission::Guard || pFoot->CurrentMission == Mission::Area_Guard))
					{
						if (CellClass* const pChaseCell = MapClass::Instance.TryGetCellAt(pClosestEnemy->GetMapCoords()))
							NeuralAIv1Muscles::IssueMoveOrder(pFoot, pChaseCell, 2.0);

						continue;
					}
				}

				// 3) Explicit target acquisition for !CanPassiveAquire combat units (TSSTNK, TELE, V3, DRED, CARRIER, MSUB)
				if (isManualFireCombat)
				{
					// Keep existing valid hostile attack target if already firing/engaging.
					if (pFoot->Target != nullptr && pFoot->CurrentMission == Mission::Attack)
					{
						if (auto const pCurTgt = abstract_cast<TechnoClass*>(pFoot->Target))
						{
							if (pCurTgt->IsAlive && !pCurTgt->InLimbo && pCurTgt->Owner
								&& IsHostileHouse(pHouse, pCurTgt->Owner)
								&& !IsHostileTechnoHiddenV2(pHouse, pCurTgt))
							{
								continue;
							}
						}
					}

					// Determine exact AG and AA weapon ranges from INI (respecting LandTargeting).
					int agRangeCells = 0;
					int aaRangeCells = 0;

					for (int slot = 0; slot < 2; ++slot)
					{
						auto const pW = pType->GetWeapon(slot, false).WeaponType;

						if (!pW || pW->NeverUse || pW->Camera)
							continue;

						const bool armed = GetEffectiveWeaponDamageV2(pW) > 0 || pW->Spawner || (pW->Warhead && pW->Warhead->IsLocomotor);

						if (!armed)
							continue;

						const int rCells = std::max(2, pW->Range / Unsorted::LeptonsPerCell);

						if (pW->Projectile && pW->Projectile->AA)
							aaRangeCells = std::max(aaRangeCells, rCells);

						const bool agOk = (!pW->Projectile || pW->Projectile->AG)
							&& pType->LandTargeting != LandTargetingType::Land_Not_OK
							&& !(pType->LandTargeting == LandTargetingType::Land_Secondary && slot == 0);

						if (agOk)
							agRangeCells = std::max(agRangeCells, rCells);
					}

					if (agRangeCells == 0 && aaRangeCells == 0)
						continue;

					// Stealth units in deep transit only interrupt to ambush aircraft or high-value eco/tech within range.
					const bool stealthSilentTransit = isGroundCloakRaider
						&& pFoot->CurrentMission == Mission::Move
						&& pFoot->Destination != nullptr
						&& ManhattanDist(fc, CellClass::Coord2Cell(pFoot->Destination->GetCoords())) > 10;
					const int maxScanCells = std::max(agRangeCells, aaRangeCells) + (isNaval ? 1 : 3);
					const int footGroundZone = !isNaval
						? MapClass::Instance.GetMovementZoneType(fc, MovementZone::Normal, pFoot->OnBridge)
						: -1;

					TechnoClass* pBestTarget = nullptr;
					int bestScore = INT32_MIN;
					DWORD bestUid = UINT32_MAX;

					for (auto const pEnemy : TechnoClass::Array)
					{
						if (!pEnemy || !pEnemy->IsAlive || pEnemy->InLimbo || !pEnemy->Owner
							|| !IsHostileHouse(pHouse, pEnemy->Owner)
							|| IsHostileTechnoHiddenV2(pHouse, pEnemy))
						{
							continue;
						}

						auto const pET = pEnemy->GetTechnoType();

						if (!pET || pET->Immune || pET->Insignificant)
							continue;

						const CellStruct ec = pEnemy->GetMapCoords();
						const int dist = ManhattanDist(fc, ec);

						if (dist > maxScanCells)
							continue;

						const bool inAir = pEnemy->IsInAir();

						if (inAir)
						{
							if (aaRangeCells <= 0 || dist > aaRangeCells + 2)
								continue;

							if (!IsCellInSightOfV2(pHouse, ec))
								continue;

							const int score = 1600 + std::min(2500, std::max(200, pET->Cost)) - dist * 40;

							if (score > bestScore || (score == bestScore && pEnemy->UniqueID < bestUid))
							{
								bestScore = score;
								bestUid = pEnemy->UniqueID;
								pBestTarget = pEnemy;
							}

							continue;
						}

						if (agRangeCells <= 0 || dist > agRangeCells + (isNaval ? 1 : 3))
							continue;

						if (pEnemy->WhatAmI() == AbstractType::Building)
						{
							auto const pEBld = static_cast<BuildingClass*>(pEnemy);

							if (!IsEnemyBuildingKnownToV2(pHouse, pEBld) || pEBld->Type->Wall)
								continue;

							int dummyRange = 0;

							if (!CanFootDamageBuildingV2(pFoot, pEBld, dummyRange))
								continue;

							const bool highValBld = pEBld->Type->ConstructionYard || pEBld->Type->Refinery
								|| pEBld->Type->HasSuperWeapon() || pEBld->Type->Factory != AbstractType::None
								|| pEBld->Type->PowerBonus > pEBld->Type->PowerDrain || pEBld->Type->IsBaseDefense;

							if (stealthSilentTransit && !highValBld)
								continue;

							int score = (highValBld ? 950 : 500) + std::min(2000, std::max(200, pET->Cost)) - dist * 35;

							if (isGroundCloakRaider && NeuralAIv1Muscles::CountKnownCloakDetectorsNearForV2(pHouse, ec, 2) == 0)
								score += 350;

							if (score > bestScore || (score == bestScore && pEnemy->UniqueID < bestUid))
							{
								bestScore = score;
								bestUid = pEnemy->UniqueID;
								pBestTarget = pEnemy;
							}
						}
						else
						{
							if (!IsCellInSightOfV2(pHouse, ec))
								continue;

							auto const pEFoot = abstract_cast<FootClass*>(pEnemy);

							if (!pEFoot)
								continue;

							// Naval-only targets require naval-capable weapon; skip underwater unless weapon hits underwater.
							if (pET->Underwater && !CanTechnoHitUnderwaterV2(pType))
								continue;

							const bool isEco = IsHarvesterUnit(pEFoot);
							const bool isHighVal = isEco || pET->Cost >= 900 || GetCachedRoleId(pET) == V2RoleId::ArtillerySiege;

							if (stealthSilentTransit && !isEco)
								continue;

							// Ground vehicles outside current weapon range only chase enemies on same landmass.
							if (dist > agRangeCells && !isNaval && !IsSelfWaterCrosser(pType) && !IsFlyerFootV2(pFoot))
							{
								const int ez = MapClass::Instance.GetMovementZoneType(ec, MovementZone::Normal, pEFoot->OnBridge);

								if (footGroundZone > 1 && ez > 1 && ez != footGroundZone)
									continue;
							}

							int score = (isEco ? 1300 : (isHighVal ? 1050 : 700))
								+ std::min(2000, std::max(100, pET->Cost)) - dist * 45;

							if (isGroundCloakRaider && NeuralAIv1Muscles::CountKnownCloakDetectorsNearForV2(pHouse, ec, 2) == 0)
								score += 350;

							if (score > bestScore || (score == bestScore && pEnemy->UniqueID < bestUid))
							{
								bestScore = score;
								bestUid = pEnemy->UniqueID;
								pBestTarget = pEnemy;
							}
						}
					}

					if (pBestTarget != nullptr)
					{
						pFoot->ClearMegaMissionData();
						V2SyncArchiveTarget(pFoot, pBestTarget->GetMapCoords());

						if (auto* const pBestBld = abstract_cast<BuildingClass*>(pBestTarget))
							OrderFootAttackBuildingV2(pFoot, pBestBld);
						else
							NeuralAIv1Muscles::OrderFootAttack(pFoot, pBestTarget);
					}
				}
			}
		}
	}

	// V2Bridge.h transport-op callbacks (NeuralOpClient::CommanderTask)

	void OnTransportMemberDelivered(HouseClass* pHouse, uint16_t taskId, FootClass* pFoot,
		int landedZone, CellStruct targetCell, uint8_t targetNodeId, uint8_t posture, DWORD targetUid) noexcept
	{
		(void)posture;

		if (!pHouse || !pFoot || !pFoot->IsAlive || pFoot->InLimbo)
			return;

		auto* const pState = GetHouseTaskState(pHouse);

		if (!pState)
			return;

		auto* const pTask = FindActiveTask(*pState, taskId);

		if (!pTask)
		{
			DetachUnitFromTask(pHouse, pFoot->UniqueID, taskId);
			const CellStruct fallbackGoal = (targetCell != CellStruct::Empty) ? targetCell : pFoot->GetMapCoords();
			V2SyncArchiveTarget(pFoot, fallbackGoal);

			if (IsDeployerVehicle(pFoot))
			{
				g_McvUndeployedSinceFrame[pFoot->UniqueID] = Unsorted::CurrentFrame;
				auto const pUnitMcv = static_cast<UnitClass*>(pFoot);
				const int mcvZone = landedZone > 1
					? landedZone
					: MapClass::Instance.GetMovementZoneType(pFoot->GetMapCoords(), MovementZone::Normal, pFoot->OnBridge);
				const CellStruct landedSpot = FindLandedColonyDeployCellV2(pHouse, pFoot, mcvZone);
				const CellStruct mcvGoal = (landedSpot != CellStruct::Empty) ? landedSpot : fallbackGoal;
				const CellStruct deploySpot = FindValidMcvDeployCellNearV2(pHouse, pFoot, mcvGoal);
				V2SyncArchiveTarget(pFoot, mcvGoal);
				ArmColonyBuildDirectiveV2(pHouse, taskId, targetNodeId, deploySpot, mcvZone);
				GuideAndDeployMcvOnSameLandmassV2(pHouse, pUnitMcv, mcvGoal, taskId, targetNodeId);
				return;
			}

			if (auto* const pInf = abstract_cast<InfantryClass*>(pFoot))
			{
				if (pInf->Type && (pInf->Type->Engineer || (pInf->Type->Infiltrate && pInf->Type->Agent)))
				{
					const uint8_t specPosture = pInf->Type->Engineer
						? static_cast<uint8_t>(V2Posture::Standard)
						: static_cast<uint8_t>(V2Posture::Cautious);
					BuildingClass* pSpecTarget = nullptr;

					if (targetUid != 0u)
					{
						for (auto const pBld : BuildingClass::Array)
						{
							if (pBld && pBld->UniqueID == targetUid && pBld->IsAlive && !pBld->InLimbo
								&& pBld->Type && (!pInf->Type->Engineer || pBld->Type->Capturable)
								&& (!pBld->Owner || pBld->Owner->IsNeutral() || IsHostileHouse(pHouse, pBld->Owner)))
							{
								pSpecTarget = pBld;
								break;
							}
						}
					}

					if (!pSpecTarget)
					{
						std::vector<DWORD> deliveredClaimed = pInf->Type->Engineer
							? CollectClaimedCapturableUidsV2(pHouse, pState, pInf->UniqueID)
							: std::vector<DWORD> {};
						const std::vector<DWORD>* pClaimFilter = pInf->Type->Engineer ? &deliveredClaimed : nullptr;
						pSpecTarget = FindSpecOpsBuildingInNode(pHouse, fallbackGoal, specPosture, pClaimFilter);

						if (!pSpecTarget)
							pSpecTarget = FindSpecOpsBuildingInNode(pHouse, pInf->GetMapCoords(), specPosture, pClaimFilter);
					}

					if (pSpecTarget)
					{
						CellStruct deliveredWall = CellStruct::Empty;
						NeuralAIv1Muscles::TryBreachWallAroundBuildingForV2(pHouse, pSpecTarget, deliveredWall);

						if (pInf->Type->Infiltrate && pInf->Type->Agent)
							NeuralAIv1Muscles::AdvanceSpyInfiltration(pHouse, pInf, pSpecTarget);
						else
							NeuralAIv1Muscles::OrderFootToEnter(pInf, pSpecTarget);

						return;
					}

					if (CellClass* const pFallbackCell = MapClass::Instance.TryGetCellAt(fallbackGoal))
					{
						NeuralAIv1Muscles::IssueMoveOrder(pInf, pFallbackCell, 2.0);
						return;
					}
				}
			}

			const bool preferDefFallback = (GetCachedRoleId(pFoot->GetTechnoType()) == V2RoleId::ArtillerySiege);
			BuildingClass* pFallbackBld = FindNearestDamageableEnemyBuildingV2(pHouse, pFoot, fallbackGoal, 20, preferDefFallback);

			if (!pFallbackBld)
				pFallbackBld = FindNearestDamageableEnemyBuildingV2(pHouse, pFoot, pFoot->GetMapCoords(), 16, preferDefFallback);

			if (pFallbackBld)
			{
				V2SyncArchiveTarget(pFoot, pFallbackBld->GetMapCoords());
				OrderFootAttackBuildingV2(pFoot, pFallbackBld);
				return;
			}

			if (CellClass* const pFallbackCell = MapClass::Instance.TryGetCellAt(fallbackGoal))
			{
				NeuralAIv1Muscles::OrderFootToAttackMove(pFoot, pFallbackCell);
				return;
			}

			pFoot->QueueMission(Mission::Guard, false);
			return;
		}

		pTask->LandedCount++;
		pTask->LastProgressFrame = Unsorted::CurrentFrame;
		const CellStruct goalCell = targetCell != CellStruct::Empty ? targetCell : pTask->AnchorCell;

		const auto* const pDeliveredInf = abstract_cast<const InfantryClass*>(pFoot);
		const bool isSpecEnterInf = pDeliveredInf && pDeliveredInf->Type
			&& (pDeliveredInf->Type->Engineer
				|| (pDeliveredInf->Type->Infiltrate && pDeliveredInf->Type->Agent)
				|| pDeliveredInf->Type->VehicleThief);
		const V2LeaseMode postLandMode = (pTask->Primitive == V2PrimitiveId::SpecOpsZone
				|| IsDeployerVehicle(pFoot)
				|| isSpecEnterInf)
			? V2LeaseMode::EnterOrDeploy
			: V2LeaseMode::Transit;
		SetUnitLeaseMode(pHouse, pFoot->UniqueID, postLandMode, V2TaskPriority::RoutineTask, goalCell);
		V2SyncArchiveTarget(pFoot, pTask->AnchorCell);

		if (pTask->Primitive == V2PrimitiveId::SpecOpsZone || isSpecEnterInf)
		{
			BuildingClass* pTargetBld = nullptr;

			if (targetUid != 0u)
			{
				for (auto const pBld : BuildingClass::Array)
				{
					if (pBld && pBld->UniqueID == targetUid && pBld->IsAlive && !pBld->InLimbo
						&& (!pBld->Owner || pBld->Owner->IsNeutral() || IsHostileHouse(pHouse, pBld->Owner)))
					{
						pTargetBld = pBld;
						break;
					}
				}
			}

			if (auto* const pInf = abstract_cast<InfantryClass*>(pFoot))
			{
				std::vector<DWORD> deliveredClaimed = CollectClaimedCapturableUidsV2(pHouse, pState, pInf->UniqueID);

				if (DispatchSpecOpsInfantryByCapability(pHouse, *pTask, pInf, goalCell, pTargetBld, false, &deliveredClaimed))
					return;

				if (pTask->AnchorCell != CellStruct::Empty
					&& pTask->AnchorCell != goalCell
					&& DispatchSpecOpsInfantryByCapability(pHouse, *pTask, pInf, pTask->AnchorCell, pTargetBld, false, &deliveredClaimed))
				{
					return;
				}

				if (DispatchSpecOpsInfantryByCapability(pHouse, *pTask, pInf, pFoot->GetMapCoords(), pTargetBld, false, &deliveredClaimed))
					return;
			}
			else if (pTargetBld)
			{
				OrderFootAttackBuildingV2(pFoot, pTargetBld);
				return;
			}
		}

		if (IsDeployerVehicle(pFoot))
		{
			// Extend task lifetime so the landed MCV never expires mid-walk, arm a fresh ExpandBase
			// directive on the new island, and guide it onto a real engine-verified deploy cell!
			g_McvUndeployedSinceFrame[pFoot->UniqueID] = Unsorted::CurrentFrame;
			auto const pUnitMcv = static_cast<UnitClass*>(pFoot);
			const int now = Unsorted::CurrentFrame;
			const int32_t neededDur = std::min<int32_t>(10800, (now - pTask->CreatedFrame) + 2700);

			if (neededDur > pTask->MaxDurationFrames)
				pTask->MaxDurationFrames = neededDur;

			const int mcvZone = landedZone > 1
				? landedZone
				: MapClass::Instance.GetMovementZoneType(pFoot->GetMapCoords(), MovementZone::Normal, pFoot->OnBridge);
			const CellStruct landedSpot = FindLandedColonyDeployCellV2(pHouse, pFoot, mcvZone);
			CellStruct mcvGoal = goalCell;

			if (landedSpot != CellStruct::Empty)
			{
				mcvGoal = landedSpot;
				pTask->AnchorCell = landedSpot;
				V2SyncArchiveTarget(pFoot, landedSpot);
			}

			const CellStruct deploySpot = FindValidMcvDeployCellNearV2(pHouse, pFoot, mcvGoal);
			ArmColonyBuildDirectiveV2(pHouse, pTask->TaskId, pTask->TargetNodeId, deploySpot, mcvZone);
			SetUnitLeaseMode(pHouse, pFoot->UniqueID, V2LeaseMode::EnterOrDeploy, V2TaskPriority::RoutineTask, deploySpot);
			GuideAndDeployMcvOnSameLandmassV2(pHouse, pUnitMcv, mcvGoal, pTask->TaskId, pTask->TargetNodeId);
			return;
		}

		const bool isCombatDelivery = pTask->Primitive == V2PrimitiveId::AttackZone
			|| pTask->Primitive == V2PrimitiveId::AmphibiousOrAirborneAssaultZone
			|| pTask->Primitive == V2PrimitiveId::HarassEcoZone
			|| pTask->Primitive == V2PrimitiveId::DefendOrInterceptZone;

		if (isCombatDelivery)
		{
			const bool preferDef = (GetCachedRoleId(pFoot->GetTechnoType()) == V2RoleId::ArtillerySiege);
			BuildingClass* pAttackBld = FindNearestDamageableEnemyBuildingV2(pHouse, pFoot, goalCell, 22, preferDef);

			if (!pAttackBld && pTask->AnchorCell != CellStruct::Empty && pTask->AnchorCell != goalCell)
				pAttackBld = FindNearestDamageableEnemyBuildingV2(pHouse, pFoot, pTask->AnchorCell, 22, preferDef);

			if (!pAttackBld)
				pAttackBld = FindNearestDamageableEnemyBuildingV2(pHouse, pFoot, pFoot->GetMapCoords(), 18, preferDef);

			if (pAttackBld)
			{
				V2SyncArchiveTarget(pFoot, pAttackBld->GetMapCoords());
				OrderFootAttackBuildingV2(pFoot, pAttackBld);
				return;
			}

			const bool preferEco = (pTask->Primitive == V2PrimitiveId::HarassEcoZone);
			TechnoClass* pNearEnemy = FindBestEnemyInNode(pHouse, goalCell, 18, preferEco, false, false);

			if (!pNearEnemy && pTask->AnchorCell != CellStruct::Empty && pTask->AnchorCell != goalCell)
				pNearEnemy = FindBestEnemyInNode(pHouse, pTask->AnchorCell, 18, preferEco, false, false);

			if (pNearEnemy && pNearEnemy->WhatAmI() != AbstractType::Building)
			{
				const auto* const pEnemyType = pNearEnemy->GetTechnoType();
				const int footLandZone = landedZone > 1
					? landedZone
					: MapClass::Instance.GetMovementZoneType(pFoot->GetMapCoords(), MovementZone::Normal, pFoot->OnBridge);
				const bool canEngageNear = pEnemyType && !pEnemyType->Immune
					&& (pNearEnemy->IsInAir()
						? CanTechnoTypeShootAirV2(pFoot->GetTechnoType())
						: (IsSelfWaterCrosser(pFoot->GetTechnoType())
							|| (footLandZone > 1
								&& MapClass::Instance.GetMovementZoneType(pNearEnemy->GetMapCoords(), MovementZone::Normal, pNearEnemy->OnBridge) == footLandZone)));

				if (canEngageNear)
				{
					V2SyncArchiveTarget(pFoot, pNearEnemy->GetMapCoords());
					NeuralAIv1Muscles::OrderFootAttack(pFoot, pNearEnemy);
					return;
				}
			}
		}

		CellStruct inlandGoal = goalCell;

		if (ManhattanDist(pFoot->GetMapCoords(), inlandGoal) <= 3
			&& pTask->AnchorCell != CellStruct::Empty
			&& ManhattanDist(pFoot->GetMapCoords(), pTask->AnchorCell) > 3)
		{
			inlandGoal = pTask->AnchorCell;
		}

		if (CellClass* const pCell = MapClass::Instance.TryGetCellAt(inlandGoal))
		{
			const bool scoutRemnantHunt = pTask->Primitive == V2PrimitiveId::ScoutZone
				&& IsRemnantHuntActiveV2(pHouse, GetSpatialGraph(pHouse));
			const bool safeMoveOnly = (pTask->Primitive == V2PrimitiveId::ScoutZone && !scoutRemnantHunt)
				|| pTask->Primitive == V2PrimitiveId::RetreatAndRegroup
				|| isSpecEnterInf;

			if (safeMoveOnly)
				NeuralAIv1Muscles::IssueMoveOrder(pFoot, pCell, 2.0);
			else
				NeuralAIv1Muscles::OrderFootToAttackMove(pFoot, pCell);
		}
	}

	void OnTransportMemberReleased(HouseClass* pHouse, uint16_t taskId, DWORD uid, const char* pReason) noexcept
	{
		(void)pReason;
		auto* const pState = GetHouseTaskState(pHouse);

		if (!pState)
			return;

		if (auto* const pTask = FindActiveTask(*pState, taskId))
			pTask->OutcomeFlags |= OutcomeAbortedPath;

		DetachUnitFromTask(pHouse, uid, taskId);
	}

	void OnTransportOpEnded(HouseClass* pHouse, uint16_t taskId, int landed, int lost,
		int transportsLost, bool failed, const char* pReason) noexcept
	{
		(void)lost;
		(void)pReason;
		auto* const pState = GetHouseTaskState(pHouse);

		if (!pState)
			return;

		auto* const pTask = FindActiveTask(*pState, taskId);

		if (!pTask)
			return;

		if (transportsLost > 0)
			pTask->OutcomeFlags |= OutcomeTransportLost;

		if (failed && landed == 0)
		{
			pTask->OutcomeFlags |= OutcomeAbortedPath | OutcomeFailed;
			pTask->State = V2TaskState::Aborted;
		}
	}

	// Internal event notifications called by V2Lifecycle fan-out

	void NotifyPrimitivesTechnoKilled(TechnoClass* pVictim, TechnoClass* pKiller) noexcept
	{
		if (!pVictim || !pKiller || !pKiller->Owner || !pVictim->Owner)
			return;

		if (!IsHostileHouse(pKiller->Owner, pVictim->Owner) || !UseV2Commander(pKiller->Owner))
			return;

		const int32_t victimVal = UnitValueEstimate(pVictim->GetTechnoType());

		if (auto* const pState = GetHouseTaskState(pKiller->Owner))
		{
			if (auto const* const pLease = FindUnitLeaseConst(*pState, pKiller->UniqueID))
			{
				if (auto* const pTask = FindActiveTask(*pState, pLease->TaskId))
				{
					pTask->ValueKilled += victimVal;
					pTask->LastProgressFrame = Unsorted::CurrentFrame;
				}
			}
		}
	}

	void NotifyPrimitivesTechnoDestroyed(TechnoClass* pVictim, TechnoClass* pKiller) noexcept
	{
		if (!pVictim || !pVictim->Owner || !UseV2Commander(pVictim->Owner))
			return;

		const int32_t victimVal = UnitValueEstimate(pVictim->GetTechnoType());

		if (auto* const pState = GetHouseTaskState(pVictim->Owner))
		{
			if (auto const* const pLease = FindUnitLeaseConst(*pState, pVictim->UniqueID))
			{
				if (auto* const pTask = FindActiveTask(*pState, pLease->TaskId))
				{
					pTask->ValueLost += (pLease->CommitValue > 0) ? pLease->CommitValue : victimVal;

					if (pKiller)
					{
						if (pVictim->WhatAmI() == AbstractType::Aircraft)
							pTask->OutcomeFlags |= OutcomeStoppedByAA;
						else if (pKiller->WhatAmI() == AbstractType::Building)
							pTask->OutcomeFlags |= OutcomeStoppedByDefense;
						else if (pKiller->CloakState == CloakState::Cloaked)
							pTask->OutcomeFlags |= OutcomeStoppedByStealth;
						else
							pTask->OutcomeFlags |= OutcomeStoppedByArmy;
					}
				}
			}

			DetachUnitFromTask(pVictim->Owner, pVictim->UniqueID);
		}
	}

	void NotifyPrimitivesBuildingDamaged(BuildingClass* pBld, TechnoClass* pAttacker, HouseClass* pAttackerHouse) noexcept
	{
		(void)pBld;
		(void)pAttacker;
		(void)pAttackerHouse;
	}

	void NotifyPrimitivesBuildingCaptured(BuildingClass* pBld, HouseClass* pOldOwner, HouseClass* pNewOwner) noexcept
	{
		(void)pOldOwner;

		if (!pBld || !pNewOwner || !UseV2Commander(pNewOwner))
			return;

		auto* const pState = GetHouseTaskState(pNewOwner);

		if (!pState)
			return;

		for (auto& task : pState->ActiveTasks)
		{
			if (task.Primitive == V2PrimitiveId::SpecOpsZone
				&& (task.FocusTargetUid == pBld->UniqueID || ManhattanDist(pBld->GetMapCoords(), task.AnchorCell) <= 16))
			{
				task.ValueKilled += UnitValueEstimate(pBld->Type);
				task.OutcomeFlags |= OutcomeSuccess;
				task.State = V2TaskState::Completed;
				return;
			}
		}
	}

	void NotifyPrimitivesBuildingInfiltrated(TechnoClass* pInfiltrator, BuildingClass* pBld) noexcept
	{
		if (!pInfiltrator || !pInfiltrator->Owner || !pBld || !UseV2Commander(pInfiltrator->Owner))
			return;

		auto* const pState = GetHouseTaskState(pInfiltrator->Owner);

		if (!pState)
			return;

		if (auto const* const pLease = FindUnitLeaseConst(*pState, pInfiltrator->UniqueID))
		{
			if (auto* const pTask = FindActiveTask(*pState, pLease->TaskId))
			{
				pTask->ValueKilled += UnitValueEstimate(pBld->Type);
				pTask->OutcomeFlags |= OutcomeSuccess;
				pTask->State = V2TaskState::Completed;
			}
		}
	}

	void NotifyPrimitivesSuperWeaponLaunched(SuperClass* pSuper, CellStruct cell) noexcept
	{
		(void)pSuper;
		(void)cell;
	}

	void NotifyPrimitivesPathFailure(FootClass* pFoot, CellStruct from, CellStruct to, bool hierarchical) noexcept
	{
		(void)from;
		(void)to;

		if (!pFoot || !pFoot->Owner || !UseV2Commander(pFoot->Owner))
			return;

		auto* const pState = GetHouseTaskState(pFoot->Owner);

		if (!pState)
			return;

		if (auto const* const pLease = FindUnitLeaseConst(*pState, pFoot->UniqueID))
		{
			if (auto* const pTask = FindActiveTask(*pState, pLease->TaskId))
			{
				if (hierarchical)
					pTask->OutcomeFlags |= OutcomeAbortedPath;
			}
		}
	}
}
