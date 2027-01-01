#include "V2Production.h"
#include "V2Bridge.h"
#include "V2TaskManager.h"

#include <Misc/NeuralAI/NeuralAI.h>

#include <AircraftClass.h>
#include <AircraftTypeClass.h>
#include <BuildingClass.h>
#include <BuildingTypeClass.h>
#include <BulletTypeClass.h>
#include <CCINIClass.h>
#include <CellClass.h>
#include <FactoryClass.h>
#include <HouseClass.h>
#include <InfantryClass.h>
#include <InfantryTypeClass.h>
#include <LocomotionClass.h>
#include <MapClass.h>
#include <ScenarioClass.h>
#include <TechnoClass.h>
#include <TechnoTypeClass.h>
#include <UnitClass.h>
#include <UnitTypeClass.h>
#include <Unsorted.h>
#include <WarheadTypeClass.h>
#include <WeaponTypeClass.h>
#include <Ext/Building/Body.h>
#include <Ext/BuildingType/Body.h>
#include <Ext/House/Body.h>
#include <Ext/Rules/Body.h>
#include <Ext/TechnoType/Body.h>
#include <Ext/Unit/Body.h>
#include <Ext/WeaponType/Body.h>
#include <Utilities/Debug.h>

#include <algorithm>
#include <cstdlib>
#include <unordered_map>
#include <vector>

namespace NeuralAIv2
{
	namespace
	{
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

		bool IsOperationalFactoryBuildingV2(const BuildingClass* pBld, AbstractType factoryKind, bool naval) noexcept
		{
			if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type)
				return false;

			if (pBld->Type->Factory != factoryKind || pBld->Type->Naval != naval)
				return false;

			if (pBld->Type->Powered && !pBld->HasPower)
				return false;

			return !pBld->IsUnderEMP()
				&& !pBld->Deactivated
				&& pBld->CurrentMission != Mission::Selling
				&& pBld->QueuedMission != Mission::Selling
				&& pBld->CurrentMission != Mission::Construction;
		}

		bool BuildingMatchesDockListV2(const AircraftTypeClass* pAirType, const BuildingTypeClass* pBldType) noexcept
		{
			if (!pAirType || !pBldType || pAirType->Dock.Count <= 0)
				return false;

			for (int i = 0; i < pAirType->Dock.Count; ++i)
			{
				if (pAirType->Dock.Items[i] == pBldType)
					return true;
			}

			return false;
		}

		bool HasStartableFactoryForCandidateV2(const HouseClass* pHouse, const TechnoTypeClass* pType,
			AbstractType factoryKind, bool naval, int ownedDockingAircraft, bool requireIdleFactory = true) noexcept
		{
			if (!pHouse || !pType || !pHouse->Production)
				return false;

			auto const* const pTypeExt = TechnoTypeExt::TryFetch(pType);
			auto const* const pBuiltAt = (pTypeExt && !pTypeExt->BuiltAt.empty()) ? &pTypeExt->BuiltAt : nullptr;

			if (factoryKind == AbstractType::AircraftType)
			{
				auto const* const pAirType = static_cast<const AircraftTypeClass*>(pType);
				const bool needsFreeDock = pAirType->AirportBound;
				const bool usesDock = pAirType->AirportBound || pAirType->Dock.Count > 0;

				if (usesDock && ownedDockingAircraft >= pHouse->AirportDocks)
					return false;

				bool foundOperationalFactory = false;
				int operationalAirFactoryDocks = 0;
				int matchingDockSlots = 0;
				bool foundFreeMatchingDock = false;

				for (auto const pBld : pHouse->Buildings)
				{
					if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type
						|| pBld->IsUnderEMP() || pBld->Deactivated
						|| pBld->CurrentMission == Mission::Selling
						|| pBld->QueuedMission == Mission::Selling
						|| pBld->CurrentMission == Mission::Construction)
					{
						continue;
					}

					if (pAirType->Dock.Count > 0 && BuildingMatchesDockListV2(pAirType, pBld->Type))
					{
						const int nDocks = std::max(0, pBld->Type->NumberOfDocks);
						matchingDockSlots += nDocks;

						if (BuildingExt::CountOccupiedDocks(pBld) < nDocks)
							foundFreeMatchingDock = true;
					}

					if (pBld->Type->Factory != AbstractType::AircraftType || pBld->Type->Naval)
						continue;

					if (pBld->Type->Powered && !pBld->HasPower)
						continue;

					operationalAirFactoryDocks += std::max(0, pBld->Type->NumberOfDocks);

					if (requireIdleFactory && pBld->Factory != nullptr)
						continue;

					if (pBuiltAt && !pBuiltAt->Contains(pBld->Type))
						continue;

					if (needsFreeDock && !BuildingExt::HasFreeDocks(pBld))
						continue;

					foundOperationalFactory = true;
				}

				if (!foundOperationalFactory)
					return false;

				if (needsFreeDock && ownedDockingAircraft >= operationalAirFactoryDocks)
					return false;

				if (pAirType->Dock.Count > 0)
				{
					if (!foundFreeMatchingDock || matchingDockSlots <= 0)
						return false;

					int ownedMatchingDockAircraft = 0;

					auto sharesDockWithAir = [pAirType](const AircraftTypeClass* pOtherAir) noexcept -> bool
					{
						if (!pOtherAir || pOtherAir->Dock.Count <= 0)
							return false;

						for (int i = 0; i < pOtherAir->Dock.Count; ++i)
						{
							if (BuildingMatchesDockListV2(pAirType, pOtherAir->Dock.Items[i]))
								return true;
						}

						return false;
					};

					for (auto const pOwnAir : AircraftClass::Array)
					{
						if (!pOwnAir || pOwnAir->Owner != pHouse || !pOwnAir->IsAlive || pOwnAir->InLimbo
							|| !pOwnAir->Type || pOwnAir->SpawnOwner)
						{
							continue;
						}

						if (sharesDockWithAir(pOwnAir->Type))
							ownedMatchingDockAircraft++;
					}

					for (auto const pFac : FactoryClass::Array)
					{
						if (!pFac || pFac->Owner != pHouse || !pFac->Object
							|| pFac->Object->WhatAmI() != AbstractType::Aircraft)
						{
							continue;
						}

						auto const* const pInProgAir = static_cast<const AircraftTypeClass*>(pFac->Object->GetTechnoType());

						if (sharesDockWithAir(pInProgAir))
							ownedMatchingDockAircraft++;
					}

					if (ownedMatchingDockAircraft >= matchingDockSlots)
						return false;
				}

				return true;
			}

			for (auto const pBld : pHouse->Buildings)
			{
				if (!IsOperationalFactoryBuildingV2(pBld, factoryKind, naval))
					continue;

				if (requireIdleFactory && pBld->Factory != nullptr)
					continue;

				if (pBuiltAt && !pBuiltAt->Contains(pBld->Type))
					continue;

				return true;
			}

			return false;
		}

		bool CanStartCandidateWithCreditsV2(int money, int cost, bool isInProg) noexcept
		{
			if (isInProg)
				return true;

			if (money <= 10)
				return false;

			const int minInstallment = std::max(11, (cost / 54) + 1);
			const int minStartCash = (cost <= 100) ? std::max(11, cost) : std::max(100, minInstallment);
			return money >= minStartCash;
		}

		int FactoryCapCategoryV2(const BuildingTypeClass* pBld) noexcept
		{
			if (!pBld || pBld->ConstructionYard || pBld->UndeploysInto != nullptr)
				return -1;

			if (pBld->Factory == AbstractType::InfantryType)
				return 0;

			if (pBld->Factory == AbstractType::UnitType && !pBld->Naval)
				return 1;

			if (pBld->Factory == AbstractType::UnitType && pBld->Naval)
				return 2;

			return -1;
		}

		bool IsCombatBunkerStructV2(const BuildingTypeClass* pBld) noexcept
		{
			if (!pBld)
				return false;

			return pBld->Bunker
				|| (pBld->CanBeOccupied && pBld->MaxNumberOccupants > 0 && pBld->IsBaseDefense);
		}

		bool IsAirpadStructV2(const BuildingTypeClass* pBld) noexcept
		{
			return pBld && (pBld->Factory == AbstractType::AircraftType || pBld->Helipad);
		}

		bool IsRefineryOrMinerBldV2(const BuildingTypeClass* pBld) noexcept
		{
			if (!pBld)
				return false;

			return pBld->Refinery
				|| pBld->ResourceDestination
				|| pBld->ResourceGatherer
				|| pBld->Enslaves != nullptr;
		}

		bool IsPurePowerPlantV2(const BuildingTypeClass* pBld) noexcept
		{
			if (!pBld)
				return false;

			return pBld->PowerBonus > pBld->PowerDrain
				&& !pBld->IsBaseDefense
				&& pBld->Factory == AbstractType::None
				&& !pBld->Refinery
				&& !pBld->ResourceDestination
				&& pBld->ProduceCashAmount <= 0
				&& !pBld->HasSuperWeapon();
		}

		bool IsAAOnlyDefenseV2(const BuildingTypeClass* pBld) noexcept
		{
			if (!pBld || !pBld->IsBaseDefense)
				return false;

			bool hasAA = false;
			bool hasAG = false;

			for (int i = 0; i < 2; ++i)
			{
				auto const* const pWep = pBld->GetWeapon(i, false).WeaponType;

				if (GetEffectiveWeaponDamageV2(pWep) <= 0)
					continue;

				if (pWep->Projectile && pWep->Projectile->AA)
					hasAA = true;

				if (!pWep->Projectile || pWep->Projectile->AG)
					hasAG = true;
			}

			return hasAA && !hasAG;
		}

		bool CanDefenseShootAirV2(const BuildingTypeClass* pBld) noexcept
		{
			if (!pBld || !pBld->IsBaseDefense)
				return false;

			for (int i = 0; i < 2; ++i)
			{
				auto const* const pWep = pBld->GetWeapon(i, false).WeaponType;

				if (GetEffectiveWeaponDamageV2(pWep) > 0 && pWep->Projectile && pWep->Projectile->AA)
					return true;
			}

			return false;
		}

		bool HasResourceProductionV2(const BuildingTypeClass* pBld) noexcept
		{
			if (!pBld)
				return false;

			if (pBld->ProduceCashAmount > 0)
				return true;

			if (auto const pExt = TechnoTypeExt::TryFetch(pBld))
			{
				for (auto const& prod : pExt->ResourceProductions)
				{
					if (prod.Amount > 0)
						return true;
				}
			}

			return false;
		}

		bool IsEcoBoosterBuildingV2(const BuildingTypeClass* pBld) noexcept
		{
			return pBld && (HasResourceProductionV2(pBld) || pBld->OrePurifier || pBld->FactoryPlant);
		}

		bool IsBaseDefenseStructV2(const BuildingTypeClass* pBld) noexcept
		{
			return pBld && pBld->IsBaseDefense;
		}

		bool IsCoverageSupportStructV2(const BuildingTypeClass* pBld) noexcept
		{
			if (!pBld || pBld->IsBaseDefense)
				return false;

			auto const pExt = BuildingTypeExt::TryFetch(pBld);
			auto const pTechExt = TechnoTypeExt::TryFetch(pBld);
			const bool isGap = pBld->GapGenerator || (pExt && pExt->GapGenerator);
			const bool isCloak = pBld->CloakGenerator && pBld->CloakRadiusInCells > 0;
			const bool isInhibitor = pTechExt && pTechExt->InhibitorRange.isset() && pTechExt->InhibitorRange.Get() > 0;
			const bool isRadarJam = pTechExt && pTechExt->RadarJamRadius.Get() > 0;
			return isGap || isCloak || isInhibitor || isRadarJam;
		}

		bool HasUncoveredKeyBldForCoverageV2(const HouseClass* pHouse, const BuildingTypeClass* pSupport) noexcept
		{
			if (!pHouse || !pSupport || !IsCoverageSupportStructV2(pSupport))
				return false;

			auto const pSupExt = BuildingTypeExt::TryFetch(pSupport);
			auto const pSupTech = TechnoTypeExt::TryFetch(pSupport);
			const bool wantGap = pSupport->GapGenerator || (pSupExt && pSupExt->GapGenerator);
			const bool wantCloak = pSupport->CloakGenerator && pSupport->CloakRadiusInCells > 0;
			const bool wantInhib = pSupTech && pSupTech->InhibitorRange.isset() && pSupTech->InhibitorRange.Get() > 0;
			const bool wantJam = pSupTech && pSupTech->RadarJamRadius.Get() > 0;
			int radius = 0;

			if (wantCloak)
				radius = std::max(radius, static_cast<int>(pSupport->CloakRadiusInCells));

			if (wantGap)
				radius = std::max(radius, static_cast<int>(pSupport->GapRadiusInCells));

			if (wantInhib)
				radius = std::max(radius, pSupTech->InhibitorRange.Get());

			if (wantJam)
				radius = std::max(radius, pSupTech->RadarJamRadius.Get());

			if (radius <= 0)
				radius = 8;

			std::vector<CellStruct> coverCenters;

			for (auto const pOwn : pHouse->Buildings)
			{
				if (!pOwn || !pOwn->IsAlive || pOwn->InLimbo || !pOwn->Type)
					continue;

				auto const pOwnExt = BuildingTypeExt::TryFetch(pOwn->Type);
				auto const pOwnTech = TechnoTypeExt::TryFetch(pOwn->Type);
				const bool ownGap = pOwn->Type->GapGenerator || (pOwnExt && pOwnExt->GapGenerator);
				const bool ownCloak = pOwn->Type->CloakGenerator && pOwn->Type->CloakRadiusInCells > 0;
				const bool ownInhib = pOwnTech && pOwnTech->InhibitorRange.isset() && pOwnTech->InhibitorRange.Get() > 0;
				const bool ownJam = pOwnTech && pOwnTech->RadarJamRadius.Get() > 0;

				if ((wantGap && ownGap) || (wantCloak && ownCloak) || (wantInhib && ownInhib) || (wantJam && ownJam))
					coverCenters.push_back(pOwn->GetMapCoords());
			}

			if (coverCenters.empty())
				return true;

			const int coverR2 = radius * radius;

			for (auto const pKey : pHouse->Buildings)
			{
				if (!pKey || !pKey->IsAlive || pKey->InLimbo || !pKey->Type)
					continue;

				const bool isKeyAsset = pKey->Type->ConstructionYard
					|| pKey->Type->HasSuperWeapon()
					|| pKey->Type->Refinery
					|| pKey->Type->ResourceDestination
					|| (pKey->Type->Factory == AbstractType::UnitType && !pKey->Type->Naval)
					|| pKey->Type->Radar
					|| pKey->Type->TechLevel >= 5;

				if (!isKeyAsset)
					continue;

				const CellStruct kc = pKey->GetMapCoords();
				bool covered = false;

				for (const CellStruct& cc : coverCenters)
				{
					const int dx = static_cast<int>(kc.X) - static_cast<int>(cc.X);
					const int dy = static_cast<int>(kc.Y) - static_cast<int>(cc.Y);

					if (dx * dx + dy * dy <= coverR2)
					{
						covered = true;
						break;
					}
				}

				if (!covered)
					return true;
			}

			return false;
		}

		bool IsUniqueUtilityBuildingV2(const BuildingTypeClass* pBld) noexcept
		{
			if (!pBld || pBld->ConstructionYard || pBld->Factory != AbstractType::None
				|| pBld->Refinery || pBld->ResourceDestination)
			{
				return false;
			}

			return pBld->UnitRepair
				|| pBld->Hospital
				|| pBld->Armory
				|| pBld->Cloning
				|| pBld->Grinding
				|| pBld->OrePurifier
				|| pBld->SensorArray
				|| pBld->Radar
				|| pBld->SpySat;
		}

		bool IsPassiveTechBuildingV2(const BuildingTypeClass* pBld) noexcept
		{
			if (!pBld)
				return false;

			auto const pExt = TechnoTypeExt::TryFetch(pBld);

			if (pExt && !pExt->ResourceProductions.empty())
				return false;

			if (IsCoverageSupportStructV2(pBld))
				return false;

			return !pBld->ConstructionYard
				&& !pBld->IsBaseDefense
				&& (!pBld->HasSuperWeapon() || pBld->BuildCat == BuildCat::Tech)
				&& pBld->Upgrades <= 0
				&& pBld->Factory == AbstractType::None
				&& !pBld->Refinery
				&& !pBld->ResourceDestination
				&& !pBld->ResourceGatherer
				&& pBld->Enslaves == nullptr
				&& pBld->ProduceCashAmount <= 0
				&& pBld->PowerBonus <= pBld->PowerDrain
				&& !pBld->UnitRepair
				&& !pBld->Hospital
				&& !pBld->Armory
				&& !pBld->Cloning
				&& !pBld->Grinding
				&& !pBld->OrePurifier
				&& !pBld->SensorArray
				&& !pBld->CloakGenerator
				&& !pBld->GapGenerator
				&& pBld->NumberOfDocks <= 1
				&& pBld->Storage <= 0
				&& !pBld->Bunker
				&& !pBld->CanBeOccupied
				&& !pBld->Wall
				&& !pBld->Helipad
				&& pBld->PowersUpBuilding[0] == '\0'
				&& pBld->FreeUnit == nullptr
				&& (pBld->Radar || pBld->SpySat || pBld->TechLevel >= 2);
		}

		bool IsWeaponSuicideOrFeedbackV2(const WeaponTypeClass* pWep) noexcept
		{
			if (!pWep)
				return false;

			if (pWep->Suicide)
				return true;

			auto const pWepExt = WeaponTypeExt::TryFetch(pWep);
			return pWepExt && pWepExt->FeedbackWeapon.Get() != nullptr;
		}

		bool IsAAOnlyTechnoTypeV2(const TechnoTypeClass* pType) noexcept
		{
			if (!pType)
				return false;

			bool hasAA = false;
			bool hasAG = false;

			for (int i = 0; i < 2; ++i)
			{
				auto const* const pWep = pType->GetWeapon(i, false).WeaponType;

				if (GetEffectiveWeaponDamageV2(pWep) <= 0)
					continue;

				if (pWep->Projectile && pWep->Projectile->AA)
					hasAA = true;

				if (!pWep->Projectile || pWep->Projectile->AG)
					hasAG = true;
			}

			const bool cannotTargetSurface = pType->LandTargeting == LandTargetingType::Land_Not_OK
				&& pType->NavalTargeting == NavalTargetingType::Naval_None;
			return hasAA && (!hasAG || cannotTargetSurface);
		}

		bool IsDogInfantryV2(const InfantryTypeClass* pInf) noexcept
		{
			return pInf && (pInf->Doggie || pInf->Natural);
		}

		bool IsSuicideInfantryV2(const InfantryTypeClass* pInf) noexcept
		{
			if (!pInf)
				return false;

			return IsWeaponSuicideOrFeedbackV2(pInf->GetWeapon(0, false).WeaponType);
		}

		bool IsSpyInfantryV2(const InfantryTypeClass* pInf) noexcept
		{
			return pInf && ((pInf->Infiltrate && pInf->Agent) || pInf->VehicleThief);
		}

		bool IsIvanBombInfantryV2(const InfantryTypeClass* pInf) noexcept
		{
			if (!pInf)
				return false;

			auto const* const pWep = pInf->GetWeapon(0, false).WeaponType;
			return pWep && pWep->Warhead && pWep->Warhead->IvanBomb;
		}

		bool IsMindControlOrChaosInfantryV2(const InfantryTypeClass* pInf) noexcept
		{
			if (!pInf)
				return false;

			auto const* const pWep = pInf->GetWeapon(0, false).WeaponType;
			return pWep && pWep->Warhead && (pWep->Warhead->MindControl || pWep->Warhead->Psychedelic);
		}

		bool IsRealOffensiveWeaponV2(const WeaponTypeClass* pWep) noexcept
		{
			return pWep && GetEffectiveWeaponDamageV2(pWep) > 0 && !pWep->NeverUse && !pWep->Camera;
		}

		bool IsHealerInfantryV2(const InfantryTypeClass* pInf) noexcept
		{
			if (!pInf || pInf->Engineer)
				return false;

			bool hasHeal = false;

			for (int i = 0; i < 2; ++i)
			{
				auto const* const pWep = pInf->GetWeapon(i, false).WeaponType;

				if (!pWep)
					continue;

				if (IsRealOffensiveWeaponV2(pWep))
					return false;

				if (pWep->Damage < 0)
					hasHeal = true;
			}

			return hasHeal;
		}

		bool IsUnitCarryallV2(const UnitTypeClass* pUnit) noexcept
		{
			if (!pUnit)
				return false;

			auto const pExt = TechnoTypeExt::TryFetch(pUnit);
			return pExt && pExt->Carryall;
		}

		// Generic INI-driven detector for armed ground IFV/AA combat vehicles with passenger seats
		// (e.g. HTK Flak Track: ground non-amphibious/non-flyer/non-subterranean/non-Carryall vehicle
		// carrying real offensive weapons with effective damage > 1). Treated as frontline combat units
		// instead of unarmed land APCs while still allowed to serve as optional land taxis when empty.
		bool IsArmedGroundCombatTransportV2(const UnitTypeClass* pUnit) noexcept
		{
			if (!pUnit || pUnit->Naval || pUnit->OpenTopped || pUnit->Passengers < 3
				|| pUnit->Harvester || pUnit->ResourceGatherer || pUnit->Weeder
				|| pUnit->Enslaves != nullptr || pUnit->DeploysInto != nullptr
				|| IsUnitCarryallV2(pUnit)
				|| NeuralAIv1Muscles::HasNoManualTransportTags(pUnit)
				|| NeuralAIv1Muscles::IsWaterOrAirPassengerTransportTypeForV2(pUnit))
			{
				return false;
			}

			for (int i = 0; i < 2; ++i)
			{
				const WeaponTypeClass* const pW = pUnit->GetWeapon(i, false).WeaponType;

				if (pW && !pW->NeverUse && !pW->Camera && !pW->Suicide
					&& GetEffectiveWeaponDamageV2(pW) > 1)
				{
					return true;
				}
			}

			return false;
		}

		bool IsTransportUnitV2(const UnitTypeClass* pUnit) noexcept
		{
			if (!pUnit || pUnit->Harvester || pUnit->ResourceGatherer || pUnit->Weeder
				|| pUnit->Enslaves != nullptr
				|| (pUnit->DeploysInto && pUnit->DeploysInto->ConstructionYard))
			{
				return false;
			}

			if (pUnit->Passengers >= 3 && !pUnit->OpenTopped
				&& !NeuralAIv1Muscles::HasNoManualTransportTags(pUnit)
				&& !IsArmedGroundCombatTransportV2(pUnit))
			{
				return true;
			}

			return IsUnitCarryallV2(pUnit);
		}

		bool IsCarryallAircraftV2(const AircraftTypeClass* pAir) noexcept
		{
			if (!pAir)
				return false;

			if (pAir->Carryall)
				return true;

			auto const pExt = TechnoTypeExt::TryFetch(pAir);
			return pExt && pExt->Carryall;
		}

		bool IsAirTransportV2(const AircraftTypeClass* pAir) noexcept
		{
			if (!pAir || IsCarryallAircraftV2(pAir))
				return false;

			return pAir->Passengers >= 3 && !pAir->OpenTopped
				&& !NeuralAIv1Muscles::HasNoManualTransportTags(pAir);
		}

		int GetFerrySizeLimitBucketV2(const TechnoTypeClass* pType) noexcept
		{
			if (!pType || pType->SizeLimit <= 0)
				return 15;

			return std::clamp(static_cast<int>(pType->SizeLimit), 1, 15);
		}

		bool IsSubterraneanTransportUnitV2(const UnitTypeClass* pUnit) noexcept
		{
			return pUnit
				&& !pUnit->Naval
				&& pUnit->MovementZone == MovementZone::Subterrannean
				&& NeuralAIv1Muscles::IsWaterOrAirPassengerTransportTypeForV2(pUnit);
		}

		bool IsFlyingWaveTransportV2(const TechnoTypeClass* pType) noexcept
		{
			if (!pType)
				return false;

			if (pType->WhatAmI() == AbstractType::AircraftType)
				return IsAirTransportV2(static_cast<const AircraftTypeClass*>(pType));

			if (pType->WhatAmI() == AbstractType::UnitType)
			{
				auto const pUnit = static_cast<const UnitTypeClass*>(pType);

				if (IsUnitCarryallV2(pUnit) || !NeuralAIv1Muscles::IsWaterOrAirPassengerTransportTypeForV2(pUnit))
					return false;

				return pUnit->JumpJet
					|| pUnit->ConsideredAircraft
					|| pUnit->SpeedType == SpeedType::Winged
					|| pUnit->MovementZone == MovementZone::Fly;
			}

			return false;
		}

		bool IsBaseDeployerUnitV2(const UnitTypeClass* pUnit) noexcept
		{
			if (!pUnit || !pUnit->DeploysInto || pUnit->DeploysInto->ConstructionYard
				|| pUnit->Harvester || pUnit->ResourceGatherer || pUnit->Weeder
				|| pUnit->Enslaves != nullptr || pUnit->DeploysInto->Insignificant
				|| pUnit->DeploysInto->InvisibleInGame)
			{
				return false;
			}

			const auto* pW0 = pUnit->GetWeapon(0, false).WeaponType;
			const auto* pW1 = pUnit->GetWeapon(1, false).WeaponType;
			const bool hasWeapon = IsRealOffensiveWeaponV2(pW0) || IsRealOffensiveWeaponV2(pW1);
			return !hasWeapon;
		}

		bool IsWaterBuildingDeployerV2(const UnitTypeClass* pUnit) noexcept
		{
			if (!IsBaseDeployerUnitV2(pUnit))
				return false;

			auto const pDepBld = pUnit->DeploysInto;
			return pDepBld && (pDepBld->Naval
				|| pDepBld->SpeedType == SpeedType::Float
				|| pDepBld->MovementZone == MovementZone::Water);
		}

		// Generic INI-driven detector for pure tracking/recon limpet drones (IsLimpetDrone=yes /
		// DeploysInto->IsLimpetMine=yes, e.g. LIMPET/NLIMPET): unarmed reconnaissance units only
		// useful against active enemy Gap Generators or Shroud-Regrows / Eternal Darkness modes.
		bool IsLimpetTrackingDroneV2(const UnitTypeClass* pUnit) noexcept
		{
			if (!pUnit || !CCINIClass::INI_Rules)
				return false;

			if (CCINIClass::INI_Rules->ReadBool(pUnit->ID, "IsLimpetDrone", false))
				return true;

			if (pUnit->DeploysInto && CCINIClass::INI_Rules->ReadBool(pUnit->DeploysInto->ID, "IsLimpetMine", false))
				return true;

			return false;
		}

		// Generic INI-driven long-range ground siege artillery detector (e.g. V3, AHOWI, JUGG,
		// ART2, BEAMARTILLERY, SREF, TELE, ROBOTBASILISK): excludes naval ships, aircraft/flyers,
		// transports, harvesters, and unarmed base deployers while including deployable artillery.
		bool IsLongRangeGroundArtilleryV2(const UnitTypeClass* pUnit) noexcept
		{
			if (!pUnit || pUnit->Naval || pUnit->Harvester || pUnit->ResourceGatherer || pUnit->Weeder
				|| pUnit->Enslaves != nullptr || IsBaseDeployerUnitV2(pUnit)
				|| (pUnit->DeploysInto && pUnit->DeploysInto->ConstructionYard)
				|| IsTransportUnitV2(pUnit) || IsUnitCarryallV2(pUnit)
				|| pUnit->ConsideredAircraft || pUnit->BalloonHover || pUnit->JumpJet
				|| pUnit->MovementZone == MovementZone::Fly)
			{
				return false;
			}

			for (int i = 0; i < 2; ++i)
			{
				auto const* const pW = pUnit->GetWeapon(i, false).WeaponType;

				if (!pW)
					continue;

				const bool hitsGround = !pW->Projectile || pW->Projectile->AG;

				if (!hitsGround)
					continue;

				if (pW->Spawner || pW->Range >= 10 * Unsorted::LeptonsPerCell
					|| (pUnit->Category == Category::LRFS && pW->Range >= 8 * Unsorted::LeptonsPerCell))
				{
					if (pW->Spawner || IsRealOffensiveWeaponV2(pW)
						|| (pW->Warhead && pW->Warhead->IsLocomotor))
					{
						return true;
					}
				}
			}

			return false;
		}

		// Generic INI-driven non-naval hover/amphibious combat vehicle detector (e.g. TSHVR, SHATTERER):
		// self-water-crossing assault vehicles that can raid/flank directly across water on mixed/island maps.
		bool IsHoverOrAmphibCombatVehV2(const UnitTypeClass* pUnit) noexcept
		{
			if (!pUnit || pUnit->Naval || pUnit->Harvester || pUnit->ResourceGatherer || pUnit->Weeder
				|| pUnit->Enslaves != nullptr || IsBaseDeployerUnitV2(pUnit)
				|| (pUnit->DeploysInto && pUnit->DeploysInto->ConstructionYard)
				|| IsTransportUnitV2(pUnit) || IsUnitCarryallV2(pUnit)
				|| pUnit->ConsideredAircraft || pUnit->BalloonHover || pUnit->JumpJet
				|| pUnit->MovementZone == MovementZone::Fly)
			{
				return false;
			}

			const bool waterCapableHoverOrAmphib = pUnit->SpeedType == SpeedType::Hover
				|| pUnit->SpeedType == SpeedType::Amphibious
				|| pUnit->MovementZone == MovementZone::Amphibious
				|| pUnit->MovementZone == MovementZone::AmphibiousCrusher
				|| pUnit->MovementZone == MovementZone::AmphibiousDestroyer;

			if (!waterCapableHoverOrAmphib)
				return false;

			for (int i = 0; i < 2; ++i)
			{
				const WeaponTypeClass* const pW = pUnit->GetWeapon(i, false).WeaponType;

				if (pW && !pW->NeverUse && !pW->Camera && !pW->Suicide
					&& (pW->Spawner || GetEffectiveWeaponDamageV2(pW) > 1))
				{
					return true;
				}
			}

			return false;
		}

		// Generic INI-driven ground stealth combat vehicle detector (e.g. TSSTNK, AVATAR5..8, or any
		// mod's Cloakable non-naval combat vehicle): excludes harvesters, deployers, transports, and flyers.
		bool IsGroundStealthCombatVehV2(const UnitTypeClass* pUnit) noexcept
		{
			if (!pUnit || !pUnit->Cloakable || pUnit->Naval
				|| pUnit->Harvester || pUnit->ResourceGatherer || pUnit->Weeder
				|| pUnit->Enslaves != nullptr || IsBaseDeployerUnitV2(pUnit)
				|| (pUnit->DeploysInto && pUnit->DeploysInto->ConstructionYard)
				|| IsTransportUnitV2(pUnit) || IsUnitCarryallV2(pUnit)
				|| pUnit->ConsideredAircraft || pUnit->BalloonHover || pUnit->JumpJet
				|| pUnit->MovementZone == MovementZone::Fly)
			{
				return false;
			}

			for (int i = 0; i < 2; ++i)
			{
				auto const* const pW = pUnit->GetWeapon(i, false).WeaponType;

				if (!pW || pW->Suicide)
					continue;

				if (pW->Spawner || IsRealOffensiveWeaponV2(pW))
					return true;
			}

			return false;
		}

		bool CanInfantryCrossWaterSelfV2(const InfantryTypeClass* pInf) noexcept
		{
			if (!pInf)
				return false;

			return pInf->JumpJet
				|| pInf->ConsideredAircraft
				|| pInf->BalloonHover
				|| pInf->SpeedType == SpeedType::Amphibious
				|| pInf->SpeedType == SpeedType::Hover
				|| pInf->SpeedType == SpeedType::Float
				|| pInf->SpeedType == SpeedType::Winged
				|| pInf->MovementZone == MovementZone::Amphibious
				|| pInf->MovementZone == MovementZone::AmphibiousCrusher
				|| pInf->MovementZone == MovementZone::AmphibiousDestroyer
				|| pInf->MovementZone == MovementZone::Fly
				|| pInf->MovementZone == MovementZone::Water
				|| pInf->MovementZone == MovementZone::Subterrannean
				|| pInf->Locomotor == LocomotionClass::CLSIDs::Jumpjet
				|| pInf->Locomotor == LocomotionClass::CLSIDs::Fly
				|| pInf->Locomotor == LocomotionClass::CLSIDs::Hover
				|| pInf->Locomotor == LocomotionClass::CLSIDs::Tunnel
				|| pInf->Locomotor == LocomotionClass::CLSIDs::Teleport;
		}

		bool CanVehicleCrossWaterSelfV2(const UnitTypeClass* pUnit) noexcept
		{
			if (!pUnit)
				return false;

			return pUnit->JumpJet
				|| pUnit->ConsideredAircraft
				|| pUnit->BalloonHover
				|| pUnit->SpeedType == SpeedType::Hover
				|| pUnit->SpeedType == SpeedType::Amphibious
				|| pUnit->SpeedType == SpeedType::Float
				|| pUnit->SpeedType == SpeedType::Winged
				|| pUnit->MovementZone == MovementZone::Amphibious
				|| pUnit->MovementZone == MovementZone::AmphibiousCrusher
				|| pUnit->MovementZone == MovementZone::AmphibiousDestroyer
				|| pUnit->MovementZone == MovementZone::Fly
				|| pUnit->MovementZone == MovementZone::Water
				|| pUnit->MovementZone == MovementZone::Subterrannean
				|| pUnit->Locomotor == LocomotionClass::CLSIDs::Hover
				|| pUnit->Locomotor == LocomotionClass::CLSIDs::Jumpjet
				|| pUnit->Locomotor == LocomotionClass::CLSIDs::Fly
				|| pUnit->Locomotor == LocomotionClass::CLSIDs::Tunnel
				|| pUnit->Locomotor == LocomotionClass::CLSIDs::Teleport;
		}

		bool IsArmedNavalUnitV2(const UnitTypeClass* pUnit) noexcept
		{
			if (!pUnit)
				return false;

			for (int slot = 0; slot < 2; ++slot)
			{
				const WeaponTypeClass* const pW = pUnit->GetWeapon(slot, false).WeaponType;

				if (!pW)
					continue;

				if (pW->Spawner || IsRealOffensiveWeaponV2(pW))
					return true;
			}

			return false;
		}

		bool IsRepairOrUnarmedSupportUnitV2(const UnitTypeClass* pUnit) noexcept
		{
			if (!pUnit || pUnit->Harvester || pUnit->ResourceGatherer || pUnit->Weeder
				|| pUnit->Enslaves != nullptr
				|| pUnit->DeploysInto != nullptr
				|| pUnit->Spawns != nullptr
				|| pUnit->OpenTopped
				|| IsTransportUnitV2(pUnit))
			{
				return false;
			}

			for (int i = 0; i < 2; ++i)
			{
				auto const* const pWep = pUnit->GetWeapon(i, false).WeaponType;

				if (IsRealOffensiveWeaponV2(pWep))
					return false;
			}

			return true;
		}

		bool IsParasiteOrSuicideUnitV2(const UnitTypeClass* pUnit) noexcept
		{
			if (!pUnit)
				return false;

			auto const* const pWep = pUnit->GetWeapon(0, false).WeaponType;

			if (!pWep)
				return false;

			if (IsWeaponSuicideOrFeedbackV2(pWep))
				return true;

			return pWep->Warhead && pWep->Warhead->Parasite;
		}

		bool IsMindControlUnitV2(const UnitTypeClass* pUnit) noexcept
		{
			if (!pUnit)
				return false;

			auto const* const pWep = pUnit->GetWeapon(0, false).WeaponType;
			return pWep && pWep->Warhead && (pWep->Warhead->MindControl || pWep->Warhead->Psychedelic);
		}

		uint32_t CandidateFactionBucketV2(const V2CandEntry& e) noexcept
		{
			if (e.OwnsNativeSide || !e.Type)
				return 0u;

			const DWORD owners = e.Type->GetOwners();

			if (owners == 0u)
				return 0xFFFFFFFFu;

			return static_cast<uint32_t>(owners & (~owners + 1u));
		}

		bool IsAmphibiousLandCapableNavalV2(const UnitTypeClass* pUnit) noexcept
		{
			if (!pUnit || !pUnit->Naval)
				return false;

			return pUnit->SpeedType == SpeedType::Amphibious
				|| pUnit->SpeedType == SpeedType::Hover
				|| pUnit->MovementZone == MovementZone::Amphibious
				|| pUnit->MovementZone == MovementZone::AmphibiousCrusher
				|| pUnit->MovementZone == MovementZone::AmphibiousDestroyer;
		}

		int GetLandBombardRangeCellsV2(const UnitTypeClass* pUnit) noexcept
		{
			if (!pUnit || pUnit->LandTargeting == LandTargetingType::Land_Not_OK)
				return 0;

			int bestRangeCells = 0;

			const NavalTargetingType nt = pUnit->NavalTargeting;

			for (int slot = 0; slot < 2; ++slot)
			{
				if (pUnit->LandTargeting == LandTargetingType::Land_Secondary && slot == 0)
					continue;

				// Slot 1 reserved by NavalTargeting for underwater/organic-only targets (e.g. DEST ASWLauncher,
				// SQD SquidPunch) never bombards land targets. Naval_Primary (7, e.g. BSUB) reserves slot 0
				// for naval/underwater targets and leaves slot 1 (CruiseLauncher) for Land_Secondary bombardment.
				if (slot == 1 && (nt == NavalTargetingType::Underwater_Secondary
					|| nt == NavalTargetingType::Organic_Secondary))
				{
					continue;
				}

				const WeaponTypeClass* const pW = pUnit->GetWeapon(slot, false).WeaponType;

				if (!pW)
					continue;

				if (pW->Spawner)
				{
					if (!pUnit->Spawns
						|| pUnit->Spawns->LandTargeting == LandTargetingType::Land_Not_OK
						|| pUnit->Spawns->NavalTargeting == NavalTargetingType::Underwater_Only)
					{
						continue;
					}

					const int cells = std::max(0, pW->Range / Unsorted::LeptonsPerCell);

					if (cells > bestRangeCells)
						bestRangeCells = cells;

					continue;
				}

				if (GetEffectiveWeaponDamageV2(pW) <= 0)
					continue;

				if (pW->Projectile && !pW->Projectile->AG && pW->Projectile->AA)
					continue;

				if (pW->Projectile && pW->Projectile->Level)
					continue;

				const int cells = std::max(0, pW->Range / Unsorted::LeptonsPerCell);

				if (cells > bestRangeCells)
					bestRangeCells = cells;
			}

			return bestRangeCells;
		}

		bool CanUnitHitUnderwaterV2(const TechnoTypeClass* pType) noexcept
		{
			if (!pType)
				return false;

			const NavalTargetingType nt = pType->NavalTargeting;

			if (nt == NavalTargetingType::Underwater_Never || nt == NavalTargetingType::Naval_None)
				return false;

			auto const slotArmed = [pType](int slot) noexcept -> bool
			{
				const WeaponTypeClass* const pW = pType->GetWeapon(slot, false).WeaponType;
				return pW && (GetEffectiveWeaponDamageV2(pW) > 0 || pW->Spawner);
			};

			switch (nt)
			{
			case NavalTargetingType::Underwater_Secondary:
			case NavalTargetingType::Organic_Secondary:
				return slotArmed(1);

			case NavalTargetingType::SEAL_Special:
			{
				if (slotArmed(1))
					return true;

				const auto* const pInf = (pType->WhatAmI() == AbstractType::InfantryType)
					? static_cast<const InfantryTypeClass*>(pType)
					: nullptr;
				return pInf != nullptr && pInf->C4;
			}

			case NavalTargetingType::Naval_Primary:
				return slotArmed(0);

			case NavalTargetingType::Underwater_Only:
			case NavalTargetingType::Naval_All:
				return slotArmed(0) || slotArmed(1);

			default:
				return false;
			}
		}

		bool IsDirectAntiShipWarshipV2(const UnitTypeClass* pUnit) noexcept
		{
			if (!pUnit || !pUnit->Naval || IsTransportUnitV2(pUnit) || pUnit->DeploysInto)
				return false;

			const NavalTargetingType nt = pUnit->NavalTargeting;

			if (nt == NavalTargetingType::Naval_None || nt == NavalTargetingType::Underwater_Only)
				return false;

			for (int slot = 0; slot < 2; ++slot)
			{
				if ((nt == NavalTargetingType::Underwater_Secondary
						|| nt == NavalTargetingType::Organic_Secondary
						|| nt == NavalTargetingType::Naval_Primary)
					&& slot == 1)
				{
					continue;
				}

				const WeaponTypeClass* const pW = pUnit->GetWeapon(slot, false).WeaponType;

				if (!pW || pW->Spawner || GetEffectiveWeaponDamageV2(pW) <= 1)
					continue;

				if (pW->Projectile && pW->Projectile->AA && !pW->Projectile->AG)
					continue;

				return true;
			}

			return false;
		}

		bool IsSurfaceNavalSiegeShipV2(const UnitTypeClass* pUnit) noexcept
		{
			if (!pUnit || !pUnit->Naval || pUnit->Underwater || pUnit->Insignificant
				|| pUnit->Immune || IsTransportUnitV2(pUnit) || pUnit->DeploysInto)
			{
				return false;
			}

			const WeaponTypeClass* const pPrimary = pUnit->GetWeapon(0, false).WeaponType;

			if (pUnit->Spawns != nullptr && pPrimary && pPrimary->Spawner)
				return true;

			if (pUnit->LandTargeting == LandTargetingType::Land_Not_OK)
				return false;

			for (int slot = 0; slot < 2; ++slot)
			{
				if (pUnit->LandTargeting == LandTargetingType::Land_Secondary && slot == 0)
					continue;

				const WeaponTypeClass* const pW = pUnit->GetWeapon(slot, false).WeaponType;

				if (!pW || GetEffectiveWeaponDamageV2(pW) <= 1)
					continue;

				if (pW->Projectile && pW->Projectile->AA && !pW->Projectile->AG)
					continue;

				if (pW->Range >= 10 * Unsorted::LeptonsPerCell)
					return true;
			}

			return false;
		}

		bool CanAircraftAttackSurfaceV2(const AircraftTypeClass* pAir) noexcept
		{
			if (!pAir || IsCarryallAircraftV2(pAir) || IsAirTransportV2(pAir))
				return false;

			for (int slot = 0; slot < 2; ++slot)
			{
				const WeaponTypeClass* const pW = pAir->GetWeapon(slot, false).WeaponType;

				if (!pW || (GetEffectiveWeaponDamageV2(pW) <= 0 && !pW->Spawner))
					continue;

				if (pW->Projectile && pW->Projectile->AA && !pW->Projectile->AG)
					continue;

				return true;
			}

			return false;
		}

		bool IsAmphibiousAntiSubV2(const TechnoTypeClass* pType) noexcept
		{
			if (!pType || !CanUnitHitUnderwaterV2(pType))
				return false;

			const bool amphibMove = pType->SpeedType == SpeedType::Amphibious
				|| pType->SpeedType == SpeedType::Hover
				|| pType->MovementZone == MovementZone::Amphibious
				|| pType->MovementZone == MovementZone::AmphibiousDestroyer
				|| pType->MovementZone == MovementZone::AmphibiousCrusher;

			if (!amphibMove)
				return false;

			if (!pType->Naval)
				return true;

			const auto* const pUnit = (pType->WhatAmI() == AbstractType::UnitType)
				? static_cast<const UnitTypeClass*>(pType)
				: nullptr;
			return pUnit != nullptr && IsAmphibiousLandCapableNavalV2(pUnit);
		}

		bool CanUnitShootAirV2(const TechnoTypeClass* pUnit) noexcept
		{
			if (!pUnit)
				return false;

			for (int slot = 0; slot < 2; ++slot)
			{
				const WeaponTypeClass* const pW = pUnit->GetWeapon(slot, false).WeaponType;

				if (GetEffectiveWeaponDamageV2(pW) > 0 && pW->Projectile && pW->Projectile->AA)
					return true;
			}

			return false;
		}

		int IntegerSqrtFloorV2(int n) noexcept
		{
			if (n <= 0)
				return 0;

			int r = 0;

			while ((r + 1) * (r + 1) <= n)
				++r;

			return r;
		}

		int GetWaterZoneNearCellV2(CellStruct cell, int radius) noexcept
		{
			if (cell == CellStruct::Empty)
				return -1;

			if (MapClass::Instance.CoordinatesLegal(cell))
			{
				const int z0 = MapClass::Instance.GetMovementZoneType(cell, MovementZone::Water, false);

				if (z0 > 1)
					return z0;
			}

			for (int r = 1; r <= radius; ++r)
			{
				for (int dy = -r; dy <= r; ++dy)
				{
					for (int dx = -r; dx <= r; ++dx)
					{
						if (std::abs(dx) != r && std::abs(dy) != r)
							continue;

						const CellStruct cand { static_cast<short>(cell.X + dx), static_cast<short>(cell.Y + dy) };

						if (!MapClass::Instance.CoordinatesLegal(cand))
							continue;

						const int z = MapClass::Instance.GetMovementZoneType(cand, MovementZone::Water, false);

						if (z > 1)
							return z;
					}
				}
			}

			return -1;
		}

		bool IsZoneInListV2(const std::vector<int>& zones, int z) noexcept
		{
			return z > 1 && std::find(zones.begin(), zones.end(), z) != zones.end();
		}

		void AddUniqueZoneV2(std::vector<int>& zones, int z) noexcept
		{
			if (z > 1 && std::find(zones.begin(), zones.end(), z) == zones.end())
				zones.push_back(z);
		}

		bool IsUnbuiltCrossFactionUnlockOrMissingMcvV2(HouseClass* pHouse, const V2CandEntry& e) noexcept
		{
			if (!pHouse || !e.Type)
				return false;

			if (e.Type->WhatAmI() == AbstractType::BuildingType)
			{
				auto const pBld = const_cast<BuildingTypeClass*>(static_cast<const BuildingTypeClass*>(e.Type));

				// Keep legal resource-generating & economy-multiplier structures (ProduceCash, Phobos
				// ResourceProductions, OrePurifier, FactoryPlant) visible in Q0 (never forced).
				if (IsEcoBoosterBuildingV2(pBld))
				{
					const int owned = BuildingTypeExt::CountOwnedNowWithDeployOrUpgrade(pBld, pHouse);
					const int visLimit = HasResourceProductionV2(pBld) ? 10 : 1;

					if (owned < visLimit)
						return true;
				}

				// Always protect unbuilt native Radar, Tech Centers / Battle Labs, and coverage
				// support (Gap / Stealth Generators up to 2 copies) in Q0 so they are never
				// truncated out by Cost DESC or by captured cross-faction buildings.
				if (e.OwnsNativeSide)
				{
					const int owned = BuildingTypeExt::CountOwnedNowWithDeployOrUpgrade(pBld, pHouse);

					if ((pBld->Radar || IsPassiveTechBuildingV2(pBld)) && owned == 0)
						return true;

					if (IsCoverageSupportStructV2(pBld) && owned < 2)
						return true;

					return false;
				}

				const bool isUnlock = pBld->Factory != AbstractType::None
					|| pBld->UnitRepair
					|| pBld->HasSuperWeapon()
					|| IsPassiveTechBuildingV2(pBld)
					|| IsUniqueUtilityBuildingV2(pBld)
					|| IsCoverageSupportStructV2(pBld);

				return isUnlock && BuildingTypeExt::CountOwnedNowWithDeployOrUpgrade(pBld, pHouse) == 0;
			}

			if (e.Type->WhatAmI() == AbstractType::UnitType)
			{
				auto const pUnit = static_cast<const UnitTypeClass*>(e.Type);

				// Keep any legal MCV visible in Q2 so the neural net always sees the expansion/backup
				// MCV option without truncation (never forced; only needSoleMcv when ConYards==0).
				if (pUnit->DeploysInto && pUnit->DeploysInto->ConstructionYard)
					return true;
			}

			return false;
		}

		struct WaveFerryContextV2
		{
			std::array<int, 16> OwnedByLimit {};
			std::array<int, 16> IdleByLimit {};
			std::array<int, 16> IdleNonNavalByLimit {};
			std::array<int, 16> SeatsByLimit {};
			std::array<int, 16> WaitingInOpBySize {};
			const std::vector<const TechnoTypeClass*>* CrossingNeedTypes { nullptr };
			const std::vector<int>* MissingPrereqBlds { nullptr };
			int OwnedWaterSurfaceTrans { 0 };
			int OwnedAirTransports { 0 };
			int OwnedSubTransports { 0 };
			int OwnedCombatInf { 0 };
			int Money { 0 };
			int IdleWaterAirTransTotal { 0 };
			int OwnedHeavyFerrySeats { 0 };
			int WaitingWaterTotalSize { 0 };
			int MaxWaitingWaterUnitSize { 0 };
			int ReqSizeLimit { 1 };
			int CrossingSurfaceDanger { 0 };
			int CrossingAirDanger { 0 };
			int OwnedHarvesters { 0 };
			int MaxHarvs { 2 };
			int WantedWaveFerries { 0 };
			bool MapNeedsWaterTransport { false };
			bool HasActiveWaterCrossingNeed { false };
			bool HasBuildableHeavyFerry { false };
			bool HasBuildableAirOrSubForReq { false };
			bool HasBuildableSurfaceOrSubForReq { false };
			bool NeedFirstShipyard { false };
			bool ProtectBeachheadShipyard { false };
			bool ProtectBankWarFactory { false };
			bool ProtectBankBarracks { false };
			bool CounterFleetPriority { false };
		};

		bool IsCandInTypeListV2(const std::vector<const TechnoTypeClass*>* pList, const TechnoTypeClass* pType) noexcept
		{
			if (!pList || !pType)
				return false;

			return std::find(pList->begin(), pList->end(), pType) != pList->end();
		}

		bool IsIdxInIntListV2(const std::vector<int>* pList, int idx) noexcept
		{
			if (!pList || idx < 0)
				return false;

			return std::find(pList->begin(), pList->end(), idx) != pList->end();
		}

		// Evaluates per-modality standby floors, on-demand wave shuttle scaling, and danger-aware modality pivots
		bool AllowWaveTransportCandidateV2(HouseClass* pHouse, const TechnoTypeClass* pCandType,
			const WaveFerryContextV2& ctx) noexcept
		{
			if (!pHouse || !pCandType)
				return false;

			const bool isAirCand = IsFlyingWaveTransportV2(pCandType);
			const auto* const pCandUnit = (pCandType->WhatAmI() == AbstractType::UnitType)
				? static_cast<const UnitTypeClass*>(pCandType)
				: nullptr;
			const bool isNavalSurfaceCand = pCandUnit != nullptr && pCandUnit->Naval;
			const bool isSubCand = pCandUnit != nullptr && IsSubterraneanTransportUnitV2(pCandUnit);

			if (!ctx.MapNeedsWaterTransport && !ctx.HasActiveWaterCrossingNeed)
			{
				if (isSubCand)
				{
					if (ctx.OwnedCombatInf < 4)
						return false;

					const int maxLandSubTrans = (ctx.Money >= 6000 && ctx.OwnedCombatInf >= 6) ? 2 : 1;
					return ctx.OwnedSubTransports < maxLandSubTrans;
				}

				return isAirCand ? (ctx.OwnedAirTransports < 1) : (ctx.OwnedWaterSurfaceTrans < 1);
			}

			const int totalWaterAir = ctx.OwnedWaterSurfaceTrans + ctx.OwnedAirTransports;
			const int maxTotalWaterAir = std::max(12, ctx.WantedWaveFerries);

			if (totalWaterAir >= maxTotalWaterAir)
				return false;

			const int candDangerPenalty = NeuralAIv1Muscles::GetOpCrossingDangerPenaltyForV2(pHouse, pCandType);
			const bool highSeaDanger = ctx.CrossingSurfaceDanger >= 600
				&& ctx.CrossingAirDanger * 2 < ctx.CrossingSurfaceDanger
				&& ctx.HasBuildableAirOrSubForReq;
			const bool highAirDanger = ctx.CrossingAirDanger >= 600
				&& ctx.CrossingSurfaceDanger * 2 < ctx.CrossingAirDanger
				&& ctx.HasBuildableSurfaceOrSubForReq;

			if (highSeaDanger && (isNavalSurfaceCand || (!isAirCand && candDangerPenalty > 0)))
			{
				const int navalDangerCap = std::min(2, std::max(1, ctx.OwnedWaterSurfaceTrans));

				if (ctx.OwnedWaterSurfaceTrans >= navalDangerCap)
					return false;
			}

			if (highAirDanger && isAirCand && candDangerPenalty > 0)
			{
				if (ctx.OwnedAirTransports >= 1)
					return false;
			}

			const int candLimit = GetFerrySizeLimitBucketV2(pCandType);
			const int startLim = (candLimit >= ctx.ReqSizeLimit)
				? std::min(candLimit, ctx.ReqSizeLimit)
				: 1;
			int capableOwned = 0;
			int capableIdle = 0;
			int nonNavalCapableIdle = 0;
			int capableSeats = 0;

			for (int lim = startLim; lim <= 15; ++lim)
			{
				capableOwned += ctx.OwnedByLimit[static_cast<size_t>(lim)];
				capableIdle += ctx.IdleByLimit[static_cast<size_t>(lim)];
				nonNavalCapableIdle += ctx.IdleNonNavalByLimit[static_cast<size_t>(lim)];
				capableSeats += ctx.SeatsByLimit[static_cast<size_t>(lim)];
			}

			const bool isCandNeeded = IsCandInTypeListV2(ctx.CrossingNeedTypes, pCandType);
			const bool needArmadaScale = ctx.WantedWaveFerries > totalWaterAir
				&& (ctx.IdleWaterAirTransTotal < 2 || totalWaterAir * 2 < ctx.WantedWaveFerries);
			const bool hasWaveDemand = ctx.WaitingWaterTotalSize > 0
				|| isCandNeeded
				|| needArmadaScale;
			const int modalityOwned = isAirCand ? ctx.OwnedAirTransports : ctx.OwnedWaterSurfaceTrans;
			const bool needFirstHeavy = ctx.MapNeedsWaterTransport && ctx.OwnedHeavyFerrySeats == 0 && candLimit >= 3;

			if (!hasWaveDemand)
			{
				const bool holdLightForHeavy = ctx.MapNeedsWaterTransport
					&& candLimit < 3
					&& ctx.OwnedHeavyFerrySeats == 0
					&& ctx.HasBuildableHeavyFerry;
				const int standbyCap = holdLightForHeavy ? 1 : 2;

				return modalityOwned < standbyCap || needFirstHeavy;
			}

			const int activeModalityCap = isAirCand
				? std::clamp(ctx.WantedWaveFerries / 2, 6, 10)
				: std::clamp(ctx.WantedWaveFerries, 10, 14);

			if (modalityOwned >= activeModalityCap)
				return false;

			if (candLimit < ctx.ReqSizeLimit)
			{
				bool smallerWaitingWithoutIdle = false;

				for (int s = 1; s <= candLimit; ++s)
				{
					if (ctx.WaitingInOpBySize[static_cast<size_t>(s)] <= 0)
						continue;

					int idleForS = 0;

					for (int lim = s; lim <= 15; ++lim)
						idleForS += ctx.IdleByLimit[static_cast<size_t>(lim)];

					if (idleForS == 0)
					{
						smallerWaitingWithoutIdle = true;
						break;
					}
				}

				const int effSmallIdle = isNavalSurfaceCand ? capableIdle : nonNavalCapableIdle;

				if (!smallerWaitingWithoutIdle && isCandNeeded && effSmallIdle == 0)
					smallerWaitingWithoutIdle = true;

				if (!smallerWaitingWithoutIdle)
					return modalityOwned < 2;

				return true;
			}

			if (needFirstHeavy)
				return true;

			const int effIdle = (!isNavalSurfaceCand && isCandNeeded) ? nonNavalCapableIdle : capableIdle;

			return capableOwned == 0 || effIdle == 0 || capableSeats < ctx.WaitingWaterTotalSize
				|| (ctx.WantedWaveFerries > totalWaterAir
					&& (effIdle < 2 || totalWaterAir * 2 < ctx.WantedWaveFerries));
		}

		bool IsPass2ProtectedCandidateV2(HouseClass* pHouse, const V2CandEntry& e,
			const WaveFerryContextV2* pFerryCtx) noexcept
		{
			if (IsUnbuiltCrossFactionUnlockOrMissingMcvV2(pHouse, e))
				return true;

			if (!pHouse || !e.Type || !pFerryCtx)
				return false;

			if (e.Type->WhatAmI() == AbstractType::BuildingType)
			{
				auto const* const pBld = static_cast<const BuildingTypeClass*>(e.Type);

				if (IsIdxInIntListV2(pFerryCtx->MissingPrereqBlds, pBld->ArrayIndex))
					return true;

				if ((pFerryCtx->NeedFirstShipyard || pFerryCtx->ProtectBeachheadShipyard)
					&& FactoryCapCategoryV2(pBld) == 2)
				{
					return true;
				}

				if (pFerryCtx->ProtectBankWarFactory && FactoryCapCategoryV2(pBld) == 1)
					return true;

				if (pFerryCtx->ProtectBankBarracks && FactoryCapCategoryV2(pBld) == 0)
					return true;

				return false;
			}

			if (pFerryCtx->CounterFleetPriority && e.Type->WhatAmI() == AbstractType::UnitType)
			{
				auto const* const pUnit = static_cast<const UnitTypeClass*>(e.Type);

				if (pUnit->Naval && !IsTransportUnitV2(pUnit) && !pUnit->DeploysInto && IsArmedNavalUnitV2(pUnit))
					return true;
			}

			bool isWaveTransport = false;

			if (e.Type->WhatAmI() == AbstractType::UnitType)
			{
				auto const* const pUnit = static_cast<const UnitTypeClass*>(e.Type);
				isWaveTransport = !IsUnitCarryallV2(pUnit)
					&& IsTransportUnitV2(pUnit)
					&& NeuralAIv1Muscles::IsWaterOrAirPassengerTransportTypeForV2(pUnit);
			}
			else if (e.Type->WhatAmI() == AbstractType::AircraftType)
			{
				auto const* const pAir = static_cast<const AircraftTypeClass*>(e.Type);
				isWaveTransport = IsAirTransportV2(pAir);
			}

			if (!isWaveTransport)
				return false;

			if (IsCandInTypeListV2(pFerryCtx->CrossingNeedTypes, e.Type))
				return true;

			const int totalWaterAirTransports = pFerryCtx->OwnedWaterSurfaceTrans + pFerryCtx->OwnedAirTransports;
			const int candLimit = GetFerrySizeLimitBucketV2(e.Type);

			if (pFerryCtx->MapNeedsWaterTransport
				&& (totalWaterAirTransports < 2 || (candLimit >= 3 && pFerryCtx->OwnedHeavyFerrySeats == 0)))
			{
				return true;
			}

			const int startLim = (candLimit >= pFerryCtx->ReqSizeLimit)
				? std::min(candLimit, pFerryCtx->ReqSizeLimit)
				: 1;
			int totalCapableSeats = 0;

			for (int lim = startLim; lim <= 15; ++lim)
				totalCapableSeats += pFerryCtx->SeatsByLimit[static_cast<size_t>(lim)];

			if (candLimit >= pFerryCtx->ReqSizeLimit && pFerryCtx->WaitingWaterTotalSize > totalCapableSeats)
				return true;

			return false;
		}

		// Cheapest legal transport able to seat a waiting colonization MCV of size mcvSize (-1 when none).
		int16_t PickMcvFerryCandidateV2(const std::vector<V2CandEntry>& legal, int mcvSize) noexcept
		{
			int16_t bestIdx = -1;
			int bestCost = INT32_MAX;

			for (auto const& e : legal)
			{
				if (!e.Type || e.EngineTypeIdx < 0 || e.Type->WhatAmI() != AbstractType::UnitType)
					continue;

				auto const* const pUnit = static_cast<const UnitTypeClass*>(e.Type);
				const bool carryall = IsUnitCarryallV2(pUnit);
				const bool bigFerry = !carryall
					&& IsTransportUnitV2(pUnit)
					&& !pUnit->OpenTopped
					&& NeuralAIv1Muscles::IsWaterOrAirPassengerTransportTypeForV2(pUnit)
					&& GetFerrySizeLimitBucketV2(pUnit) >= mcvSize
					&& static_cast<int>(pUnit->Passengers) >= mcvSize;

				if (!carryall && !bigFerry)
					continue;

				if (bestIdx < 0 || e.Cost < bestCost || (e.Cost == bestCost && e.EngineTypeIdx < bestIdx))
				{
					bestCost = e.Cost;
					bestIdx = e.EngineTypeIdx;
				}
			}

			return bestIdx;
		}

		// Best affordable legal wave transport in a queue (preferring SizeLimit >= reqSizeLimit, then cheapest).
		int16_t PickWaveFerryCandidateV2(const std::vector<V2CandEntry>& legal, int reqSizeLimit,
			int money, bool allowSurface, bool hasActiveIncome = false) noexcept
		{
			int16_t bestIdx = -1;
			bool bestMeetsSize = false;
			int bestCost = INT32_MAX;

			for (auto const& e : legal)
			{
				if (!e.Type || e.EngineTypeIdx < 0)
					continue;

				if ((!hasActiveIncome && e.Cost > money)
					|| (hasActiveIncome && money < std::min(e.Cost, 250)))
				{
					continue;
				}

				bool isWaveFerry = false;
				bool isAirOrSub = false;

				if (e.Type->WhatAmI() == AbstractType::UnitType)
				{
					auto const* const pUnit = static_cast<const UnitTypeClass*>(e.Type);

					if (!IsUnitCarryallV2(pUnit)
						&& IsTransportUnitV2(pUnit)
						&& NeuralAIv1Muscles::IsWaterOrAirPassengerTransportTypeForV2(pUnit))
					{
						isWaveFerry = true;
						isAirOrSub = IsFlyingWaveTransportV2(pUnit) || IsSubterraneanTransportUnitV2(pUnit);
					}
				}
				else if (e.Type->WhatAmI() == AbstractType::AircraftType)
				{
					auto const* const pAir = static_cast<const AircraftTypeClass*>(e.Type);

					if (IsAirTransportV2(pAir) && !IsCarryallAircraftV2(pAir))
					{
						isWaveFerry = true;
						isAirOrSub = true;
					}
				}

				if (!isWaveFerry || (!allowSurface && !isAirOrSub))
					continue;

				const bool meetsSize = GetFerrySizeLimitBucketV2(e.Type) >= reqSizeLimit;

				if (bestIdx < 0
					|| (meetsSize && !bestMeetsSize)
					|| (meetsSize == bestMeetsSize
						&& (e.Cost < bestCost || (e.Cost == bestCost && e.EngineTypeIdx < bestIdx))))
				{
					bestIdx = e.EngineTypeIdx;
					bestMeetsSize = meetsSize;
					bestCost = e.Cost;
				}
			}

			return bestIdx;
		}

		// Deterministic multi-faction truncation preserving in-progress items, tech/MCV/transport-prereq
		// unlockers, needed wave transports, and round-robin faction entries in ascending EngineTypeIdx order
		void FinalizeQueueCandidates(V2QueueCandList& qList, std::vector<V2CandEntry>& rawReal,
			uint16_t maxTotalCands, uint8_t& inOutPoolOffset, bool allowWait = true, HouseClass* pHouse = nullptr,
			const WaveFerryContextV2* pFerryCtx = nullptr) noexcept
		{
			const bool includeWait = allowWait || rawReal.empty();
			const size_t maxReal = includeWait
				? (maxTotalCands > 1u ? static_cast<size_t>(maxTotalCands - 1u) : 0u)
				: static_cast<size_t>(maxTotalCands);

			if (rawReal.size() > maxReal)
			{
				auto cmpHigh = [](const V2CandEntry& a, const V2CandEntry& b)
				{
					if (a.Cost != b.Cost)
						return a.Cost > b.Cost;

					return a.EngineTypeIdx < b.EngineTypeIdx;
				};

				std::vector<V2CandEntry> selected;
				selected.reserve(maxReal);
				std::vector<uint8_t> taken(rawReal.size(), 0u);

				// Pass 1: In-progress items
				for (size_t i = 0; i < rawReal.size() && selected.size() < maxReal; ++i)
				{
					if (rawReal[i].IsInProgress)
					{
						selected.push_back(rawReal[i]);
						taken[i] = 1u;
					}
				}

				// Pass 2: Unbuilt cross-faction unlockers, missing MCVs, missing transport prereqs, and needed ferries
				if (pHouse && selected.size() < maxReal)
				{
					std::vector<size_t> unlocks;

					for (size_t i = 0; i < rawReal.size(); ++i)
					{
						if (!taken[i] && IsPass2ProtectedCandidateV2(pHouse, rawReal[i], pFerryCtx))
							unlocks.push_back(i);
					}

					std::sort(unlocks.begin(), unlocks.end(), [&](size_t ia, size_t ib)
					{
						if (rawReal[ia].OwnsNativeSide != rawReal[ib].OwnsNativeSide)
							return rawReal[ia].OwnsNativeSide;

						return cmpHigh(rawReal[ia], rawReal[ib]);
					});

					size_t foreignQ0Taken = 0u;

					for (size_t idx : unlocks)
					{
						if (selected.size() >= maxReal)
							break;

						const bool isForeignQ0Bld = !rawReal[idx].OwnsNativeSide
							&& rawReal[idx].Type
							&& rawReal[idx].Type->WhatAmI() == AbstractType::BuildingType;

						if (isForeignQ0Bld && foreignQ0Taken >= 3u)
							continue;

						selected.push_back(rawReal[idx]);
						taken[idx] = 1u;

						if (isForeignQ0Bld)
							++foreignQ0Taken;
					}
				}

				// Pass 2b: Protect 1 legal Power Plant, 1 Refinery, 1 War Factory, 1 Barracks, and 1 AA defense in Q0, plus
				// 1 legal Harvester (when ownedHarvesters < maxHarvs), 1 Mobile AA, 1 Standard MBT,
				// 1 Heavy/Super-Heavy MBT, 1 Artillery/Siege, and 1 Anti-Infantry vehicle in Q2 before truncation
				if (selected.size() < maxReal)
				{
					bool hasPower = false;
					bool hasRefinery = false;
					bool hasWarFactory = false;
					bool hasBarracks = false;
					bool hasAADef = false;
					bool hasHarvester = pFerryCtx && pFerryCtx->OwnedHarvesters >= pFerryCtx->MaxHarvs;
					bool hasMobileAA = false;
					bool hasFastMbt = false;
					bool hasHeavyMbt = false;
					bool hasArtillery = false;
					bool hasAntiInfVeh = false;
					bool hasStealthVeh = false;
					bool hasHeavyAirVeh = false;
					bool hasHeavyShip = false;

					for (auto const& sel : selected)
					{
						if (!sel.Type)
							continue;

						if (sel.Type->WhatAmI() == AbstractType::BuildingType)
						{
							auto const* const pBld = static_cast<const BuildingTypeClass*>(sel.Type);

							if (pBld->PowerBonus > pBld->PowerDrain && !pBld->IsBaseDefense)
								hasPower = true;

							if (IsRefineryOrMinerBldV2(pBld))
								hasRefinery = true;

							const int bCat = FactoryCapCategoryV2(pBld);

							if (bCat == 1)
								hasWarFactory = true;
							else if (bCat == 0)
								hasBarracks = true;

							if (IsBaseDefenseStructV2(pBld) && CanDefenseShootAirV2(pBld))
								hasAADef = true;
						}
						else if (sel.Type->WhatAmI() == AbstractType::UnitType)
						{
							auto const* const pUnit = static_cast<const UnitTypeClass*>(sel.Type);

							if (!pUnit->Naval)
							{
								if (pUnit->Harvester || pUnit->ResourceGatherer || pUnit->Weeder || pUnit->Enslaves != nullptr)
									hasHarvester = true;

								if (!IsTransportUnitV2(pUnit) && !IsBaseDeployerUnitV2(pUnit)
									&& !(pUnit->DeploysInto && pUnit->DeploysInto->ConstructionYard)
									&& CanUnitShootAirV2(pUnit))
								{
									hasMobileAA = true;
								}

								const V2RoleId role = GetCachedRoleId(pUnit);

								if (IsLongRangeGroundArtilleryV2(pUnit))
								{
									hasArtillery = true;
								}
								else if (IsGroundStealthCombatVehV2(pUnit))
								{
									hasStealthVeh = true;
								}
								else if (role == V2RoleId::MBT)
								{
									if (sel.Cost >= 1300)
										hasHeavyMbt = true;
									else
										hasFastMbt = true;
								}
								else if (role == V2RoleId::ArtillerySiege)
								{
									hasArtillery = true;
								}
								else if (role == V2RoleId::AntiInfantry)
								{
									hasAntiInfVeh = true;
								}
								else if (role == V2RoleId::AirStrike
									&& (pUnit->ConsideredAircraft || pUnit->BalloonHover || pUnit->JumpJet
										|| pUnit->MovementZone == MovementZone::Fly))
								{
									hasHeavyAirVeh = true;
								}
							}
							else if (!IsTransportUnitV2(pUnit) && !pUnit->DeploysInto && IsArmedNavalUnitV2(pUnit))
							{
								hasHeavyShip = true;
							}
						}
					}

					auto betterEssentialPick = [&](size_t candIdx, size_t bestIdx) noexcept -> bool
					{
						if (bestIdx >= rawReal.size())
							return true;

						const V2CandEntry& a = rawReal[candIdx];
						const V2CandEntry& b = rawReal[bestIdx];

						if (a.OwnsNativeSide != b.OwnsNativeSide)
							return a.OwnsNativeSide;

						if (a.Cost != b.Cost)
							return a.Cost < b.Cost;

						return a.EngineTypeIdx < b.EngineTypeIdx;
					};

					auto betterHeavyPick = [&](size_t candIdx, size_t bestIdx) noexcept -> bool
					{
						if (bestIdx >= rawReal.size())
							return true;

						const V2CandEntry& a = rawReal[candIdx];
						const V2CandEntry& b = rawReal[bestIdx];

						if (a.Cost != b.Cost)
							return a.Cost > b.Cost;

						if (a.OwnsNativeSide != b.OwnsNativeSide)
							return a.OwnsNativeSide;

						return a.EngineTypeIdx < b.EngineTypeIdx;
					};

					size_t bestPowerIdx = rawReal.size();
					size_t bestRefIdx = rawReal.size();
					size_t bestWfIdx = rawReal.size();
					size_t bestBarIdx = rawReal.size();
					size_t bestAADefIdx = rawReal.size();
					size_t bestHarvIdx = rawReal.size();
					size_t bestMobAAIdx = rawReal.size();
					size_t bestFastMbtIdx = rawReal.size();
					size_t bestHeavyMbtIdx = rawReal.size();
					size_t bestArtyIdx = rawReal.size();
					size_t bestAntiInfIdx = rawReal.size();
					size_t bestStealthVehIdx = rawReal.size();
					size_t bestHeavyAirVehIdx = rawReal.size();
					size_t bestHeavyShipIdx = rawReal.size();

					for (size_t i = 0; i < rawReal.size(); ++i)
					{
						if (taken[i] || !rawReal[i].Type)
							continue;

						if (rawReal[i].Type->WhatAmI() == AbstractType::BuildingType)
						{
							auto const* const pBld = static_cast<const BuildingTypeClass*>(rawReal[i].Type);

							if (!hasPower && pBld->PowerBonus > pBld->PowerDrain && !pBld->IsBaseDefense
								&& betterEssentialPick(i, bestPowerIdx))
							{
								bestPowerIdx = i;
							}

							if (!hasRefinery && IsRefineryOrMinerBldV2(pBld) && betterEssentialPick(i, bestRefIdx))
								bestRefIdx = i;

							const int bCat = FactoryCapCategoryV2(pBld);

							if (!hasWarFactory && bCat == 1 && betterEssentialPick(i, bestWfIdx))
								bestWfIdx = i;

							if (!hasBarracks && bCat == 0 && betterEssentialPick(i, bestBarIdx))
								bestBarIdx = i;

							if (!hasAADef && IsBaseDefenseStructV2(pBld) && CanDefenseShootAirV2(pBld)
								&& betterEssentialPick(i, bestAADefIdx))
							{
								bestAADefIdx = i;
							}
						}
						else if (rawReal[i].Type->WhatAmI() == AbstractType::UnitType)
						{
							auto const* const pUnit = static_cast<const UnitTypeClass*>(rawReal[i].Type);

							if (!pUnit->Naval)
							{
								const bool isHarv = pUnit->Harvester || pUnit->ResourceGatherer || pUnit->Weeder
									|| pUnit->Enslaves != nullptr;

								if (!hasHarvester && isHarv && betterEssentialPick(i, bestHarvIdx))
									bestHarvIdx = i;

								if (!hasMobileAA && !isHarv && !IsTransportUnitV2(pUnit) && !IsBaseDeployerUnitV2(pUnit)
									&& !(pUnit->DeploysInto && pUnit->DeploysInto->ConstructionYard)
									&& CanUnitShootAirV2(pUnit) && betterEssentialPick(i, bestMobAAIdx))
								{
									bestMobAAIdx = i;
								}

								if (!isHarv && !IsTransportUnitV2(pUnit) && !IsBaseDeployerUnitV2(pUnit)
									&& !(pUnit->DeploysInto && pUnit->DeploysInto->ConstructionYard))
								{
									const V2RoleId role = GetCachedRoleId(pUnit);

									if (!hasArtillery && IsLongRangeGroundArtilleryV2(pUnit)
										&& betterHeavyPick(i, bestArtyIdx))
									{
										bestArtyIdx = i;
									}
									else if (!hasStealthVeh && IsGroundStealthCombatVehV2(pUnit)
										&& betterHeavyPick(i, bestStealthVehIdx))
									{
										bestStealthVehIdx = i;
									}
									else if (role == V2RoleId::MBT)
									{
										if (!hasFastMbt && rawReal[i].Cost < 1300 && betterEssentialPick(i, bestFastMbtIdx))
											bestFastMbtIdx = i;

										if (!hasHeavyMbt && rawReal[i].Cost >= 1300 && betterHeavyPick(i, bestHeavyMbtIdx))
											bestHeavyMbtIdx = i;
									}
									else if (!hasArtillery && bestArtyIdx >= rawReal.size()
										&& role == V2RoleId::ArtillerySiege && betterHeavyPick(i, bestArtyIdx))
									{
										bestArtyIdx = i;
									}
									else if (!hasAntiInfVeh && role == V2RoleId::AntiInfantry
										&& betterEssentialPick(i, bestAntiInfIdx))
									{
										bestAntiInfIdx = i;
									}
									else if (!hasHeavyAirVeh && role == V2RoleId::AirStrike
										&& (pUnit->ConsideredAircraft || pUnit->BalloonHover || pUnit->JumpJet
											|| pUnit->MovementZone == MovementZone::Fly)
										&& betterHeavyPick(i, bestHeavyAirVehIdx))
									{
										bestHeavyAirVehIdx = i;
									}
								}
							}
							else if (!hasHeavyShip && !IsTransportUnitV2(pUnit) && !pUnit->DeploysInto
								&& IsArmedNavalUnitV2(pUnit) && betterHeavyPick(i, bestHeavyShipIdx))
							{
								bestHeavyShipIdx = i;
							}
						}
					}

					const size_t protectOrder[14] {
						bestPowerIdx, bestRefIdx, bestWfIdx, bestBarIdx, bestAADefIdx, bestHarvIdx,
						bestFastMbtIdx, bestHeavyMbtIdx, bestHeavyAirVehIdx, bestArtyIdx, bestStealthVehIdx,
						bestMobAAIdx, bestAntiInfIdx, bestHeavyShipIdx
					};

					for (size_t pickIdx : protectOrder)
					{
						if (selected.size() >= maxReal)
							break;

						if (pickIdx < rawReal.size() && !taken[pickIdx])
						{
							selected.push_back(rawReal[pickIdx]);
							taken[pickIdx] = 1u;
						}
					}
				}

				// Pass 3: Deterministic round-robin across ALL unlocked faction buckets (Cost DESC within each)
				if (selected.size() < maxReal)
				{
					struct FactionBucket
					{
						uint32_t Key { 0u };
						std::vector<size_t> Indices;
						size_t Cursor { 0u };
					};

					std::vector<FactionBucket> buckets;

					for (size_t i = 0; i < rawReal.size(); ++i)
					{
						if (taken[i])
							continue;

						const uint32_t key = CandidateFactionBucketV2(rawReal[i]);
						auto it = std::find_if(buckets.begin(), buckets.end(), [key](const FactionBucket& b)
						{
							return b.Key == key;
						});

						if (it == buckets.end())
						{
							FactionBucket nb {};
							nb.Key = key;
							nb.Indices.push_back(i);
							buckets.push_back(std::move(nb));
						}
						else
						{
							it->Indices.push_back(i);
						}
					}

					std::sort(buckets.begin(), buckets.end(), [](const FactionBucket& a, const FactionBucket& b)
					{
						return a.Key < b.Key;
					});

					for (auto& b : buckets)
					{
						std::sort(b.Indices.begin(), b.Indices.end(), [&](size_t ia, size_t ib)
						{
							return cmpHigh(rawReal[ia], rawReal[ib]);
						});
					}

					// Reserve 1 slot for the cheapest overall entry if maxReal >= 4 and not already taken
					size_t cheapestIdx = rawReal.size();

					if (maxReal >= 4u)
					{
						for (size_t i = 0; i < rawReal.size(); ++i)
						{
							if (taken[i])
								continue;

							if (cheapestIdx == rawReal.size() || rawReal[i].Cost < rawReal[cheapestIdx].Cost
								|| (rawReal[i].Cost == rawReal[cheapestIdx].Cost
									&& rawReal[i].EngineTypeIdx < rawReal[cheapestIdx].EngineTypeIdx))
							{
								cheapestIdx = i;
							}
						}
					}

					const size_t rrTarget = (cheapestIdx < rawReal.size() && selected.size() + 1u < maxReal)
						? (maxReal - 1u)
						: maxReal;
					bool progressed = true;

					while (selected.size() < rrTarget && progressed)
					{
						progressed = false;

						for (auto& b : buckets)
						{
							if (selected.size() >= rrTarget)
								break;

							while (b.Cursor < b.Indices.size() && taken[b.Indices[b.Cursor]])
								b.Cursor++;

							if (b.Cursor < b.Indices.size())
							{
								const size_t pick = b.Indices[b.Cursor++];
								selected.push_back(rawReal[pick]);
								taken[pick] = 1u;
								progressed = true;
							}
						}
					}

					if (selected.size() < maxReal && cheapestIdx < rawReal.size() && !taken[cheapestIdx])
					{
						selected.push_back(rawReal[cheapestIdx]);
						taken[cheapestIdx] = 1u;
					}
				}

				rawReal = std::move(selected);
			}

			std::sort(rawReal.begin(), rawReal.end(), [](const V2CandEntry& a, const V2CandEntry& b)
			{
				return a.EngineTypeIdx < b.EngineTypeIdx;
			});

			qList.PoolOffset = inOutPoolOffset;
			qList.Count = 0u;

			if (includeWait)
			{
				V2CandEntry waitEntry {};
				waitEntry.EngineTypeIdx = -1;
				waitEntry.Type = nullptr;
				waitEntry.IsInProgress = false;
				waitEntry.OwnsNativeSide = true;
				waitEntry.Cost = 0;
				qList.Entries[qList.Count++] = waitEntry;
			}

			for (auto const& item : rawReal)
			{
				if (qList.Count >= maxTotalCands || static_cast<uint16_t>(inOutPoolOffset + qList.Count) >= MAX_TICK_CANDS)
					break;

				qList.Entries[qList.Count++] = item;
			}

			inOutPoolOffset = static_cast<uint8_t>(inOutPoolOffset + qList.Count);
		}
	}

	void BuildLayerAAllQueues(HouseClass* pHouse, const V2SpatialGraph& graph,
		const V2OwnForceSummary& force, V2TickCandidatePool& outPool) noexcept
	{
		(void)force;
		outPool = V2TickCandidatePool {};

		if (!pHouse || pHouse->Defeated)
			return;

		const bool campaignRestricted = NeuralAI::IsCampaignRestricted(pHouse);

		// Enforce factory difficulty caps cleanly at Layer A (never dismantle pre-placed campaign bases)
		if (!campaignRestricted)
			NeuralAIv1Muscles::SellFactoriesOverDifficultyCap(pHouse);

		// Progressive unit tier ramp (v1 parity for human Skirmish / Multiplayer / Campaign fairness):
		// disabled during trainer runs so RL training and automated evaluations are never handicapped.
		const bool enforceUnitTierCap = !V2HeadlessMode && V2TrainSlot < 0 && !NeuralAI::V2ExclusiveHeadless;

		if (enforceUnitTierCap)
			NeuralAIv1Muscles::UpdateUnitTierCapForV2(pHouse);

		const int money = pHouse->Available_Money();
		const int rawParentIdx = pHouse->Type ? pHouse->Type->FindParentCountryIndex() : -1;
		const int parentCountryIdx = rawParentIdx >= 0 ? rawParentIdx : (pHouse->Type ? pHouse->Type->ArrayIndex2 : -1);
		const unsigned int ownHouseBit = (parentCountryIdx >= 0 && parentCountryIdx < 32)
			? (1u << static_cast<unsigned int>(parentCountryIdx))
			: 0u;

		// Query live water-crossing cargo demand, route danger, and missing prerequisite buildings
		int waitingWaterTotalSize = 0;
		int maxWaitingWaterUnitSize = 0;
		int crossingSurfaceDanger = 0;
		int crossingAirDanger = 0;
		std::vector<const TechnoTypeClass*> crossingNeedTypes;
		std::vector<int> crossingMissingPrereqBlds;
		NeuralAIv1Muscles::QueryWaterCrossingDemandForV2(pHouse, waitingWaterTotalSize, maxWaitingWaterUnitSize,
			crossingSurfaceDanger, crossingAirDanger, crossingNeedTypes, crossingMissingPrereqBlds);
		const bool hasActiveWaterCrossingNeed = waitingWaterTotalSize > 0 || !crossingNeedTypes.empty();

		// Single pass over factories to identify currently constructing items per queue
		std::array<int16_t, NUM_PROD_QUEUES> inProg { -1, -1, -1, -1, -1 };
		std::array<bool, NUM_PROD_QUEUES> inProgInLimbo { false, false, false, false, false };
		int16_t inProgDef = -1;
		bool inProgBldNearlyDone = false;
		bool inProgDefNearlyDone = false;
		bool inProgVehNearlyDone = false;
		int ownedDockingAircraft = 0;

		for (auto const pFac : FactoryClass::Array)
		{
			if (!pFac || pFac->Owner != pHouse || !pFac->Object)
				continue;

			auto const pObjType = pFac->Object->GetTechnoType();

			if (!pObjType)
				continue;

			const int16_t idx = static_cast<int16_t>(pObjType->GetArrayIndex());

			switch (pFac->Object->WhatAmI())
			{
			case AbstractType::Building:
				if (static_cast<BuildingTypeClass*>(pObjType)->BuildCat == BuildCat::Combat)
				{
					inProgDef = idx;
					inProgDefNearlyDone = pFac->IsDone() || pFac->GetProgress() >= 40;
				}
				else
				{
					inProg[0] = idx;
					inProgBldNearlyDone = pFac->IsDone() || pFac->GetProgress() >= 40;
				}
				break;
			case AbstractType::Infantry:
				inProg[1] = idx;
				inProgInLimbo[1] = pFac->Object->InLimbo;
				break;
			case AbstractType::Unit:
			{
				const size_t uq = static_cast<UnitTypeClass*>(pObjType)->Naval ? 3u : 2u;
				inProg[uq] = idx;
				inProgInLimbo[uq] = pFac->Object->InLimbo;

				if (uq == 2u)
					inProgVehNearlyDone = pFac->IsDone() || pFac->GetProgress() >= 40;

				break;
			}
			case AbstractType::Aircraft:
				inProg[4] = idx;
				inProgInLimbo[4] = pFac->Object->InLimbo;

				if (auto const pAT = static_cast<AircraftTypeClass*>(pObjType);
					pAT->AirportBound || pAT->Dock.Count > 0)
				{
					ownedDockingAircraft++;
				}

				break;
			default:
				break;
			}
		}

		int idleDockedAircraft = 0;
		int ownedCarryalls = 0;
		int idleCarryalls = 0;
		int ownedWaterSurfaceTrans = 0;
		int ownedAirTransports = 0;
		int ownedSubTransports = 0;
		int idleWaterAirTransTotal = 0;
		std::array<int, 16> ownedFerryByLimit {};
		std::array<int, 16> idleFerryByLimit {};
		std::array<int, 16> idleNonNavalFerryByLimit {};
		std::array<int, 16> ownedFerrySeatsByLimit {};
		std::array<int, 16> waitingInOpBySize {};

		for (auto const pOwnAir : AircraftClass::Array)
		{
			if (!pOwnAir || pOwnAir->Owner != pHouse || !pOwnAir->IsAlive || pOwnAir->InLimbo
				|| !pOwnAir->Type || pOwnAir->SpawnOwner)
			{
				continue;
			}

			if (pOwnAir->Type->AirportBound || pOwnAir->Type->Dock.Count > 0)
			{
				ownedDockingAircraft++;

				const bool hasReadyAmmo = pOwnAir->Type->Ammo <= 0 || pOwnAir->Ammo > 0;

				if (hasReadyAmmo
					&& !pOwnAir->Target
					&& (pOwnAir->CurrentMission == Mission::Guard
						|| pOwnAir->CurrentMission == Mission::Sleep
						|| pOwnAir->CurrentMission == Mission::Area_Guard))
				{
					idleDockedAircraft++;
				}
			}

			const bool isAirUnitIdle = pOwnAir->Passengers.NumPassengers == 0
				&& pOwnAir->Destination == nullptr
				&& pOwnAir->Target == nullptr
				&& (pOwnAir->CurrentMission == Mission::Guard
					|| pOwnAir->CurrentMission == Mission::Area_Guard
					|| pOwnAir->CurrentMission == Mission::Sleep)
				&& !NeuralAIv1Muscles::IsFootInTransportOp(pHouse, pOwnAir->UniqueID);

			if (IsCarryallAircraftV2(pOwnAir->Type))
			{
				ownedCarryalls++;

				if (isAirUnitIdle)
					idleCarryalls++;
			}
			else if (IsAirTransportV2(pOwnAir->Type))
			{
				const int lim = GetFerrySizeLimitBucketV2(pOwnAir->Type);
				const int seats = std::max(1, static_cast<int>(pOwnAir->Type->Passengers));
				ownedAirTransports++;
				ownedFerryByLimit[static_cast<size_t>(lim)]++;
				ownedFerrySeatsByLimit[static_cast<size_t>(lim)] += seats;

				if (isAirUnitIdle)
				{
					idleWaterAirTransTotal++;
					idleFerryByLimit[static_cast<size_t>(lim)]++;
					idleNonNavalFerryByLimit[static_cast<size_t>(lim)]++;
				}
			}
		}

		// Economy, power, defense, MCV, and factory category counts for Layer A safety shields
		int ownedRefineries = 0;
		int ownedCashProduces = 0;
		int ownedPowerPlants = 0;
		int ownedBaseDefenses = 0;
		int ownedGroundDefenses = 0;
		int ownedAADefenses = 0;
		int ownedAntiAirCapableDefs = 0;
		int ownGroundNavalAACap = 0;
		int ownedTankBunkers = 0;
		int emptyOwnedTankBunkers = 0;
		int ownedBattleBunkers = 0;
		int emptyOwnedBattleBunkers = 0;
		int ownedAirpads = 0;
		int ownedPureSilos = 0;
		int ownedHarvesters = 0;
		int ownsUndeployedMcv = 0;
		int ownsIdleUndeployedMcv = 0;
		int ownsNomadTransitMcv = 0;
		int nominalPowerOutput = 0;
		bool houseUsesStorage = false;
		std::array<int, 3> facCatCounts { 0, 0, 0 };

		for (auto const pBld : pHouse->Buildings)
		{
			if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type)
				continue;

			if (!pBld->IsUnderEMP() && pBld->StuffEnabled)
			{
				const int rawOut = std::max(0, pBld->GetPowerOutput());
				int fallbackOut = 0;

				if (pBld->Type->PowerBonus > 0)
				{
					const int maxHp = std::max(1, pBld->Type->Strength);
					const int hp = std::clamp(pBld->Health, 0, maxHp);
					fallbackOut = (pBld->Type->PowerBonus * hp) / maxHp;

					if (pBld->Type->InfantryAbsorb && pBld->Occupants.Count > 0)
						fallbackOut += pBld->Occupants.Count * 100;
				}

				nominalPowerOutput += std::max(rawOut, fallbackOut);
			}

			if (auto const pBldExt = BuildingTypeExt::TryFetch(pBld->Type))
			{
				if (pBldExt->Refinery_UseStorage)
					houseUsesStorage = true;
			}

			if (pBld->Type->Refinery || pBld->Type->ResourceDestination)
				ownedRefineries++;

			if (pBld->Type->ResourceGatherer || pBld->Type->Enslaves != nullptr)
				ownedHarvesters++;

			if (pBld->Type->ProduceCashAmount > 0)
				ownedCashProduces++;

			if (IsPurePowerPlantV2(pBld->Type))
				ownedPowerPlants++;

			if (IsBaseDefenseStructV2(pBld->Type))
			{
				ownedBaseDefenses++;

				if (IsAAOnlyDefenseV2(pBld->Type))
					ownedAADefenses++;
				else
					ownedGroundDefenses++;

				if (CanDefenseShootAirV2(pBld->Type))
				{
					ownedAntiAirCapableDefs++;
					ownGroundNavalAACap += GetCombatValueV2(pBld->Type, true);
				}
			}

			if (pBld->Type->Bunker)
			{
				ownedTankBunkers++;

				if (pBld->BunkerLinkedItem == nullptr)
					emptyOwnedTankBunkers++;
			}
			else if (IsCombatBunkerStructV2(pBld->Type))
			{
				ownedBattleBunkers++;

				if (pBld->Occupants.Count == 0)
					emptyOwnedBattleBunkers++;
			}

			if (IsAirpadStructV2(pBld->Type))
				ownedAirpads++;

			if (pBld->Type->Storage > 0 && !IsRefineryOrMinerBldV2(pBld->Type)
				&& !(pBld->Type->PowerBonus > pBld->Type->PowerDrain && !pBld->Type->IsBaseDefense)
				&& !HasResourceProductionV2(pBld->Type)
				&& !pBld->Type->IsBaseDefense && pBld->Type->Factory == AbstractType::None
				&& !pBld->Type->HasSuperWeapon() && !pBld->Type->Radar && !pBld->Type->SpySat
				&& !pBld->Type->UnitRepair)
			{
				ownedPureSilos++;
			}

			const int cat = FactoryCapCategoryV2(pBld->Type);

			if (cat >= 0)
				facCatCounts[static_cast<size_t>(cat)]++;
		}

		// Fog-fair enemy air presence and water-crossing topology checks
		bool enemyAirPresent = graph.Intel.EnemyAirThreatVal > 0 || graph.Intel.AirCombatActive != 0u;
		int knownEnemyAirVal = std::max<int>(0, graph.Intel.EnemyAirThreatVal);
		int nodeEnemyAirSum = 0;
		int knownEnemyAirBases = 0;
		int nodeEnemyNavalSum = 0;
		int knownEnemyNavalBases = 0;
		const int ownNavalPower = force.Roles[static_cast<size_t>(V2RoleId::NavalSurface)].TotalCombatVal
			+ force.Roles[static_cast<size_t>(V2RoleId::NavalSiege)].TotalCombatVal
			+ force.Roles[static_cast<size_t>(V2RoleId::SubASW)].TotalCombatVal;
		bool mapNeedsWaterTransport = false;
		bool mapHasUsefulWater = false;
		bool anyGroundReachFront = false;
		const uint8_t graphNodes = std::min<uint8_t>(graph.NodeCount, MAX_SPATIAL_NODES);
		const int homeGroundZone = graphNodes > 0u ? graph.NodeMeta[0].GroundZone : -1;
		int uncolonizedExpandNodes = 0;
		int uncolonizedOreNodes = 0;
		const bool homeUnderThreat = graphNodes > 0u
			&& (graph.NodeStats[0].OwnUnderAttackUrgency > 0
				|| graph.NodeStats[0].EnemyGroundArmyVal > 0
				|| graph.NodeStats[0].EnemyNavalVal > 0);
		const bool homeUnderHeavyThreat = graphNodes > 0u
			&& (graph.NodeStats[0].OwnUnderAttackUrgency > 0
				|| graph.NodeStats[0].EnemyGroundArmyVal >= 1200
				|| graph.NodeStats[0].EnemyNavalVal >= 1200);
		const bool homeOreLow = graphNodes > 0u
			&& Unsorted::CurrentFrame >= 5400
			&& graph.NodeStats[0].FogFairOreVal <= 1200;

		int knownEnemyGroundDefVal = 0;

		for (uint8_t ni = 0u; ni < graphNodes; ++ni)
		{
			knownEnemyGroundDefVal += std::max<int>(0, graph.NodeStats[ni].EnemyGroundDefVal);

			if (graph.NodeStats[ni].EnemyAirVal > 0)
			{
				enemyAirPresent = true;
				nodeEnemyAirSum += graph.NodeStats[ni].EnemyAirVal;
			}

			if (graph.NodeStats[ni].EnemyNavalVal > 0)
				nodeEnemyNavalSum += graph.NodeStats[ni].EnemyNavalVal;

			if (graph.NodeMeta[ni].WaterZone > 0)
				mapHasUsefulWater = true;

			if (ni > 0u)
			{
				const auto& nSt = graph.NodeStats[ni];
				const auto& nMeta = graph.NodeMeta[ni];
				const bool isFrontOrUnexplored = nSt.EnemyBuildingCost > 0
					|| nSt.EnemyGroundArmyVal > 0
					|| nSt.VisionStateQ10 < 1024
					|| (nMeta.AnchorFlags & AnchorEnemyBase) != 0u;

				if (isFrontOrUnexplored
					&& (graph.EdgeMatrix[0][ni] & (EdgeBit::SameGroundZone | EdgeBit::IntactBridge)) != 0u)
				{
					anyGroundReachFront = true;
				}
			}

			if (ni > 0u && (graph.EdgeMatrix[0][ni] & (EdgeBit::UsefulWaterCrossing | EdgeBit::BrokenBridge)) != 0u)
				mapNeedsWaterTransport = true;

			if (ni > 0u && homeGroundZone > 1 && graph.NodeMeta[ni].GroundZone > 1
				&& graph.NodeMeta[ni].GroundZone != homeGroundZone)
			{
				mapNeedsWaterTransport = true;
			}

			if (ni > 0u && graph.NodeStats[ni].OwnBuildingCost == 0 && graph.NodeStats[ni].EnemyBuildingCost == 0)
			{
				const bool hasOre = graph.NodeStats[ni].FogFairOreVal > 0
					|| (graph.NodeMeta[ni].AnchorFlags & AnchorOreField) != 0u;
				const bool otherIsland = homeGroundZone > 1 && graph.NodeMeta[ni].GroundZone > 1
					&& graph.NodeMeta[ni].GroundZone != homeGroundZone;

				if (hasOre)
					uncolonizedOreNodes++;

				if (hasOre || otherIsland)
					uncolonizedExpandNodes++;
			}
		}

		// Per-water-zone enemy naval & exact coastal bombardment distance (fog-fair, mod-agnostic):
		// prevents building Shipyards or trapped combat fleets inside enclosed canals/ponds while
		// supporting forward offensive-outpost Shipyards, amphibious land-capable ships (e.g. ADVDEST),
		// destroyable low-bridge breakouts (SeaLaneSpan), and exact per-unit INI weapon range checks.
		std::vector<int> enemyNavalWaterZones;
		std::vector<int> enemyRealShipWaterZones;
		std::vector<std::pair<CellStruct, int>> knownEnemyNavalCells;
		std::vector<std::pair<int, int>> minEnemyBldDistByWaterZone;
		int knownHostileBuildings = 0;
		int knownHostileLandBuildings = 0;
		int knownHostileProdOrDefBlds = 0;
		int knownHostileLandProdOrDefBlds = 0;
		int knownHostileUnderwaterUnits = 0;
		int knownHostileNavalUnits = 0;
		int knownEnemySurfaceSiegeShips = 0;
		int knownEnemySurfaceSiegeVal = 0;
		int knownHostileAirUnits = 0;
		int liveSeenEnemyAirVal = 0;
		int knownHostileGroundUnits = 0;
		int scannedBombardRealBlds = 0;
		int scannedBombardCivBlds = 0;
		bool hasUndefeatedHostile = false;

		for (auto const pOther : HouseClass::Array)
		{
			if (!pOther || pOther == pHouse || pOther->Defeated || pOther->IsNeutral()
				|| NeuralAI::IsSpectatorHouse(pOther) || pHouse->IsAlliedWith(pOther))
			{
				continue;
			}

			hasUndefeatedHostile = true;
			break;
		}

		std::vector<std::pair<int, int>> minEnemyRealBldDistByWaterZone;

		auto recordMinDistInto = [](std::vector<std::pair<int, int>>& vec, int wz, int distCells) noexcept
		{
			if (wz <= 1)
				return;

			for (auto& kv : vec)
			{
				if (kv.first == wz)
				{
					if (distCells < kv.second)
						kv.second = distCells;

					return;
				}
			}

			vec.emplace_back(wz, distCells);
		};

		auto recordMinDistForWaterZone = [&](int wz, int distCells, bool isRealEnemyStructure) noexcept
		{
			recordMinDistInto(minEnemyBldDistByWaterZone, wz, distCells);

			if (isRealEnemyStructure)
				recordMinDistInto(minEnemyRealBldDistByWaterZone, wz, distCells);
		};

		auto lookupMinDistForWaterZone = [&](int wz) noexcept -> int
		{
			if (wz <= 1)
				return INT32_MAX;

			const auto& activeMap = !minEnemyRealBldDistByWaterZone.empty()
				? minEnemyRealBldDistByWaterZone
				: minEnemyBldDistByWaterZone;

			for (auto const& kv : activeMap)
			{
				if (kv.first == wz)
					return kv.second;
			}

			return INT32_MAX;
		};

		for (auto const pBld : BuildingClass::Array)
		{
			if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || !pBld->Owner
				|| pBld->Owner == pHouse || pBld->Owner->IsNeutral() || pHouse->IsAlliedWith(pBld->Owner))
			{
				continue;
			}

			if (!IsEnemyBuildingKnownToV2(pHouse, pBld))
				continue;

			if (pBld->Type->Factory == AbstractType::AircraftType || pBld->Type->Helipad)
			{
				enemyAirPresent = true;
				knownEnemyAirBases++;
			}

			if (pBld->Type->Wall || pBld->Type->Insignificant)
				continue;

			++knownHostileBuildings;
			const bool isWaterHostileBld = pBld->Type->Naval
				|| (pBld->GetCell() && pBld->GetCell()->LandType == LandType::Water);

			if (!isWaterHostileBld)
				++knownHostileLandBuildings;

			if (!pBld->Type->InvisibleInGame
				&& (pBld->Type->ConstructionYard
					|| pBld->Type->Factory != AbstractType::None
					|| pBld->Type->Refinery
					|| pBld->Type->ResourceDestination
					|| pBld->Type->IsBaseDefense
					|| pBld->Type->HasSuperWeapon()
					|| pBld->Type->PowerBonus > 0
					|| pBld->Type->TechLevel >= 0))
			{
				++knownHostileProdOrDefBlds;

				if (!isWaterHostileBld)
					++knownHostileLandProdOrDefBlds;
			}

			if (pBld->Type->Naval)
			{
				if (pBld->Type->Factory == AbstractType::UnitType)
					knownEnemyNavalBases++;

				const CellStruct bc = pBld->GetMapCoords();
				const int wz = GetWaterZoneNearCellV2(bc, 3);
				AddUniqueZoneV2(enemyNavalWaterZones, wz);

				if (wz > 1 && knownEnemyNavalCells.size() < 32)
					knownEnemyNavalCells.emplace_back(bc, wz);
			}
			else
			{
				const bool isCivilianGarrison = pBld->Type->TechLevel < 0
					&& pBld->Type->CanBeOccupied
					&& !pBld->Type->ConstructionYard
					&& pBld->Type->Factory == AbstractType::None
					&& !pBld->Type->Refinery
					&& !pBld->Type->ResourceDestination
					&& !pBld->Type->IsBaseDefense;

				if ((isCivilianGarrison && scannedBombardCivBlds >= 16)
					|| (!isCivilianGarrison && scannedBombardRealBlds >= 40))
				{
					continue;
				}

				if (isCivilianGarrison)
					++scannedBombardCivBlds;
				else
					++scannedBombardRealBlds;
				const CellStruct bc = pBld->GetMapCoords();

				for (int dy = -24; dy <= 24; dy += 3)
				{
					for (int dx = -24; dx <= 24; dx += 3)
					{
						const int d2 = dx * dx + dy * dy;

						if (d2 > 24 * 24)
							continue;

						const CellStruct wc { static_cast<short>(bc.X + dx), static_cast<short>(bc.Y + dy) };

						if (!MapClass::Instance.CoordinatesLegal(wc))
							continue;

						const int wz = MapClass::Instance.GetMovementZoneType(wc, MovementZone::Water, false);

						if (wz > 1 && NeuralAIv1Muscles::IsUsefulWaterCellForV2(wc))
							recordMinDistForWaterZone(wz, IntegerSqrtFloorV2(d2), !isCivilianGarrison);
					}
				}
			}
		}

		for (auto const pEU : UnitClass::Array)
		{
			if (!pEU || !pEU->IsAlive || pEU->InLimbo || !pEU->Type || pEU->Type->Insignificant
				|| !pEU->Owner || pEU->Owner == pHouse || pEU->Owner->IsNeutral() || pHouse->IsAlliedWith(pEU->Owner))
			{
				continue;
			}

			if (IsHostileTechnoHiddenV2(pHouse, pEU))
				continue;

			const CellStruct ec = pEU->GetMapCoords();

			if (!IsCellKnownToV2(pHouse, ec))
				continue;

			if (pEU->Type->Spawns != nullptr && pEU->Type->Spawns->WhatAmI() == AbstractType::AircraftType)
			{
				enemyAirPresent = true;
				liveSeenEnemyAirVal += std::max(400, std::max(1, pEU->Type->SpawnsNumber) * 300);
			}

			if (pEU->Type->Underwater)
				++knownHostileUnderwaterUnits;

			if (pEU->Type->Naval)
			{
				++knownHostileNavalUnits;

				if (IsSurfaceNavalSiegeShipV2(pEU->Type))
				{
					++knownEnemySurfaceSiegeShips;
					knownEnemySurfaceSiegeVal += std::max(1000, pEU->Type->Cost);
				}

				const int wz = GetWaterZoneNearCellV2(ec, 2);
				AddUniqueZoneV2(enemyNavalWaterZones, wz);
				AddUniqueZoneV2(enemyRealShipWaterZones, wz);

				if (wz > 1 && knownEnemyNavalCells.size() < 32)
					knownEnemyNavalCells.emplace_back(ec, wz);
			}
			else if (pEU->Type->ConsideredAircraft || pEU->Type->JumpJet || pEU->Type->MovementZone == MovementZone::Fly)
			{
				++knownHostileAirUnits;
				enemyAirPresent = true;
				liveSeenEnemyAirVal += std::max(250, pEU->Type->Cost / 2);
			}
			else
			{
				++knownHostileGroundUnits;
			}
		}

		for (auto const pEI : InfantryClass::Array)
		{
			if (!pEI || !pEI->IsAlive || pEI->InLimbo || !pEI->Type || pEI->Type->Insignificant
				|| !pEI->Owner || pEI->Owner == pHouse || pEI->Owner->IsNeutral() || pHouse->IsAlliedWith(pEI->Owner))
			{
				continue;
			}

			if (IsHostileTechnoHiddenV2(pHouse, pEI))
				continue;

			if (!IsCellKnownToV2(pHouse, pEI->GetMapCoords()))
				continue;

			if (pEI->Type->JumpJet || pEI->Type->ConsideredAircraft || pEI->Type->MovementZone == MovementZone::Fly)
			{
				++knownHostileAirUnits;
				enemyAirPresent = true;
				liveSeenEnemyAirVal += std::max(200, pEI->Type->Cost / 2);
			}
			else
			{
				++knownHostileGroundUnits;
			}
		}

		for (auto const pEA : AircraftClass::Array)
		{
			if (!pEA || !pEA->IsAlive || pEA->InLimbo || !pEA->Type || pEA->Type->Insignificant
				|| !pEA->Owner || pEA->Owner == pHouse || pEA->Owner->IsNeutral() || pHouse->IsAlliedWith(pEA->Owner))
			{
				continue;
			}

			if (IsHostileTechnoHiddenV2(pHouse, pEA))
				continue;

			if (!IsCellKnownToV2(pHouse, pEA->GetMapCoords()))
				continue;

			enemyAirPresent = true;

			if (pEA->SpawnOwner != nullptr)
			{
				liveSeenEnemyAirVal += 250;
				continue;
			}

			++knownHostileAirUnits;
			liveSeenEnemyAirVal += std::max(300, pEA->Type->Cost / 2);
		}

		knownEnemyAirVal = std::max({ knownEnemyAirVal, nodeEnemyAirSum, liveSeenEnemyAirVal }) + knownEnemyAirBases * 1000;
		const int enemyKnownShipsVal = std::max(std::max<int>(0, graph.Intel.EnemyCategoryVal[3]), nodeEnemyNavalSum);
		const int knownEnemyNavalVal = enemyKnownShipsVal + knownEnemyNavalBases * 800;
		const int pureAntiShipBudget = std::max(5000, knownEnemyNavalVal * 2);
		const bool enemyNavalIntelPresent = knownEnemyNavalVal > 0 || knownEnemyNavalBases > 0
			|| !enemyNavalWaterZones.empty();
		bool severeAirDeficit = false;

		// Propagate naval reachability across destroyable low bridges (a fleet can blow a low bridge to pass through)
		NeuralAIv1Muscles::ExpandDestroyableLowBridgeZonesForV2(pHouse, enemyNavalWaterZones, minEnemyBldDistByWaterZone);
		NeuralAIv1Muscles::ExpandDestroyableLowBridgeZonesForV2(pHouse, enemyNavalWaterZones, minEnemyRealBldDistByWaterZone);
		std::vector<std::pair<int, int>> emptyRealShipBridgeDist;
		NeuralAIv1Muscles::ExpandDestroyableLowBridgeZonesForV2(pHouse, enemyRealShipWaterZones, emptyRealShipBridgeDist);

		// Compute longest real ground-bombardment range among naval units our house can build (or owns),
		// and whether this house has any Shipyard-built naval transport (generic INI-driven check).
		int maxHouseShipLandRange = 0;
		bool hasBuildableShipyardTransport = false;

		for (auto const pUT : UnitTypeClass::Array)
		{
			if (!pUT || !pUT->Naval || pUT->DeploysInto)
				continue;

			const bool houseHasType = (ownHouseBit != 0u && pUT->InOwners(ownHouseBit))
				|| NeuralAIv1Muscles::CanBuildUnderHumanRules(pHouse, pUT);

			if (!houseHasType)
				continue;

			if (IsTransportUnitV2(pUT))
			{
				hasBuildableShipyardTransport = true;
				continue;
			}

			const int r = GetLandBombardRangeCellsV2(pUT);

			if (r > maxHouseShipLandRange)
				maxHouseShipLandRange = r;
		}

		if (maxHouseShipLandRange == 0)
			maxHouseShipLandRange = 8;

		std::vector<int> ownShipyardWaterZones;
		bool anyShipyardReachesEnemyNavy = false;
		bool anyShipyardReachesEnemyShips = false;
		bool anyShipyardReachesEnemyShore = false;
		bool anyShipyardUseful = false;
		int bestShipyardMinEnemyBldDist = INT32_MAX;
		int ownedNavalCombatShips = 0;
		int ownedNavalAABoats = 0;
		int ownedPureAntiShipCount = 0;
		int ownedPureAntiShipVal = 0;
		int ownedUnderwaterCapableShips = 0;
		int ownedAmphibAntiSubCount = 0;

		for (auto const pOwnB : pHouse->Buildings)
		{
			if (!pOwnB || !pOwnB->IsAlive || pOwnB->InLimbo || !pOwnB->Type
				|| pOwnB->Type->Factory != AbstractType::UnitType || !pOwnB->Type->Naval)
			{
				continue;
			}

			const int sz = GetWaterZoneNearCellV2(pOwnB->GetMapCoords(), 3);
			AddUniqueZoneV2(ownShipyardWaterZones, sz);
			const bool yardOnUsefulWater = NeuralAIv1Muscles::IsUsefulWaterCellForV2(pOwnB->GetMapCoords());
			const bool hitsRealShips = IsZoneInListV2(enemyRealShipWaterZones, sz)
				|| (enemyRealShipWaterZones.empty()
					&& (enemyKnownShipsVal > 0 || crossingSurfaceDanger >= 200)
					&& yardOnUsefulWater);
			const bool hitsNavy = hitsRealShips
				|| IsZoneInListV2(enemyNavalWaterZones, sz)
				|| (enemyNavalWaterZones.empty()
					&& (knownEnemyNavalVal > 0 || crossingSurfaceDanger >= 200)
					&& yardOnUsefulWater);
			const int minDist = lookupMinDistForWaterZone(sz);
			const bool hitsShore = minDist <= maxHouseShipLandRange + 1;
			const bool unscoutedUseful = (knownHostileBuildings == 0) && yardOnUsefulWater;

			if (hitsRealShips)
				anyShipyardReachesEnemyShips = true;

			if (hitsNavy)
				anyShipyardReachesEnemyNavy = true;

			if (minDist < bestShipyardMinEnemyBldDist)
				bestShipyardMinEnemyBldDist = minDist;

			if (hitsShore)
				anyShipyardReachesEnemyShore = true;

			if (hitsNavy || hitsShore || unscoutedUseful)
				anyShipyardUseful = true;
		}

		const bool enemyNavalOutnumbers = knownEnemyNavalVal > ownNavalPower * 2
			&& knownHostileNavalUnits >= 1 && knownEnemyNavalVal >= 1500;
		const bool enemySurfaceSiegeThreat = knownEnemySurfaceSiegeShips >= 2
			|| knownEnemySurfaceSiegeVal >= 3000;
		const bool noUsefulShipyardVsSiegeFleet = enemySurfaceSiegeThreat
			&& enemyNavalOutnumbers
			&& (pHouse->NumShipyards == 0 || !anyShipyardReachesEnemyNavy);

		std::vector<std::pair<int, int>> emptyBridgeDist;
		NeuralAIv1Muscles::ExpandDestroyableLowBridgeZonesForV2(pHouse, ownShipyardWaterZones, emptyBridgeDist);

		std::vector<int> uncoveredEnemyNavalWaterZones;

		for (const int ewz : enemyNavalWaterZones)
		{
			if (ewz > 1 && !IsZoneInListV2(ownShipyardWaterZones, ewz))
				AddUniqueZoneV2(uncoveredEnemyNavalWaterZones, ewz);
		}

		int ownedGroundStealthVehs = 0;
		int ownedHoverAmphibCombatVehs = 0;
		int ownedAntiShipNavalUnits = 0;

		for (auto const pOwnU : UnitClass::Array)
		{
			if (!pOwnU || pOwnU->Owner != pHouse || !pOwnU->IsAlive || pOwnU->InLimbo || !pOwnU->Type)
				continue;

			if (IsAmphibiousAntiSubV2(pOwnU->Type))
				++ownedAmphibAntiSubCount;

			if (IsGroundStealthCombatVehV2(pOwnU->Type))
				++ownedGroundStealthVehs;

			if (IsHoverOrAmphibCombatVehV2(pOwnU->Type))
				++ownedHoverAmphibCombatVehs;

			if (pOwnU->Type->Naval && !IsTransportUnitV2(pOwnU->Type) && !pOwnU->Type->DeploysInto
				&& IsArmedNavalUnitV2(pOwnU->Type)
				&& !IsAAOnlyTechnoTypeV2(pOwnU->Type)
				&& pOwnU->Type->NavalTargeting != NavalTargetingType::Naval_None)
			{
				++ownedAntiShipNavalUnits;
			}

			if (!pOwnU->Type->Naval || IsTransportUnitV2(pOwnU->Type) || pOwnU->Type->DeploysInto
				|| IsAmphibiousLandCapableNavalV2(pOwnU->Type))
			{
				continue;
			}

			++ownedNavalCombatShips;
			const bool shootsAir = CanUnitShootAirV2(pOwnU->Type);

			if (shootsAir)
				++ownedNavalAABoats;

			if (CanUnitHitUnderwaterV2(pOwnU->Type))
				++ownedUnderwaterCapableShips;

			if (GetLandBombardRangeCellsV2(pOwnU->Type) == 0 && !shootsAir)
			{
				++ownedPureAntiShipCount;
				ownedPureAntiShipVal += std::max(0, pOwnU->Type->GetActualCost(pHouse));
			}
		}

		const V2HouseRuntimeState* const pTaskState = GetHouseTaskStateConst(pHouse);
		const bool captureSiteWaiting = NeuralAIv1Muscles::IsCaptureSiteWaitingForV2(pHouse);
		bool hasActiveExpandTask = false;

		if (pTaskState)
		{
			for (auto const& task : pTaskState->ActiveTasks)
			{
				if (task.Primitive == V2PrimitiveId::ExpandOrFortifyZone)
				{
					hasActiveExpandTask = true;
					break;
				}
			}
		}

		int knownUncapturedTechs = 0;
		int knownUncapturedCashTechs = 0;
		int ownedResourceGenBlds = 0;
		int ownedBuildableResourceGenBlds = 0;
		int ownedLongRangeArtyVehs = 0;
		int maxEnemyKnownResGen = 0;
		std::array<int, MAX_HOUSES> enemyKnownResGenByHouse {};
		bool hasKnownHostileImmuneCapturable = false;
		bool hasKnownHostileDestructibleBld = false;
		bool enemyHasKnownGapGenerator = false;

		for (auto const pOwnBld : pHouse->Buildings)
		{
			if (!pOwnBld || !pOwnBld->IsAlive || pOwnBld->InLimbo || !pOwnBld->Type)
				continue;

			if (pOwnBld->Type->UndeploysInto != nullptr
				&& IsLongRangeGroundArtilleryV2(pOwnBld->Type->UndeploysInto))
			{
				++ownedLongRangeArtyVehs;
			}

			if (HasResourceProductionV2(pOwnBld->Type))
			{
				++ownedResourceGenBlds;

				if (pOwnBld->Type->TechLevel >= 0)
					++ownedBuildableResourceGenBlds;
			}
		}

		for (auto const pBld : BuildingClass::Array)
		{
			if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || pBld->Type->InvisibleInGame)
				continue;

			const bool isNeutral = !pBld->Owner || pBld->Owner->IsNeutral();
			const bool isHostile = pBld->Owner && pBld->Owner != pHouse && !pHouse->IsAlliedWith(pBld->Owner) && !isNeutral;

			if (isHostile && !pBld->Type->Insignificant && IsEnemyBuildingKnownToV2(pHouse, pBld))
			{
				if (pBld->Type->GapGenerator && pBld->Type->GapRadiusInCells > 0)
					enemyHasKnownGapGenerator = true;

				if (pBld->Type->TechLevel >= 0 && HasResourceProductionV2(pBld->Type))
				{
					const int ehIdx = pBld->Owner->ArrayIndex;

					if (ehIdx >= 0 && ehIdx < static_cast<int>(MAX_HOUSES))
					{
						++enemyKnownResGenByHouse[static_cast<size_t>(ehIdx)];

						if (enemyKnownResGenByHouse[static_cast<size_t>(ehIdx)] > maxEnemyKnownResGen)
							maxEnemyKnownResGen = enemyKnownResGenByHouse[static_cast<size_t>(ehIdx)];
					}
				}

				if (pBld->Type->Immune && pBld->Type->Capturable)
				{
					hasKnownHostileImmuneCapturable = true;
				}
				else if (!pBld->Type->Immune && !pBld->Type->Wall && !pBld->Type->FirestormWall
					&& !pBld->Type->Gate && !pBld->Type->LaserFence && !pBld->Type->LaserFencePost)
				{
					hasKnownHostileDestructibleBld = true;
				}
			}

			if (!pBld->Type->Capturable)
				continue;

			if (!isNeutral && !(isHostile && IsEnemyBuildingKnownToV2(pHouse, pBld)))
				continue;

			if (isNeutral && !IsCellExploredByV2(pHouse, pBld->GetMapCoords()))
				continue;

			const bool isHostileImmuneObjective = isHostile && pBld->Type->Immune && pBld->Type->Capturable
				&& !pBld->Type->Insignificant;

			const bool isCashTech = pBld->Type->ProduceCashAmount > 0 || pBld->Type->ProduceCashStartup > 0;
			const bool isTechLandmark = isCashTech
				|| pBld->Type->Hospital
				|| pBld->Type->Armory
				|| (pBld->Type->TechLevel < 0 && !pBld->Type->CanBeOccupied && !pBld->Type->ConstructionYard)
				|| isHostileImmuneObjective;

			if (isTechLandmark)
				knownUncapturedTechs++;

			if (isCashTech)
				knownUncapturedCashTechs++;
		}

		int ownedDogs = 0;
		int ownedSuicideInf = 0;
		int ownedEngineers = 0;
		int idleEngineers = 0;
		int ownedSpies = 0;
		int ownedIvanInf = 0;
		int ownedMindControlInf = 0;
		int ownedHealerInf = 0;
		int ownedAAOnlyInf = 0;
		auto getEffectiveCloakSensorRad = [](const TechnoTypeClass* pT) noexcept -> int
		{
			if (!pT)
				return 0;

			if (pT->SensorsSight > 0)
				return pT->SensorsSight;

			if (pT->Sensors)
				return std::max(1, pT->Sight);

			return 0;
		};

		int ownedMobileAAInf = 0;
		int ownedCombatInf = 0;
		int ownedGroundOnlyCombatInf = 0;
		int strandedHomeGroundCombat = 0;
		int ownedDedicatedLandSensors = 0;

		for (auto const pInf : InfantryClass::Array)
		{
			if (!pInf || pInf->Owner != pHouse || !pInf->IsAlive || pInf->InLimbo || !pInf->Type)
				continue;

			if (pInf->Type->DetectDisguise || pInf->Type->DetectDisguiseRange > 0
				|| getEffectiveCloakSensorRad(pInf->Type) >= 3)
			{
				++ownedDedicatedLandSensors;
			}

			if (NeuralAIv1Muscles::IsFootInTransportOp(pHouse, pInf->UniqueID))
			{
				const int infSize = std::clamp(static_cast<int>(pInf->Type->TechnoTypeClass::Size), 1, 15);
				waitingInOpBySize[static_cast<size_t>(infSize)] += infSize;
			}

			if (IsAmphibiousAntiSubV2(pInf->Type))
				++ownedAmphibAntiSubCount;

			if (IsDogInfantryV2(pInf->Type))
				ownedDogs++;
			else if (IsSuicideInfantryV2(pInf->Type))
				ownedSuicideInf++;
			else if (pInf->Type->Engineer)
			{
				ownedEngineers++;

				const bool engInTransportOrEntering = pInf->Transporter != nullptr
					|| pInf->CurrentMission == Mission::Enter
					|| pInf->QueuedMission == Mission::Enter
					|| NeuralAIv1Muscles::IsFootInTransportOp(pHouse, pInf->UniqueID)
					|| NeuralAIv1Muscles::IsFootInLandTaxi(pHouse, pInf->UniqueID);
				const V2TaskLease* const pEngLease = pTaskState
					? FindUnitLeaseConst(*pTaskState, pInf->UniqueID)
					: nullptr;
				const bool engInSpecOps = pEngLease && pEngLease->TaskId != V2TaskNone
					&& pEngLease->PrimitiveId == static_cast<uint8_t>(V2PrimitiveId::SpecOpsZone);

				if (!engInTransportOrEntering && !engInSpecOps
					&& (pInf->CurrentMission == Mission::Guard
						|| pInf->CurrentMission == Mission::Area_Guard
						|| pInf->CurrentMission == Mission::Sleep))
				{
					idleEngineers++;
				}
			}
			else if (IsSpyInfantryV2(pInf->Type))
				ownedSpies++;
			else if (IsIvanBombInfantryV2(pInf->Type))
				ownedIvanInf++;
			else if (IsHealerInfantryV2(pInf->Type))
				ownedHealerInf++;
			else if (IsMindControlOrChaosInfantryV2(pInf->Type))
				ownedMindControlInf++;
			else
			{
				ownedCombatInf++;

				if (!CanInfantryCrossWaterSelfV2(pInf->Type))
				{
					ownedGroundOnlyCombatInf++;

					if (homeGroundZone > 1
						&& MapClass::Instance.GetMovementZoneType(pInf->GetMapCoords(), MovementZone::Normal, pInf->OnBridge) == homeGroundZone)
					{
						strandedHomeGroundCombat++;
					}
				}

				if (CanUnitShootAirV2(pInf->Type))
				{
					ownedMobileAAInf++;
					ownGroundNavalAACap += GetCombatValueV2(pInf->Type, true);
				}

				if (IsAAOnlyTechnoTypeV2(pInf->Type))
					ownedAAOnlyInf++;
			}
		}

		int ownedLandApcs = 0;
		int ownedSupportVehs = 0;
		int ownedParasiteOrSuicideVeh = 0;
		int ownedMindControlVeh = 0;
		int ownedAAOnlyUnits = 0;
		int ownedAAOnlyGroundUnits = 0;
		int ownedAAOnlyNavalUnits = 0;
		int ownedMobileAAVehs = 0;
		int ownedCombatVehs = 0;
		int ownedGroundOnlyCombatVehs = 0;
		int ownedBunkerableTanks = 0;
		int mobileRefineryUnits = 0;
		int waitingFerryMcvSize = 0;

		for (auto const pUnit : UnitClass::Array)
		{
			if (!pUnit || pUnit->Owner != pHouse || !pUnit->IsAlive || pUnit->InLimbo || !pUnit->Type)
				continue;

			if ((!pUnit->Type->Naval || CanVehicleCrossWaterSelfV2(pUnit->Type))
				&& (pUnit->Type->DetectDisguise || pUnit->Type->DetectDisguiseRange > 0
					|| getEffectiveCloakSensorRad(pUnit->Type) >= 3))
			{
				++ownedDedicatedLandSensors;
			}

			if (!IsTransportUnitV2(pUnit->Type) && NeuralAIv1Muscles::IsFootInTransportOp(pHouse, pUnit->UniqueID))
			{
				const int unitSize = std::clamp(static_cast<int>(pUnit->Type->TechnoTypeClass::Size), 1, 15);
				waitingInOpBySize[static_cast<size_t>(unitSize)] += unitSize;
			}

			const bool isHarv = pUnit->Type->Harvester || pUnit->Type->ResourceGatherer || pUnit->Type->Weeder
				|| pUnit->Type->Enslaves != nullptr;
			const bool isMobileRef = pUnit->Type->ResourceDestination
				|| (pUnit->Type->DeploysInto
					&& (pUnit->Type->DeploysInto->Refinery || pUnit->Type->DeploysInto->ResourceDestination));
			const bool isMcv = pUnit->Type->DeploysInto && pUnit->Type->DeploysInto->ConstructionYard;

			if (isHarv)
				ownedHarvesters++;

			if (isMobileRef)
				mobileRefineryUnits++;

			if (isMcv)
			{
				ownsUndeployedMcv++;
				const V2TaskLease* const pMcvLease = pTaskState
					? FindUnitLeaseConst(*pTaskState, pUnit->UniqueID)
					: nullptr;
				const bool isNomadTransit = NeuralAIv1Muscles::IsFootInTransportOp(pHouse, pUnit->UniqueID)
					|| (pMcvLease && (pMcvLease->Mode == V2LeaseMode::TransportOp
						|| (pMcvLease->TaskId != V2TaskNone
							&& pMcvLease->PrimitiveId == static_cast<uint8_t>(V2PrimitiveId::ExpandOrFortifyZone))));

				if (isNomadTransit)
					ownsNomadTransitMcv++;
				else
					ownsIdleUndeployedMcv++;

				// A packed MCV waiting on a shore in a transport operation needs a ferry able to seat it.
				if (NeuralAIv1Muscles::IsFootInTransportOp(pHouse, pUnit->UniqueID))
				{
					const int mcvSize = std::clamp(static_cast<int>(pUnit->Type->TechnoTypeClass::Size), 1, 15);
					waitingFerryMcvSize = std::max(waitingFerryMcvSize, mcvSize);
				}
			}

			if (!isHarv && !isMcv && !IsBaseDeployerUnitV2(pUnit->Type) && CanUnitShootAirV2(pUnit->Type))
			{
				ownGroundNavalAACap += GetCombatValueV2(pUnit->Type, true);

				if (!pUnit->Type->Naval && !IsUnitCarryallV2(pUnit->Type))
					ownedMobileAAVehs++;
			}

			if (IsLongRangeGroundArtilleryV2(pUnit->Type))
				++ownedLongRangeArtyVehs;

			if (IsUnitCarryallV2(pUnit->Type))
			{
				ownedCarryalls++;
				auto const pCarryState = UnitExt::TryFetch(pUnit);
				const bool isCarryallIdle = pUnit->Passengers.NumPassengers == 0
					&& (!pCarryState || (!pCarryState->CarryallCargo && !pCarryState->CarryallTarget))
					&& pUnit->Destination == nullptr
					&& pUnit->Target == nullptr
					&& (pUnit->CurrentMission == Mission::Guard
						|| pUnit->CurrentMission == Mission::Area_Guard
						|| pUnit->CurrentMission == Mission::Sleep
						|| pUnit->CurrentMission == Mission::Unload)
					&& !NeuralAIv1Muscles::IsFootInTransportOp(pHouse, pUnit->UniqueID);

				if (isCarryallIdle)
					idleCarryalls++;
			}
			else if (IsTransportUnitV2(pUnit->Type))
			{
				if (NeuralAIv1Muscles::IsWaterOrAirPassengerTransportTypeForV2(pUnit->Type))
				{
					const int lim = GetFerrySizeLimitBucketV2(pUnit->Type);
					const int seats = std::max(1, static_cast<int>(pUnit->Type->Passengers));

					if (IsFlyingWaveTransportV2(pUnit->Type))
					{
						ownedAirTransports++;
					}
					else
					{
						ownedWaterSurfaceTrans++;

						if (IsSubterraneanTransportUnitV2(pUnit->Type))
							ownedSubTransports++;
					}

					ownedFerryByLimit[static_cast<size_t>(lim)]++;
					ownedFerrySeatsByLimit[static_cast<size_t>(lim)] += seats;

					const bool isFerryIdle = pUnit->Passengers.NumPassengers == 0
						&& pUnit->Destination == nullptr
						&& pUnit->Target == nullptr
						&& (pUnit->CurrentMission == Mission::Guard
							|| pUnit->CurrentMission == Mission::Area_Guard
							|| pUnit->CurrentMission == Mission::Sleep)
						&& !NeuralAIv1Muscles::IsFootInTransportOp(pHouse, pUnit->UniqueID);

					if (isFerryIdle)
					{
						idleWaterAirTransTotal++;
						idleFerryByLimit[static_cast<size_t>(lim)]++;

						if (!pUnit->Type->Naval)
							idleNonNavalFerryByLimit[static_cast<size_t>(lim)]++;
					}
				}
				else
				{
					ownedLandApcs++;
				}
			}
			else if (IsRepairOrUnarmedSupportUnitV2(pUnit->Type))
			{
				ownedSupportVehs++;
			}
			else if (IsParasiteOrSuicideUnitV2(pUnit->Type))
			{
				ownedParasiteOrSuicideVeh++;
			}
			else if (IsMindControlUnitV2(pUnit->Type))
			{
				ownedMindControlVeh++;
			}
			else if (!isHarv && !isMcv && !IsBaseDeployerUnitV2(pUnit->Type))
			{
				ownedCombatVehs++;

				if (!pUnit->Type->Naval && !CanVehicleCrossWaterSelfV2(pUnit->Type))
				{
					ownedGroundOnlyCombatVehs++;

					if (homeGroundZone > 1
						&& MapClass::Instance.GetMovementZoneType(pUnit->GetMapCoords(), MovementZone::Normal, pUnit->OnBridge) == homeGroundZone)
					{
						strandedHomeGroundCombat++;
					}
				}

				if (pUnit->Type->Bunkerable && !pUnit->Type->Naval)
				{
					const auto bLoco = pUnit->Type->Locomotor;
					const bool validBunkerLoco = bLoco == LocomotionClass::CLSIDs::Drive
						|| bLoco == LocomotionClass::CLSIDs::Walk
						|| bLoco == LocomotionClass::CLSIDs::Tunnel
						|| bLoco == LocomotionClass::CLSIDs::Teleport
						|| bLoco == LocomotionClass::CLSIDs::Jumpjet;
					auto const pBnkExt = TechnoTypeExt::Fetch(pUnit->Type);

					if (validBunkerLoco
						&& ((pBnkExt && pBnkExt->BunkerableAnyway)
							|| (pUnit->Type->Turret && pUnit->Type->SpeedType != SpeedType::Hover)))
					{
						ownedBunkerableTanks++;
					}
				}

				if (IsAAOnlyTechnoTypeV2(pUnit->Type))
				{
					ownedAAOnlyUnits++;

					if (pUnit->Type->Naval)
						ownedAAOnlyNavalUnits++;
					else
						ownedAAOnlyGroundUnits++;
				}
			}
		}

		const int effectiveOwnAACap = std::min(force.OwnAACapacity, ownGroundNavalAACap);
		severeAirDeficit = enemyAirPresent
			&& knownEnemyAirVal >= 1200
			&& effectiveOwnAACap < knownEnemyAirVal;

		// Account for in-flight transport builds in Q2, Q3, and Q4 so sibling queues see pending capacity
		for (const size_t uq : { 2u, 3u })
		{
			if (inProg[uq] < 0 || !inProgInLimbo[uq] || inProg[uq] >= UnitTypeClass::Array.Count)
				continue;

			auto const pInProgU = UnitTypeClass::Array.GetItem(inProg[uq]);

			if (!pInProgU)
				continue;

			if (IsUnitCarryallV2(pInProgU))
			{
				ownedCarryalls++;
			}
			else if (IsTransportUnitV2(pInProgU))
			{
				if (NeuralAIv1Muscles::IsWaterOrAirPassengerTransportTypeForV2(pInProgU))
				{
					const int lim = GetFerrySizeLimitBucketV2(pInProgU);
					const int seats = std::max(1, static_cast<int>(pInProgU->Passengers));

					if (IsFlyingWaveTransportV2(pInProgU))
					{
						ownedAirTransports++;
					}
					else
					{
						ownedWaterSurfaceTrans++;

						if (IsSubterraneanTransportUnitV2(pInProgU))
							ownedSubTransports++;
					}

					ownedFerryByLimit[static_cast<size_t>(lim)]++;
					ownedFerrySeatsByLimit[static_cast<size_t>(lim)] += seats;
				}
				else
				{
					ownedLandApcs++;
				}
			}
		}

		if (inProg[4] >= 0 && inProgInLimbo[4] && inProg[4] < AircraftTypeClass::Array.Count)
		{
			auto const pInProgA = AircraftTypeClass::Array.GetItem(inProg[4]);

			if (pInProgA)
			{
				if (IsCarryallAircraftV2(pInProgA))
				{
					ownedCarryalls++;
				}
				else if (IsAirTransportV2(pInProgA))
				{
					const int lim = GetFerrySizeLimitBucketV2(pInProgA);
					const int seats = std::max(1, static_cast<int>(pInProgA->Passengers));
					ownedAirTransports++;
					ownedFerryByLimit[static_cast<size_t>(lim)]++;
					ownedFerrySeatsByLimit[static_cast<size_t>(lim)] += seats;
				}
			}
		}

		int ownedHeavyFerrySeats = 0;

		for (int lim = 3; lim <= 15; ++lim)
			ownedHeavyFerrySeats += ownedFerrySeatsByLimit[static_cast<size_t>(lim)];

		// Colonization ferry floor: a spare MCV waits in a crossing operation while the house owns (or
		// builds) no transport able to seat it, so Q2/Q3 build one before anything else.
		int mcvCapableFerries = ownedCarryalls;

		for (int lim = std::max(1, waitingFerryMcvSize); waitingFerryMcvSize > 0 && lim <= 15; ++lim)
			mcvCapableFerries += ownedFerryByLimit[static_cast<size_t>(lim)];

		const bool needMcvFerry = waitingFerryMcvSize > 0 && mcvCapableFerries == 0;
		bool mcvFerryForced = false;

		bool hasBuildableMcvFerry = false;

		if (needMcvFerry)
		{
			if (pHouse->NumWarFactories > 0 || pHouse->NumShipyards > 0)
			{
				for (auto const pUT : UnitTypeClass::Array)
				{
					if (!pUT)
						continue;

					const bool seatsMcv = IsUnitCarryallV2(pUT)
						|| (IsTransportUnitV2(pUT)
							&& NeuralAIv1Muscles::IsWaterOrAirPassengerTransportTypeForV2(pUT)
							&& !pUT->OpenTopped
							&& pUT->Passengers >= waitingFerryMcvSize
							&& static_cast<int>(pUT->SizeLimit) >= waitingFerryMcvSize);

					if (!seatsMcv)
						continue;

					if (!NeuralAIv1Muscles::CanBuildUnderHumanRules(pHouse, pUT)
						|| NeuralAI::PracticeRefusesFactoryType(pHouse, pUT)
						|| NeuralAIv1Muscles::IsProductionBanned(pHouse, pUT->Naval ? 3 : 1, pUT->ArrayIndex))
					{
						continue;
					}

					if (HasStartableFactoryForCandidateV2(pHouse, pUT, AbstractType::UnitType, pUT->Naval, ownedDockingAircraft, false))
					{
						hasBuildableMcvFerry = true;
						break;
					}
				}
			}

			if (!hasBuildableMcvFerry && pHouse->NumAirpads > 0)
			{
				for (auto const pAT : AircraftTypeClass::Array)
				{
					if (!pAT)
						continue;

					const bool seatsMcvAir = IsCarryallAircraftV2(pAT)
						|| (IsAirTransportV2(pAT)
							&& !pAT->OpenTopped
							&& pAT->Passengers >= waitingFerryMcvSize
							&& static_cast<int>(pAT->SizeLimit) >= waitingFerryMcvSize);

					if (!seatsMcvAir)
						continue;

					if (!NeuralAIv1Muscles::CanBuildUnderHumanRules(pHouse, pAT)
						|| NeuralAI::PracticeRefusesFactoryType(pHouse, pAT)
						|| NeuralAIv1Muscles::IsProductionBanned(pHouse, 4, pAT->ArrayIndex))
					{
						continue;
					}

					if (HasStartableFactoryForCandidateV2(pHouse, pAT, AbstractType::AircraftType, false, ownedDockingAircraft, false))
					{
						hasBuildableMcvFerry = true;
						break;
					}
				}
			}
		}

		const int effectiveRefineries = ownedRefineries + mobileRefineryUnits;
		const bool rawSavingForMcvFerry = needMcvFerry
			&& hasBuildableMcvFerry
			&& !outPool.InBlackout && !outPool.ZeroIncome && effectiveRefineries >= 1
			&& (graphNodes == 0u || graph.NodeStats[0].OwnUnderAttackUrgency == 0)
			&& money < 1600;
		bool savingForMcvFerry = false;

		if (auto* const pTaskStateMut = GetHouseTaskState(pHouse))
		{
			const int32_t nowFrame = Unsorted::CurrentFrame;

			if (!needMcvFerry || !hasBuildableMcvFerry)
			{
				pTaskStateMut->McvFerrySaveStartFrame = -1;
			}
			else if (rawSavingForMcvFerry)
			{
				if (pTaskStateMut->McvFerrySaveStartFrame < 0 || nowFrame < pTaskStateMut->McvFerrySaveStartFrame)
					pTaskStateMut->McvFerrySaveStartFrame = nowFrame;

				if (nowFrame - pTaskStateMut->McvFerrySaveStartFrame < 900)
					savingForMcvFerry = true;
			}
		}
		const int reqSizeLimit = std::max(1, maxWaitingWaterUnitSize);
		WaveFerryContextV2 ferryCtx {};
		ferryCtx.OwnedByLimit = ownedFerryByLimit;
		ferryCtx.IdleByLimit = idleFerryByLimit;
		ferryCtx.IdleNonNavalByLimit = idleNonNavalFerryByLimit;
		ferryCtx.SeatsByLimit = ownedFerrySeatsByLimit;
		ferryCtx.WaitingInOpBySize = waitingInOpBySize;
		ferryCtx.CrossingNeedTypes = &crossingNeedTypes;
		ferryCtx.MissingPrereqBlds = &crossingMissingPrereqBlds;
		ferryCtx.OwnedWaterSurfaceTrans = ownedWaterSurfaceTrans;
		ferryCtx.OwnedAirTransports = ownedAirTransports;
		ferryCtx.OwnedSubTransports = ownedSubTransports;
		ferryCtx.OwnedCombatInf = ownedCombatInf;
		ferryCtx.Money = money;
		ferryCtx.IdleWaterAirTransTotal = idleWaterAirTransTotal;
		ferryCtx.OwnedHeavyFerrySeats = ownedHeavyFerrySeats;
		ferryCtx.WaitingWaterTotalSize = waitingWaterTotalSize;
		ferryCtx.MaxWaitingWaterUnitSize = maxWaitingWaterUnitSize;
		ferryCtx.ReqSizeLimit = reqSizeLimit;
		ferryCtx.CrossingSurfaceDanger = crossingSurfaceDanger;
		ferryCtx.CrossingAirDanger = crossingAirDanger;
		ferryCtx.OwnedHarvesters = ownedHarvesters;
		ferryCtx.MaxHarvs = std::clamp(effectiveRefineries * 2, 2, 32);
		ferryCtx.MapNeedsWaterTransport = mapNeedsWaterTransport;
		ferryCtx.HasActiveWaterCrossingNeed = hasActiveWaterCrossingNeed;
		const bool seaBlockadedOrContested = (enemyKnownShipsVal > ownNavalPower)
			|| (crossingSurfaceDanger >= 200 && ownedNavalCombatShips < 8);
		ferryCtx.NeedFirstShipyard = pHouse->NumShipyards == 0
			&& ((!anyGroundReachFront && mapNeedsWaterTransport)
				|| (hasActiveWaterCrossingNeed && hasBuildableShipyardTransport));
		ferryCtx.ProtectBeachheadShipyard = ferryCtx.NeedFirstShipyard
			|| (((!anyGroundReachFront && (mapNeedsWaterTransport || hasActiveWaterCrossingNeed)) || seaBlockadedOrContested)
				&& anyShipyardUseful
				&& pHouse->NumShipyards < 4 && effectiveRefineries >= 3 && money >= 2500);
		ferryCtx.CounterFleetPriority = seaBlockadedOrContested;

		const bool contestWaterOrBeachhead = (!anyGroundReachFront && mapNeedsWaterTransport)
			|| hasActiveWaterCrossingNeed
			|| enemyKnownShipsVal > 0
			|| seaBlockadedOrContested;
		const bool strandedWithoutCrossing = graphNodes > 1u
			&& !anyGroundReachFront
			&& (mapNeedsWaterTransport || hasActiveWaterCrossingNeed)
			&& pHouse->NumShipyards == 0
			&& (ownedWaterSurfaceTrans + ownedAirTransports + ownedCarryalls) == 0;
		const bool throttleStrandedGroundSpam = strandedWithoutCrossing
			&& (graphNodes == 0u || graph.NodeStats[0].OwnUnderAttackUrgency == 0);
		bool anyShipyardPlaceableNow = false;
		bool allowCoastalBeachheadMcv = false;

		if (strandedWithoutCrossing)
		{
			if (pHouse->ConYards.Count > 0 && NeuralAIv1Muscles::HasBuildableWaterNearBase(pHouse))
			{
				for (auto const pBld : BuildingTypeClass::Array)
				{
					if (!pBld || !pBld->Selectable || FactoryCapCategoryV2(pBld) != 2)
						continue;

					if (HouseExt::IsDisabledFromShell(pHouse, pBld)
						|| NeuralAI::PracticeRefusesFactoryType(pHouse, pBld)
						|| !NeuralAIv1Muscles::CanBuildUnderHumanRules(pHouse, pBld)
						|| NeuralAIv1Muscles::IsProductionBanned(pHouse, 0, pBld->ArrayIndex)
						|| IsBuildingPlacementOnCooldownForV2(pHouse, pBld->ArrayIndex))
					{
						continue;
					}

					if (NeuralAIv1Muscles::GetPlannedNavalBuildCellForV2(pHouse, pBld) != CellStruct::Empty)
					{
						anyShipyardPlaceableNow = true;
						break;
					}
				}
			}

			if (!anyShipyardPlaceableNow)
			{
				const CellStruct beachAnchor = NeuralAIv1Muscles::FindNearestCoastalBeachheadAnchorForV2(pHouse);

				if (beachAnchor != CellStruct::Empty)
				{
					const int nowFrame = Unsorted::CurrentFrame;
					const int beachZone = MapClass::Instance.CoordinatesLegal(beachAnchor)
						? MapClass::Instance.GetMovementZoneType(beachAnchor, MovementZone::Normal, false)
						: homeGroundZone;
					ZoneBuildDirective beachDir {};
					beachDir.TaskId = V2TaskNone;
					beachDir.TargetNodeId = 0u;
					beachDir.Kind = V2BuildDirectiveKind::NavalYard;
					beachDir.Priority = 4u;
					beachDir.AnchorCell = beachAnchor;
					beachDir.GroundZone = beachZone;
					beachDir.CreatedFrame = nowFrame;
					beachDir.UntilFrame = nowFrame + 2400;
					beachDir.NoRoomUntilFrame = -1;
					beachDir.BuildingsPlaced = 0u;
					beachDir.BuildingsWanted = 3u;

					if (pTaskState)
					{
						for (auto const& d : pTaskState->BuildDirectives)
						{
							if (d.Kind == V2BuildDirectiveKind::NavalYard
								&& d.TargetNodeId == 0u
								&& d.UntilFrame > nowFrame
								&& d.BuildingsPlaced < d.BuildingsWanted)
							{
								beachDir.CreatedFrame = d.CreatedFrame;
								beachDir.BuildingsPlaced = d.BuildingsPlaced;
								break;
							}
						}
					}

					SetZoneBuildDirective(pHouse, beachDir);

					if (ownsUndeployedMcv == 0)
					{
						int minCyDistSq = INT32_MAX;

						for (auto const pCy : pHouse->ConYards)
						{
							if (!pCy || !pCy->IsAlive || pCy->InLimbo)
								continue;

							const CellStruct cyc = pCy->GetMapCoords();
							const int dx = static_cast<int>(cyc.X) - static_cast<int>(beachAnchor.X);
							const int dy = static_cast<int>(cyc.Y) - static_cast<int>(beachAnchor.Y);
							const int d2 = dx * dx + dy * dy;

							if (d2 < minCyDistSq)
								minCyDistSq = d2;
						}

						if (minCyDistSq >= 18 * 18)
							allowCoastalBeachheadMcv = true;
					}
				}
			}
		}

		// Disconnected enemy naval basin directive: guide coastal base crawl and Naval Yard
		// placement toward the nearest explored shore bordering an enemy naval basin where
		// our existing Shipyards cannot reach.
		if (!uncoveredEnemyNavalWaterZones.empty() && hasUndefeatedHostile && pHouse->ConYards.Count > 0)
		{
			std::vector<CellStruct> ownBaseAnchors;
			std::vector<int> ownBaseGroundZones;
			ownBaseAnchors.reserve(16);

			for (auto const pCy : pHouse->ConYards)
			{
				if (!pCy || !pCy->IsAlive || pCy->InLimbo)
					continue;

				const CellStruct cyc = pCy->GetMapCoords();
				const int z = MapClass::Instance.GetMovementZoneType(cyc, MovementZone::Normal, pCy->OnBridge);

				if (z > 1)
				{
					ownBaseAnchors.push_back(cyc);
					AddUniqueZoneV2(ownBaseGroundZones, z);
				}
			}

			if (ownBaseAnchors.empty() && homeGroundZone > 1)
			{
				const CellStruct bc = pHouse->GetBaseCenter();

				if (bc != CellStruct::Empty && MapClass::Instance.CoordinatesLegal(bc))
				{
					ownBaseAnchors.push_back(bc);
					AddUniqueZoneV2(ownBaseGroundZones, homeGroundZone);
				}
			}

			CellStruct bestUncoveredShore = CellStruct::Empty;
			int bestUncoveredShoreDist = INT32_MAX;

			auto evaluateUncoveredShoreCell = [&](const CellStruct& cand) noexcept
			{
				if (!MapClass::Instance.IsWithinUsableArea(cand, true) || !IsCellExploredByV2(pHouse, cand))
					return;

				auto const pCell = MapClass::Instance.TryGetCellAt(cand);

				if (!pCell || pCell->GetBuilding() != nullptr || pCell->GetTerrain(false) != nullptr
					|| pCell->LandType == LandType::Water || pCell->LandType == LandType::Beach
					|| pCell->LandType == LandType::Rock || pCell->LandType == LandType::Wall
					|| pCell->ContainsBridge())
				{
					return;
				}

				const int gz = MapClass::Instance.GetMovementZoneType(cand, MovementZone::Normal, false);

				if (!IsZoneInListV2(ownBaseGroundZones, gz))
					return;

				if (!pCell->IsClearToMove(SpeedType::Track, true, true, -1, MovementZone::Normal, -1, false))
					return;

				int minAnchorDist = INT32_MAX;

				for (auto const& a : ownBaseAnchors)
				{
					const int d = std::abs(static_cast<int>(cand.X) - static_cast<int>(a.X))
						+ std::abs(static_cast<int>(cand.Y) - static_cast<int>(a.Y));

					if (d < minAnchorDist)
						minAnchorDist = d;
				}

				if (minAnchorDist > bestUncoveredShoreDist)
					return;

				if (minAnchorDist == bestUncoveredShoreDist && bestUncoveredShore != CellStruct::Empty
					&& (cand.Y > bestUncoveredShore.Y
						|| (cand.Y == bestUncoveredShore.Y && cand.X >= bestUncoveredShore.X)))
				{
					return;
				}

				bool touchesUncoveredBasin = false;

				for (int dy = -3; dy <= 3 && !touchesUncoveredBasin; ++dy)
				{
					for (int dx = -3; dx <= 3; ++dx)
					{
						if (std::max(std::abs(dx), std::abs(dy)) < 2)
							continue;

						const CellStruct wc { static_cast<short>(cand.X + dx), static_cast<short>(cand.Y + dy) };

						if (!MapClass::Instance.CoordinatesLegal(wc) || !IsCellExploredByV2(pHouse, wc))
							continue;

						const int wz = MapClass::Instance.GetMovementZoneType(wc, MovementZone::Water, false);

						if (IsZoneInListV2(uncoveredEnemyNavalWaterZones, wz))
						{
							touchesUncoveredBasin = true;
							break;
						}
					}
				}

				if (touchesUncoveredBasin)
				{
					bestUncoveredShoreDist = minAnchorDist;
					bestUncoveredShore = cand;
				}
			};

			if (!ownBaseAnchors.empty())
			{
				int scannedSeeds = 0;

				for (auto const& seed : knownEnemyNavalCells)
				{
					if (!IsZoneInListV2(uncoveredEnemyNavalWaterZones, seed.second))
						continue;

					if (scannedSeeds >= 12)
						break;

					++scannedSeeds;
					const CellStruct sc = seed.first;

					for (int dy = -32; dy <= 32; dy += 2)
					{
						for (int dx = -32; dx <= 32; dx += 2)
						{
							evaluateUncoveredShoreCell(CellStruct {
								static_cast<short>(sc.X + dx),
								static_cast<short>(sc.Y + dy)
							});
						}
					}
				}

				int minX = ownBaseAnchors[0].X;
				int maxX = ownBaseAnchors[0].X;
				int minY = ownBaseAnchors[0].Y;
				int maxY = ownBaseAnchors[0].Y;

				for (auto const& a : ownBaseAnchors)
				{
					if (a.X < minX)
						minX = a.X;

					if (a.X > maxX)
						maxX = a.X;

					if (a.Y < minY)
						minY = a.Y;

					if (a.Y > maxY)
						maxY = a.Y;
				}

				const int scanX0 = std::max(2, minX - 84);
				const int scanX1 = maxX + 84;
				const int scanY0 = std::max(2, minY - 84);
				const int scanY1 = maxY + 84;

				for (int cy = scanY0; cy <= scanY1; cy += 3)
				{
					for (int cx = scanX0; cx <= scanX1; cx += 3)
					{
						evaluateUncoveredShoreCell(CellStruct {
							static_cast<short>(cx),
							static_cast<short>(cy)
						});
					}
				}
			}

			if (bestUncoveredShore == CellStruct::Empty && pHouse->NumShipyards == 0)
				bestUncoveredShore = NeuralAIv1Muscles::FindNearestCoastalBeachheadAnchorForV2(pHouse);

			if (bestUncoveredShore != CellStruct::Empty)
			{
				const int nowFrame = Unsorted::CurrentFrame;
				const int shoreZone = MapClass::Instance.CoordinatesLegal(bestUncoveredShore)
					? MapClass::Instance.GetMovementZoneType(bestUncoveredShore, MovementZone::Normal, false)
					: homeGroundZone;
				ZoneBuildDirective basinDir {};
				basinDir.TaskId = V2TaskNone;
				basinDir.TargetNodeId = 250u;
				basinDir.Kind = V2BuildDirectiveKind::NavalYard;
				basinDir.Priority = 5u;
				basinDir.AnchorCell = bestUncoveredShore;
				basinDir.GroundZone = shoreZone;
				basinDir.CreatedFrame = nowFrame;
				basinDir.UntilFrame = nowFrame + 2400;
				basinDir.NoRoomUntilFrame = -1;
				basinDir.BuildingsPlaced = 0u;
				basinDir.BuildingsWanted = 2u;

				if (pTaskState)
				{
					for (auto const& d : pTaskState->BuildDirectives)
					{
						if (d.Kind == V2BuildDirectiveKind::NavalYard
							&& d.TargetNodeId == 250u
							&& d.UntilFrame > nowFrame
							&& d.BuildingsPlaced < d.BuildingsWanted)
						{
							basinDir.CreatedFrame = d.CreatedFrame;
							basinDir.BuildingsPlaced = d.BuildingsPlaced;
							break;
						}
					}
				}

				SetZoneBuildDirective(pHouse, basinDir);
			}
		}
		else if (auto* const pTaskStateMut = GetHouseTaskState(pHouse))
		{
			for (auto& d : pTaskStateMut->BuildDirectives)
			{
				if (d.Kind == V2BuildDirectiveKind::NavalYard && d.TargetNodeId == 250u)
					d.Kind = V2BuildDirectiveKind::None;
			}
		}

		// Enemy-island beachhead & forward-production tracker (100% fog-fair, mod-agnostic):
		// detects off-home islands holding known enemy bases; when we hold a build hub there (via
		// beachhead MCV or Engineer capture) lacking a local War Factory or Barracks, immediately
		// arm ForwardFactory (Priority 5) so Q0 builds factories on the enemy island and Primary
		// factory switching spawns new armies directly inside enemy territory instead of by boat.
		std::vector<int> enemyIslandZones;
		std::vector<int> enemyIslandOwnCombat;
		bool hasEnemyIslandWarFactory = false;
		bool enemyIslandNeedsWf = false;
		bool enemyIslandNeedsBar = false;
		bool beachheadMissingFirstWf = false;
		bool beachheadMissingFirstBar = false;
		int beachheadWantedFactories = 0;
		bool needEnemyIslandBeachheadMcv = false;
		CellStruct beachheadHubCell = CellStruct::Empty;
		int beachheadHubZone = -1;

		for (uint8_t ni = 1u; ni < graphNodes; ++ni)
		{
			const int nz = graph.NodeMeta[ni].GroundZone;

			if (nz <= 1 || nz == homeGroundZone)
				continue;

			if ((graph.EdgeMatrix[0][ni] & (EdgeBit::SameGroundZone | EdgeBit::IntactBridge)) != 0u)
				continue;

			if (graph.NodeStats[ni].EnemyBuildingCost > 0
				|| (graph.NodeMeta[ni].AnchorFlags & AnchorEnemyBase) != 0u)
			{
				if (!IsZoneInListV2(enemyIslandZones, nz))
				{
					enemyIslandZones.push_back(nz);
					enemyIslandOwnCombat.push_back(0);
				}
			}
		}

		if (!enemyIslandZones.empty())
		{
			for (uint8_t ni = 1u; ni < graphNodes; ++ni)
			{
				const int nz = graph.NodeMeta[ni].GroundZone;

				for (size_t ei = 0u; ei < enemyIslandZones.size(); ++ei)
				{
					if (enemyIslandZones[ei] == nz)
					{
						enemyIslandOwnCombat[ei] += graph.NodeStats[ni].OwnGroundPower;
						break;
					}
				}
			}

			std::vector<bool> zoneHasHub(enemyIslandZones.size(), false);
			std::vector<int> zoneWfCount(enemyIslandZones.size(), 0);
			std::vector<int> zoneBarCount(enemyIslandZones.size(), 0);
			std::vector<CellStruct> zoneHubCell(enemyIslandZones.size(), CellStruct::Empty);

			for (auto const pOwnB : pHouse->Buildings)
			{
				if (!pOwnB || !pOwnB->IsAlive || pOwnB->InLimbo || !pOwnB->Type)
					continue;

				const CellStruct bc = pOwnB->GetMapCoords();
				const int bz = MapClass::Instance.GetMovementZoneType(bc, MovementZone::Normal, pOwnB->OnBridge);

				if (bz <= 1 || bz == homeGroundZone)
					continue;

				for (size_t ei = 0u; ei < enemyIslandZones.size(); ++ei)
				{
					if (enemyIslandZones[ei] != bz)
						continue;

					if (pOwnB->Type->ConstructionYard || pOwnB->Type->BaseNormal
						|| BuildingTypeExt::IsAIBaseNormal(pOwnB->Type))
					{
						zoneHasHub[ei] = true;

						if (zoneHubCell[ei] == CellStruct::Empty || pOwnB->Type->ConstructionYard)
							zoneHubCell[ei] = bc;
					}

					if (pOwnB->Type->Factory == AbstractType::UnitType && !pOwnB->Type->Naval)
					{
						zoneWfCount[ei]++;
						hasEnemyIslandWarFactory = true;
					}

					if (pOwnB->Type->Factory == AbstractType::InfantryType)
						zoneBarCount[ei]++;

					break;
				}
			}

			const bool ownsAnyHeavyMcvCarrier = ownedCarryalls > 0 || ownedHeavyFerrySeats >= 3;
			const int targetBeachheadWf = (money >= 8000 || pHouse->NumWarFactories >= 6) ? 2 : 1;
			const int targetBeachheadBar = (money >= 8000 || pHouse->NumBarracks >= 6) ? 2 : 1;

			for (size_t ei = 0u; ei < enemyIslandZones.size(); ++ei)
			{
				if (zoneHasHub[ei])
				{
					const int needWf = std::max(0, targetBeachheadWf - zoneWfCount[ei]);
					const int needBar = std::max(0, targetBeachheadBar - zoneBarCount[ei]);

					if (needWf > 0 || needBar > 0)
					{
						if (needWf > 0)
						{
							enemyIslandNeedsWf = true;

							if (zoneWfCount[ei] == 0)
								beachheadMissingFirstWf = true;
						}

						if (needBar > 0)
						{
							enemyIslandNeedsBar = true;

							if (zoneBarCount[ei] == 0)
								beachheadMissingFirstBar = true;
						}

						if (beachheadHubCell == CellStruct::Empty && zoneHubCell[ei] != CellStruct::Empty)
						{
							beachheadHubCell = zoneHubCell[ei];
							beachheadHubZone = enemyIslandZones[ei];
							beachheadWantedFactories = std::clamp(needWf + needBar, 1, 4);
						}
					}
				}
				else if (ownsAnyHeavyMcvCarrier
					&& (enemyIslandOwnCombat[ei] >= 1000 || (ownedCombatVehs + ownedCombatInf / 2) >= 18))
				{
					needEnemyIslandBeachheadMcv = true;
				}
			}
		}

		if ((enemyIslandNeedsWf || enemyIslandNeedsBar) && beachheadHubCell != CellStruct::Empty
			&& beachheadHubZone > 1 && pHouse->ConYards.Count > 0)
		{
			const int32_t beachNowFrame = Unsorted::CurrentFrame;
			ZoneBuildDirective fwdDir {};
			fwdDir.TaskId = 0u;
			fwdDir.TargetNodeId = 251u;
			fwdDir.Kind = V2BuildDirectiveKind::ForwardFactory;
			fwdDir.Priority = 5u;
			fwdDir.AnchorCell = beachheadHubCell;
			fwdDir.GroundZone = beachheadHubZone;
			fwdDir.CreatedFrame = beachNowFrame;
			fwdDir.UntilFrame = beachNowFrame + 2400;
			fwdDir.NoRoomUntilFrame = -1;
			fwdDir.BuildingsPlaced = 0u;
			fwdDir.BuildingsWanted = static_cast<uint8_t>(std::clamp(beachheadWantedFactories, 1, 4));

			if (pTaskState)
			{
				for (auto const& d : pTaskState->BuildDirectives)
				{
					if (d.Kind == V2BuildDirectiveKind::ForwardFactory
						&& d.TargetNodeId == 251u
						&& d.GroundZone == beachheadHubZone
						&& d.UntilFrame > beachNowFrame
						&& d.BuildingsPlaced < d.BuildingsWanted)
					{
						fwdDir.CreatedFrame = d.CreatedFrame;
						fwdDir.BuildingsPlaced = d.BuildingsPlaced;
						break;
					}
				}
			}

			SetZoneBuildDirective(pHouse, fwdDir);
		}
		else if (auto* const pTaskStateMut = GetHouseTaskState(pHouse))
		{
			for (auto& d : pTaskStateMut->BuildDirectives)
			{
				if (d.Kind == V2BuildDirectiveKind::ForwardFactory && d.TargetNodeId == 251u)
					d.Kind = V2BuildDirectiveKind::None;
			}
		}

		// Isolated home-island status: while no enemy is ground-reachable and we have not yet
		// established a forward War Factory on an enemy island, cap home-island ground factories
		// and ground-only troop mass proportionally to real ferry capacity so cash flows into
		// transports, warships, and water-crossing flyers/amphibians instead of saturating the island.
		const int totalFerriesOwnedNow = ownedWaterSurfaceTrans + ownedAirTransports + ownedCarryalls;
		const bool islandWithoutForwardFactory = graphNodes > 1u
			&& !anyGroundReachFront
			&& !hasEnemyIslandWarFactory
			&& (mapNeedsWaterTransport || hasActiveWaterCrossingNeed)
			&& (graphNodes == 0u || graph.NodeStats[0].OwnUnderAttackUrgency == 0);

		// Fog-fair Remnant-Cleanup Production mode: once every known hostile production/defense
		// structure is gone (neutral captures like oil derricks do not block cleanup), focus
		// production onto anti-sub/amphibious hunters, uncovered-basin Naval Yards, or AA.
		const bool homeQuietForRemnant = graphNodes == 0u || graph.NodeStats[0].OwnUnderAttackUrgency == 0;
		const bool remnantCleanupActive = pHouse->Buildings.Count >= 3
			&& hasUndefeatedHostile
			&& (pHouse->TotalKilledBuildings >= 3 || Unsorted::CurrentFrame >= 10800)
			&& knownHostileLandProdOrDefBlds == 0;
		const bool remnantNeedAntiSub = remnantCleanupActive
			&& ((knownHostileUnderwaterUnits > 0)
				|| (knownHostileNavalUnits > 0 && !anyShipyardReachesEnemyNavy)
				|| (knownHostileLandBuildings == 0 && knownHostileGroundUnits == 0
					&& (knownHostileNavalUnits > 0 || knownEnemyNavalBases > 0))
				|| (knownHostileGroundUnits == 0 && knownHostileAirUnits == 0 && knownHostileLandBuildings == 0
					&& (mapNeedsWaterTransport || pHouse->NumShipyards > 0
						|| NeuralAIv1Muscles::HasBuildableWaterNearBase(pHouse))));
		const bool remnantNeedAntiAir = remnantCleanupActive
			&& knownHostileAirUnits > 0
			&& knownHostileGroundUnits == 0
			&& knownHostileNavalUnits == 0
			&& knownHostileLandBuildings == 0;
		const bool remnantNeedLandSweep = remnantCleanupActive
			&& knownHostileLandBuildings == 0
			&& knownHostileGroundUnits == 0
			&& knownHostileNavalUnits == 0
			&& knownHostileAirUnits == 0;
		const int remnantDryFrames = (remnantNeedLandSweep && pTaskState
			&& pTaskState->LastKnownHostileAnyFrame >= 0
			&& Unsorted::CurrentFrame >= pTaskState->LastKnownHostileAnyFrame)
			? (Unsorted::CurrentFrame - pTaskState->LastKnownHostileAnyFrame)
			: 0;
		const int wantedRemnantLandSensors = std::clamp(2 + remnantDryFrames / 900, 2, 8);
		const bool remnantFocusEcoAndProd = remnantCleanupActive
			&& (effectiveRefineries >= 4 || money >= 8000)
			&& homeQuietForRemnant;

		if (mapNeedsWaterTransport || hasActiveWaterCrossingNeed)
		{
			if (pHouse->NumWarFactories > 0 || pHouse->NumShipyards > 0)
			{
				for (auto const pUT : UnitTypeClass::Array)
				{
					if (!pUT || IsUnitCarryallV2(pUT) || !IsTransportUnitV2(pUT)
						|| !NeuralAIv1Muscles::IsWaterOrAirPassengerTransportTypeForV2(pUT))
					{
						continue;
					}

					if (pUT->Naval ? (pHouse->NumShipyards <= 0) : (pHouse->NumWarFactories <= 0))
						continue;

					if (!NeuralAIv1Muscles::CanBuildUnderHumanRules(pHouse, pUT)
						|| NeuralAI::PracticeRefusesFactoryType(pHouse, pUT)
						|| NeuralAIv1Muscles::IsProductionBanned(pHouse, pUT->Naval ? 3 : 1, pUT->ArrayIndex))
					{
						continue;
					}

					const int lim = GetFerrySizeLimitBucketV2(pUT);

					if (lim >= 3)
						ferryCtx.HasBuildableHeavyFerry = true;

					if (lim >= reqSizeLimit)
					{
						if (IsFlyingWaveTransportV2(pUT) || IsSubterraneanTransportUnitV2(pUT))
							ferryCtx.HasBuildableAirOrSubForReq = true;

						if (!IsFlyingWaveTransportV2(pUT))
							ferryCtx.HasBuildableSurfaceOrSubForReq = true;
					}
				}
			}

			if (pHouse->NumAirpads > 0)
			{
				for (auto const pAT : AircraftTypeClass::Array)
				{
					if (!pAT || !IsAirTransportV2(pAT))
						continue;

					if ((pAT->AirportBound || pAT->Dock.Count > 0) && ownedDockingAircraft >= pHouse->AirportDocks)
						continue;

					if (!NeuralAIv1Muscles::CanBuildUnderHumanRules(pHouse, pAT)
						|| NeuralAI::PracticeRefusesFactoryType(pHouse, pAT)
						|| NeuralAIv1Muscles::IsProductionBanned(pHouse, 4, pAT->ArrayIndex))
					{
						continue;
					}

					const int lim = GetFerrySizeLimitBucketV2(pAT);

					if (lim >= 3)
						ferryCtx.HasBuildableHeavyFerry = true;

					if (lim >= reqSizeLimit)
						ferryCtx.HasBuildableAirOrSubForReq = true;
				}
			}
		}

		const int ownedRealCombatUnits = ownedCombatVehs + ownedCombatInf / 2;

		// Demand-driven Carryall production (user directive):
		// - If any Carryall (aircraft or unit) is free/idle, never build another.
		// - If 0 Carryalls are owned, allow 1 standby/first Carryall.
		// - If all owned Carryalls are currently busy (idleCarryalls == 0) AND a lift is requested,
		//   allow producing another Carryall — scaling naturally on demand (safety fuse 12 against frozen flight edge cases).
		int pendingCarryallDemand = NeuralAIv1Muscles::CountPendingCarryallDemand(pHouse);

		if (mapNeedsWaterTransport && ownsUndeployedMcv > 0)
			pendingCarryallDemand++;

		if (waitingWaterTotalSize > 0 && maxWaitingWaterUnitSize >= 3 && ownedHeavyFerrySeats == 0)
			pendingCarryallDemand++;

		constexpr int MaxCarryallSafetyFuse = 12;
		const bool allowAnotherCarryall = (idleCarryalls == 0)
			&& (ownedCarryalls < MaxCarryallSafetyFuse)
			&& (ownedCarryalls == 0 || pendingCarryallDemand > 0);

		const bool hasActiveIncome = campaignRestricted
			|| (ownedHarvesters > 0 && effectiveRefineries > 0)
			|| ownedCashProduces > 0;
		// Distinguish genuine power deficit from temporary Spy/EMP PowerBlackoutTimer (where engine forces PowerOutput=0
		// even when ample power plants already exist, so building more plants cannot end the timer).
		const bool isTimedPowerBlackout = pHouse->PowerBlackoutTimer.GetTimeLeft() > 0;
		const int effPowerOutput = isTimedPowerBlackout
			? std::max(pHouse->PowerOutput, nominalPowerOutput)
			: pHouse->PowerOutput;
		const int netPower = effPowerOutput - pHouse->PowerDrain;
		outPool.InBlackout = pHouse->PowerDrain > 0 && effPowerOutput < pHouse->PowerDrain;
		outPool.ZeroIncome = !hasActiveIncome;

		// Pre-pass: compute minimum legal income-recovery cost when economy has no active income
		int minRefCost = INT32_MAX;
		int minHarvCost = INT32_MAX;

		if (!hasActiveIncome)
		{
			if (effectiveRefineries == 0 && pHouse->ConYards.Count > 0)
			{
				for (auto const pBld : BuildingTypeClass::Array)
				{
					if (!pBld || pBld->Wall || pBld->FirestormWall || pBld->Gate || pBld->LaserFence
						|| pBld->LaserFencePost || pBld->ToTile || !pBld->Selectable)
					{
						continue;
					}

					if (!IsRefineryOrMinerBldV2(pBld))
						continue;

					if (HouseExt::IsDisabledFromShell(pHouse, pBld)
						|| NeuralAI::PracticeRefusesFactoryType(pHouse, pBld)
						|| !NeuralAIv1Muscles::CanBuildUnderHumanRules(pHouse, pBld))
					{
						continue;
					}

					const bool isInProg = pBld->ArrayIndex == inProg[0] || pBld->ArrayIndex == inProgDef;

					if (!isInProg && (NeuralAIv1Muscles::IsProductionBanned(pHouse, 0, pBld->ArrayIndex)
						|| IsBuildingPlacementOnCooldownForV2(pHouse, pBld->ArrayIndex)))
					{
						continue;
					}

					const int c = std::max(0, pBld->GetActualCost(pHouse));

					if (c < minRefCost)
						minRefCost = c;
				}
			}
			else if (effectiveRefineries > 0 && ownedHarvesters == 0)
			{
				if (pHouse->NumWarFactories > 0)
				{
					for (auto const pUnit : UnitTypeClass::Array)
					{
						if (!pUnit || pUnit->Naval)
							continue;

						if (!pUnit->Harvester && !pUnit->ResourceGatherer && !pUnit->Weeder
							&& pUnit->Enslaves == nullptr)
						{
							continue;
						}

						if (!NeuralAIv1Muscles::CanBuildUnderHumanRules(pHouse, pUnit)
							|| NeuralAI::PracticeRefusesFactoryType(pHouse, pUnit))
						{
							continue;
						}

						const bool isInProg = pUnit->ArrayIndex == inProg[2];

						if (!isInProg && NeuralAIv1Muscles::IsProductionBanned(pHouse, 1, pUnit->ArrayIndex))
							continue;

						const int c = std::max(0, pUnit->GetActualCost(pHouse));

						if (c < minHarvCost)
							minHarvCost = c;
					}
				}
				else if (pHouse->ConYards.Count > 0)
				{
					for (auto const pBld : BuildingTypeClass::Array)
					{
						if (!pBld || pBld->Wall || pBld->FirestormWall || pBld->Gate || pBld->LaserFence
							|| pBld->LaserFencePost || pBld->ToTile || !pBld->Selectable)
						{
							continue;
						}

						const bool isWfBld = pBld->Factory == AbstractType::UnitType && !pBld->Naval;
						const bool isFreeHarvRef = IsRefineryOrMinerBldV2(pBld)
							&& (pBld->FreeUnit != nullptr || pBld->Enslaves != nullptr || pBld->ResourceGatherer);

						if (!isWfBld && !isFreeHarvRef)
							continue;

						if (HouseExt::IsDisabledFromShell(pHouse, pBld)
							|| NeuralAI::PracticeRefusesFactoryType(pHouse, pBld)
							|| !NeuralAIv1Muscles::CanBuildUnderHumanRules(pHouse, pBld))
						{
							continue;
						}

						const bool isInProg = pBld->ArrayIndex == inProg[0] || pBld->ArrayIndex == inProgDef;

						if (!isInProg && (NeuralAIv1Muscles::IsProductionBanned(pHouse, 0, pBld->ArrayIndex)
							|| IsBuildingPlacementOnCooldownForV2(pHouse, pBld->ArrayIndex)))
						{
							continue;
						}

						const int c = std::max(0, pBld->GetActualCost(pHouse));

						if (c < minHarvCost)
							minHarvCost = c;
					}
				}
			}
		}

		const bool hasLegalRefinery = minRefCost < INT32_MAX;
		const bool hasCashOrIncome = hasActiveIncome || (!hasLegalRefinery && money >= 4000);
		const int ecoReserveCost = (!hasActiveIncome && effectiveRefineries == 0 && minRefCost < INT32_MAX)
			? minRefCost
			: ((!hasActiveIncome && effectiveRefineries > 0 && ownedHarvesters == 0 && minHarvCost < INT32_MAX)
				? minHarvCost
				: 0);

		// Check whether a sole MCV replacement is buildable right now when ConYards == 0
		int rebuildMcvIdx = -1;
		int rebuildMcvCost = INT32_MAX;

		if (!campaignRestricted && pHouse->NumConYards == 0 && ownsUndeployedMcv == 0 && pHouse->NumWarFactories > 0)
		{
			for (auto const pUnit : UnitTypeClass::Array)
			{
				if (!pUnit || pUnit->Naval || !pUnit->DeploysInto || !pUnit->DeploysInto->ConstructionYard)
					continue;

				if (!NeuralAIv1Muscles::CanBuildUnderHumanRules(pHouse, pUnit))
					continue;

				const int c = pUnit->GetActualCost(pHouse);

				if (rebuildMcvIdx < 0 || c < rebuildMcvCost)
				{
					rebuildMcvIdx = pUnit->ArrayIndex;
					rebuildMcvCost = c;
				}
			}
		}

		const bool needSoleMcv = rebuildMcvIdx >= 0;
		const bool savingForSoleMcv = needSoleMcv && money < rebuildMcvCost;
		outPool.SavingForSoleMcv = savingForSoleMcv;

		const std::array<int, 3> facCatCaps = {
			NeuralAIv1Muscles::GetFactoryCategoryCap(pHouse, 0),
			NeuralAIv1Muscles::GetFactoryCategoryCap(pHouse, 1),
			NeuralAIv1Muscles::GetFactoryCategoryCap(pHouse, 2)
		};

		uint8_t poolCursor = 0u;
		int blackoutPowerReserve = 0;
		int minWarFactoryCost = INT32_MAX;
		int minExpandRefCost = INT32_MAX;

		// Fog-fair extreme ore scarcity detector ("Oxygen Mode"): triggers when ground ore is gone
		// and no known regenerating SpawnsTiberium ore trees exist (or in No-Refinery / Oil Control modes).
		int32_t knownExploredOreVal = 0;
		int32_t knownSpawnerTrees = 0;
		int32_t exploredOreBlocks = 0;
		QueryFogFairOreScarcityV2(pHouse, knownExploredOreVal, knownSpawnerTrees, exploredOreBlocks);
		const int32_t exploredPctQ10 = graph.Intel.ExploredPctQ10;
		const bool groundOreExhausted = knownExploredOreVal <= 600
			&& knownSpawnerTrees == 0
			&& (exploredPctQ10 >= 150
				|| Unsorted::CurrentFrame >= 2700
				|| exploredOreBlocks > 0
				|| (Unsorted::CurrentFrame >= 900 && exploredPctQ10 >= 80 && knownUncapturedCashTechs > 0));
		const bool extremeOreScarcity = !hasLegalRefinery || groundOreExhausted;

		const int storedTiberiumCredits = std::max(0, pHouse->OwnedTiberium.GetTotalValue());
		const bool storageFill65 = houseUsesStorage && pHouse->TotalStorage > 0
			&& static_cast<int64_t>(pHouse->OwnedTiberium.GetTotalAmount()) * 100LL
				>= static_cast<int64_t>(pHouse->TotalStorage) * 65LL;
		const bool storageFill75 = houseUsesStorage && pHouse->TotalStorage > 0
			&& static_cast<int64_t>(pHouse->OwnedTiberium.GetTotalAmount()) * 100LL
				>= static_cast<int64_t>(pHouse->TotalStorage) * 75LL;
		const bool storageBurnPressure = storageFill65 && money >= 3500 && !outPool.InBlackout && !remnantFocusEcoAndProd;

		// Q0: Buildings
		if (pHouse->ConYards.Count > 0)
		{
			auto& q0 = outPool.Queues[0];
			const int16_t activeBldInProg = (inProg[0] >= 0) ? inProg[0] : inProgDef;
			const bool activeBldNearlyDone = (inProg[0] >= 0) ? inProgBldNearlyDone : inProgDefNearlyDone;
			q0.InProgressTypeIdx = activeBldInProg;

			bool lockBusyQ0 = false;
			bool zeroIncUnlockQ0 = false;

			if (activeBldInProg >= 0 && activeBldInProg < BuildingTypeClass::Array.Count)
			{
				auto const pInProgBld = BuildingTypeClass::Array.GetItem(activeBldInProg);
				const bool inProgPowerPos = pInProgBld && (pInProgBld->PowerBonus > pInProgBld->PowerDrain);
				const bool inProgIsRefinery = pInProgBld && (IsRefineryOrMinerBldV2(pInProgBld) || pInProgBld->ProduceCashAmount > 0);
				const bool inProgIsRefPrereqPower = inProgPowerPos && (ownedPowerPlants == 0 || !hasLegalRefinery);
				const bool inProgIsWfRecovery = pInProgBld && pInProgBld->Factory == AbstractType::UnitType && !pInProgBld->Naval;
				const bool blackoutUnlock = outPool.InBlackout && !inProgPowerPos && !activeBldNearlyDone;
				const bool refStarveUnlock = outPool.ZeroIncome && effectiveRefineries == 0
					&& hasLegalRefinery && money < minRefCost
					&& !inProgIsRefinery && !inProgIsRefPrereqPower && !activeBldNearlyDone;
				const bool noWfHarvStarveUnlock = outPool.ZeroIncome && effectiveRefineries > 0 && ownedHarvesters == 0
					&& pHouse->NumWarFactories == 0 && minHarvCost < INT32_MAX && money < minHarvCost
					&& !inProgIsRefinery && !inProgIsWfRecovery && !inProgPowerPos && !activeBldNearlyDone;
				zeroIncUnlockQ0 = refStarveUnlock || noWfHarvStarveUnlock;

				if (!blackoutUnlock && !zeroIncUnlockQ0)
					lockBusyQ0 = true;
			}

			if (campaignRestricted)
			{
				// Campaign restriction (v1 parity): only build unplaced entries from Base.BaseNodes
				// and let the vanilla engine place them on the map's predefined node coordinates.
				int16_t nodeTarget = -1;

				for (int i = 0; i < pHouse->Base.BaseNodes.Count; ++i)
				{
					const auto& node = pHouse->Base.BaseNodes.Items[i];

					if (!node.Placed && node.BuildingTypeIndex >= 0
						&& node.BuildingTypeIndex < BuildingTypeClass::Array.Count)
					{
						auto const pBldType = BuildingTypeClass::Array.GetItem(node.BuildingTypeIndex);

						if (pBldType && pHouse->CanBuild(pBldType, false, false) == CanBuildResult::Buildable)
						{
							nodeTarget = static_cast<int16_t>(node.BuildingTypeIndex);
							break;
						}
					}
				}

				q0.Open = false;
				q0.LayerALocked = true;
				q0.LayerAForcedTypeIdx = nodeTarget;
				outPool.LayerAMask |= (1u << 0);
			}
			else if (lockBusyQ0)
			{
				q0.Open = false;
				q0.LayerALocked = true;
				q0.LayerAForcedTypeIdx = -1;
				outPool.LayerAMask |= (1u << 0);
			}
			else
			{
				const bool hasBuildableWater = NeuralAIv1Muscles::HasBuildableWaterNearBase(pHouse);
				const bool bankScaleAllowed = !campaignRestricted && !outPool.InBlackout && !remnantFocusEcoAndProd;
				const int rawWantedBankWfs = bankScaleAllowed
					? std::min(facCatCaps[1],
						storageBurnPressure
							? ((money >= 15000) ? 6 : ((money >= 7000) ? 4 : 2))
							: ((money >= 25000) ? 6 : ((money >= 10000) ? 4 : ((money >= 5000 && effectiveRefineries >= 3) ? 2 : 0))))
					: 0;
				const int wantedBankWfs = (enemyIslandNeedsWf && !campaignRestricted && !outPool.InBlackout)
					? std::max(rawWantedBankWfs, std::min(facCatCaps[1], pHouse->NumWarFactories + 1))
					: rawWantedBankWfs;
				const bool needBankWarFactory = wantedBankWfs > 0 && pHouse->NumWarFactories < wantedBankWfs
					&& pHouse->NumConYards > 0;
				const int rawWantedBankBarracks = bankScaleAllowed
					? std::min(facCatCaps[0],
						storageBurnPressure
							? ((money >= 18000) ? 4 : ((money >= 9000) ? 3 : ((money >= 4500) ? 2 : 0)))
							: ((money >= 30000) ? 4 : ((money >= 16000) ? 3 : ((money >= 8000 && effectiveRefineries >= 4) ? 2 : 0))))
					: 0;
				const int wantedBankBarracks = (enemyIslandNeedsBar && !campaignRestricted && !outPool.InBlackout)
					? std::max(rawWantedBankBarracks, std::min(facCatCaps[0], pHouse->NumBarracks + 1))
					: rawWantedBankBarracks;
				const bool needBankBarracks = wantedBankBarracks > 0 && pHouse->NumBarracks < wantedBankBarracks
					&& pHouse->NumConYards > 0;
				const int activeNavalUnitsNow = ownedNavalCombatShips + ownedWaterSurfaceTrans
					+ (inProg[3] >= 0 ? 1 : 0);
				const int demandYardCap = (enemyKnownShipsVal >= 2000
						|| (!anyGroundReachFront && anyShipyardUseful && activeNavalUnitsNow >= 2))
					? std::clamp(1 + activeNavalUnitsNow / 3
						+ (enemyKnownShipsVal >= 3000 ? 2 : (enemyKnownShipsVal > 0 ? 1 : 0)), 2, 10)
					: ((anyShipyardUseful && (activeNavalUnitsNow >= 4 || enemyKnownShipsVal > 0))
						? std::clamp(1 + activeNavalUnitsNow / 4, 1, 3)
						: 1);
				const bool activeNavalContest = contestWaterOrBeachhead
					&& (anyShipyardUseful || pHouse->NumShipyards == 0)
					&& (seaBlockadedOrContested || (!anyGroundReachFront && mapNeedsWaterTransport)
						|| hasActiveWaterCrossingNeed);
				int rawWantedBankYards = activeNavalContest
					? ((money >= 30000) ? 6 : ((money >= 12000) ? 4 : ((money >= 6000) ? 2 : 0)))
					: 0;

				if (seaBlockadedOrContested && !anyGroundReachFront && mapNeedsWaterTransport
					&& money >= 6000 && rawWantedBankYards < 3)
				{
					rawWantedBankYards = 3;
				}

				const int wantedBankYards = bankScaleAllowed
					? std::min({ facCatCaps[2], rawWantedBankYards, demandYardCap })
					: 0;
				const bool needBankShipyard = wantedBankYards > 0 && pHouse->NumShipyards < wantedBankYards
					&& hasBuildableWater && pHouse->NumConYards > 0;
				const bool factoryBankBottleneck = bankScaleAllowed
					&& (needBankWarFactory || needBankBarracks || needBankShipyard)
					&& (money >= 12000 || (money >= 5000 && (effectiveRefineries >= 4 || storageBurnPressure)));
				const bool needBlockadeBeachheadYards = bankScaleAllowed
					&& seaBlockadedOrContested
					&& !anyGroundReachFront
					&& mapNeedsWaterTransport
					&& pHouse->NumShipyards < std::min({ 3, facCatCaps[2], demandYardCap })
					&& hasBuildableWater
					&& pHouse->NumConYards > 0
					&& money >= 5000;
				const bool suppressRedundantGroundDefsQ0 = factoryBankBottleneck || needBlockadeBeachheadYards;

				if (needBankShipyard || needBlockadeBeachheadYards)
					ferryCtx.ProtectBeachheadShipyard = true;

				ferryCtx.ProtectBankWarFactory = needBankWarFactory;
				ferryCtx.ProtectBankBarracks = needBankBarracks;
				bool hasLegalWarFactory = false;

				if (pHouse->NumWarFactories == 0)
				{
					for (auto const pWf : BuildingTypeClass::Array)
					{
						if (!pWf || pWf->Wall || pWf->FirestormWall || pWf->Gate || pWf->LaserFence
							|| pWf->LaserFencePost || pWf->ToTile || !pWf->Selectable)
						{
							continue;
						}

						if (pWf->Factory != AbstractType::UnitType || pWf->Naval)
							continue;

						if (HouseExt::IsDisabledFromShell(pHouse, pWf)
							|| NeuralAI::PracticeRefusesFactoryType(pHouse, pWf)
							|| !NeuralAIv1Muscles::CanBuildUnderHumanRules(pHouse, pWf))
						{
							continue;
						}

						const bool wfInProg = pWf->ArrayIndex == inProg[0] || pWf->ArrayIndex == inProgDef;

						if (!wfInProg && (NeuralAIv1Muscles::IsProductionBanned(pHouse, 0, pWf->ArrayIndex)
							|| IsBuildingPlacementOnCooldownForV2(pHouse, pWf->ArrayIndex)))
						{
							continue;
						}

						hasLegalWarFactory = true;
						const int wfCost = std::max(0, pWf->GetActualCost(pHouse));

						if (wfCost < minWarFactoryCost)
							minWarFactoryCost = wfCost;
					}
				}

				int maxWantedCoveragePowerDrain = 0;
				const int maxCoverageSupportCopies = std::clamp(1 + pHouse->ConYards.Count, 2, 6);
				const int maxResourceGenBlds = std::clamp(std::max(10, maxEnemyKnownResGen - 1), 10, 32);

				if (pHouse->NumWarFactories > 0 || money >= 6000)
				{
					for (auto const pCov : BuildingTypeClass::Array)
					{
						if (!pCov || !IsCoverageSupportStructV2(pCov) || pCov->PowerDrain <= 0)
							continue;

						if (HouseExt::IsDisabledFromShell(pHouse, pCov)
							|| !NeuralAIv1Muscles::CanBuildUnderHumanRules(pHouse, pCov))
						{
							continue;
						}

						if (BuildingTypeExt::CountOwnedNowWithDeployOrUpgrade(pCov, pHouse) < maxCoverageSupportCopies
							&& HasUncoveredKeyBldForCoverageV2(pHouse, pCov))
						{
							maxWantedCoveragePowerDrain = std::max(maxWantedCoveragePowerDrain, pCov->PowerDrain);
						}
					}
				}

				std::vector<V2CandEntry> allLegal;
				std::vector<V2CandEntry> powerLegal;
				std::vector<V2CandEntry> refineryLegal;
				std::vector<V2CandEntry> resourceGenLegal;
				std::vector<V2CandEntry> barracksLegal;

				for (auto const pBld : BuildingTypeClass::Array)
				{
					if (!pBld || pBld->Wall || pBld->FirestormWall || pBld->Gate || pBld->LaserFence
						|| pBld->LaserFencePost || pBld->ToTile || !pBld->Selectable)
					{
						continue;
					}

					if (HouseExt::IsDisabledFromShell(pHouse, pBld))
						continue;

					if (NeuralAI::PracticeRefusesFactoryType(pHouse, pBld))
						continue;

					if (!NeuralAIv1Muscles::CanBuildUnderHumanRules(pHouse, pBld))
						continue;

					const bool rawInProg = pBld->ArrayIndex == inProg[0] || pBld->ArrayIndex == inProgDef;
					const bool isInProg = rawInProg && !zeroIncUnlockQ0
						&& (!outPool.InBlackout || activeBldNearlyDone || pBld->PowerBonus > pBld->PowerDrain);
					const bool isNavalBld = pBld->Naval || pBld->SpeedType == SpeedType::Float;
					const int cat = FactoryCapCategoryV2(pBld);
					const bool isMissingCrossingPrereq = IsIdxInIntListV2(&crossingMissingPrereqBlds, pBld->ArrayIndex);
					const bool isFirstNeededShipyard = cat == 2
						&& pHouse->NumShipyards == 0
						&& ((!anyGroundReachFront && mapNeedsWaterTransport)
							|| (hasActiveWaterCrossingNeed && hasBuildableShipyardTransport));
					const bool isCrossingUnlockBld = isMissingCrossingPrereq || isFirstNeededShipyard;

					bool plannedInUncoveredBasin = false;

					if (!isInProg && isNavalBld)
					{
						if (!hasBuildableWater)
							continue;

						const CellStruct plannedNavalCell = NeuralAIv1Muscles::GetPlannedNavalBuildCellForV2(pHouse, pBld);

						if (plannedNavalCell == CellStruct::Empty)
							continue;

						if (pBld->Factory == AbstractType::UnitType)
						{
							const int pz = GetWaterZoneNearCellV2(plannedNavalCell, 3);
							plannedInUncoveredBasin = !uncoveredEnemyNavalWaterZones.empty()
								&& IsZoneInListV2(uncoveredEnemyNavalWaterZones, pz);
							const bool plannedReachesEnemyShips = IsZoneInListV2(enemyRealShipWaterZones, pz);
							const bool plannedCombatUseful = plannedReachesEnemyShips
								|| (IsZoneInListV2(enemyNavalWaterZones, pz) && pHouse->NumShipyards == 0)
								|| (lookupMinDistForWaterZone(pz) <= maxHouseShipLandRange + 1)
								|| (knownHostileBuildings == 0 && !anyGroundReachFront
									&& NeuralAIv1Muscles::IsUsefulWaterCellForV2(plannedNavalCell));

							if (!plannedCombatUseful && !isCrossingUnlockBld && !plannedInUncoveredBasin)
							{
								// A water body reaching neither enemy ships nor enemy buildings within weapon
								// range never warrants extra Shipyards (and 0 on ground-reachable maps without
								// an active water crossing needing a Shipyard-built transport).
								const bool allowSingleIslandYard = pHouse->NumShipyards == 0
									&& !anyGroundReachFront
									&& mapNeedsWaterTransport
									&& NeuralAIv1Muscles::IsUsefulWaterCellForV2(plannedNavalCell);

								if (!allowSingleIslandYard)
									continue;
							}
						}
					}

					const bool isPowerForCooldown = pBld->PowerBonus > pBld->PowerDrain && !pBld->IsBaseDefense;

					if (!isInProg && (NeuralAIv1Muscles::IsProductionBanned(pHouse, 0, pBld->ArrayIndex)
						|| (!(outPool.InBlackout && isPowerForCooldown)
							&& IsBuildingPlacementOnCooldownForV2(pHouse, pBld->ArrayIndex))))
					{
						continue;
					}

					if (!isInProg && (IsPassiveTechBuildingV2(pBld) || IsUniqueUtilityBuildingV2(pBld))
						&& BuildingTypeExt::CountOwnedNowWithDeployOrUpgrade(pBld, pHouse) >= 1)
					{
						continue;
					}

					if (!isInProg && cat >= 0 && !isMissingCrossingPrereq)
					{
						const int owned = BuildingTypeExt::CountOwnedNowWithDeployOrUpgrade(pBld, pHouse);
						int effCatCap = facCatCaps[static_cast<size_t>(cat)];

						const int extraOutposts = std::max(0, pHouse->ConYards.Count - 1);

						if (cat == 0)
						{
							// v1-parity Barracks scaling: scales with refineries, outposts, and surplus cash,
							// while staying proportional to War Factories so opening bank builds tank mass instead of 5 Barracks / 1 WF.
							// When an island capture site is waiting for its local Barracks (CaptureBarracks), allow +1 slot.
							const int capBarBonus = captureSiteWaiting ? 1 : 0;
							const int bankBarBonus = (money >= 15000 ? 4 : (money >= 6000 ? 2 : (money >= 2500 ? 1 : 0)));
							int ecoBarCap = std::max(2, 1 + effectiveRefineries / 2 + extraOutposts + bankBarBonus) + capBarBonus;

							if (pHouse->NumWarFactories > 0)
								ecoBarCap = std::min(ecoBarCap, std::max(2, pHouse->NumWarFactories + 1 + capBarBonus));

							effCatCap = std::min(effCatCap, ecoBarCap);

							if (islandWithoutForwardFactory && !enemyIslandNeedsBar)
								effCatCap = std::min(effCatCap, 4);

							if (enemyIslandNeedsBar)
								effCatCap = std::max(effCatCap, std::min(facCatCaps[0] + 2, facCatCounts[0] + 1));
						}
						else if (cat == 1)
						{
							// v1-parity War Factory scaling (including Oil-Control / super-bank maps up to 26)
							const int bankWfBonus = (money >= 60000 ? 18
								: (money >= 30000 ? 12
									: (money >= 15000 ? 6
										: (money >= 8000 ? 3
											: (money >= 3500 ? 2 : 0)))));
							const int ecoWfCap = std::max(2,
								effectiveRefineries + ownedCashProduces + extraOutposts + bankWfBonus);
							effCatCap = std::min(effCatCap, ecoWfCap);

							if (islandWithoutForwardFactory && !enemyIslandNeedsWf)
								effCatCap = std::min(effCatCap, 5);

							if (enemyIslandNeedsWf)
								effCatCap = std::max(effCatCap, std::min(facCatCaps[1] + 2, facCatCounts[1] + 1));
						}
						else if (cat == 2)
						{
							if (contestWaterOrBeachhead)
							{
								const int diffIdx = static_cast<int>(pHouse->GetAIDifficultyIndex());
								const int ecoIslandYards = std::clamp(
									2 + effectiveRefineries / 2 + extraOutposts * 2
										+ (money >= 6000 ? 3 : 0)
										+ (money >= 18000 ? 4 : 0)
										+ (seaBlockadedOrContested ? 3 : 0),
									3, 10);

								if (diffIdx == 0 && (money >= 6000 || seaBlockadedOrContested))
									effCatCap = std::max(effCatCap, std::min(10, ecoIslandYards));
							}

							effCatCap = std::min(effCatCap, demandYardCap);

							if (plannedInUncoveredBasin)
								effCatCap = std::max(effCatCap, std::min(6, pHouse->NumShipyards + 1));
						}

						if (facCatCounts[static_cast<size_t>(cat)] >= effCatCap && owned > 0)
							continue;
					}

					const int cost = std::max(0, pBld->GetActualCost(pHouse));
					const bool isPowerPlant = pBld->PowerBonus > pBld->PowerDrain && !pBld->IsBaseDefense;
					const bool isPurePowerPlant = IsPurePowerPlantV2(pBld);
					const bool isRefineryBld = IsRefineryOrMinerBldV2(pBld);
					const bool isCashBld = pBld->ProduceCashAmount > 0;
					const bool isResourceGenBld = HasResourceProductionV2(pBld);
					const bool isPureSilo = pBld->Storage > 0 && !isRefineryBld && !isPowerPlant
						&& !isResourceGenBld
						&& !pBld->IsBaseDefense && pBld->Factory == AbstractType::None
						&& !pBld->HasSuperWeapon() && !pBld->Radar && !pBld->SpySat && !pBld->UnitRepair;

					// Buildable Resource / Cash Generators (e.g. ROBOTSILO_GEN1): allow up to 10 by default,
					// or match rival player - 1 (fog-fair, contractive fixed point so two AIs never escalate
					// infinitely). Captured map Oil Derricks (TechLevel < 0) never consume this cap.
					if (!isInProg && isResourceGenBld && !isRefineryBld && !isPowerPlant
						&& pBld->Factory == AbstractType::None && pBld->TechLevel >= 0)
					{
						if (ownedBuildableResourceGenBlds >= maxResourceGenBlds)
							continue;
					}

					// Coverage Support (Gap Generators / Stealth Generators): scale 2..6 with ConYards
					// while uncovered key assets remain and base power surplus covers the drain cleanly.
					if (!isInProg && IsCoverageSupportStructV2(pBld))
					{
						const int ownedCov = BuildingTypeExt::CountOwnedNowWithDeployOrUpgrade(pBld, pHouse);
						const int reqPower = std::max(100, pBld->PowerDrain);

						if ((pHouse->NumWarFactories == 0 && money < 6000)
							|| netPower < reqPower
							|| ownedCov >= maxCoverageSupportCopies
							|| !HasUncoveredKeyBldForCoverageV2(pHouse, pBld))
						{
							continue;
						}
					}

					// Storage Silo Guard: allow pure storage silos on Refinery.UseStorage=yes mods while
					// silos are >= 75% full up to 50,000 stored credits (safety fuse 20 silos). When storage
					// already holds >= 15,000 credits and factoryBankBottleneck is active, prioritize building
					// War Factories / Barracks first so surplus ore is burned into combat units instead of lost.
					if (!isInProg && isPureSilo)
					{
						const bool preferFactoryBurnFirst = factoryBankBottleneck && storedTiberiumCredits >= 15000;
						const bool storageNearlyFull = storageFill75
							&& storedTiberiumCredits < 50000
							&& ownedPureSilos < 20
							&& !preferFactoryBurnFirst;

						if (!storageNearlyFull)
							continue;
					}
					const bool isIncomeRec = isRefineryBld || isCashBld
						|| (isPowerPlant && outPool.InBlackout)
						|| (pBld->Factory == AbstractType::UnitType && !pBld->Naval
							&& pHouse->NumWarFactories == 0 && ownedHarvesters == 0);

					// Power-Plant Overflow Hard Shield: block redundant pure power plants once surplus is ample (+350W),
					// while allowing cheap non-explosive BaseNormal stepping-stone power plants during active base-crawling
					// or whenever uncolonized expansion zones exist with healthy cash so V2 never deadlocks at 2 refineries.
					if (!outPool.InBlackout && isPurePowerPlant && !isInProg)
					{
						if (factoryBankBottleneck && netPower >= 250)
							continue;

						const bool hasCrawlEco = effectiveRefineries >= 1 || ownedCashProduces >= 1
							|| ownedResourceGenBlds >= 1 || money >= 4000;
						const bool baseCrawlActive = (CountActiveBuildDirectives(pHouse) > 0
								|| (uncolonizedOreNodes > 0 && money >= 2000)
								|| (uncolonizedExpandNodes > 0 && money >= 4000))
							&& hasCrawlEco && pHouse->NumWarFactories >= 1;
						const bool isCheapStepStonePlant = pBld->BaseNormal && !pBld->Explodes
							&& pBld->PowerBonus > pBld->PowerDrain;
						const int crawlPwrCap = std::clamp(
							10 + effectiveRefineries + pHouse->ConYards.Count * 2 + (money >= 15000 ? 8 : 0),
							10, 28);
						const int normalPowerCap = std::max(350, maxWantedCoveragePowerDrain + 150);
						const bool powerOverflow = (baseCrawlActive && isCheapStepStonePlant)
							? (ownedPowerPlants >= crawlPwrCap || netPower >= 2600)
							: (ownedPowerPlants >= 1 && netPower >= normalPowerCap);

						if ((effectiveRefineries == 0 && hasLegalRefinery && ownedPowerPlants >= 1 && netPower >= 50)
							|| (pHouse->NumBarracks == 0 && pHouse->NumWarFactories == 0 && ownedPowerPlants >= 2 && netPower >= 100)
							|| (pHouse->NumWarFactories == 0 && hasLegalWarFactory && ownedPowerPlants >= 1 && netPower >= 100)
							|| powerOverflow)
						{
							continue;
						}
					}

					// Superweapon / EMP-Cannon Guard: require at least one army factory first and cap duplicates at 1
					if (!isInProg && pBld->HasSuperWeapon() && !isRefineryBld && !isPurePowerPlant
						&& pBld->Factory == AbstractType::None)
					{
						if (pHouse->NumBarracks == 0 && pHouse->NumWarFactories == 0)
							continue;

						if (BuildingTypeExt::CountOwnedNowWithDeployOrUpgrade(pBld, pHouse) >= 1)
							continue;
					}

					// Pre-refinery & zero-harvester anti-softlock: block base defenses, tank bunkers, and non-income
					// buildings until active income is restored (first refinery or War Factory / FreeUnit refinery),
					// but never throttle No-Refinery / Oil-Control modes where no refinery is buildable and cash is ample.
					if (!outPool.InBlackout && !hasActiveIncome && !isInProg)
					{
						if (effectiveRefineries == 0 && (hasLegalRefinery || money < 2500))
						{
							if (!isCashBld && (pBld->IsBaseDefense || pBld->Bunker || pBld->HasSuperWeapon()))
								continue;

							if (cat >= 0 && facCatCounts[static_cast<size_t>(cat)] >= 1)
								continue;
						}
						else if (effectiveRefineries > 0 && ownedHarvesters == 0 && pHouse->NumWarFactories == 0 && !isIncomeRec)
						{
							continue;
						}
					}

					// Demand-driven Tank / Battle Bunker Guard: never build another bunker while any owned
					// bunker of that kind is still empty (zero empty-bunker fields), and scale cap directly
					// with existing ConYards (Tank: 2 per ConYard up to 8; Battle: 2 per ConYard up to 6)
					// so all other turret defenses stay incentivized.
					if (!isInProg && IsCombatBunkerStructV2(pBld))
					{
						if (pBld->Bunker)
						{
							const int maxTankBunkers = std::clamp(pHouse->ConYards.Count * 2, 2, 8);

							if (pHouse->NumWarFactories <= 0
								|| emptyOwnedTankBunkers >= 1
								|| ownedTankBunkers >= maxTankBunkers
								|| ownedBunkerableTanks < ownedTankBunkers + 2)
							{
								continue;
							}
						}
						else
						{
							const int maxBattleBunkers = std::clamp(pHouse->ConYards.Count * 2, 2, 6);

							if (pHouse->NumBarracks <= 0
								|| (pHouse->NumWarFactories == 0 && hasLegalWarFactory && ownedBattleBunkers >= 1)
								|| emptyOwnedBattleBunkers >= 1
								|| ownedBattleBunkers >= maxBattleBunkers
								|| ownedCombatInf < (ownedBattleBunkers + 1) * 4)
							{
								continue;
							}
						}
					}

					// Airpad / Helipad Real-Demand Rule: scale docks organically with active air usage.
					// Armed idle aircraft (landed OR hovering in Guard/Area_Guard with no target) count as
					// available unused air supply: once >= 6 armed aircraft sit unused, dock demand is 0.
					// Keep a generous anti-runaway ceiling (32/24/16, 12 in remnant hunt) so active fleets
					// scale freely while broken/edge mods can never spam 80+ helipads.
					if (!isInProg && IsAirpadStructV2(pBld) && !isMissingCrossingPrereq)
					{
						if (pHouse->NumWarFactories == 0 && hasLegalWarFactory)
							continue;

						if (ownedAirpads >= 1 && effectiveRefineries < 2 && hasLegalRefinery && money < 4000)
							continue;

						const int diffIdx = static_cast<int>(pHouse->GetAIDifficultyIndex());
						const int maxAirDocks = remnantFocusEcoAndProd
							? 12
							: (diffIdx >= 2 ? 16 : (diffIdx == 1 ? 24 : 32));
						int airDocksFloor = diffIdx >= 2 ? 2 : 4;
						int wantedFreeDocks = diffIdx >= 2 ? 1 : 2;

						if (noUsefulShipyardVsSiegeFleet && idleDockedAircraft < 6)
						{
							airDocksFloor = std::min(maxAirDocks, std::clamp(4 + knownEnemySurfaceSiegeShips, 6, 12));

							if (ownedDockingAircraft < 12)
								wantedFreeDocks = std::max(wantedFreeDocks, 2);
						}

						const int freeAirDocks = pHouse->AirportDocks - ownedDockingAircraft;
						const bool needsMoreDocks = (pHouse->AirportDocks < airDocksFloor)
							|| (pHouse->AirportDocks < maxAirDocks && freeAirDocks < wantedFreeDocks && idleDockedAircraft < 6);
						const int ownedThisPad = BuildingTypeExt::CountOwnedNowWithDeployOrUpgrade(pBld, pHouse);
						const bool isNewForeignPad = ownedThisPad == 0 && effectiveRefineries >= 2 && ownedAirpads < 6
							&& pHouse->AirportDocks < maxAirDocks && idleDockedAircraft < 12;

						if (!isNewForeignPad && !needsMoreDocks)
							continue;
					}

					// Refinery Spam Shield: require army production before 2nd refinery, War Factory before 3rd, and enforce hard cap.
					// Under groundOreExhausted (0 known ore and 0 SpawnsTiberium trees), stop wasting credits on empty refineries/purifiers!
					if (!isInProg && groundOreExhausted && pBld->OrePurifier && !isResourceGenBld)
						continue;

					if (!isInProg && isRefineryBld && !isResourceGenBld)
					{
						if (groundOreExhausted)
						{
							if (effectiveRefineries >= 1)
								continue;

							if ((exploredPctQ10 >= 200 || Unsorted::CurrentFrame >= 3600)
								&& (knownUncapturedCashTechs > 0 || ownedResourceGenBlds > 0 || !resourceGenLegal.empty()))
							{
								continue;
							}
						}

						if (factoryBankBottleneck)
							continue;

						if (effectiveRefineries >= 1 && pHouse->NumBarracks == 0 && pHouse->NumWarFactories == 0)
							continue;

						if (effectiveRefineries >= 2 && pHouse->NumWarFactories == 0 && hasLegalWarFactory)
							continue;

						// v1-parity Refinery scaling: never trap a 1-ConYard base-crawling or multi-outpost house at 9 refineries
						// while v1 scales to 15-17 refineries across free ore fields; scale with ConYards, War Factories, and bank.
						// Slave-spawning refineries (e.g. YAREFN) spawn multiple worker units each, so cap them at 14.
						const int maxRefs = std::clamp(
							6 + pHouse->ConYards.Count * 4 + std::min(6, pHouse->NumWarFactories) + (money >= 15000 ? 4 : 0),
							10, 24);
						const int effMaxRefs = (pBld->Enslaves != nullptr)
							? std::min(maxRefs, std::clamp(5 + pHouse->ConYards.Count * 2 + uncolonizedOreNodes * 2, 6, 14))
							: maxRefs;

						if (effectiveRefineries >= effMaxRefs)
							continue;
					}

					// Pre-WarFactory guard: cap Barracks at 1, Base Defenses at 1, and defer passive tech/superweapons/non-island Shipyards
					// while first War Factory is legal but unbuilt so opening cash reaches tank/harvester production quickly.
					if (!isInProg && pHouse->NumWarFactories == 0 && hasLegalWarFactory && !isCrossingUnlockBld)
					{
						if (cat == 0 && facCatCounts[0] >= 1)
							continue;

						if (cat == 2 && !(mapNeedsWaterTransport || hasActiveWaterCrossingNeed))
							continue;

						if (IsBaseDefenseStructV2(pBld))
						{
							const bool allowEarlyAirRushAA = enemyAirPresent && CanDefenseShootAirV2(pBld)
								&& ownedAntiAirCapableDefs < 2;

							if (!allowEarlyAirRushAA && ownedGroundDefenses >= 1)
								continue;
						}

						if (!isRefineryBld && !isPurePowerPlant && !isResourceGenBld && pBld->Factory == AbstractType::None
							&& (IsPassiveTechBuildingV2(pBld) || IsUniqueUtilityBuildingV2(pBld) || pBld->HasSuperWeapon()))
						{
							continue;
						}
					}

					if (!isInProg && savingForMcvFerry && !isPurePowerPlant && !isRefineryBld && cat != 2)
						continue;

					// Remnant-cleanup focus: pause redundant refineries and extra ground factories so
					// credits fund remnant hunters, tech/radar unlocks, and uncovered-basin Naval Yards.
					if (!isInProg && remnantFocusEcoAndProd && !isMissingCrossingPrereq)
					{
						if (isRefineryBld && effectiveRefineries >= 4)
							continue;

						if (cat == 0 && pHouse->NumBarracks >= 2)
							continue;

						if (cat == 1 && pHouse->NumWarFactories >= 2)
							continue;

						if (cat == 2 && pHouse->NumShipyards >= 1 && !uncoveredEnemyNavalWaterZones.empty()
							&& !plannedInUncoveredBasin)
						{
							continue;
						}
					}

					// Shipyard Scaling (aggressive multi-yard beachhead + counter-fleet scaling):
					// contesting water / island maps scales 3..10 with refineries, outposts, bank, and enemy naval pressure.
					if (!isInProg && cat == 2 && facCatCounts[2] >= 1 && !isMissingCrossingPrereq)
					{
						const int diffIdx = static_cast<int>(pHouse->GetAIDifficultyIndex());
						const int maxNonIslandYards = diffIdx >= 2 ? 1 : (diffIdx == 1 ? 2 : 3);
						const int extraOutposts = std::max(0, pHouse->ConYards.Count - 1);
						const int ecoIslandYards = std::clamp(
							2 + effectiveRefineries / 2 + extraOutposts * 2
								+ (money >= 6000 ? 3 : 0)
								+ (money >= 18000 ? 4 : 0)
								+ (seaBlockadedOrContested ? 3 : 0),
							3, 10);
						const bool bypassHardYardCap = diffIdx == 0
							&& (money >= 6000 || seaBlockadedOrContested);
						const int islandYardCap = bypassHardYardCap
							? std::min(10, ecoIslandYards)
							: std::min(facCatCaps[2], ecoIslandYards);
						int maxYards = contestWaterOrBeachhead ? islandYardCap : maxNonIslandYards;

						// Never scale to multiple Shipyards when existing Shipyards are idle / unused, or
						// inside an enclosed river/canal that reaches neither enemy ships nor an island route.
						if (!anyShipyardReachesEnemyShips && anyGroundReachFront && !plannedInUncoveredBasin)
							maxYards = std::min(maxYards, demandYardCap);
						else if (!anyShipyardReachesEnemyNavy && !mapNeedsWaterTransport && !plannedInUncoveredBasin)
							maxYards = std::min(maxYards, 2);

						if (!plannedInUncoveredBasin)
							maxYards = std::min(maxYards, demandYardCap);

						if (plannedInUncoveredBasin)
							maxYards = std::max(maxYards, std::min(6, pHouse->NumShipyards + 1));

						const int ownedThisYard = BuildingTypeExt::CountOwnedNowWithDeployOrUpgrade(pBld, pHouse);
						const bool isNewForeignYard = ownedThisYard == 0 && effectiveRefineries >= 2 && facCatCounts[2] < maxYards;
						const bool allowEarlySecondYard = (facCatCounts[2] == 1 && contestWaterOrBeachhead
								&& (effectiveRefineries >= 3 || money >= 4000))
							|| (plannedInUncoveredBasin && facCatCounts[2] < maxYards);

						if (!isNewForeignYard && (facCatCounts[2] >= maxYards
							|| (!allowEarlySecondYard && effectiveRefineries < 2 && money < 3000)))
						{
							continue;
						}
					}

					// Base Defense and AA Turret Shield (v1 parity): separate Ground and AA caps so outposts,
					// base-turtling directives, naval beachheads (+2 ground + +2 AA per Shipyard), and heavy air-swarm
					// counters (8+ enemy aircraft) are never starved by a single cramped global turret ceiling.
					if (!isInProg && IsBaseDefenseStructV2(pBld))
					{
						if (suppressRedundantGroundDefsQ0 && !CanDefenseShootAirV2(pBld) && ownedGroundDefenses >= 6)
							continue;

						const bool isAAOnly = IsAAOnlyDefenseV2(pBld);
						const bool canShootAir = CanDefenseShootAirV2(pBld);
						const int extraOutposts = std::max(0, pHouse->ConYards.Count - 1);
						const int shipyardDefBonus = std::max(0, pHouse->NumShipyards) * 2;
						const int airThreatGuns = std::max(knownEnemyAirBases * 2, (knownEnemyAirVal + 799) / 800);
						const int wantedAA = (enemyAirPresent
							? std::max(4 + effectiveRefineries / 2 + extraOutposts * 2,
								4 + airThreatGuns + (graph.Intel.AirCombatActive ? 4 : 0))
							: std::clamp(2 + effectiveRefineries / 2 + extraOutposts, 2, 6)) + shipyardDefBonus;

						CellStruct dirAnchor = CellStruct::Empty;
						int dirZone = -1;
						uint8_t dirKind = 0u;
						const bool wantedByFortifyDirective = QueryZoneBuildDirective(
							pHouse, pBld, dirAnchor, dirZone, dirKind);

						if (pHouse->NumBarracks == 0 && pHouse->NumWarFactories == 0 && ownedBaseDefenses >= 1
							&& !(enemyAirPresent && canShootAir && ownedAntiAirCapableDefs < 2))
						{
							continue;
						}

						if (isAAOnly)
						{
							if (!wantedByFortifyDirective && ownedAADefenses >= wantedAA)
								continue;
						}
						else
						{
							const bool neededForAirSwarm = enemyAirPresent && canShootAir
								&& ownedAntiAirCapableDefs < wantedAA;

							if (!wantedByFortifyDirective && !neededForAirSwarm)
							{
								const bool earlyEcoGuard = (effectiveRefineries < 3 || pHouse->NumWarFactories < 2)
									&& money < 6000;
								const int bankDefBonus = (pHouse->NumWarFactories >= 6)
									? ((money >= 15000 ? 6 : 0) + (money >= 40000 ? 8 : 0))
									: 0;
								const int maxGroundDefs = (earlyEcoGuard
									? std::min(4, 2 + pHouse->NumWarFactories)
									: (6 + pHouse->NumWarFactories * 2 + effectiveRefineries * 2
										+ extraOutposts * 10 + bankDefBonus)) + shipyardDefBonus;

								if (ownedGroundDefenses >= maxGroundDefs)
									continue;
							}
						}
					}

					// Zero-Income Credit Reserve Shield: never spend below minimum recovery reserve
					if (!hasActiveIncome && !isInProg && !isIncomeRec)
					{
						if (cost > money)
							continue;

						if (ecoReserveCost > 0
							&& static_cast<int64_t>(money) < static_cast<int64_t>(ecoReserveCost) + cost)
						{
							continue;
						}
					}

					const bool hasStartableBldFac = isInProg
						|| HasStartableFactoryForCandidateV2(pHouse, pBld, AbstractType::BuildingType, false, ownedDockingAircraft);

					if (!isInProg && isRefineryBld && hasStartableBldFac && cost < minExpandRefCost)
						minExpandRefCost = cost;

					if (!isInProg && (!hasStartableBldFac || !CanStartCandidateWithCreditsV2(money, cost, false)))
						continue;

					V2CandEntry entry {};
					entry.EngineTypeIdx = static_cast<int16_t>(pBld->ArrayIndex);
					entry.Type = pBld;
					entry.IsInProgress = isInProg;
					entry.OwnsNativeSide = ownHouseBit == 0u || pBld->InOwners(ownHouseBit);
					entry.Cost = cost;
					allLegal.push_back(entry);

					if (isPowerPlant)
						powerLegal.push_back(entry);

					if (isRefineryBld || isCashBld)
						refineryLegal.push_back(entry);

					if (isResourceGenBld)
						resourceGenLegal.push_back(entry);

					if (cat == 0)
						barracksLegal.push_back(entry);
				}

				// Under severe active air deficit (e.g. enemy strike-aircraft or carrier swarm exceeding our real
				// ground+naval AA capacity), never spend Q0's single building slot on ground-only turrets while AA defenses are legal.
				if (severeAirDeficit && hasActiveIncome
					&& (pHouse->NumBarracks > 0 || pHouse->NumWarFactories > 0))
				{
					bool hasLegalAADefense = false;

					for (auto const& e : allLegal)
					{
						auto const* const pCandBld = static_cast<const BuildingTypeClass*>(e.Type);

						if (pCandBld && IsBaseDefenseStructV2(pCandBld) && CanDefenseShootAirV2(pCandBld))
						{
							hasLegalAADefense = true;
							break;
						}
					}

					if (hasLegalAADefense)
					{
						std::erase_if(allLegal, [](const V2CandEntry& e)
						{
							auto const* const pCandBld = static_cast<const BuildingTypeClass*>(e.Type);
							return pCandBld && !e.IsInProgress
								&& IsBaseDefenseStructV2(pCandBld)
								&& !CanDefenseShootAirV2(pCandBld);
						});
					}
				}

				// When stranded on an isolated island with 0 Shipyards and 0 water/air transports,
				// immediately prioritize the first placeable Shipyard in Q0 once basic eco/WF core stands.
				bool prioritizeFirstShipyardQ0 = false;
				int minLegalShipyardCost = INT32_MAX;

				if (strandedWithoutCrossing && !outPool.InBlackout && effectiveRefineries >= 2 && pHouse->NumWarFactories >= 1)
				{
					for (auto const& e : allLegal)
					{
						auto const* const pCandBld = static_cast<const BuildingTypeClass*>(e.Type);

						if (pCandBld && FactoryCapCategoryV2(pCandBld) == 2)
						{
							prioritizeFirstShipyardQ0 = true;

							if (e.Cost < minLegalShipyardCost)
								minLegalShipyardCost = e.Cost;
						}
					}

					if (prioritizeFirstShipyardQ0)
					{
						const bool homeUrgentAttack = graphNodes > 0u && graph.NodeStats[0].OwnUnderAttackUrgency > 0;
						std::erase_if(allLegal, [homeUrgentAttack](const V2CandEntry& e)
						{
							if (e.IsInProgress)
								return false;

							auto const* const pCandBld = static_cast<const BuildingTypeClass*>(e.Type);

							if (!pCandBld)
								return true;

							if (FactoryCapCategoryV2(pCandBld) == 2)
								return false;

							if (homeUrgentAttack && IsBaseDefenseStructV2(pCandBld))
								return false;

							return true;
						});
					}
				}

				// Under an active or cloaked-sub naval blockade on an isolated water map with < 3 Shipyards
				// and healthy bank, narrow Q0 to placeable Naval Yards (plus Power when netPower < 100) so
				// we establish a 3-yard beachhead rapidly instead of stalling on 1 Shipyard.
				bool prioritizeBeachheadShipyardQ0 = false;

				if (!prioritizeFirstShipyardQ0
					&& bankScaleAllowed
					&& seaBlockadedOrContested
					&& mapNeedsWaterTransport
					&& !anyGroundReachFront
					&& pHouse->NumShipyards < std::min(3, facCatCaps[2])
					&& hasBuildableWater
					&& money >= 4000
					&& inProg[0] < 0
					&& inProgDef < 0)
				{
					for (auto const& e : allLegal)
					{
						auto const* const pCandBld = static_cast<const BuildingTypeClass*>(e.Type);

						if (pCandBld && FactoryCapCategoryV2(pCandBld) == 2)
						{
							prioritizeBeachheadShipyardQ0 = true;

							if (e.Cost < minLegalShipyardCost)
								minLegalShipyardCost = e.Cost;
						}
					}

					if (prioritizeBeachheadShipyardQ0)
					{
						const bool allowPowerForYard = netPower < 100;
						std::erase_if(allLegal, [allowPowerForYard](const V2CandEntry& e)
						{
							if (e.IsInProgress)
								return false;

							auto const* const pCandBld = static_cast<const BuildingTypeClass*>(e.Type);

							if (!pCandBld)
								return true;

							if (FactoryCapCategoryV2(pCandBld) == 2)
								return false;

							if (allowPowerForYard && pCandBld->PowerBonus > pCandBld->PowerDrain && !pCandBld->IsBaseDefense)
								return false;

							return true;
						});
					}
				}

				int minPowerCost = INT32_MAX;

				for (auto const& e : powerLegal)
				{
					if (e.Cost < minPowerCost)
						minPowerCost = e.Cost;
				}

				int minResGenCost = INT32_MAX;

				for (auto const& e : resourceGenLegal)
				{
					if (e.Cost < minResGenCost)
						minResGenCost = e.Cost;
				}

				int minBarracksCost = INT32_MAX;

				for (auto const& e : barracksLegal)
				{
					if (e.Cost < minBarracksCost)
						minBarracksCost = e.Cost;
				}

				const int wantedScarcityResGen = (money >= 4000) ? 8 : 6;
				const bool prioritizeScarcityResGenQ0 = extremeOreScarcity
					&& !outPool.InBlackout
					&& !savingForSoleMcv
					&& !savingForMcvFerry
					&& !resourceGenLegal.empty()
					&& ownedResourceGenBlds < wantedScarcityResGen
					&& (!hasActiveIncome || money < 4500 || ownedResourceGenBlds < 3);
				const bool prioritizeScarcityBarracksQ0 = extremeOreScarcity
					&& !outPool.InBlackout
					&& !savingForSoleMcv
					&& !savingForMcvFerry
					&& knownUncapturedCashTechs > 0
					&& pHouse->NumBarracks == 0
					&& !barracksLegal.empty();

				// Native Tech Progression (Radar -> Tech Center / Battle Lab): once the opening
				// economy & War Factory stand with positive power headroom, prioritize unbuilt
				// native Radar and Tech Centers in Q0 so every faction reliably unlocks Tier 3-4.
				std::vector<V2CandEntry> nativeTechLegal;
				int minNativeTechCost = INT32_MAX;

				if (!outPool.InBlackout && activeBldInProg < 0 && !savingForSoleMcv && !savingForMcvFerry
					&& !homeUnderThreat && pHouse->NumWarFactories >= 1 && effectiveRefineries >= 2)
				{
					for (auto const& e : allLegal)
					{
						if (!e.OwnsNativeSide || !e.Type || e.Type->WhatAmI() != AbstractType::BuildingType)
							continue;

						auto const pTechBld = const_cast<BuildingTypeClass*>(static_cast<const BuildingTypeClass*>(e.Type));
						const bool isCoreTechUnlock = pTechBld->Radar
							|| (IsPassiveTechBuildingV2(pTechBld)
								&& pTechBld->BuildCat == BuildCat::Tech
								&& !pTechBld->SpySat
								&& !pTechBld->SensorArray
								&& !pTechBld->UnitRepair
								&& !pTechBld->OrePurifier
								&& !pTechBld->Grinding
								&& !pTechBld->Cloning);

						if (!isCoreTechUnlock)
							continue;

						if (BuildingTypeExt::CountOwnedNowWithDeployOrUpgrade(pTechBld, pHouse) > 0)
							continue;

						const int reqTechPower = std::max(0, pTechBld->PowerDrain);

						if (netPower < reqTechPower)
							continue;

						nativeTechLegal.push_back(e);

						if (e.Cost < minNativeTechCost)
							minNativeTechCost = e.Cost;
					}

					if (nativeTechLegal.size() > 1u)
					{
						std::sort(nativeTechLegal.begin(), nativeTechLegal.end(), [](const V2CandEntry& a, const V2CandEntry& b)
						{
							const auto* const pA = static_cast<const BuildingTypeClass*>(a.Type);
							const auto* const pB = static_cast<const BuildingTypeClass*>(b.Type);
							const bool aRadar = pA && pA->Radar;
							const bool bRadar = pB && pB->Radar;

							if (aRadar != bRadar)
								return aRadar;

							const int tlA = pA ? pA->TechLevel : 99;
							const int tlB = pB ? pB->TechLevel : 99;

							if (tlA != tlB)
								return tlA < tlB;

							if (a.Cost != b.Cost)
								return a.Cost < b.Cost;

							return a.EngineTypeIdx < b.EngineTypeIdx;
						});

						nativeTechLegal.resize(1u);
						minNativeTechCost = nativeTechLegal[0].Cost;
					}
				}

				const bool prioritizeNativeTechUnlockQ0 = !nativeTechLegal.empty()
					&& (money >= minNativeTechCost || (effectiveRefineries >= 3 && money >= 1200));

				// Hard Blackout Shield: during actual blackout, restrict Q0 to power-positive buildings if legal
				if (outPool.InBlackout && !powerLegal.empty())
				{
					if (minPowerCost < INT32_MAX)
						blackoutPowerReserve = minPowerCost;

					const bool allowWait = !(money >= minPowerCost);
					q0.Open = true;
					q0.LayerALocked = false;

					if (q0.LayerALocked || !allowWait)
						outPool.LayerAMask |= (1u << 0);

					outPool.OpenMask |= (1u << 0);
					FinalizeQueueCandidates(q0, powerLegal, QUEUE_MAX_CANDS[0], poolCursor, allowWait, pHouse, &ferryCtx);
				}
				else if (prioritizeScarcityResGenQ0 && activeBldInProg < 0)
				{
					// Oxygen Mode: under extreme ore scarcity, prioritize buildable resource generators
					// (ProduceCashAmount / Phobos ResourceProductions) immediately in Q0!
					const bool allowWait = !(money >= minResGenCost);
					q0.Open = true;
					q0.LayerALocked = false;

					if (q0.LayerALocked || !allowWait)
						outPool.LayerAMask |= (1u << 0);

					outPool.OpenMask |= (1u << 0);
					FinalizeQueueCandidates(q0, resourceGenLegal, QUEUE_MAX_CANDS[0], poolCursor, allowWait, pHouse, &ferryCtx);
				}
				else if (prioritizeScarcityBarracksQ0 && activeBldInProg < 0)
				{
					// Oxygen Mode: unlock Barracks immediately when cash-producing tech buildings await capture.
					const bool allowWait = !(money >= minBarracksCost);
					q0.Open = true;
					q0.LayerALocked = false;

					if (q0.LayerALocked || !allowWait)
						outPool.LayerAMask |= (1u << 0);

					outPool.OpenMask |= (1u << 0);
					FinalizeQueueCandidates(q0, barracksLegal, QUEUE_MAX_CANDS[0], poolCursor, allowWait, pHouse, &ferryCtx);
				}
				else if (!outPool.InBlackout && !hasActiveIncome && effectiveRefineries == 0
					&& !groundOreExhausted
					&& minRefCost < INT32_MAX
					&& (zeroIncUnlockQ0 || static_cast<int64_t>(money) < static_cast<int64_t>(minRefCost) + 600LL)
					&& !refineryLegal.empty())
				{
					const bool allowWait = !(money >= minRefCost);
					q0.Open = true;
					q0.LayerALocked = false;

					if (q0.LayerALocked || !allowWait)
						outPool.LayerAMask |= (1u << 0);

					outPool.OpenMask |= (1u << 0);
					FinalizeQueueCandidates(q0, refineryLegal, QUEUE_MAX_CANDS[0], poolCursor, allowWait, pHouse, &ferryCtx);
				}
				else if (prioritizeNativeTechUnlockQ0 && activeBldInProg < 0)
				{
					const bool allowWait = !(money >= minNativeTechCost);
					q0.Open = true;
					q0.LayerALocked = false;

					if (q0.LayerALocked || !allowWait)
						outPool.LayerAMask |= (1u << 0);

					outPool.OpenMask |= (1u << 0);
					FinalizeQueueCandidates(q0, nativeTechLegal, QUEUE_MAX_CANDS[0], poolCursor, allowWait, pHouse, &ferryCtx);
				}
				else if (activeBldInProg >= 0 && !zeroIncUnlockQ0)
				{
					q0.Open = false;
					q0.LayerALocked = true;
					q0.LayerAForcedTypeIdx = -1;
					outPool.LayerAMask |= (1u << 0);
				}
				else if (!allLegal.empty())
				{
					const int desiredStaticAADefs = std::clamp(2 + knownEnemyAirVal / 1000, 3, 10);
					const int desiredCounterSiegeDocks = std::clamp(4 + knownEnemySurfaceSiegeShips, 6, 12);
					const bool needCounterSiegeAirpad = noUsefulShipyardVsSiegeFleet
						&& hasActiveIncome && !outPool.InBlackout
						&& pHouse->NumWarFactories >= 1
						&& effectiveRefineries >= 1
						&& !prioritizeNativeTechUnlockQ0
						&& !prioritizeFirstShipyardQ0
						&& !prioritizeBeachheadShipyardQ0
						&& pHouse->AirportDocks < desiredCounterSiegeDocks
						&& idleDockedAircraft < 4;
					const int aaDefTargetNow = (needCounterSiegeAirpad && pHouse->NumAirpads == 0)
						? std::min(desiredStaticAADefs, 4)
						: desiredStaticAADefs;
					bool didNarrowToAADefs = false;
					bool didNarrowToCounterSiegeAirpad = false;

					if (severeAirDeficit && hasActiveIncome && !outPool.InBlackout
						&& pHouse->NumWarFactories >= 1
						&& !prioritizeNativeTechUnlockQ0
						&& !prioritizeFirstShipyardQ0
						&& !prioritizeBeachheadShipyardQ0
						&& ownedAntiAirCapableDefs < aaDefTargetNow)
					{
						bool hasAffordableAADef = false;

						for (auto const& e : allLegal)
						{
							auto const* const pCandBld = static_cast<const BuildingTypeClass*>(e.Type);
							const bool powerFits = !pCandBld || pCandBld->PowerDrain <= 0
								|| (nominalPowerOutput - pHouse->PowerDrain >= pCandBld->PowerDrain + 50);

							if (pCandBld && IsBaseDefenseStructV2(pCandBld) && CanDefenseShootAirV2(pCandBld)
								&& e.Cost <= money && powerFits)
							{
								hasAffordableAADef = true;
								break;
							}
						}

						if (hasAffordableAADef)
						{
							std::erase_if(allLegal, [](const V2CandEntry& e)
							{
								auto const* const pCandBld = static_cast<const BuildingTypeClass*>(e.Type);
								return !e.IsInProgress && (!pCandBld || !IsBaseDefenseStructV2(pCandBld) || !CanDefenseShootAirV2(pCandBld));
							});
							didNarrowToAADefs = true;
						}
					}

					if (!didNarrowToAADefs && needCounterSiegeAirpad)
					{
						bool hasAffordableAirpad = false;

						for (auto const& e : allLegal)
						{
							auto const* const pCandBld = static_cast<const BuildingTypeClass*>(e.Type);
							const bool powerFits = !pCandBld || pCandBld->PowerDrain <= 0
								|| (nominalPowerOutput - pHouse->PowerDrain >= pCandBld->PowerDrain + 50);

							if (pCandBld && IsAirpadStructV2(pCandBld) && e.Cost <= money && powerFits)
							{
								hasAffordableAirpad = true;
								break;
							}
						}

						if (hasAffordableAirpad)
						{
							std::erase_if(allLegal, [](const V2CandEntry& e)
							{
								auto const* const pCandBld = static_cast<const BuildingTypeClass*>(e.Type);
								return !e.IsInProgress && (!pCandBld || !IsAirpadStructV2(pCandBld));
							});
							didNarrowToCounterSiegeAirpad = true;
						}
					}

					// Enemy-island beachhead factory bootstrap: when an active hub on an enemy island
					// still lacks its first War Factory or Barracks, immediately narrow Q0 to build it
					// so ForwardFactory placement lands it on the enemy island and Primary Factory
					// switching spawns new armies directly inside enemy territory.
					if (!didNarrowToAADefs && !didNarrowToCounterSiegeAirpad
						&& hasActiveIncome && !outPool.InBlackout && !campaignRestricted
						&& !prioritizeNativeTechUnlockQ0 && !prioritizeFirstShipyardQ0 && !prioritizeBeachheadShipyardQ0
						&& (beachheadMissingFirstWf || beachheadMissingFirstBar)
						&& money >= 2000)
					{
						const int wantCat = beachheadMissingFirstWf ? 1 : 0;
						bool hasAffordableBeachFac = false;

						for (auto const& e : allLegal)
						{
							auto const* const pCandBld = static_cast<const BuildingTypeClass*>(e.Type);

							if (pCandBld && FactoryCapCategoryV2(pCandBld) == wantCat && e.Cost <= money)
							{
								hasAffordableBeachFac = true;
								break;
							}
						}

						if (hasAffordableBeachFac)
						{
							std::erase_if(allLegal, [wantCat](const V2CandEntry& e)
							{
								auto const* const pCandBld = static_cast<const BuildingTypeClass*>(e.Type);
								return !e.IsInProgress && (!pCandBld || FactoryCapCategoryV2(pCandBld) != wantCat);
							});
						}
					}

					int minAllCost = INT32_MAX;

					for (auto const& e : allLegal)
					{
						if (e.Cost < minAllCost)
							minAllCost = e.Cost;
					}

					const bool zeroIncNoWait = !outPool.InBlackout && !hasActiveIncome
						&& ((effectiveRefineries == 0
								&& ((hasLegalRefinery && money >= minRefCost)
									|| (!hasLegalRefinery && !powerLegal.empty() && money >= minPowerCost)))
							|| (effectiveRefineries > 0 && ownedHarvesters == 0 && pHouse->NumWarFactories == 0
								&& minAllCost <= money));
					const bool openingNoWait = !outPool.InBlackout && minAllCost <= money
						&& (pHouse->NumBarracks == 0 || pHouse->NumWarFactories == 0)
						&& money >= std::max(1000, minAllCost);
					const bool airEmergencyNoWait = (severeAirDeficit && hasActiveIncome && !outPool.InBlackout
							&& minAllCost <= money && ownedAntiAirCapableDefs < 8)
						|| (didNarrowToCounterSiegeAirpad && minAllCost <= money);
					const bool firstShipyardNoWait = (prioritizeFirstShipyardQ0 || prioritizeBeachheadShipyardQ0)
						&& minLegalShipyardCost < INT32_MAX && money >= minLegalShipyardCost;
					const bool floatingCashNoWait = hasCashOrIncome && !outPool.InBlackout
						&& minAllCost <= money
						&& (money >= 5000
							|| storageBurnPressure
							|| ((effectiveRefineries < 2
								|| (pHouse->ConYards.Count >= 2 && effectiveRefineries < 3)
								|| pHouse->NumWarFactories < 2) && money >= 1500));
					const bool noWait = zeroIncNoWait || openingNoWait || airEmergencyNoWait
						|| firstShipyardNoWait || floatingCashNoWait;

					if (noWait)
						outPool.LayerAMask |= (1u << 0);

					q0.Open = true;
					outPool.OpenMask |= (1u << 0);
					FinalizeQueueCandidates(q0, allLegal, QUEUE_MAX_CANDS[0], poolCursor, !noWait, pHouse, &ferryCtx);
				}
				else
				{
					q0.Open = false;
					q0.LayerALocked = true;
					q0.LayerAForcedTypeIdx = -1;
					outPool.LayerAMask |= (1u << 0);
				}
			}
		}

		// Early Expansion Refinery Reserve: once a minimal defense force exists (>= 4 real combat units)
		// and home is quiet with Q0 idle and a legal Refinery buildable, prevent Q1/Q2 from draining
		// credits below the expansion Refinery cost (bounded by a deterministic per-house timer).
		const bool rawEarlyRefExpandReserve = !campaignRestricted
			&& !groundOreExhausted
			&& !outPool.InBlackout
			&& !remnantFocusEcoAndProd
			&& !severeAirDeficit
			&& homeQuietForRemnant
			&& !savingForSoleMcv
			&& !savingForMcvFerry
			&& pHouse->ConYards.Count >= 1
			&& pHouse->NumWarFactories > 0
			&& ownedHarvesters > 0
			&& ownedRealCombatUnits >= 4
			&& inProg[0] < 0
			&& inProgDef < 0
			&& effectiveRefineries >= 1
			&& (effectiveRefineries < 2 || (pHouse->ConYards.Count >= 2 && effectiveRefineries < 3))
			&& minExpandRefCost < INT32_MAX
			&& money < minExpandRefCost + 300;
		bool earlyRefExpandReserve = false;

		{
			static int32_t s_RefReserveMatchSerial = -1;
			static std::array<int32_t, MAX_HOUSES> s_RefReserveStartFrame {};
			static std::array<int32_t, MAX_HOUSES> s_RefReserveCooldownUntil {};
			const int32_t matchSerial = graph.MatchSerial;
			const int32_t nowFrame = Unsorted::CurrentFrame;

			if (s_RefReserveMatchSerial != matchSerial)
			{
				s_RefReserveMatchSerial = matchSerial;
				s_RefReserveStartFrame.fill(-1);
				s_RefReserveCooldownUntil.fill(-1);
			}

			const int32_t hSlot = pHouse->ArrayIndex;

			if (hSlot >= 0 && hSlot < static_cast<int32_t>(MAX_HOUSES))
			{
				const size_t hs = static_cast<size_t>(hSlot);

				if (s_RefReserveCooldownUntil[hs] > nowFrame + 900)
					s_RefReserveCooldownUntil[hs] = -1;

				if (!rawEarlyRefExpandReserve)
				{
					s_RefReserveStartFrame[hs] = -1;
				}
				else if (nowFrame >= s_RefReserveCooldownUntil[hs])
				{
					if (s_RefReserveStartFrame[hs] < 0 || nowFrame < s_RefReserveStartFrame[hs])
						s_RefReserveStartFrame[hs] = nowFrame;

					if (nowFrame - s_RefReserveStartFrame[hs] < 900)
					{
						earlyRefExpandReserve = true;
					}
					else
					{
						s_RefReserveStartFrame[hs] = -1;
						s_RefReserveCooldownUntil[hs] = nowFrame + 900;
					}
				}
			}
		}

		// Q1: Infantry
		if (pHouse->NumBarracks > 0)
		{
			auto& q1 = outPool.Queues[1];
			q1.InProgressTypeIdx = inProg[1];

			const BuildingTypeClass* const pInProgQ0Bld =
				(inProg[0] >= 0 && inProg[0] < BuildingTypeClass::Array.Count)
					? BuildingTypeClass::Array.GetItem(inProg[0])
					: nullptr;
			const bool q0BuildingEcoOrFirstWf = pInProgQ0Bld != nullptr
				&& (IsRefineryOrMinerBldV2(pInProgQ0Bld)
					|| pInProgQ0Bld->ProduceCashAmount > 0
					|| (pInProgQ0Bld->PowerBonus > pInProgQ0Bld->PowerDrain && !pInProgQ0Bld->IsBaseDefense)
					|| (pInProgQ0Bld->Factory == AbstractType::UnitType && !pInProgQ0Bld->Naval
						&& pHouse->NumWarFactories == 0));
			int bridgeRepairSpan = -1;
			const bool needBridgeRepairEng = (NeuralAIv1Muscles::PickBridgeRepairHut(pHouse, bridgeRepairSpan) != nullptr);
			const bool needBridgeEngineer = needBridgeRepairEng && ownedEngineers == 0;
			const bool homeUnderUrgentAttack = graphNodes > 0u && graph.NodeStats[0].OwnUnderAttackUrgency > 0;
			const bool needHostileObjectiveEngineer = hasKnownHostileImmuneCapturable
				&& (ownedEngineers < (hasKnownHostileDestructibleBld ? (money >= 1500 ? 2 : 1) : 3));
			const int wantedCashTechEngineers = (knownUncapturedCashTechs > 0)
				? (extremeOreScarcity ? std::min(knownUncapturedCashTechs, money >= 2000 ? 6 : 3) : 1)
				: 0;
			const bool needObjectiveEngineer = needHostileObjectiveEngineer
				|| needBridgeEngineer
				|| (wantedCashTechEngineers > 0 && ownedEngineers < wantedCashTechEngineers);
			const bool savingForFirstWfQ0 = pHouse->NumWarFactories == 0
				&& effectiveRefineries >= 1
				&& minWarFactoryCost < INT32_MAX
				&& ownedCombatInf >= 6
				&& money < minWarFactoryCost;
			const bool q0NeedsCashFromQ1 = !needObjectiveEngineer
				&& !homeUnderUrgentAttack
				&& ((q0BuildingEcoOrFirstWf
						&& ownedHarvesters <= 2
						&& (ownedCombatInf >= 4 || pHouse->NumWarFactories == 0)
						&& money < 1200)
					|| savingForFirstWfQ0);
			const bool starveTanksGuard = !needObjectiveEngineer
				&& (pHouse->NumWarFactories > 0)
				&& (ownedCombatInf >= 12)
				&& (ownedCombatInf > ownedCombatVehs * 2 + 6)
				&& (money < 4000);
			const bool wfIdleNeedsCash = !needObjectiveEngineer
				&& !(homeUnderUrgentAttack && ownedCombatInf < 10)
				&& (pHouse->NumWarFactories > 0)
				&& (inProg[2] < 0)
				&& (ownedCombatInf >= 6)
				&& ((money < 2000)
					|| (effectiveRefineries >= 1 && ownedHarvesters < 2 && money < 2400));
			const bool shipyardIdleNeedsCash = !needObjectiveEngineer
				&& (pHouse->NumShipyards > 0)
				&& anyShipyardUseful
				&& (ownedCombatInf >= 10)
				&& (((pHouse->NumWarFactories == 0)
						&& (inProg[3] < 0)
						&& (ownedNavalCombatShips < 8)
						&& (money < 1600))
					|| (islandWithoutForwardFactory
						&& !homeUnderUrgentAttack
						&& (totalFerriesOwnedNow < 6 || ownedAntiShipNavalUnits < 6)
						&& ((inProg[3] < 0 && money < 1600) || (inProg[3] >= 0 && money < 400))));

			int16_t bestObjEngIdx = -1;

			if (needHostileObjectiveEngineer && inProg[1] < 0 && !savingForSoleMcv)
			{
				int bestObjEngCost = INT32_MAX;

				for (auto const pInf : InfantryTypeClass::Array)
				{
					if (!pInf || !pInf->Engineer || !NeuralAIv1Muscles::CanBuildUnderHumanRules(pHouse, pInf))
						continue;

					if (NeuralAI::PracticeRefusesFactoryType(pHouse, pInf))
						continue;

					if (NeuralAIv1Muscles::IsProductionBanned(pHouse, 2, pInf->ArrayIndex))
						continue;

					if (enforceUnitTierCap && !NeuralAIv1Muscles::IsUnitTierAllowedForV2(pHouse, pInf))
						continue;

					const int cost = std::max(0, pInf->GetActualCost(pHouse));

					if (!hasActiveIncome && cost > money)
						continue;

					if (!HasStartableFactoryForCandidateV2(pHouse, pInf, AbstractType::InfantryType, false, ownedDockingAircraft)
						|| !CanStartCandidateWithCreditsV2(money, cost, false))
					{
						continue;
					}

					if (cost < bestObjEngCost)
					{
						bestObjEngCost = cost;
						bestObjEngIdx = static_cast<int16_t>(pInf->ArrayIndex);
					}
				}
			}

			int16_t bestBridgeEngIdx = -1;

			if (bestObjEngIdx < 0
				&& needBridgeEngineer
				&& pHouse->NumBarracks > 0
				&& !outPool.InBlackout
				&& !savingForSoleMcv
				&& !savingForMcvFerry
				&& inProg[1] < 0)
			{
				int bestBridgeEngCost = INT32_MAX;

				for (auto const pInf : InfantryTypeClass::Array)
				{
					if (!pInf || !pInf->Engineer || !NeuralAIv1Muscles::CanBuildUnderHumanRules(pHouse, pInf))
						continue;

					if (NeuralAI::PracticeRefusesFactoryType(pHouse, pInf))
						continue;

					if (NeuralAIv1Muscles::IsProductionBanned(pHouse, 2, pInf->ArrayIndex))
						continue;

					if (enforceUnitTierCap && !NeuralAIv1Muscles::IsUnitTierAllowedForV2(pHouse, pInf))
						continue;

					const int cost = std::max(0, pInf->GetActualCost(pHouse));

					if (!hasActiveIncome && cost > money)
						continue;

					if (!HasStartableFactoryForCandidateV2(pHouse, pInf, AbstractType::InfantryType, false, ownedDockingAircraft)
						|| !CanStartCandidateWithCreditsV2(money, cost, false))
					{
						continue;
					}

					if (cost < bestBridgeEngCost)
					{
						bestBridgeEngCost = cost;
						bestBridgeEngIdx = static_cast<int16_t>(pInf->ArrayIndex);
					}
				}
			}

			int16_t bestCashTechEngIdx = -1;

			// Systematically train Engineers (only while idleEngineers == 0) to capture unclaimed neutral
			// and isolated hostile tech landmarks (Oil Derricks, Secret Labs, Tech Airports) so the AI
			// steals map economy and denies enemy expansion nodes, including when Immune Derricks is ON.
			const int forceCashTechEngTarget = (knownUncapturedTechs > 0 && idleEngineers == 0)
				? std::min(knownUncapturedTechs,
					(extremeOreScarcity || knownUncapturedTechs >= 4)
						? (money >= 1500 ? 4 : 2)
						: ((knownUncapturedCashTechs > 0) ? 2 : 1))
				: 0;

			if (bestObjEngIdx < 0
				&& bestBridgeEngIdx < 0
				&& forceCashTechEngTarget > 0
				&& ownedEngineers < forceCashTechEngTarget
				&& !outPool.InBlackout
				&& !savingForSoleMcv
				&& !savingForMcvFerry
				&& !homeUnderUrgentAttack
				&& !needHostileObjectiveEngineer
				&& inProg[1] < 0)
			{
				int bestCashTechEngCost = INT32_MAX;

				for (auto const pInf : InfantryTypeClass::Array)
				{
					if (!pInf || !pInf->Engineer || !NeuralAIv1Muscles::CanBuildUnderHumanRules(pHouse, pInf))
						continue;

					if (NeuralAI::PracticeRefusesFactoryType(pHouse, pInf))
						continue;

					if (NeuralAIv1Muscles::IsProductionBanned(pHouse, 2, pInf->ArrayIndex))
						continue;

					if (enforceUnitTierCap && !NeuralAIv1Muscles::IsUnitTierAllowedForV2(pHouse, pInf))
						continue;

					const int cost = std::max(0, pInf->GetActualCost(pHouse));

					if (money < cost)
						continue;

					if (!hasActiveIncome && ecoReserveCost > 0
						&& static_cast<int64_t>(money) < static_cast<int64_t>(ecoReserveCost) + cost)
					{
						continue;
					}

					if (!HasStartableFactoryForCandidateV2(pHouse, pInf, AbstractType::InfantryType, false, ownedDockingAircraft)
						|| !CanStartCandidateWithCreditsV2(money, cost, false))
					{
						continue;
					}

					if (cost < bestCashTechEngCost)
					{
						bestCashTechEngCost = cost;
						bestCashTechEngIdx = static_cast<int16_t>(pInf->ArrayIndex);
					}
				}
			}

			int16_t bestRemnantAntiSubInfIdx = -1;

			if (bestObjEngIdx < 0 && bestBridgeEngIdx < 0 && bestCashTechEngIdx < 0 && !needHostileObjectiveEngineer
				&& remnantNeedAntiSub && homeQuietForRemnant && ownedAmphibAntiSubCount < 3
				&& inProg[1] < 0 && !savingForSoleMcv)
			{
				bool bestHasSensors = false;
				int bestRemCost = INT32_MAX;

				for (auto const pInf : InfantryTypeClass::Array)
				{
					if (!pInf || !IsAmphibiousAntiSubV2(pInf) || !NeuralAIv1Muscles::CanBuildUnderHumanRules(pHouse, pInf))
						continue;

					if (NeuralAI::PracticeRefusesFactoryType(pHouse, pInf))
						continue;

					if (NeuralAIv1Muscles::IsProductionBanned(pHouse, 2, pInf->ArrayIndex))
						continue;

					if (enforceUnitTierCap && !NeuralAIv1Muscles::IsUnitTierAllowedForV2(pHouse, pInf))
						continue;

					const int cost = std::max(0, pInf->GetActualCost(pHouse));

					if (blackoutPowerReserve > 0
						&& static_cast<int64_t>(money) < static_cast<int64_t>(blackoutPowerReserve) + cost)
					{
						continue;
					}

					if (!hasActiveIncome && cost > money)
						continue;

					if (!HasStartableFactoryForCandidateV2(pHouse, pInf, AbstractType::InfantryType, false, ownedDockingAircraft)
						|| !CanStartCandidateWithCreditsV2(money, cost, false))
					{
						continue;
					}

					const bool hasSensors = pInf->Sensors || pInf->SensorsSight > 0;

					if (bestRemnantAntiSubInfIdx < 0
						|| (hasSensors && !bestHasSensors)
						|| (hasSensors == bestHasSensors && cost < bestRemCost))
					{
						bestHasSensors = hasSensors;
						bestRemCost = cost;
						bestRemnantAntiSubInfIdx = static_cast<int16_t>(pInf->ArrayIndex);
					}
				}
			}

			int16_t bestRemnantLandSensorInfIdx = -1;

			if (bestObjEngIdx < 0 && bestBridgeEngIdx < 0 && bestCashTechEngIdx < 0
				&& bestRemnantAntiSubInfIdx < 0 && !needHostileObjectiveEngineer
				&& remnantNeedLandSweep && homeQuietForRemnant && ownedDedicatedLandSensors < wantedRemnantLandSensors
				&& inProg[1] < 0 && !savingForSoleMcv)
			{
				bool bestHasDisguise = false;
				bool bestCanCrossWater = false;
				int bestRad = 0;
				int bestSensorCost = INT32_MAX;

				for (auto const pInf : InfantryTypeClass::Array)
				{
					if (!pInf || !NeuralAIv1Muscles::CanBuildUnderHumanRules(pHouse, pInf))
						continue;

					if (pInf->Engineer || (pInf->Infiltrate && pInf->Agent) || pInf->VehicleThief)
						continue;

					const bool hasDisguise = pInf->DetectDisguise || pInf->DetectDisguiseRange > 0;
					const int effRad = std::max(getEffectiveCloakSensorRad(pInf), pInf->DetectDisguiseRange);

					if (!hasDisguise && effRad < 3)
						continue;

					if (NeuralAI::PracticeRefusesFactoryType(pHouse, pInf))
						continue;

					if (NeuralAIv1Muscles::IsProductionBanned(pHouse, 2, pInf->ArrayIndex))
						continue;

					if (enforceUnitTierCap && !NeuralAIv1Muscles::IsUnitTierAllowedForV2(pHouse, pInf))
						continue;

					const int cost = std::max(0, pInf->GetActualCost(pHouse));

					if (blackoutPowerReserve > 0
						&& static_cast<int64_t>(money) < static_cast<int64_t>(blackoutPowerReserve) + cost)
					{
						continue;
					}

					if (!HasStartableFactoryForCandidateV2(pHouse, pInf, AbstractType::InfantryType, false, ownedDockingAircraft)
						|| !CanStartCandidateWithCreditsV2(money, cost, false))
					{
						continue;
					}

					const bool canCross = CanInfantryCrossWaterSelfV2(pInf);

					if (bestRemnantLandSensorInfIdx < 0
						|| (hasDisguise && !bestHasDisguise)
						|| (hasDisguise == bestHasDisguise && canCross && !bestCanCrossWater)
						|| (hasDisguise == bestHasDisguise && canCross == bestCanCrossWater && effRad > bestRad)
						|| (hasDisguise == bestHasDisguise && canCross == bestCanCrossWater && effRad == bestRad && cost < bestSensorCost))
					{
						bestHasDisguise = hasDisguise;
						bestCanCrossWater = canCross;
						bestRad = effRad;
						bestSensorCost = cost;
						bestRemnantLandSensorInfIdx = static_cast<int16_t>(pInf->ArrayIndex);
					}
				}
			}

			if (bestObjEngIdx >= 0)
			{
				q1.Open = false;
				q1.LayerALocked = true;
				q1.LayerAForcedTypeIdx = bestObjEngIdx;
				outPool.LayerAMask |= (1u << 1);
			}
			else if (bestBridgeEngIdx >= 0)
			{
				q1.Open = false;
				q1.LayerALocked = true;
				q1.LayerAForcedTypeIdx = bestBridgeEngIdx;
				outPool.LayerAMask |= (1u << 1);
			}
			else if (bestCashTechEngIdx >= 0)
			{
				q1.Open = false;
				q1.LayerALocked = true;
				q1.LayerAForcedTypeIdx = bestCashTechEngIdx;
				outPool.LayerAMask |= (1u << 1);
			}
			else if (bestRemnantAntiSubInfIdx >= 0)
			{
				q1.Open = false;
				q1.LayerALocked = true;
				q1.LayerAForcedTypeIdx = bestRemnantAntiSubInfIdx;
				outPool.LayerAMask |= (1u << 1);
			}
			else if (bestRemnantLandSensorInfIdx >= 0)
			{
				q1.Open = false;
				q1.LayerALocked = true;
				q1.LayerAForcedTypeIdx = bestRemnantLandSensorInfIdx;
				outPool.LayerAMask |= (1u << 1);
			}
			else if (savingForSoleMcv || savingForMcvFerry || q0NeedsCashFromQ1 || starveTanksGuard || wfIdleNeedsCash || shipyardIdleNeedsCash)
			{
				q1.Open = false;
				q1.LayerALocked = true;
				q1.LayerAForcedTypeIdx = -1;
				outPool.LayerAMask |= (1u << 1);
			}
			else if (inProg[1] >= 0)
			{
				q1.Open = false;
				q1.LayerALocked = true;
				q1.LayerAForcedTypeIdx = -1;
				outPool.LayerAMask |= (1u << 1);
			}
			else
			{
				std::vector<V2CandEntry> legal;

				for (auto const pInf : InfantryTypeClass::Array)
				{
					if (!pInf || !NeuralAIv1Muscles::CanBuildUnderHumanRules(pHouse, pInf))
						continue;

					if (NeuralAI::PracticeRefusesFactoryType(pHouse, pInf))
						continue;

					const bool isInProg = pInf->ArrayIndex == inProg[1];

					if (!isInProg && NeuralAIv1Muscles::IsProductionBanned(pHouse, 2, pInf->ArrayIndex))
						continue;

					if (enforceUnitTierCap && !isInProg && !NeuralAIv1Muscles::IsUnitTierAllowedForV2(pHouse, pInf))
						continue;

					// v1-Inspired Infantry Support Caps: prevent Dog/Suicide/Engineer/Spy/idle-AA spam so Q1 builds real troops
					if (!isInProg)
					{
						if (IsDogInfantryV2(pInf) && ownedDogs >= 2)
							continue;

						if (IsSuicideInfantryV2(pInf) && ownedSuicideInf >= 2)
							continue;

						// Demand-driven Engineer cap: never queue more engineers while >= 2 idle engineers
						// sit unused in Guard/Area_Guard, and bound total engineers to actual tech/objective
						// demand (2..8) instead of scaling up to 24 with Barracks count.
						const int maxIdleEngineers = (needObjectiveEngineer || needBridgeEngineer)
							? 3
							: ((knownUncapturedTechs >= 3 && !hasLegalRefinery) ? 3 : 2);
						const int maxEngineers = std::clamp(
							2 + std::min(4, knownUncapturedTechs)
								+ (needBridgeEngineer ? 1 : 0)
								+ (needObjectiveEngineer ? 2 : 0)
								+ (!hasLegalRefinery ? 2 : 0),
							2, 8);

						if (pInf->Engineer && (ownedEngineers >= maxEngineers || idleEngineers >= maxIdleEngineers))
							continue;

						if (IsSpyInfantryV2(pInf) && ownedSpies >= 2)
							continue;

						if (IsIvanBombInfantryV2(pInf) && ownedIvanInf >= (ownedCombatInf >= 12 ? 3 : 2))
							continue;

						if (IsHealerInfantryV2(pInf) && ownedHealerInf >= std::clamp(ownedCombatInf / 6, 1, 3))
							continue;

						if (IsMindControlOrChaosInfantryV2(pInf) && ownedMindControlInf >= std::max(3, ownedCombatInf / 5))
							continue;

						if (IsAAOnlyTechnoTypeV2(pInf))
						{
							const int maxInfAAOnly = enemyAirPresent
								? std::clamp(3 + knownEnemyAirVal / 600, 4, 14)
								: 2;

							if (ownedAAOnlyInf >= maxInfAAOnly)
								continue;
						}

						if (!pInf->Engineer && !CanInfantryCrossWaterSelfV2(pInf))
						{
							if (throttleStrandedGroundSpam && ownedGroundOnlyCombatInf >= 18)
								continue;

							if (islandWithoutForwardFactory)
							{
								const int maxIslandStrandedInf = std::clamp(16 + totalFerriesOwnedNow * 5, 16, 48);

								if (ownedGroundOnlyCombatInf >= maxIslandStrandedInf)
									continue;
							}
						}
					}

					const int cost = std::max(0, pInf->GetActualCost(pHouse));

					if (blackoutPowerReserve > 0 && !isInProg
						&& static_cast<int64_t>(money) < static_cast<int64_t>(blackoutPowerReserve) + cost)
					{
						continue;
					}

					if (!hasActiveIncome && !isInProg)
					{
						if (cost > money)
							continue;

						if (ecoReserveCost > 0
							&& static_cast<int64_t>(money) < static_cast<int64_t>(ecoReserveCost) + cost)
						{
							continue;
						}
					}

					if (earlyRefExpandReserve && !isInProg
						&& !(pInf->Engineer && (needObjectiveEngineer || needBridgeEngineer || (ownedEngineers == 0 && knownUncapturedTechs > 0)))
						&& static_cast<int64_t>(money) - cost < static_cast<int64_t>(minExpandRefCost))
					{
						continue;
					}

					if (!isInProg
						&& (!HasStartableFactoryForCandidateV2(pHouse, pInf, AbstractType::InfantryType, false, ownedDockingAircraft)
							|| !CanStartCandidateWithCreditsV2(money, cost, false)))
					{
						continue;
					}

					V2CandEntry entry {};
					entry.EngineTypeIdx = static_cast<int16_t>(pInf->ArrayIndex);
					entry.Type = pInf;
					entry.IsInProgress = isInProg;
					entry.OwnsNativeSide = ownHouseBit == 0u || pInf->InOwners(ownHouseBit);
					entry.Cost = cost;
					legal.push_back(entry);
				}

				if (remnantNeedAntiSub && homeQuietForRemnant && ownedAmphibAntiSubCount < 6 && !legal.empty())
				{
					bool hasAntiSubOrSensorInf = false;

					for (auto const& e : legal)
					{
						if (e.Type && (IsAmphibiousAntiSubV2(e.Type) || e.Type->Sensors || e.Type->SensorsSight > 0))
						{
							hasAntiSubOrSensorInf = true;
							break;
						}
					}

					if (hasAntiSubOrSensorInf)
					{
						std::erase_if(legal, [needBridgeEngineer](const V2CandEntry& e)
						{
							const auto* const pInfType = static_cast<const InfantryTypeClass*>(e.Type);
							return !e.IsInProgress && e.Type
								&& !(needBridgeEngineer && pInfType->Engineer)
								&& !IsAmphibiousAntiSubV2(e.Type)
								&& !e.Type->Sensors && e.Type->SensorsSight <= 0;
						});
					}
				}

				const int desiredMobileAAInf = std::clamp(knownEnemyAirVal / 500, 4, 16);

				if (severeAirDeficit && !savingForSoleMcv && !earlyRefExpandReserve
					&& !(remnantNeedAntiSub && homeQuietForRemnant)
					&& ownedMobileAAInf < desiredMobileAAInf
					&& ownedMobileAAInf * 100 < (ownedCombatInf + 6) * 40
					&& !legal.empty())
				{
					bool hasBuildAAInf = false;

					for (auto const& e : legal)
					{
						if (e.Type && CanUnitShootAirV2(e.Type) && e.Cost <= std::max(money, 1000))
						{
							hasBuildAAInf = true;
							break;
						}
					}

					if (hasBuildAAInf)
					{
						std::erase_if(legal, [needBridgeEngineer, needObjectiveEngineer](const V2CandEntry& e)
						{
							const auto* const pInfType = static_cast<const InfantryTypeClass*>(e.Type);
							return !e.IsInProgress && e.Type
								&& !((needBridgeEngineer || needObjectiveEngineer) && pInfType->Engineer)
								&& !CanUnitShootAirV2(e.Type);
						});
					}
				}

				// Q1 Fog-Fair Counter-Cohort & Multi-Counter Rotation: when the enemy army is clearly
				// profiled (or actively attacking), filter out counter-ineffective combat infantry while
				// keeping ALL strong counter options in the cohort, and apply a 55% monotony brake so
				// factions rotate across multiple valid infantry counters instead of spamming one type.
				if (!savingForSoleMcv && !earlyRefExpandReserve
					&& !(remnantNeedAntiSub && homeQuietForRemnant)
					&& !(severeAirDeficit && ownedMobileAAInf < desiredMobileAAInf)
					&& legal.size() > 1u)
				{
					auto isCombatInfCand = [](const InfantryTypeClass* pIT) noexcept -> bool
					{
						return pIT && !pIT->Engineer && !(pIT->Infiltrate && pIT->Agent)
							&& !pIT->Thief && !pIT->VehicleThief && !pIT->C4 && !pIT->Ivan
							&& !pIT->Doggie && !pIT->Slaved && !pIT->Insignificant
							&& (pIT->GetWeapon(0, false).WeaponType != nullptr
								|| pIT->GetWeapon(1, false).WeaponType != nullptr);
					};

					bool infCounterUnderAttack = false;
					int bestInfCounter = INT32_MIN;

					for (auto const& e : legal)
					{
						if (!e.Type || e.Type->WhatAmI() != AbstractType::InfantryType)
							continue;

						auto const pIT = static_cast<const InfantryTypeClass*>(e.Type);

						if (!isCombatInfCand(pIT) || e.Cost > std::max(money, 1200))
							continue;

						const int cb = NeuralAIv1Muscles::GetCounterBonusForV2(pHouse, pIT, infCounterUnderAttack);

						if (cb > bestInfCounter)
							bestInfCounter = cb;
					}

					const int infTrigger = infCounterUnderAttack ? 140 : 240;

					if (bestInfCounter >= infTrigger)
					{
						const int cohortFloor = std::max(40, bestInfCounter - (infCounterUnderAttack ? 220 : 280));
						int strongInfCount = 0;

						for (auto const& e : legal)
						{
							if (!e.Type || e.Type->WhatAmI() != AbstractType::InfantryType)
								continue;

							auto const pIT = static_cast<const InfantryTypeClass*>(e.Type);

							if (!isCombatInfCand(pIT) || e.Cost > std::max(money, 1200))
								continue;

							bool ua = false;

							if (NeuralAIv1Muscles::GetCounterBonusForV2(pHouse, pIT, ua) >= cohortFloor)
								++strongInfCount;
						}

						if (strongInfCount >= 1)
						{
							std::erase_if(legal, [&](const V2CandEntry& e)
							{
								if (e.IsInProgress || !e.Type || e.Type->WhatAmI() != AbstractType::InfantryType)
									return false;

								auto const pIT = static_cast<const InfantryTypeClass*>(e.Type);

								if (!isCombatInfCand(pIT))
									return false;

								bool ua = false;
								const int cb = NeuralAIv1Muscles::GetCounterBonusForV2(pHouse, pIT, ua);
								return infCounterUnderAttack ? (cb < cohortFloor) : (cb < 0);
							});
						}
					}

					if (ownedCombatInf >= 12 && legal.size() > 1u)
					{
						int altInfCands = 0;
						bool hasDomInf = false;

						for (auto const& e : legal)
						{
							if (!e.Type || e.Type->WhatAmI() != AbstractType::InfantryType)
								continue;

							auto const pIT = const_cast<InfantryTypeClass*>(static_cast<const InfantryTypeClass*>(e.Type));

							if (!isCombatInfCand(pIT))
								continue;

							const int ownedThis = pHouse->CountOwnedAndPresent(pIT);

							if (ownedThis >= 8 && ownedThis * 100 >= ownedCombatInf * 55)
							{
								hasDomInf = true;
							}
							else if (e.Cost <= std::max(money, 1000))
							{
								bool ua = false;

								if (NeuralAIv1Muscles::GetCounterBonusForV2(pHouse, pIT, ua) >= -40)
									++altInfCands;
							}
						}

						if (hasDomInf && altInfCands >= 1)
						{
							std::erase_if(legal, [&](const V2CandEntry& e)
							{
								if (e.IsInProgress || !e.Type || e.Type->WhatAmI() != AbstractType::InfantryType)
									return false;

								auto const pIT = const_cast<InfantryTypeClass*>(static_cast<const InfantryTypeClass*>(e.Type));

								if (!isCombatInfCand(pIT))
									return false;

								const int ownedThis = pHouse->CountOwnedAndPresent(pIT);
								return ownedThis >= 8 && ownedThis * 100 >= ownedCombatInf * 55;
							});
						}
					}
				}

				if (!legal.empty())
				{
					int minInfCost = INT32_MAX;
					bool hasAAInfCand = false;

					for (auto const& e : legal)
					{
						if (e.Cost < minInfCost)
							minInfCost = e.Cost;

						if (CanUnitShootAirV2(e.Type))
							hasAAInfCand = true;
					}

					const bool airEmergencyInfNoWait = severeAirDeficit && hasAAInfCand
						&& hasCashOrIncome && !outPool.InBlackout && !savingForSoleMcv && minInfCost <= money;
					const bool earlyInfNoWait = hasCashOrIncome && !outPool.InBlackout && !savingForSoleMcv
						&& !earlyRefExpandReserve
						&& minInfCost <= money
						&& ((pHouse->NumWarFactories == 0 && ownedCombatInf < 16 && money >= 1200)
							|| (ownedCombatInf < 8 && money >= 1600));
					const bool storageOrBankBurnInfNoWait = hasCashOrIncome && !outPool.InBlackout && !savingForSoleMcv
						&& !earlyRefExpandReserve && !throttleStrandedGroundSpam && !islandWithoutForwardFactory
						&& minInfCost <= money
						&& (storageBurnPressure || (money >= 8000 && pHouse->NumWarFactories >= 2));
					const bool floatingCashNoWait = airEmergencyInfNoWait || earlyInfNoWait || storageOrBankBurnInfNoWait;

					if (floatingCashNoWait)
						outPool.LayerAMask |= (1u << 1);

					q1.Open = true;
					outPool.OpenMask |= (1u << 1);
					FinalizeQueueCandidates(q1, legal, QUEUE_MAX_CANDS[1], poolCursor, !floatingCashNoWait, pHouse, &ferryCtx);
				}
				else
				{
					q1.Open = false;
					q1.LayerALocked = true;
					q1.LayerAForcedTypeIdx = -1;
					outPool.LayerAMask |= (1u << 1);
				}
			}
		}

		// Wave ferry scaling & Layer-A forcing context (scales proportionally to stranded island armies
		// and active cross-water cargo demand while yielding surface ferries to escort warships under blockade).
		const int totalOwnedWaveFerries = ownedWaterSurfaceTrans + ownedAirTransports;
		int totalOwnedFerrySeats = 0;

		for (int lim = 1; lim <= 15; ++lim)
			totalOwnedFerrySeats += ownedFerrySeatsByLimit[static_cast<size_t>(lim)];

		int wantedWaveFerries = 0;

		if ((mapNeedsWaterTransport || hasActiveWaterCrossingNeed) && !remnantFocusEcoAndProd)
		{
			if (mapNeedsWaterTransport && !anyGroundReachFront)
			{
				if (hasEnemyIslandWarFactory && strandedHomeGroundCombat < 20)
				{
					// Local War Factory on the enemy island is online and home island has been evacuated:
					// keep a light reserve fleet and pour credits directly into forward-spawned combat armies.
					wantedWaveFerries = std::clamp(2 + ownedRealCombatUnits / 24, 2, 6);
				}
				else
				{
					// Either no forward factory on the enemy island yet OR >= 20 ground combat units remain
					// stranded on the home island: scale up a large transport armada (up to 18) to evacuate them.
					const int ferryDemandUnits = std::max(strandedHomeGroundCombat, ownedRealCombatUnits);
					wantedWaveFerries = std::clamp(
						3 + ferryDemandUnits / 8
							+ (money >= 10000 ? 4 : 0)
							+ (money >= 25000 ? 4 : 0),
						3, 18);
				}
			}
			else if (waitingWaterTotalSize > 0 || !crossingNeedTypes.empty())
			{
				wantedWaveFerries = std::clamp(2 + waitingWaterTotalSize / 8, 2, 12);
			}
		}

		ferryCtx.WantedWaveFerries = wantedWaveFerries;
		const bool needFirstWaveFerry = (totalOwnedWaveFerries == 0)
			&& (waitingWaterTotalSize > 0
				|| !crossingNeedTypes.empty()
				|| (mapNeedsWaterTransport && !anyGroundReachFront && ownedRealCombatUnits >= 6));
		const bool needMoreWaveFerries = (wantedWaveFerries > 0)
			&& (totalOwnedWaveFerries < wantedWaveFerries)
			&& (waitingWaterTotalSize > totalOwnedFerrySeats
				|| (!anyGroundReachFront && (!hasEnemyIslandWarFactory || strandedHomeGroundCombat >= 20)
					&& ownedRealCombatUnits >= 14
					&& (idleWaterAirTransTotal < 2 || totalOwnedWaveFerries * 2 < wantedWaveFerries))
				|| (!anyGroundReachFront && ownedRealCombatUnits >= 20 && idleWaterAirTransTotal == 0))
			&& (ownNavalPower * 2 >= knownEnemyNavalVal || ownedWaterSurfaceTrans < 2
				|| ferryCtx.HasBuildableAirOrSubForReq);
		const bool needWaveFerryForce = (needFirstWaveFerry || needMoreWaveFerries)
			&& !outPool.InBlackout
			&& !savingForSoleMcv
			&& hasCashOrIncome;
		bool waveFerryForced = false;

		// Q2: Ground Vehicles & Q3: Naval Ships
		if (pHouse->NumWarFactories > 0 || pHouse->NumShipyards > 0)
		{
			const UnitTypeClass* const pInProgVeh = (inProg[2] >= 0 && inProg[2] < UnitTypeClass::Array.Count)
				? UnitTypeClass::Array.GetItem(inProg[2])
				: nullptr;
			const bool inProgIsHarvester = pInProgVeh && (pInProgVeh->Harvester || pInProgVeh->ResourceGatherer
				|| pInProgVeh->Weeder || pInProgVeh->Enslaves != nullptr);
			const bool inProgIsMcv = pInProgVeh && pInProgVeh->DeploysInto && pInProgVeh->DeploysInto->ConstructionYard;
			const bool harvStarveUnlockQ2 = outPool.ZeroIncome && !groundOreExhausted && effectiveRefineries > 0
				&& ownedHarvesters == 0 && minHarvCost < INT32_MAX && money < minHarvCost
				&& !inProgIsHarvester && !inProgVehNearlyDone;
			const bool soleMcvUnlockQ2 = (savingForSoleMcv || needSoleMcv) && !inProgIsMcv && !inProgVehNearlyDone;
			const bool lockBusyQ2 = pHouse->NumWarFactories > 0 && inProg[2] >= 0
				&& !soleMcvUnlockQ2 && !harvStarveUnlockQ2;
			const bool lockQ3SoleMcv = pHouse->NumShipyards > 0 && savingForSoleMcv;
			const bool lockBusyQ3 = pHouse->NumShipyards > 0 && !savingForSoleMcv && inProg[3] >= 0;
			const bool scanQ2 = pHouse->NumWarFactories > 0 && !lockBusyQ2;
			const bool scanQ3 = pHouse->NumShipyards > 0 && !lockQ3SoleMcv && !lockBusyQ3;

			std::vector<V2CandEntry> vehLegal;
			std::vector<V2CandEntry> shipLegal;
			bool hasHarvInVehLegal = false;

			if (scanQ2 || scanQ3)
			{
				for (auto const pUnit : UnitTypeClass::Array)
				{
					if (!pUnit || !NeuralAIv1Muscles::CanBuildUnderHumanRules(pHouse, pUnit))
						continue;

					if (NeuralAI::PracticeRefusesFactoryType(pHouse, pUnit))
						continue;

					const bool isNaval = pUnit->Naval;

					if ((isNaval && !scanQ3) || (!isNaval && !scanQ2))
						continue;

					const int qIdx = isNaval ? 3 : 2;
					const int banQueue = isNaval ? 3 : 1;
					const bool rawInProg = pUnit->ArrayIndex == inProg[static_cast<size_t>(qIdx)];
					const bool isInProg = rawInProg && (isNaval || (!harvStarveUnlockQ2 && !soleMcvUnlockQ2));

					if (!isInProg && NeuralAIv1Muscles::IsProductionBanned(pHouse, banQueue, pUnit->ArrayIndex))
						continue;

					if (enforceUnitTierCap && !isInProg && !NeuralAIv1Muscles::IsUnitTierAllowedForV2(pHouse, pUnit))
						continue;

					const bool isMcv = pUnit->DeploysInto && pUnit->DeploysInto->ConstructionYard;

					if (isMcv && !isInProg)
					{
						if (campaignRestricted)
							continue;

						const int ownedCyOfThisType = BuildingTypeExt::CountOwnedNowWithDeployOrUpgrade(pUnit->DeploysInto, pHouse);
						const bool rebuildMissingFactionCy = (ownedCyOfThisType == 0) && (pHouse->ConYards.Count < 8);
						const int baseMaxNativeCy = effectiveRefineries >= 6
							? 6
							: ((effectiveRefineries >= 3 || storageBurnPressure || money >= 20000) ? 4 : 3);
						// Nomadic expansion MCVs in active ExpandFortify/transport transit stay outside stationary ConYard
						// limits, and uncolonized ore/island nodes grant up to +3 extra nomadic expansion slots.
						const int nomadExtraSlots = (uncolonizedExpandNodes > 0 || hasActiveExpandTask)
							? std::min(3, uncolonizedExpandNodes + (hasActiveExpandTask ? 1 : 0))
							: 0;
						const int coastalMcvSlot = allowCoastalBeachheadMcv ? 1 : 0;
						const int maxNativeCy = baseMaxNativeCy + nomadExtraSlots + coastalMcvSlot;
						const bool tooManyUndeployed = ownsIdleUndeployedMcv >= 1 || ownsNomadTransitMcv >= 2;

						if (tooManyUndeployed || (!rebuildMissingFactionCy && (pHouse->ConYards.Count + ownsIdleUndeployedMcv) >= maxNativeCy))
							continue;

						// Require real eco + combat core before spending $3000 on an extra MCV (never bypass via high starting credits)
						if (pHouse->ConYards.Count >= 1)
						{
							if (rebuildMissingFactionCy && ownedRealCombatUnits < 3)
								continue;

							if (!rebuildMissingFactionCy && (effectiveRefineries < 2 || (ownedRealCombatUnits < 4 && money < 6000)))
								continue;
						}
					}

					if (!isNaval && needSoleMcv && !isMcv && !isInProg)
						continue;

					const int cost = std::max(0, pUnit->GetActualCost(pHouse));
					const bool isHarvUnit = pUnit->Harvester || pUnit->ResourceGatherer || pUnit->Weeder
						|| pUnit->Enslaves != nullptr;
					const bool isEcoRec = isHarvUnit || isMcv;
					const bool needSoleHarv = !needSoleMcv && !groundOreExhausted && !hasActiveIncome && effectiveRefineries > 0
						&& ownedHarvesters == 0 && minHarvCost < INT32_MAX;

					if (!isNaval && needSoleHarv && !isHarvUnit && !isInProg)
						continue;

					// Harvester Spam Shield: scale with refineries up to 32 so multi-outpost expansions boom like v1.
					// Mobile/slave refineries (e.g. SMIN deploying into YAREFN) also increment effectiveRefineries,
					// so cap them against refinery scaling (6..14) to prevent an unbounded self-reinforcing loop.
					// Under groundOreExhausted (0 known ore & 0 spawner trees), stop building useless harvesters!
					if (!isNaval && isHarvUnit && !isInProg)
					{
						if (groundOreExhausted && (ownedHarvesters >= 1 || exploredPctQ10 >= 200 || Unsorted::CurrentFrame >= 3600))
							continue;

						const bool isMobileRefineryUnit = pUnit->Enslaves != nullptr
							|| (pUnit->DeploysInto != nullptr && IsRefineryOrMinerBldV2(pUnit->DeploysInto));

						if (isMobileRefineryUnit)
						{
							const int maxMobileRefs = std::clamp(
								5 + pHouse->ConYards.Count * 2 + uncolonizedOreNodes * 2, 6, 14);

							if (effectiveRefineries >= maxMobileRefs)
								continue;
						}

						const int maxHarvs = std::clamp(effectiveRefineries * 2, 2, 32);

						if (ownedHarvesters >= maxHarvs)
							continue;
					}

					// v1-Inspired Support/Transport/Specialist Vehicle & Naval Caps: prevent Nighthawk/LCRF/Repair/TerrorDrone/idle-AA/Nanocore spam
					if (!isInProg && !isHarvUnit && !isMcv)
					{
						if (IsLimpetTrackingDroneV2(pUnit))
						{
							const bool shroudRegrows = ScenarioClass::Instance
								&& ScenarioClass::Instance->ShroudRegrowTimer.StartTime >= 0;

							if ((!enemyHasKnownGapGenerator && !shroudRegrows)
								|| pHouse->CountOwnedAndPresent(pUnit) >= 1)
							{
								continue;
							}
						}

						if (IsBaseDeployerUnitV2(pUnit))
						{
							if (campaignRestricted)
								continue;

							auto const pDepBld = pUnit->DeploysInto;
							const bool deploysWaterBld = IsWaterBuildingDeployerV2(pUnit);

							if (deploysWaterBld && !mapHasUsefulWater && !contestWaterOrBeachhead)
								continue;

							int undeployedSameCore = 0;

							for (auto const pOwnU : UnitClass::Array)
							{
								if (pOwnU && pOwnU->Owner == pHouse && pOwnU->IsAlive && !pOwnU->InLimbo
									&& pOwnU->Type == pUnit)
								{
									undeployedSameCore++;
								}
							}

							const bool isUniqueCore = IsPassiveTechBuildingV2(pDepBld) || IsUniqueUtilityBuildingV2(pDepBld);
							const int ownedDeployed = BuildingTypeExt::CountOwnedNowWithDeployOrUpgrade(pDepBld, pHouse);
							const int depCat = FactoryCapCategoryV2(pDepBld);

							if (deploysWaterBld && depCat == 2)
							{
								const int maxWaterYards = std::min(facCatCaps[2], contestWaterOrBeachhead ? 8 : 1);
								const int ownedCoreEggs = std::max(undeployedSameCore, pHouse->CountOwnedAndPresent(pUnit));

								if (pHouse->NumShipyards + ownedCoreEggs >= maxWaterYards
									|| (contestWaterOrBeachhead ? (ownedCoreEggs >= 6) : (ownedCoreEggs >= 1)))
								{
									continue;
								}
							}
							else if (deploysWaterBld)
							{
								const int extraOutposts = std::max(0, pHouse->ConYards.Count - 1);
								const int maxWaterCores = contestWaterOrBeachhead
									? std::clamp(2 + extraOutposts, 2, 4)
									: 1;
								const int maxShipyardContext = std::min(facCatCaps[2], 8);

								if (undeployedSameCore >= maxWaterCores
									|| (isUniqueCore && ownedDeployed >= 1)
									|| (!homeUnderThreat && pHouse->NumShipyards >= maxShipyardContext))
								{
									continue;
								}
							}
							else
							{
								if (undeployedSameCore >= 1 || (isUniqueCore && ownedDeployed >= 1))
									continue;

								if (depCat >= 0 && facCatCounts[static_cast<size_t>(depCat)] >= facCatCaps[static_cast<size_t>(depCat)])
									continue;
							}
						}

						if (IsUnitCarryallV2(pUnit))
						{
							if (!allowAnotherCarryall)
								continue;
						}
						else if (IsTransportUnitV2(pUnit))
						{
							if (NeuralAIv1Muscles::IsWaterOrAirPassengerTransportTypeForV2(pUnit))
							{
								if (!AllowWaveTransportCandidateV2(pHouse, pUnit, ferryCtx))
									continue;
							}
							else
							{
								const int maxLandApcs = ownedCombatInf >= 10 ? 3 : (mapNeedsWaterTransport ? 1 : 2);

								if (ownedLandApcs >= maxLandApcs)
									continue;
							}
						}

						if (IsRepairOrUnarmedSupportUnitV2(pUnit))
						{
							const int maxSupport = ownedCombatVehs >= 6 ? 2 : 1;

							if (ownedSupportVehs >= maxSupport)
								continue;
						}

						if (IsParasiteOrSuicideUnitV2(pUnit))
						{
							const int maxParasite = ownedCombatVehs >= 4 ? 3 : 2;

							if (ownedParasiteOrSuicideVeh >= maxParasite)
								continue;
						}

						if (IsMindControlUnitV2(pUnit))
						{
							const int maxMindCtrl = std::max(2, ownedCombatVehs / 4);

							if (ownedMindControlVeh >= maxMindCtrl)
								continue;
						}

						if (isNaval && !IsTransportUnitV2(pUnit) && !pUnit->DeploysInto
							&& !IsAmphibiousLandCapableNavalV2(pUnit))
						{
							// Never spam trapped water-only combat ships inside an enclosed pond/canal that
							// reaches neither enemy ships nor enemy coast within weapon range (amphibious
							// land-capable ships such as ADVDEST are exempt because they can walk onto land).
							if (!anyShipyardUseful)
								continue;

							// Under remnant anti-sub cleanup, never dump water-only ships into a disconnected
							// water basin when known enemy naval units are elsewhere.
							if (remnantNeedAntiSub && homeQuietForRemnant
								&& !anyShipyardReachesEnemyNavy && knownHostileNavalUnits > 0)
							{
								continue;
							}

							const int landRange = GetLandBombardRangeCellsV2(pUnit);
							const bool isPureAntiShip = landRange == 0 && !CanUnitShootAirV2(pUnit);
							const bool needFirstAntiSubShip = (knownHostileUnderwaterUnits > 0
									&& ownedUnderwaterCapableShips == 0
									&& CanUnitHitUnderwaterV2(pUnit))
								|| (crossingSurfaceDanger >= 200
									&& ownedUnderwaterCapableShips < 4
									&& (CanUnitHitUnderwaterV2(pUnit) || pUnit->Sensors || pUnit->SensorsSight > 0));

							// Cap pure anti-ship warships proportionally to real enemy naval force so Q3
							// channels production into shore-bombardment vessels once sea control is secured.
							if (isPureAntiShip && !needFirstAntiSubShip
								&& ownedPureAntiShipCount >= 4 && ownedPureAntiShipVal >= pureAntiShipBudget)
							{
								continue;
							}

							// When there is zero enemy navy in our Shipyards' reachable water zone(s), compare
							// each ship's real INI land-bombardment range directly against min water->enemy distance
							// (bestShipyardMinEnemyBldDist <= landRange + 1). Pure anti-ship ships (landRange == 0)
							// are excluded unless providing limited AA defense against active enemy air. Also cap
							// closed-canal shore-bombardment fleets at 12 vessels so floating cash builds ground/air armies.
							if (!anyShipyardReachesEnemyNavy && knownHostileBuildings > 0)
							{
								const bool canShellEnemy = landRange > 0
									&& bestShipyardMinEnemyBldDist <= landRange + 1
									&& ownedNavalCombatShips < 12;
								const bool allowDefensiveAA = enemyAirPresent && CanUnitShootAirV2(pUnit) && ownedNavalAABoats < 3;
								const bool allowCoastalEscort = (anyShipyardReachesEnemyShore || enemyNavalIntelPresent)
									&& ownedNavalCombatShips < 4;

								if (!canShellEnemy && !allowDefensiveAA && !allowCoastalEscort)
									continue;
							}
						}

						if (IsAAOnlyTechnoTypeV2(pUnit))
						{
							if (!enemyAirPresent)
							{
								if (ownedAAOnlyUnits >= 1)
									continue;
							}
							else if (isNaval)
							{
								const int maxNavalAAOnly = std::clamp(2 + knownEnemyAirVal / 1000, 3, 8);

								if (ownedAAOnlyNavalUnits >= maxNavalAAOnly)
									continue;
							}
							else
							{
								const int maxGroundAAOnly = std::clamp(3 + knownEnemyAirVal / 800, 4, 10);

								if (ownedAAOnlyGroundUnits >= maxGroundAAOnly)
									continue;
							}
						}

						if (!isNaval && remnantNeedAntiSub && homeQuietForRemnant
							&& knownHostileGroundUnits == 0 && knownHostileLandBuildings == 0
							&& !IsTransportUnitV2(pUnit) && !IsUnitCarryallV2(pUnit) && !IsBaseDeployerUnitV2(pUnit)
							&& !CanVehicleCrossWaterSelfV2(pUnit) && !CanUnitShootAirV2(pUnit)
							&& !pUnit->Sensors && pUnit->SensorsSight <= 0)
						{
							continue;
						}

						if (!isNaval && !isHarvUnit && !IsTransportUnitV2(pUnit) && !IsUnitCarryallV2(pUnit)
							&& !IsBaseDeployerUnitV2(pUnit) && pUnit->DeploysInto == nullptr
							&& !CanVehicleCrossWaterSelfV2(pUnit))
						{
							if (throttleStrandedGroundSpam && ownedGroundOnlyCombatVehs >= 14)
								continue;

							if (islandWithoutForwardFactory)
							{
								const int maxIslandStrandedVeh = std::clamp(12 + totalFerriesOwnedNow * 4, 12, 40);

								if (ownedGroundOnlyCombatVehs >= maxIslandStrandedVeh)
									continue;

								if (pHouse->NumShipyards > 0 && anyShipyardUseful
									&& ownedGroundOnlyCombatVehs >= 10
									&& !needSoleMcv && !savingForSoleMcv && !harvStarveUnlockQ2
									&& (totalFerriesOwnedNow < 4
										|| (seaBlockadedOrContested && ownedAntiShipNavalUnits < 4))
									&& ((inProg[3] < 0 && money < 1400) || (inProg[3] >= 0 && money < 400)))
								{
									continue;
								}
							}
						}
					}

					const bool soleHarvRecovery = isHarvUnit && ownedHarvesters == 0;

					if (blackoutPowerReserve > 0 && !isInProg && !soleHarvRecovery
						&& static_cast<int64_t>(money) < static_cast<int64_t>(blackoutPowerReserve) + cost)
					{
						continue;
					}

					if (!hasActiveIncome && !isInProg && !isEcoRec)
					{
						if (cost > money)
							continue;

						if (ecoReserveCost > 0
							&& static_cast<int64_t>(money) < static_cast<int64_t>(ecoReserveCost) + cost)
						{
							continue;
						}
					}

					if (!isNaval && earlyRefExpandReserve && !isInProg && !isHarvUnit
						&& static_cast<int64_t>(money) - cost < static_cast<int64_t>(minExpandRefCost))
					{
						continue;
					}

					if (!isInProg
						&& (!HasStartableFactoryForCandidateV2(pHouse, pUnit, AbstractType::UnitType, isNaval, ownedDockingAircraft)
							|| !CanStartCandidateWithCreditsV2(money, cost, false)))
					{
						continue;
					}

					V2CandEntry entry {};
					entry.EngineTypeIdx = static_cast<int16_t>(pUnit->ArrayIndex);
					entry.Type = pUnit;
					entry.IsInProgress = isInProg;
					entry.OwnsNativeSide = ownHouseBit == 0u || pUnit->InOwners(ownHouseBit);
					entry.Cost = cost;

					if (isNaval)
					{
						shipLegal.push_back(entry);
					}
					else
					{
						vehLegal.push_back(entry);

						if (isHarvUnit)
							hasHarvInVehLegal = true;
					}
				}
			}

			bool hasArmedNavalCombatInQ3 = false;
			bool hasAntiShipEscortInQ3 = false;

			for (auto const& e : shipLegal)
			{
				auto const* const pShipType = static_cast<const UnitTypeClass*>(e.Type);

				if (pShipType && !IsTransportUnitV2(pShipType) && !pShipType->DeploysInto
					&& IsArmedNavalUnitV2(pShipType))
				{
					hasArmedNavalCombatInQ3 = true;

					if (!IsAAOnlyTechnoTypeV2(pShipType)
						&& pShipType->NavalTargeting != NavalTargetingType::Naval_None)
					{
						hasAntiShipEscortInQ3 = true;
					}
				}
			}

			const bool deferSurfaceFerryForEscorts = seaBlockadedOrContested
				&& ownedWaterSurfaceTrans >= 2
				&& ownedAntiShipNavalUnits < 4
				&& hasAntiShipEscortInQ3;
			const bool highSeaDangerPreferAir = crossingSurfaceDanger >= 600
				&& crossingAirDanger * 2 < crossingSurfaceDanger
				&& ferryCtx.HasBuildableAirOrSubForReq;
			const int16_t q3McvFerryPreview = (needMcvFerry && pHouse->NumShipyards > 0
					&& !lockQ3SoleMcv && !lockBusyQ3)
				? PickMcvFerryCandidateV2(shipLegal, waitingFerryMcvSize)
				: static_cast<int16_t>(-1);
			const int16_t q3WaveFerryIdx = (needWaveFerryForce && !savingForMcvFerry && q3McvFerryPreview < 0
					&& !deferSurfaceFerryForEscorts && !highSeaDangerPreferAir
					&& pHouse->NumShipyards > 0 && !lockQ3SoleMcv && !lockBusyQ3 && inProg[3] < 0)
				? PickWaveFerryCandidateV2(shipLegal, reqSizeLimit, money, true, hasActiveIncome)
				: static_cast<int16_t>(-1);

			if (pHouse->NumWarFactories > 0)
			{
				auto& q2 = outPool.Queues[2];
				q2.InProgressTypeIdx = inProg[2];
				const int16_t q2McvFerryIdx = (needMcvFerry && !lockBusyQ2 && !needSoleMcv && !savingForSoleMcv
						&& !harvStarveUnlockQ2 && inProg[2] < 0)
					? PickMcvFerryCandidateV2(vehLegal, waitingFerryMcvSize)
					: static_cast<int16_t>(-1);
				const int16_t q2WaveFerryIdx = (q3WaveFerryIdx < 0 && q2McvFerryIdx < 0 && !waveFerryForced
						&& needWaveFerryForce && !earlyRefExpandReserve && !lockBusyQ2 && !needSoleMcv
						&& !savingForSoleMcv && !savingForMcvFerry && !harvStarveUnlockQ2 && inProg[2] < 0)
					? PickWaveFerryCandidateV2(vehLegal, reqSizeLimit, money,
						!deferSurfaceFerryForEscorts && !highSeaDangerPreferAir, hasActiveIncome)
					: static_cast<int16_t>(-1);
				// Scale Construction Yards under silo-overflow pressure, large bank surpluses,
				// distant uncolonized ore expansion (especially once home ore thins or on derrick maps),
				// or when establishing an enemy-island beachhead ConYard for forward local factory production.
				const bool hasExpandEcoBase = effectiveRefineries >= 2
					|| ownedCashProduces >= 2
					|| (effectiveRefineries >= 1 && money >= 4000)
					|| money >= 8000;
				int wantedBankConYards = (!campaignRestricted && !outPool.InBlackout && !remnantFocusEcoAndProd
						&& !earlyRefExpandReserve && !homeUnderHeavyThreat
						&& hasExpandEcoBase && ownedRealCombatUnits >= 6
						&& ownsIdleUndeployedMcv == 0 && ownsNomadTransitMcv == 0)
					? (storageBurnPressure
						? ((money >= 22000) ? 4 : ((money >= 12000) ? 3 : ((money >= 6000) ? 2 : 0)))
						: ((money >= 35000) ? 4 : ((money >= 18000) ? 3 : ((money >= 10000) ? 2 : 0))))
					: 0;

				const bool wantOreExpandMcv = uncolonizedOreNodes > 0
					&& !campaignRestricted && !outPool.InBlackout && !remnantFocusEcoAndProd
					&& !earlyRefExpandReserve && !homeUnderHeavyThreat
					&& hasExpandEcoBase && ownedRealCombatUnits >= 6
					&& ownsIdleUndeployedMcv == 0 && ownsNomadTransitMcv == 0
					&& ((homeOreLow && money >= 2500 && pHouse->ConYards.Count < 3)
						|| (money >= 4500 && pHouse->ConYards.Count < 2)
						|| (money >= 8500 && pHouse->ConYards.Count < std::min(4, 1 + uncolonizedOreNodes)));

				if (wantOreExpandMcv)
					wantedBankConYards = std::max(wantedBankConYards, std::min(4, pHouse->ConYards.Count + 1));

				if (needEnemyIslandBeachheadMcv && !campaignRestricted && !outPool.InBlackout
					&& !remnantFocusEcoAndProd && !earlyRefExpandReserve && !homeUnderHeavyThreat
					&& hasExpandEcoBase && ownedRealCombatUnits >= 10
					&& ownsIdleUndeployedMcv == 0 && ownsNomadTransitMcv == 0 && money >= 3000)
				{
					wantedBankConYards = std::max(wantedBankConYards, std::min(6, pHouse->ConYards.Count + 1));
				}
				int16_t q2BankMcvIdx = -1;

				if (wantedBankConYards > 0 && pHouse->ConYards.Count < wantedBankConYards
					&& !lockBusyQ2 && !needSoleMcv && !savingForSoleMcv && !savingForMcvFerry
					&& !harvStarveUnlockQ2 && inProg[2] < 0 && q2McvFerryIdx < 0 && q2WaveFerryIdx < 0)
				{
					int bestMcvCost = INT32_MAX;
					bool bestMcvNative = false;

					for (auto const& e : vehLegal)
					{
						if (!e.Type || e.Cost > money)
							continue;

						auto const* const pU = static_cast<const UnitTypeClass*>(e.Type);

						if (!pU->DeploysInto || !pU->DeploysInto->ConstructionYard)
							continue;

						if (q2BankMcvIdx < 0
							|| (e.OwnsNativeSide && !bestMcvNative)
							|| (e.OwnsNativeSide == bestMcvNative && e.Cost < bestMcvCost))
						{
							q2BankMcvIdx = e.EngineTypeIdx;
							bestMcvCost = e.Cost;
							bestMcvNative = e.OwnsNativeSide;
						}
					}
				}

				int16_t q2RemnantSensorIdx = -1;

				if (remnantNeedLandSweep && homeQuietForRemnant && ownedDedicatedLandSensors < wantedRemnantLandSensors
					&& !lockBusyQ2 && !needSoleMcv && !savingForSoleMcv && !savingForMcvFerry
					&& !harvStarveUnlockQ2 && inProg[2] < 0 && q2McvFerryIdx < 0 && q2WaveFerryIdx < 0 && q2BankMcvIdx < 0)
				{
					bool bestCross = false;
					int bestRad = 0;
					int bestSpeed = 0;
					int bestCost = INT32_MAX;

					for (auto const& e : vehLegal)
					{
						if (!e.Type || e.Cost > money)
							continue;

						auto const* const pU = static_cast<const UnitTypeClass*>(e.Type);

						if (pU->Naval && !CanVehicleCrossWaterSelfV2(pU))
							continue;

						const int effRad = std::max(getEffectiveCloakSensorRad(pU), pU->DetectDisguiseRange);

						if (!pU->DetectDisguise && effRad < 2)
							continue;

						const bool canCross = CanVehicleCrossWaterSelfV2(pU);

						if (q2RemnantSensorIdx < 0
							|| (canCross && !bestCross)
							|| (canCross == bestCross && effRad > bestRad)
							|| (canCross == bestCross && effRad == bestRad && pU->Speed > bestSpeed)
							|| (canCross == bestCross && effRad == bestRad && pU->Speed == bestSpeed && e.Cost < bestCost))
						{
							q2RemnantSensorIdx = e.EngineTypeIdx;
							bestCross = canCross;
							bestRad = effRad;
							bestSpeed = pU->Speed;
							bestCost = e.Cost;
						}
					}
				}

				if (lockBusyQ2)
				{
					q2.Open = false;
					q2.LayerALocked = true;
					q2.LayerAForcedTypeIdx = -1;
					outPool.LayerAMask |= (1u << 2);
				}
				else if (q2McvFerryIdx >= 0)
				{
					q2.Open = false;
					q2.LayerALocked = true;
					q2.LayerAForcedTypeIdx = q2McvFerryIdx;
					outPool.LayerAMask |= (1u << 2);
					mcvFerryForced = true;
				}
				else if (savingForMcvFerry)
				{
					q2.Open = false;
					q2.LayerALocked = true;
					q2.LayerAForcedTypeIdx = -1;
					outPool.LayerAMask |= (1u << 2);
				}
				else if (q2WaveFerryIdx >= 0)
				{
					q2.Open = false;
					q2.LayerALocked = true;
					q2.LayerAForcedTypeIdx = q2WaveFerryIdx;
					outPool.LayerAMask |= (1u << 2);
					waveFerryForced = true;
				}
				else if (q2BankMcvIdx >= 0)
				{
					q2.Open = false;
					q2.LayerALocked = true;
					q2.LayerAForcedTypeIdx = q2BankMcvIdx;
					outPool.LayerAMask |= (1u << 2);
				}
				else if (q2RemnantSensorIdx >= 0)
				{
					q2.Open = false;
					q2.LayerALocked = true;
					q2.LayerAForcedTypeIdx = q2RemnantSensorIdx;
					outPool.LayerAMask |= (1u << 2);
				}
				else
				{
					const int desiredMobileAAVehs = std::clamp(knownEnemyAirVal / 700, 3, 14);
					const bool activeCombatNeedAAVeh = severeAirDeficit
						&& !needSoleMcv && !savingForSoleMcv && !harvStarveUnlockQ2
						&& !(remnantNeedAntiSub && homeQuietForRemnant)
						&& ownedMobileAAVehs < desiredMobileAAVehs
						&& ownedMobileAAVehs * 100 < (ownedCombatVehs + 4) * 35;

					if (((remnantNeedAntiAir && homeQuietForRemnant) || activeCombatNeedAAVeh) && !vehLegal.empty())
					{
						bool hasBuildAAVeh = false;

						for (auto const& e : vehLegal)
						{
							if (CanUnitShootAirV2(e.Type)
								&& (!activeCombatNeedAAVeh || e.Cost <= std::max(money, 1500)))
							{
								hasBuildAAVeh = true;
								break;
							}
						}

						if (hasBuildAAVeh)
						{
							std::erase_if(vehLegal, [](const V2CandEntry& e)
							{
								return !e.IsInProgress && !CanUnitShootAirV2(e.Type);
							});
						}
					}

					// Combined-Arms Siege Artillery Floor: once a frontline vehicle core exists (>= 6
					// combat vehicles) and enemy defenses/fortified structures are present, maintain
					// 2..10 long-range siege artillery units (<= 25% of vehicle fleet, e.g. V3, JUGG,
					// ART2, BEAMARTILLERY, SREF, TELE, AHOWI, ROBOTBASILISK) when home isn't under heavy attack.
					const int desiredSiegeArty = (ownedCombatVehs >= 6
							&& (knownEnemyGroundDefVal >= 1200 || knownHostileLandProdOrDefBlds >= 5))
						? std::clamp(2 + knownEnemyGroundDefVal / 1800, 2, std::min(10, ownedCombatVehs / 4))
						: 0;
					const bool activeCombatNeedArty = desiredSiegeArty > 0
						&& !needSoleMcv && !savingForSoleMcv && !harvStarveUnlockQ2
						&& !(remnantNeedAntiSub && homeQuietForRemnant)
						&& !(remnantNeedAntiAir && homeQuietForRemnant)
						&& !activeCombatNeedAAVeh
						&& !homeUnderHeavyThreat
						&& ownedLongRangeArtyVehs < desiredSiegeArty;

					if (activeCombatNeedArty && !vehLegal.empty())
					{
						bool hasBuildArtyVeh = false;

						for (auto const& e : vehLegal)
						{
							if (e.Type && e.Type->WhatAmI() == AbstractType::UnitType
								&& IsLongRangeGroundArtilleryV2(static_cast<const UnitTypeClass*>(e.Type))
								&& e.Cost <= std::max(money, 1800))
							{
								hasBuildArtyVeh = true;
								break;
							}
						}

						if (hasBuildArtyVeh)
						{
							std::erase_if(vehLegal, [](const V2CandEntry& e)
							{
								return !e.IsInProgress
									&& (!e.Type || e.Type->WhatAmI() != AbstractType::UnitType
										|| !IsLongRangeGroundArtilleryV2(static_cast<const UnitTypeClass*>(e.Type)));
							});
						}
					}

					// Stealth Raider Pack Floor: once a frontline vehicle core exists (>= 6 combat vehicles),
					// maintain a pack of 3..8 ground Cloakable combat vehicles (e.g. TSSTNK, AVATAR5..8, <= 25%
					// of vehicle fleet, boosted +2 when enemy air is active and the stealth vehicle shoots AA)
					// so factions actively exploit stealth flanking, hidden AA screening, and hit-and-run raids.
					bool stealthPackFocused = false;
					const int desiredStealthPack = (ownedCombatVehs >= 6 && !activeCombatNeedArty)
						? std::clamp(3 + ownedCombatVehs / 10 + (enemyAirPresent ? 2 : 0),
							3, std::max(3, std::min(8, ownedCombatVehs / 4)))
						: 0;
					const bool activeNeedStealthPack = desiredStealthPack > 0
						&& !needSoleMcv && !savingForSoleMcv && !harvStarveUnlockQ2
						&& !(remnantNeedAntiSub && homeQuietForRemnant)
						&& !(remnantNeedAntiAir && homeQuietForRemnant)
						&& !activeCombatNeedAAVeh
						&& !homeUnderHeavyThreat
						&& ownedGroundStealthVehs < desiredStealthPack;

					if (activeNeedStealthPack && !vehLegal.empty())
					{
						bool hasBuildStealthVeh = false;

						for (auto const& e : vehLegal)
						{
							if (e.Type && e.Type->WhatAmI() == AbstractType::UnitType
								&& IsGroundStealthCombatVehV2(static_cast<const UnitTypeClass*>(e.Type))
								&& e.Cost <= std::max(money, 1800))
							{
								hasBuildStealthVeh = true;
								break;
							}
						}

						if (hasBuildStealthVeh)
						{
							stealthPackFocused = true;
							std::erase_if(vehLegal, [](const V2CandEntry& e)
							{
								return !e.IsInProgress
									&& (!e.Type || e.Type->WhatAmI() != AbstractType::UnitType
										|| !IsGroundStealthCombatVehV2(static_cast<const UnitTypeClass*>(e.Type)));
							});
						}
					}

					// Amphibious/Hover Raider Pack Floor (water/river/island maps): once a frontline vehicle
					// core exists (>= 6 combat vehicles) on any map with usable water/islands/enemy navy,
					// maintain 3..10 hover/amphibious combat vehicles (e.g. TSHVR, SHATTERER, <= 25% of fleet)
					// so factions actively exploit direct over-water flanking & long-range standoff harassment
					// even before bridges are destroyed.
					bool hoverPackFocused = false;
					const bool waterHoverMap = mapNeedsWaterTransport || anyShipyardUseful || knownHostileNavalUnits > 0;
					const int desiredHoverPack = (waterHoverMap && ownedCombatVehs >= 6
							&& !activeCombatNeedArty && !stealthPackFocused)
						? std::clamp(3 + ownedCombatVehs / 8, 3, std::max(3, std::min(10, ownedCombatVehs / 4)))
						: 0;
					const bool activeNeedHoverPack = desiredHoverPack > 0
						&& !needSoleMcv && !savingForSoleMcv && !harvStarveUnlockQ2
						&& !(remnantNeedAntiSub && homeQuietForRemnant)
						&& !(remnantNeedAntiAir && homeQuietForRemnant)
						&& !activeCombatNeedAAVeh
						&& !homeUnderHeavyThreat
						&& ownedHoverAmphibCombatVehs < desiredHoverPack;

					if (activeNeedHoverPack && !vehLegal.empty())
					{
						bool hasBuildHoverVeh = false;

						for (auto const& e : vehLegal)
						{
							if (e.Type && e.Type->WhatAmI() == AbstractType::UnitType
								&& IsHoverOrAmphibCombatVehV2(static_cast<const UnitTypeClass*>(e.Type))
								&& e.Cost <= std::max(money, 1800))
							{
								hasBuildHoverVeh = true;
								break;
							}
						}

						if (hasBuildHoverVeh)
						{
							hoverPackFocused = true;
							std::erase_if(vehLegal, [](const V2CandEntry& e)
							{
								return !e.IsInProgress
									&& (!e.Type || e.Type->WhatAmI() != AbstractType::UnitType
										|| !IsHoverOrAmphibCombatVehV2(static_cast<const UnitTypeClass*>(e.Type)));
							});
						}
					}

					// Q2 Fog-Fair Counter-Unit Cohort & Multi-Counter Rotation: uses NeuralAI.Counters.inl's
					// Warhead.Versus + Phobos Shield + UnderAttack evaluation to keep ALL valid counters for
					// the spotted enemy army while pruning clearly counter-ineffective vehicles, and rotates
					// across multiple strong counters by tightening the monotony brake (45% when >= 2 counters
					// are available, 52% otherwise).
					if (!needSoleMcv && !savingForSoleMcv && !harvStarveUnlockQ2
						&& !(remnantNeedAntiSub && homeQuietForRemnant)
						&& !(remnantNeedAntiAir && homeQuietForRemnant)
						&& !activeCombatNeedAAVeh
						&& !activeCombatNeedArty
						&& !stealthPackFocused
						&& !hoverPackFocused
						&& vehLegal.size() > 1u)
					{
						auto isMonotonyCombatVeh = [](const UnitTypeClass* pUT) noexcept -> bool
						{
							if (!pUT || pUT->Naval || pUT->Harvester || pUT->ResourceGatherer || pUT->Weeder
								|| pUT->Enslaves != nullptr || IsBaseDeployerUnitV2(pUT)
								|| (pUT->DeploysInto && pUT->DeploysInto->ConstructionYard)
								|| IsTransportUnitV2(pUT) || IsUnitCarryallV2(pUT)
								|| IsRepairOrUnarmedSupportUnitV2(pUT))
							{
								return false;
							}

							return IsArmedNavalUnitV2(pUT);
						};

						bool vehCounterUnderAttack = false;
						int bestVehCounter = INT32_MIN;

						for (auto const& e : vehLegal)
						{
							if (!e.Type || e.Type->WhatAmI() != AbstractType::UnitType)
								continue;

							auto const pUT = static_cast<const UnitTypeClass*>(e.Type);

							if (!isMonotonyCombatVeh(pUT) || e.Cost > std::max(money, 1800))
								continue;

							const int cb = NeuralAIv1Muscles::GetCounterBonusForV2(pHouse, pUT, vehCounterUnderAttack);

							if (cb > bestVehCounter)
								bestVehCounter = cb;
						}

						const int vehTrigger = vehCounterUnderAttack ? 140 : 220;

						if (bestVehCounter >= vehTrigger)
						{
							const int cohortFloor = std::max(40, bestVehCounter - (vehCounterUnderAttack ? 240 : 300));
							int strongVehCount = 0;

							for (auto const& e : vehLegal)
							{
								if (!e.Type || e.Type->WhatAmI() != AbstractType::UnitType)
									continue;

								auto const pUT = static_cast<const UnitTypeClass*>(e.Type);

								if (!isMonotonyCombatVeh(pUT) || e.Cost > std::max(money, 1800))
									continue;

								bool ua = false;

								if (NeuralAIv1Muscles::GetCounterBonusForV2(pHouse, pUT, ua) >= cohortFloor)
									++strongVehCount;
							}

							if (strongVehCount >= 1)
							{
								std::erase_if(vehLegal, [&](const V2CandEntry& e)
								{
									if (e.IsInProgress || !e.Type || e.Type->WhatAmI() != AbstractType::UnitType)
										return false;

									auto const pUT = static_cast<const UnitTypeClass*>(e.Type);

									if (!isMonotonyCombatVeh(pUT))
										return false;

									bool ua = false;
									const int cb = NeuralAIv1Muscles::GetCounterBonusForV2(pHouse, pUT, ua);
									return vehCounterUnderAttack ? (cb < cohortFloor) : (cb < -20);
								});
							}
						}

						if (ownedCombatVehs >= 8 && vehLegal.size() > 1u)
						{
							int altCombatCands = 0;
							int altAACands = 0;
							int altStrongCounterCands = 0;

							for (auto const& e : vehLegal)
							{
								if (!e.Type || e.Type->WhatAmI() != AbstractType::UnitType)
									continue;

								auto const pUT = const_cast<UnitTypeClass*>(static_cast<const UnitTypeClass*>(e.Type));

								if (!isMonotonyCombatVeh(pUT))
									continue;

								const int ownedThis = pHouse->CountOwnedAndPresent(pUT);

								if (ownedThis * 100 < ownedCombatVehs * 45 && e.Cost <= std::max(money, 1800))
								{
									++altCombatCands;

									if (CanUnitShootAirV2(pUT))
										++altAACands;

									bool ua = false;

									if (NeuralAIv1Muscles::GetCounterBonusForV2(pHouse, pUT, ua) >= 0)
										++altStrongCounterCands;
								}
							}

							const int monotonyPct = (altStrongCounterCands >= 2) ? 45 : 52;
							bool hasDominantType = false;

							for (auto const& e : vehLegal)
							{
								if (!e.Type || e.Type->WhatAmI() != AbstractType::UnitType)
									continue;

								auto const pUT = const_cast<UnitTypeClass*>(static_cast<const UnitTypeClass*>(e.Type));

								if (!isMonotonyCombatVeh(pUT))
									continue;

								const int ownedThis = pHouse->CountOwnedAndPresent(pUT);

								if (ownedThis >= 5 && ownedThis * 100 >= ownedCombatVehs * monotonyPct)
								{
									hasDominantType = true;
									break;
								}
							}

							if (hasDominantType && altCombatCands >= 1)
							{
								std::erase_if(vehLegal, [&](const V2CandEntry& e)
								{
									if (e.IsInProgress || !e.Type || e.Type->WhatAmI() != AbstractType::UnitType)
										return false;

									auto const pUT = const_cast<UnitTypeClass*>(static_cast<const UnitTypeClass*>(e.Type));

									if (!isMonotonyCombatVeh(pUT))
										return false;

									if (severeAirDeficit && CanUnitShootAirV2(pUT) && altAACands == 0)
										return false;

									const int ownedThis = pHouse->CountOwnedAndPresent(pUT);
									return ownedThis >= 5 && ownedThis * 100 >= ownedCombatVehs * monotonyPct;
								});
							}
						}
					}

					if (!vehLegal.empty())
					{
						int minVehCost = INT32_MAX;
						bool hasAAVehCand = false;

						for (auto const& e : vehLegal)
						{
							if (e.Cost < minVehCost)
								minVehCost = e.Cost;

							if (CanUnitShootAirV2(e.Type))
								hasAAVehCand = true;
						}

						const bool soleMcvNow = needSoleMcv && !savingForSoleMcv && minVehCost <= money;
						const bool harvRecNoWait = !hasActiveIncome && effectiveRefineries > 0 && ownedHarvesters == 0
							&& hasHarvInVehLegal && minHarvCost < INT32_MAX && money >= minHarvCost;
						const bool airEmergencyVehNoWait = severeAirDeficit && hasAAVehCand
							&& hasCashOrIncome && !outPool.InBlackout && !savingForSoleMcv && minVehCost <= money;
						const bool floatingCashNoWait = hasCashOrIncome && !outPool.InBlackout && !savingForSoleMcv
							&& !earlyRefExpandReserve
							&& money >= 1000 && minVehCost <= money;
						const bool noWait = soleMcvNow || harvRecNoWait || airEmergencyVehNoWait || floatingCashNoWait;

						if (q2.LayerALocked || noWait)
							outPool.LayerAMask |= (1u << 2);

						q2.Open = true;
						outPool.OpenMask |= (1u << 2);
						FinalizeQueueCandidates(q2, vehLegal, QUEUE_MAX_CANDS[2], poolCursor, !noWait, pHouse, &ferryCtx);
					}
					else
					{
						q2.Open = false;
						q2.LayerALocked = true;
						q2.LayerAForcedTypeIdx = -1;
						outPool.LayerAMask |= (1u << 2);
					}
				}
			}

			if (pHouse->NumShipyards > 0)
			{
				auto& q3 = outPool.Queues[3];
				q3.InProgressTypeIdx = inProg[3];
				const int16_t q3McvFerryIdx = (needMcvFerry && !mcvFerryForced && !lockQ3SoleMcv && !lockBusyQ3)
					? PickMcvFerryCandidateV2(shipLegal, waitingFerryMcvSize)
					: static_cast<int16_t>(-1);

				if (lockQ3SoleMcv)
				{
					q3.Open = false;
					q3.LayerALocked = true;
					q3.LayerAForcedTypeIdx = -1;
					outPool.LayerAMask |= (1u << 3);
				}
				else if (q3McvFerryIdx >= 0)
				{
					q3.Open = false;
					q3.LayerALocked = true;
					q3.LayerAForcedTypeIdx = q3McvFerryIdx;
					outPool.LayerAMask |= (1u << 3);
					mcvFerryForced = true;
				}
				else if (lockBusyQ3)
				{
					q3.Open = false;
					q3.LayerALocked = true;
					q3.LayerAForcedTypeIdx = -1;
					outPool.LayerAMask |= (1u << 3);
				}
				else if (q3WaveFerryIdx >= 0 && !waveFerryForced)
				{
					q3.Open = false;
					q3.LayerALocked = true;
					q3.LayerAForcedTypeIdx = q3WaveFerryIdx;
					outPool.LayerAMask |= (1u << 3);
					waveFerryForced = true;
				}
				else if (!shipLegal.empty())
				{
					// When enemy subs/ships blockade our coast and outnumber our fleet > 2:1, OR when contesting
					// naval waters with < 4 combat warships and no urgent crossing ferry need, keep unarmed
					// surface ferries capped so Q3 builds warships before extra transports (never suppressing
					// needed wave ferries unless deferring naked surface ferries for blockade escort warships).
					const bool urgentCrossingForShipCap = !crossingNeedTypes.empty()
						|| (waitingWaterTotalSize > 0 && idleWaterAirTransTotal == 0);
					const bool suppressExtraUnarmedFerries = hasArmedNavalCombatInQ3
						&& (deferSurfaceFerryForEscorts
							|| (!needWaveFerryForce
								&& (((ownNavalPower * 2 < knownEnemyNavalVal || seaBlockadedOrContested)
										&& ownedWaterSurfaceTrans >= 1)
									|| (!urgentCrossingForShipCap && !mapNeedsWaterTransport && ownedNavalCombatShips < 4)
									|| (!urgentCrossingForShipCap && ownedNavalCombatShips < 4 && ownedWaterSurfaceTrans >= 1))));

					if (suppressExtraUnarmedFerries)
					{
						std::erase_if(shipLegal, [](const V2CandEntry& e)
						{
							if (e.IsInProgress)
								return false;

							auto const* const pShipType = static_cast<const UnitTypeClass*>(e.Type);
							return pShipType && IsTransportUnitV2(pShipType)
								&& !IsArmedNavalUnitV2(pShipType)
								&& !IsSubterraneanTransportUnitV2(pShipType);
						});
					}

					// Active-match underwater counter-fleet filter: when enemy navy is predominantly underwater
					// and our underwater-capable ship count trails theirs, erase surface-only combat warships
					// (preserving AA escorts under enemy air, transports, deployers, and in-progress vessels).
					// Under a cloaked-sub blockade (crossingSurfaceDanger >= 200), prioritize underwater-capable
					// or sensor-equipped warships until at least 4 anti-sub warships exist.
					const bool enemyNavyMostlyUnderwater = knownHostileUnderwaterUnits >= 2
						&& knownHostileUnderwaterUnits * 2 >= std::max(1, knownHostileNavalUnits);

					if (enemyNavyMostlyUnderwater && ownedUnderwaterCapableShips < knownHostileUnderwaterUnits
						&& !shipLegal.empty())
					{
						bool hasAntiSubWarshipInQ3 = false;

						for (auto const& e : shipLegal)
						{
							auto const* const pShipType = static_cast<const UnitTypeClass*>(e.Type);

							if (pShipType && !IsTransportUnitV2(pShipType) && !pShipType->DeploysInto
								&& CanUnitHitUnderwaterV2(pShipType))
							{
								hasAntiSubWarshipInQ3 = true;
								break;
							}
						}

						if (hasAntiSubWarshipInQ3)
						{
							std::erase_if(shipLegal, [enemyAirPresent, ownedNavalAABoats](const V2CandEntry& e)
							{
								if (e.IsInProgress)
									return false;

								auto const* const pShipType = static_cast<const UnitTypeClass*>(e.Type);
								return pShipType && !IsTransportUnitV2(pShipType) && !pShipType->DeploysInto
									&& !CanUnitHitUnderwaterV2(pShipType)
									&& !(enemyAirPresent && CanUnitShootAirV2(pShipType) && ownedNavalAABoats < 3);
							});
						}
					}
					else if (crossingSurfaceDanger >= 200 && ownedUnderwaterCapableShips < 4 && !shipLegal.empty())
					{
						bool hasAntiSubOrSensorWarshipInQ3 = false;

						for (auto const& e : shipLegal)
						{
							auto const* const pShipType = static_cast<const UnitTypeClass*>(e.Type);

							if (pShipType && !IsTransportUnitV2(pShipType) && !pShipType->DeploysInto
								&& (CanUnitHitUnderwaterV2(pShipType) || pShipType->Sensors || pShipType->SensorsSight > 0))
							{
								hasAntiSubOrSensorWarshipInQ3 = true;
								break;
							}
						}

						if (hasAntiSubOrSensorWarshipInQ3)
						{
							std::erase_if(shipLegal, [enemyAirPresent, ownedNavalAABoats](const V2CandEntry& e)
							{
								if (e.IsInProgress)
									return false;

								auto const* const pShipType = static_cast<const UnitTypeClass*>(e.Type);
								return pShipType && !IsTransportUnitV2(pShipType) && !pShipType->DeploysInto
									&& !CanUnitHitUnderwaterV2(pShipType)
									&& !pShipType->Sensors && pShipType->SensorsSight <= 0
									&& !(enemyAirPresent && CanUnitShootAirV2(pShipType) && ownedNavalAABoats < 3);
							});
						}
					}

					// Under anti-sub remnant cleanup with a yard reaching enemy waters, focus naval
					// builds onto underwater-capable or sensor-equipped warships when available.
					if (remnantNeedAntiSub && homeQuietForRemnant && anyShipyardReachesEnemyNavy && !shipLegal.empty())
					{
						bool hasAntiSubOrSensorShip = false;

						for (auto const& e : shipLegal)
						{
							auto const* const pShipType = static_cast<const UnitTypeClass*>(e.Type);

							if (pShipType && !IsTransportUnitV2(pShipType) && !pShipType->DeploysInto
								&& (CanUnitHitUnderwaterV2(pShipType) || pShipType->Sensors || pShipType->SensorsSight > 0))
							{
								hasAntiSubOrSensorShip = true;
								break;
							}
						}

						if (hasAntiSubOrSensorShip)
						{
							std::erase_if(shipLegal, [](const V2CandEntry& e)
							{
								if (e.IsInProgress)
									return false;

								auto const* const pShipType = static_cast<const UnitTypeClass*>(e.Type);
								return pShipType && !IsTransportUnitV2(pShipType) && !pShipType->DeploysInto
									&& !CanUnitHitUnderwaterV2(pShipType)
									&& !pShipType->Sensors && pShipType->SensorsSight <= 0;
							});
						}
					}

					const int desiredNavalAABoats = std::clamp(knownEnemyAirVal / 900, 2, 8);

					// Surface counter-fleet filter: when an enemy fleet outnumbers ours > 2:1, prioritize
					// direct anti-ship hunter warships in Q3 over slow shore-bombardment spawners until sea control recovers.
					if (enemyNavalOutnumbers && !enemyNavyMostlyUnderwater
						&& !(remnantNeedAntiSub && homeQuietForRemnant)
						&& !shipLegal.empty())
					{
						bool hasDirectAntiShipInQ3 = false;

						for (auto const& e : shipLegal)
						{
							auto const* const pShipType = static_cast<const UnitTypeClass*>(e.Type);

							if (pShipType && IsDirectAntiShipWarshipV2(pShipType))
							{
								hasDirectAntiShipInQ3 = true;
								break;
							}
						}

						if (hasDirectAntiShipInQ3)
						{
							std::erase_if(shipLegal, [enemyAirPresent, ownedNavalAABoats, desiredNavalAABoats](const V2CandEntry& e)
							{
								if (e.IsInProgress)
									return false;

								auto const* const pShipType = static_cast<const UnitTypeClass*>(e.Type);
								return pShipType && !IsTransportUnitV2(pShipType) && !pShipType->DeploysInto
									&& !IsDirectAntiShipWarshipV2(pShipType)
									&& !(enemyAirPresent && CanUnitShootAirV2(pShipType) && ownedNavalAABoats < desiredNavalAABoats);
							});
						}
					}

					if (severeAirDeficit && !(remnantNeedAntiSub && homeQuietForRemnant)
						&& !(seaBlockadedOrContested && ownedAntiShipNavalUnits < 4 && ownedNavalAABoats >= 2)
						&& ownedNavalAABoats < desiredNavalAABoats
						&& !shipLegal.empty())
					{
						bool hasBuildAAShip = false;

						for (auto const& e : shipLegal)
						{
							auto const* const pShipType = static_cast<const UnitTypeClass*>(e.Type);

							if (pShipType && !IsTransportUnitV2(pShipType) && !pShipType->DeploysInto
								&& CanUnitShootAirV2(pShipType) && e.Cost <= std::max(money, 2000))
							{
								hasBuildAAShip = true;
								break;
							}
						}

						if (hasBuildAAShip)
						{
							std::erase_if(shipLegal, [](const V2CandEntry& e)
							{
								if (e.IsInProgress)
									return false;

								auto const* const pShipType = static_cast<const UnitTypeClass*>(e.Type);
								return pShipType && !IsTransportUnitV2(pShipType) && !pShipType->DeploysInto
									&& !CanUnitShootAirV2(pShipType);
							});
						}
					}

					int minShipCost = INT32_MAX;
					int maxShipCost = 0;
					bool hasShipTransportCand = false;
					int minShipTransportCost = INT32_MAX;
					int minArmedWarshipCost = INT32_MAX;
					bool hasPureAntiShipWarship = false;
					bool hasNonPureAntiShipWarship = false;

					for (auto const& e : shipLegal)
					{
						if (e.Cost < minShipCost)
							minShipCost = e.Cost;

						if (e.Cost > maxShipCost)
							maxShipCost = e.Cost;

						auto const* const pShipType = static_cast<const UnitTypeClass*>(e.Type);

						if (pShipType && IsTransportUnitV2(pShipType))
						{
							hasShipTransportCand = true;

							if (e.Cost < minShipTransportCost)
								minShipTransportCost = e.Cost;
						}
						else if (pShipType && !pShipType->DeploysInto && IsArmedNavalUnitV2(pShipType))
						{
							if (e.Cost < minArmedWarshipCost)
								minArmedWarshipCost = e.Cost;

							if (GetLandBombardRangeCellsV2(pShipType) == 0 && !CanUnitShootAirV2(pShipType))
								hasPureAntiShipWarship = true;
							else
								hasNonPureAntiShipWarship = true;
						}
					}

					// Suppress idle WAIT immediately when urgent wave ferries or counter-blockade warships are needed and affordable,
					// and keep naval shipyards actively producing warships whenever our combat fleet is still below 8 vessels.
					const bool urgentShipFerryDemand = hasShipTransportCand
						&& ((mapNeedsWaterTransport && ownedWaterSurfaceTrans == 0 && ownedAirTransports == 0)
							|| (waitingWaterTotalSize > 0 && idleWaterAirTransTotal == 0)
							|| !crossingNeedTypes.empty());
					const bool urgentFerryNoWait = urgentShipFerryDemand && hasCashOrIncome
						&& !outPool.InBlackout && !savingForSoleMcv && money >= minShipTransportCost;
					const bool counterFleetNoWait = seaBlockadedOrContested
						&& minArmedWarshipCost < INT32_MAX
						&& hasCashOrIncome && !outPool.InBlackout && !savingForSoleMcv
						&& money >= minArmedWarshipCost;
					const int q3NoWaitFloor = (ownedNavalCombatShips < 14 && minArmedWarshipCost < INT32_MAX)
						? std::max(1000, minArmedWarshipCost)
						: std::max(2400, maxShipCost + 400);
					const bool q3NeedsActiveBuild = anyShipyardUseful
						&& (anyShipyardReachesEnemyNavy || anyShipyardReachesEnemyShore
							|| enemyNavalIntelPresent || seaBlockadedOrContested);
					const bool onlyPureAntiShipCapped = hasPureAntiShipWarship && !hasNonPureAntiShipWarship
						&& ownedPureAntiShipCount >= 4 && ownedPureAntiShipVal >= pureAntiShipBudget;
					const bool navalAlreadyDominant = ownedNavalCombatShips >= 24
						&& ownNavalPower >= knownEnemyNavalVal * 2;
					const bool floatingCashNoWait = q3NeedsActiveBuild && !onlyPureAntiShipCapped
						&& !navalAlreadyDominant
						&& hasCashOrIncome && !outPool.InBlackout
						&& !savingForSoleMcv && money >= q3NoWaitFloor && minShipCost <= money;
					const bool noWait = urgentFerryNoWait || counterFleetNoWait || floatingCashNoWait;

					if (noWait)
						outPool.LayerAMask |= (1u << 3);

					q3.Open = true;
					outPool.OpenMask |= (1u << 3);
					FinalizeQueueCandidates(q3, shipLegal, QUEUE_MAX_CANDS[3], poolCursor, !noWait, pHouse, &ferryCtx);
				}
				else
				{
					q3.Open = false;
					q3.LayerALocked = true;
					q3.LayerAForcedTypeIdx = -1;
					outPool.LayerAMask |= (1u << 3);
				}
			}
		}

		// Q4: Aircraft
		if (pHouse->NumAirpads > 0)
		{
			auto& q4 = outPool.Queues[4];
			q4.InProgressTypeIdx = inProg[4];

			if (savingForSoleMcv || (savingForMcvFerry && pHouse->NumShipyards > 0))
			{
				q4.Open = false;
				q4.LayerALocked = true;
				q4.LayerAForcedTypeIdx = -1;
				outPool.LayerAMask |= (1u << 4);
			}
			else if (inProg[4] >= 0)
			{
				q4.Open = false;
				q4.LayerALocked = true;
				q4.LayerAForcedTypeIdx = -1;
				outPool.LayerAMask |= (1u << 4);
			}
			else
			{
				std::vector<V2CandEntry> legal;
				bool hasCombatAirInQ4 = false;
				bool hasAirTransportCand = false;

				for (auto const pAir : AircraftTypeClass::Array)
				{
					if (!pAir || !NeuralAIv1Muscles::CanBuildUnderHumanRules(pHouse, pAir))
						continue;

					if (NeuralAI::PracticeRefusesFactoryType(pHouse, pAir))
						continue;

					const bool isInProg = pAir->ArrayIndex == inProg[4];

					if (!isInProg && NeuralAIv1Muscles::IsProductionBanned(pHouse, 4, pAir->ArrayIndex))
						continue;

					if (enforceUnitTierCap && !isInProg && !NeuralAIv1Muscles::IsUnitTierAllowedForV2(pHouse, pAir))
						continue;

					// Airport Dock Overflow Hard Shield: never queue dock-bound aircraft when docks are full
					if (!isInProg && (pAir->AirportBound || pAir->Dock.Count > 0)
						&& ownedDockingAircraft >= pHouse->AirportDocks)
					{
						continue;
					}

					const bool isCarryallAir = IsCarryallAircraftV2(pAir);
					const bool isAirTrans = IsAirTransportV2(pAir);

					// Demand-driven Carryall and wave air-transport scaling
					if (!isInProg)
					{
						if (isCarryallAir)
						{
							if (!allowAnotherCarryall)
								continue;
						}
						else if (isAirTrans)
						{
							if (!AllowWaveTransportCandidateV2(pHouse, pAir, ferryCtx))
								continue;
						}
					}

					const int cost = std::max(0, pAir->GetActualCost(pHouse));

					if (blackoutPowerReserve > 0 && !isInProg
						&& static_cast<int64_t>(money) < static_cast<int64_t>(blackoutPowerReserve) + cost)
					{
						continue;
					}

					if (!hasActiveIncome && !isInProg && !pAir->Carryall)
					{
						if (cost > money)
							continue;

						if (ecoReserveCost > 0
							&& static_cast<int64_t>(money) < static_cast<int64_t>(ecoReserveCost) + cost)
						{
							continue;
						}
					}

					if (!isInProg
						&& (!HasStartableFactoryForCandidateV2(pHouse, pAir, AbstractType::AircraftType, false, ownedDockingAircraft)
							|| !CanStartCandidateWithCreditsV2(money, cost, false)))
					{
						continue;
					}

					if (isAirTrans)
						hasAirTransportCand = true;
					else if (!isCarryallAir)
						hasCombatAirInQ4 = true;

					V2CandEntry entry {};
					entry.EngineTypeIdx = static_cast<int16_t>(pAir->ArrayIndex);
					entry.Type = pAir;
					entry.IsInProgress = isInProg;
					entry.OwnsNativeSide = ownHouseBit == 0u || pAir->InOwners(ownHouseBit);
					entry.Cost = cost;
					legal.push_back(entry);
				}

				const int16_t q4WaveFerryIdx = (!waveFerryForced && needWaveFerryForce
						&& !savingForMcvFerry && !legal.empty())
					? PickWaveFerryCandidateV2(legal, reqSizeLimit, money, false, hasActiveIncome)
					: static_cast<int16_t>(-1);

				if (q4WaveFerryIdx >= 0)
				{
					q4.Open = false;
					q4.LayerALocked = true;
					q4.LayerAForcedTypeIdx = q4WaveFerryIdx;
					outPool.LayerAMask |= (1u << 4);
					waveFerryForced = true;
				}
				else if (!legal.empty())
				{
					bool hasSurfaceAttackAirInQ4 = false;
					int minSurfaceAttackAirCost = INT32_MAX;

					for (auto const& e : legal)
					{
						auto const* const pAirType = static_cast<const AircraftTypeClass*>(e.Type);

						if (pAirType && CanAircraftAttackSurfaceV2(pAirType))
						{
							hasSurfaceAttackAirInQ4 = true;

							if (e.Cost < minSurfaceAttackAirCost)
								minSurfaceAttackAirCost = e.Cost;
						}
					}

					if (noUsefulShipyardVsSiegeFleet && hasSurfaceAttackAirInQ4 && ownedDockingAircraft < 12)
					{
						std::erase_if(legal, [](const V2CandEntry& e)
						{
							if (e.IsInProgress)
								return false;

							auto const* const pAirType = static_cast<const AircraftTypeClass*>(e.Type);
							return pAirType && !CanAircraftAttackSurfaceV2(pAirType);
						});
					}

					int minAirCost = INT32_MAX;

					for (auto const& e : legal)
					{
						if (e.Cost < minAirCost)
							minAirCost = e.Cost;
					}

					// Keep WAIT available when combat aircraft docks are full unless active carryall or urgent air-ferry demand exists
					const bool urgentAirFerryDemand = hasAirTransportCand
						&& ((mapNeedsWaterTransport && ownedWaterSurfaceTrans == 0 && ownedAirTransports == 0)
							|| (waitingWaterTotalSize > 0 && idleWaterAirTransTotal == 0));
					const bool q4HasActiveDemand = hasCombatAirInQ4 || pendingCarryallDemand > 0 || urgentAirFerryDemand;
					const bool q4HasFreeDocks = ownedDockingAircraft < pHouse->AirportDocks;
					const bool idleAirSurplus = !urgentAirFerryDemand && pendingCarryallDemand == 0
						&& idleDockedAircraft >= 8;
					const int q4NoWaitFloor = (q4HasFreeDocks && hasCombatAirInQ4)
						? std::max(900, minAirCost)
						: 1600;
					const bool counterSiegeAirNoWait = enemySurfaceSiegeThreat && enemyNavalOutnumbers
						&& hasSurfaceAttackAirInQ4 && q4HasFreeDocks
						&& hasCashOrIncome && !outPool.InBlackout && !savingForSoleMcv
						&& idleDockedAircraft < 12 && minSurfaceAttackAirCost <= money;
					const bool floatingCashNoWait = counterSiegeAirNoWait
						|| (hasCashOrIncome && !outPool.InBlackout && !savingForSoleMcv
							&& q4HasActiveDemand && !idleAirSurplus && money >= q4NoWaitFloor && minAirCost <= money);

					if (floatingCashNoWait)
						outPool.LayerAMask |= (1u << 4);

					q4.Open = true;
					outPool.OpenMask |= (1u << 4);
					FinalizeQueueCandidates(q4, legal, QUEUE_MAX_CANDS[4], poolCursor, !floatingCashNoWait, pHouse, &ferryCtx);
				}
				else
				{
					q4.Open = false;
					q4.LayerALocked = true;
					q4.LayerAForcedTypeIdx = -1;
					outPool.LayerAMask |= (1u << 4);
				}
			}
		}

		outPool.TotalTickCands = poolCursor;
	}

	namespace
	{
		// Clears stale single-queue factory ownership held by Ares/Phobos (e.g. a full 1-dock helipad
		// or destroyed/switched factory) right before publishing a new pick on an idle queue.
		void ReleaseStaleFactoryQueueLockV2(HouseClass* pHouse, const TechnoTypeClass* pWantedType) noexcept
		{
			if (!pHouse || !pWantedType || RulesExt::Global()->AllowParallelAIQueues)
				return;

			auto* const pRelease = GameCreate<FactoryClass>();

			if (!pRelease)
				return;

			if (pRelease->DemandProduction(pWantedType, pHouse, false))
				pRelease->AbandonProduction();

			GameDelete(pRelease);
		}

		struct V2HarvStallTrack
		{
			CellStruct LastCell { CellStruct::Empty };
			int32_t StillSinceFrame { -1 };
		};

		// Deterministic idle/stalled harvester wakeup covering all standard harvesters (including
		// cloaked/low-storage harvesters that may stall in Guard or at 0 ore near crowded/distant fields).
		void WakeIdleOrStalledHarvestersV2(HouseClass* pHouse) noexcept
		{
			if (!pHouse || pHouse->Defeated)
				return;

			const int32_t hSlot = pHouse->ArrayIndex;

			if (hSlot < 0 || hSlot >= static_cast<int32_t>(MAX_HOUSES))
				return;

			static int32_t s_HarvWakeMatchSerial = -1;
			static std::array<int32_t, MAX_HOUSES> s_LastHarvWakeFrame {};
			static std::unordered_map<DWORD, V2HarvStallTrack> s_HarvStallTracks;
			const int32_t matchSerial = GetSpatialGraph(pHouse).MatchSerial;
			const int32_t now = Unsorted::CurrentFrame;

			if (s_HarvWakeMatchSerial != matchSerial)
			{
				s_HarvWakeMatchSerial = matchSerial;
				s_LastHarvWakeFrame.fill(-10000);
				s_HarvStallTracks.clear();
			}

			auto& lastFrame = s_LastHarvWakeFrame[static_cast<size_t>(hSlot)];

			if (now >= lastFrame && (now - lastFrame) < 60)
				return;

			lastFrame = now;

			if (s_HarvStallTracks.size() > 256u)
			{
				std::erase_if(s_HarvStallTracks, [now](const auto& entry)
				{
					return now < entry.second.StillSinceFrame || (now - entry.second.StillSinceFrame) > 1800;
				});
			}

			for (auto const pUnit : UnitClass::Array)
			{
				if (!pUnit || pUnit->Owner != pHouse || !pUnit->IsAlive || pUnit->InLimbo || !pUnit->Type)
					continue;

				auto const pUT = pUnit->Type;

				if (!(pUT->Harvester || pUT->Weeder || pUT->ResourceGatherer)
					|| pUT->DeploysInto != nullptr
					|| pUT->Teleporter
					|| pUT->Enslaves != nullptr)
				{
					continue;
				}

				if (pUnit->IsUnderEMP() || pUnit->Deactivated || pUnit->Transporter != nullptr
					|| pUnit->IsInAir() || NeuralAIv1Muscles::IsFootInTransportOp(pHouse, pUnit->UniqueID))
				{
					s_HarvStallTracks.erase(pUnit->UniqueID);
					continue;
				}

				const Mission m = pUnit->CurrentMission;
				const bool isIdleMission = (m == Mission::Guard || m == Mission::Area_Guard
					|| m == Mission::Sleep || m == Mission::None);

				if (isIdleMission && !pUnit->HasAnyLink() && pUnit->Destination == nullptr)
				{
					pUnit->QueueMission(Mission::Harvest, false);
					continue;
				}

				const bool emptyLoad = pUnit->Tiberium.GetTotalAmount() <= 0.0f;
				const bool movingNow = pUnit->Locomotor && pUnit->Locomotor->Is_Moving();

				if (!emptyLoad || movingNow || (m != Mission::Harvest && !isIdleMission))
				{
					s_HarvStallTracks.erase(pUnit->UniqueID);
					continue;
				}

				const CellStruct here = pUnit->GetMapCoords();
				auto& track = s_HarvStallTracks[pUnit->UniqueID];
				const int movedDist = (track.LastCell == CellStruct::Empty)
					? 999
					: (std::abs(static_cast<int>(here.X) - static_cast<int>(track.LastCell.X))
						+ std::abs(static_cast<int>(here.Y) - static_cast<int>(track.LastCell.Y)));

				if (track.StillSinceFrame < 0 || now < track.StillSinceFrame || movedDist > 1)
				{
					track.LastCell = here;
					track.StillSinceFrame = now;
					continue;
				}

				if ((now - track.StillSinceFrame) < 240)
					continue;

				// Stationary at 0 ore for >= 240 frames: break any stale refinery dock link and route to nearest reachable ore.
				if (pUnit->HasAnyLink())
				{
					if (auto* const pPartner = pUnit->GetNthLink(0))
						pUnit->SendCommand(RadioCommand::NotifyUnlink, pPartner);
				}

				const MovementZone mz = pUT->MovementZone;
				const int unitZone = MapClass::Instance.GetMovementZoneType(here, mz, pUnit->OnBridge);
				CellClass* pBestOre = nullptr;
				int bestDist = INT32_MAX;

				for (int dy = -96; dy <= 96; dy += 2)
				{
					for (int dx = -96; dx <= 96; dx += 2)
					{
						const int d = std::abs(dx) + std::abs(dy);

						if (d < 4 || d >= bestDist)
							continue;

						const CellStruct tc {
							static_cast<short>(here.X + dx),
							static_cast<short>(here.Y + dy)
						};

						if (!MapClass::Instance.IsWithinUsableArea(tc, true))
							continue;

						auto* const pCell = MapClass::Instance.TryGetCellAt(tc);

						if (!pCell || pCell->GetContainedTiberiumValue() <= 0)
							continue;

						if (unitZone > 1 && MapClass::Instance.GetMovementZoneType(tc, mz, false) != unitZone)
							continue;

						bestDist = d;
						pBestOre = pCell;
					}
				}

				if (pBestOre)
				{
					pUnit->SetDestination(pBestOre, true);
					pUnit->QueueMission(Mission::Move, true);
				}
				else if (!pUnit->HasAnyLink())
				{
					pUnit->QueueMission(Mission::Harvest, false);
				}

				track.LastCell = here;
				track.StillSinceFrame = now;
			}
		}
	}

	void PublishV2ProductionPicks(HouseClass* pHouse, const V2ProductionDecision& decision) noexcept
	{
		if (!pHouse)
			return;

		auto* const pExt = HouseExt::Fetch(pHouse);

		if (!pExt)
			return;

		// Non-destructive Wait/Save: ChosenTypeIdx == -1 leaves any in-progress FactoryClass::Object intact
		// while pausing new starts until credits or strategy favor another pick.
		const int bldIdx = (decision.ChosenTypeIdx[0] >= 0 && decision.ChosenTypeIdx[0] < BuildingTypeClass::Array.Count)
			? static_cast<int>(decision.ChosenTypeIdx[0])
			: -1;
		const int infIdx = (decision.ChosenTypeIdx[1] >= 0 && decision.ChosenTypeIdx[1] < InfantryTypeClass::Array.Count)
			? static_cast<int>(decision.ChosenTypeIdx[1])
			: -1;
		const int unitIdx = (decision.ChosenTypeIdx[2] >= 0 && decision.ChosenTypeIdx[2] < UnitTypeClass::Array.Count)
			? static_cast<int>(decision.ChosenTypeIdx[2])
			: -1;
		const int navalIdx = (decision.ChosenTypeIdx[3] >= 0 && decision.ChosenTypeIdx[3] < UnitTypeClass::Array.Count)
			? static_cast<int>(decision.ChosenTypeIdx[3])
			: -1;
		const int airIdx = (decision.ChosenTypeIdx[4] >= 0 && decision.ChosenTypeIdx[4] < AircraftTypeClass::Array.Count)
			? static_cast<int>(decision.ChosenTypeIdx[4])
			: -1;

		// Evaluate live crisis state (low-power, ZeroIncome refinery/harvester starvation, sole-MCV recovery)
		// so stalled non-recovery FactoryClass builds refund trapped credits and secondary queues pause cleanly
		const int money = pHouse->Available_Money();
		int ownedRefineries = 0;
		int mobileRefineries = 0;
		int ownedHarvesters = 0;
		int ownedCashProduces = 0;
		int ownedPowerPlants = 0;
		int ownsUndeployedMcv = 0;
		int nominalPowerOutput = 0;

		for (auto const pBld : pHouse->Buildings)
		{
			if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type)
				continue;

			if (!pBld->IsUnderEMP() && pBld->StuffEnabled)
			{
				const int rawOut = std::max(0, pBld->GetPowerOutput());
				int fallbackOut = 0;

				if (pBld->Type->PowerBonus > 0)
				{
					const int maxHp = std::max(1, pBld->Type->Strength);
					const int hp = std::clamp(pBld->Health, 0, maxHp);
					fallbackOut = (pBld->Type->PowerBonus * hp) / maxHp;

					if (pBld->Type->InfantryAbsorb && pBld->Occupants.Count > 0)
						fallbackOut += pBld->Occupants.Count * 100;
				}

				nominalPowerOutput += std::max(rawOut, fallbackOut);
			}

			if (pBld->Type->Refinery || pBld->Type->ResourceDestination)
				ownedRefineries++;

			if (pBld->Type->ResourceGatherer || pBld->Type->Enslaves != nullptr)
				ownedHarvesters++;

			if (pBld->Type->ProduceCashAmount > 0)
				ownedCashProduces++;

			if (IsPurePowerPlantV2(pBld->Type))
				ownedPowerPlants++;
		}

		for (auto const pUnit : UnitClass::Array)
		{
			if (!pUnit || pUnit->Owner != pHouse || !pUnit->IsAlive || pUnit->InLimbo || !pUnit->Type)
				continue;

			if (pUnit->Type->Harvester || pUnit->Type->ResourceGatherer || pUnit->Type->Weeder
				|| pUnit->Type->Enslaves != nullptr)
			{
				ownedHarvesters++;
			}

			if (pUnit->Type->ResourceDestination
				|| (pUnit->Type->DeploysInto
					&& (pUnit->Type->DeploysInto->Refinery || pUnit->Type->DeploysInto->ResourceDestination)))
			{
				mobileRefineries++;
			}

			if (pUnit->Type->DeploysInto && pUnit->Type->DeploysInto->ConstructionYard)
				ownsUndeployedMcv++;
		}

		const bool campaignRestricted = NeuralAI::IsCampaignRestricted(pHouse);
		const int effectiveRefineries = ownedRefineries + mobileRefineries;
		const bool hasActiveIncome = campaignRestricted
			|| (ownedHarvesters > 0 && effectiveRefineries > 0)
			|| ownedCashProduces > 0;
		const bool zeroIncome = !hasActiveIncome;
		const bool isTimedBlackout = pHouse->PowerBlackoutTimer.GetTimeLeft() > 0;
		const int effPowerOut = isTimedBlackout ? std::max(pHouse->PowerOutput, nominalPowerOutput) : pHouse->PowerOutput;
		const bool genuineLowPower = pHouse->HasLowPower() && (!isTimedBlackout || effPowerOut < pHouse->PowerDrain);

		int minPowerCost = INT32_MAX;
		int minRefCost = INT32_MAX;
		int minHarvRecoveryCost = INT32_MAX;

		if (pHouse->ConYards.Count > 0 && (genuineLowPower || (zeroIncome && effectiveRefineries == 0)
			|| (zeroIncome && effectiveRefineries > 0 && ownedHarvesters == 0 && pHouse->NumWarFactories == 0)))
		{
			for (auto const pBT : BuildingTypeClass::Array)
			{
				if (!pBT || pBT->Wall || pBT->FirestormWall || pBT->Gate || pBT->LaserFence
					|| pBT->LaserFencePost || pBT->ToTile || !pBT->Selectable)
				{
					continue;
				}

				if (HouseExt::IsDisabledFromShell(pHouse, pBT)
					|| NeuralAI::PracticeRefusesFactoryType(pHouse, pBT)
					|| !NeuralAIv1Muscles::CanBuildUnderHumanRules(pHouse, pBT))
				{
					continue;
				}

				const int c = std::max(0, pBT->GetActualCost(pHouse));

				if (pBT->PowerBonus > pBT->PowerDrain && !pBT->IsBaseDefense && c < minPowerCost)
					minPowerCost = c;

				if (IsRefineryOrMinerBldV2(pBT) && c < minRefCost)
					minRefCost = c;

				if (zeroIncome && effectiveRefineries > 0 && ownedHarvesters == 0 && pHouse->NumWarFactories == 0)
				{
					const bool isWfBld = pBT->Factory == AbstractType::UnitType && !pBT->Naval;
					const bool isFreeHarvRef = IsRefineryOrMinerBldV2(pBT)
						&& (pBT->FreeUnit != nullptr || pBT->Enslaves != nullptr || pBT->ResourceGatherer);

					if ((isWfBld || isFreeHarvRef) && c < minHarvRecoveryCost)
						minHarvRecoveryCost = c;
				}
			}
		}

		if (zeroIncome && effectiveRefineries > 0 && ownedHarvesters == 0 && pHouse->NumWarFactories > 0)
		{
			for (auto const pUT : UnitTypeClass::Array)
			{
				if (!pUT || pUT->Naval)
					continue;

				if (!pUT->Harvester && !pUT->ResourceGatherer && !pUT->Weeder && pUT->Enslaves == nullptr)
					continue;

				if (!NeuralAIv1Muscles::CanBuildUnderHumanRules(pHouse, pUT)
					|| NeuralAI::PracticeRefusesFactoryType(pHouse, pUT))
				{
					continue;
				}

				const int c = std::max(0, pUT->GetActualCost(pHouse));

				if (c < minHarvRecoveryCost)
					minHarvRecoveryCost = c;
			}
		}

		int rebuildMcvCost = INT32_MAX;

		if (!campaignRestricted && pHouse->NumConYards == 0 && ownsUndeployedMcv == 0 && pHouse->NumWarFactories > 0)
		{
			for (auto const pUT : UnitTypeClass::Array)
			{
				if (!pUT || pUT->Naval || !pUT->DeploysInto || !pUT->DeploysInto->ConstructionYard)
					continue;

				if (!NeuralAIv1Muscles::CanBuildUnderHumanRules(pHouse, pUT))
					continue;

				const int c = std::max(0, pUT->GetActualCost(pHouse));

				if (c < rebuildMcvCost)
					rebuildMcvCost = c;
			}
		}

		const bool needSoleMcv = rebuildMcvCost < INT32_MAX;
		const bool savingForSoleMcv = needSoleMcv && money < rebuildMcvCost;
		const bool chosenPowerPos = bldIdx >= 0
			&& BuildingTypeClass::Array.GetItem(bldIdx) != nullptr
			&& BuildingTypeClass::Array.GetItem(bldIdx)->PowerBonus > BuildingTypeClass::Array.GetItem(bldIdx)->PowerDrain;
		// Only abort/refund or hold secondary queues when a legal recovery structure/harvester actually
		// exists (< INT32_MAX) AND the house is genuinely below its credit cost; never paralyze No-Refinery
		// modes (e.g. Oil Control where minRefCost == INT32_MAX) or cancel affordable opening buildings.
		const bool blackoutRefundQ0 = !campaignRestricted && pHouse->HasLowPower()
			&& (chosenPowerPos || (genuineLowPower && !hasActiveIncome && minPowerCost < INT32_MAX && money < minPowerCost));
		const bool refStarveRefundQ0 = zeroIncome && effectiveRefineries == 0
			&& minRefCost < INT32_MAX && money < minRefCost;
		const bool noWfHarvStarveRefundQ0 = zeroIncome && effectiveRefineries > 0 && ownedHarvesters == 0
			&& pHouse->NumWarFactories == 0 && minHarvRecoveryCost < INT32_MAX && money < minHarvRecoveryCost;
		const bool harvStarveQ2 = zeroIncome && effectiveRefineries > 0 && ownedHarvesters == 0
			&& pHouse->NumWarFactories > 0 && minHarvRecoveryCost < INT32_MAX && money < minHarvRecoveryCost;
		const bool holdSecondaryQueues = harvStarveQ2 || savingForSoleMcv
			|| refStarveRefundQ0 || noWfHarvStarveRefundQ0;

		if (zeroIncome && money < 1500)
		{
			for (auto const pBld : pHouse->Buildings)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->IsBeingRepaired)
					continue;

				if (pBld->Type && pBld->Type->ConstructionYard && pHouse->ConYards.Count > 0 && money >= 150)
					continue;

				pBld->SetRepairState(0);
			}
		}

		bool hasRecoveryBuildInProg = false;
		std::array<bool, NUM_PROD_QUEUES> hasActiveFac {};

		for (auto const pFac : FactoryClass::Array)
		{
			if (!pFac || pFac->Owner != pHouse || !pFac->Object)
				continue;

			const AbstractType objKind = pFac->Object->WhatAmI();

			if (objKind == AbstractType::Building)
			{
				hasActiveFac[0] = true;
				auto const pInProgBld = static_cast<BuildingTypeClass*>(pFac->Object->GetTechnoType());

				if (pInProgBld)
				{
					const bool inProgIsRef = IsRefineryOrMinerBldV2(pInProgBld) || pInProgBld->ProduceCashAmount > 0;
					const bool inProgIsWf = pInProgBld->Factory == AbstractType::UnitType && !pInProgBld->Naval;

					if ((refStarveRefundQ0 && inProgIsRef) || (noWfHarvStarveRefundQ0 && (inProgIsRef || inProgIsWf)))
						hasRecoveryBuildInProg = true;
				}

				if (!blackoutRefundQ0 && !refStarveRefundQ0 && !noWfHarvStarveRefundQ0)
					continue;

				if (pFac->IsDone() || pFac->GetProgress() >= 40)
					continue;

				if (!pInProgBld)
					continue;

				const bool inProgPowerPos = pInProgBld->PowerBonus > pInProgBld->PowerDrain;
				const bool inProgIsRef = IsRefineryOrMinerBldV2(pInProgBld) || pInProgBld->ProduceCashAmount > 0;
				const bool inProgIsWf = pInProgBld->Factory == AbstractType::UnitType && !pInProgBld->Naval;
				const bool inProgIsRefPrereqPower = inProgPowerPos && (ownedPowerPlants == 0 || minRefCost == INT32_MAX);

				if (blackoutRefundQ0)
				{
					if (!inProgPowerPos && pInProgBld->ArrayIndex != bldIdx)
					{
						pFac->AbandonProduction();
						RequestImmediateProdTickV2(pHouse);
					}
				}
				else if (refStarveRefundQ0)
				{
					if (!inProgIsRef && !inProgIsRefPrereqPower)
					{
						pFac->AbandonProduction();
						RequestImmediateProdTickV2(pHouse);
					}
				}
				else if (noWfHarvStarveRefundQ0)
				{
					if (!inProgIsRef && !inProgIsWf && !inProgPowerPos)
					{
						pFac->AbandonProduction();
						RequestImmediateProdTickV2(pHouse);
					}
				}
			}
			else if (objKind == AbstractType::Unit)
			{
				auto const pInProgUnit = static_cast<UnitTypeClass*>(pFac->Object->GetTechnoType());

				if (!pInProgUnit)
					continue;

				hasActiveFac[pInProgUnit->Naval ? 3u : 2u] = true;

				if (!pInProgUnit->Naval)
				{
					const bool isHarvUnit = pInProgUnit->Harvester || pInProgUnit->ResourceGatherer
						|| pInProgUnit->Weeder || pInProgUnit->Enslaves != nullptr;
					const bool isMcvUnit = pInProgUnit->DeploysInto && pInProgUnit->DeploysInto->ConstructionYard;

					if ((harvStarveQ2 && isHarvUnit) || (savingForSoleMcv && isMcvUnit))
						hasRecoveryBuildInProg = true;

					if ((harvStarveQ2 || savingForSoleMcv || needSoleMcv) && !pFac->IsDone() && pFac->GetProgress() < 40)
					{
						const bool keepHarv = harvStarveQ2 && isHarvUnit;
						const bool keepMcv = (savingForSoleMcv || needSoleMcv) && isMcvUnit;

						if (!keepHarv && !keepMcv && !(isMcvUnit && harvStarveQ2))
						{
							pFac->AbandonProduction();
							RequestImmediateProdTickV2(pHouse);
						}
					}
					else if (!holdSecondaryQueues && pFac->IsSuspended && pFac->IsManual && !pFac->IsDone())
					{
						pFac->Unsuspend(false);
					}
				}
				else
				{
					if (holdSecondaryQueues)
					{
						if (!pFac->IsDone() && !pFac->IsSuspended)
							pFac->Suspend(true);
					}
					else if (pFac->IsSuspended && pFac->IsManual && !pFac->IsDone())
					{
						pFac->Unsuspend(false);
					}
				}
			}
			else if (objKind == AbstractType::Infantry || objKind == AbstractType::Aircraft)
			{
				hasActiveFac[objKind == AbstractType::Infantry ? 1u : 4u] = true;

				if (holdSecondaryQueues)
				{
					if (!pFac->IsDone() && !pFac->IsSuspended)
						pFac->Suspend(true);
				}
				else if (pFac->IsSuspended && pFac->IsManual && !pFac->IsDone())
				{
					pFac->Unsuspend(false);
				}
			}
		}

		// Deterministic zero-income emergency sell recovery (anti-softlock parity with v1 / human play):
		// when 0 income persists for >= 180 frames with money < needed recovery cost and no recovery build
		// already running, liquidate 1 non-essential surplus structure so the house can afford its rescue
		// Harvester / Refinery / sole MCV instead of starving to death at $0.
		static int32_t s_EmergencySellMatchSerial = -1;
		static std::array<int32_t, MAX_HOUSES> s_ZeroIncomeStarveSince {};
		static std::array<int32_t, MAX_HOUSES> s_LastEmergencySellFrame {};
		const int32_t matchSerial = GetSpatialGraph(pHouse).MatchSerial;

		if (s_EmergencySellMatchSerial != matchSerial)
		{
			s_EmergencySellMatchSerial = matchSerial;
			s_ZeroIncomeStarveSince.fill(-1);
			s_LastEmergencySellFrame.fill(-10000);
		}

		const int32_t hSlot = pHouse->ArrayIndex;
		const int32_t nowFrame = Unsorted::CurrentFrame;
		const bool isCashStarvedZeroIncome = !campaignRestricted
			&& (refStarveRefundQ0 || noWfHarvStarveRefundQ0 || harvStarveQ2)
			&& !hasRecoveryBuildInProg;

		if (hSlot >= 0 && hSlot < static_cast<int32_t>(MAX_HOUSES))
		{
			if (!isCashStarvedZeroIncome)
			{
				s_ZeroIncomeStarveSince[static_cast<size_t>(hSlot)] = -1;
			}
			else
			{
				if (s_ZeroIncomeStarveSince[static_cast<size_t>(hSlot)] < 0)
					s_ZeroIncomeStarveSince[static_cast<size_t>(hSlot)] = nowFrame;

				const bool waitedEnough = (nowFrame - s_ZeroIncomeStarveSince[static_cast<size_t>(hSlot)]) >= 180;
				const bool cooldownClear = (nowFrame - s_LastEmergencySellFrame[static_cast<size_t>(hSlot)]) >= 120;
				const int32_t moneyAfterRefund = pHouse->Available_Money();
				const int32_t targetCost = refStarveRefundQ0
					? minRefCost
					: minHarvRecoveryCost;

				if (waitedEnough && cooldownClear && targetCost < INT32_MAX && moneyAfterRefund < targetCost)
				{
					BuildingClass* pBestSell = nullptr;
					int bestTier = INT32_MAX;
					int bestVal = -1;
					DWORD bestUid = 0u;

					for (auto const pBld : pHouse->Buildings)
					{
						if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type
							|| pBld->Type->Unsellable || pBld->Type->Immune
							|| pBld->CurrentMission == Mission::Selling
							|| pBld->CurrentMission == Mission::Construction)
						{
							continue;
						}

						auto const pBT = pBld->Type;

						if (pBT->ConstructionYard && pHouse->ConYards.Count <= 1)
							continue;

						if (pBT->ProduceCashAmount > 0)
							continue;

						const bool isRefBld = IsRefineryOrMinerBldV2(pBT);
						const bool isWfBld = pBT->Factory == AbstractType::UnitType && !pBT->Naval;
						const bool isBarBld = pBT->Factory == AbstractType::InfantryType;
						const bool isShipBld = pBT->Factory == AbstractType::UnitType && pBT->Naval;
						const bool isAirBld = pBT->Factory == AbstractType::AircraftType || pBT->Helipad;
						const bool isPwrBld = IsPurePowerPlantV2(pBT);

						// Never sell the sole Refinery or sole War Factory needed to spawn the rescue Harvester,
						// nor the sole Power Plant needed to unlock a Refinery.
						if (isRefBld && effectiveRefineries <= 1)
							continue;

						if (isWfBld && harvStarveQ2 && pHouse->NumWarFactories <= 1)
							continue;

						if (isPwrBld && ownedPowerPlants <= 1)
							continue;

						int tier = 4;

						if (pBT->IsBaseDefense || pBT->Bunker || pBT->Wall || (pBT->Storage > 0 && !isRefBld))
							tier = 0;
						else if ((isWfBld && pHouse->NumWarFactories > 1)
							|| (isBarBld && pHouse->NumBarracks > 1)
							|| (isShipBld && pHouse->NumShipyards > 1)
							|| (isAirBld && pHouse->NumAirpads > 1)
							|| (isRefBld && effectiveRefineries > 1))
						{
							tier = 1;
						}
						else if (isAirBld || isShipBld || pBT->Radar || pBT->SpySat || pBT->UnitRepair
							|| pBT->HasSuperWeapon() || pBT->Factory == AbstractType::None)
						{
							tier = 2;
						}
						else if (isBarBld || (isWfBld && refStarveRefundQ0) || (isPwrBld && ownedPowerPlants > 1))
						{
							tier = 3;
						}
						else
						{
							continue;
						}

						const int val = std::max(0, pBT->GetActualCost(pHouse));

						if (!pBestSell || tier < bestTier
							|| (tier == bestTier && val > bestVal)
							|| (tier == bestTier && val == bestVal && pBld->UniqueID < bestUid))
						{
							pBestSell = pBld;
							bestTier = tier;
							bestVal = val;
							bestUid = pBld->UniqueID;
						}
					}

					if (pBestSell)
					{
						pBestSell->Sell(1);
						s_LastEmergencySellFrame[static_cast<size_t>(hSlot)] = nowFrame;
						RequestImmediateProdTickV2(pHouse);
					}
				}
			}
		}

		const int prevInfIdx = pHouse->ProducingInfantryTypeIndex;
		const int prevUnitIdx = pHouse->ProducingUnitTypeIndex;
		const int prevNavalIdx = pExt->ProducingNavalUnitTypeIndex;

		auto needsQueueLockRelease = [](const TechnoTypeClass* pWanted, const BuildingClass* pTrackedFac, int prevIdx) noexcept -> bool
		{
			if (!pWanted)
				return false;

			if (pTrackedFac != nullptr || prevIdx >= 0)
				return true;

			auto const* const pWantedExt = TechnoTypeExt::TryFetch(pWanted);
			return pWantedExt && !pWantedExt->BuiltAt.empty();
		};

		// Release any stale Ares/Phobos factory owner lock BEFORE publishing new indices on idle queues.
		// On 1-dock helipads every completed aircraft fills its pad and forces a pad switch; clearing the
		// stale lock here prevents Ares' BuildingClass_Update_Factory from refusing the new pad for 30-945f.
		if (airIdx >= 0 && !hasActiveFac[4])
			ReleaseStaleFactoryQueueLockV2(pHouse, AircraftTypeClass::Array.GetItem(airIdx));

		if (infIdx >= 0 && !hasActiveFac[1])
		{
			auto* const pInfWanted = InfantryTypeClass::Array.GetItem(infIdx);

			if (needsQueueLockRelease(pInfWanted, pExt->Factory_InfantryType, prevInfIdx))
				ReleaseStaleFactoryQueueLockV2(pHouse, pInfWanted);
		}

		if (unitIdx >= 0 && !hasActiveFac[2])
		{
			auto* const pUnitWanted = UnitTypeClass::Array.GetItem(unitIdx);

			if (needsQueueLockRelease(pUnitWanted, pExt->Factory_VehicleType, prevUnitIdx))
				ReleaseStaleFactoryQueueLockV2(pHouse, pUnitWanted);
		}

		if (navalIdx >= 0 && !hasActiveFac[3])
		{
			auto* const pNavalWanted = UnitTypeClass::Array.GetItem(navalIdx);

			if (needsQueueLockRelease(pNavalWanted, pExt->Factory_NavyType, prevNavalIdx))
				ReleaseStaleFactoryQueueLockV2(pHouse, pNavalWanted);
		}

		pExt->NeuralAI_NextBuildingTarget = bldIdx;
		pExt->NeuralAI_NextInfantryTarget = infIdx;
		pExt->NeuralAI_NextUnitTarget = unitIdx;
		pExt->NeuralAI_NextNavalTarget = navalIdx;
		pExt->NeuralAI_NextAircraftTarget = airIdx;

		// Publish directly to engine indices for Ares compatibility (Ares skips AI_Infantry / AI_Aircraft hooks)
		pHouse->ProducingBuildingTypeIndex = bldIdx;
		pHouse->ProducingInfantryTypeIndex = infIdx;
		pHouse->ProducingUnitTypeIndex = unitIdx;
		pExt->ProducingNavalUnitTypeIndex = navalIdx;
		pHouse->ProducingAircraftTypeIndex = airIdx;

		if (unitIdx >= 0)
			NeuralAIv1Muscles::WatchUndeliveredPick(pHouse, UnitTypeClass::Array.GetItem(unitIdx), pHouse->NumWarFactories);

		if (navalIdx >= 0)
			NeuralAIv1Muscles::WatchUndeliveredPick(pHouse, UnitTypeClass::Array.GetItem(navalIdx), pHouse->NumShipyards);

		if (infIdx >= 0)
			NeuralAIv1Muscles::WatchUndeliveredPick(pHouse, InfantryTypeClass::Array.GetItem(infIdx), pHouse->NumBarracks);

		if (airIdx >= 0)
			NeuralAIv1Muscles::WatchUndeliveredPick(pHouse, AircraftTypeClass::Array.GetItem(airIdx), pHouse->NumAirpads);

		WakeIdleOrStalledHarvestersV2(pHouse);
	}

	void NotifyProductionTechnoProduced(HouseClass* pHouse, TechnoClass* pTechno) noexcept
	{
		if (!pHouse || !pTechno || !UseV2Commander(pHouse))
			return;

		auto* const pExt = HouseExt::TryFetch(pHouse);
		auto const pType = pTechno->GetTechnoType();

		if (!pExt || !pType)
			return;

		const int idx = pType->GetArrayIndex();

		switch (pTechno->WhatAmI())
		{
		case AbstractType::Building:
			if (pExt->NeuralAI_NextBuildingTarget == idx)
				pExt->NeuralAI_NextBuildingTarget = -1;

			if (pHouse->ProducingBuildingTypeIndex == idx)
				pHouse->ProducingBuildingTypeIndex = -1;

			break;

		case AbstractType::Infantry:
			if (pExt->NeuralAI_NextInfantryTarget == idx)
				pExt->NeuralAI_NextInfantryTarget = -1;

			if (pHouse->ProducingInfantryTypeIndex == idx)
				pHouse->ProducingInfantryTypeIndex = -1;

			break;

		case AbstractType::Unit:
		{
			auto* const pUnit = static_cast<UnitClass*>(pTechno);
			auto const* const pUT = static_cast<const UnitTypeClass*>(pType);

			if (pUT->Naval)
			{
				if (pExt->NeuralAI_NextNavalTarget == idx)
					pExt->NeuralAI_NextNavalTarget = -1;

				if (pExt->ProducingNavalUnitTypeIndex == idx)
					pExt->ProducingNavalUnitTypeIndex = -1;
			}
			else
			{
				if (pExt->NeuralAI_NextUnitTarget == idx)
					pExt->NeuralAI_NextUnitTarget = -1;

				if (pHouse->ProducingUnitTypeIndex == idx)
					pHouse->ProducingUnitTypeIndex = -1;

				if ((pUT->Harvester || pUT->Weeder || pUT->ResourceGatherer)
					&& pUT->DeploysInto == nullptr && !pUT->Teleporter && pUT->Enslaves == nullptr
					&& !pUnit->InLimbo && pUnit->IsAlive && !pUnit->HasAnyLink()
					&& (pUnit->CurrentMission == Mission::Guard
						|| pUnit->CurrentMission == Mission::Area_Guard
						|| pUnit->CurrentMission == Mission::Sleep
						|| pUnit->CurrentMission == Mission::None))
				{
					pUnit->QueueMission(Mission::Harvest, false);
				}
			}

			RequestImmediateProdTickV2(pHouse);
			break;
		}

		case AbstractType::Aircraft:
			if (pExt->NeuralAI_NextAircraftTarget == idx)
				pExt->NeuralAI_NextAircraftTarget = -1;

			if (pHouse->ProducingAircraftTypeIndex == idx)
				pHouse->ProducingAircraftTypeIndex = -1;

			RequestImmediateProdTickV2(pHouse);
			break;

		default:
			break;
		}
	}

	bool QueryActiveNavalYardDirectiveForPlacement(HouseClass* pHouse,
		CellStruct& outAnchor, int& outGroundZone) noexcept
	{
		outAnchor = CellStruct::Empty;
		outGroundZone = -1;

		auto* const pState = GetHouseTaskState(pHouse);

		if (!pState)
			return false;

		PruneExpiredBuildDirectives(pHouse);
		const int32_t now = Unsorted::CurrentFrame;
		const ZoneBuildDirective* pBest = nullptr;

		for (auto const& d : pState->BuildDirectives)
		{
			if (d.Kind != V2BuildDirectiveKind::NavalYard
				|| d.AnchorCell == CellStruct::Empty
				|| now >= d.UntilFrame
				|| now < d.NoRoomUntilFrame
				|| d.BuildingsPlaced >= d.BuildingsWanted)
			{
				continue;
			}

			if (!pBest || d.Priority > pBest->Priority
				|| (d.Priority == pBest->Priority && d.CreatedFrame < pBest->CreatedFrame))
			{
				pBest = &d;
			}
		}

		if (!pBest)
			return false;

		outAnchor = pBest->AnchorCell;
		outGroundZone = pBest->GroundZone;
		return true;
	}

	void NotifyProductionHarvestIncome(HouseClass* pHouse, TechnoClass* pGatherer, TechnoClass* pDock, int money) noexcept
	{
		(void)pGatherer;
		(void)pDock;

		if (!pHouse || money <= 0 || !UseV2Commander(pHouse))
			return;

		const int nowMoney = pHouse->Available_Money();

		if (nowMoney >= 100 && (nowMoney - money) < 100)
			RequestImmediateProdTickV2(pHouse);
	}
}
