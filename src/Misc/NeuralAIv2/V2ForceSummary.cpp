#include "V2ForceSummary.h"
#include "V2Bridge.h"

#include <AircraftClass.h>
#include <AircraftTypeClass.h>
#include <BuildingClass.h>
#include <BuildingTypeClass.h>
#include <BulletTypeClass.h>
#include <FactoryClass.h>
#include <FootClass.h>
#include <HouseClass.h>
#include <InfantryClass.h>
#include <InfantryTypeClass.h>
#include <MapClass.h>
#include <RulesClass.h>
#include <SuperClass.h>
#include <SuperWeaponTypeClass.h>
#include <TechnoClass.h>
#include <UnitClass.h>
#include <UnitTypeClass.h>
#include <Unsorted.h>
#include <WarheadTypeClass.h>
#include <WeaponTypeClass.h>
#include <Ext/WeaponType/Body.h>
#include <Utilities/GeneralUtils.h>

#include <algorithm>
#include <bit>
#include <cstring>
#include <vector>

namespace NeuralAIv2
{
	namespace
	{
		int32_t ForceMatchSerial = 0;

		struct V2CachedTypeInfo
		{
			V2RoleId Role { V2RoleId::RaiderFast };
			int32_t CombatVal { 0 };
			int32_t AntiAirVal { 0 };
			bool IsHeavySiege { false };
			bool IsAmphibOrAir { false };
			bool IsDetector { false };
			bool Valid { false };
		};

		// Indexed by [kind 0..3][typeArrayIndex] (0=Building, 1=Infantry, 2=Unit, 3=Aircraft)
		std::array<std::vector<V2CachedTypeInfo>, 4> TypeInfoCache {};
		int32_t TypeInfoCacheSerial = -1;

		std::array<V2OwnForceSummary, MAX_HOUSES> HouseForceSummaries {};

		inline int32_t ClampHouseIdx(const HouseClass* pHouse) noexcept
		{
			if (!pHouse)
				return -1;

			if (pHouse->ArrayIndex < 0 || pHouse->ArrayIndex >= static_cast<int>(MAX_HOUSES))
				return -1;

			return pHouse->ArrayIndex;
		}

		// IEEE-754 pure-integer non-negative threshold checks (zero x87/SSE float instructions)
		inline bool DoubleGeThreshold(double value, int64_t ieeeThreshold) noexcept
		{
			const int64_t bits = std::bit_cast<int64_t>(value);
			return bits >= ieeeThreshold;
		}

		inline bool FloatGeThreshold(float value, int32_t ieeeThreshold) noexcept
		{
			const int32_t bits = std::bit_cast<int32_t>(value);
			return bits >= ieeeThreshold;
		}

		inline bool IsVeterancyEliteInt(const TechnoClass* pTech) noexcept
		{
			// IEEE-754 +2.0f == 0x40000000
			return pTech && FloatGeThreshold(pTech->Veterancy.Veterancy, 0x40000000);
		}

		inline int32_t ComputeWeaponRate(const WeaponTypeClass* pWeapon) noexcept
		{
			const int32_t effDmg = GetEffectiveWeaponDamageV2(pWeapon);

			if (effDmg <= 0)
				return 0;

			const int32_t burst = pWeapon->Burst > 1 ? pWeapon->Burst : 1;
			const int32_t rof = pWeapon->ROF > 1 ? pWeapon->ROF : 1;
			return effDmg * burst * 60 / rof;
		}

		inline int32_t ComputeEffectiveWeaponRate(const TechnoTypeClass* pType, const WeaponTypeClass* pWeapon) noexcept
		{
			if (!pWeapon)
				return 0;

			int32_t baseRate = ComputeWeaponRate(pWeapon);

			if (!pType || !pWeapon->Spawner || !pType->Spawns)
				return baseRate;

			const auto* pSpawn = pType->Spawns;
			const int32_t nSpawns = std::max(1, pType->SpawnsNumber);
			int32_t spawnRate = 0;

			if (pSpawn->MissileSpawn)
			{
				int32_t mDmg = 0;

				if (auto const pRules = RulesClass::Instance)
				{
					if (pRules->DMisl.Type == pSpawn)
						mDmg = pRules->DMisl.Damage;
					else if (pRules->V3Rocket.Type == pSpawn)
						mDmg = pRules->V3Rocket.Damage;
					else if (pRules->CMisl.Type == pSpawn)
						mDmg = pRules->CMisl.Damage;
				}

				if (mDmg <= 0)
				{
					if (auto const* pSW = pSpawn->GetWeapon(0, false).WeaponType; GetEffectiveWeaponDamageV2(pSW) > 0)
						mDmg = GetEffectiveWeaponDamageV2(pSW);
					else
						mDmg = std::max(GetEffectiveWeaponDamageV2(pWeapon), 150);
				}

				const int32_t effRof = std::max<int32_t>(30, std::max(pWeapon->ROF, pType->SpawnRegenRate / nSpawns));
				spawnRate = static_cast<int32_t>(static_cast<int64_t>(mDmg) * nSpawns * 60 / effRof);
			}
			else if (auto const* pSW = pSpawn->GetWeapon(0, false).WeaponType; GetEffectiveWeaponDamageV2(pSW) > 0)
			{
				// Scale aircraft spawner fire rate conservatively (/2) for sortie flight turnaround
				spawnRate = (ComputeWeaponRate(pSW) * nSpawns) / 2;
			}

			return std::max(baseRate, spawnRate);
		}

		int32_t ComputeCombatValueInt(const TechnoTypeClass* pType, bool requireAntiAir) noexcept
		{
			if (!pType)
				return 0;

			int32_t rate = 0;

			for (size_t i = 0; i < 2; ++i)
			{
				const auto& ws = pType->GetWeapon(i, false);
				const auto* pW = ws.WeaponType;

				if (!pW)
					continue;

				if (requireAntiAir && (!pW->Projectile || !pW->Projectile->AA))
					continue;

				rate = std::max(rate, ComputeEffectiveWeaponRate(pType, pW));
			}

			if (requireAntiAir && rate <= 0)
				return 0;

			const int32_t raw = pType->Cost / 25 + pType->Strength / 25 + std::clamp(rate / 4, 0, 100);
			return std::clamp(raw, 4, 260);
		}

		bool IsMainBattleTankInt(const UnitTypeClass* pUnitType) noexcept
		{
			if (!pUnitType || pUnitType->Naval || pUnitType->Category != Category::AFV)
				return false;

			const auto& ws0 = pUnitType->GetWeapon(0, false);
			const auto* pW = ws0.WeaponType;

			if (!pW || !pW->Warhead || pW->Suicide || pW->Warhead->Parasite
				|| pW->Warhead->MindControl || pW->Warhead->Psychedelic)
			{
				return false;
			}

			if (pW->Projectile && !pW->Projectile->AG)
				return false;

			if (pW->Range <= 2 * Unsorted::LeptonsPerCell)
				return false;

			const int32_t effDmg = GetEffectiveWeaponDamageV2(pW);

			if (effDmg <= 0 && !(pUnitType->OpenTopped && pUnitType->Passengers > 0))
				return false;

			if (effDmg <= 5 || (pUnitType->OpenTopped && pUnitType->Passengers > 0))
				return true;

			// Heavy armor index is Armor::Heavy; 0.50 in IEEE-754 double is 0x3FE0000000000000.
			// Read via GeneralUtils::GetWarheadVersusArmor so Ares/Phobos custom Verses are honored accurately.
			return DoubleGeThreshold(
				GeneralUtils::GetWarheadVersusArmor(const_cast<WarheadTypeClass*>(pW->Warhead), Armor::Heavy),
				0x3FE0000000000000LL);
		}

		V2RoleId ClassifyRoleInt(const TechnoTypeClass* pType) noexcept
		{
			if (!pType)
				return V2RoleId::RaiderFast;

			const auto what = pType->WhatAmI();

			if (what == AbstractType::UnitType)
			{
				const auto* pUnit = static_cast<const UnitTypeClass*>(pType);

				if (pUnit->Harvester || pUnit->ResourceGatherer || pUnit->Enslaves != nullptr)
					return V2RoleId::HarvesterMCV;

				// Base deployers: MCVs, CABAL Nanocores (ROBOTEGG_*), and unarmed mobile factories (MOBWARG/MOBWARN/NAFIST).
				// Armed deployable siege units (Artillery, Tick Tank, Limpet) fall through to combat roles.
				if (pUnit->DeploysInto && !pUnit->DeploysInto->Insignificant && !pUnit->DeploysInto->InvisibleInGame)
				{
					const auto* pDW0 = pUnit->GetWeapon(0, false).WeaponType;
					const auto* pDW1 = pUnit->GetWeapon(1, false).WeaponType;
					const bool hasWeapon = GetEffectiveWeaponDamageV2(pDW0) > 0 || GetEffectiveWeaponDamageV2(pDW1) > 0;

					if (pUnit->DeploysInto->ConstructionYard || !hasWeapon)
						return V2RoleId::HarvesterMCV;
				}

				if (pUnit->Passengers >= 3 && !pUnit->OpenTopped
					&& !NeuralAIv1Muscles::HasNoManualTransportTags(pUnit))
				{
					const auto* pW0 = pUnit->GetWeapon(0, false).WeaponType;
					const auto* pW1 = pUnit->GetWeapon(1, false).WeaponType;
					const bool hasCombatWeapon = GetEffectiveWeaponDamageV2(pW0) > 1 || GetEffectiveWeaponDamageV2(pW1) > 1;

					if (!hasCombatWeapon)
						return V2RoleId::TransportCarryall;

					// Airborne closed multi-seat transports with only a light self-defense weapon
					// belong to TransportCarryall, not AirStrike.
					const bool isAirborneTransport = pUnit->JumpJet
						|| pUnit->MovementZone == MovementZone::Fly
						|| pUnit->ConsideredAircraft;

					if (isAirborneTransport)
					{
						auto isHeavyGunshipWeapon = [](const WeaponTypeClass* pW) noexcept -> bool
						{
							const int32_t effDmg = GetEffectiveWeaponDamageV2(pW);

							if (effDmg <= 1)
								return false;

							if (effDmg >= 50 || pW->Range >= 7 * Unsorted::LeptonsPerCell)
								return true;

							if (pW->Warhead)
							{
								// Use GeneralUtils::GetWarheadVersusArmor so Ares/Phobos custom armor Verses are read accurately
								if (DoubleGeThreshold(
									GeneralUtils::GetWarheadVersusArmor(const_cast<WarheadTypeClass*>(pW->Warhead), Armor::Heavy),
									0x3FE0000000000000LL))
								{
									return true;
								}
							}

							return false;
						};

						if (!isHeavyGunshipWeapon(pW0) && !isHeavyGunshipWeapon(pW1))
							return V2RoleId::TransportCarryall;
					}
				}
			}

			if (what == AbstractType::AircraftType)
			{
				const auto* pAir = static_cast<const AircraftTypeClass*>(pType);

				if (pAir->Carryall)
					return V2RoleId::TransportCarryall;

				if (pAir->Passengers >= 3 && !NeuralAIv1Muscles::HasNoManualTransportTags(pAir))
				{
					const auto* pW0 = pAir->GetWeapon(0, false).WeaponType;
					const auto* pW1 = pAir->GetWeapon(1, false).WeaponType;
					const bool hasCombatWeapon = GetEffectiveWeaponDamageV2(pW0) > 0 || GetEffectiveWeaponDamageV2(pW1) > 0;

					if (!hasCombatWeapon)
						return V2RoleId::TransportCarryall;
				}
			}

			// Airborne units (aircraft, jumpjet, fly)
			if (what == AbstractType::AircraftType || pType->JumpJet
				|| pType->MovementZone == MovementZone::Fly || pType->ConsideredAircraft)
			{
				int32_t aaRate = 0;
				int32_t agRate = 0;

				for (size_t i = 0; i < 2; ++i)
				{
					const auto* pW = pType->GetWeapon(i, false).WeaponType;

					if (GetEffectiveWeaponDamageV2(pW) <= 0)
						continue;

					const int32_t r = ComputeWeaponRate(pW);

					if (pW->Projectile && pW->Projectile->AA)
						aaRate = std::max(aaRate, r);

					if (!pW->Projectile || pW->Projectile->AG)
						agRate = std::max(agRate, r);
				}

				if (aaRate > 0 && (agRate == 0 || aaRate >= agRate))
					return V2RoleId::AirInterceptor;

				return V2RoleId::AirStrike;
			}

			// Naval units
			if (what == AbstractType::UnitType && pType->Naval)
			{
				const auto* pW0 = pType->GetWeapon(0, false).WeaponType;
				const auto* pW1 = pType->GetWeapon(1, false).WeaponType;
				auto surfaceWeaponRange = [](const WeaponTypeClass* pW) noexcept -> int32_t
				{
					if (GetEffectiveWeaponDamageV2(pW) <= 0)
						return 0;

					// Exclude AA-only weapons (AA=yes, AG=no) such as FlakWeapon / Medusa from NavalSiege range
					if (pW->Projectile && pW->Projectile->AA && !pW->Projectile->AG)
						return 0;

					return pW->Range;
				};
				const int32_t maxSurfaceRange = std::max(surfaceWeaponRange(pW0), surfaceWeaponRange(pW1));
				const bool isLongRangeNavalSpawner = pType->Spawns != nullptr
					&& maxSurfaceRange >= 12 * Unsorted::LeptonsPerCell;

				if (isLongRangeNavalSpawner)
					return V2RoleId::NavalSiege;

				if (pType->Underwater || pType->Cloakable || (pType->Sensors && pType->Cost < 1200))
					return V2RoleId::SubASW;

				if (maxSurfaceRange >= 10 * Unsorted::LeptonsPerCell || pType->Cost >= 1500)
					return V2RoleId::NavalSiege;

				return V2RoleId::NavalSurface;
			}

			// Infantry
			if (what == AbstractType::InfantryType)
			{
				const auto* pInf = static_cast<const InfantryTypeClass*>(pType);

				if (pInf->Slaved)
					return V2RoleId::HarvesterMCV;

				const auto* pW0 = pInf->GetWeapon(0, false).WeaponType;
				const auto* pW1 = pInf->GetWeapon(1, false).WeaponType;

				const bool specWeapon = (pW0 && pW0->Warhead && (pW0->Warhead->MindControl || pW0->Warhead->Temporal || pW0->Warhead->Parasite));

				if (pInf->Engineer || (pInf->Infiltrate && pInf->Agent) || pInf->Thief || pInf->VehicleThief
					|| pInf->C4 || pInf->Ivan || pInf->Infiltrate || specWeapon)
				{
					return V2RoleId::SpecOpsEngSpy;
				}

				const bool hasAA = (pW0 && pW0->Projectile && pW0->Projectile->AA)
					|| (pW1 && pW1->Projectile && pW1->Projectile->AA);
				const bool hasAG = (pW0 && (!pW0->Projectile || pW0->Projectile->AG))
					|| (pW1 && (!pW1->Projectile || pW1->Projectile->AG));

				if (hasAA && !hasAG)
					return V2RoleId::AntiAir;

				return V2RoleId::InfantryGarrison;
			}

			// Ground vehicles
			if (what == AbstractType::UnitType)
			{
				const auto* pUnit = static_cast<const UnitTypeClass*>(pType);
				const auto* pW0 = pUnit->GetWeapon(0, false).WeaponType;
				const auto* pW1 = pUnit->GetWeapon(1, false).WeaponType;

				if ((pW0 && (pW0->Suicide || (pW0->Warhead && (pW0->Warhead->MindControl || pW0->Warhead->Temporal || pW0->Warhead->Parasite))))
					|| pUnit->GapGenerator
					|| (pUnit->DeploysInto && pUnit->DeploysInto->SensorArray))
				{
					return V2RoleId::SpecOpsEngSpy;
				}

				const bool w0Arty = pW0 && (!pW0->Projectile || pW0->Projectile->AG)
					&& (pW0->Range >= 8 * Unsorted::LeptonsPerCell || pW0->Spawner
						|| (pW0->Warhead && (pW0->Warhead->Sonic || FloatGeThreshold(pW0->Warhead->CellSpread, 0x3FC00000))));
				const bool w1Arty = pW1 && (!pW1->Projectile || pW1->Projectile->AG)
					&& (pW1->Range >= 8 * Unsorted::LeptonsPerCell || pW1->Spawner);

				if (w0Arty || w1Arty)
					return V2RoleId::ArtillerySiege;

				const bool isMbt = IsMainBattleTankInt(pUnit);

				if (!isMbt && ComputeCombatValueInt(pType, true) > 0)
					return V2RoleId::AntiAir;

				if (isMbt)
					return V2RoleId::MBT;

				if (pW0 && pW0->Warhead)
				{
					auto* const pWH0 = const_cast<WarheadTypeClass*>(pW0->Warhead);
					const bool strongVsInf = DoubleGeThreshold(
						GeneralUtils::GetWarheadVersusArmor(pWH0, Armor::None), 0x3FE8000000000000LL);
					const bool weakVsHeavy = !DoubleGeThreshold(
						GeneralUtils::GetWarheadVersusArmor(pWH0, Armor::Heavy), 0x3FD8000000000000LL);

					if (strongVsInf && weakVsHeavy)
						return V2RoleId::AntiInfantry;
				}
			}

			return V2RoleId::RaiderFast;
		}

		const V2CachedTypeInfo& LookupTypeInfo(const TechnoTypeClass* pType) noexcept
		{
			static const V2CachedTypeInfo EmptyInfo {};

			if (!pType)
				return EmptyInfo;

			if (TypeInfoCacheSerial != ForceMatchSerial)
			{
				TypeInfoCacheSerial = ForceMatchSerial;

				for (auto& vec : TypeInfoCache)
					vec.clear();
			}

			size_t kind = 4u;
			int32_t idx = pType->GetArrayIndex();

			switch (pType->WhatAmI())
			{
			case AbstractType::BuildingType:
				kind = 0u;
				break;
			case AbstractType::InfantryType:
				kind = 1u;
				break;
			case AbstractType::UnitType:
				kind = 2u;
				break;
			case AbstractType::AircraftType:
				kind = 3u;
				break;
			default:
				return EmptyInfo;
			}

			if (idx < 0 || idx >= 4096)
				return EmptyInfo;

			auto& vec = TypeInfoCache[kind];

			if (static_cast<size_t>(idx) >= vec.size())
				vec.resize(static_cast<size_t>(idx) + 1u);

			auto& info = vec[static_cast<size_t>(idx)];

			if (!info.Valid)
			{
				info.Role = ClassifyRoleInt(pType);
				info.CombatVal = ComputeCombatValueInt(pType, false);
				info.AntiAirVal = ComputeCombatValueInt(pType, true);

				const auto* pW0 = pType->GetWeapon(0, false).WeaponType;
				info.IsHeavySiege = (kind == 2u && !pType->ResourceGatherer
					&& (pType->Cost >= 1000 || (pW0 && (pW0->Range >= 8 * Unsorted::LeptonsPerCell || pW0->Spawner))));
				info.IsAmphibOrAir = (kind == 3u) || pType->JumpJet || pType->MovementZone == MovementZone::Fly
					|| pType->SpeedType == SpeedType::Amphibious
					|| pType->MovementZone == MovementZone::Amphibious
					|| pType->MovementZone == MovementZone::AmphibiousCrusher
					|| pType->MovementZone == MovementZone::AmphibiousDestroyer;
				info.IsDetector = pType->Sensors || pType->DetectDisguise
					|| (kind == 0u && static_cast<const BuildingTypeClass*>(pType)->SensorArray);
				info.Valid = true;
			}

			return info;
		}

		bool IsUnitAfflicted(const TechnoClass* pTech) noexcept
		{
			if (!pTech)
				return false;

			if (pTech->IsUnderEMP() || pTech->MindControlledBy != nullptr
				|| pTech->TemporalTargetingMe != nullptr || pTech->AttachedBomb != nullptr)
			{
				return true;
			}

			if (pTech->WhatAmI() == AbstractType::Unit || pTech->WhatAmI() == AbstractType::Infantry)
			{
				const auto* pFoot = static_cast<const FootClass*>(pTech);

				if (pFoot->ParasiteEatingMe != nullptr)
					return true;
			}

			return false;
		}

		int32_t CountFreeAirDocksConst(const BuildingClass* pBld) noexcept
		{
			if (!pBld || !pBld->Type || pBld->Type->NumberOfDocks <= 0)
				return 0;

			int32_t occupied = 0;

			for (int32_t i = 0; i < pBld->RadioLinks.Capacity; ++i)
			{
				if (pBld->RadioLinks.Items && pBld->RadioLinks.Items[i] != nullptr)
					occupied++;
			}

			return std::max<int32_t>(0, pBld->Type->NumberOfDocks - occupied);
		}
	}

	void ResetForceSummaryForMatch() noexcept
	{
		ForceMatchSerial++;
		TypeInfoCacheSerial = -1;

		for (auto& vec : TypeInfoCache)
			vec.clear();

		for (auto& sum : HouseForceSummaries)
			sum = V2OwnForceSummary {};
	}

	int32_t GetEffectiveWeaponDamageV2(const WeaponTypeClass* pWeapon) noexcept
	{
		if (!pWeapon)
			return 0;

		if (pWeapon->Damage < 0)
			return pWeapon->Damage;

		int32_t eff = pWeapon->Damage;

		if (pWeapon->AmbientDamage > 0)
		{
			bool isClassicSonic = false;

			if (auto const pExt = WeaponTypeExt::TryFetch(pWeapon))
				isClassicSonic = pExt->IsClassicSonic.Get();

			if (pWeapon->IsRailgun)
			{
				// Railguns (e.g. MechRailgun, LtRail) configure literal shot damage in AmbientDamage with Damage=0.
				eff = std::max(eff, static_cast<int32_t>(pWeapon->AmbientDamage));
			}
			else if (pWeapon->IsSonic || isClassicSonic)
			{
				// Classic/YR sonic waves apply AmbientDamage across multiple pulse ticks along the beam.
				eff = std::max(eff, std::clamp(static_cast<int32_t>(pWeapon->AmbientDamage) * 20, 40, 160));
			}
			else if (pWeapon->Damage == 0)
			{
				// Particle-stream weapons (e.g. FireballLauncher2) deal AmbientDamage across multiple particles.
				const int32_t mult = pWeapon->AttachedParticleSystem != nullptr ? 3 : 1;
				eff = std::max(eff, static_cast<int32_t>(pWeapon->AmbientDamage) * mult);
			}
		}

		return eff;
	}

	V2RoleId GetCachedRoleId(const TechnoTypeClass* pType) noexcept
	{
		return LookupTypeInfo(pType).Role;
	}

	int32_t GetCombatValueV2(const TechnoTypeClass* pType, bool requireAntiAir) noexcept
	{
		const auto& info = LookupTypeInfo(pType);
		return requireAntiAir ? info.AntiAirVal : info.CombatVal;
	}

	V2CommitState ClassifyV2CommitState(const HouseClass* pHouse, const TechnoClass* pTechno) noexcept
	{
		if (!pHouse || !pTechno)
			return V2CommitState::Idle;

		const auto* pType = pTechno->GetTechnoType();

		if (pTechno->CurrentMission == Mission::Repair || pTechno->QueuedMission == Mission::Repair)
			return V2CommitState::Repairing;

		if (pTechno->Target != nullptr || pTechno->CurrentMission == Mission::Attack)
			return V2CommitState::Engaged;

		if (GetUnitTaskId(pHouse, pTechno->UniqueID) != V2TaskNone)
			return V2CommitState::InV2Task;

		if (pTechno->WhatAmI() == AbstractType::Unit || pTechno->WhatAmI() == AbstractType::Infantry
			|| pTechno->WhatAmI() == AbstractType::Aircraft)
		{
			const auto* pFoot = static_cast<const FootClass*>(pTechno);

			if (pFoot->Destination != nullptr
				|| pTechno->CurrentMission == Mission::Move
				|| pTechno->CurrentMission == Mission::Enter
				|| pTechno->CurrentMission == Mission::Unload
				|| pTechno->CurrentMission == Mission::Harvest)
			{
				if (pType && pType->Strength > 0 && pTechno->Health * 100 < pType->Strength * 40
					&& pTechno->CurrentMission == Mission::Move)
				{
					return V2CommitState::Repairing;
				}

				return V2CommitState::InTransit;
			}
		}

		return V2CommitState::Idle;
	}

	void UpdateOwnForceSummary(const HouseClass* pHouse, V2SpatialGraph& graph) noexcept
	{
		const int32_t hIdx = ClampHouseIdx(pHouse);

		if (hIdx < 0)
			return;

		auto& sum = HouseForceSummaries[static_cast<size_t>(hIdx)];
		sum = V2OwnForceSummary {};
		sum.MatchSerial = ForceMatchSerial;
		sum.LastUpdateFrame = Unsorted::CurrentFrame;
		sum.OwnTechTier = (pHouse->NumWarFactories > 0 || pHouse->NumBarracks > 0) ? 0 : -60;

		for (uint8_t i = 0u; i < graph.NodeCount; ++i)
		{
			auto& st = graph.NodeStats[i];
			st.OwnBuildingCost = 0;
			st.OwnConYardOrMcvCount = 0;
			st.OwnRefineryCount = 0;
			st.OwnHarvesterCount = 0;
			st.OwnProductionCount = 0;
			st.OwnGroundDefVal = 0;
			st.OwnAADefVal = 0;
			st.OwnGroundPower = 0;
			st.OwnNavalPower = 0;
			st.OwnAirPower = 0;
			st.AlliedPresenceVal = 0;
		}

		// Single pass over TechnoClass::Array populating both ForceRole[14] and SpatialNode[0..23] own/allied stats
		for (const auto* pTech : TechnoClass::Array)
		{
			if (!pTech || pTech->InLimbo || !pTech->IsAlive || !pTech->Owner)
				continue;

			const auto* pOwner = pTech->Owner;
			const auto* pType = pTech->GetTechnoType();

			if (!pType)
				continue;

			const CellStruct cell = pTech->GetMapCoords();
			const auto& info = LookupTypeInfo(pType);

			if (pOwner != pHouse)
			{
				if (pHouse->IsAlliedWith(pOwner))
				{
					const uint8_t n = FindNearestSpatialNode(graph, cell, 256);

					if (n < graph.NodeCount)
						graph.NodeStats[n].AlliedPresenceVal += info.CombatVal + (pTech->WhatAmI() == AbstractType::Building ? 15 : 0);
				}

				continue;
			}

			const int32_t strength = pType->Strength > 0 ? pType->Strength : 1;
			const int32_t hpQ10 = std::clamp(pTech->Health * ACT_ONE / strength, 0, ACT_ONE);
			const int32_t cost = std::max<int32_t>(0, pType->Cost);
			sum.TotalNetWorth += cost;
			sum.OwnAACapacity += info.AntiAirVal;

			if (IsVeterancyEliteInt(pTech))
				sum.OwnEliteUnits++;

			if (pTech->MindControlledBy != nullptr)
				sum.OwnParasitedOrMindCtrl++;

			if (pTech->TemporalTargetingMe != nullptr || pTech->AttachedBomb != nullptr)
				sum.OwnTemporaledOrBombed++;

			if (info.IsDetector)
				sum.OwnDetectorCoverage += std::max<int32_t>(4, pType->SensorsSight > 0 ? pType->SensorsSight : pType->Sight);

			const uint8_t nearNode = FindNearestSpatialNode(graph, cell);

			if (pTech->WhatAmI() == AbstractType::Building)
			{
				const auto* pBld = static_cast<const BuildingClass*>(pTech);
				const auto* pBT = pBld->Type;

				if (!pBT)
					continue;

				if (hpQ10 < 768)
					sum.OwnDamagedBuildings++;

				if (pBT->PowerBonus > pBT->PowerDrain)
					sum.OwnPowerPlants++;

				if (pBT->TechLevel >= 7 || pBT->SpySat)
					sum.OwnTechTier = 100;
				else if (pBT->Radar || pBT->Factory == AbstractType::AircraftType || pBT->TechLevel >= 4)
					sum.OwnTechTier = std::max<int32_t>(sum.OwnTechTier, 55);
				else if (pBT->Factory != AbstractType::None || pBT->TechLevel >= 2)
					sum.OwnTechTier = std::max<int32_t>(sum.OwnTechTier, 25);

				if (pBT->Bunker || pBT->Grinding)
					sum.OwnBunkerOrGrinderCount++;

				if (pBT->NumberOfDocks > 0 && (pBT->Factory == AbstractType::AircraftType || pBT->Helipad))
					sum.OwnFreeAirDocks += CountFreeAirDocksConst(pBld);

				if (nearNode < graph.NodeCount)
				{
					auto& st = graph.NodeStats[nearNode];
					int32_t ownBldVal = cost;

					if (ownBldVal <= 0 && !pBT->InvisibleInGame && !pBT->Wall && !pBT->FirestormWall
						&& !pBT->Gate && !pBT->LaserFence && !pBT->LaserFencePost
						&& (!pBT->Insignificant || pBT->Capturable))
					{
						ownBldVal = pBT->Insignificant ? 300 : ((pBT->BaseNormal || pBT->ConstructionYard) ? 1000 : 500);
					}

					st.OwnBuildingCost += ownBldVal;

					if (pBT->ConstructionYard)
						st.OwnConYardOrMcvCount++;

					if (pBT->Refinery || pBT->ResourceDestination || pBT->ProduceCashAmount > 0)
						st.OwnRefineryCount++;

					if (pBT->Factory != AbstractType::None)
						st.OwnProductionCount++;

					if (pBT->IsBaseDefense)
					{
						st.OwnGroundDefVal += info.CombatVal;
						st.OwnAADefVal += info.AntiAirVal;
					}
				}

				continue;
			}

			// Mobile own unit / infantry / aircraft (skip enslaved miner workers controlled by their SlaveOwner)
			if (pTech->SlaveOwner != nullptr || pType->Slaved)
				continue;

			const V2RoleId role = info.Role;
			const size_t rIdx = static_cast<size_t>(role);
			const V2CommitState state = ClassifyV2CommitState(pHouse, pTech);
			const size_t sIdx = static_cast<size_t>(state);
			auto& acc = sum.Roles[rIdx];

			acc.TotalCount++;
			acc.TotalCost += cost;
			acc.TotalCombatVal += info.CombatVal;
			acc.SumHealthQ10 += hpQ10;

			if (IsVeterancyEliteInt(pTech))
				acc.EliteCount++;

			acc.StateCount[sIdx]++;
			acc.StateCost[sIdx] += cost;
			acc.StateHealthQ10[sIdx] += hpQ10;

			if (state == V2CommitState::InV2Task)
				sum.OwnActiveV2Units++;

			if (role != V2RoleId::HarvesterMCV)
			{
				sum.TotalCombatUnits++;
				sum.TotalCombatValue += info.CombatVal;
			}
			else
			{
				if (pType->DeploysInto && pType->DeploysInto->ConstructionYard)
					sum.OwnMcvs++;

				if (hpQ10 < 870)
					sum.OwnDamagedHarvesters++;
			}

			if (pTech->WhatAmI() == AbstractType::Unit && role != V2RoleId::HarvesterMCV && cost >= 700 && hpQ10 < 768)
				sum.OwnDamagedVehicles++;

			if (info.IsHeavySiege)
				sum.OwnHeavySiegeValue += info.CombatVal;

			if (role == V2RoleId::TransportCarryall)
				sum.OwnTransportCapacity += std::max<int32_t>(1, pType->Passengers);

			if (pTech->WhatAmI() == AbstractType::Unit || pTech->WhatAmI() == AbstractType::Infantry)
			{
				const auto* pFoot = static_cast<const FootClass*>(pTech);

				if (pFoot->ParasiteEatingMe != nullptr)
					sum.OwnParasitedOrMindCtrl++;
			}

			int16_t fwdQ10 = 0;
			int16_t rightQ10 = 0;
			uint16_t distQ10 = 0u;
			graph.ProjectCell(cell, fwdQ10, rightQ10, distQ10);

			if (state == V2CommitState::Idle)
			{
				acc.IdleSumFwdQ10 += fwdQ10;
				acc.IdleSumRightQ10 += rightQ10;
				acc.IdleSumDistQ10 += distQ10;
				acc.IdlePosCount++;
			}
			else
			{
				acc.BusySumFwdQ10 += fwdQ10;
				acc.BusySumRightQ10 += rightQ10;
				acc.BusySumDistQ10 += distQ10;
				acc.BusyPosCount++;
			}

			if (nearNode < graph.NodeCount)
			{
				acc.NodeCounts[nearNode]++;
				auto& st = graph.NodeStats[nearNode];

				if (role == V2RoleId::HarvesterMCV)
				{
					if (pType->DeploysInto && pType->DeploysInto->ConstructionYard)
						st.OwnConYardOrMcvCount++;
					else
						st.OwnHarvesterCount++;
				}
				else if (role == V2RoleId::NavalSurface || role == V2RoleId::NavalSiege || role == V2RoleId::SubASW)
				{
					st.OwnNavalPower += info.CombatVal;
				}
				else if (role == V2RoleId::AirStrike || role == V2RoleId::AirInterceptor)
				{
					st.OwnAirPower += info.CombatVal;
				}
				else
				{
					st.OwnGroundPower += info.CombatVal;
				}

				st.OwnAADefVal += info.AntiAirVal;
			}

			if (info.AntiAirVal > 0)
				acc.AACapableCount++;

			if (info.IsAmphibOrAir)
				acc.AmphibAirCount++;

			if (pType->Ammo <= 0 || pTech->Ammo > 0)
				acc.AmmoReadyCount++;

			if (pTech->Passengers.NumPassengers > 0)
				acc.LoadedCount++;

			const int32_t unitZone = MapClass::Instance.GetMovementZoneType(cell, MovementZone::Normal, pTech->OnBridge);

			if (unitZone == graph.HomeGroundZone)
				acc.HomeZoneCount++;
			else if (unitZone > 1)
				acc.IslandZoneCount++;

			if (IsUnitAfflicted(pTech))
				acc.AfflictedCount++;
		}

		// Count ready own superweapons
		for (const auto* pSuper : pHouse->Supers)
		{
			if (pSuper && pSuper->Type && pSuper->Type->DisableableFromShell && pSuper->IsReady)
				sum.OwnReadySupers++;
		}

		// Short scan over FactoryClass::Array for in-production role counts and busy queue mask
		for (const auto* pFactory : FactoryClass::Array)
		{
			if (!pFactory || pFactory->Owner != pHouse || !pFactory->Object)
				continue;

			const auto* pObj = pFactory->Object;
			const auto* pType = pObj->GetTechnoType();

			if (!pType)
				continue;

			switch (pObj->WhatAmI())
			{
			case AbstractType::Building:
				sum.FactoryBusyMask |= (1u << 0);
				break;
			case AbstractType::Infantry:
				sum.FactoryBusyMask |= (1u << 1);
				sum.Roles[static_cast<size_t>(GetCachedRoleId(pType))].InProdCount++;
				break;
			case AbstractType::Unit:
				sum.FactoryBusyMask |= pType->Naval ? (1u << 3) : (1u << 2);
				sum.Roles[static_cast<size_t>(GetCachedRoleId(pType))].InProdCount++;
				break;
			case AbstractType::Aircraft:
				sum.FactoryBusyMask |= (1u << 4);
				sum.Roles[static_cast<size_t>(GetCachedRoleId(pType))].InProdCount++;
				break;
			default:
				break;
			}
		}
	}

	const V2OwnForceSummary& GetForceSummary(const HouseClass* pHouse) noexcept
	{
		const int32_t hIdx = ClampHouseIdx(pHouse);
		return HouseForceSummaries[static_cast<size_t>(hIdx >= 0 ? hIdx : 0)];
	}
}
