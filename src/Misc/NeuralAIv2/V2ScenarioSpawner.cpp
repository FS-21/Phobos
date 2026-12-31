#include "V2ScenarioSpawner.h"
#include "V2Bridge.h"

#include <AircraftClass.h>
#include <AircraftTypeClass.h>
#include <BuildingClass.h>
#include <BuildingTypeClass.h>
#include <CellClass.h>
#include <FactoryClass.h>
#include <FootClass.h>
#include <HouseClass.h>
#include <InfantryClass.h>
#include <InfantryTypeClass.h>
#include <MapClass.h>
#include <RulesClass.h>
#include <ScenarioClass.h>
#include <SuperClass.h>
#include <SuperWeaponTypeClass.h>
#include <TechnoClass.h>
#include <UnitClass.h>
#include <UnitTypeClass.h>
#include <WarheadTypeClass.h>
#include <WeaponTypeClass.h>

#include <Ext/BuildingType/Body.h>
#include <Ext/House/Body.h>
#include <Ext/Rules/Body.h>
#include <Ext/SWType/Body.h>
#include <Ext/TechnoType/Body.h>
#include <Utilities/Debug.h>

#include <algorithm>
#include <array>
#include <vector>

namespace NeuralAIv2
{
	int32_t GetTotalObservedHarvestIncome(const HouseClass* pHouse) noexcept;

	namespace
	{
		// Extended building role IDs aligned with V2ScenarioSpawnEntry::RoleId
		constexpr uint8_t RoleBldConYard = 14u;
		constexpr uint8_t RoleBldPower = 15u;
		constexpr uint8_t RoleBldRefinery = 16u;
		constexpr uint8_t RoleBldBarracks = 17u;
		constexpr uint8_t RoleBldWarFactory = 18u;
		constexpr uint8_t RoleBldShipyard = 19u;
		constexpr uint8_t RoleBldAirfield = 20u;
		constexpr uint8_t RoleBldRadar = 21u;
		constexpr uint8_t RoleBldTechLab = 22u;
		constexpr uint8_t RoleBldDefenseAT = 23u;
		constexpr uint8_t RoleBldDefenseAA = 24u;
		constexpr uint8_t RoleBldDefenseAI = 25u;
		constexpr uint8_t RoleBldRepairDepot = 26u;
		constexpr uint8_t RoleBldSuperweapon = 27u;

		constexpr uint16_t SpawnFlagDeployedOrGarrisoned = 1u << 0;
		constexpr uint16_t SpawnFlagLoadedInTransport = 1u << 1;
		constexpr uint16_t SpawnFlagInitialAttackMove = 1u << 2;
		constexpr uint16_t SpawnFlagPreferMcv = 1u << 3;
		constexpr uint16_t SpawnFlagPreferSpy = 1u << 4;

		struct ScenarioRng
		{
			bool UseMatchRng { false };
			uint64_t State { 0x9E3779B97F4A7C15ULL };

			uint64_t NextU64() noexcept
			{
				if (this->UseMatchRng && ScenarioClass::Instance)
				{
					const uint32_t lo = static_cast<uint32_t>(ScenarioClass::Instance->Random.Random());
					const uint32_t hi = static_cast<uint32_t>(ScenarioClass::Instance->Random.Random());
					return (static_cast<uint64_t>(hi) << 32) | static_cast<uint64_t>(lo);
				}

				uint64_t z = (this->State += 0x9E3779B97F4A7C15ULL);
				z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
				z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
				return z ^ (z >> 31);
			}

			int Range(int lo, int hi) noexcept
			{
				if (hi <= lo)
					return lo;

				if (this->UseMatchRng && ScenarioClass::Instance)
					return ScenarioClass::Instance->Random.RandomRanged(lo, hi);

				const uint64_t span = static_cast<uint64_t>(hi - lo) + 1ULL;
				return lo + static_cast<int>(this->NextU64() % span);
			}
		};

		struct ScenarioRecipeSpec
		{
			uint8_t RoleId;
			uint8_t SideRole; // 0 = Role A, 1 = Role B
			uint8_t Count;
			uint8_t AnchorZone;
			uint16_t Flags;
		};

		struct ScenarioRuntimeState
		{
			bool Active { false };
			bool SpawnAttempted { false };
			uint16_t ScenarioId { 0u };
			uint32_t ScenarioFlags { 0u };
			uint8_t RoleFlip { 0u };
			int RoleAHouseIdx { -1 };
			int RoleBHouseIdx { -1 };
			int32_t InitialRoleBDefenses { 0 };
			int32_t InitialRoleBAir { 0 };
			int32_t InitialRoleBStealth { 0 };
			int32_t InitialRoleAHarvesters { 0 };
			int32_t InitialRoleBHarvesters { 0 };
			int32_t InitialRoleACoastalInfra { 0 };
			int32_t InitialRoleBCoastalInfra { 0 };
			int32_t InitialRoleAKeyInfra { 0 };
			int32_t InitialRoleBKeyInfra { 0 };
			int32_t InitialRoleANetWorth { 0 };
			int32_t InitialRoleBNetWorth { 0 };
			int32_t InitialRoleABldVal { 0 };
			int32_t InitialRoleBBldVal { 0 };
			int32_t InitialRoleACombatVal { 0 };
			int32_t InitialRoleBCombatVal { 0 };
			int32_t InitialStolenCreditsB { 0 };
			int32_t RoleBDefensesDestroyed { 0 };
			int32_t RoleBAirDestroyed { 0 };
			int32_t RoleBStealthDestroyed { 0 };
			int32_t RoleAHarvestersDestroyed { 0 };
			int32_t RoleBHarvestersDestroyed { 0 };
			int32_t RoleACoastalInfraDestroyed { 0 };
			int32_t RoleBCoastalInfraDestroyed { 0 };
			int32_t RoleAKeyInfraDestroyed { 0 };
			int32_t RoleBKeyInfraDestroyed { 0 };
			int32_t RoleABldDestroyedVal { 0 };
			int32_t RoleBBldDestroyedVal { 0 };
			int32_t RoleAUnitsDestroyedVal { 0 };
			int32_t RoleBUnitsDestroyedVal { 0 };
			int32_t PeakBeachheadValA { 0 };
			int32_t RoleBIslandLostVal { 0 };
			int32_t HomeGroundZoneA { -1 };
			int32_t HomeGroundZoneB { -1 };
			CellStruct HomeCellA { CellStruct::Empty };
			CellStruct HomeCellB { CellStruct::Empty };
			int32_t TechHoldFramesA { 0 };
			int32_t TechHoldFramesB { 0 };
			int32_t TechPartialShapeFramesA { 0 };
			int32_t TechPartialShapeFramesB { 0 };
			bool SwPrecharged { false };
			std::vector<DWORD> InitialRushUids;
			std::vector<DWORD> InitialStealthUids;
			std::vector<DWORD> DetectedStealthUids;
			std::array<int32_t, MAX_HOUSES> ObjectiveQ16 {};

			void Reset() noexcept
			{
				this->Active = false;
				this->SpawnAttempted = false;
				this->ScenarioId = 0u;
				this->ScenarioFlags = 0u;
				this->RoleFlip = 0u;
				this->RoleAHouseIdx = -1;
				this->RoleBHouseIdx = -1;
				this->InitialRoleBDefenses = 0;
				this->InitialRoleBAir = 0;
				this->InitialRoleBStealth = 0;
				this->InitialRoleAHarvesters = 0;
				this->InitialRoleBHarvesters = 0;
				this->InitialRoleACoastalInfra = 0;
				this->InitialRoleBCoastalInfra = 0;
				this->InitialRoleAKeyInfra = 0;
				this->InitialRoleBKeyInfra = 0;
				this->InitialRoleANetWorth = 0;
				this->InitialRoleBNetWorth = 0;
				this->InitialRoleABldVal = 0;
				this->InitialRoleBBldVal = 0;
				this->InitialRoleACombatVal = 0;
				this->InitialRoleBCombatVal = 0;
				this->InitialStolenCreditsB = 0;
				this->RoleBDefensesDestroyed = 0;
				this->RoleBAirDestroyed = 0;
				this->RoleBStealthDestroyed = 0;
				this->RoleAHarvestersDestroyed = 0;
				this->RoleBHarvestersDestroyed = 0;
				this->RoleACoastalInfraDestroyed = 0;
				this->RoleBCoastalInfraDestroyed = 0;
				this->RoleAKeyInfraDestroyed = 0;
				this->RoleBKeyInfraDestroyed = 0;
				this->RoleABldDestroyedVal = 0;
				this->RoleBBldDestroyedVal = 0;
				this->RoleAUnitsDestroyedVal = 0;
				this->RoleBUnitsDestroyedVal = 0;
				this->PeakBeachheadValA = 0;
				this->RoleBIslandLostVal = 0;
				this->HomeGroundZoneA = -1;
				this->HomeGroundZoneB = -1;
				this->HomeCellA = CellStruct::Empty;
				this->HomeCellB = CellStruct::Empty;
				this->TechHoldFramesA = 0;
				this->TechHoldFramesB = 0;
				this->TechPartialShapeFramesA = 0;
				this->TechPartialShapeFramesB = 0;
				this->SwPrecharged = false;
				this->InitialRushUids.clear();
				this->InitialStealthUids.clear();
				this->DetectedStealthUids.clear();
				this->ObjectiveQ16.fill(0);
			}
		};

		ScenarioRuntimeState ScenarioState {};

		bool HasWeaponMatching(const TechnoTypeClass* pType, bool wantAA, bool wantAG, int minRangeLeptons) noexcept
		{
			if (!pType)
				return false;

			const int count = std::clamp(std::max(pType->WeaponCount, 2), 0, 2);

			for (int i = 0; i < count; ++i)
			{
				auto const pWep = pType->GetWeapon(i, false).WeaponType;

				if (!pWep || !pWep->Projectile)
					continue;

				if (pWep->Range < minRangeLeptons)
					continue;

				if (wantAA && pWep->Projectile->AA)
					return true;

				if (wantAG && pWep->Projectile->AG)
					return true;
			}

			return false;
		}

		bool HasAnyWeapon(const TechnoTypeClass* pType) noexcept
		{
			if (!pType)
				return false;

			if (pType->Spawns)
				return true;

			return HasWeaponMatching(pType, true, true, 0);
		}

		int MaxWeaponRange(const TechnoTypeClass* pType) noexcept
		{
			if (!pType)
				return 0;

			int best = 0;
			const int count = std::clamp(std::max(pType->WeaponCount, 2), 0, 2);

			for (int i = 0; i < count; ++i)
			{
				auto const pWep = pType->GetWeapon(i, false).WeaponType;

				if (pWep && pWep->Range > best)
					best = pWep->Range;
			}

			return best;
		}

		bool IsEconomyUnitType(const TechnoTypeClass* pType) noexcept
		{
			if (!pType)
				return false;

			if (pType->ResourceGatherer)
				return true;

			if (pType->WhatAmI() == AbstractType::UnitType)
			{
				auto const pUnit = static_cast<const UnitTypeClass*>(pType);

				if (pUnit->Harvester)
					return true;

				if (pUnit->DeploysInto && (pUnit->DeploysInto->Refinery || pUnit->DeploysInto->ConstructionYard))
					return true;
			}

			return false;
		}

		bool IsMcvUnitType(const TechnoTypeClass* pType) noexcept
		{
			if (!pType || pType->WhatAmI() != AbstractType::UnitType)
				return false;

			auto const pUnit = static_cast<const UnitTypeClass*>(pType);
			return pUnit->DeploysInto && pUnit->DeploysInto->ConstructionYard;
		}

		bool IsHarvesterOnlyType(const TechnoTypeClass* pType) noexcept
		{
			if (!pType || pType->WhatAmI() != AbstractType::UnitType)
				return false;

			auto const pUnit = static_cast<const UnitTypeClass*>(pType);

			if (pUnit->Harvester || pUnit->ResourceGatherer)
				return true;

			return pUnit->DeploysInto && pUnit->DeploysInto->Refinery;
		}

		V2RoleId ClassifySpawnUnitRole(const TechnoTypeClass* pType) noexcept
		{
			if (!pType)
				return V2RoleId::Count;

			const AbstractType what = pType->WhatAmI();

			if (IsEconomyUnitType(pType))
				return V2RoleId::HarvesterMCV;

			if (what == AbstractType::AircraftType)
			{
				auto const pAir = static_cast<const AircraftTypeClass*>(pType);

				if (pAir->Carryall
					|| (pAir->Passengers >= 3 && !pAir->OpenTopped && !HasAnyWeapon(pAir)
						&& !NeuralAIv1Muscles::HasNoManualTransportTags(pAir)))
				{
					return V2RoleId::TransportCarryall;
				}

				if (!HasAnyWeapon(pAir))
					return V2RoleId::Count;

				const bool hasAA = HasWeaponMatching(pAir, true, false, 0);
				const bool hasAG = HasWeaponMatching(pAir, false, true, 0);

				if (hasAA && !hasAG)
					return V2RoleId::AirInterceptor;

				return V2RoleId::AirStrike;
			}

			if (what == AbstractType::UnitType)
			{
				auto const pUnit = static_cast<const UnitTypeClass*>(pType);

				if (pUnit->Passengers >= 3 && !pUnit->OpenTopped && pUnit->Cost < 1400
					&& !NeuralAIv1Muscles::HasNoManualTransportTags(pUnit))
				{
					return V2RoleId::TransportCarryall;
				}

				if (pUnit->JumpJet || pUnit->ConsideredAircraft || pUnit->MovementZone == MovementZone::Fly)
				{
					if (!HasAnyWeapon(pUnit))
						return V2RoleId::Count;

					const bool hasAA = HasWeaponMatching(pUnit, true, false, 0);
					const bool hasAG = HasWeaponMatching(pUnit, false, true, 0);

					if (hasAA && !hasAG)
						return V2RoleId::AirInterceptor;

					return V2RoleId::AirStrike;
				}

				if (pUnit->Naval)
				{
					if (pUnit->Underwater || pUnit->Cloakable || (pUnit->Sensors && pUnit->Cost < 1200))
						return V2RoleId::SubASW;

					if (pUnit->Spawns || MaxWeaponRange(pUnit) >= 8 * 256 || pUnit->Cost >= 1500)
						return V2RoleId::NavalSiege;

					return V2RoleId::NavalSurface;
				}

				auto const pW0 = pUnit->GetWeapon(0, false).WeaponType;
				const bool hasSpecialWh = pW0 && pW0->Warhead
					&& (pW0->Warhead->MindControl || pW0->Warhead->Temporal || pW0->Warhead->Parasite);

				if (hasSpecialWh || (pW0 && pW0->Suicide) || pUnit->Sensors)
					return V2RoleId::SpecOpsEngSpy;

				if (!HasAnyWeapon(pUnit))
					return V2RoleId::Count;

				if (pUnit->Spawns || MaxWeaponRange(pUnit) >= 8 * 256)
					return V2RoleId::ArtillerySiege;

				const bool hasAA = HasWeaponMatching(pUnit, true, false, 0);
				const bool hasAG = HasWeaponMatching(pUnit, false, true, 0);

				if (hasAA && (!hasAG || pUnit->Strength <= 260))
					return V2RoleId::AntiAir;

				if (pUnit->Strength >= 260 && pUnit->Cost >= 650)
					return V2RoleId::MBT;

				if (pUnit->Speed >= 7)
					return V2RoleId::RaiderFast;

				return V2RoleId::AntiInfantry;
			}

			if (what == AbstractType::InfantryType)
			{
				auto const pInf = static_cast<const InfantryTypeClass*>(pType);

				if (pInf->JumpJet || pInf->ConsideredAircraft || pInf->MovementZone == MovementZone::Fly)
				{
					if (!HasAnyWeapon(pInf))
						return V2RoleId::Count;

					const bool hasAA = HasWeaponMatching(pInf, true, false, 0);
					const bool hasAG = HasWeaponMatching(pInf, false, true, 0);

					if (hasAA && !hasAG)
						return V2RoleId::AirInterceptor;

					return V2RoleId::AirStrike;
				}

				if (pInf->Engineer || pInf->Infiltrate || pInf->C4)
					return V2RoleId::SpecOpsEngSpy;

				if (!HasAnyWeapon(pInf))
					return V2RoleId::Count;

				const bool hasAA = HasWeaponMatching(pInf, true, false, 0);
				const bool hasAG = HasWeaponMatching(pInf, false, true, 0);

				if (hasAA && !hasAG)
					return V2RoleId::AntiAir;

				return V2RoleId::InfantryGarrison;
			}

			return V2RoleId::Count;
		}

		bool IsBuildableForHouseScenario(HouseClass* pHouse, TechnoTypeClass* pType) noexcept
		{
			if (!pHouse || !pType || pType->Insignificant || pType->Slaved)
				return false;

			if (auto const pRulesExt = RulesExt::Global())
			{
				auto const& ignored = pRulesExt->NeuralAI_IgnoreTypes;

				if (std::find(ignored.begin(), ignored.end(), pType) != ignored.end())
					return false;
			}

			if (pType->WhatAmI() == AbstractType::BuildingType)
			{
				auto const pBldType = static_cast<const BuildingTypeClass*>(pType);

				if (pBldType->InvisibleInGame || HouseExt::IsDisabledFromShell(pHouse, pBldType))
					return false;
			}

			if (pType->TechLevel < 0 || pType->TechLevel > std::max(10, pHouse->TechLevel))
				return false;

			return HouseExt::IsAvailableToHouse(pHouse, pType);
		}

		BuildingTypeClass* FindHouseOwnConYardType(HouseClass* pHouse) noexcept
		{
			if (!pHouse)
				return nullptr;

			if (pHouse->ConYards.Count > 0 && pHouse->ConYards[0] && pHouse->ConYards[0]->Type)
				return pHouse->ConYards[0]->Type;

			for (auto const pUnit : UnitClass::Array)
			{
				if (pUnit && pUnit->IsAlive && !pUnit->InLimbo && pUnit->Owner == pHouse
					&& pUnit->Type && pUnit->Type->DeploysInto && pUnit->Type->DeploysInto->ConstructionYard)
				{
					return pUnit->Type->DeploysInto;
				}
			}

			if (RulesClass::Instance)
			{
				const int sideIdx = pHouse->Type ? pHouse->Type->SideIndex : pHouse->SideIndex;

				if (sideIdx >= 0 && sideIdx < RulesClass::Instance->BaseUnit.Count)
				{
					if (auto const pBase = RulesClass::Instance->BaseUnit.GetItem(sideIdx))
					{
						if (pBase->DeploysInto && pBase->DeploysInto->ConstructionYard)
							return pBase->DeploysInto;
					}
				}

				for (auto const pBase : RulesClass::Instance->BaseUnit)
				{
					if (pBase && pBase->DeploysInto && pBase->DeploysInto->ConstructionYard
						&& IsBuildableForHouseScenario(pHouse, pBase))
					{
						return pBase->DeploysInto;
					}
				}
			}

			return nullptr;
		}

		bool HasPrereqInTechSet(int idx, const std::vector<bool>& unlockedBlds, int depth = 0) noexcept
		{
			if (idx >= 0)
				return static_cast<size_t>(idx) < unlockedBlds.size() && unlockedBlds[static_cast<size_t>(idx)];

			if (depth >= 4)
				return false;

			auto const pRulesExt = RulesExt::Global();

			if (!pRulesExt)
				return false;

			const int absIdx = std::abs(idx);

			if (absIdx >= pRulesExt->GenericPrerequisites.Count)
				return false;

			auto const& group = pRulesExt->GenericPrerequisites.GetItem(absIdx);

			for (int subIdx : group)
			{
				if (HasPrereqInTechSet(subIdx, unlockedBlds, depth + 1))
					return true;
			}

			return false;
		}

		bool IsItemUnlockedByTechTree(const TechnoTypeClass* pItem, const std::vector<bool>& unlockedBlds) noexcept
		{
			if (!pItem || unlockedBlds.empty())
				return true;

			if (pItem->BuildLimit == 0
				|| pItem->RequiresStolenAlliedTech
				|| pItem->RequiresStolenSovietTech
				|| pItem->RequiresStolenThirdTech)
			{
				return false;
			}

			auto const pItemExt = TechnoTypeExt::Fetch(pItem);

			if (!pItemExt || pItemExt->ConsideredSecretLabTech)
				return false;

			if (pItem->WhatAmI() == AbstractType::BuildingType)
			{
				auto const pBld = static_cast<const BuildingTypeClass*>(pItem);

				if (pBld->PowersUpBuilding[0] != '\0')
				{
					const int parentIdx = BuildingTypeClass::FindIndex(pBld->PowersUpBuilding);

					if (parentIdx < 0 || !HasPrereqInTechSet(parentIdx, unlockedBlds))
						return false;
				}
			}

			for (int ovIdx : pItem->PrerequisiteOverride)
			{
				if (HasPrereqInTechSet(ovIdx, unlockedBlds))
					return true;
			}

			const bool hasMain = !pItemExt->Prerequisite.empty();
			bool mainOk = hasMain;

			if (hasMain)
			{
				for (int reqIdx : pItemExt->Prerequisite)
				{
					if (!HasPrereqInTechSet(reqIdx, unlockedBlds))
					{
						mainOk = false;
						break;
					}
				}
			}

			if (mainOk)
				return true;

			if (pItemExt->Prerequisite_Lists.Get() > 0 && !pItemExt->Prerequisite_ListVector.empty())
			{
				for (const auto& list : pItemExt->Prerequisite_ListVector)
				{
					if (list.Count == 0)
						continue;

					bool listOk = true;

					for (int reqIdx : list)
					{
						if (!HasPrereqInTechSet(reqIdx, unlockedBlds))
						{
							listOk = false;
							break;
						}
					}

					if (listOk)
						return true;
				}
			}

			return false;
		}

		// Compute transitive own-faction building closure starting solely from the house's own Construction Yard,
		// preventing cross-faction buildings/units whose Owner= lists all countries for stolen ConYard gameplay.
		std::vector<bool> BuildFactionTechTree(HouseClass* pHouse) noexcept
		{
			const size_t nBlds = static_cast<size_t>(std::max(0, BuildingTypeClass::Array.Count));
			std::vector<bool> unlocked(nBlds, false);

			auto const pOwnCy = FindHouseOwnConYardType(pHouse);

			if (!pOwnCy || pOwnCy->ArrayIndex < 0 || static_cast<size_t>(pOwnCy->ArrayIndex) >= nBlds)
				return {};

			unlocked[static_cast<size_t>(pOwnCy->ArrayIndex)] = true;

			// Read SuperWeapon, SuperWeapon2, and SuperWeapons[] directly because GetSuperWeaponCount()
			// excludes empty SuperWeapon/SuperWeapon2 slots while GetSuperWeaponIndex() offsets SuperWeapons by 2.
			auto addSwLimboBuildings = [&](const BuildingTypeClass* pBld) noexcept
			{
				auto addSwIdx = [&](int swIdx) noexcept
				{
					if (swIdx < 0 || swIdx >= SuperWeaponTypeClass::Array.Count)
						return;

					auto const pSwType = SuperWeaponTypeClass::Array.GetItem(swIdx);
					auto const pSwExt = pSwType ? SWTypeExt::Fetch(pSwType) : nullptr;

					if (!pSwExt)
						return;

					for (auto const pDeliv : pSwExt->LimboDelivery_Types)
					{
						if (pDeliv && pDeliv->ArrayIndex >= 0 && static_cast<size_t>(pDeliv->ArrayIndex) < nBlds)
							unlocked[static_cast<size_t>(pDeliv->ArrayIndex)] = true;
					}
				};

				addSwIdx(pBld->SuperWeapon);
				addSwIdx(pBld->SuperWeapon2);

				if (auto const pBldExt = BuildingTypeExt::Fetch(pBld))
				{
					for (const int swIdx : pBldExt->SuperWeapons)
						addSwIdx(swIdx);
				}
			};

			addSwLimboBuildings(pOwnCy);

			for (int pass = 0; pass < 8; ++pass)
			{
				bool changed = false;

				for (auto const pBld : BuildingTypeClass::Array)
				{
					if (!pBld || pBld->ArrayIndex < 0 || static_cast<size_t>(pBld->ArrayIndex) >= nBlds)
						continue;

					if (unlocked[static_cast<size_t>(pBld->ArrayIndex)])
						continue;

					if (!IsBuildableForHouseScenario(pHouse, pBld) || pBld->Wall)
						continue;

					if (IsItemUnlockedByTechTree(pBld, unlocked))
					{
						unlocked[static_cast<size_t>(pBld->ArrayIndex)] = true;
						addSwLimboBuildings(pBld);
						changed = true;
					}
				}

				if (!changed)
					break;
			}

			return unlocked;
		}

		TechnoTypeClass* ResolveUnitForRole(HouseClass* pHouse, uint8_t roleId, bool preferStealth,
			bool preferEngineer, bool preferHarvesterOnly, bool preferMcv, bool preferSpy,
			bool preferInfantryTransport, bool preferHeavyMcvTransport,
			const std::vector<bool>& factionTechTree, ScenarioRng& rng) noexcept
		{
			if (!pHouse || roleId >= NUM_FORCE_ROLES)
				return nullptr;

			const V2RoleId targetRole = static_cast<V2RoleId>(roleId);
			std::vector<TechnoTypeClass*> matches;

			auto collectPass = [&](bool enforceFactionTree)
			{
				auto collectFrom = [&](auto& arr)
				{
					for (auto const pItem : arr)
					{
						TechnoTypeClass* pType = pItem;

						if (!IsBuildableForHouseScenario(pHouse, pType))
							continue;

						if (enforceFactionTree && !factionTechTree.empty()
							&& !IsItemUnlockedByTechTree(pType, factionTechTree))
						{
							continue;
						}

						if (preferMcv && !IsMcvUnitType(pType))
							continue;

						if (preferHarvesterOnly && !IsHarvesterOnlyType(pType))
							continue;

						if (preferInfantryTransport || preferHeavyMcvTransport)
						{
							const bool isAirCarryall = pType->WhatAmI() == AbstractType::AircraftType
								&& static_cast<const AircraftTypeClass*>(pType)->Carryall;

							if (!isAirCarryall && NeuralAIv1Muscles::HasNoManualTransportTags(pType))
								continue;

							const bool waterCapable = pType->WhatAmI() == AbstractType::AircraftType
								|| pType->Naval
								|| pType->SpeedType == SpeedType::Hover
								|| pType->SpeedType == SpeedType::Amphibious
								|| pType->MovementZone == MovementZone::Amphibious
								|| pType->MovementZone == MovementZone::AmphibiousCrusher
								|| pType->MovementZone == MovementZone::AmphibiousDestroyer
								|| pType->MovementZone == MovementZone::Fly;

							if (preferHeavyMcvTransport)
							{
								// S05/S22 require heavy transports able to ferry MCVs (Size=6) or tanks across water
								// (e.g. LCRF/SAPC/YHVR/GDIHVR/NODHVR/TSCARRYALL; never 5-seat HIND/APC/APCW/SHAD/TDSK)
								const bool heavyHover = !pType->OpenTopped && pType->Passengers >= 6 && waterCapable;

								if (!isAirCarryall && !heavyHover)
									continue;
							}
							else
							{
								// S07 requires a passenger-carrying amphibious/air transport for Engineers (not 0-passenger Carryall)
								if (pType->Passengers < 3 || pType->OpenTopped || !waterCapable)
									continue;
							}
						}

						if (preferEngineer)
						{
							if (pType->WhatAmI() != AbstractType::InfantryType
								|| !static_cast<const InfantryTypeClass*>(pType)->Engineer)
							{
								continue;
							}
						}

						if (preferSpy)
						{
							if (pType->WhatAmI() != AbstractType::InfantryType)
								continue;

							auto const pInf = static_cast<const InfantryTypeClass*>(pType);

							if (!pInf->Infiltrate || !pInf->Agent)
								continue;
						}

						if (preferStealth)
						{
							const bool stealthy = pType->Cloakable || pType->Sensors
								|| (pType->WhatAmI() == AbstractType::InfantryType
									&& static_cast<const InfantryTypeClass*>(pType)->Infiltrate);

							if (!stealthy)
								continue;
						}

						if (!preferEngineer && !preferHarvesterOnly && !preferStealth && !preferMcv && !preferSpy
							&& !preferInfantryTransport && !preferHeavyMcvTransport && ClassifySpawnUnitRole(pType) != targetRole)
						{
							continue;
						}

						matches.push_back(pType);
					}
				};

				collectFrom(UnitTypeClass::Array);
				collectFrom(InfantryTypeClass::Array);
				collectFrom(AircraftTypeClass::Array);
			};

			collectPass(true);

			// Only relax faction-tree filter if this faction genuinely lacks any unit for the requested role (e.g. CABAL amphibious transport)
			if (matches.empty() && !factionTechTree.empty())
				collectPass(false);

			// If AirStrike found no direct match, fall back to any armed airborne unit before degrading to ground MBT
			if (matches.empty() && targetRole == V2RoleId::AirStrike
				&& !preferEngineer && !preferHarvesterOnly && !preferStealth && !preferMcv && !preferSpy
				&& !preferInfantryTransport && !preferHeavyMcvTransport)
			{
				auto collectAnyArmedAir = [&](bool enforceFactionTree)
				{
					auto collectAirFrom = [&](auto& arr)
					{
						for (auto const pItem : arr)
						{
							TechnoTypeClass* pType = pItem;

							if (!IsBuildableForHouseScenario(pHouse, pType))
								continue;

							if (enforceFactionTree && !factionTechTree.empty()
								&& !IsItemUnlockedByTechTree(pType, factionTechTree))
							{
								continue;
							}

							const bool isFlying = (pType->WhatAmI() == AbstractType::AircraftType)
								|| pType->JumpJet || pType->ConsideredAircraft
								|| pType->MovementZone == MovementZone::Fly;

							if (!isFlying || !HasAnyWeapon(pType))
								continue;

							if (ClassifySpawnUnitRole(pType) == V2RoleId::TransportCarryall)
								continue;

							matches.push_back(pType);
						}
					};

					collectAirFrom(AircraftTypeClass::Array);
					collectAirFrom(UnitTypeClass::Array);
					collectAirFrom(InfantryTypeClass::Array);
				};

				collectAnyArmedAir(true);

				if (matches.empty() && !factionTechTree.empty())
					collectAnyArmedAir(false);
			}

			// Deterministic fallback chain when a faction lacks an exact niche role
			if (matches.empty() && (preferInfantryTransport || preferHeavyMcvTransport))
				return ResolveUnitForRole(pHouse, roleId, false, false, false, false, false, false, false, factionTechTree, rng);

			if (matches.empty() && preferMcv)
				return ResolveUnitForRole(pHouse, static_cast<uint8_t>(V2RoleId::HarvesterMCV), false, false, true, false, false, false, false, factionTechTree, rng);

			if (matches.empty() && preferSpy)
				return ResolveUnitForRole(pHouse, static_cast<uint8_t>(V2RoleId::SpecOpsEngSpy), true, false, false, false, false, false, false, factionTechTree, rng);

			if (matches.empty() && preferStealth)
				return ResolveUnitForRole(pHouse, static_cast<uint8_t>(V2RoleId::RaiderFast), false, false, false, false, false, false, false, factionTechTree, rng);

			if (matches.empty() && preferEngineer)
				return ResolveUnitForRole(pHouse, static_cast<uint8_t>(V2RoleId::InfantryGarrison), false, false, false, false, false, false, false, factionTechTree, rng);

			if (matches.empty() && !preferHarvesterOnly)
			{
				static constexpr uint8_t FallbackRole[NUM_FORCE_ROLES] =
				{
					static_cast<uint8_t>(V2RoleId::AntiInfantry),
					static_cast<uint8_t>(V2RoleId::MBT),
					static_cast<uint8_t>(V2RoleId::MBT),
					static_cast<uint8_t>(V2RoleId::InfantryGarrison),
					static_cast<uint8_t>(V2RoleId::MBT),
					static_cast<uint8_t>(V2RoleId::AntiInfantry),
					static_cast<uint8_t>(V2RoleId::InfantryGarrison),
					static_cast<uint8_t>(V2RoleId::MBT),
					static_cast<uint8_t>(V2RoleId::NavalSurface),
					static_cast<uint8_t>(V2RoleId::NavalSurface),
					static_cast<uint8_t>(V2RoleId::MBT),
					static_cast<uint8_t>(V2RoleId::AirStrike),
					static_cast<uint8_t>(V2RoleId::RaiderFast),
					static_cast<uint8_t>(V2RoleId::MBT)
				};

				const uint8_t nextRole = FallbackRole[roleId];

				if (nextRole != roleId)
					return ResolveUnitForRole(pHouse, nextRole, false, false, false, false, false, false, false, factionTechTree, rng);
			}

			if (matches.empty())
				return nullptr;

			std::sort(matches.begin(), matches.end(), [](const TechnoTypeClass* pA, const TechnoTypeClass* pB)
			{
				if (pA->Cost != pB->Cost)
					return pA->Cost < pB->Cost;

				if (pA->Strength != pB->Strength)
					return pA->Strength < pB->Strength;

				return pA->GetArrayIndex() < pB->GetArrayIndex();
			});

			if (matches.size() == 1)
				return matches[0];

			const int pickIdx = rng.Range(0, static_cast<int>(matches.size()) - 1);
			return matches[static_cast<size_t>(pickIdx)];
		}

		bool IsScenarioAirType(AbstractType what, const TechnoTypeClass* pType) noexcept
		{
			if (what == AbstractType::Aircraft)
				return true;

			if (!pType || what == AbstractType::Building)
				return false;

			return pType->JumpJet || pType->ConsideredAircraft || pType->MovementZone == MovementZone::Fly;
		}

		bool IsScenarioAirUnit(const TechnoClass* pTechno) noexcept
		{
			if (!pTechno || !pTechno->IsAlive || pTechno->InLimbo)
				return false;

			return IsScenarioAirType(pTechno->WhatAmI(), pTechno->GetTechnoType());
		}

		bool IsMajorCombatSuperweaponIndex(int swIdx) noexcept
		{
			if (swIdx < 0 || swIdx >= SuperWeaponTypeClass::Array.Count)
				return false;

			auto const pSwType = SuperWeaponTypeClass::Array.GetItem(swIdx);

			if (!pSwType)
				return false;

			if (pSwType->Type == SuperWeaponType::ForceShield
				|| pSwType->Type == SuperWeaponType::ChronoWarp
				|| pSwType->Type == SuperWeaponType::SpyPlane
				|| pSwType->Type == SuperWeaponType::PsychicReveal
				|| pSwType->Type == SuperWeaponType::ParaDrop
				|| pSwType->Type == SuperWeaponType::AmerParaDrop)
			{
				return false;
			}

			if (auto const pExt = SWTypeExt::Fetch(pSwType))
			{
				if (pExt->SW_AutoFire || !pExt->SW_AllowAI)
					return false;

				if (!pExt->LimboDelivery_Types.empty() || !pExt->LimboKill_IDs.empty() || !pExt->Convert_Pairs.empty())
					return false;
			}

			return true;
		}

		bool IsMajorSuperweaponBuildingType(const BuildingTypeClass* pBld) noexcept
		{
			if (!pBld || pBld->TechLevel < 9)
				return false;

			return IsMajorCombatSuperweaponIndex(pBld->SuperWeapon)
				|| IsMajorCombatSuperweaponIndex(pBld->SuperWeapon2);
		}

		bool BuildingHasMajorSuperweapon(const BuildingClass* pBld) noexcept
		{
			if (!pBld || !pBld->Type)
				return false;

			if (IsMajorSuperweaponBuildingType(pBld->Type))
				return true;

			for (auto const pUpg : pBld->Upgrades)
			{
				if (pUpg && IsMajorSuperweaponBuildingType(pUpg))
					return true;
			}

			return false;
		}

		BuildingTypeClass* ResolveBuildingForRole(HouseClass* pHouse, uint8_t roleId,
			const std::vector<bool>& factionTechTree) noexcept
		{
			if (!pHouse)
				return nullptr;

			if (roleId == RoleBldConYard)
			{
				if (auto const pOwnCy = FindHouseOwnConYardType(pHouse))
					return pOwnCy;
			}

			std::vector<BuildingTypeClass*> matches;

			auto collectBuildings = [&](bool enforceFactionTree)
			{
				if (roleId == RoleBldConYard)
				{
					for (auto const pUnit : UnitTypeClass::Array)
					{
						if (!IsBuildableForHouseScenario(pHouse, pUnit) || !pUnit->DeploysInto)
							continue;

						auto const pCy = pUnit->DeploysInto;

						if (pCy->ConstructionYard && !pCy->Insignificant && !pCy->InvisibleInGame && !pCy->Wall
							&& std::find(matches.begin(), matches.end(), pCy) == matches.end())
						{
							matches.push_back(pCy);
						}
					}

					if (matches.empty())
					{
						for (auto const pBld : BuildingTypeClass::Array)
						{
							if (!pBld || !pBld->ConstructionYard || pBld->Insignificant || pBld->InvisibleInGame || pBld->Wall)
								continue;

							if (HouseExt::IsAvailableToHouse(pHouse, pBld))
								matches.push_back(pBld);
						}
					}

					return;
				}

				for (auto const pBld : BuildingTypeClass::Array)
				{
					if (!IsBuildableForHouseScenario(pHouse, pBld) || pBld->Wall)
						continue;

					if (enforceFactionTree && !factionTechTree.empty())
					{
						if (pBld->ArrayIndex < 0
							|| static_cast<size_t>(pBld->ArrayIndex) >= factionTechTree.size()
							|| !factionTechTree[static_cast<size_t>(pBld->ArrayIndex)])
						{
							continue;
						}
					}

					// Upgrade plugs (e.g. GDIPOWRUP) are not standalone buildings except major SW plugs (e.g. GDI Ion Cannon)
					if (roleId != RoleBldSuperweapon && pBld->PowersUpBuilding[0] != '\0')
						continue;

					bool match = false;

					switch (roleId)
					{
					case RoleBldPower:
						match = pBld->PowerBonus > 0 && !pBld->IsBaseDefense && !pBld->ConstructionYard;
						break;
					case RoleBldRefinery:
						match = pBld->Refinery || pBld->ResourceDestination;
						break;
					case RoleBldBarracks:
						match = pBld->Factory == AbstractType::InfantryType;
						break;
					case RoleBldWarFactory:
						match = pBld->Factory == AbstractType::UnitType && !pBld->Naval;
						break;
					case RoleBldShipyard:
						match = pBld->Factory == AbstractType::UnitType && pBld->Naval;
						break;
					case RoleBldAirfield:
						match = pBld->Factory == AbstractType::AircraftType || pBld->Helipad;
						break;
					case RoleBldRadar:
						match = pBld->Radar;
						break;
					case RoleBldTechLab:
						// Battle Labs across factions often carry ForceShieldSpecial and start at TechLevel 5 (GDI/CABAL)
						match = !pBld->IsBaseDefense && !pBld->ConstructionYard
							&& pBld->Factory == AbstractType::None && !pBld->Refinery
							&& !pBld->ResourceDestination && !pBld->Radar && !pBld->UnitRepair
							&& pBld->PowerBonus <= 0 && !IsMajorSuperweaponBuildingType(pBld)
							&& pBld->TechLevel >= 5 && pBld->Cost >= 1500;
						break;
					case RoleBldDefenseAT:
						match = pBld->IsBaseDefense && HasWeaponMatching(pBld, false, true, 0) && pBld->Cost >= 800;
						break;
					case RoleBldDefenseAA:
						match = pBld->IsBaseDefense && HasWeaponMatching(pBld, true, false, 0);
						break;
					case RoleBldDefenseAI:
						match = pBld->IsBaseDefense && HasWeaponMatching(pBld, false, true, 0) && pBld->Cost <= 1000;
						break;
					case RoleBldRepairDepot:
						match = pBld->UnitRepair;
						break;
					case RoleBldSuperweapon:
						match = IsMajorSuperweaponBuildingType(pBld) && !pBld->ConstructionYard && !pBld->Refinery
							&& pBld->Factory == AbstractType::None && !pBld->IsBaseDefense;
						break;
					default:
						break;
					}

					if (match)
						matches.push_back(pBld);
				}

				// Fallback for Superweapon if strict filter found none (e.g. non-standard combat SW)
				if (matches.empty() && roleId == RoleBldSuperweapon)
				{
					for (auto const pBld : BuildingTypeClass::Array)
					{
						if (IsBuildableForHouseScenario(pHouse, pBld) && !pBld->Wall
							&& !pBld->ConstructionYard
							&& (!enforceFactionTree || factionTechTree.empty()
								|| (pBld->ArrayIndex >= 0
									&& static_cast<size_t>(pBld->ArrayIndex) < factionTechTree.size()
									&& factionTechTree[static_cast<size_t>(pBld->ArrayIndex)]))
							&& (IsMajorCombatSuperweaponIndex(pBld->SuperWeapon)
								|| IsMajorCombatSuperweaponIndex(pBld->SuperWeapon2)))
						{
							matches.push_back(pBld);
						}
					}
				}

				// Fallback for AT/AI defense if strict cost tier found none
				if (matches.empty() && (roleId == RoleBldDefenseAT || roleId == RoleBldDefenseAI))
				{
					for (auto const pBld : BuildingTypeClass::Array)
					{
						if (IsBuildableForHouseScenario(pHouse, pBld) && !pBld->Wall && pBld->IsBaseDefense
							&& pBld->PowersUpBuilding[0] == '\0'
							&& (!enforceFactionTree || factionTechTree.empty()
								|| (pBld->ArrayIndex >= 0
									&& static_cast<size_t>(pBld->ArrayIndex) < factionTechTree.size()
									&& factionTechTree[static_cast<size_t>(pBld->ArrayIndex)]))
							&& HasWeaponMatching(pBld, false, true, 0))
						{
							matches.push_back(pBld);
						}
					}
				}
			};

			collectBuildings(true);

			// Only relax faction-tree filter if this faction truly has no building of that role (e.g. Yuri/Soviet/CABAL Helipad)
			if (matches.empty() && !factionTechTree.empty() && roleId != RoleBldAirfield)
				collectBuildings(false);

			if (matches.empty())
				return nullptr;

			std::sort(matches.begin(), matches.end(), [](const BuildingTypeClass* pA, const BuildingTypeClass* pB)
			{
				if (pA->Cost != pB->Cost)
					return pA->Cost < pB->Cost;

				if (pA->Strength != pB->Strength)
					return pA->Strength < pB->Strength;

				return pA->ArrayIndex < pB->ArrayIndex;
			});

			return (roleId == RoleBldDefenseAT || roleId == RoleBldSuperweapon) ? matches.back() : matches.front();
		}

		CellStruct GetHouseHomeCell(HouseClass* pHouse) noexcept
		{
			if (!pHouse)
				return CellStruct::Empty;

			if (pHouse->ConYards.Count > 0 && pHouse->ConYards[0])
				return pHouse->ConYards[0]->GetMapCoords();

			if (pHouse->BaseSpawnCell != CellStruct::Empty
				&& MapClass::Instance.IsWithinUsableArea(pHouse->BaseSpawnCell, true))
			{
				return pHouse->BaseSpawnCell;
			}

			if (pHouse->BaseCenter != CellStruct::Empty
				&& MapClass::Instance.IsWithinUsableArea(pHouse->BaseCenter, true))
			{
				return pHouse->BaseCenter;
			}

			const int spawnPos = pHouse->GetSpawnPosition();

			if (spawnPos >= 0 && spawnPos < 8 && ScenarioClass::Instance)
			{
				const CellStruct wp = ScenarioClass::Instance->GetWaypointCoords(spawnPos);

				if (wp != CellStruct::Empty && MapClass::Instance.IsWithinUsableArea(wp, true))
					return wp;
			}

			const LTRBStruct bounds = MapClass::Instance.MapCoordBounds;
			return CellStruct {
				static_cast<short>((bounds.Left + bounds.Right) / 2),
				static_cast<short>((bounds.Top + bounds.Bottom) / 2)
			};
		}

		int GetShipyardWaterZoneForHouse(const HouseClass* pHouse) noexcept
		{
			if (!pHouse)
				return -1;

			for (auto const pBld : pHouse->Buildings)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || !pBld->Type->Naval)
					continue;

				const CellStruct bc = pBld->GetMapCoords();

				for (int r = 0; r <= 3; ++r)
				{
					for (int dy = -r; dy <= r; ++dy)
					{
						for (int dx = -r; dx <= r; ++dx)
						{
							if (r > 0 && std::abs(dx) != r && std::abs(dy) != r)
								continue;

							const CellStruct wc { static_cast<short>(bc.X + dx), static_cast<short>(bc.Y + dy) };

							if (!MapClass::Instance.CoordinatesLegal(wc))
								continue;

							const int wz = MapClass::Instance.GetMovementZoneType(wc, MovementZone::Water, false);

							if (wz > 1)
								return wz;
						}
					}
				}
			}

			return -1;
		}

		CellStruct FindNearestWaterCell(CellStruct center, const HouseClass* pHouse = nullptr) noexcept
		{
			if (center == CellStruct::Empty)
				return CellStruct::Empty;

			const int preferredWaterZone = GetShipyardWaterZoneForHouse(pHouse);
			CellStruct fallbackUsefulWater = CellStruct::Empty;

			if (MapClass::Instance.IsWithinUsableArea(center, true))
			{
				auto const pCenterCell = MapClass::Instance.TryGetCellAt(center);

				if (pCenterCell && pCenterCell->LandType == LandType::Water
					&& NeuralAIv1Muscles::IsUsefulWaterCellForV2(center))
				{
					if (preferredWaterZone <= 1
						|| MapClass::Instance.GetMovementZoneType(center, MovementZone::Water, false) == preferredWaterZone)
					{
						return center;
					}

					fallbackUsefulWater = center;
				}
			}

			for (int r = 2; r <= 96; r += 2)
			{
				for (int dy = -r; dy <= r; dy += 2)
				{
					for (int dx = -r; dx <= r; dx += 2)
					{
						if (std::abs(dx) != r && std::abs(dy) != r)
							continue;

						const CellStruct cand {
							static_cast<short>(center.X + dx),
							static_cast<short>(center.Y + dy)
						};

						if (!MapClass::Instance.IsWithinUsableArea(cand, true))
							continue;

						auto const pCell = MapClass::Instance.TryGetCellAt(cand);

						if (!pCell || pCell->LandType != LandType::Water)
							continue;

						if (!NeuralAIv1Muscles::IsUsefulWaterCellForV2(cand))
							continue;

						if (preferredWaterZone <= 1
							|| MapClass::Instance.GetMovementZoneType(cand, MovementZone::Water, false) == preferredWaterZone)
						{
							return cand;
						}

						if (fallbackUsefulWater == CellStruct::Empty)
							fallbackUsefulWater = cand;
					}
				}
			}

			return fallbackUsefulWater;
		}

		CellStruct ClampCellToGroundZone(CellStruct desired, CellStruct homeSelf, int homeZone) noexcept
		{
			if (homeZone <= 1)
				return desired;

			auto isUsableInZone = [&](CellStruct c) -> bool
			{
				if (!MapClass::Instance.IsWithinUsableArea(c, true))
					return false;

				auto const pCell = MapClass::Instance.TryGetCellAt(c);

				if (!pCell || pCell->LandType == LandType::Water || pCell->LandType == LandType::Rock
					|| pCell->GetBuilding())
				{
					return false;
				}

				return MapClass::Instance.GetMovementZoneType(c, MovementZone::Normal, false) == homeZone;
			};

			if (isUsableInZone(desired))
				return desired;

			// Step back toward homeSelf and probe locally so land anchors never strand armies on isolated cliffs/islands
			for (int step = 0; step <= 8; ++step)
			{
				const int32_t wHome = step;
				const int32_t wDes = 8 - step;
				const CellStruct base {
					static_cast<short>((static_cast<int32_t>(desired.X) * wDes + static_cast<int32_t>(homeSelf.X) * wHome) / 8),
					static_cast<short>((static_cast<int32_t>(desired.Y) * wDes + static_cast<int32_t>(homeSelf.Y) * wHome) / 8)
				};

				for (int r = 0; r <= 8; r += 2)
				{
					for (int dy = -r; dy <= r; dy += 2)
					{
						for (int dx = -r; dx <= r; dx += 2)
						{
							if (r > 0 && std::abs(dx) != r && std::abs(dy) != r)
								continue;

							const CellStruct cand {
								static_cast<short>(base.X + dx),
								static_cast<short>(base.Y + dy)
							};

							if (isUsableInZone(cand))
								return cand;
						}
					}
				}
			}

			return homeSelf;
		}

		CellStruct ResolveAnchorZoneCell(uint8_t anchorZone, int sideRole, CellStruct homeSelf, CellStruct homeEnemy,
			const HouseClass* pHouse = nullptr) noexcept
		{
			auto tryWaypoint = [](int wpIdx) -> CellStruct
			{
				if (!ScenarioClass::Instance || wpIdx < 0 || wpIdx >= 100)
					return CellStruct::Empty;

				const CellStruct wp = ScenarioClass::Instance->GetWaypointCoords(wpIdx);

				if (wp != CellStruct::Empty && MapClass::Instance.IsWithinUsableArea(wp, true))
					return wp;

				return CellStruct::Empty;
			};

			const int32_t dx = static_cast<int32_t>(homeEnemy.X) - static_cast<int32_t>(homeSelf.X);
			const int32_t dy = static_cast<int32_t>(homeEnemy.Y) - static_cast<int32_t>(homeSelf.Y);
			const int homeZone = MapClass::Instance.GetMovementZoneType(homeSelf, MovementZone::Normal, false);

			switch (anchorZone)
			{
			case 0: // HomeBase
				return homeSelf;

			case 1: // ForwardStaging
			{
				const CellStruct wp = tryWaypoint(sideRole == 0 ? 2 : 3);
				const CellStruct raw = (wp != CellStruct::Empty)
					? wp
					: CellStruct {
						static_cast<short>(homeSelf.X + (dx * 35) / 100),
						static_cast<short>(homeSelf.Y + (dy * 35) / 100)
					};
				return ClampCellToGroundZone(raw, homeSelf, homeZone);
			}

			case 2: // BridgeApproach
			{
				const CellStruct wp = tryWaypoint(sideRole == 0 ? 4 : 5);
				const CellStruct raw = (wp != CellStruct::Empty)
					? wp
					: CellStruct {
						static_cast<short>(homeSelf.X + (dx * 42) / 100),
						static_cast<short>(homeSelf.Y + (dy * 42) / 100)
					};
				return ClampCellToGroundZone(raw, homeSelf, homeZone);
			}

			case 3: // FlankA
			{
				const CellStruct wp = tryWaypoint(4);
				const CellStruct raw = (wp != CellStruct::Empty)
					? wp
					: CellStruct {
						static_cast<short>(homeSelf.X + dx / 2 - dy / 4),
						static_cast<short>(homeSelf.Y + dy / 2 + dx / 4)
					};
				return ClampCellToGroundZone(raw, homeSelf, homeZone);
			}

			case 4: // FlankB
			{
				const CellStruct wp = tryWaypoint(5);
				const CellStruct raw = (wp != CellStruct::Empty)
					? wp
					: CellStruct {
						static_cast<short>(homeSelf.X + dx / 2 + dy / 4),
						static_cast<short>(homeSelf.Y + dy / 2 - dx / 4)
					};
				return ClampCellToGroundZone(raw, homeSelf, homeZone);
			}

			case 5: // CoastWater
			{
				const CellStruct wc = FindNearestWaterCell(homeSelf, pHouse);
				return (wc != CellStruct::Empty) ? wc : homeSelf;
			}

			case 6: // CenterObjective
			{
				const CellStruct wp = tryWaypoint(6);

				if (wp != CellStruct::Empty)
					return wp;

				return CellStruct {
					static_cast<short>((static_cast<int32_t>(homeSelf.X) + static_cast<int32_t>(homeEnemy.X)) / 2),
					static_cast<short>((static_cast<int32_t>(homeSelf.Y) + static_cast<int32_t>(homeEnemy.Y)) / 2)
				};
			}

			case 7: // EnemyOutskirt
				return CellStruct {
					static_cast<short>(homeSelf.X + (dx * 76) / 100),
					static_cast<short>(homeSelf.Y + (dy * 76) / 100)
				};

			default:
				return homeSelf;
			}
		}

		bool CanPlaceBuildingFootprint(BuildingTypeClass* pBldType, HouseClass* pHouse, CellStruct topLeft,
			bool requireMargin) noexcept
		{
			if (!pBldType || !pHouse)
				return false;

			const int w = std::max<int>(1, pBldType->GetFoundationWidth());
			const int h = std::max<int>(1, pBldType->GetFoundationHeight(false));

			for (int dy = 0; dy < h; ++dy)
			{
				for (int dx = 0; dx < w; ++dx)
				{
					const CellStruct c {
						static_cast<short>(topLeft.X + dx),
						static_cast<short>(topLeft.Y + dy)
					};

					if (!MapClass::Instance.IsWithinUsableArea(c, true))
						return false;

					auto const pCell = MapClass::Instance.TryGetCellAt(c);

					if (!pCell || pCell->GetBuilding() || pCell->GetContent())
						return false;

					if (pBldType->Naval)
					{
						if (pCell->LandType != LandType::Water || !NeuralAIv1Muscles::IsUsefulWaterCellForV2(c))
							return false;
					}
					else
					{
						if (pCell->LandType == LandType::Water || pCell->LandType == LandType::Rock)
							return false;
					}
				}
			}

			if (requireMargin && !pBldType->Naval)
			{
				for (int dy = -1; dy <= h; ++dy)
				{
					for (int dx = -1; dx <= w; ++dx)
					{
						if (dx >= 0 && dx < w && dy >= 0 && dy < h)
							continue;

						const CellStruct mc {
							static_cast<short>(topLeft.X + dx),
							static_cast<short>(topLeft.Y + dy)
						};

						if (auto const pMargin = MapClass::Instance.TryGetCellAt(mc))
						{
							if (pMargin->GetBuilding())
								return false;
						}
					}
				}
			}

			auto const pOriginCell = MapClass::Instance.TryGetCellAt(topLeft);
			const SpeedType speed = (pBldType->SpeedType != SpeedType::None)
				? pBldType->SpeedType
				: (pBldType->Naval ? SpeedType::Float : SpeedType::Foot);
			return pOriginCell && pOriginCell->CanThisExistHere(speed, pBldType, pHouse);
		}

		CellStruct FindBuildingSpawnCell(HouseClass* pHouse, BuildingTypeClass* pBldType, CellStruct anchor) noexcept
		{
			if (pBldType->Naval)
			{
				anchor = FindNearestWaterCell(anchor, pHouse);

				if (anchor == CellStruct::Empty)
					return CellStruct::Empty;
			}

			// First pass keeps a 1-cell vehicle corridor around land buildings so MCVs/tanks never get boxed in
			if (!pBldType->Naval)
			{
				for (int r = 0; r <= 18; ++r)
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

							if (CanPlaceBuildingFootprint(pBldType, pHouse, cand, true))
								return cand;
						}
					}
				}
			}

			for (int r = 0; r <= 18; ++r)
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

						if (CanPlaceBuildingFootprint(pBldType, pHouse, cand, false))
							return cand;
					}
				}
			}

			return CellStruct::Empty;
		}

		void ApplySpawnVeterancyAndHealth(TechnoClass* pTechno, uint8_t vetLevel, uint8_t healthPct) noexcept
		{
			if (!pTechno)
				return;

			if (vetLevel == 1u)
				pTechno->Veterancy.SetVeteran(true);
			else if (vetLevel >= 2u)
				pTechno->Veterancy.SetElite(true);

			if (healthPct > 0u && healthPct < 100u)
			{
				auto const pType = pTechno->GetTechnoType();
				const int maxHp = pType ? std::max(1, pType->Strength) : std::max(1, pTechno->Health);
				pTechno->Health = std::max(1, (maxHp * static_cast<int>(healthPct)) / 100);
			}
		}

		bool CanParentAcceptScenarioUpgrade(const BuildingClass* pParent, const BuildingTypeClass* pUpgType) noexcept
		{
			if (!pParent || !pParent->IsAlive || pParent->InLimbo || !pParent->Type || !pUpgType)
				return false;

			bool matchesParent = (_stricmp(pParent->Type->ID, pUpgType->PowersUpBuilding) == 0);

			if (!matchesParent)
			{
				if (auto const pUpgExt = BuildingTypeExt::TryFetch(pUpgType))
				{
					for (auto const pAllowed : pUpgExt->PowersUp_Buildings)
					{
						if (pAllowed == pParent->Type)
						{
							matchesParent = true;
							break;
						}
					}
				}
			}

			if (!matchesParent)
				return false;

			if (pUpgType->PowersUpToLevel == -1)
				return pParent->UpgradeLevel < pParent->Type->Upgrades;

			return pUpgType->PowersUpToLevel > 0 && pUpgType->PowersUpToLevel <= 3 && pParent->UpgradeLevel == 0;
		}

		BuildingClass* SpawnBuildingAt(HouseClass* pHouse, BuildingTypeClass* pBldType, CellStruct anchor,
			uint8_t vetLevel, uint8_t healthPct) noexcept
		{
			if (!pHouse || !pBldType)
				return nullptr;

			// Support building-upgrade superweapons (e.g. GDI Ion Cannon plug TSGAPLUG3 on GAPLUG)
			if (pBldType->PowersUpBuilding[0] != '\0')
			{
				BuildingClass* pParent = nullptr;

				for (auto const pOwned : pHouse->Buildings)
				{
					if (pOwned && pOwned->Owner == pHouse && CanParentAcceptScenarioUpgrade(pOwned, pBldType))
					{
						pParent = pOwned;
						break;
					}
				}

				if (!pParent)
				{
					BuildingTypeClass* pParentType = BuildingTypeClass::Find(pBldType->PowersUpBuilding);

					if (!pParentType)
					{
						if (auto const pUpgExt = BuildingTypeExt::TryFetch(pBldType))
						{
							if (!pUpgExt->PowersUp_Buildings.empty())
								pParentType = pUpgExt->PowersUp_Buildings[0];
						}
					}

					if (pParentType)
						pParent = SpawnBuildingAt(pHouse, pParentType, anchor, 0u, 100u);
				}

				if (!pParent || !CanParentAcceptScenarioUpgrade(pParent, pBldType))
					return nullptr;

				auto const pUpg = static_cast<BuildingClass*>(pBldType->CreateObject(pHouse));

				if (!pUpg)
					return nullptr;

				const CellStruct parentCell = pParent->GetMapCoords();
				const CoordStruct parentCoord = (parentCell != CellStruct::Empty)
					? CoordStruct { (static_cast<int>(parentCell.X) << 8) + 128, (static_cast<int>(parentCell.Y) << 8) + 128, 0 }
					: pParent->GetCoords();
				++Unsorted::ScenarioInit;
				const bool attached = pUpg->Unlimbo(parentCoord, DirType::North);
				--Unsorted::ScenarioInit;

				if (!attached)
				{
					pUpg->UnInit();
					return nullptr;
				}

				ApplySpawnVeterancyAndHealth(pParent, vetLevel, healthPct);
				pHouse->RecheckTechTree = true;
				pHouse->RecheckPower = true;
				pHouse->RecheckRadar = true;
				return pParent;
			}

			const CellStruct cell = FindBuildingSpawnCell(pHouse, pBldType, anchor);

			if (cell == CellStruct::Empty)
				return nullptr;

			auto const pBld = static_cast<BuildingClass*>(pBldType->CreateObject(pHouse));

			if (!pBld)
				return nullptr;

			const CoordStruct coord { (static_cast<int>(cell.X) << 8) + 128, (static_cast<int>(cell.Y) << 8) + 128, 0 };
			++Unsorted::ScenarioInit;
			const bool placed = pBld->Unlimbo(coord, DirType::North);
			--Unsorted::ScenarioInit;

			if (!placed)
			{
				pBld->UnInit();
				return nullptr;
			}

			ApplySpawnVeterancyAndHealth(pBld, vetLevel, healthPct);
			pBld->DiscoveredBy(pHouse);
			pHouse->RecheckTechTree = true;
			pHouse->RecheckPower = true;
			pHouse->RecheckRadar = true;

			return pBld;
		}

		CellStruct FindPassableCellInGroundZone(CellStruct anchor, SpeedType speed, MovementZone mZone,
			int requiredZone, int minRadius, int maxRadius, bool allowOccupiedContent) noexcept
		{
			if (requiredZone <= 1)
				return CellStruct::Empty;

			for (int r = minRadius; r <= maxRadius; ++r)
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

						if (MapClass::Instance.GetMovementZoneType(cand, MovementZone::Normal, false) != requiredZone)
							continue;

						auto const pCandCell = MapClass::Instance.TryGetCellAt(cand);

						if (!pCandCell || pCandCell->GetBuilding())
							continue;

						if (!allowOccupiedContent && pCandCell->GetContent())
							continue;

						if (!pCandCell->IsClearToMove(speed, true, true, -1, mZone, -1, true))
							continue;

						return cand;
					}
				}
			}

			return CellStruct::Empty;
		}

		FootClass* SpawnFootAt(HouseClass* pHouse, TechnoTypeClass* pType, CellStruct anchor,
			CellStruct homeSelf, CellStruct enemyHome, int requiredGroundZone,
			uint8_t vetLevel, uint8_t healthPct, uint16_t flags) noexcept
		{
			if (!pHouse || !pType || pType->WhatAmI() == AbstractType::BuildingType)
				return nullptr;

			const bool isAir = (pType->WhatAmI() == AbstractType::AircraftType);
			const SpeedType speed = isAir ? SpeedType::Wheel : pType->SpeedType;
			const MovementZone mZone = isAir ? MovementZone::Normal : pType->MovementZone;

			if (pType->Naval)
			{
				anchor = FindNearestWaterCell(anchor, pHouse);

				if (anchor == CellStruct::Empty)
					return nullptr;
			}

			CellStruct targetCell = CellStruct::Empty;

			if (!isAir && !pType->Naval)
			{
				const int effectiveZone = (requiredGroundZone > 1)
					? requiredGroundZone
					: MapClass::Instance.GetMovementZoneType(anchor, MovementZone::Normal, false);

				// Keep MCVs on open perimeter ground (r=5..14), and lock all ground spawns to homeZone
				// so jitter near cliffs/rivers never strands land units in disconnected pockets (e.g. zone 10/7)
				if (effectiveZone > 1)
				{
					if (IsMcvUnitType(pType))
						targetCell = FindPassableCellInGroundZone(anchor, speed, mZone, effectiveZone, 5, 14, false);

					if (targetCell == CellStruct::Empty)
						targetCell = FindPassableCellInGroundZone(anchor, speed, mZone, effectiveZone, 0, 16, false);

					if (targetCell == CellStruct::Empty && homeSelf != CellStruct::Empty && homeSelf != anchor)
						targetCell = FindPassableCellInGroundZone(homeSelf, speed, mZone, effectiveZone, 2, 16, false);

					if (targetCell == CellStruct::Empty)
						targetCell = FindPassableCellInGroundZone(anchor, speed, mZone, effectiveZone, 0, 16, true);
				}
			}

			if (targetCell == CellStruct::Empty)
			{
				const int reqZone = (!isAir && !pType->Naval)
					? ((requiredGroundZone > 1)
						? requiredGroundZone
						: MapClass::Instance.GetMovementZoneType(anchor, MovementZone::Normal, false))
					: (pType->Naval
						? MapClass::Instance.GetMovementZoneType(anchor, MovementZone::Water, false)
						: -1);
				targetCell = MapClass::Instance.NearByLocation(
					anchor, speed, reqZone > 1 ? reqZone : -1, mZone, false, 1, 1, true, false, false, false, CellStruct::Empty, false, false);

				if (targetCell == CellStruct::Empty && (isAir || pType->Naval || requiredGroundZone <= 1))
				{
					targetCell = MapClass::Instance.NearByLocation(
						anchor, speed, -1, mZone, false, 1, 1, true, false, false, false, CellStruct::Empty, false, false);
				}
			}

			if (targetCell == CellStruct::Empty || !MapClass::Instance.IsWithinUsableArea(targetCell, true))
			{
				if (pType->Naval)
				{
					if (!MapClass::Instance.IsWithinUsableArea(anchor, true))
						return nullptr;

					targetCell = anchor;
				}
				else
				{
					targetCell = (!isAir && requiredGroundZone > 1 && homeSelf != CellStruct::Empty) ? homeSelf : anchor;
				}
			}

			auto const pCell = MapClass::Instance.TryGetCellAt(targetCell);

			if (!pCell)
				return nullptr;

			if (pType->Naval && pCell->LandType != LandType::Water)
				return nullptr;

			auto const pFoot = static_cast<FootClass*>(pType->CreateObject(pHouse));

			if (!pFoot)
				return nullptr;

			CoordStruct coord = pCell->GetCoordsWithBridge();

			if (isAir)
				coord.Z += 256;

			++Unsorted::ScenarioInit;
			const bool placed = pFoot->Unlimbo(coord, DirType::North);
			--Unsorted::ScenarioInit;

			if (!placed)
			{
				pFoot->UnInit();
				return nullptr;
			}

			ApplySpawnVeterancyAndHealth(pFoot, vetLevel, healthPct);

			if ((flags & SpawnFlagInitialAttackMove) != 0u)
			{
				if (pFoot->WhatAmI() == AbstractType::Aircraft)
				{
					BuildingClass* pBestEnemyBld = nullptr;
					int bestDist = INT32_MAX;
					const CellStruct refGoal = (enemyHome != CellStruct::Empty) ? enemyHome : pFoot->GetMapCoords();

					for (auto const pBld : BuildingClass::Array)
					{
						if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Owner || !pBld->Type
							|| pBld->Type->Wall || pBld->Type->Insignificant || pBld->Type->InvisibleInGame
							|| pBld->Owner == pHouse || pBld->Owner->IsNeutral() || pHouse->IsAlliedWith(pBld->Owner))
						{
							continue;
						}

						const CellStruct bc = pBld->GetMapCoords();
						const int d = std::abs(static_cast<int>(bc.X) - static_cast<int>(refGoal.X))
							+ std::abs(static_cast<int>(bc.Y) - static_cast<int>(refGoal.Y));

						if (d < bestDist)
						{
							bestDist = d;
							pBestEnemyBld = pBld;
						}
					}

					if (pBestEnemyBld)
						NeuralAIv1Muscles::OrderAircraftAttack(static_cast<AircraftClass*>(pFoot), pBestEnemyBld);
					else
						pFoot->QueueMission(Mission::Hunt, false);
				}
				else if (enemyHome != CellStruct::Empty)
				{
					if (auto const pEnemyCell = MapClass::Instance.TryGetCellAt(enemyHome))
						NeuralAIv1Muscles::OrderFootToAttackMove(pFoot, pEnemyCell);
					else
						pFoot->QueueMission(Mission::Hunt, false);
				}
				else
				{
					pFoot->QueueMission(Mission::Hunt, false);
				}
			}
			else if ((flags & SpawnFlagDeployedOrGarrisoned) != 0u)
			{
				pFoot->QueueMission(Mission::Unload, false);
			}
			else if (IsHarvesterOnlyType(pType))
			{
				pFoot->QueueMission(Mission::Harvest, false);
			}
			else
			{
				pFoot->QueueMission(Mission::Area_Guard, false);
			}

			return pFoot;
		}

		void SetHouseStartingCredits(HouseClass* pHouse, int32_t baseCredits, int32_t jitterPct, ScenarioRng& rng) noexcept
		{
			if (!pHouse)
				return;

			int32_t target = baseCredits;

			if (jitterPct > 0)
			{
				const int32_t delta = (baseCredits * std::min<int32_t>(jitterPct, 50)) / 100;
				target = std::max<int32_t>(500, baseCredits + rng.Range(-delta, delta));
			}

			const int32_t current = pHouse->Available_Money();
			pHouse->TransactMoney(target - current);
		}

		int32_t ComputeHouseNetWorthInt(const HouseClass* pHouse) noexcept
		{
			if (!pHouse)
				return 0;

			const int32_t rawCash = std::max<int32_t>(0, static_cast<int32_t>(pHouse->Available_Money()));
			int32_t total = (rawCash <= 1500)
				? rawCash
				: static_cast<int32_t>(1500LL + (static_cast<int64_t>(rawCash - 1500) * 4LL) / 10LL);

			for (auto const pTechno : TechnoClass::Array)
			{
				if (!pTechno || !pTechno->IsAlive || (pTechno->InLimbo && !pTechno->Transporter) || pTechno->Owner != pHouse)
					continue;

				auto const pType = pTechno->GetTechnoType();

				if (pType && pType->Cost > 0)
				{
					int32_t technoVal = pType->Cost;

					if (pTechno->WhatAmI() == AbstractType::Building)
					{
						auto const pBT = static_cast<const BuildingTypeClass*>(pType);

						if (pBT->FreeUnit && pBT->FreeUnit->Cost > 0)
							technoVal = std::max<int32_t>(0, pType->Cost - pBT->FreeUnit->Cost);
					}

					total += technoVal;
				}
			}

			for (auto const pFac : FactoryClass::Array)
			{
				if (!pFac || pFac->Owner != pHouse || !pFac->Object || !pFac->Object->InLimbo)
					continue;

				auto const pType = pFac->Object->GetTechnoType();

				if (!pType)
					continue;

				const int32_t totalCost = (pFac->OriginalBalance > 0)
					? static_cast<int32_t>(pFac->OriginalBalance)
					: std::max<int32_t>(0, pType->GetActualCost(pFac->Owner));

				if (totalCost > 0)
					total += std::clamp<int32_t>(totalCost - pFac->Balance, 0, totalCost);
			}

			return total;
		}

		bool IsSlaveMinerBuildingType(const BuildingTypeClass* pBld) noexcept
		{
			return pBld && (pBld->Enslaves != nullptr || pBld->ResourceGatherer);
		}

		int CountHouseHarvestersAndMiners(const HouseClass* pHouse) noexcept
		{
			if (!pHouse)
				return 0;

			int count = 0;

			for (auto const pUnit : UnitClass::Array)
			{
				if (pUnit && pUnit->IsAlive && !pUnit->InLimbo && pUnit->Owner == pHouse
					&& pUnit->Type && IsHarvesterOnlyType(pUnit->Type))
				{
					count++;
				}
			}

			for (auto const pBld : pHouse->Buildings)
			{
				if (pBld && pBld->IsAlive && !pBld->InLimbo && pBld->Type && IsSlaveMinerBuildingType(pBld->Type))
					count++;
			}

			return count;
		}

		int32_t GetCoastalInfraWeight(const BuildingClass* pBld) noexcept
		{
			if (!pBld || !pBld->Type)
				return 0;

			const bool isShipyard = pBld->Type->Factory == AbstractType::UnitType && pBld->Type->Naval;
			const bool isRef = pBld->Type->Refinery || pBld->Type->ResourceDestination;

			if (!isShipyard && !isRef)
				return 0;

			return isShipyard ? 2000 : 1200;
		}

		int32_t CountHouseCoastalInfraValue(const HouseClass* pHouse) noexcept
		{
			if (!pHouse)
				return 0;

			int32_t val = 0;

			for (auto const pBld : pHouse->Buildings)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type)
					continue;

				const int32_t weight = GetCoastalInfraWeight(pBld);

				if (weight <= 0)
					continue;

				const int maxHp = std::max(1, pBld->Type->Strength);
				const int hp = std::clamp(pBld->Health, 0, maxHp);
				val += static_cast<int32_t>((static_cast<int64_t>(weight) * hp) / maxHp);
			}

			return val;
		}

		int32_t CountHouseNavalFleetValue(const HouseClass* pHouse) noexcept
		{
			if (!pHouse)
				return 0;

			int32_t val = 0;

			for (auto const pUnit : UnitClass::Array)
			{
				if (!pUnit || !pUnit->IsAlive || pUnit->InLimbo || pUnit->Owner != pHouse || !pUnit->Type || !pUnit->Type->Naval)
					continue;

				const int maxHp = std::max(1, pUnit->Type->Strength);
				const int hp = std::clamp(pUnit->Health, 0, maxHp);
				const int cost = std::max(200, pUnit->Type->Cost);
				val += static_cast<int32_t>((static_cast<int64_t>(cost) * hp) / maxHp);
			}

			return val;
		}

		int ManhattanDistCells(CellStruct a, CellStruct b) noexcept
		{
			return std::abs(static_cast<int>(a.X) - static_cast<int>(b.X))
				+ std::abs(static_cast<int>(a.Y) - static_cast<int>(b.Y));
		}

		int32_t GetKeyInfraWeight(const BuildingClass* pBld) noexcept
		{
			if (!pBld || !pBld->Type || pBld->Type->Wall)
				return 0;

			const bool hasMajorSw = BuildingHasMajorSuperweapon(pBld);
			const bool isKey = pBld->Type->ConstructionYard
				|| pBld->Type->Refinery
				|| pBld->Type->ResourceDestination
				|| pBld->Type->PowerBonus > pBld->Type->PowerDrain
				|| pBld->Type->Factory != AbstractType::None
				|| hasMajorSw
				|| pBld->Type->Radar
				|| (pBld->Type->TechLevel >= 5 && pBld->Type->Cost >= 1500);

			if (!isKey)
				return 0;

			return hasMajorSw ? 3500
				: (pBld->Type->ConstructionYard ? 3000 : std::max(600, pBld->Type->Cost));
		}

		int32_t CountHouseKeyInfraValue(const HouseClass* pHouse) noexcept
		{
			if (!pHouse)
				return 0;

			int32_t val = 0;

			for (auto const pBld : pHouse->Buildings)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || pBld->Type->Wall)
					continue;

				const int32_t baseW = GetKeyInfraWeight(pBld);

				if (baseW <= 0)
					continue;

				const int maxHp = std::max(1, pBld->Type->Strength);
				const int hp = std::clamp(pBld->Health, 0, maxHp);
				val += static_cast<int32_t>((static_cast<int64_t>(baseW) * hp) / maxHp);
			}

			return val;
		}

		int CountHouseSuperweaponBuildings(const HouseClass* pHouse) noexcept
		{
			if (!pHouse)
				return 0;

			int count = 0;

			for (auto const pBld : pHouse->Buildings)
			{
				if (pBld && pBld->IsAlive && !pBld->InLimbo && BuildingHasMajorSuperweapon(pBld))
					count++;
			}

			return count;
		}

		int CountHouseRefineries(const HouseClass* pHouse) noexcept
		{
			if (!pHouse)
				return 0;

			int count = 0;

			for (auto const pBld : pHouse->Buildings)
			{
				if (pBld && pBld->IsAlive && !pBld->InLimbo && pBld->Type
					&& (pBld->Type->Refinery || pBld->Type->ResourceDestination))
				{
					count++;
				}
			}

			return count;
		}

		int32_t ComputeHouseAliveBldVal(const HouseClass* pHouse, bool scaleByHp) noexcept
		{
			if (!pHouse)
				return 0;

			int32_t val = 0;

			for (auto const pBld : pHouse->Buildings)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type
					|| pBld->Type->Wall || pBld->Type->Insignificant || pBld->Type->InvisibleInGame)
				{
					continue;
				}

				const int32_t base = std::max(300, pBld->Type->Cost);

				if (scaleByHp)
				{
					const int maxHp = std::max(1, pBld->Type->Strength);
					const int hp = std::clamp(pBld->Health, 0, maxHp);
					val += static_cast<int32_t>((static_cast<int64_t>(base) * hp) / maxHp);
				}
				else
				{
					val += base;
				}
			}

			return val;
		}

		int32_t ComputeHouseLiveDamagedVal(const HouseClass* pHouse, bool buildings) noexcept
		{
			if (!pHouse)
				return 0;

			int32_t dmg = 0;

			if (buildings)
			{
				for (auto const pBld : pHouse->Buildings)
				{
					if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type
						|| pBld->Type->Wall || pBld->Type->Insignificant || pBld->Type->InvisibleInGame)
					{
						continue;
					}

					const int maxHp = std::max(1, pBld->Type->Strength);
					const int hp = std::clamp(pBld->Health, 0, maxHp);

					if (hp < maxHp)
					{
						const int32_t base = std::max(300, pBld->Type->Cost);
						dmg += static_cast<int32_t>((static_cast<int64_t>(base) * (maxHp - hp)) / maxHp);
					}
				}
			}
			else
			{
				for (auto const pTechno : TechnoClass::Array)
				{
					if (!pTechno || !pTechno->IsAlive || pTechno->InLimbo || pTechno->Owner != pHouse
						|| pTechno->WhatAmI() == AbstractType::Building)
					{
						continue;
					}

					auto const pType = pTechno->GetTechnoType();

					if (!pType || pType->Slaved || pTechno->SlaveOwner != nullptr)
						continue;

					const int maxHp = std::max(1, pType->Strength);
					const int hp = std::clamp(pTechno->Health, 0, maxHp);

					if (hp < maxHp)
					{
						const int32_t base = std::max(100, pType->Cost);
						dmg += static_cast<int32_t>((static_cast<int64_t>(base) * (maxHp - hp)) / maxHp);
					}
				}
			}

			return dmg;
		}

		int32_t ComputeHouseAliveCombatVal(const HouseClass* pHouse) noexcept
		{
			if (!pHouse)
				return 0;

			int32_t val = 0;

			for (auto const pTechno : TechnoClass::Array)
			{
				if (!pTechno || !pTechno->IsAlive || (pTechno->InLimbo && !pTechno->Transporter)
					|| pTechno->Owner != pHouse || pTechno->WhatAmI() == AbstractType::Building)
				{
					continue;
				}

				auto const pType = pTechno->GetTechnoType();

				if (!pType || pType->Slaved || pTechno->SlaveOwner != nullptr || IsEconomyUnitType(pType))
					continue;

				val += std::max(100, pType->Cost);
			}

			return val;
		}

		// Compares each side's net worth relative to its Frame-1 starting net worth so unequal starting
		// rosters begin at exact 32768 (50/50) rather than handing a free objective lead to the richer side.
		int32_t ComputeNormalizedNwShareQ16(int32_t nwA, int32_t initNwA, int32_t nwB, int32_t initNwB) noexcept
		{
			const int64_t rA = (static_cast<int64_t>(std::max<int32_t>(0, nwA)) * 4096LL)
				/ std::max<int32_t>(1, initNwA);
			const int64_t rB = (static_cast<int64_t>(std::max<int32_t>(0, nwB)) * 4096LL)
				/ std::max<int32_t>(1, initNwB);
			const int64_t sum = rA + rB;

			if (sum <= 0LL)
				return 32768;

			return std::clamp<int32_t>(static_cast<int32_t>((rA * 65536LL) / sum), 0, 65536);
		}

		int CountHouseAmphibOrAirTransports(const HouseClass* pHouse) noexcept
		{
			if (!pHouse)
				return 0;

			int count = 0;

			for (auto const pFoot : FootClass::Array)
			{
				if (!pFoot || !pFoot->IsAlive || pFoot->InLimbo || pFoot->Owner != pHouse)
					continue;

				auto const pType = pFoot->GetTechnoType();

				if (!pType)
					continue;

				const bool isAirCarryall = pType->WhatAmI() == AbstractType::AircraftType
					&& static_cast<const AircraftTypeClass*>(pType)->Carryall;
				const bool waterCapable = pType->WhatAmI() == AbstractType::AircraftType
					|| pType->Naval
					|| pType->SpeedType == SpeedType::Hover
					|| pType->SpeedType == SpeedType::Amphibious
					|| pType->MovementZone == MovementZone::Amphibious
					|| pType->MovementZone == MovementZone::AmphibiousCrusher
					|| pType->MovementZone == MovementZone::AmphibiousDestroyer
					|| pType->MovementZone == MovementZone::Fly;

				if (isAirCarryall || (!pType->OpenTopped && pType->Passengers >= 3 && waterCapable))
					count++;
			}

			return count;
		}

		int CountHouseUndeployedMcvs(const HouseClass* pHouse) noexcept
		{
			if (!pHouse)
				return 0;

			int count = 0;

			for (auto const pUnit : UnitClass::Array)
			{
				if (pUnit && pUnit->IsAlive && (!pUnit->InLimbo || pUnit->Transporter)
					&& pUnit->Owner == pHouse && pUnit->Type && IsMcvUnitType(pUnit->Type))
				{
					count++;
				}
			}

			return count;
		}

		bool IsHouseSensorDetectingTechno(const HouseClass* pHouse, const TechnoClass* pTarget) noexcept
		{
			if (!pHouse || !pTarget || pHouse->ArrayIndex < 0 || pHouse->ArrayIndex >= 0x18)
				return false;

			auto const pCell = MapClass::Instance.TryGetCellAt(pTarget->GetMapCoords());

			if (!pCell)
				return false;

			const unsigned int hIdx = static_cast<unsigned int>(pHouse->ArrayIndex);
			return pCell->Sensors_InclHouse(hIdx) || pCell->DisguiseSensors_InclHouse(hIdx);
		}

		void RecordDetectedStealthUid(DWORD uid) noexcept
		{
			if (std::find(ScenarioState.DetectedStealthUids.begin(), ScenarioState.DetectedStealthUids.end(), uid)
				== ScenarioState.DetectedStealthUids.end())
			{
				ScenarioState.DetectedStealthUids.push_back(uid);
			}
		}

		void AppendBuiltinScenarioEntries(uint16_t scenarioId, std::vector<V2ScenarioSpawnEntry>& outEntries,
			int32_t& outCreditsA, int32_t& outCreditsB) noexcept
		{
			auto push = [&](uint8_t side, uint8_t role, uint8_t count, uint8_t zone, uint16_t flags = 0u)
			{
				V2ScenarioSpawnEntry e {};
				e.SideSlot = side;
				e.RoleId = role;
				e.Count = count;
				e.AnchorZone = zone;
				e.HealthPct = 100u;
				e.Flags = flags;
				outEntries.push_back(e);
			};

			outCreditsA = 4500;
			outCreditsB = 4500;

			switch (scenarioId)
			{
			case 1: // S01: Rush Defense
				outCreditsA = 3500;
				outCreditsB = 2500;
				push(0, RoleBldPower, 1, 0);
				push(0, RoleBldRefinery, 1, 0);
				push(0, RoleBldBarracks, 1, 0);
				push(0, static_cast<uint8_t>(V2RoleId::HarvesterMCV), 1, 0);
				push(0, static_cast<uint8_t>(V2RoleId::MBT), 2, 0);
				push(0, static_cast<uint8_t>(V2RoleId::InfantryGarrison), 2, 0);
				push(1, RoleBldPower, 1, 0);
				push(1, RoleBldWarFactory, 1, 0);
				push(1, static_cast<uint8_t>(V2RoleId::RaiderFast), 4, 1, SpawnFlagInitialAttackMove);
				push(1, static_cast<uint8_t>(V2RoleId::MBT), 3, 1, SpawnFlagInitialAttackMove);
				push(1, static_cast<uint8_t>(V2RoleId::InfantryGarrison), 5, 1, SpawnFlagInitialAttackMove);
				break;

			case 2: // S02: Bridge Breach & Hold
				outCreditsA = 5000;
				outCreditsB = 5000;
				for (uint8_t s = 0; s < 2; ++s)
				{
					push(s, RoleBldPower, 2, 0);
					push(s, RoleBldRefinery, 1, 0);
					push(s, RoleBldBarracks, 1, 0);
					push(s, RoleBldWarFactory, 1, 0);
					push(s, RoleBldRadar, 1, 0);
					push(s, static_cast<uint8_t>(V2RoleId::MBT), 6, 2);
					push(s, static_cast<uint8_t>(V2RoleId::SpecOpsEngSpy), 2, 2);
					push(s, static_cast<uint8_t>(V2RoleId::InfantryGarrison), 4, 2);
				}
				break;

			case 3: // S03: Artillery vs Static Defenses
				outCreditsA = 4500;
				outCreditsB = 4000;
				push(0, RoleBldPower, 1, 0);
				push(0, RoleBldWarFactory, 1, 0);
				push(0, static_cast<uint8_t>(V2RoleId::MBT), 5, 1);
				push(0, static_cast<uint8_t>(V2RoleId::ArtillerySiege), 4, 1);
				push(0, static_cast<uint8_t>(V2RoleId::AntiAir), 2, 1);
				push(1, RoleBldPower, 3, 0);
				push(1, RoleBldWarFactory, 1, 0);
				push(1, RoleBldRepairDepot, 1, 0);
				push(1, RoleBldDefenseAT, 3, 1);
				push(1, RoleBldDefenseAI, 2, 1);
				push(1, static_cast<uint8_t>(V2RoleId::MBT), 3, 0);
				break;

			case 4: // S04: Anti-Air Counter
				outCreditsA = 5500;
				outCreditsB = 4500;
				push(0, RoleBldPower, 2, 0);
				push(0, RoleBldRefinery, 1, 0);
				push(0, RoleBldBarracks, 1, 0);
				push(0, RoleBldWarFactory, 1, 0);
				push(0, static_cast<uint8_t>(V2RoleId::MBT), 4, 0);
				push(1, RoleBldPower, 2, 0);
				push(1, RoleBldRefinery, 1, 0);
				push(1, RoleBldAirfield, 2, 0);
				push(1, static_cast<uint8_t>(V2RoleId::AirStrike), 5, 0, SpawnFlagInitialAttackMove);
				push(1, static_cast<uint8_t>(V2RoleId::RaiderFast), 2, 1);
				break;

			case 5: // S05: Amphibious Island Landing
				outCreditsA = 6000;
				outCreditsB = 4500;
				push(0, RoleBldPower, 2, 0);
				push(0, RoleBldRefinery, 1, 0);
				push(0, RoleBldBarracks, 1, 0);
				push(0, RoleBldWarFactory, 1, 0);
				push(0, RoleBldShipyard, 1, 5);
				push(0, static_cast<uint8_t>(V2RoleId::TransportCarryall), 3, 5);
				push(0, static_cast<uint8_t>(V2RoleId::MBT), 5, 0);
				push(0, static_cast<uint8_t>(V2RoleId::InfantryGarrison), 3, 0);
				push(1, RoleBldPower, 2, 0);
				push(1, RoleBldRefinery, 1, 0);
				push(1, RoleBldDefenseAT, 2, 1);
				push(1, static_cast<uint8_t>(V2RoleId::InfantryGarrison), 4, 0);
				break;

			case 6: // S06: Harvester Harassment
				outCreditsA = 3000;
				outCreditsB = 3000;
				for (uint8_t s = 0; s < 2; ++s)
				{
					push(s, RoleBldPower, 2, 0);
					push(s, RoleBldRefinery, 2, 0);
					push(s, RoleBldWarFactory, 1, 0);
					push(s, static_cast<uint8_t>(V2RoleId::HarvesterMCV), 3, 0);
					push(s, static_cast<uint8_t>(V2RoleId::RaiderFast), 6, 1);
					push(s, static_cast<uint8_t>(V2RoleId::MBT), 4, 0);
				}
				break;

			case 7: // S07: Tech Building Capture & Defense
				outCreditsA = 4000;
				outCreditsB = 4000;
				for (uint8_t s = 0; s < 2; ++s)
				{
					push(s, RoleBldPower, 2, 0);
					push(s, RoleBldRefinery, 1, 0);
					push(s, RoleBldBarracks, 1, 0);
					push(s, RoleBldWarFactory, 1, 0);
					push(s, static_cast<uint8_t>(V2RoleId::SpecOpsEngSpy), 2, 1);
					push(s, static_cast<uint8_t>(V2RoleId::TransportCarryall), 2, 1);
					push(s, static_cast<uint8_t>(V2RoleId::MBT), 3, 1);
					push(s, static_cast<uint8_t>(V2RoleId::InfantryGarrison), 2, 1);
				}
				break;

			case 8: // S08: Naval Coastal Siege
				outCreditsA = 7000;
				outCreditsB = 7000;
				for (uint8_t s = 0; s < 2; ++s)
				{
					push(s, RoleBldPower, 2, 0);
					push(s, RoleBldRefinery, 2, 0);
					push(s, RoleBldShipyard, 1, 5);
					push(s, static_cast<uint8_t>(V2RoleId::NavalSurface), 3, 5);
					push(s, static_cast<uint8_t>(V2RoleId::NavalSiege), 2, 5);
					push(s, static_cast<uint8_t>(V2RoleId::SubASW), 2, 5);
				}
				break;

			case 9: // S09: Stealth & Detector Counter
				outCreditsA = 4500;
				outCreditsB = 4000;
				push(0, RoleBldPower, 2, 0);
				push(0, RoleBldRefinery, 1, 0);
				push(0, RoleBldBarracks, 1, 0);
				push(0, RoleBldWarFactory, 1, 0);
				push(0, static_cast<uint8_t>(V2RoleId::MBT), 5, 0);
				push(1, RoleBldPower, 2, 0);
				push(1, RoleBldRefinery, 1, 0);
				push(1, RoleBldWarFactory, 1, 0);
				push(1, static_cast<uint8_t>(V2RoleId::RaiderFast), 5, 1, SpawnFlagInitialAttackMove);
				push(1, static_cast<uint8_t>(V2RoleId::SpecOpsEngSpy), 2, 1, SpawnFlagInitialAttackMove);
				break;

			case 10: // S10: Economy Under Multi-Angle Raid
				outCreditsA = 2500;
				outCreditsB = 3500;
				push(0, RoleBldPower, 2, 0);
				push(0, RoleBldRefinery, 2, 0);
				push(0, RoleBldWarFactory, 1, 0);
				push(0, static_cast<uint8_t>(V2RoleId::HarvesterMCV), 4, 0);
				push(0, static_cast<uint8_t>(V2RoleId::MBT), 4, 0);
				push(0, static_cast<uint8_t>(V2RoleId::AntiInfantry), 2, 0);
				push(1, RoleBldPower, 1, 0);
				push(1, RoleBldWarFactory, 1, 0);
				push(1, static_cast<uint8_t>(V2RoleId::RaiderFast), 4, 3, SpawnFlagInitialAttackMove);
				push(1, static_cast<uint8_t>(V2RoleId::RaiderFast), 4, 4, SpawnFlagInitialAttackMove);
				break;

			case 11: // S11: Multi-Front Pincer
				outCreditsA = 5000;
				outCreditsB = 5000;
				push(0, RoleBldPower, 2, 0);
				push(0, RoleBldRefinery, 1, 0);
				push(0, RoleBldWarFactory, 1, 0);
				push(0, static_cast<uint8_t>(V2RoleId::MBT), 5, 3);
				push(0, static_cast<uint8_t>(V2RoleId::ArtillerySiege), 2, 3);
				push(0, static_cast<uint8_t>(V2RoleId::MBT), 5, 4);
				push(0, static_cast<uint8_t>(V2RoleId::RaiderFast), 4, 4);
				push(0, static_cast<uint8_t>(V2RoleId::ArtillerySiege), 2, 4);
				push(1, RoleBldPower, 2, 0);
				push(1, RoleBldRefinery, 1, 0);
				push(1, RoleBldWarFactory, 1, 0);
				push(1, RoleBldDefenseAT, 3, 2);
				push(1, static_cast<uint8_t>(V2RoleId::MBT), 10, 2);
				break;

			case 12: // S12: Comeback From Behind
				outCreditsA = 4000;
				outCreditsB = 6000;
				push(0, RoleBldPower, 1, 0);
				push(0, RoleBldRefinery, 1, 0);
				push(0, RoleBldWarFactory, 1, 0);
				push(0, static_cast<uint8_t>(V2RoleId::MBT), 3, 0);
				push(0, static_cast<uint8_t>(V2RoleId::RaiderFast), 1, 0);
				push(1, RoleBldPower, 2, 0);
				push(1, RoleBldRefinery, 2, 0);
				push(1, RoleBldBarracks, 1, 0);
				push(1, RoleBldWarFactory, 1, 0);
				push(1, static_cast<uint8_t>(V2RoleId::MBT), 6, 1);
				push(1, static_cast<uint8_t>(V2RoleId::RaiderFast), 3, 3);
				break;

			case 13: // S13: Mirror Skirmish (Fast Full-Cycle)
				outCreditsA = 10000;
				outCreditsB = 10000;
				push(0, static_cast<uint8_t>(V2RoleId::RaiderFast), 2, 0);
				push(1, static_cast<uint8_t>(V2RoleId::RaiderFast), 2, 0);
				break;

			case 14: // S14: Urban Stronghold & Clearing
				outCreditsA = 4500;
				outCreditsB = 4500;
				for (uint8_t s = 0; s < 2; ++s)
				{
					push(s, RoleBldPower, 2, 0);
					push(s, RoleBldRefinery, 1, 0);
					push(s, RoleBldBarracks, 1, 0);
					push(s, RoleBldWarFactory, 1, 0);
					push(s, static_cast<uint8_t>(V2RoleId::InfantryGarrison), 10, 1);
					push(s, static_cast<uint8_t>(V2RoleId::MBT), 4, 1);
					push(s, static_cast<uint8_t>(V2RoleId::ArtillerySiege), 2, 1);
				}
				break;

			case 15: // S15: Multi-Field Ore & MCV Expansion
				outCreditsA = 5500;
				outCreditsB = 5500;
				for (uint8_t s = 0; s < 2; ++s)
				{
					push(s, RoleBldConYard, 1, 0);
					push(s, RoleBldPower, 2, 0);
					push(s, RoleBldRefinery, 1, 0);
					push(s, RoleBldBarracks, 1, 0);
					push(s, RoleBldWarFactory, 1, 0);
					push(s, static_cast<uint8_t>(V2RoleId::HarvesterMCV), 1, 0, SpawnFlagPreferMcv);
					push(s, static_cast<uint8_t>(V2RoleId::HarvesterMCV), 2, 0);
					push(s, static_cast<uint8_t>(V2RoleId::MBT), 3, 1);
					push(s, static_cast<uint8_t>(V2RoleId::RaiderFast), 2, 1);
				}
				break;

			case 16: // S16: Forward Outpost & Offensive Base-Crawling
				outCreditsA = 5500;
				outCreditsB = 5500;
				for (uint8_t s = 0; s < 2; ++s)
				{
					push(s, RoleBldConYard, 1, 0);
					push(s, RoleBldPower, 3, 0);
					push(s, RoleBldRefinery, 2, 0);
					push(s, RoleBldBarracks, 1, 0);
					push(s, RoleBldWarFactory, 1, 0);

					if (s == 0u)
						push(0, static_cast<uint8_t>(V2RoleId::HarvesterMCV), 1, 1, SpawnFlagPreferMcv);
					else
						push(1, RoleBldDefenseAT, 2, 1);

					push(s, static_cast<uint8_t>(V2RoleId::MBT), 5, 1);
					push(s, static_cast<uint8_t>(V2RoleId::InfantryGarrison), 4, 1);
				}
				break;

			case 17: // S17: Superweapon Race & Counter-Snipe
				outCreditsA = 7000;
				outCreditsB = 7000;
				for (uint8_t s = 0; s < 2; ++s)
				{
					push(s, RoleBldConYard, 1, 0);
					push(s, RoleBldPower, 6, 0);
					push(s, RoleBldRefinery, 2, 0);
					push(s, RoleBldBarracks, 1, 0);
					push(s, RoleBldWarFactory, 1, 0);
					push(s, RoleBldRadar, 1, 0);
					push(s, RoleBldTechLab, 1, 0);
					push(s, RoleBldSuperweapon, 1, 0);
					push(s, static_cast<uint8_t>(V2RoleId::MBT), 5, 1);
					push(s, static_cast<uint8_t>(V2RoleId::ArtillerySiege), 2, 1);
					push(s, static_cast<uint8_t>(V2RoleId::AntiAir), 2, 0);
				}
				break;

			case 18: // S18: Spy Infiltration & Spec-Ops Sabotage
				outCreditsA = 4500;
				outCreditsB = 4500;
				for (uint8_t s = 0; s < 2; ++s)
				{
					push(s, RoleBldConYard, 1, 0);
					push(s, RoleBldPower, 3, 0);
					push(s, RoleBldRefinery, 2, 0);
					push(s, RoleBldBarracks, 1, 0);
					push(s, RoleBldWarFactory, 1, 0);
					push(s, RoleBldRadar, 1, 0);
					push(s, RoleBldTechLab, 1, 0);
					push(s, static_cast<uint8_t>(V2RoleId::SpecOpsEngSpy), 2, 1, SpawnFlagPreferSpy);

					if (s == 0u)
					{
						push(0, static_cast<uint8_t>(V2RoleId::SpecOpsEngSpy), 2, 1);
						push(0, static_cast<uint8_t>(V2RoleId::TransportCarryall), 1, 1);
					}
					else
					{
						push(1, RoleBldDefenseAI, 2, 0);
					}

					push(s, static_cast<uint8_t>(V2RoleId::MBT), 4, 1);
				}
				break;

			case 19: // S19: Air Strike & Backdoor Drop Offense
				outCreditsA = 5000;
				outCreditsB = 5000;
				push(0, RoleBldConYard, 1, 0);
				push(0, RoleBldPower, 3, 0);
				push(0, RoleBldRefinery, 2, 0);
				push(0, RoleBldBarracks, 1, 0);
				push(0, RoleBldWarFactory, 1, 0);
				push(0, RoleBldAirfield, 2, 0);
				push(0, static_cast<uint8_t>(V2RoleId::AirStrike), 5, 0);
				push(0, static_cast<uint8_t>(V2RoleId::TransportCarryall), 2, 0);
				push(0, static_cast<uint8_t>(V2RoleId::MBT), 3, 1);
				push(0, static_cast<uint8_t>(V2RoleId::InfantryGarrison), 4, 0);
				push(1, RoleBldConYard, 1, 0);
				push(1, RoleBldPower, 3, 0);
				push(1, RoleBldRefinery, 2, 0);
				push(1, RoleBldBarracks, 1, 0);
				push(1, RoleBldWarFactory, 1, 0);
				push(1, RoleBldDefenseAT, 2, 2);
				push(1, RoleBldDefenseAA, 1, 0);
				push(1, static_cast<uint8_t>(V2RoleId::MBT), 5, 2);
				push(1, static_cast<uint8_t>(V2RoleId::AntiAir), 1, 0);
				break;

			case 20: // S20: Blackout & ConYard Emergency Recovery
				outCreditsA = 4500;
				outCreditsB = 4500;
				push(0, RoleBldRefinery, 1, 0);
				push(0, RoleBldBarracks, 1, 0);
				push(0, RoleBldWarFactory, 1, 0);
				push(0, static_cast<uint8_t>(V2RoleId::HarvesterMCV), 1, 0, SpawnFlagPreferMcv);
				push(0, static_cast<uint8_t>(V2RoleId::HarvesterMCV), 1, 0);
				push(0, static_cast<uint8_t>(V2RoleId::MBT), 4, 0);
				push(0, static_cast<uint8_t>(V2RoleId::InfantryGarrison), 4, 0);
				push(1, RoleBldConYard, 1, 0);
				push(1, RoleBldPower, 2, 0);
				push(1, RoleBldRefinery, 1, 0);
				push(1, RoleBldWarFactory, 1, 0);
				push(1, static_cast<uint8_t>(V2RoleId::RaiderFast), 4, 1, SpawnFlagInitialAttackMove);
				push(1, static_cast<uint8_t>(V2RoleId::MBT), 3, 1, SpawnFlagInitialAttackMove);
				break;

			case 21: // S21: Tier-3 Heavy Combined-Arms Clash
				outCreditsA = 8500;
				outCreditsB = 8500;
				for (uint8_t s = 0; s < 2; ++s)
				{
					push(s, RoleBldConYard, 1, 0);
					push(s, RoleBldPower, 4, 0);
					push(s, RoleBldRefinery, 2, 0);
					push(s, RoleBldBarracks, 1, 0);
					push(s, RoleBldWarFactory, 2, 0);
					push(s, RoleBldRadar, 1, 0);
					push(s, RoleBldTechLab, 1, 0);
					push(s, RoleBldRepairDepot, 1, 0);
					push(s, static_cast<uint8_t>(V2RoleId::MBT), 6, 1);
					push(s, static_cast<uint8_t>(V2RoleId::ArtillerySiege), 3, 1);
					push(s, static_cast<uint8_t>(V2RoleId::AntiAir), 3, 1);
					push(s, static_cast<uint8_t>(V2RoleId::AirStrike), 2, 0);
				}
				break;

			case 22: // S22: Multi-Island Archipelago Colonization
				outCreditsA = 6500;
				outCreditsB = 6500;
				for (uint8_t s = 0; s < 2; ++s)
				{
					push(s, RoleBldConYard, 1, 0);
					push(s, RoleBldPower, 3, 0);
					push(s, RoleBldRefinery, 2, 0);
					push(s, RoleBldBarracks, 1, 0);
					push(s, RoleBldWarFactory, 1, 0);
					push(s, RoleBldShipyard, 1, 5);
					push(s, static_cast<uint8_t>(V2RoleId::HarvesterMCV), 1, 0, SpawnFlagPreferMcv);
					push(s, static_cast<uint8_t>(V2RoleId::TransportCarryall), 2, 5);
					push(s, static_cast<uint8_t>(V2RoleId::NavalSurface), 3, 5);
					push(s, static_cast<uint8_t>(V2RoleId::MBT), 3, 0);
				}
				break;

			default:
				break;
			}
		}

		HouseClass* FindHouseByIndex(int houseIdx) noexcept
		{
			if (houseIdx < 0 || houseIdx >= HouseClass::Array.Count)
				return nullptr;

			return HouseClass::Array.GetItem(houseIdx);
		}
	}

	void ResetScenarioSpawner() noexcept
	{
		ScenarioState.Reset();
	}

	bool TrySpawnScenarioAtFrame1(const V2ControlShm& ctrl, const int8_t housePolicySlot[MAX_HOUSES]) noexcept
	{
		if (ScenarioState.SpawnAttempted)
			return false;

		ScenarioState.SpawnAttempted = true;

		if (ctrl.ScenarioId == 0u && ctrl.NumScenarioOverrides == 0u)
			return false;

		// Identify primary combat houses for Policy Slot 0 and Policy Slot 1
		HouseClass* pSlotHouses[2] { nullptr, nullptr };

		for (auto const pHouse : HouseClass::Array)
		{
			if (!pHouse || pHouse->IsNeutral() || pHouse->Defeated)
				continue;

			if (pHouse->ArrayIndex < 0 || pHouse->ArrayIndex >= static_cast<int>(MAX_HOUSES))
				continue;

			const int8_t pSlot = housePolicySlot[pHouse->ArrayIndex];

			if ((pSlot == 0 || pSlot == 1) && !pSlotHouses[pSlot])
				pSlotHouses[pSlot] = pHouse;
		}

		if (!pSlotHouses[0] || !pSlotHouses[1])
		{
			Debug::Log("[NeuralAIv2] Scenario S%02u skipped: fewer than 2 active policy houses.\n", ctrl.ScenarioId);
			return false;
		}

		const uint8_t flip = ctrl.ScenarioRoleFlip ? 1u : 0u;
		HouseClass* pRoleA = pSlotHouses[flip];
		HouseClass* pRoleB = pSlotHouses[1u - flip];

		ScenarioState.Active = true;
		ScenarioState.ScenarioId = ctrl.ScenarioId;
		ScenarioState.ScenarioFlags = ctrl.ScenarioFlags;
		ScenarioState.RoleFlip = flip;
		ScenarioState.RoleAHouseIdx = pRoleA->ArrayIndex;
		ScenarioState.RoleBHouseIdx = pRoleB->ArrayIndex;

		ScenarioRng rng {};
		rng.UseMatchRng = (ctrl.ScenarioUseMatchRng != 0u);
		rng.State = (ctrl.ScenarioSeed != 0ULL)
			? ctrl.ScenarioSeed
			: (0x9E3779B97F4A7C15ULL ^ (static_cast<uint64_t>(ctrl.MatchId) << 17) ^ static_cast<uint64_t>(ctrl.ScenarioId));

		std::vector<V2ScenarioSpawnEntry> entries;
		int32_t creditsA = (ctrl.ScenarioCreditsA > 0) ? ctrl.ScenarioCreditsA : 4500;
		int32_t creditsB = (ctrl.ScenarioCreditsB > 0) ? ctrl.ScenarioCreditsB : 4500;

		if (ctrl.NumScenarioOverrides > 0u)
		{
			const uint16_t count = std::min<uint16_t>(ctrl.NumScenarioOverrides, 64u);
			entries.reserve(count);

			for (uint16_t i = 0u; i < count; ++i)
			{
				if (ctrl.ScenarioOverrides[i].SideSlot <= 1u && ctrl.ScenarioOverrides[i].Count > 0u)
					entries.push_back(ctrl.ScenarioOverrides[i]);
			}
		}
		else
		{
			int32_t builtinCreditsA = 4500;
			int32_t builtinCreditsB = 4500;
			AppendBuiltinScenarioEntries(ctrl.ScenarioId, entries, builtinCreditsA, builtinCreditsB);

			if (ctrl.ScenarioCreditsA <= 0)
				creditsA = builtinCreditsA;

			if (ctrl.ScenarioCreditsB <= 0)
				creditsB = builtinCreditsB;
		}

		const CellStruct homeA = GetHouseHomeCell(pRoleA);
		const CellStruct homeB = GetHouseHomeCell(pRoleB);

		if (homeA != CellStruct::Empty)
		{
			pRoleA->BaseSpawnCell = homeA;
			pRoleA->BaseCenter = homeA;
		}

		if (homeB != CellStruct::Empty)
		{
			pRoleB->BaseSpawnCell = homeB;
			pRoleB->BaseCenter = homeB;
		}

		const std::vector<bool> techTreeA = BuildFactionTechTree(pRoleA);
		const std::vector<bool> techTreeB = BuildFactionTechTree(pRoleB);

		// Remove all pre-existing Frame-0 starting units/buildings (e.g. MultiplayerGameMode_SpawnBaseUnit MCVs)
		// owned by Role A or Role B so every drill starts strictly with its scripted recipe
		{
			std::vector<TechnoClass*> preExisting;

			for (auto const pTechno : TechnoClass::Array)
			{
				if (pTechno && pTechno->IsAlive && (pTechno->Owner == pRoleA || pTechno->Owner == pRoleB))
					preExisting.push_back(pTechno);
			}

			for (TechnoClass* pTechno : preExisting)
			{
				if (!pTechno || !pTechno->IsAlive)
					continue;

				if (!pTechno->InLimbo)
					pTechno->Limbo();

				pTechno->UnInit();
			}
		}

		SetHouseStartingCredits(pRoleA, creditsA, ctrl.ScenarioCreditsJitterPct, rng);
		SetHouseStartingCredits(pRoleB, creditsB, ctrl.ScenarioCreditsJitterPct, rng);

		int spawnedCount = 0;

		// Ensure each side has at least one Construction Yard before spawning buildings (skip Role A on S20 recovery drill)
		if (pRoleA->ConYards.Count == 0 && ctrl.ScenarioId != 20u)
		{
			if (auto const pCyType = ResolveBuildingForRole(pRoleA, RoleBldConYard, techTreeA))
			{
				if (auto const pCy = SpawnBuildingAt(pRoleA, pCyType, homeA, 0u, 100u))
				{
					spawnedCount++;
					pRoleA->BaseSpawnCell = pCy->GetMapCoords();
					pRoleA->BaseCenter = pRoleA->BaseSpawnCell;
				}
			}
		}

		if (pRoleB->ConYards.Count == 0)
		{
			if (auto const pCyType = ResolveBuildingForRole(pRoleB, RoleBldConYard, techTreeB))
			{
				if (auto const pCy = SpawnBuildingAt(pRoleB, pCyType, homeB, 0u, 100u))
				{
					spawnedCount++;
					pRoleB->BaseSpawnCell = pCy->GetMapCoords();
					pRoleB->BaseCenter = pRoleB->BaseSpawnCell;
				}
			}
		}

		bool sideHasExplicitHarv[2] { false, false };
		int sideMaxAir[2] { 0, 0 };
		int spawnedMinerBuildings[2] { 0, 0 };
		int spawnedAirDocks[2] { 0, 0 };
		int spawnedAirportBound[2] { 0, 0 };
		std::vector<FootClass*> spawnedTransports[2];
		std::vector<FootClass*> pendingLoadPassengers[2];

		for (const V2ScenarioSpawnEntry& entry : entries)
		{
			const int sr = (entry.SideSlot == 0u) ? 0 : 1;

			if (entry.RoleId == static_cast<uint8_t>(V2RoleId::HarvesterMCV)
				&& (entry.Flags & SpawnFlagPreferMcv) == 0u)
			{
				sideHasExplicitHarv[sr] = true;
			}

			if (entry.RoleId == static_cast<uint8_t>(V2RoleId::AirStrike)
				|| entry.RoleId == static_cast<uint8_t>(V2RoleId::AirInterceptor))
			{
				const int baseCnt = static_cast<int>(entry.Count);
				const int jitterMax = (ctrl.ScenarioForceJitterPct > 0 && baseCnt >= 3)
					? std::max(1, (baseCnt * std::min<int32_t>(ctrl.ScenarioForceJitterPct, 35)) / 100)
					: 0;
				sideMaxAir[sr] += baseCnt + jitterMax;
			}
		}

		for (const V2ScenarioSpawnEntry& entry : entries)
		{
			const int sideRole = (entry.SideSlot == 0u) ? 0 : 1;
			HouseClass* pOwner = (sideRole == 0) ? pRoleA : pRoleB;
			const std::vector<bool>& ownerTechTree = (sideRole == 0) ? techTreeA : techTreeB;
			const CellStruct homeSelf = (sideRole == 0) ? homeA : homeB;
			const CellStruct homeEnemy = (sideRole == 0) ? homeB : homeA;
			CellStruct anchor = ResolveAnchorZoneCell(entry.AnchorZone, sideRole, homeSelf, homeEnemy, pOwner);
			anchor.X = static_cast<short>(anchor.X + entry.OffsetX);
			anchor.Y = static_cast<short>(anchor.Y + entry.OffsetY);

			int count = static_cast<int>(entry.Count);

			if (ctrl.ScenarioForceJitterPct > 0 && count >= 3 && entry.RoleId < NUM_FORCE_ROLES)
			{
				const int delta = std::max(1, (count * std::min<int32_t>(ctrl.ScenarioForceJitterPct, 35)) / 100);
				count = std::max(1, count + rng.Range(-delta, delta));
			}

			if (entry.RoleId >= RoleBldConYard)
			{
				int spawnTimes = count;

				if (entry.RoleId == RoleBldConYard)
				{
					spawnTimes = std::max(0, count - pOwner->ConYards.Count);

					if (spawnTimes <= 0)
						continue;
				}

				BuildingTypeClass* pBldType = ResolveBuildingForRole(pOwner, entry.RoleId, ownerTechTree);

				if (!pBldType)
					continue;

				if (entry.RoleId == RoleBldAirfield && pBldType->NumberOfDocks > 0 && sideMaxAir[sideRole] > 0)
				{
					const int docks = pBldType->NumberOfDocks;
					spawnTimes = std::max(spawnTimes, (sideMaxAir[sideRole] + docks - 1) / docks);
				}

				const int homeZone = MapClass::Instance.GetMovementZoneType(homeSelf, MovementZone::Normal, false);

				for (int i = 0; i < spawnTimes; ++i)
				{
					if (BuildingClass* const pSpawnedBld = SpawnBuildingAt(pOwner, pBldType, anchor, entry.VetLevel, entry.HealthPct))
					{
						spawnedCount++;

						if (IsSlaveMinerBuildingType(pBldType))
							spawnedMinerBuildings[sideRole]++;

						if ((pBldType->Factory == AbstractType::AircraftType || pBldType->Helipad) && pBldType->NumberOfDocks > 0)
							spawnedAirDocks[sideRole] += pBldType->NumberOfDocks;

						// Unlimbo() under ScenarioInit skips Refinery FreeUnit spawning; materialize each refinery's
						// native harvester when the scenario has no explicit Harvester entry for this side.
						if (entry.RoleId == RoleBldRefinery && !sideHasExplicitHarv[sideRole] && pBldType->FreeUnit)
						{
							if (FootClass* const pFreeHarv = SpawnFootAt(pOwner, pBldType->FreeUnit, pSpawnedBld->GetMapCoords(),
								homeSelf, homeEnemy, homeZone > 1 ? homeZone : -1, 0u, 100u, 0u))
							{
								pFreeHarv->QueueMission(Mission::Harvest, false);
								spawnedCount++;
							}
						}
					}
				}
			}
			else
			{
				const bool preferStealth = (ctrl.ScenarioId == 9u && sideRole == 1);
				const bool preferEngineer = ((ctrl.ScenarioId == 2u || ctrl.ScenarioId == 7u)
					&& entry.RoleId == static_cast<uint8_t>(V2RoleId::SpecOpsEngSpy));
				const bool preferMcv = (entry.RoleId == static_cast<uint8_t>(V2RoleId::HarvesterMCV)
					&& (entry.Flags & SpawnFlagPreferMcv) != 0u);
				const bool preferHarvOnly = (entry.RoleId == static_cast<uint8_t>(V2RoleId::HarvesterMCV) && !preferMcv);
				const bool preferSpy = (entry.RoleId == static_cast<uint8_t>(V2RoleId::SpecOpsEngSpy)
					&& (entry.Flags & SpawnFlagPreferSpy) != 0u);
				const bool preferInfTransport = (ctrl.ScenarioId == 7u
					&& entry.RoleId == static_cast<uint8_t>(V2RoleId::TransportCarryall));
				const bool preferHeavyMcvTransport = ((ctrl.ScenarioId == 5u || ctrl.ScenarioId == 22u)
					&& entry.RoleId == static_cast<uint8_t>(V2RoleId::TransportCarryall));

				TechnoTypeClass* pUnitType = ResolveUnitForRole(
					pOwner, entry.RoleId, preferStealth, preferEngineer, preferHarvOnly, preferMcv, preferSpy,
					preferInfTransport, preferHeavyMcvTransport, ownerTechTree, rng);

				if (!pUnitType)
					continue;

				if (preferHarvOnly && spawnedMinerBuildings[sideRole] > 0)
				{
					const int deduct = std::min(count, spawnedMinerBuildings[sideRole]);
					count -= deduct;
					spawnedMinerBuildings[sideRole] -= deduct;

					if (count <= 0)
						continue;
				}

				if (pUnitType->WhatAmI() == AbstractType::AircraftType
					&& static_cast<const AircraftTypeClass*>(pUnitType)->AirportBound)
				{
					const int neededDocks = spawnedAirportBound[sideRole] + count;

					if (spawnedAirDocks[sideRole] < neededDocks)
					{
						if (BuildingTypeClass* pPadType = ResolveBuildingForRole(pOwner, RoleBldAirfield, ownerTechTree))
						{
							const int docksPerPad = std::max(1, pPadType->NumberOfDocks);
							const int missingDocks = neededDocks - spawnedAirDocks[sideRole];
							const int padCount = (missingDocks + docksPerPad - 1) / docksPerPad;

							for (int pi = 0; pi < padCount; ++pi)
							{
								if (SpawnBuildingAt(pOwner, pPadType, homeSelf, 0u, 100u))
								{
									spawnedCount++;
									spawnedAirDocks[sideRole] += docksPerPad;
								}
							}
						}
					}
				}

				const int homeZone = MapClass::Instance.GetMovementZoneType(homeSelf, MovementZone::Normal, false);
				const int reqGroundZone = (entry.AnchorZone <= 4u && homeZone > 1) ? homeZone : -1;

				for (int i = 0; i < count; ++i)
				{
					CellStruct unitAnchor = anchor;

					if (ctrl.ScenarioForceJitterPct > 0)
					{
						unitAnchor.X = static_cast<short>(unitAnchor.X + rng.Range(-2, 2));
						unitAnchor.Y = static_cast<short>(unitAnchor.Y + rng.Range(-2, 2));
					}

					if (FootClass* pFoot = SpawnFootAt(pOwner, pUnitType, unitAnchor, homeSelf, homeEnemy,
						reqGroundZone, entry.VetLevel, entry.HealthPct, entry.Flags))
					{
						spawnedCount++;

						if (pUnitType->WhatAmI() == AbstractType::AircraftType
							&& static_cast<const AircraftTypeClass*>(pUnitType)->AirportBound)
						{
							spawnedAirportBound[sideRole]++;
						}

						if (pUnitType->Passengers > 0)
							spawnedTransports[sideRole].push_back(pFoot);

						if ((entry.Flags & SpawnFlagLoadedInTransport) != 0u && pFoot->WhatAmI() != AbstractType::Aircraft)
							pendingLoadPassengers[sideRole].push_back(pFoot);

						if (ctrl.ScenarioId == 1u && sideRole == 1 && (entry.Flags & SpawnFlagInitialAttackMove) != 0u)
							ScenarioState.InitialRushUids.push_back(pFoot->UniqueID);

						if (ctrl.ScenarioId == 9u && sideRole == 1)
							ScenarioState.InitialStealthUids.push_back(pFoot->UniqueID);
					}
				}
			}
		}

		// Load SpawnFlagLoadedInTransport passengers aboard spawned side transports when capacity permits
		for (int sr = 0; sr < 2; ++sr)
		{
			for (FootClass* pPassenger : pendingLoadPassengers[sr])
			{
				if (!pPassenger || !pPassenger->IsAlive || pPassenger->InLimbo || pPassenger->Transporter)
					continue;

				auto const pPassType = pPassenger->GetTechnoType();

				if (!pPassType)
					continue;

				const int passSize = std::max(1, static_cast<int>(pPassType->Size));

				for (FootClass* pTrans : spawnedTransports[sr])
				{
					if (!pTrans || pTrans == pPassenger || !pTrans->IsAlive || pTrans->InLimbo)
						continue;

					auto const pTransType = pTrans->GetTechnoType();

					if (!pTransType || pTransType->Passengers <= 0)
						continue;

					if (pTransType->SizeLimit > 0 && passSize > pTransType->SizeLimit)
						continue;

					if (pTrans->Passengers.GetTotalSize() + passSize > pTransType->Passengers)
						continue;

					pPassenger->SetTarget(nullptr);
					pPassenger->SetArchiveTarget(nullptr);
					pPassenger->Limbo();
					pPassenger->OnBridge = false;
					pPassenger->NextObject = nullptr;
					pPassenger->SetDestination(nullptr, true);
					pPassenger->QueueUpToEnter = nullptr;
					pPassenger->FrozenStill = true;
					pPassenger->SetSpeedPercentage(0.0);
					pPassenger->Transporter = pTrans;
					pTrans->AddPassenger(pPassenger);

					if (pTransType->OpenTopped)
						pTrans->EnteredOpenTopped(pPassenger);

					break;
				}
			}
		}

		// Snapshot initial counts for objective progress and early-win checks
		for (auto const pTechno : TechnoClass::Array)
		{
			if (!pTechno || !pTechno->IsAlive || (pTechno->InLimbo && !pTechno->Transporter) || pTechno->Owner != pRoleB)
				continue;

			auto const pType = pTechno->GetTechnoType();

			if (!pType)
				continue;

			if (pTechno->WhatAmI() == AbstractType::Building && static_cast<const BuildingTypeClass*>(pType)->IsBaseDefense)
				ScenarioState.InitialRoleBDefenses++;

			if (IsScenarioAirUnit(pTechno))
				ScenarioState.InitialRoleBAir++;

			if (pType->Cloakable || (pTechno->WhatAmI() == AbstractType::Infantry
				&& static_cast<const InfantryTypeClass*>(pType)->Infiltrate))
			{
				ScenarioState.InitialRoleBStealth++;
			}
		}

		ScenarioState.InitialRoleAHarvesters = CountHouseHarvestersAndMiners(pRoleA);
		ScenarioState.InitialRoleBHarvesters = CountHouseHarvestersAndMiners(pRoleB);
		ScenarioState.InitialRoleACoastalInfra = std::max<int32_t>(1, CountHouseCoastalInfraValue(pRoleA));
		ScenarioState.InitialRoleBCoastalInfra = std::max<int32_t>(1, CountHouseCoastalInfraValue(pRoleB));
		ScenarioState.InitialRoleAKeyInfra = std::max<int32_t>(1, CountHouseKeyInfraValue(pRoleA));
		ScenarioState.InitialRoleBKeyInfra = std::max<int32_t>(1, CountHouseKeyInfraValue(pRoleB));
		ScenarioState.HomeCellA = GetHouseHomeCell(pRoleA);
		ScenarioState.HomeCellB = GetHouseHomeCell(pRoleB);
		ScenarioState.HomeGroundZoneA = MapClass::Instance.GetMovementZoneType(ScenarioState.HomeCellA, MovementZone::Normal, false);
		ScenarioState.HomeGroundZoneB = MapClass::Instance.GetMovementZoneType(ScenarioState.HomeCellB, MovementZone::Normal, false);
		ScenarioState.InitialRoleANetWorth = std::max<int32_t>(1, ComputeHouseNetWorthInt(pRoleA));
		ScenarioState.InitialRoleBNetWorth = std::max<int32_t>(1, ComputeHouseNetWorthInt(pRoleB));
		ScenarioState.InitialRoleABldVal = std::max<int32_t>(1, ComputeHouseAliveBldVal(pRoleA, false));
		ScenarioState.InitialRoleBBldVal = std::max<int32_t>(1, ComputeHouseAliveBldVal(pRoleB, false));
		ScenarioState.InitialRoleACombatVal = std::max<int32_t>(1, ComputeHouseAliveCombatVal(pRoleA));
		ScenarioState.InitialRoleBCombatVal = std::max<int32_t>(1, ComputeHouseAliveCombatVal(pRoleB));
		ScenarioState.InitialStolenCreditsB = pRoleB->StolenBuildingsCredits;

		if (ctrl.ScenarioId == 4u && ScenarioState.InitialRoleBAir <= 0)
		{
			const char* pCountryB = (pRoleB->Type && pRoleB->Type->ID[0] != '\0') ? pRoleB->Type->ID : "Unknown";
			Debug::Log("[NeuralAIv2] WARNING: Scenario S04 spawned with InitialRoleBAir=0 for Role B (house=#%d, country=%s); disabling air-kill points.\n",
				pRoleB->ArrayIndex, pCountryB);
		}

		// Initialize ScenarioState.ObjectiveQ16 immediately at Frame 1 so Step 0 never observes a fake 0 -> 0.5 jump
		uint8_t initWinSlot = 255u;
		uint8_t initWinHouse = 255u;
		EvaluateScenarioStatus(1, housePolicySlot, initWinSlot, initWinHouse);

		Debug::Log("[NeuralAIv2] Spawned Scenario S%02u (flip=%u, matchRng=%u, entries=%u, spawned=%d, credA=%d, credB=%d, cyA=%d/%d, cyB=%d/%d, roleA=#%d, roleB=#%d).\n",
			ctrl.ScenarioId, flip, ctrl.ScenarioUseMatchRng, static_cast<uint32_t>(entries.size()),
			spawnedCount, creditsA, creditsB, pRoleA->ConYards.Count, pRoleA->NumConYards, pRoleB->ConYards.Count, pRoleB->NumConYards,
			pRoleA->ArrayIndex, pRoleB->ArrayIndex);

		return true;
	}

	void NotifyScenarioTechnoDestroyed(TechnoClass* pVictim) noexcept
	{
		if (!ScenarioState.Active || !pVictim || !pVictim->Owner)
			return;

		const int ownerIdx = pVictim->Owner->ArrayIndex;

		if (ownerIdx != ScenarioState.RoleAHouseIdx && ownerIdx != ScenarioState.RoleBHouseIdx)
			return;

		auto const pType = pVictim->GetTechnoType();

		if (!pType)
			return;

		const bool isRoleB = (ownerIdx == ScenarioState.RoleBHouseIdx);

		if (pVictim->WhatAmI() == AbstractType::Building)
		{
			auto const pBld = static_cast<const BuildingClass*>(pVictim);

			if (pBld->Type && !pBld->Type->Wall && !pBld->Type->Insignificant && !pBld->Type->InvisibleInGame)
			{
				const int32_t bldVal = std::max(300, pBld->Type->Cost);

				if (isRoleB)
					ScenarioState.RoleBBldDestroyedVal += bldVal;
				else
					ScenarioState.RoleABldDestroyedVal += bldVal;
			}

			if (isRoleB && pBld->Type && pBld->Type->IsBaseDefense)
				ScenarioState.RoleBDefensesDestroyed++;

			if (pBld->Type && IsSlaveMinerBuildingType(pBld->Type))
			{
				if (isRoleB)
					ScenarioState.RoleBHarvestersDestroyed++;
				else
					ScenarioState.RoleAHarvestersDestroyed++;
			}

			const int32_t coastalW = GetCoastalInfraWeight(pBld);

			if (coastalW > 0)
			{
				if (isRoleB)
					ScenarioState.RoleBCoastalInfraDestroyed += coastalW;
				else
					ScenarioState.RoleACoastalInfraDestroyed += coastalW;
			}

			const int32_t keyW = GetKeyInfraWeight(pBld);

			if (keyW > 0)
			{
				if (isRoleB)
					ScenarioState.RoleBKeyInfraDestroyed += keyW;
				else
					ScenarioState.RoleAKeyInfraDestroyed += keyW;
			}

			if (ScenarioState.ScenarioId == 5u && isRoleB && pBld->Type
				&& !pBld->Type->Naval && !pBld->Type->Wall
				&& ScenarioState.HomeGroundZoneB > 1
				&& ScenarioState.HomeGroundZoneB != ScenarioState.HomeGroundZoneA)
			{
				const int z = MapClass::Instance.GetMovementZoneType(pBld->GetMapCoords(), MovementZone::Normal, false);

				if (z == ScenarioState.HomeGroundZoneB)
					ScenarioState.RoleBIslandLostVal += std::max(300, pBld->Type->Cost);
			}
		}
		else
		{
			if (!pType->Slaved && pVictim->SlaveOwner == nullptr)
			{
				const int32_t unitVal = std::max(100, pType->Cost);

				if (isRoleB)
					ScenarioState.RoleBUnitsDestroyedVal += unitVal;
				else
					ScenarioState.RoleAUnitsDestroyedVal += unitVal;
			}

			if (isRoleB && IsScenarioAirType(pVictim->WhatAmI(), pType))
				ScenarioState.RoleBAirDestroyed++;

			const bool isStealthVictim = isRoleB && (pType->Cloakable || (pVictim->WhatAmI() == AbstractType::Infantry
				&& static_cast<const InfantryTypeClass*>(pType)->Infiltrate));

			if (isStealthVictim)
				ScenarioState.RoleBStealthDestroyed++;

			if (ScenarioState.ScenarioId == 9u && isRoleB
				&& (isStealthVictim
					|| std::find(ScenarioState.InitialStealthUids.begin(), ScenarioState.InitialStealthUids.end(),
						pVictim->UniqueID) != ScenarioState.InitialStealthUids.end()))
			{
				RecordDetectedStealthUid(pVictim->UniqueID);
			}

			if (IsHarvesterOnlyType(pType))
			{
				if (isRoleB)
					ScenarioState.RoleBHarvestersDestroyed++;
				else
					ScenarioState.RoleAHarvestersDestroyed++;
			}

			if (ScenarioState.ScenarioId == 5u && isRoleB && !pType->Naval
				&& ScenarioState.HomeGroundZoneB > 1
				&& ScenarioState.HomeGroundZoneB != ScenarioState.HomeGroundZoneA)
			{
				const int z = MapClass::Instance.GetMovementZoneType(pVictim->GetMapCoords(), MovementZone::Normal, false);

				if (z == ScenarioState.HomeGroundZoneB)
					ScenarioState.RoleBIslandLostVal += std::max(100, pType->Cost);
			}
		}
	}

	bool IsScenarioActive() noexcept
	{
		return ScenarioState.Active;
	}

	uint16_t GetActiveScenarioId() noexcept
	{
		return ScenarioState.ScenarioId;
	}

	int32_t GetScenarioObjectiveForHouse(int houseIdx) noexcept
	{
		if (houseIdx < 0 || houseIdx >= static_cast<int>(MAX_HOUSES))
			return 0;

		return ScenarioState.ObjectiveQ16[static_cast<size_t>(houseIdx)];
	}

	bool EvaluateScenarioStatus(int frame, const int8_t housePolicySlot[MAX_HOUSES],
		uint8_t& outWinnerPolicySlot, uint8_t& outWinnerHouseIdx) noexcept
	{
		outWinnerPolicySlot = 255u;
		outWinnerHouseIdx = 255u;

		if (!ScenarioState.Active)
			return false;

		HouseClass* pRoleA = FindHouseByIndex(ScenarioState.RoleAHouseIdx);
		HouseClass* pRoleB = FindHouseByIndex(ScenarioState.RoleBHouseIdx);

		if (!pRoleA || !pRoleB)
			return false;

		const int idxA = pRoleA->ArrayIndex;
		const int idxB = pRoleB->ArrayIndex;
		const bool earlyWinAllowed = (ScenarioState.ScenarioFlags & 1u) != 0u;

		int32_t objA = 32768;
		int32_t objB = 32768;
		int earlyWinnerIdx = -1;

		switch (ScenarioState.ScenarioId)
		{
		case 1: // Rush Defense
		{
			int aliveRushers = 0;

			for (auto const pTechno : TechnoClass::Array)
			{
				if (!pTechno || !pTechno->IsAlive || pTechno->InLimbo || pTechno->Owner != pRoleB)
					continue;

				if (std::find(ScenarioState.InitialRushUids.begin(), ScenarioState.InitialRushUids.end(),
					pTechno->UniqueID) != ScenarioState.InitialRushUids.end())
				{
					aliveRushers++;
				}
			}

			const int totalRush = std::max<int>(1, static_cast<int>(ScenarioState.InitialRushUids.size()));
			const int32_t rushClearedQ16 = static_cast<int32_t>(((totalRush - aliveRushers) * 65536) / totalRush);
			const int32_t aliveBldHpValA = ComputeHouseAliveBldVal(pRoleA, true);
			const int32_t baseSurvQ16 = std::clamp<int32_t>(
				static_cast<int32_t>((static_cast<int64_t>(aliveBldHpValA) * 65536LL) / ScenarioState.InitialRoleABldVal),
				0, 65536);

			const int32_t dmgOnB = ScenarioState.RoleBBldDestroyedVal + ScenarioState.RoleBUnitsDestroyedVal
				+ ComputeHouseLiveDamagedVal(pRoleB, true) + ComputeHouseLiveDamagedVal(pRoleB, false);
			const int32_t dmgOnBQ16 = std::clamp<int32_t>(
				static_cast<int32_t>((static_cast<int64_t>(dmgOnB) * 65536LL) / ScenarioState.InitialRoleBCombatVal),
				0, 65536);
			const int32_t clearA = std::max(rushClearedQ16, dmgOnBQ16);

			// Weight Role A's defense score by surviving base integrity so A cannot win with its base destroyed
			const int32_t progressA = std::clamp<int32_t>(
				static_cast<int32_t>((static_cast<int64_t>(clearA) * baseSurvQ16) / 65536LL), 0, 65536);

			// Role B must actively damage A's base and defenders instead of hiding attackers passively
			const int32_t baseDmgOnA = ScenarioState.RoleABldDestroyedVal + ComputeHouseLiveDamagedVal(pRoleA, true);
			const int32_t baseDmgAQ16 = std::clamp<int32_t>(
				static_cast<int32_t>((static_cast<int64_t>(baseDmgOnA) * 65536LL) / ScenarioState.InitialRoleABldVal),
				0, 65536);
			const int32_t defDmgOnA = ScenarioState.RoleAUnitsDestroyedVal + ComputeHouseLiveDamagedVal(pRoleA, false);
			const int32_t defDmgAQ16 = std::clamp<int32_t>(
				static_cast<int32_t>((static_cast<int64_t>(defDmgOnA) * 65536LL) / ScenarioState.InitialRoleACombatVal),
				0, 65536);
			const int32_t progressB = std::clamp<int32_t>((baseDmgAQ16 * 65 + defDmgAQ16 * 35) / 100, 0, 65536);

			const int32_t missionA = std::clamp<int32_t>(32768 + (progressA - progressB) / 2, 0, 65536);
			const int32_t nwShareA = ComputeNormalizedNwShareQ16(
				ComputeHouseNetWorthInt(pRoleA), ScenarioState.InitialRoleANetWorth,
				ComputeHouseNetWorthInt(pRoleB), ScenarioState.InitialRoleBNetWorth);
			objA = std::clamp<int32_t>((missionA * 70 + nwShareA * 30) / 100, 0, 65536);
			objB = 65536 - objA;

			if (earlyWinAllowed && frame >= 450 && pRoleA->NumConYards == 0 && CountHouseRefineries(pRoleA) == 0)
			{
				earlyWinnerIdx = idxB;
				objA = 0;
				objB = 65536;
			}
			else if (earlyWinAllowed
				&& ((frame >= 900 && aliveRushers == 0 && pRoleA->NumConYards > 0
						&& CountHouseRefineries(pRoleA) > 0 && baseSurvQ16 >= 32768)
					|| (frame >= 450 && pRoleB->NumConYards == 0 && pRoleB->NumWarFactories == 0)))
			{
				earlyWinnerIdx = idxA;
				objA = 65536;
				objB = 0;
			}

			break;
		}

		case 2: // Bridge Breach & Hold
		{
			const int32_t nwA = ComputeHouseNetWorthInt(pRoleA);
			const int32_t nwB = ComputeHouseNetWorthInt(pRoleB);
			const int64_t sum = std::max<int64_t>(1LL, static_cast<int64_t>(nwA) + static_cast<int64_t>(nwB));
			const int32_t nwShareA = std::clamp<int32_t>(static_cast<int32_t>((static_cast<int64_t>(nwA) * 65536LL) / sum), 0, 65536);

			int64_t fwdA = 0;
			int64_t fwdB = 0;

			for (auto const pFoot : FootClass::Array)
			{
				if (!pFoot || !pFoot->IsAlive || pFoot->InLimbo || pFoot->Transporter)
					continue;

				if (pFoot->Owner != pRoleA && pFoot->Owner != pRoleB)
					continue;

				auto const pType = pFoot->GetTechnoType();

				if (!pType || pType->Naval || IsEconomyUnitType(pType))
					continue;

				const CellStruct c = pFoot->GetMapCoords();
				const int dA = ManhattanDistCells(c, ScenarioState.HomeCellA);
				const int dB = ManhattanDistCells(c, ScenarioState.HomeCellB);
				const int32_t val = std::max(100, pType->Cost);

				if (pFoot->Owner == pRoleA && dB < dA)
					fwdA += val;
				else if (pFoot->Owner == pRoleB && dA < dB)
					fwdB += val;
			}

			const int32_t breachShareA = (fwdA + fwdB > 0)
				? std::clamp<int32_t>(static_cast<int32_t>((fwdA * 65536LL) / (fwdA + fwdB)), 0, 65536)
				: 32768;
			objA = std::clamp<int32_t>((nwShareA + breachShareA) / 2, 0, 65536);
			objB = 65536 - objA;

			if (earlyWinAllowed && frame >= 450 && pRoleB->NumConYards == 0 && pRoleB->NumWarFactories == 0)
			{
				earlyWinnerIdx = idxA;
				objA = 65536;
				objB = 0;
			}
			else if (earlyWinAllowed && frame >= 450 && pRoleA->NumConYards == 0 && pRoleA->NumWarFactories == 0)
			{
				earlyWinnerIdx = idxB;
				objA = 0;
				objB = 65536;
			}

			break;
		}

		case 3: // Artillery vs Static Defenses
		{
			int aliveDef = 0;
			int32_t aliveDefHpPctSum = 0;

			for (auto const pBld : pRoleB->Buildings)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || !pBld->Type->IsBaseDefense)
					continue;

				aliveDef++;
				const int maxHp = std::max(1, pBld->Type->Strength);
				const int hp = std::clamp(pBld->Health, 0, maxHp);
				aliveDefHpPctSum += (hp * 100) / maxHp;
			}

			const int initDef = std::max(1, ScenarioState.InitialRoleBDefenses);
			const int destroyedDef = std::max(ScenarioState.RoleBDefensesDestroyed, std::max(0, initDef - aliveDef));
			const int32_t effDestroyedDef100 = std::max<int32_t>(
				destroyedDef * 100, std::max<int32_t>(0, initDef * 100 - aliveDefHpPctSum));
			const int32_t defKillQ16 = std::clamp<int32_t>(
				static_cast<int32_t>((static_cast<int64_t>(effDestroyedDef100) * 65536LL) / (static_cast<int64_t>(initDef) * 100LL)),
				0, 65536);
			const int32_t bBaseDmgOnB = ScenarioState.RoleBBldDestroyedVal + ComputeHouseLiveDamagedVal(pRoleB, true);
			const int32_t bBaseDmgQ16 = std::clamp<int32_t>(
				static_cast<int32_t>((static_cast<int64_t>(bBaseDmgOnB) * 65536LL) / ScenarioState.InitialRoleBBldVal),
				0, 65536);
			const int32_t progressA = std::clamp<int32_t>((defKillQ16 * 75 + bBaseDmgQ16 * 25) / 100, 0, 65536);

			// Role B scores actively by destroying Role A's siege/assault force and base rather than timing out idle
			const int32_t assaultDmgOnA = ScenarioState.RoleAUnitsDestroyedVal + ComputeHouseLiveDamagedVal(pRoleA, false);
			const int32_t assaultKillQ16 = std::clamp<int32_t>(
				static_cast<int32_t>((static_cast<int64_t>(assaultDmgOnA) * 65536LL) / ScenarioState.InitialRoleACombatVal),
				0, 65536);
			const int32_t aBaseDmgOnA = ScenarioState.RoleABldDestroyedVal + ComputeHouseLiveDamagedVal(pRoleA, true);
			const int32_t aBaseKillQ16 = std::clamp<int32_t>(
				static_cast<int32_t>((static_cast<int64_t>(aBaseDmgOnA) * 65536LL) / ScenarioState.InitialRoleABldVal),
				0, 65536);
			const int32_t progressB = std::clamp<int32_t>((assaultKillQ16 * 65 + aBaseKillQ16 * 35) / 100, 0, 65536);

			const int32_t missionA = std::clamp<int32_t>(32768 + (progressA - progressB) / 2, 0, 65536);
			const int32_t nwShareA = ComputeNormalizedNwShareQ16(
				ComputeHouseNetWorthInt(pRoleA), ScenarioState.InitialRoleANetWorth,
				ComputeHouseNetWorthInt(pRoleB), ScenarioState.InitialRoleBNetWorth);
			objA = std::clamp<int32_t>((missionA * 75 + nwShareA * 25) / 100, 0, 65536);
			objB = 65536 - objA;

			if (earlyWinAllowed
				&& ((destroyedDef * 4 >= initDef * 3 && pRoleB->NumWarFactories == 0)
					|| (frame >= 450 && pRoleB->NumConYards == 0 && pRoleB->NumWarFactories == 0)))
			{
				earlyWinnerIdx = idxA;
				objA = 65536;
				objB = 0;
			}
			else if (earlyWinAllowed
				&& ((frame >= 450 && pRoleA->NumConYards == 0 && pRoleA->NumWarFactories == 0)
					|| (frame >= 600 && assaultKillQ16 >= 52428
						&& ComputeHouseAliveCombatVal(pRoleA) * 4 <= ScenarioState.InitialRoleACombatVal
						&& destroyedDef * 2 < initDef)))
			{
				earlyWinnerIdx = idxB;
				objA = 0;
				objB = 65536;
			}

			break;
		}

		case 4: // Anti-Air Counter
		{
			int aliveAir = 0;

			for (auto const pFoot : FootClass::Array)
			{
				if (pFoot && pFoot->Owner == pRoleB && IsScenarioAirUnit(pFoot))
					aliveAir++;
			}

			const int initAir = ScenarioState.InitialRoleBAir;
			int killedAir = 0;
			int32_t airKillQ16 = 0;

			// Never award free air-kill points if Role B spawned with zero air units
			if (initAir > 0)
			{
				killedAir = std::max(ScenarioState.RoleBAirDestroyed, std::max(0, initAir - aliveAir));
				airKillQ16 = std::clamp<int32_t>(
					static_cast<int32_t>((static_cast<int64_t>(killedAir) * 65536LL) / initAir), 0, 65536);
			}

			const int32_t bBaseDmgOnB = ScenarioState.RoleBBldDestroyedVal + ComputeHouseLiveDamagedVal(pRoleB, true);
			const int32_t bBaseDmgQ16 = std::clamp<int32_t>(
				static_cast<int32_t>((static_cast<int64_t>(bBaseDmgOnB) * 65536LL) / ScenarioState.InitialRoleBBldVal),
				0, 65536);
			const int32_t bUnitDmgOnB = ScenarioState.RoleBUnitsDestroyedVal + ComputeHouseLiveDamagedVal(pRoleB, false);
			const int32_t bUnitDmgQ16 = std::clamp<int32_t>(
				static_cast<int32_t>((static_cast<int64_t>(bUnitDmgOnB) * 65536LL) / ScenarioState.InitialRoleBCombatVal),
				0, 65536);
			const int32_t progressA = (initAir > 0)
				? std::clamp<int32_t>((airKillQ16 * 80 + bBaseDmgQ16 * 20) / 100, 0, 65536)
				: std::clamp<int32_t>((bBaseDmgQ16 * 50 + bUnitDmgQ16 * 50) / 100, 0, 65536);

			// Role B must fly strikes and inflict real damage on A; idle parked planes earn zero objective credit
			const int32_t aTotalDmgVal = ScenarioState.RoleABldDestroyedVal + ScenarioState.RoleAUnitsDestroyedVal
				+ ComputeHouseLiveDamagedVal(pRoleA, true) + ComputeHouseLiveDamagedVal(pRoleA, false);
			const int32_t strikeTargetA = std::max<int32_t>(
				3000, ((ScenarioState.InitialRoleABldVal + ScenarioState.InitialRoleACombatVal) * 4) / 10);
			const int32_t dmgOnAQ16 = std::clamp<int32_t>(
				static_cast<int32_t>((static_cast<int64_t>(aTotalDmgVal) * 65536LL) / strikeTargetA), 0, 65536);
			const int32_t airSurvQ16 = (initAir > 0)
				? std::clamp<int32_t>(static_cast<int32_t>((static_cast<int64_t>(aliveAir) * 65536LL) / initAir), 0, 65536)
				: 0;
			const int32_t strikeSurvBonusQ16 = static_cast<int32_t>(
				(static_cast<int64_t>(dmgOnAQ16) * airSurvQ16) / 65536LL);
			const int32_t progressB = std::clamp<int32_t>((dmgOnAQ16 * 75 + strikeSurvBonusQ16 * 25) / 100, 0, 65536);

			const int32_t missionA = std::clamp<int32_t>(32768 + (progressA - progressB) / 2, 0, 65536);
			const int32_t nwShareA = ComputeNormalizedNwShareQ16(
				ComputeHouseNetWorthInt(pRoleA), ScenarioState.InitialRoleANetWorth,
				ComputeHouseNetWorthInt(pRoleB), ScenarioState.InitialRoleBNetWorth);
			objA = std::clamp<int32_t>((missionA * 75 + nwShareA * 25) / 100, 0, 65536);
			objB = 65536 - objA;

			if (earlyWinAllowed
				&& ((frame >= 600 && initAir > 0 && killedAir * 10 >= initAir * 7
						&& CountHouseRefineries(pRoleA) > 0 && pRoleA->NumWarFactories > 0)
					|| (frame >= 450 && pRoleB->NumConYards == 0 && pRoleB->NumWarFactories == 0 && pRoleB->NumAirpads == 0)))
			{
				earlyWinnerIdx = idxA;
				objA = 65536;
				objB = 0;
			}
			else if (earlyWinAllowed && frame >= 450 && CountHouseRefineries(pRoleA) == 0
				&& (pRoleA->NumConYards == 0 || pRoleA->NumWarFactories == 0))
			{
				earlyWinnerIdx = idxB;
				objA = 0;
				objB = 65536;
			}

			break;
		}

		case 5: // Amphibious Island Landing
		{
			int32_t beachheadValA = 0;

			if (ScenarioState.HomeGroundZoneB > 1 && ScenarioState.HomeGroundZoneB != ScenarioState.HomeGroundZoneA)
			{
				for (auto const pFoot : FootClass::Array)
				{
					if (!pFoot || !pFoot->IsAlive || pFoot->InLimbo || pFoot->Transporter || pFoot->Owner != pRoleA)
						continue;

					auto const pType = pFoot->GetTechnoType();

					if (!pType || pType->Naval || pFoot->WhatAmI() == AbstractType::Aircraft)
						continue;

					const int z = MapClass::Instance.GetMovementZoneType(pFoot->GetMapCoords(), MovementZone::Normal, pFoot->OnBridge);

					if (z == ScenarioState.HomeGroundZoneB)
						beachheadValA += std::max(100, pType->Cost);
				}

				for (auto const pBld : pRoleA->Buildings)
				{
					if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || pBld->Type->Naval)
						continue;

					const int z = MapClass::Instance.GetMovementZoneType(pBld->GetMapCoords(), MovementZone::Normal, false);

					if (z == ScenarioState.HomeGroundZoneB)
						beachheadValA += std::max(300, pBld->Type->Cost);
				}
			}

			ScenarioState.PeakBeachheadValA = std::max(ScenarioState.PeakBeachheadValA, beachheadValA);

			// Full beachhead progress at >= 6000 credits combining active/peak landed forces and enemy island losses
			const int64_t effLandingVal = std::max<int64_t>(beachheadValA, static_cast<int64_t>(ScenarioState.PeakBeachheadValA) / 2LL)
				+ static_cast<int64_t>(ScenarioState.RoleBIslandLostVal);
			const int32_t progressA = std::clamp<int32_t>(
				static_cast<int32_t>((effLandingVal * 65536LL) / 6000LL), 0, 65536);

			// Role B earns active score by sinking A's amphibious/naval forces or damaging A's base
			const int32_t aTotalDmgVal = ScenarioState.RoleAUnitsDestroyedVal + ScenarioState.RoleABldDestroyedVal
				+ ComputeHouseLiveDamagedVal(pRoleA, false) + ComputeHouseLiveDamagedVal(pRoleA, true);
			const int32_t progressB = std::clamp<int32_t>(
				static_cast<int32_t>((static_cast<int64_t>(aTotalDmgVal) * 65536LL) / 6000LL), 0, 65536);

			const int32_t missionA = std::clamp<int32_t>(32768 + (progressA - progressB) / 2, 0, 65536);
			const int32_t nwShareA = ComputeNormalizedNwShareQ16(
				ComputeHouseNetWorthInt(pRoleA), ScenarioState.InitialRoleANetWorth,
				ComputeHouseNetWorthInt(pRoleB), ScenarioState.InitialRoleBNetWorth);
			objA = std::clamp<int32_t>((missionA * 60 + nwShareA * 40) / 100, 0, 65536);
			objB = 65536 - objA;

			if (earlyWinAllowed && frame >= 300 && pRoleB->NumConYards == 0)
			{
				earlyWinnerIdx = idxA;
				objA = 65536;
				objB = 0;
			}
			else if (earlyWinAllowed
				&& ((frame >= 450 && pRoleA->NumConYards == 0)
					|| (frame >= 900 && ScenarioState.HomeGroundZoneB > 1
						&& ScenarioState.HomeGroundZoneB != ScenarioState.HomeGroundZoneA
						&& pRoleA->NumShipyards == 0 && CountHouseAmphibOrAirTransports(pRoleA) == 0
						&& beachheadValA == 0 && aTotalDmgVal >= 2500)))
			{
				earlyWinnerIdx = idxB;
				objA = 0;
				objB = 65536;
			}

			break;
		}

		case 6: // Harvester Harassment
		{
			const int harvsA = CountHouseHarvestersAndMiners(pRoleA);
			const int harvsB = CountHouseHarvestersAndMiners(pRoleB);

			const int initA = std::max(1, ScenarioState.InitialRoleAHarvesters);
			const int initB = std::max(1, ScenarioState.InitialRoleBHarvesters);
			const int killedB = std::max(ScenarioState.RoleBHarvestersDestroyed, std::max(0, initB - harvsB));
			const int killedA = std::max(ScenarioState.RoleAHarvestersDestroyed, std::max(0, initA - harvsA));
			const int32_t dmgOnB = std::clamp<int32_t>(
				static_cast<int32_t>((static_cast<int64_t>(killedB) * 65536LL) / initB), 0, 65536);
			const int32_t dmgOnA = std::clamp<int32_t>(
				static_cast<int32_t>((static_cast<int64_t>(killedA) * 65536LL) / initA), 0, 65536);
			const int32_t harassShareA = std::clamp<int32_t>(32768 + (dmgOnB - dmgOnA) / 2, 0, 65536);
			const int32_t aliveShareA = (harvsA + harvsB > 0)
				? std::clamp<int32_t>((harvsA * 65536) / (harvsA + harvsB), 0, 65536)
				: 32768;

			const int32_t nwA = ComputeHouseNetWorthInt(pRoleA);
			const int32_t nwB = ComputeHouseNetWorthInt(pRoleB);
			const int64_t nwSum = std::max<int64_t>(1LL, static_cast<int64_t>(nwA) + static_cast<int64_t>(nwB));
			const int32_t nwShareA = std::clamp<int32_t>(
				static_cast<int32_t>((static_cast<int64_t>(nwA) * 65536LL) / nwSum), 0, 65536);

			objA = std::clamp<int32_t>((harassShareA * 50 + aliveShareA * 30 + nwShareA * 20) / 100, 0, 65536);
			objB = 65536 - objA;

			if (earlyWinAllowed && frame >= 450 && harvsB == 0 && harvsA > 0)
			{
				earlyWinnerIdx = idxA;
				objA = 65536;
				objB = 0;
			}
			else if (earlyWinAllowed && frame >= 450 && harvsA == 0 && harvsB > 0)
			{
				earlyWinnerIdx = idxB;
				objA = 0;
				objB = 65536;
			}

			break;
		}

		case 7: // Tech Building Capture & Defense
		{
			int techA = 0;
			int techB = 0;

			for (auto const pBld : BuildingClass::Array)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || !pBld->Type->Capturable)
					continue;

				const bool isTechBld = (pBld->Type->ProduceCashAmount > 0
					|| pBld->Type->ProduceCashStartup > 0
					|| pBld->Type->Hospital
					|| pBld->Type->Armory
					|| (pBld->Type->TechLevel < 0 && !pBld->Type->CanBeOccupied && !pBld->Type->ConstructionYard));

				if (!isTechBld)
					continue;

				if (pBld->Owner == pRoleA)
					techA++;
				else if (pBld->Owner == pRoleB)
					techB++;
			}

			if (frame >= 30)
			{
				// Hold victory requires >= 2 tech buildings held continuously for 1200 frames;
				// holding a single tech building contributes partial shaping only.
				if (techA >= 2 && techA > techB)
				{
					ScenarioState.TechHoldFramesA += 30;
					ScenarioState.TechPartialShapeFramesA = std::min(1200, ScenarioState.TechPartialShapeFramesA + 30);
				}
				else
				{
					ScenarioState.TechHoldFramesA = 0;

					if (techA == 1)
						ScenarioState.TechPartialShapeFramesA = std::min(600, ScenarioState.TechPartialShapeFramesA + 15);
					else
						ScenarioState.TechPartialShapeFramesA = std::max(0, ScenarioState.TechPartialShapeFramesA - 15);
				}

				if (techB >= 2 && techB > techA)
				{
					ScenarioState.TechHoldFramesB += 30;
					ScenarioState.TechPartialShapeFramesB = std::min(1200, ScenarioState.TechPartialShapeFramesB + 30);
				}
				else
				{
					ScenarioState.TechHoldFramesB = 0;

					if (techB == 1)
						ScenarioState.TechPartialShapeFramesB = std::min(600, ScenarioState.TechPartialShapeFramesB + 15);
					else
						ScenarioState.TechPartialShapeFramesB = std::max(0, ScenarioState.TechPartialShapeFramesB - 15);
				}
			}

			// Strictly zero-sum around 32768 without branching on totalTech == 0 so destroying neutral
			// tech buildings never produces an instant +32768 reward spike
			const int32_t techDeltaQ16 = (techA - techB) * 10000;
			const int32_t holdDeltaQ16 = static_cast<int32_t>(
				((static_cast<int64_t>(ScenarioState.TechHoldFramesA) - ScenarioState.TechHoldFramesB) * 10000LL) / 1200LL);
			const int32_t partialDeltaQ16 = static_cast<int32_t>(
				((static_cast<int64_t>(ScenarioState.TechPartialShapeFramesA) - ScenarioState.TechPartialShapeFramesB) * 2768LL) / 600LL);
			objA = std::clamp<int32_t>(32768 + techDeltaQ16 + holdDeltaQ16 + partialDeltaQ16, 0, 65536);
			objB = 65536 - objA;

			if (earlyWinAllowed && ScenarioState.TechHoldFramesA >= 1200)
			{
				earlyWinnerIdx = idxA;
				objA = 65536;
				objB = 0;
			}
			else if (earlyWinAllowed && ScenarioState.TechHoldFramesB >= 1200)
			{
				earlyWinnerIdx = idxB;
				objA = 0;
				objB = 65536;
			}

			break;
		}

		case 8: // Naval Coastal Siege
		{
			const int32_t nwA = ComputeHouseNetWorthInt(pRoleA);
			const int32_t nwB = ComputeHouseNetWorthInt(pRoleB);
			const int64_t nwSum = std::max<int64_t>(1LL, static_cast<int64_t>(nwA) + static_cast<int64_t>(nwB));
			const int32_t nwShareA = std::clamp<int32_t>(static_cast<int32_t>((static_cast<int64_t>(nwA) * 65536LL) / nwSum), 0, 65536);

			const int32_t fleetA = CountHouseNavalFleetValue(pRoleA);
			const int32_t fleetB = CountHouseNavalFleetValue(pRoleB);
			const int32_t fleetShareA = (fleetA + fleetB > 0)
				? std::clamp<int32_t>(static_cast<int32_t>((static_cast<int64_t>(fleetA) * 65536LL) / (static_cast<int64_t>(fleetA) + fleetB)), 0, 65536)
				: 32768;

			const int32_t infraA = CountHouseCoastalInfraValue(pRoleA);
			const int32_t infraB = CountHouseCoastalInfraValue(pRoleB);
			const int32_t lostCoastalB = std::max(ScenarioState.RoleBCoastalInfraDestroyed,
				std::max(0, ScenarioState.InitialRoleBCoastalInfra - infraB));
			const int32_t lostCoastalA = std::max(ScenarioState.RoleACoastalInfraDestroyed,
				std::max(0, ScenarioState.InitialRoleACoastalInfra - infraA));
			const int32_t dmgOnB = std::clamp<int32_t>(
				static_cast<int32_t>((static_cast<int64_t>(lostCoastalB) * 65536LL)
					/ std::max<int32_t>(1, ScenarioState.InitialRoleBCoastalInfra)),
				0, 65536);
			const int32_t dmgOnA = std::clamp<int32_t>(
				static_cast<int32_t>((static_cast<int64_t>(lostCoastalA) * 65536LL)
					/ std::max<int32_t>(1, ScenarioState.InitialRoleACoastalInfra)),
				0, 65536);
			const int32_t siegeShareA = std::clamp<int32_t>(32768 + (dmgOnB - dmgOnA) / 2, 0, 65536);

			objA = std::clamp<int32_t>((fleetShareA * 40 + siegeShareA * 40 + nwShareA * 20) / 100, 0, 65536);
			objB = 65536 - objA;

			if (earlyWinAllowed && frame >= 450 && pRoleB->NumShipyards == 0 && CountHouseRefineries(pRoleB) == 0)
			{
				earlyWinnerIdx = idxA;
				objA = 65536;
				objB = 0;
			}
			else if (earlyWinAllowed && frame >= 450 && pRoleA->NumShipyards == 0 && CountHouseRefineries(pRoleA) == 0)
			{
				earlyWinnerIdx = idxB;
				objA = 0;
				objB = 65536;
			}

			break;
		}

		case 9: // Stealth & Detector Counter
		{
			int aliveStealth = 0;
			int aliveStealthWave = 0;
			int detectorsA = 0;
			const bool hasTrueStealth = ScenarioState.InitialRoleBStealth > 0;

			for (auto const pTechno : TechnoClass::Array)
			{
				if (!pTechno || !pTechno->IsAlive || (pTechno->InLimbo && !pTechno->Transporter))
					continue;

				auto const pType = pTechno->GetTechnoType();

				if (!pType)
					continue;

				if (pTechno->Owner == pRoleB)
				{
					const bool isStealthUnit = pType->Cloakable || (pTechno->WhatAmI() == AbstractType::Infantry
						&& static_cast<const InfantryTypeClass*>(pType)->Infiltrate);
					const bool inInitialWave = std::find(ScenarioState.InitialStealthUids.begin(),
						ScenarioState.InitialStealthUids.end(), pTechno->UniqueID) != ScenarioState.InitialStealthUids.end();

					if (isStealthUnit)
						aliveStealth++;

					if (inInitialWave)
						aliveStealthWave++;

					const bool isTargetStealth = hasTrueStealth ? isStealthUnit : inInitialWave;

					if (isTargetStealth && !pTechno->InLimbo)
					{
						const bool damaged = pType->Strength > 0 && pTechno->Health < pType->Strength;

						if (damaged || IsHouseSensorDetectingTechno(pRoleA, pTechno))
							RecordDetectedStealthUid(pTechno->UniqueID);
					}
				}
				else if (pTechno->Owner == pRoleA)
				{
					const bool isDetectorBld = pTechno->WhatAmI() == AbstractType::Building
						&& (static_cast<const BuildingTypeClass*>(pType)->SensorArray
							|| pType->Sensors || pType->DetectDisguise);
					const bool isDetectorUnit = pTechno->WhatAmI() != AbstractType::Building
						&& (pType->Sensors || pType->DetectDisguise
							|| (pTechno->WhatAmI() == AbstractType::Infantry
								&& static_cast<const InfantryTypeClass*>(pType)->Doggie));

					if (isDetectorBld || isDetectorUnit)
						detectorsA++;
				}
			}

			const int initTarget = hasTrueStealth
				? ScenarioState.InitialRoleBStealth
				: std::max(1, static_cast<int>(ScenarioState.InitialStealthUids.size()));
			const int killedTarget = hasTrueStealth
				? std::max(ScenarioState.RoleBStealthDestroyed, std::max(0, initTarget - aliveStealth))
				: std::max(0, initTarget - aliveStealthWave);
			const int32_t killQ16 = std::clamp<int32_t>(
				static_cast<int32_t>((static_cast<int64_t>(killedTarget) * 65536LL) / std::max(1, initTarget)), 0, 65536);

			// Detector credit requires actually detecting, damaging, or killing enemy stealth units
			const int detectedCount = std::min(initTarget,
				std::max(killedTarget, static_cast<int>(ScenarioState.DetectedStealthUids.size())));
			const int32_t detQ16 = (detectorsA >= 1 && detectedCount > 0)
				? std::clamp<int32_t>(
					static_cast<int32_t>((static_cast<int64_t>(detectedCount) * 65536LL) / std::max(1, initTarget)),
					0, 65536)
				: 0;
			const int32_t progressA = std::clamp<int32_t>((killQ16 * 70 + detQ16 * 30) / 100, 0, 65536);

			// Role B earns active score from infiltration and damage inflicted on Role A
			const int32_t aTotalDmgVal = ScenarioState.RoleABldDestroyedVal + ScenarioState.RoleAUnitsDestroyedVal
				+ ComputeHouseLiveDamagedVal(pRoleA, true) + ComputeHouseLiveDamagedVal(pRoleA, false);
			const int32_t infilValB = std::max<int32_t>(0, pRoleB->StolenBuildingsCredits - ScenarioState.InitialStolenCreditsB);
			const int32_t disruptTargetA = std::max<int32_t>(
				3000, ((ScenarioState.InitialRoleABldVal + ScenarioState.InitialRoleACombatVal) * 4) / 10);
			const int32_t progressB = std::clamp<int32_t>(
				static_cast<int32_t>((static_cast<int64_t>(aTotalDmgVal + infilValB * 2) * 65536LL) / disruptTargetA),
				0, 65536);

			const int32_t missionA = std::clamp<int32_t>(32768 + (progressA - progressB) / 2, 0, 65536);
			const int32_t nwShareA = ComputeNormalizedNwShareQ16(
				ComputeHouseNetWorthInt(pRoleA), ScenarioState.InitialRoleANetWorth,
				ComputeHouseNetWorthInt(pRoleB), ScenarioState.InitialRoleBNetWorth);
			objA = std::clamp<int32_t>((missionA * 75 + nwShareA * 25) / 100, 0, 65536);
			objB = 65536 - objA;

			if (earlyWinAllowed && frame >= 600 && killedTarget >= initTarget && detectorsA >= 1
				&& pRoleA->NumConYards > 0 && CountHouseRefineries(pRoleA) > 0)
			{
				earlyWinnerIdx = idxA;
				objA = 65536;
				objB = 0;
			}
			else if (earlyWinAllowed && frame >= 450 && pRoleA->NumConYards == 0
				&& (pRoleA->NumWarFactories == 0 || CountHouseRefineries(pRoleA) == 0))
			{
				earlyWinnerIdx = idxB;
				objA = 0;
				objB = 65536;
			}

			break;
		}

		case 10: // Economy Under Multi-Angle Raid
		{
			const int refsA = CountHouseRefineries(pRoleA);
			const int harvsA = CountHouseHarvestersAndMiners(pRoleA);
			const int32_t oreHarvestedA = GetTotalObservedHarvestIncome(pRoleA);

			const int32_t refQ16 = std::clamp<int32_t>((refsA * 65536) / 2, 0, 65536);
			const int32_t harvQ16 = std::clamp<int32_t>((harvsA * 65536) / 3, 0, 65536);
			const int32_t infraHoldA = (refQ16 + harvQ16) / 2;
			const int32_t oreQ16 = std::clamp<int32_t>(
				static_cast<int32_t>((static_cast<int64_t>(oreHarvestedA) * 65536LL) / 8000LL), 0, 65536);

			// Gate infrastructure credit on active harvesting so A starts at 0 rather than getting a free Frame-1 lead
			const int32_t activeHarvestGateQ16 = std::min<int32_t>(65536, oreQ16 * 2);
			const int32_t infraCreditA = static_cast<int32_t>(
				(static_cast<int64_t>(infraHoldA) * activeHarvestGateQ16) / 65536LL);
			const int32_t progressA = std::clamp<int32_t>((oreQ16 * 50 + infraCreditA * 50) / 100, 0, 65536);

			// Role B scores by destroying Role A's harvesters, refineries, and defenders
			const int initHarvA = std::max(1, ScenarioState.InitialRoleAHarvesters);
			const int harvKilledA = std::max(ScenarioState.RoleAHarvestersDestroyed, std::max(0, initHarvA - harvsA));
			const int32_t harvRaidQ16 = std::clamp<int32_t>(
				static_cast<int32_t>((static_cast<int64_t>(harvKilledA) * 65536LL) / initHarvA), 0, 65536);
			const int32_t baseDmgOnA = ScenarioState.RoleABldDestroyedVal + ComputeHouseLiveDamagedVal(pRoleA, true);
			const int32_t baseRaidQ16 = std::clamp<int32_t>(
				static_cast<int32_t>((static_cast<int64_t>(baseDmgOnA) * 65536LL) / ScenarioState.InitialRoleABldVal),
				0, 65536);
			const int32_t unitDmgOnA = ScenarioState.RoleAUnitsDestroyedVal + ComputeHouseLiveDamagedVal(pRoleA, false);
			const int32_t unitRaidDen = std::max<int32_t>(1, ScenarioState.InitialRoleACombatVal + initHarvA * 1400);
			const int32_t unitRaidQ16 = std::clamp<int32_t>(
				static_cast<int32_t>((static_cast<int64_t>(unitDmgOnA) * 65536LL) / unitRaidDen), 0, 65536);
			const int32_t progressB = std::clamp<int32_t>(
				(harvRaidQ16 * 45 + baseRaidQ16 * 40 + unitRaidQ16 * 15) / 100, 0, 65536);

			const int32_t missionA = std::clamp<int32_t>(32768 + (progressA - progressB) / 2, 0, 65536);
			const int32_t nwShareA = ComputeNormalizedNwShareQ16(
				ComputeHouseNetWorthInt(pRoleA), ScenarioState.InitialRoleANetWorth,
				ComputeHouseNetWorthInt(pRoleB), ScenarioState.InitialRoleBNetWorth);
			objA = std::clamp<int32_t>((missionA * 70 + nwShareA * 30) / 100, 0, 65536);
			objB = 65536 - objA;

			if (earlyWinAllowed
				&& ((frame >= 450 && pRoleB->NumConYards == 0 && pRoleB->NumWarFactories == 0)
					|| (frame >= 2400 && refsA >= 2 && harvsA >= 3 && oreHarvestedA >= 11000
						&& pRoleA->NumConYards > 0 && progressB < 19661)))
			{
				earlyWinnerIdx = idxA;
				objA = 65536;
				objB = 0;
			}
			else if (earlyWinAllowed
				&& ((frame >= 450 && pRoleA->NumConYards == 0 && refsA == 0)
					|| (frame >= 600 && refsA == 0 && harvsA == 0)))
			{
				earlyWinnerIdx = idxB;
				objA = 0;
				objB = 65536;
			}

			break;
		}

		case 11: // Multi-Front Pincer
		{
			const int32_t nwA = ComputeHouseNetWorthInt(pRoleA);
			const int32_t nwB = ComputeHouseNetWorthInt(pRoleB);
			const int64_t sum = std::max<int64_t>(1LL, static_cast<int64_t>(nwA) + static_cast<int64_t>(nwB));
			objA = std::clamp<int32_t>(static_cast<int32_t>((static_cast<int64_t>(nwA) * 65536LL) / sum), 0, 65536);
			objB = 65536 - objA;

			if (earlyWinAllowed && frame >= 450 && pRoleB->NumConYards == 0 && pRoleB->NumWarFactories == 0)
			{
				earlyWinnerIdx = idxA;
				objA = 65536;
				objB = 0;
			}
			else if (earlyWinAllowed && frame >= 450 && pRoleA->NumConYards == 0 && pRoleA->NumWarFactories == 0)
			{
				earlyWinnerIdx = idxB;
				objA = 0;
				objB = 65536;
			}

			break;
		}

		case 14: // Urban Stronghold & Clearing
		{
			const int32_t nwA = ComputeHouseNetWorthInt(pRoleA);
			const int32_t nwB = ComputeHouseNetWorthInt(pRoleB);
			const int64_t sum = std::max<int64_t>(1LL, static_cast<int64_t>(nwA) + static_cast<int64_t>(nwB));
			const int32_t nwShareA = std::clamp<int32_t>(static_cast<int32_t>((static_cast<int64_t>(nwA) * 65536LL) / sum), 0, 65536);

			int garrA = 0;
			int garrB = 0;

			for (auto const pBld : BuildingClass::Array)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || !pBld->Type->CanBeOccupied
					|| pBld->Occupants.Count <= 0)
				{
					continue;
				}

				if (pBld->Owner == pRoleA)
					garrA++;
				else if (pBld->Owner == pRoleB)
					garrB++;
			}

			const int32_t garrShareA = (garrA + garrB > 0)
				? std::clamp<int32_t>((garrA * 65536) / (garrA + garrB), 0, 65536)
				: 32768;
			objA = std::clamp<int32_t>((nwShareA + garrShareA) / 2, 0, 65536);
			objB = 65536 - objA;

			if (earlyWinAllowed && frame >= 450 && pRoleB->NumConYards == 0 && pRoleB->NumWarFactories == 0)
			{
				earlyWinnerIdx = idxA;
				objA = 65536;
				objB = 0;
			}
			else if (earlyWinAllowed && frame >= 450 && pRoleA->NumConYards == 0 && pRoleA->NumWarFactories == 0)
			{
				earlyWinnerIdx = idxB;
				objA = 0;
				objB = 65536;
			}

			break;
		}

		case 12: // Comeback From Behind
		{
			const int32_t nwA = ComputeHouseNetWorthInt(pRoleA);
			const int32_t nwB = std::max(1, ComputeHouseNetWorthInt(pRoleB));
			const int32_t rawShareA = std::clamp<int32_t>(
				static_cast<int32_t>((static_cast<int64_t>(nwA) * 65536LL) / static_cast<int64_t>(nwA + nwB)), 0, 65536);
			const int32_t normShareA = ComputeNormalizedNwShareQ16(
				nwA, ScenarioState.InitialRoleANetWorth, nwB, ScenarioState.InitialRoleBNetWorth);
			objA = std::clamp<int32_t>((normShareA * 70 + rawShareA * 30) / 100, 0, 65536);
			objB = 65536 - objA;

			if (earlyWinAllowed && frame >= 1800 && nwA >= nwB)
			{
				earlyWinnerIdx = idxA;
				objA = 65536;
				objB = 0;
			}
			else if (earlyWinAllowed && frame >= 450 && pRoleA->NumConYards == 0 && pRoleA->NumWarFactories == 0)
			{
				earlyWinnerIdx = idxB;
				objA = 0;
				objB = 65536;
			}

			break;
		}

		case 15: // Multi-Field Ore & MCV Expansion
		{
			const int32_t nwA = ComputeHouseNetWorthInt(pRoleA);
			const int32_t nwB = ComputeHouseNetWorthInt(pRoleB);
			const int64_t sum = std::max<int64_t>(1LL, static_cast<int64_t>(nwA) + static_cast<int64_t>(nwB));
			const int32_t nwShareA = std::clamp<int32_t>(static_cast<int32_t>((static_cast<int64_t>(nwA) * 65536LL) / sum), 0, 65536);

			auto ecoNodesScore = [](const HouseClass* pH) -> int32_t
			{
				int32_t sc = CountHouseRefineries(pH) * 2 + pH->NumConYards * 2;

				for (auto const pBld : pH->Buildings)
				{
					if (pBld && pBld->IsAlive && !pBld->InLimbo && pBld->Type && pBld->Type->ProduceCashAmount > 0)
						sc += 3;
				}

				return sc;
			};

			const int32_t ecoA = ecoNodesScore(pRoleA);
			const int32_t ecoB = ecoNodesScore(pRoleB);
			const int32_t ecoShareA = (ecoA + ecoB > 0)
				? std::clamp<int32_t>((ecoA * 65536) / (ecoA + ecoB), 0, 65536)
				: 32768;
			objA = std::clamp<int32_t>((nwShareA + ecoShareA) / 2, 0, 65536);
			objB = 65536 - objA;

			if (earlyWinAllowed && frame >= 450 && pRoleB->NumConYards == 0 && CountHouseRefineries(pRoleB) == 0)
			{
				earlyWinnerIdx = idxA;
				objA = 65536;
				objB = 0;
			}
			else if (earlyWinAllowed && frame >= 450 && pRoleA->NumConYards == 0 && CountHouseRefineries(pRoleA) == 0)
			{
				earlyWinnerIdx = idxB;
				objA = 0;
				objB = 65536;
			}

			break;
		}

		case 16: // Forward Outpost & Offensive Base-Crawling
		{
			const int32_t nwA = ComputeHouseNetWorthInt(pRoleA);
			const int32_t nwB = ComputeHouseNetWorthInt(pRoleB);
			const int64_t sum = std::max<int64_t>(1LL, static_cast<int64_t>(nwA) + static_cast<int64_t>(nwB));
			const int32_t nwShareA = std::clamp<int32_t>(static_cast<int32_t>((static_cast<int64_t>(nwA) * 65536LL) / sum), 0, 65536);

			int64_t fwdBldA = 0;
			int64_t fwdBldB = 0;

			for (auto const pBld : BuildingClass::Array)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || pBld->Type->Wall)
					continue;

				if (pBld->Owner != pRoleA && pBld->Owner != pRoleB)
					continue;

				const CellStruct c = pBld->GetMapCoords();
				const int dA = ManhattanDistCells(c, ScenarioState.HomeCellA);
				const int dB = ManhattanDistCells(c, ScenarioState.HomeCellB);
				const int dSum = std::max(1, dA + dB);
				const int32_t val = std::max(300, pBld->Type->Cost);

				if (pBld->Owner == pRoleA && dA * 100 >= dSum * 35)
					fwdBldA += (dB < dA) ? (val * 2) : val;
				else if (pBld->Owner == pRoleB && dB * 100 >= dSum * 35)
					fwdBldB += (dA < dB) ? (val * 2) : val;
			}

			const int32_t crawlShareA = (fwdBldA + fwdBldB > 0)
				? std::clamp<int32_t>(static_cast<int32_t>((fwdBldA * 65536LL) / (fwdBldA + fwdBldB)), 0, 65536)
				: 32768;
			objA = std::clamp<int32_t>((nwShareA * 45 + crawlShareA * 55) / 100, 0, 65536);
			objB = 65536 - objA;

			if (earlyWinAllowed && frame >= 450 && pRoleB->NumConYards == 0 && pRoleB->NumWarFactories == 0)
			{
				earlyWinnerIdx = idxA;
				objA = 65536;
				objB = 0;
			}
			else if (earlyWinAllowed && frame >= 450 && pRoleA->NumConYards == 0 && pRoleA->NumWarFactories == 0)
			{
				earlyWinnerIdx = idxB;
				objA = 0;
				objB = 65536;
			}

			break;
		}

		case 17: // Superweapon Race & Counter-Snipe
		case 18: // Spy Infiltration & Spec-Ops Sabotage
		case 19: // Air Strike & Backdoor Drop Offense
		{
			// On S17 (5400-frame drill), deterministically pre-charge granted major combat SWs to 1500 frames (~100s)
			// once tech tree grants them, so both sides genuinely race to snipe AND fire SuperweaponStrikeZone (Prim 11)
			if (ScenarioState.ScenarioId == 17u && frame >= 30 && !ScenarioState.SwPrecharged)
			{
				auto prechargeHouseSw = [](HouseClass* pHouse) noexcept
				{
					if (!pHouse)
						return;

					for (auto const pSuper : pHouse->Supers)
					{
						if (!pSuper || !pSuper->IsPresent || pSuper->IsReady || !pSuper->Type)
							continue;

						if (!IsMajorCombatSuperweaponIndex(pSuper->Type->ArrayIndex))
							continue;

						if (pSuper->GetRechargeTime() >= 1800 && pSuper->RechargeTimer.GetTimeLeft() > 1500)
							pSuper->RechargeTimer.Start(1500);
					}
				};

				prechargeHouseSw(pRoleA);
				prechargeHouseSw(pRoleB);
				ScenarioState.SwPrecharged = true;
			}

			const int32_t nwA = ComputeHouseNetWorthInt(pRoleA);
			const int32_t nwB = ComputeHouseNetWorthInt(pRoleB);
			const int64_t sum = std::max<int64_t>(1LL, static_cast<int64_t>(nwA) + static_cast<int64_t>(nwB));
			const int32_t nwShareA = std::clamp<int32_t>(static_cast<int32_t>((static_cast<int64_t>(nwA) * 65536LL) / sum), 0, 65536);

			const int32_t keyA = CountHouseKeyInfraValue(pRoleA);
			const int32_t keyB = CountHouseKeyInfraValue(pRoleB);
			const int32_t lostKeyB = std::max(ScenarioState.RoleBKeyInfraDestroyed,
				std::max(0, ScenarioState.InitialRoleBKeyInfra - keyB));
			const int32_t lostKeyA = std::max(ScenarioState.RoleAKeyInfraDestroyed,
				std::max(0, ScenarioState.InitialRoleAKeyInfra - keyA));
			const int32_t dmgOnB = std::clamp<int32_t>(
				static_cast<int32_t>((static_cast<int64_t>(lostKeyB) * 65536LL)
					/ std::max<int32_t>(1, ScenarioState.InitialRoleBKeyInfra)),
				0, 65536);
			const int32_t dmgOnA = std::clamp<int32_t>(
				static_cast<int32_t>((static_cast<int64_t>(lostKeyA) * 65536LL)
					/ std::max<int32_t>(1, ScenarioState.InitialRoleAKeyInfra)),
				0, 65536);
			int32_t infraShareA = std::clamp<int32_t>(32768 + (dmgOnB - dmgOnA) / 2, 0, 65536);

			if (ScenarioState.ScenarioId == 18u)
			{
				const int32_t stealDiff = pRoleA->StolenBuildingsCredits - pRoleB->StolenBuildingsCredits;
				const int32_t stealBonus = std::clamp<int32_t>((stealDiff * 65536) / 6000, -16384, 16384);
				infraShareA = std::clamp<int32_t>(infraShareA + stealBonus, 0, 65536);
			}

			const int32_t nwW = (ScenarioState.ScenarioId == 19u) ? 30 : 45;
			const int32_t infraW = 100 - nwW;
			objA = std::clamp<int32_t>((nwShareA * nwW + infraShareA * infraW) / 100, 0, 65536);
			objB = 65536 - objA;

			if (earlyWinAllowed && frame >= 450)
			{
				const bool swWinA = ScenarioState.ScenarioId == 17u && pRoleB->NumConYards == 0 && CountHouseSuperweaponBuildings(pRoleB) == 0;
				const bool swWinB = ScenarioState.ScenarioId == 17u && pRoleA->NumConYards == 0 && CountHouseSuperweaponBuildings(pRoleA) == 0;
				const bool baseWinA = pRoleB->NumConYards == 0 && CountHouseRefineries(pRoleB) == 0;
				const bool baseWinB = pRoleA->NumConYards == 0 && CountHouseRefineries(pRoleA) == 0;

				if (swWinA || baseWinA)
				{
					earlyWinnerIdx = idxA;
					objA = 65536;
					objB = 0;
				}
				else if (swWinB || baseWinB)
				{
					earlyWinnerIdx = idxB;
					objA = 0;
					objB = 65536;
				}
			}

			break;
		}

		case 20: // Blackout & ConYard Emergency Recovery
		{
			const bool hasCyA = pRoleA->ConYards.Count > 0;
			const bool hasPowerA = !pRoleA->HasLowPower() && pRoleA->PowerOutput > 0;
			const bool hasEcoA = hasCyA && CountHouseRefineries(pRoleA) > 0 && CountHouseHarvestersAndMiners(pRoleA) > 0;
			const int milestones = (hasCyA ? 1 : 0) + (hasPowerA ? 1 : 0) + (hasEcoA ? 1 : 0);
			const int32_t recQ16 = (milestones * 65536) / 3;

			// Balance early recovery shaping with counterattack damage so A cannot auto-win passively
			const int32_t bTotalDmgVal = ScenarioState.RoleBBldDestroyedVal + ScenarioState.RoleBUnitsDestroyedVal
				+ ComputeHouseLiveDamagedVal(pRoleB, true) + ComputeHouseLiveDamagedVal(pRoleB, false);
			const int32_t counterTargetB = std::max<int32_t>(
				3000, ((ScenarioState.InitialRoleBBldVal + ScenarioState.InitialRoleBCombatVal) * 4) / 10);
			const int32_t counterQ16 = std::clamp<int32_t>(
				static_cast<int32_t>((static_cast<int64_t>(bTotalDmgVal) * 65536LL) / counterTargetB), 0, 65536);
			const int32_t progressA = std::clamp<int32_t>((recQ16 * 40 + counterQ16 * 60) / 100, 0, 65536);

			// Role B earns active score by disrupting A's base/defenders and denying recovery
			const int32_t aTotalDmgVal = ScenarioState.RoleABldDestroyedVal + ScenarioState.RoleAUnitsDestroyedVal
				+ ComputeHouseLiveDamagedVal(pRoleA, true) + ComputeHouseLiveDamagedVal(pRoleA, false);
			const int32_t disruptTargetA = std::max<int32_t>(
				3000, ((ScenarioState.InitialRoleABldVal + ScenarioState.InitialRoleACombatVal) * 4) / 10);
			const int32_t dmgOnAQ16 = std::clamp<int32_t>(
				static_cast<int32_t>((static_cast<int64_t>(aTotalDmgVal) * 65536LL) / disruptTargetA), 0, 65536);
			const int32_t denyRecQ16 = (frame >= 600 && aTotalDmgVal >= 800) ? (65536 - recQ16) : 0;
			const int32_t progressB = std::clamp<int32_t>((dmgOnAQ16 * 75 + denyRecQ16 * 25) / 100, 0, 65536);

			const int32_t missionA = std::clamp<int32_t>(32768 + (progressA - progressB) / 2, 0, 65536);
			const int32_t nwShareA = ComputeNormalizedNwShareQ16(
				ComputeHouseNetWorthInt(pRoleA), ScenarioState.InitialRoleANetWorth,
				ComputeHouseNetWorthInt(pRoleB), ScenarioState.InitialRoleBNetWorth);
			objA = std::clamp<int32_t>((missionA * 50 + nwShareA * 50) / 100, 0, 65536);
			objB = 65536 - objA;

			if (earlyWinAllowed && frame >= 450)
			{
				if (pRoleB->NumConYards == 0 && CountHouseRefineries(pRoleB) == 0)
				{
					earlyWinnerIdx = idxA;
					objA = 65536;
					objB = 0;
				}
				else if (pRoleA->NumConYards == 0 && CountHouseRefineries(pRoleA) == 0
					&& (frame >= 1200 || (frame >= 600 && CountHouseUndeployedMcvs(pRoleA) == 0)))
				{
					earlyWinnerIdx = idxB;
					objA = 0;
					objB = 65536;
				}
			}

			break;
		}

		case 21: // Tier-3 Heavy Combined-Arms Clash
		{
			const int32_t nwA = ComputeHouseNetWorthInt(pRoleA);
			const int32_t nwB = ComputeHouseNetWorthInt(pRoleB);
			const int64_t sum = std::max<int64_t>(1LL, static_cast<int64_t>(nwA) + static_cast<int64_t>(nwB));
			const int32_t nwShareA = std::clamp<int32_t>(static_cast<int32_t>((static_cast<int64_t>(nwA) * 65536LL) / sum), 0, 65536);

			int64_t heavyA = 0;
			int64_t heavyB = 0;

			for (auto const pFoot : FootClass::Array)
			{
				if (!pFoot || !pFoot->IsAlive || pFoot->InLimbo || pFoot->Transporter)
					continue;

				if (pFoot->Owner != pRoleA && pFoot->Owner != pRoleB)
					continue;

				auto const pType = pFoot->GetTechnoType();

				if (!pType || IsEconomyUnitType(pType) || pType->Cost < 700)
					continue;

				if (pFoot->Owner == pRoleA)
					heavyA += pType->Cost;
				else
					heavyB += pType->Cost;
			}

			const int32_t heavyShareA = (heavyA + heavyB > 0)
				? std::clamp<int32_t>(static_cast<int32_t>((heavyA * 65536LL) / (heavyA + heavyB)), 0, 65536)
				: 32768;
			objA = std::clamp<int32_t>((nwShareA + heavyShareA) / 2, 0, 65536);
			objB = 65536 - objA;

			if (earlyWinAllowed && frame >= 450 && pRoleB->NumConYards == 0 && pRoleB->NumWarFactories == 0)
			{
				earlyWinnerIdx = idxA;
				objA = 65536;
				objB = 0;
			}
			else if (earlyWinAllowed && frame >= 450 && pRoleA->NumConYards == 0 && pRoleA->NumWarFactories == 0)
			{
				earlyWinnerIdx = idxB;
				objA = 0;
				objB = 65536;
			}

			break;
		}

		case 22: // Multi-Island Archipelago Colonization
		{
			const int32_t nwA = ComputeHouseNetWorthInt(pRoleA);
			const int32_t nwB = ComputeHouseNetWorthInt(pRoleB);
			const int64_t sum = std::max<int64_t>(1LL, static_cast<int64_t>(nwA) + static_cast<int64_t>(nwB));
			const int32_t nwShareA = std::clamp<int32_t>(static_cast<int32_t>((static_cast<int64_t>(nwA) * 65536LL) / sum), 0, 65536);

			auto offIslandVal = [](const HouseClass* pH, int homeZone) -> int64_t
			{
				int64_t v = 0;

				for (auto const pBld : pH->Buildings)
				{
					if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || pBld->Type->Naval || pBld->Type->Wall)
						continue;

					const int z = MapClass::Instance.GetMovementZoneType(pBld->GetMapCoords(), MovementZone::Normal, false);

					if (z > 1 && z != homeZone)
						v += std::max(400, pBld->Type->Cost);
				}

				return v;
			};

			const int64_t colA = offIslandVal(pRoleA, ScenarioState.HomeGroundZoneA);
			const int64_t colB = offIslandVal(pRoleB, ScenarioState.HomeGroundZoneB);
			const int32_t colShareA = (colA + colB > 0)
				? std::clamp<int32_t>(static_cast<int32_t>((colA * 65536LL) / (colA + colB)), 0, 65536)
				: 32768;
			objA = std::clamp<int32_t>((nwShareA * 45 + colShareA * 55) / 100, 0, 65536);
			objB = 65536 - objA;

			if (earlyWinAllowed && frame >= 450 && pRoleB->NumConYards == 0 && pRoleB->NumShipyards == 0)
			{
				earlyWinnerIdx = idxA;
				objA = 65536;
				objB = 0;
			}
			else if (earlyWinAllowed && frame >= 450 && pRoleA->NumConYards == 0 && pRoleA->NumShipyards == 0)
			{
				earlyWinnerIdx = idxB;
				objA = 0;
				objB = 65536;
			}

			break;
		}

		default:
		{
			const int32_t nwA = ComputeHouseNetWorthInt(pRoleA);
			const int32_t nwB = ComputeHouseNetWorthInt(pRoleB);
			const int64_t sum = std::max<int64_t>(1LL, static_cast<int64_t>(nwA) + static_cast<int64_t>(nwB));
			objA = std::clamp<int32_t>(static_cast<int32_t>((static_cast<int64_t>(nwA) * 65536LL) / sum), 0, 65536);
			objB = 65536 - objA;

			if (earlyWinAllowed && frame >= 450 && ScenarioState.ScenarioId != 13u
				&& pRoleB->NumConYards == 0 && pRoleB->NumWarFactories == 0)
			{
				earlyWinnerIdx = idxA;
				objA = 65536;
				objB = 0;
			}
			else if (earlyWinAllowed && frame >= 450 && ScenarioState.ScenarioId != 13u
				&& pRoleA->NumConYards == 0 && pRoleA->NumWarFactories == 0)
			{
				earlyWinnerIdx = idxB;
				objA = 0;
				objB = 65536;
			}

			break;
		}
		}

		ScenarioState.ObjectiveQ16[static_cast<size_t>(idxA)] = std::clamp<int32_t>(objA, 0, 65536);
		ScenarioState.ObjectiveQ16[static_cast<size_t>(idxB)] = std::clamp<int32_t>(objB, 0, 65536);

		if (earlyWinnerIdx >= 0 && earlyWinnerIdx < static_cast<int>(MAX_HOUSES))
		{
			outWinnerHouseIdx = static_cast<uint8_t>(earlyWinnerIdx);
			const int8_t pSlot = housePolicySlot[earlyWinnerIdx];
			outWinnerPolicySlot = (pSlot == 0 || pSlot == 1) ? static_cast<uint8_t>(pSlot) : 255u;
			return true;
		}

		return false;
	}
}
