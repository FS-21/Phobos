#include "V2Observation.h"
#include "V2ForceSummary.h"
#include "V2TaskManager.h"

#include <AircraftClass.h>
#include <AircraftTypeClass.h>
#include <BuildingClass.h>
#include <BuildingTypeClass.h>
#include <BulletTypeClass.h>
#include <CellClass.h>
#include <FactoryClass.h>
#include <GameModeOptionsClass.h>
#include <HouseClass.h>
#include <InfantryClass.h>
#include <InfantryTypeClass.h>
#include <MapClass.h>
#include <RulesClass.h>
#include <ScenarioClass.h>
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
#include <Ext/TechnoType/Body.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>

namespace NeuralAIv2
{
	namespace
	{
		constexpr uint64_t ComputeSchemaFnv1a64(const char* pText) noexcept
		{
			uint64_t hash = 14695981039346656037ULL;

			for (size_t i = 0; pText[i] != '\0'; ++i)
			{
				hash ^= static_cast<uint8_t>(pText[i]);
				hash *= 1099511628211ULL;
			}

			return hash;
		}

		constexpr uint64_t FeatureSchemaHashV2 = ComputeSchemaFnv1a64(
			"PHV2_SCHEMA_V2_SIT192_TOK62x64_CAND227x16_EDGE24x24_ROLES14_EVENTS16_HIST8");

		struct V2IncomeSample
		{
			int32_t Frame { -100000 };
			int32_t Money { 0 };
		};

		struct V2HouseObsState
		{
			std::array<V2HistoryPickEntry, MAX_HISTORY_TOKENS> History {};
			uint32_t HistoryHead { 0u };
			uint8_t HistoryCount { 0u };

			std::array<V2IncomeSample, 64> IncomeRing {};
			uint32_t IncomeHead { 0u };
			uint32_t IncomeCount { 0u };
			int32_t TotalHarvestIncome { 0 };
			int32_t ConsecutivePlacementFails { 0 };

			void Reset() noexcept
			{
				History.fill(V2HistoryPickEntry {});
				HistoryHead = 0u;
				HistoryCount = 0u;
				IncomeRing.fill(V2IncomeSample {});
				IncomeHead = 0u;
				IncomeCount = 0u;
				TotalHarvestIncome = 0;
				ConsecutivePlacementFails = 0;
			}
		};

		std::array<V2HouseObsState, MAX_HOUSES> g_HouseObsStates {};

		int32_t ValidHouseSlot(const HouseClass* pHouse) noexcept
		{
			if (!pHouse)
				return -1;

			const int32_t idx = pHouse->ArrayIndex;
			return (idx >= 0 && idx < static_cast<int32_t>(MAX_HOUSES)) ? idx : -1;
		}

		// Pure-integer IEEE-754 binary32 to scaled integer conversion (zero x87/SSE FP instructions)
		int32_t FloatToScaledInt(float val, int32_t scale) noexcept
		{
			const uint32_t bits = std::bit_cast<uint32_t>(val);
			const bool neg = (bits >> 31) != 0u;
			const int32_t expRaw = static_cast<int32_t>((bits >> 23) & 0xFFu);
			const uint32_t frac = bits & 0x7FFFFFu;

			if (expRaw == 0 || expRaw == 255)
				return 0;

			const int32_t exp = expRaw - 127;

			if (exp < -20)
				return 0;

			if (exp > 20)
				return neg ? -1000000000 : 1000000000;

			const uint64_t mant = (1ULL << 23) | static_cast<uint64_t>(frac);
			const int32_t shift = 23 - exp;
			uint64_t mag = 0ULL;

			if (shift >= 0)
				mag = (mant * static_cast<uint64_t>(scale) + (1ULL << (shift - 1 > 0 ? shift - 1 : 0))) >> shift;
			else
				mag = (mant * static_cast<uint64_t>(scale)) << (-shift);

			if (mag > 1000000000ULL)
				mag = 1000000000ULL;

			const int32_t signedVal = static_cast<int32_t>(mag);
			return neg ? -signedVal : signedVal;
		}

		// Pure-integer IEEE-754 binary64 to scaled integer conversion (zero x87/SSE FP instructions)
		int32_t DoubleToScaledInt(double val, int32_t scale) noexcept
		{
			const uint64_t bits = std::bit_cast<uint64_t>(val);
			const bool neg = (bits >> 63) != 0ULL;
			const int32_t expRaw = static_cast<int32_t>((bits >> 52) & 0x7FFULL);
			const uint64_t frac = bits & 0xFFFFFFFFFFFFFULL;

			if (expRaw == 0 || expRaw == 2047)
				return 0;

			const int32_t exp = expRaw - 1023;

			if (exp < -20)
				return 0;

			if (exp > 20)
				return neg ? -1000000000 : 1000000000;

			// Keep top 24 bits of mantissa so mant * scale fits comfortably in uint64_t
			const uint64_t mant24 = (1ULL << 23) | (frac >> 29);
			const int32_t shift = 23 - exp;
			uint64_t mag = 0ULL;

			if (shift > 0)
				mag = (mant24 * static_cast<uint64_t>(scale) + (1ULL << (shift - 1))) >> shift;
			else if (shift == 0)
				mag = mant24 * static_cast<uint64_t>(scale);
			else
				mag = (mant24 * static_cast<uint64_t>(scale)) << (-shift);

			if (mag > 1000000000ULL)
				mag = 1000000000ULL;

			const int32_t signedVal = static_cast<int32_t>(mag);
			return neg ? -signedVal : signedVal;
		}

		int16_t ClampRangeQ10(int64_t val, int16_t lo, int16_t hi) noexcept
		{
			if (val < lo)
				return lo;

			if (val > hi)
				return hi;

			return static_cast<int16_t>(val);
		}

		void ComputeHouseIncomeMetrics(const V2HouseObsState& st, int32_t nowFrame,
			int32_t& outRatePer1000, uint8_t& outFalling) noexcept
		{
			int64_t sumRecent = 0;
			int64_t sumPrev = 0;

			for (uint32_t i = 0u; i < st.IncomeCount; ++i)
			{
				const auto& s = st.IncomeRing[i];
				const int32_t age = nowFrame - s.Frame;

				if (age < 0 || age > 2000)
					continue;

				if (age <= 1000)
					sumRecent += s.Money;
				else
					sumPrev += s.Money;
			}

			outRatePer1000 = sumRecent > 1000000000LL ? 1000000000 : static_cast<int32_t>(sumRecent);
			outFalling = (sumPrev >= 1000 && sumRecent * 100 < sumPrev * 75) ? 1u : 0u;
		}

		uint8_t ClassifyBuildingSubRole(const BuildingTypeClass* pBld) noexcept
		{
			if (!pBld)
				return 0u;

			if (pBld->PowerBonus > 0 && pBld->PowerBonus > pBld->PowerDrain)
				return 0u;

			bool hasResProd = pBld->ProduceCashAmount > 0;

			if (!hasResProd)
			{
				if (auto const pTypeExt = TechnoTypeExt::TryFetch(pBld))
				{
					for (auto const& prod : pTypeExt->ResourceProductions)
					{
						if (prod.Amount > 0)
						{
							hasResProd = true;
							break;
						}
					}
				}
			}

			if (pBld->Refinery || pBld->ResourceDestination || pBld->OrePurifier || pBld->FactoryPlant || hasResProd)
				return 1u;

			if (pBld->ConstructionYard || pBld->Factory != AbstractType::None || pBld->Helipad)
				return 2u;

			if (pBld->HasSuperWeapon())
				return 5u;

			if (pBld->IsBaseDefense)
				return 4u;

			if (pBld->Radar || pBld->SpySat || pBld->UnitRepair || pBld->Cloning || pBld->SensorArray)
				return 3u;

			return 3u;
		}

		int32_t WeaponDpsScaled(const WeaponTypeClass* pWeapon) noexcept
		{
			const int32_t effDmg = GetEffectiveWeaponDamageV2(pWeapon);

			if (effDmg <= 0)
				return 0;

			const int32_t burst = std::max(1, pWeapon->Burst);
			const int32_t rof = std::max(1, pWeapon->ROF);
			return static_cast<int32_t>(RoundDivide64(static_cast<int64_t>(effDmg) * burst * 15, rof));
		}

		void ResolveSpawnerWeaponStats(const TechnoTypeClass* pOwnerType, const WeaponTypeClass* pWeapon, bool isElite,
			int32_t& outDamage, int32_t& outBurst, int32_t& outRof, int32_t& outDps,
			const WarheadTypeClass*& outWarhead) noexcept
		{
			outDamage = GetEffectiveWeaponDamageV2(pWeapon);
			outBurst = pWeapon ? std::max(1, pWeapon->Burst) : 1;
			outRof = pWeapon ? std::max(1, pWeapon->ROF) : 1;
			outDps = WeaponDpsScaled(pWeapon);
			outWarhead = pWeapon ? pWeapon->Warhead : nullptr;

			if (!pOwnerType || !pWeapon || !pWeapon->Spawner || !pOwnerType->Spawns)
				return;

			const auto* pSpawn = pOwnerType->Spawns;
			const int32_t nSpawns = std::max(1, pOwnerType->SpawnsNumber);

			if (pSpawn->MissileSpawn)
			{
				int32_t mDmg = 0;
				const WarheadTypeClass* mWh = nullptr;

				if (auto const pRules = RulesClass::Instance)
				{
					if (pRules->DMisl.Type == pSpawn)
					{
						mDmg = isElite ? std::max(pRules->DMisl.Damage, pRules->DMisl.EliteDamage) : pRules->DMisl.Damage;
						mWh = (isElite && pRules->DMislEliteWarhead) ? pRules->DMislEliteWarhead : pRules->DMislWarhead;
					}
					else if (pRules->V3Rocket.Type == pSpawn)
					{
						mDmg = isElite ? std::max(pRules->V3Rocket.Damage, pRules->V3Rocket.EliteDamage) : pRules->V3Rocket.Damage;
						mWh = (isElite && pRules->V3EliteWarhead) ? pRules->V3EliteWarhead : pRules->V3Warhead;
					}
					else if (pRules->CMisl.Type == pSpawn)
					{
						mDmg = isElite ? std::max(pRules->CMisl.Damage, pRules->CMisl.EliteDamage) : pRules->CMisl.Damage;
						mWh = (isElite && pRules->CMislEliteWarhead) ? pRules->CMislEliteWarhead : pRules->CMislWarhead;
					}
				}

				if (mDmg <= 0)
				{
					if (auto const* pSW = pSpawn->GetWeapon(0, isElite).WeaponType; GetEffectiveWeaponDamageV2(pSW) > 0)
					{
						mDmg = GetEffectiveWeaponDamageV2(pSW);
						mWh = pSW->Warhead;
					}
					else
					{
						mDmg = std::max(GetEffectiveWeaponDamageV2(pWeapon), 150);
					}
				}

				outDamage = std::max(std::abs(outDamage), mDmg);
				outBurst = std::max(outBurst, nSpawns);
				outRof = std::max<int32_t>(30, std::max(pWeapon->ROF, pOwnerType->SpawnRegenRate / nSpawns));
				outDps = std::max(outDps, static_cast<int32_t>(RoundDivide64(static_cast<int64_t>(outDamage) * nSpawns * 15, outRof)));

				if (mWh)
					outWarhead = mWh;
			}
			else if (auto const* pSW = pSpawn->GetWeapon(0, isElite).WeaponType; GetEffectiveWeaponDamageV2(pSW) > 0)
			{
				const int32_t swBurst = std::max(1, pSW->Burst);
				const int32_t swDps = (WeaponDpsScaled(pSW) * nSpawns) / 2;
				outDamage = std::max(std::abs(outDamage), std::abs(GetEffectiveWeaponDamageV2(pSW)) * swBurst);
				outBurst = std::max(outBurst, nSpawns);
				outDps = std::max(outDps, swDps);

				if (pSW->Warhead)
					outWarhead = pSW->Warhead;
			}
		}

		bool DefaultEnemyBuildingKnown(const HouseClass* pHouse, const BuildingClass* pBld, const void*) noexcept
		{
			return IsEnemyBuildingKnownToV2(pHouse, pBld);
		}

		int16_t ComputeFogFairEnemySwUrgencyQ10(const HouseClass* pHouse,
			bool (*knownFn)(const HouseClass*, const BuildingClass*, const void*), const void* userData) noexcept
		{
			if (!pHouse)
				return 0;

			int32_t bestUrgency = 0;

			for (auto const pOther : HouseClass::Array)
			{
				if (!pOther || pOther == pHouse || pOther->Defeated || pOther->IsNeutral() || pHouse->IsAlliedWith(pOther))
					continue;

				for (auto const pSuper : pOther->Supers)
				{
					if (!pSuper || !pSuper->IsPresent || !pSuper->Type)
						continue;

					bool visible = pSuper->Type->ShowTimer;

					if (!visible)
					{
						const int swIdx = pSuper->Type->ArrayIndex;

						for (auto const pBld : pOther->Buildings)
						{
							if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type)
								continue;

							if (pBld->Type->HasSuperWeapon(swIdx) && knownFn(pHouse, pBld, userData))
							{
								visible = true;
								break;
							}
						}
					}

					if (!visible)
						continue;

					int32_t urgency = 0;

					if (pSuper->IsReady)
					{
						urgency = ACT_ONE;
					}
					else
					{
						const int32_t recharge = std::max(1, pSuper->Type->RechargeTime);
						const int32_t left = std::max(0, pSuper->RechargeTimer.GetTimeLeft());
						const int32_t done = std::max(0, recharge - left);
						urgency = static_cast<int32_t>(RoundDivide64(static_cast<int64_t>(done) * ACT_ONE, recharge));
					}

					if (urgency > bestUrgency)
						bestUrgency = urgency;
				}
			}

			return ClampRangeQ10(bestUrgency, 0, ACT_ONE);
		}

		void PackSpatialNodeTokens(const HouseClass* pHouse, const V2SpatialGraph& graph,
			const NeuralTacticalEventRing& events, Phv2ObservationPacket& outPacket) noexcept
		{
			const uint8_t nodeCount = std::min<uint8_t>(graph.NodeCount, MAX_SPATIAL_NODES);
			const int32_t primaryEnemy = graph.Intel.PrimaryEnemyHouseIndex;

			// Precompute per-node recent trade net and failure counts from the 16-slot event ring
			std::array<int32_t, MAX_SPATIAL_NODES> nodeTradeNet {};
			std::array<int32_t, MAX_SPATIAL_NODES> nodeFailures {};

			for (uint32_t k = 0u; k < events.Count && k < NeuralTacticalEventRing::Capacity; ++k)
			{
				const uint32_t idx = (events.Head + NeuralTacticalEventRing::Capacity - 1u - k)
					& (NeuralTacticalEventRing::Capacity - 1u);
				const auto& ev = events.Entries[idx];

				if (ev.NodeIndex < nodeCount)
				{
					nodeTradeNet[ev.NodeIndex] += (ev.ValueKilled - ev.ValueLost);

					if ((ev.OutcomeFlags & (OutcomeFailed | OutcomeAbortedPath)) != 0u)
						nodeFailures[ev.NodeIndex]++;
				}
			}

			for (uint8_t i = 0u; i < MAX_SPATIAL_NODES; ++i)
			{
				const size_t slot = static_cast<size_t>(SLOT_SPATIAL_FIRST) + i;
				int16_t* tok = outPacket.SeqTokens[slot];

				if (i >= nodeCount)
				{
					outPacket.SeqTypes[slot] = static_cast<uint8_t>(TokenType::EmptySlot);
					std::memset(tok, 0, sizeof(int16_t) * D_TOK_IN);
					continue;
				}

				outPacket.SeqTypes[slot] = static_cast<uint8_t>(TokenType::SpatialNode);
				const auto& meta = graph.NodeMeta[i];
				const auto& st = graph.NodeStats[i];

				tok[0] = ACT_ONE;

				for (uint16_t bit = 0u; bit < 10u; ++bit)
					tok[1u + bit] = ((meta.AnchorFlags & (1u << bit)) != 0u) ? ACT_ONE : 0;

				tok[11] = ClampRangeQ10(meta.CanonFwdQ10, -2048, 2048);
				tok[12] = ClampRangeQ10(meta.CanonRightQ10, -2048, 2048);
				tok[13] = ClampRangeQ10(meta.DistHomeQ10, 0, 2048);

				// Minimum integer distance to any known enemy base node normalized by MapDiag
				int32_t minEnemyDistQ10 = 2048;

				for (uint8_t j = 0u; j < nodeCount; ++j)
				{
					if ((graph.NodeMeta[j].AnchorFlags & AnchorEnemyBase) == 0u)
						continue;

					const int64_t dx = static_cast<int64_t>(meta.CellX) - graph.NodeMeta[j].CellX;
					const int64_t dy = static_cast<int64_t>(meta.CellY) - graph.NodeMeta[j].CellY;
					const int32_t distCells = static_cast<int32_t>(ISqrt64(static_cast<uint64_t>(dx * dx + dy * dy)));
					const int32_t q = static_cast<int32_t>(RoundDivide64(
						static_cast<int64_t>(distCells) * ACT_ONE, std::max(1, graph.MapDiag)));

					if (q < minEnemyDistQ10)
						minEnemyDistQ10 = q;
				}

				tok[14] = ClampRangeQ10(minEnemyDistQ10, 0, 2048);
				tok[15] = Log1pScaledQ10(st.OwnBuildingCost, 2000);
				tok[16] = ClampRangeQ10(static_cast<int64_t>(st.OwnConYardOrMcvCount) * ACT_ONE, 0, 2048);
				tok[17] = ScaleLinearQ10(st.OwnRefineryCount * 2 + st.OwnHarvesterCount, 6, 4096);
				tok[18] = ScaleLinearQ10(st.OwnProductionCount, 4, 4096);
				tok[19] = Log1pScaledQ10(st.OwnGroundDefVal, 150);
				tok[20] = Log1pScaledQ10(st.OwnAADefVal, 120);
				tok[21] = Log1pScaledQ10(st.OwnGroundPower, 300);
				tok[22] = Log1pScaledQ10(st.OwnNavalPower, 300);
				tok[23] = Log1pScaledQ10(st.OwnAirPower, 200);
				tok[24] = ScaleLinearQ10(st.OwnUnderAttackUrgency, 100, 4096);

				tok[25] = Log1pScaledQ10(st.EnemyBuildingCost, 2000);
				tok[26] = ScaleLinearQ10(st.EnemyKeyBuildingCount, 2, 2048);
				tok[27] = Log1pScaledQ10(st.EnemyEcoVal, 1500);
				tok[28] = Log1pScaledQ10(st.EnemyGroundDefVal, 150);
				tok[29] = Log1pScaledQ10(st.EnemyAADefVal, 120);
				tok[30] = Log1pScaledQ10(st.EnemyGroundArmyVal, 300);
				tok[31] = Log1pScaledQ10(st.EnemyArtyVal, 200);
				tok[32] = Log1pScaledQ10(st.EnemyNavalVal, 300);
				tok[33] = Log1pScaledQ10(st.EnemyAirVal, 200);
				tok[34] = Log1pScaledQ10(st.OpDangerGround, 30);
				tok[35] = Log1pScaledQ10(st.OpDangerAir, 30);
				tok[36] = Log1pScaledQ10(st.RouteHeatVal, 120);

				tok[37] = Log1pScaledQ10(st.FogFairOreVal, 3000);
				tok[38] = static_cast<int16_t>((st.OreObservedFlag ? 512 : 0) + (st.OreSpawnerFlag ? 512 : 0));
				tok[39] = ScaleLinearQ10(st.NeutralTechScore, 100, 2048);
				tok[40] = ScaleLinearQ10(st.UrbanEmptySeats, 12, 2048);
				tok[41] = ScaleLinearQ10(st.UrbanOwnSeats, 12, 2048);
				tok[42] = ScaleLinearQ10(st.UrbanEnemySeats, 12, 2048);

				tok[43] = ClampRangeQ10(st.BridgeStateQ10, -ACT_ONE, ACT_ONE);
				tok[44] = ClampRangeQ10(st.BridgeTacticalQ10, -ACT_ONE, ACT_ONE);
				tok[45] = ClampRangeQ10(st.ChokeScoreQ10, 0, 1152);
				tok[46] = ClampRangeQ10(st.VisionStateQ10, 0, ACT_ONE);
				tok[47] = ClampRangeQ10(st.IntelStalenessQ10, 0, ACT_ONE);

				const uint16_t edgeHome = graph.EdgeMatrix[0][i];
				tok[48] = ((edgeHome & EdgeBit::PathDeadBlocked) != 0u) ? ACT_ONE : 0;
				tok[49] = ((edgeHome & EdgeBit::SameGroundZone) != 0u) ? ACT_ONE : 0;
				tok[50] = ((edgeHome & EdgeBit::IntactBridge) != 0u) ? ACT_ONE : 0;
				tok[51] = ((edgeHome & EdgeBit::BrokenBridge) != 0u) ? ACT_ONE : 0;
				tok[52] = ((edgeHome & EdgeBit::UsefulWaterCrossing) != 0u) ? ACT_ONE : 0;

				int32_t degGround = 0;
				int32_t degBridge = 0;
				int32_t degWater = 0;

				for (uint8_t j = 0u; j < nodeCount; ++j)
				{
					if (j == i)
						continue;

					const uint16_t e = graph.EdgeMatrix[i][j];

					if ((e & EdgeBit::SameGroundZone) != 0u)
						degGround++;

					if ((e & EdgeBit::IntactBridge) != 0u)
						degBridge++;

					if ((e & EdgeBit::UsefulWaterCrossing) != 0u)
						degWater++;
				}

				tok[53] = ScaleLinearQ10(degGround, 8, 2048);
				tok[54] = ScaleLinearQ10(degBridge, 4, 2048);
				tok[55] = ScaleLinearQ10(degWater, 4, 2048);

				tok[56] = Log1pScaledQ10(st.ActiveTaskPower, 300);
				tok[57] = ScaleLinearQ10(st.ActiveTaskCount, 2, 2048);
				tok[58] = ClampRangeQ10(RoundDivide64(static_cast<int64_t>(nodeTradeNet[i]) * ACT_ONE, 2000), -4096, 4096);
				tok[59] = ScaleLinearQ10(nodeFailures[i], 3, 2048);
				tok[60] = Log1pScaledQ10(st.AlliedPresenceVal, 300);

				if (primaryEnemy >= 0 && meta.PrimaryOwner == primaryEnemy)
					tok[61] = ACT_ONE;
				else if (pHouse && meta.PrimaryOwner == pHouse->ArrayIndex)
					tok[61] = -ACT_ONE;
				else
					tok[61] = 0;

				const int32_t defDistClamped = std::clamp(st.DistNearestEnemyDefCells, 0, 32);
				tok[62] = static_cast<int16_t>(RoundDivide64(static_cast<int64_t>(defDistClamped) * ACT_ONE, 32));

				const int64_t ownTotal = static_cast<int64_t>(st.OwnGroundPower) + st.OwnNavalPower
					+ st.OwnAirPower + st.OwnGroundDefVal + st.OwnAADefVal;
				const int64_t enemyTotal = static_cast<int64_t>(st.EnemyGroundArmyVal) + st.EnemyArtyVal
					+ st.EnemyNavalVal + st.EnemyAirVal + st.EnemyGroundDefVal + st.EnemyAADefVal;
				tok[63] = ClampRangeQ10(RoundDivide64((ownTotal - enemyTotal) * ACT_ONE, ownTotal + enemyTotal + 100),
					-ACT_ONE, ACT_ONE);
			}
		}

		void PackForceRoleTokens(const V2SpatialGraph& graph, const V2OwnForceSummary& force,
			Phv2ObservationPacket& outPacket) noexcept
		{
			const uint8_t nodeCount = std::min<uint8_t>(graph.NodeCount, MAX_SPATIAL_NODES);
			const int64_t armyValDen = std::max<int64_t>(1, force.TotalCombatValue);

			for (uint8_t r = 0u; r < NUM_FORCE_ROLES; ++r)
			{
				const size_t slot = static_cast<size_t>(SLOT_FORCE_FIRST) + r;
				int16_t* tok = outPacket.SeqTokens[slot];
				std::memset(tok, 0, sizeof(int16_t) * D_TOK_IN);
				outPacket.SeqTypes[slot] = static_cast<uint8_t>(TokenType::ForceRole);

				const auto& acc = force.Roles[r];
				const int32_t total = acc.TotalCount;

				tok[0] = total > 0 ? ACT_ONE : 0;
				tok[1u + r] = ACT_ONE;
				tok[15] = Log1pScaledQ10(total, 4);
				tok[16] = Log1pScaledQ10(acc.TotalCost, 2000);
				tok[17] = Log1pScaledQ10(acc.TotalCombatVal, 300);
				tok[18] = total > 0 ? ClampRangeQ10(RoundDivide64(acc.SumHealthQ10, total), 0, ACT_ONE) : 0;
				tok[19] = total > 0 ? ClampRangeQ10(RoundDivide64(static_cast<int64_t>(acc.EliteCount) * ACT_ONE, total), 0, ACT_ONE) : 0;

				for (int s = 0; s < 5; ++s)
				{
					tok[20 + s] = Log1pScaledQ10(acc.StateCount[s], 4);
					tok[25 + s] = Log1pScaledQ10(acc.StateCost[s], 1500);
					tok[30 + s] = acc.StateCount[s] > 0
						? ClampRangeQ10(RoundDivide64(acc.StateHealthQ10[s], acc.StateCount[s]), 0, ACT_ONE)
						: 0;
				}

				if (acc.IdlePosCount > 0)
				{
					tok[35] = ClampRangeQ10(RoundDivide64(acc.IdleSumFwdQ10, acc.IdlePosCount), -2048, 2048);
					tok[36] = ClampRangeQ10(RoundDivide64(acc.IdleSumRightQ10, acc.IdlePosCount), -2048, 2048);
					tok[37] = ClampRangeQ10(RoundDivide64(acc.IdleSumDistQ10, acc.IdlePosCount), 0, 2048);
					tok[38] = total > 0 ? ClampRangeQ10(RoundDivide64(static_cast<int64_t>(acc.IdlePosCount) * ACT_ONE, total), 0, ACT_ONE) : 0;
				}

				if (acc.BusyPosCount > 0)
				{
					tok[39] = ClampRangeQ10(RoundDivide64(acc.BusySumFwdQ10, acc.BusyPosCount), -2048, 2048);
					tok[40] = ClampRangeQ10(RoundDivide64(acc.BusySumRightQ10, acc.BusyPosCount), -2048, 2048);
					tok[41] = ClampRangeQ10(RoundDivide64(acc.BusySumDistQ10, acc.BusyPosCount), 0, 2048);
					tok[42] = total > 0 ? ClampRangeQ10(RoundDivide64(static_cast<int64_t>(acc.BusyPosCount) * ACT_ONE, total), 0, ACT_ONE) : 0;
				}

				// Top-1 and Top-2 concentration nodes (tie-break: highest count, lowest node index)
				uint8_t top1 = INVALID_NODE;
				int32_t top1Count = 0;
				uint8_t top2 = INVALID_NODE;
				int32_t top2Count = 0;

				for (uint8_t n = 0u; n < nodeCount; ++n)
				{
					const int32_t cnt = acc.NodeCounts[n];

					if (cnt > top1Count)
					{
						top2 = top1;
						top2Count = top1Count;
						top1 = n;
						top1Count = cnt;
					}
					else if (cnt > top2Count)
					{
						top2 = n;
						top2Count = cnt;
					}
				}

				if (top1 < nodeCount && total > 0)
				{
					tok[43] = ClampRangeQ10(graph.NodeMeta[top1].CanonFwdQ10, -2048, 2048);
					tok[44] = ClampRangeQ10(graph.NodeMeta[top1].CanonRightQ10, -2048, 2048);
					tok[45] = ClampRangeQ10(RoundDivide64(static_cast<int64_t>(top1Count) * ACT_ONE, total), 0, ACT_ONE);
					tok[46] = static_cast<int16_t>(RoundDivide64(static_cast<int64_t>(top1) * ACT_ONE, MAX_SPATIAL_NODES));
				}

				if (top2 < nodeCount && total > 0)
				{
					tok[47] = ClampRangeQ10(graph.NodeMeta[top2].CanonFwdQ10, -2048, 2048);
					tok[48] = ClampRangeQ10(graph.NodeMeta[top2].CanonRightQ10, -2048, 2048);
					tok[49] = ClampRangeQ10(RoundDivide64(static_cast<int64_t>(top2Count) * ACT_ONE, total), 0, ACT_ONE);
					tok[50] = static_cast<int16_t>(RoundDivide64(static_cast<int64_t>(top2) * ACT_ONE, MAX_SPATIAL_NODES));
				}

				const int32_t denom = std::max(1, total);
				tok[51] = total > 0 ? ClampRangeQ10(RoundDivide64(static_cast<int64_t>(acc.AACapableCount) * ACT_ONE, denom), 0, ACT_ONE) : 0;
				tok[52] = total > 0 ? ClampRangeQ10(RoundDivide64(static_cast<int64_t>(acc.AmphibAirCount) * ACT_ONE, denom), 0, ACT_ONE) : 0;
				tok[53] = total > 0 ? ClampRangeQ10(RoundDivide64(static_cast<int64_t>(acc.AmmoReadyCount) * ACT_ONE, denom), 0, ACT_ONE) : 0;
				tok[54] = total > 0 ? ClampRangeQ10(RoundDivide64(static_cast<int64_t>(acc.LoadedCount) * ACT_ONE, denom), 0, ACT_ONE) : 0;
				tok[55] = ScaleLinearQ10(acc.InProdCount, 4, 2048);
				tok[56] = ScaleLinearQ10(acc.StateCount[static_cast<size_t>(V2CommitState::Idle)], 8, 2048);
				tok[57] = total > 0 ? ClampRangeQ10(RoundDivide64(static_cast<int64_t>(acc.HomeZoneCount) * ACT_ONE, denom), 0, ACT_ONE) : 0;
				tok[58] = total > 0 ? ClampRangeQ10(RoundDivide64(static_cast<int64_t>(acc.IslandZoneCount) * ACT_ONE, denom), 0, ACT_ONE) : 0;
				tok[59] = total > 0 ? ClampRangeQ10(RoundDivide64(static_cast<int64_t>(acc.AfflictedCount) * ACT_ONE, denom), 0, ACT_ONE) : 0;
				tok[60] = total > 0 ? ClampRangeQ10(RoundDivide64(static_cast<int64_t>(acc.OffTaskCount) * ACT_ONE, denom), 0, ACT_ONE) : 0;
				tok[61] = total > 0 ? ClampRangeQ10(RoundDivide64(static_cast<int64_t>(acc.DefTaskCount) * ACT_ONE, denom), 0, ACT_ONE) : 0;
				tok[62] = ClampRangeQ10(RoundDivide64(static_cast<int64_t>(acc.TotalCombatVal) * ACT_ONE, armyValDen), 0, ACT_ONE);
				tok[63] = 0;
			}
		}

		void PackEventTokens(const HouseClass* pHouse, const V2SpatialGraph& graph,
			const NeuralTacticalEventRing& events, const V2ObservationHouseContext& ctx,
			int32_t nowFrame, Phv2ObservationPacket& outPacket,
			int32_t& outTotalFailures, int32_t& outTotalSuccesses,
			int32_t& outWinKills1800, int32_t& outWinLosses1800,
			int32_t& outRecentCaptures, int32_t& outRecentInfiltrations,
			int32_t& outRecentTaskSuccesses, int32_t& outRecentTaskFailures) noexcept
		{
			const uint8_t nodeCount = std::min<uint8_t>(graph.NodeCount, MAX_SPATIAL_NODES);
			const uint32_t evCount = std::min<uint32_t>(events.Count, MAX_TACTICAL_EVENTS);
			const int32_t houseIdx = pHouse ? pHouse->ArrayIndex : -1;
			const int32_t primaryEnemy = graph.Intel.PrimaryEnemyHouseIndex;

			// Precompute ring-wide counts per node and per kind
			std::array<int32_t, MAX_SPATIAL_NODES> nodeFails {};
			std::array<int32_t, 16> kindFails {};
			std::array<int32_t, 16> kindSuccesses {};

			outTotalFailures = 0;
			outTotalSuccesses = 0;
			outWinKills1800 = 0;
			outWinLosses1800 = 0;
			outRecentCaptures = 0;
			outRecentInfiltrations = 0;
			outRecentTaskSuccesses = 0;
			outRecentTaskFailures = 0;

			for (uint32_t k = 0u; k < evCount; ++k)
			{
				const uint32_t idx = (events.Head + NeuralTacticalEventRing::Capacity - 1u - k)
					& (NeuralTacticalEventRing::Capacity - 1u);
				const auto& ev = events.Entries[idx];
				outPacket.RawEvents[k] = ev;

				const bool failed = (ev.OutcomeFlags & (OutcomeFailed | OutcomeAbortedPath)) != 0u;
				const bool succeeded = (ev.OutcomeFlags & OutcomeSuccess) != 0u;

				if (failed)
				{
					outTotalFailures++;

					if (ev.NodeIndex < MAX_SPATIAL_NODES)
						nodeFails[ev.NodeIndex]++;

					if (ev.EventKind < 16u)
						kindFails[ev.EventKind]++;
				}

				if (succeeded)
				{
					outTotalSuccesses++;

					if (ev.EventKind < 16u)
						kindSuccesses[ev.EventKind]++;
				}

				const int32_t age = std::max(0, nowFrame - static_cast<int32_t>(ev.Frame));

				if (age <= 1800)
				{
					outWinKills1800 += ev.ValueKilled;
					outWinLosses1800 += ev.ValueLost;

					if (ev.EventKind == static_cast<uint8_t>(NeuralTacticalEventKind::SpecOpsOutcome) && succeeded)
					{
						if (ev.PrimaryRole == static_cast<uint8_t>(V2RoleId::SpecOpsEngSpy))
							outRecentInfiltrations++;
						else
							outRecentCaptures++;
					}

					if (ev.TaskId != 0u)
					{
						if (succeeded)
							outRecentTaskSuccesses++;
						else if (failed)
							outRecentTaskFailures++;
					}
				}
			}

			for (uint32_t k = evCount; k < MAX_TACTICAL_EVENTS; ++k)
				outPacket.RawEvents[k] = NeuralTacticalEvent {};

			for (uint32_t k = 0u; k < MAX_TACTICAL_EVENTS; ++k)
			{
				const size_t slot = static_cast<size_t>(SLOT_EVENT_FIRST) + k;
				int16_t* tok = outPacket.SeqTokens[slot];
				std::memset(tok, 0, sizeof(int16_t) * D_TOK_IN);

				if (k >= evCount)
				{
					outPacket.SeqTypes[slot] = static_cast<uint8_t>(TokenType::EmptySlot);
					continue;
				}

				outPacket.SeqTypes[slot] = static_cast<uint8_t>(TokenType::TacticalEvent);
				const auto& ev = outPacket.RawEvents[k];
				const int32_t age = std::max(0, nowFrame - static_cast<int32_t>(ev.Frame));

				tok[0] = ACT_ONE;

				if (ev.EventKind < 16u)
					tok[1u + ev.EventKind] = ACT_ONE;

				for (uint16_t bit = 0u; bit < 12u; ++bit)
					tok[17u + bit] = ((ev.OutcomeFlags & (1u << bit)) != 0u) ? ACT_ONE : 0;

				tok[29] = ClampRangeQ10(RoundDivide64(static_cast<int64_t>(age) * ACT_ONE, 5400), 0, ACT_ONE);
				tok[30] = Log1pScaledQ10(age, 150);

				if (ev.NodeIndex < nodeCount)
				{
					const auto& meta = graph.NodeMeta[ev.NodeIndex];
					tok[31] = ClampRangeQ10(meta.CanonFwdQ10, -2048, 2048);
					tok[32] = ClampRangeQ10(meta.CanonRightQ10, -2048, 2048);
					tok[33] = ClampRangeQ10(meta.DistHomeQ10, 0, 2048);
					tok[34] = static_cast<int16_t>(RoundDivide64(static_cast<int64_t>(ev.NodeIndex) * ACT_ONE, MAX_SPATIAL_NODES));
					tok[35] = ACT_ONE;
				}

				tok[36] = Log1pScaledQ10(ev.ValueCommitted, 1000);
				tok[37] = Log1pScaledQ10(ev.ValueKilled, 1000);
				tok[38] = Log1pScaledQ10(ev.ValueLost, 1000);

				const int64_t tradeDen = std::max<int64_t>(500, static_cast<int64_t>(ev.ValueCommitted) + ev.ValueLost);
				tok[39] = ClampRangeQ10(RoundDivide64(static_cast<int64_t>(ev.ValueKilled - ev.ValueLost) * ACT_ONE, tradeDen),
					-2048, 2048);

				const int64_t effDen = std::max<int64_t>(500, static_cast<int64_t>(ev.ValueKilled) + ev.ValueLost);
				tok[40] = ClampRangeQ10(RoundDivide64(static_cast<int64_t>(ev.ValueKilled) * ACT_ONE, effDen), 0, ACT_ONE);
				tok[41] = (primaryEnemy >= 0 && ev.TargetOwner == primaryEnemy) ? ACT_ONE : 0;

				if (ev.PrimaryRole < NUM_FORCE_ROLES)
					tok[42u + ev.PrimaryRole] = ACT_ONE;

				tok[56] = ev.TargetOwner < 0 ? ACT_ONE : 0;
				tok[57] = (houseIdx >= 0 && ev.TargetOwner == houseIdx) ? ACT_ONE : 0;
				tok[58] = (ev.NodeIndex < nodeCount && ((ctx.ActiveTaskNodeMask & (1u << ev.NodeIndex)) != 0u)) ? ACT_ONE : 0;
				tok[59] = ev.NodeIndex < MAX_SPATIAL_NODES ? ScaleLinearQ10(nodeFails[ev.NodeIndex], 4, 2048) : 0;
				tok[60] = ev.EventKind < 16u ? ScaleLinearQ10(kindFails[ev.EventKind], 4, 2048) : 0;
				tok[61] = ev.EventKind < 16u ? ScaleLinearQ10(kindSuccesses[ev.EventKind], 4, 2048) : 0;
				tok[62] = ev.TaskId != 0u ? ACT_ONE : 0;
				tok[63] = 0;
			}
		}

		void PackHistoryTokens(const V2SpatialGraph& graph, const V2ObservationHouseContext& ctx,
			int32_t nowFrame, Phv2ObservationPacket& outPacket) noexcept
		{
			const uint8_t nodeCount = std::min<uint8_t>(graph.NodeCount, MAX_SPATIAL_NODES);
			const uint8_t histCount = ctx.HistoryNewestFirst
				? std::min<uint8_t>(ctx.HistoryCount, MAX_HISTORY_TOKENS)
				: 0u;

			outPacket.HistoryCount = histCount;

			for (uint8_t h = 0u; h < MAX_HISTORY_TOKENS; ++h)
			{
				const size_t slot = static_cast<size_t>(SLOT_HISTORY_FIRST) + h;
				int16_t* tok = outPacket.SeqTokens[slot];
				std::memset(tok, 0, sizeof(int16_t) * D_TOK_IN);

				if (h >= histCount)
				{
					outPacket.SeqTypes[slot] = static_cast<uint8_t>(TokenType::EmptySlot);
					continue;
				}

				outPacket.SeqTypes[slot] = static_cast<uint8_t>(TokenType::HistoryPick);
				const auto& entry = ctx.HistoryNewestFirst[h];
				const int32_t age = std::max(0, nowFrame - static_cast<int32_t>(entry.Frame));

				tok[0] = ACT_ONE;

				if (entry.QueueOrAction < NUM_PROD_QUEUES)
					tok[1u + entry.QueueOrAction] = ACT_ONE;
				else
					tok[6] = ACT_ONE;

				tok[7] = ClampRangeQ10(RoundDivide64(static_cast<int64_t>(age) * ACT_ONE, 2700), 0, ACT_ONE);
				tok[8] = Log1pScaledQ10(age, 90);
				tok[9] = Log1pScaledQ10(entry.MoneyAtPick, 2000);
				tok[10] = entry.UnderAttack ? ACT_ONE : 0;
				tok[11] = entry.LowPower ? ACT_ONE : 0;
				tok[12] = entry.IsWaitSave ? ACT_ONE : 0;

				if (entry.RoleOrCategory < NUM_FORCE_ROLES)
					tok[13u + entry.RoleOrCategory] = ACT_ONE;

				for (int d = 0; d < 16; ++d)
					tok[27 + d] = ClampQ10(entry.CompactTraits[d]);

				tok[43] = ((entry.LifecycleFlags & (1u << 0)) != 0u) ? ACT_ONE : 0;
				tok[44] = ((entry.LifecycleFlags & (1u << 1)) != 0u) ? ACT_ONE : 0;
				tok[45] = ((entry.LifecycleFlags & (1u << 2)) != 0u) ? ACT_ONE : 0;
				tok[46] = ((entry.LifecycleFlags & (1u << 3)) != 0u) ? ACT_ONE : 0;
				tok[47] = Log1pScaledQ10(entry.KillsValue, 1000);
				tok[48] = ScaleLinearQ10(entry.RepeatCount, 4, 2048);

				if (entry.TargetNodeIdx < nodeCount)
				{
					const auto& meta = graph.NodeMeta[entry.TargetNodeIdx];
					tok[49] = ClampRangeQ10(meta.CanonFwdQ10, -2048, 2048);
					tok[50] = ClampRangeQ10(meta.CanonRightQ10, -2048, 2048);
					tok[51] = ClampRangeQ10(meta.DistHomeQ10, 0, 2048);
					tok[52] = static_cast<int16_t>(RoundDivide64(static_cast<int64_t>(entry.TargetNodeIdx) * ACT_ONE, MAX_SPATIAL_NODES));
					tok[53] = ACT_ONE;
				}

				if (entry.QueueOrAction >= 6u)
				{
					const uint8_t primId = static_cast<uint8_t>(entry.QueueOrAction - 5u);

					if (primId >= 1u && primId <= 10u)
						tok[53u + primId] = ACT_ONE;
					else if (primId == 11u)
						tok[47] = ACT_ONE;
				}
			}
		}

		void BuildDefaultHouseContext(const HouseClass* pHouse, bool isHumanRecorded,
			std::array<V2HistoryPickEntry, MAX_HISTORY_TOKENS>& historyBuf,
			V2ObservationHouseContext& outCtx) noexcept
		{
			outCtx = V2ObservationHouseContext {};
			outCtx.IsHumanRecorded = isHumanRecorded;
			outCtx.IsEnemyBuildingKnownFn = DefaultEnemyBuildingKnown;

			const int32_t slot = ValidHouseSlot(pHouse);

			if (slot < 0)
				return;

			const auto& obs = g_HouseObsStates[static_cast<size_t>(slot)];
			const int32_t nowFrame = Unsorted::CurrentFrame;
			ComputeHouseIncomeMetrics(obs, nowFrame, outCtx.IncomeRatePer1000, outCtx.IncomeFalling);
			outCtx.ConsecutivePlacementFails = obs.ConsecutivePlacementFails;

			const uint8_t count = std::min<uint8_t>(obs.HistoryCount, MAX_HISTORY_TOKENS);

			for (uint8_t i = 0u; i < count; ++i)
			{
				const uint32_t ringIdx = (obs.HistoryHead + MAX_HISTORY_TOKENS - 1u - i) & (MAX_HISTORY_TOKENS - 1u);
				historyBuf[i] = obs.History[ringIdx];
			}

			outCtx.HistoryNewestFirst = historyBuf.data();
			outCtx.HistoryCount = count;

			if (!isHumanRecorded)
			{
				if (auto const pTaskState = GetHouseTaskStateConst(pHouse))
				{
					outCtx.ActiveTaskCount = static_cast<int32_t>(pTaskState->ActiveTasks.size());

					for (auto const& task : pTaskState->ActiveTasks)
					{
						outCtx.ActiveTaskUnits += static_cast<int32_t>(task.MemberUids.size());

						if (task.TargetNodeId < MAX_SPATIAL_NODES)
							outCtx.ActiveTaskNodeMask |= (1u << task.TargetNodeId);
					}
				}
			}
		}

		void EncodeWeaponBlockQ10(const TechnoTypeClass* pOwnerType, const WeaponTypeClass* pWeapon, int16_t* dst) noexcept
		{
			if (!pWeapon)
				return;

			int32_t effDamage = 0;
			int32_t effBurst = 1;
			int32_t effRof = 1;
			int32_t effDps = 0;
			const WarheadTypeClass* pEffWh = nullptr;
			ResolveSpawnerWeaponStats(pOwnerType, pWeapon, false, effDamage, effBurst, effRof, effDps, pEffWh);

			dst[0] = ACT_ONE;
			dst[1] = Log1pScaledQ10(std::abs(effDamage), 100);
			dst[2] = pWeapon->Damage < 0 ? ACT_ONE : 0;
			dst[3] = Log1pScaledQ10(std::max(0, pWeapon->AmbientDamage), 50);
			dst[4] = ScaleLinearQ10(std::max(1, effBurst), 4, 2048);
			dst[5] = Log1pScaledQ10(std::max(1, effRof), 60);
			dst[6] = Log1pScaledQ10(effDps, 100);
			dst[7] = ScaleLinearQ10(std::max(0, pWeapon->Range), 256 * 12, 4096);
			dst[8] = ScaleLinearQ10(std::max(0, pWeapon->MinimumRange), 256 * 6, 4096);
			dst[9] = ScaleLinearQ10(std::max(0, pWeapon->Speed), 100, 2048);
			dst[10] = pWeapon->Spawner ? ACT_ONE : 0;
			dst[11] = pWeapon->Suicide ? ACT_ONE : 0;
			dst[12] = pWeapon->IsSonic ? ACT_ONE : 0;
			dst[13] = pWeapon->InfiniteMindControl ? ACT_ONE : 0;

			if (auto const pProj = pWeapon->Projectile)
			{
				dst[14] = pProj->AA ? ACT_ONE : 0;
				dst[15] = pProj->AG ? ACT_ONE : 0;
				dst[16] = pProj->Inviso ? ACT_ONE : 0;
				dst[17] = pProj->Arcing ? ACT_ONE : 0;
				dst[18] = pProj->Ranged ? ACT_ONE : 0;
				dst[19] = pProj->Airburst ? ACT_ONE : 0;
				dst[20] = ScaleLinearQ10(std::max(0, pProj->ROT), 40, 2048);
			}

			if (pEffWh)
			{
				for (int a = 0; a < 11; ++a)
				{
					const int32_t vQ10 = DoubleToScaledInt(pEffWh->Verses[a], ACT_ONE);
					dst[21 + a] = ClampRangeQ10(vQ10, 0, 4096);
				}

				dst[32] = ClampRangeQ10(FloatToScaledInt(pEffWh->CellSpread, 256), 0, 4096);
				dst[33] = ClampRangeQ10(FloatToScaledInt(pEffWh->PercentAtMax, ACT_ONE), 0, 2048);
				dst[34] = pEffWh->Wall ? ACT_ONE : 0;
				dst[35] = pEffWh->MindControl ? ACT_ONE : 0;
				dst[36] = pEffWh->Temporal ? ACT_ONE : 0;
				dst[37] = pEffWh->Parasite ? ACT_ONE : 0;
				dst[38] = pEffWh->EMEffect ? ACT_ONE : 0;
				dst[39] = pEffWh->Radiation ? ACT_ONE : 0;
				dst[40] = pEffWh->Sonic ? ACT_ONE : 0;
				dst[41] = pEffWh->AffectsAllies ? ACT_ONE : 0;
			}
		}

		void ComputeHousePrivilegedStats(const HouseClass* pHouse, int32_t& outNetWorth, int32_t& outArmyVal,
			int32_t& outCredits, uint16_t& outConYards, uint16_t& outFactories, uint8_t& outPowerPct,
			uint8_t& outMaxTech, int16_t& outTechDerricks, uint16_t& outHarvesters,
			int32_t& outProdBldVal, int32_t& outDefBldVal, int32_t& outAirVal, int32_t& outNavVal) noexcept
		{
			outNetWorth = 0;
			outArmyVal = 0;
			outCredits = 0;
			outConYards = 0u;
			outFactories = 0u;
			outPowerPct = 100u;
			outMaxTech = 0u;
			outTechDerricks = 0;
			outHarvesters = 0u;
			outProdBldVal = 0;
			outDefBldVal = 0;
			outAirVal = 0;
			outNavVal = 0;

			if (!pHouse || pHouse->Defeated)
				return;

			outCredits = std::max(0, static_cast<int32_t>(pHouse->Available_Money()));
			outNetWorth = (outCredits <= 1500)
				? outCredits
				: static_cast<int32_t>(1500LL + (static_cast<int64_t>(outCredits - 1500) * 4LL) / 10LL);
			outConYards = static_cast<uint16_t>(std::clamp(pHouse->ConYards.Count, 0, 65535));

			if (pHouse->PowerDrain > 0)
			{
				const int64_t pct = RoundDivide64(static_cast<int64_t>(pHouse->PowerOutput) * 100, pHouse->PowerDrain);
				outPowerPct = static_cast<uint8_t>(std::clamp<int64_t>(pct, 0, 255));
			}

			int32_t maxTech = 0;

			for (auto const pBld : pHouse->Buildings)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type)
					continue;

				const int32_t cost = std::max(0, pBld->Type->Cost);
				int32_t bldNetWorth = cost;

				if (pBld->Type->FreeUnit && pBld->Type->FreeUnit->Cost > 0)
					bldNetWorth = std::max<int32_t>(0, cost - pBld->Type->FreeUnit->Cost);

				outNetWorth += bldNetWorth;

				if (pBld->Type->TechLevel > maxTech && pBld->Type->TechLevel <= 10)
					maxTech = pBld->Type->TechLevel;

				if (pBld->Type->Factory != AbstractType::None || pBld->Type->Helipad)
				{
					if (outFactories < 65535u)
						outFactories++;

					outProdBldVal += cost;
				}

				if (pBld->Type->IsBaseDefense)
					outDefBldVal += cost;

				auto isEcoGenType = [](const BuildingTypeClass* pBT) noexcept -> bool
				{
					if (!pBT)
						return false;

					if (pBT->ProduceCashAmount > 0 || pBT->OrePurifier || pBT->FactoryPlant)
						return true;

					if (auto const pTypeExt = TechnoTypeExt::TryFetch(pBT))
					{
						for (auto const& prod : pTypeExt->ResourceProductions)
						{
							if (prod.Amount > 0)
								return true;
						}
					}

					return false;
				};

				if (isEcoGenType(pBld->Type))
					outTechDerricks++;

				for (auto const pUpg : pBld->Upgrades)
				{
					if (isEcoGenType(pUpg))
						outTechDerricks++;
				}
			}

			for (auto const pTech : TechnoClass::Array)
			{
				if (!pTech || !pTech->IsAlive || pTech->InLimbo || pTech->Owner != pHouse)
					continue;

				if (pTech->WhatAmI() == AbstractType::Building)
					continue;

				auto const pType = pTech->GetTechnoType();

				if (!pType)
					continue;

				const int32_t cost = std::max(0, pType->Cost);
				outNetWorth += cost;

				if (pType->TechLevel > maxTech && pType->TechLevel <= 10)
					maxTech = pType->TechLevel;

				const V2RoleId role = GetCachedRoleId(pType);

				if (role == V2RoleId::HarvesterMCV)
				{
					// Exclude MCVs/base deployers and Yuri Slaves so critic harvester counts match policy observation
					const bool isSlave = (pTech->SlaveOwner != nullptr) || pType->Slaved;
					const bool isNonHarvDeployer = (pType->DeploysInto != nullptr)
						&& !pType->ResourceGatherer
						&& !pType->DeploysInto->Refinery
						&& !pType->DeploysInto->ResourceDestination;
					const bool isUnitHarv = (pTech->WhatAmI() == AbstractType::Unit)
						&& (static_cast<const UnitTypeClass*>(pType)->Harvester
							|| static_cast<const UnitTypeClass*>(pType)->Enslaves != nullptr);

					if (!isSlave && !isNonHarvDeployer && (pType->ResourceGatherer || isUnitHarv))
					{
						if (outHarvesters < 65535u)
							outHarvesters++;
					}
				}
				else
				{
					outArmyVal += cost;

					if (role == V2RoleId::AirStrike || role == V2RoleId::AirInterceptor)
						outAirVal += cost;
					else if (role == V2RoleId::NavalSurface || role == V2RoleId::NavalSiege || role == V2RoleId::SubASW)
						outNavVal += cost;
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
					outNetWorth += std::clamp<int32_t>(totalCost - pFac->Balance, 0, totalCost);
			}

			outMaxTech = static_cast<uint8_t>(std::clamp(maxTech, 0, 255));
		}
	}

	uint64_t GetFeatureSchemaHash() noexcept
	{
		return FeatureSchemaHashV2;
	}

	void ResetObservationStateForMatch() noexcept
	{
		for (auto& st : g_HouseObsStates)
			st.Reset();
	}

	void ComputeCompactHistoryTraitsQ10(const TechnoTypeClass* pType, int16_t outCompact[16]) noexcept
	{
		std::memset(outCompact, 0, sizeof(int16_t) * 16u);

		if (!pType)
			return;

		outCompact[0] = Log1pScaledQ10(std::max(0, pType->Cost), 1000);
		outCompact[1] = Log1pScaledQ10(std::max(0, pType->Strength), 300);
		outCompact[2] = ScaleLinearQ10(std::clamp(pType->TechLevel, 0, 10), 10, ACT_ONE);
		outCompact[3] = ScaleLinearQ10(std::max(0, pType->Speed), 10, 2048);

		int32_t maxRange = 0;
		int32_t antiInf = 0;
		int32_t antiArmor = 0;
		int32_t antiAir = 0;
		int32_t antiNaval = 0;

		for (int w = 0; w < 2; ++w)
		{
			auto const pWeapon = pType->GetWeapon(static_cast<size_t>(w), false).WeaponType;

			if (!pWeapon)
				continue;

			if (pWeapon->Range > maxRange)
				maxRange = pWeapon->Range;

			const int32_t dps = WeaponDpsScaled(pWeapon);

			if (auto const pProj = pWeapon->Projectile)
			{
				if (pProj->AA)
					antiAir += dps;

				if (pProj->AG && pWeapon->Warhead)
				{
					const int32_t infV = (DoubleToScaledInt(pWeapon->Warhead->Verses[0], 100)
						+ DoubleToScaledInt(pWeapon->Warhead->Verses[1], 100)
						+ DoubleToScaledInt(pWeapon->Warhead->Verses[2], 100)) / 3;
					const int32_t armV = (DoubleToScaledInt(pWeapon->Warhead->Verses[5], 100)
						+ DoubleToScaledInt(pWeapon->Warhead->Verses[6], 100)
						+ DoubleToScaledInt(pWeapon->Warhead->Verses[7], 100)) / 3;

					antiInf += static_cast<int32_t>(RoundDivide64(static_cast<int64_t>(dps) * infV, 100));
					antiArmor += static_cast<int32_t>(RoundDivide64(static_cast<int64_t>(dps) * armV, 100));
				}

				if (pType->Naval || pType->Underwater || pProj->Level)
					antiNaval += dps;
			}
		}

		outCompact[4] = ScaleLinearQ10(maxRange, 256 * 12, 2048);
		outCompact[5] = Log1pScaledQ10(antiInf, 80);
		outCompact[6] = Log1pScaledQ10(antiArmor, 80);
		outCompact[7] = Log1pScaledQ10(antiAir, 80);
		outCompact[8] = Log1pScaledQ10(antiNaval, 80);

		if (pType->WhatAmI() == AbstractType::BuildingType)
		{
			auto const pBld = static_cast<const BuildingTypeClass*>(pType);
			const int32_t netPwr = pBld->PowerBonus - pBld->PowerDrain;
			outCompact[9] = ClampRangeQ10(RoundDivide64(static_cast<int64_t>(netPwr) * ACT_ONE, 200), -4096, 4096);
			outCompact[10] = (pBld->Refinery || pBld->ResourceDestination) ? ACT_ONE : 0;
			outCompact[11] = (pBld->ConstructionYard || pBld->Factory != AbstractType::None || pBld->Helipad) ? ACT_ONE : 0;
			outCompact[12] = pBld->IsBaseDefense ? ACT_ONE : 0;
			outCompact[13] = pBld->HasSuperWeapon() ? ACT_ONE : 0;
		}

		outCompact[14] = (pType->Passengers > 0 || (pType->WhatAmI() == AbstractType::AircraftType
			&& static_cast<const AircraftTypeClass*>(pType)->Carryall)) ? ACT_ONE : 0;

		const V2RoleId role = GetCachedRoleId(pType);
		outCompact[15] = (role == V2RoleId::HarvesterMCV) ? ACT_ONE : 0;
	}

	void NoteHistoryPick(const HouseClass* pHouse, uint8_t queueOrAction, const TechnoTypeClass* pType,
		int16_t typeIndex, bool isWaitSave, uint8_t targetNodeIdx) noexcept
	{
		const int32_t slot = ValidHouseSlot(pHouse);

		if (slot < 0)
			return;

		auto& obs = g_HouseObsStates[static_cast<size_t>(slot)];
		const int32_t nowFrame = Unsorted::CurrentFrame;
		const auto& graph = GetSpatialGraph(pHouse);
		const bool effectiveWaitSave = isWaitSave || (queueOrAction < NUM_PROD_QUEUES && typeIndex < 0);
		const uint8_t underAttack = (nowFrame - graph.Intel.LastBaseRaidedFrame) <= 300 ? 1u : 0u;
		const uint8_t lowPower = pHouse->HasLowPower() ? 1u : 0u;
		const int32_t moneyNow = std::max(0, static_cast<int32_t>(pHouse->Available_Money()));

		// Coalesce consecutive WAIT/SAVE ticks on the same production queue so 30-frame idle
		// ticks do not flush all 8 cross-queue history tokens within 60 frames.
		if (effectiveWaitSave && queueOrAction < NUM_PROD_QUEUES)
		{
			for (uint8_t i = 0u; i < obs.HistoryCount && i < MAX_HISTORY_TOKENS; ++i)
			{
				const uint32_t ringIdx = (obs.HistoryHead + MAX_HISTORY_TOKENS - 1u - i) & (MAX_HISTORY_TOKENS - 1u);
				auto& prev = obs.History[ringIdx];

				if (prev.QueueOrAction != queueOrAction)
					continue;

				if (prev.IsWaitSave != 0u)
				{
					prev.Frame = nowFrame >= 0 ? static_cast<uint32_t>(nowFrame) : 0u;
					prev.UnderAttack = underAttack;
					prev.LowPower = lowPower;
					prev.MoneyAtPick = moneyNow;

					if (prev.RepeatCount < 255u)
						prev.RepeatCount++;

					return;
				}

				break;
			}
		}

		uint8_t repeatCount = 1u;

		for (uint8_t i = 0u; i < obs.HistoryCount && i < MAX_HISTORY_TOKENS; ++i)
		{
			const uint32_t ringIdx = (obs.HistoryHead + MAX_HISTORY_TOKENS - 1u - i) & (MAX_HISTORY_TOKENS - 1u);
			const auto& prev = obs.History[ringIdx];

			if (prev.QueueOrAction == queueOrAction
				&& prev.TypeIndex == (effectiveWaitSave ? static_cast<int16_t>(-1) : typeIndex)
				&& prev.IsWaitSave == (effectiveWaitSave ? 1u : 0u))
			{
				if (repeatCount < 255u)
					repeatCount++;
			}
		}

		V2HistoryPickEntry entry {};
		entry.Frame = nowFrame >= 0 ? static_cast<uint32_t>(nowFrame) : 0u;
		entry.QueueOrAction = queueOrAction;
		entry.IsWaitSave = effectiveWaitSave ? 1u : 0u;
		entry.UnderAttack = underAttack;
		entry.LowPower = lowPower;
		entry.TargetNodeIdx = targetNodeIdx;
		entry.RepeatCount = repeatCount;
		entry.LifecycleFlags = effectiveWaitSave ? 0u : static_cast<uint8_t>(1u << 1);
		entry.TypeIndex = effectiveWaitSave ? static_cast<int16_t>(-1) : typeIndex;
		entry.TargetCell = (targetNodeIdx < graph.NodeCount)
			? CellStruct { graph.NodeMeta[targetNodeIdx].CellX, graph.NodeMeta[targetNodeIdx].CellY }
			: CellStruct::Empty;
		entry.MoneyAtPick = moneyNow;
		entry.KillsValue = 0;

		if (pType && !effectiveWaitSave)
		{
			if (pType->WhatAmI() == AbstractType::BuildingType)
				entry.RoleOrCategory = ClassifyBuildingSubRole(static_cast<const BuildingTypeClass*>(pType));
			else
				entry.RoleOrCategory = static_cast<uint8_t>(GetCachedRoleId(pType));

			ComputeCompactHistoryTraitsQ10(pType, entry.CompactTraits);
		}
		else
		{
			entry.RoleOrCategory = INVALID_ROLE;
		}

		obs.History[obs.HistoryHead] = entry;
		obs.HistoryHead = (obs.HistoryHead + 1u) & (MAX_HISTORY_TOKENS - 1u);

		if (obs.HistoryCount < MAX_HISTORY_TOKENS)
			obs.HistoryCount++;
	}

	void RemapObservationHistoryNodes(const HouseClass* pHouse, const V2SpatialGraph& graph) noexcept
	{
		const int32_t slot = ValidHouseSlot(pHouse);

		if (slot < 0 || graph.NodeCount == 0u)
			return;

		auto& obs = g_HouseObsStates[static_cast<size_t>(slot)];

		for (uint8_t i = 0u; i < obs.HistoryCount && i < MAX_HISTORY_TOKENS; ++i)
		{
			const uint32_t ringIdx = (obs.HistoryHead + MAX_HISTORY_TOKENS - 1u - i) & (MAX_HISTORY_TOKENS - 1u);
			auto& entry = obs.History[ringIdx];

			if (entry.TargetCell != CellStruct::Empty)
				entry.TargetNodeIdx = FindNearestSpatialNode(graph, entry.TargetCell, 256);
		}
	}

	void NoteObservationIncome(const HouseClass* pHouse, int32_t money) noexcept
	{
		const int32_t slot = ValidHouseSlot(pHouse);

		if (slot < 0 || money <= 0)
			return;

		auto& obs = g_HouseObsStates[static_cast<size_t>(slot)];
		obs.IncomeRing[obs.IncomeHead] = V2IncomeSample { Unsorted::CurrentFrame, money };
		obs.IncomeHead = (obs.IncomeHead + 1u) & 63u;

		if (obs.IncomeCount < 64u)
			obs.IncomeCount++;

		if (obs.TotalHarvestIncome <= INT32_MAX - money)
			obs.TotalHarvestIncome += money;
		else
			obs.TotalHarvestIncome = INT32_MAX;
	}

	int32_t GetTotalObservedHarvestIncome(const HouseClass* pHouse) noexcept
	{
		const int32_t slot = ValidHouseSlot(pHouse);

		if (slot < 0)
			return 0;

		return g_HouseObsStates[static_cast<size_t>(slot)].TotalHarvestIncome;
	}

	void NoteObservationPlacementResult(const HouseClass* pHouse, bool succeeded) noexcept
	{
		const int32_t slot = ValidHouseSlot(pHouse);

		if (slot < 0)
			return;

		auto& obs = g_HouseObsStates[static_cast<size_t>(slot)];

		if (succeeded)
			obs.ConsecutivePlacementFails = 0;
		else if (obs.ConsecutivePlacementFails < 100)
			obs.ConsecutivePlacementFails++;
	}

	void BuildObservationPacketWithContext(const HouseClass* pHouse, const V2SpatialGraph& graph,
		const V2OwnForceSummary& force, const NeuralTacticalEventRing& events,
		const V2ObservationHouseContext& ctx, Phv2ObservationPacket& outPacket) noexcept
	{
		std::memset(&outPacket, 0, sizeof(outPacket));

		for (size_t i = 0u; i < N_SEQ_FIXED; ++i)
			outPacket.SeqTypes[i] = static_cast<uint8_t>(TokenType::EmptySlot);

		if (!pHouse)
			return;

		const int32_t nowFrame = std::max(0, Unsorted::CurrentFrame);
		const uint8_t nodeCount = std::min<uint8_t>(graph.NodeCount, MAX_SPATIAL_NODES);
		const uint8_t evCount = static_cast<uint8_t>(std::min<uint32_t>(events.Count, MAX_TACTICAL_EVENTS));
		const bool fog = IsFogOfWarMatchV2();
		const bool underAttack = (nowFrame - graph.Intel.LastBaseRaidedFrame) <= 300;
		const bool lowPower = pHouse->HasLowPower();

		outPacket.Frame = static_cast<uint32_t>(nowFrame);
		outPacket.HouseIndex = static_cast<uint8_t>(std::clamp(pHouse->ArrayIndex, 0, 255));
		outPacket.NodeCount = nodeCount;
		outPacket.EventCount = evCount;
		outPacket.ObsFlags = (fog ? (1u << 0) : 0u)
			| (ctx.IsHumanRecorded ? (1u << 1) : 0u)
			| (pHouse->MapIsClear ? (1u << 2) : 0u)
			| (underAttack ? (1u << 3) : 0u)
			| (lowPower ? (1u << 4) : 0u);
		outPacket.Reserved0 = 0u;

		// Copy graph topology and pack all 62 fixed-slot sequence tokens
		for (uint8_t i = 0u; i < MAX_SPATIAL_NODES; ++i)
		{
			outPacket.NodeMeta[i] = i < nodeCount ? graph.NodeMeta[i] : NeuralSpatialNodeMeta {};

			for (uint8_t j = 0u; j < MAX_SPATIAL_NODES; ++j)
				outPacket.EdgeMatrix[i][j] = (i < nodeCount && j < nodeCount) ? graph.EdgeMatrix[i][j] : 0u;
		}

		PackSpatialNodeTokens(pHouse, graph, events, outPacket);
		PackForceRoleTokens(graph, force, outPacket);

		int32_t totalEventFailures = 0;
		int32_t totalEventSuccesses = 0;
		int32_t winKills1800 = 0;
		int32_t winLosses1800 = 0;
		int32_t recentCaptures = 0;
		int32_t recentInfiltrations = 0;
		int32_t recentTaskSuccesses = 0;
		int32_t recentTaskFailures = 0;

		PackEventTokens(pHouse, graph, events, ctx, nowFrame, outPacket,
			totalEventFailures, totalEventSuccesses, winKills1800, winLosses1800,
			recentCaptures, recentInfiltrations, recentTaskSuccesses, recentTaskFailures);
		PackHistoryTokens(graph, ctx, nowFrame, outPacket);

		// Pack SitIn[192] strictly per phase2_spatial_observation.md §7.1
		int16_t* sit = outPacket.SitIn;
		const int32_t credits = std::max(0, static_cast<int32_t>(pHouse->Available_Money()));
		const int32_t powerOut = std::max(0, pHouse->PowerOutput);
		const int32_t powerDrain = std::max(0, pHouse->PowerDrain);
		const int32_t netPower = powerOut - powerDrain;

		int32_t ownRefineries = 0;
		int32_t ownBuildings = 0;

		for (auto const pBld : pHouse->Buildings)
		{
			if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type)
				continue;

			ownBuildings++;

			if (pBld->Type->Refinery || pBld->Type->ResourceDestination)
				ownRefineries++;
		}

		const int32_t ownHarvesters = force.Roles[static_cast<size_t>(V2RoleId::HarvesterMCV)].TotalCount
			- force.OwnMcvs;
		const int32_t harvClamped = std::max(0, ownHarvesters);

		// Economy & Infrastructure [0..31]
		sit[0] = Log1pScaledQ10(credits, 1000);
		sit[1] = ScaleLinearQ10(credits, 10000, 4096);
		sit[2] = Log1pScaledQ10(ctx.IncomeRatePer1000, 1500);
		sit[3] = ctx.IncomeFalling ? ACT_ONE : 0;
		sit[4] = ScaleLinearQ10(std::max(0, credits - 3000), 10000, 4096);
		sit[5] = Log1pScaledQ10(powerOut, 200);
		sit[6] = Log1pScaledQ10(powerDrain, 200);
		sit[7] = ClampRangeQ10(RoundDivide64(static_cast<int64_t>(netPower) * ACT_ONE, 400), -4096, 4096);
		sit[8] = lowPower ? ACT_ONE : 0;
		sit[9] = ScaleLinearQ10(pHouse->ConYards.Count, 2, 4096);
		sit[10] = ScaleLinearQ10(ownRefineries, 3, 4096);
		sit[11] = ScaleLinearQ10(harvClamped, 6, 4096);
		sit[12] = ownRefineries > 0
			? ScaleLinearQ10(static_cast<int64_t>(harvClamped) * 100 / ownRefineries, 200, 4096)
			: 0;
		sit[13] = ScaleLinearQ10(pHouse->NumBarracks, 3, 4096);
		sit[14] = ScaleLinearQ10(pHouse->NumWarFactories, 3, 4096);
		sit[15] = ScaleLinearQ10(pHouse->NumShipyards, 2, 4096);
		sit[16] = ScaleLinearQ10(pHouse->NumAirpads, 2, 4096);
		sit[17] = ScaleLinearQ10(force.OwnFreeAirDocks, 4, 4096);
		sit[18] = ScaleLinearQ10(pHouse->NumOrePurifiers, 2, 2048);
		sit[19] = ScaleLinearQ10(pHouse->UnitRepairStations.Count, 2, 2048);
		sit[20] = ScaleLinearQ10(pHouse->CloningVats.Count, 2, 2048);
		sit[21] = ScaleLinearQ10(force.OwnPowerPlants, 6, 4096);
		sit[22] = ScaleLinearQ10(force.OwnMcvs, 2, 2048);
		sit[23] = pHouse->SpySatActive ? ACT_ONE : 0;
		sit[24] = pHouse->IsTiberiumShort ? ACT_ONE : 0;
		sit[25] = ScaleLinearQ10(ctx.ConsecutivePlacementFails, 5, 2048);

		for (int q = 0; q < 5; ++q)
			sit[26 + q] = ((force.FactoryBusyMask & (1u << q)) != 0u) ? ACT_ONE : 0;

		sit[31] = Log1pScaledQ10(nowFrame, 900);

		// Own Force & Tech Macro [32..55]
		const int32_t ownInfCount = force.Roles[static_cast<size_t>(V2RoleId::InfantryGarrison)].TotalCount
			+ force.Roles[static_cast<size_t>(V2RoleId::SpecOpsEngSpy)].TotalCount;
		const int32_t ownVehCount = force.Roles[static_cast<size_t>(V2RoleId::MBT)].TotalCount
			+ force.Roles[static_cast<size_t>(V2RoleId::RaiderFast)].TotalCount
			+ force.Roles[static_cast<size_t>(V2RoleId::AntiInfantry)].TotalCount
			+ force.Roles[static_cast<size_t>(V2RoleId::AntiAir)].TotalCount
			+ force.Roles[static_cast<size_t>(V2RoleId::ArtillerySiege)].TotalCount
			+ force.Roles[static_cast<size_t>(V2RoleId::TransportCarryall)].TotalCount;
		const int32_t ownNavCount = force.Roles[static_cast<size_t>(V2RoleId::NavalSurface)].TotalCount
			+ force.Roles[static_cast<size_t>(V2RoleId::NavalSiege)].TotalCount
			+ force.Roles[static_cast<size_t>(V2RoleId::SubASW)].TotalCount;
		const int32_t ownAirCount = force.Roles[static_cast<size_t>(V2RoleId::AirStrike)].TotalCount
			+ force.Roles[static_cast<size_t>(V2RoleId::AirInterceptor)].TotalCount;

		sit[32] = ClampRangeQ10(RoundDivide64(static_cast<int64_t>(std::max(0, force.OwnTechTier)) * ACT_ONE, 100), 0, ACT_ONE);
		sit[33] = Log1pScaledQ10(ownBuildings, 8);
		sit[34] = Log1pScaledQ10(ownInfCount, 8);
		sit[35] = Log1pScaledQ10(ownVehCount, 8);
		sit[36] = Log1pScaledQ10(ownNavCount, 4);
		sit[37] = Log1pScaledQ10(ownAirCount, 4);
		sit[38] = Log1pScaledQ10(force.TotalNetWorth + credits, 5000);
		sit[39] = Log1pScaledQ10(force.OwnAACapacity, 250);
		sit[40] = Log1pScaledQ10(force.OwnHeavySiegeValue, 600);
		sit[41] = ScaleLinearQ10(force.OwnTransportCapacity, 12, 4096);
		sit[42] = force.TotalCombatUnits > 0
			? ClampRangeQ10(RoundDivide64(static_cast<int64_t>(force.OwnEliteUnits) * ACT_ONE, force.TotalCombatUnits), 0, ACT_ONE)
			: 0;
		sit[43] = ScaleLinearQ10(force.OwnDamagedBuildings, 4, 2048);
		sit[44] = ScaleLinearQ10(force.OwnDamagedVehicles, 6, 2048);
		sit[45] = ScaleLinearQ10(force.OwnDamagedHarvesters, 3, 2048);
		sit[46] = ScaleLinearQ10(force.OwnParasitedOrMindCtrl, 4, 2048);
		sit[47] = ScaleLinearQ10(force.OwnTemporaledOrBombed, 4, 2048);
		sit[48] = ScaleLinearQ10(force.OwnParasitedOrMindCtrl + force.OwnTemporaledOrBombed, 4, 2048);
		sit[49] = ScaleLinearQ10(force.OwnReadySupers, 2, 2048);
		sit[50] = ScaleLinearQ10(force.OwnDetectorCoverage, 4, 2048);
		sit[51] = ScaleLinearQ10(force.OwnTunnelCount, 3, 2048);
		sit[52] = ScaleLinearQ10(force.OwnBunkerOrGrinderCount, 3, 2048);
		sit[53] = ScaleLinearQ10(ctx.ActiveTaskCount, MAX_ACTIVE_TASKS, ACT_ONE);
		sit[54] = force.TotalCombatUnits > 0
			? ClampRangeQ10(RoundDivide64(static_cast<int64_t>(ctx.ActiveTaskUnits) * ACT_ONE, force.TotalCombatUnits), 0, ACT_ONE)
			: 0;
		sit[55] = ScaleLinearQ10(nowFrame, 54000, 4096);

		// Fog-Fair Enemy & Map Macro [56..87]
		int32_t aliveEnemies = 0;
		int32_t aliveAllies = 0;
		int32_t scoutedEnemies = 0;

		for (auto const pOther : HouseClass::Array)
		{
			if (!pOther || pOther == pHouse || pOther->Defeated || pOther->IsNeutral() || pOther->IsObserver())
				continue;

			if (pHouse->IsAlliedWith(pOther))
			{
				aliveAllies++;
			}
			else
			{
				aliveEnemies++;

				if (pOther->ArrayIndex >= 0 && pOther->ArrayIndex < 32
					&& ((graph.Intel.ScoutedEnemyMask & (1u << static_cast<uint32_t>(pOther->ArrayIndex))) != 0u))
				{
					scoutedEnemies++;
				}
			}
		}

		const auto& intel = graph.Intel;
		sit[56] = ScaleLinearQ10(aliveEnemies, 4, 2048);
		sit[57] = ScaleLinearQ10(aliveAllies, 4, 2048);
		sit[58] = ScaleLinearQ10(scoutedEnemies, 4, 2048);
		sit[59] = Log1pScaledQ10(intel.StrongestEnemyArmyVal, 400);

		const int64_t advNum = static_cast<int64_t>(force.TotalCombatValue) - intel.StrongestEnemyArmyVal;
		const int64_t advDen = static_cast<int64_t>(force.TotalCombatValue) + intel.StrongestEnemyArmyVal + 100;
		sit[60] = ClampRangeQ10(RoundDivide64(advNum * ACT_ONE, advDen), -ACT_ONE, ACT_ONE);
		sit[61] = Log1pScaledQ10(intel.KnownEnemyBuildings, 8);
		sit[62] = Log1pScaledQ10(intel.KnownEnemyDefenses, 4);
		sit[63] = Log1pScaledQ10(intel.KnownEnemyAADefenses, 4);

		const int64_t enemyShareDen = std::max<int64_t>(1, intel.EnemyTotalVal);

		for (int c = 0; c < 5; ++c)
		{
			sit[64 + c] = intel.EnemyTotalVal > 0
				? ClampRangeQ10(RoundDivide64(static_cast<int64_t>(intel.EnemyCategoryVal[c]) * ACT_ONE, enemyShareDen), 0, ACT_ONE)
				: 0;
		}

		sit[69] = ScaleLinearQ10(intel.EnemyTotalVal + intel.KnownEnemyBuildings * 50, 800, ACT_ONE);
		sit[70] = Log1pScaledQ10(intel.EnemyAirThreatVal, 200);
		sit[71] = Log1pScaledQ10(std::max(0, intel.EnemyAirThreatVal - force.OwnAACapacity), 200);
		sit[72] = Log1pScaledQ10(intel.RushPressure, 300);
		sit[73] = ((intel.DetectionNeedMask & (1u << 0)) != 0u) ? ACT_ONE : 0;
		sit[74] = ((intel.DetectionNeedMask & (1u << 1)) != 0u) ? ACT_ONE : 0;
		sit[75] = ((intel.DetectionNeedMask & (1u << 2)) != 0u) ? ACT_ONE : 0;
		sit[76] = ScaleLinearQ10(intel.KnownBrokenBridges, 4, 2048);
		sit[77] = intel.SeaLaneBlocked ? ACT_ONE : 0;
		sit[78] = intel.FleetBlockActive ? ACT_ONE : 0;
		sit[79] = ClampRangeQ10(intel.ExploredPctQ10, 0, ACT_ONE);
		sit[80] = ScaleLinearQ10(intel.FreeOreHomeCount, 4, 2048);
		sit[81] = ScaleLinearQ10(intel.FreeOreIslandCount, 4, 2048);
		sit[82] = ScaleLinearQ10(intel.NeutralTechHomeCount, 3, 2048);
		sit[83] = ScaleLinearQ10(intel.NeutralTechIslandCount, 3, 2048);
		sit[84] = ScaleLinearQ10(intel.EmptyUrbanCount, 6, 2048);
		sit[85] = ScaleLinearQ10(intel.EnemyUrbanCount, 6, 2048);

		// Deterministic fog-fair cue: ACT_ONE when house has an idle Engineer/capturer
		// and zero known/explored capturable tech buildings, signaling early scouting need.
		bool hasIdleEngineer = false;

		for (auto const pInf : InfantryClass::Array)
		{
			if (!pInf || !pInf->IsAlive || pInf->InLimbo || pInf->Owner != pHouse || !pInf->Type)
				continue;

			if (!pInf->Type->Engineer)
				continue;

			bool idle = false;

			if (ctx.IsHumanRecorded)
			{
				idle = pInf->Target == nullptr
					&& pInf->Destination == nullptr
					&& pInf->CurrentMission != Mission::Move
					&& pInf->CurrentMission != Mission::Enter
					&& pInf->CurrentMission != Mission::Attack
					&& pInf->CurrentMission != Mission::Unload
					&& pInf->CurrentMission != Mission::Repair;
			}
			else
			{
				idle = (ClassifyV2CommitState(pHouse, pInf) == V2CommitState::Idle);
			}

			if (idle)
			{
				hasIdleEngineer = true;
				break;
			}
		}

		bool hasKnownCapturableTech = (intel.NeutralTechHomeCount > 0 || intel.NeutralTechIslandCount > 0);

		if (hasIdleEngineer && !hasKnownCapturableTech)
		{
			auto const knownFn = ctx.IsEnemyBuildingKnownFn ? ctx.IsEnemyBuildingKnownFn : DefaultEnemyBuildingKnown;

			for (auto const pBld : BuildingClass::Array)
			{
				if (!pBld || !pBld->IsAlive || pBld->InLimbo || !pBld->Type || !pBld->Type->Capturable || !pBld->Owner)
					continue;

				if (pBld->Owner == pHouse || pHouse->IsAlliedWith(pBld->Owner))
					continue;

				const bool isTechBld = (pBld->Type->ProduceCashAmount > 0
					|| pBld->Type->ProduceCashStartup > 0
					|| pBld->Type->Hospital
					|| pBld->Type->Armory
					|| (pBld->Type->TechLevel < 0 && !pBld->Type->CanBeOccupied && !pBld->Type->ConstructionYard));

				if (!isTechBld)
					continue;

				if (pBld->Owner->IsNeutral())
				{
					if (!ctx.IsHumanRecorded && IsCellExploredByV2(pHouse, pBld->GetMapCoords()))
					{
						hasKnownCapturableTech = true;
						break;
					}
				}
				else if (knownFn(pHouse, pBld, ctx.VisionUserData))
				{
					hasKnownCapturableTech = true;
					break;
				}
			}
		}

		sit[86] = (hasIdleEngineer && !hasKnownCapturableTech) ? ACT_ONE : 0;
		sit[87] = ComputeFogFairEnemySwUrgencyQ10(pHouse,
			ctx.IsEnemyBuildingKnownFn ? ctx.IsEnemyBuildingKnownFn : DefaultEnemyBuildingKnown,
			ctx.VisionUserData);

		// Rules & Map Topology [88..111]
		auto const& gmo = GameModeOptionsClass::Instance;
		sit[88] = gmo.SWAllowed ? ACT_ONE : 0;
		sit[89] = gmo.Crates ? ACT_ONE : 0;
		sit[90] = gmo.ShortGame ? ACT_ONE : 0;
		sit[91] = gmo.BuildOffAlly ? ACT_ONE : 0;
		sit[92] = gmo.MCVRedeploy ? ACT_ONE : 0;
		sit[93] = gmo.BridgeDestruction ? ACT_ONE : 0;
		sit[94] = gmo.MultiEngineer ? ACT_ONE : 0;
		sit[95] = fog ? ACT_ONE : 0;
		sit[96] = pHouse->MapIsClear ? ACT_ONE : 0;

		const int diffIdx = pHouse->GetAIDifficultyIndex();
		sit[97] = diffIdx == 0 ? ACT_ONE : (diffIdx == 1 ? 512 : 0);

		const int32_t mapW = std::max(1, graph.MapWidth);
		const int32_t mapH = std::max(1, graph.MapHeight);
		sit[98] = ClampRangeQ10(RoundDivide64(static_cast<int64_t>(mapW) * ACT_ONE, mapH), 256, 4096);
		sit[99] = Log1pScaledQ10(static_cast<int64_t>(mapW) * mapH, 4096);
		sit[100] = ClampRangeQ10(intel.UsefulWaterFracQ10, 0, ACT_ONE);
		sit[101] = ScaleLinearQ10(intel.DistinctMajorZones, 4, 2048);
		sit[102] = ScaleLinearQ10(intel.TotalBridgeSpans, 6, 2048);
		sit[103] = static_cast<int16_t>(RoundDivide64(static_cast<int64_t>(nodeCount) * ACT_ONE, MAX_SPATIAL_NODES));
		sit[104] = ClampRangeQ10(intel.FrontlineDistQ10, 0, 2048);
		sit[105] = ClampRangeQ10(intel.NearestEnemyBaseDistQ10, 0, 2048);

		int32_t homeZoneNodes = 0;
		int32_t waterNodes = 0;

		for (uint8_t i = 0u; i < nodeCount; ++i)
		{
			if ((graph.EdgeMatrix[0][i] & EdgeBit::SameGroundZone) != 0u)
				homeZoneNodes++;

			if (graph.NodeMeta[i].WaterZone > 1)
				waterNodes++;
		}

		sit[106] = nodeCount > 0
			? ClampRangeQ10(RoundDivide64(static_cast<int64_t>(homeZoneNodes) * ACT_ONE, nodeCount), 0, ACT_ONE)
			: 0;
		sit[107] = nodeCount > 0
			? ClampRangeQ10(RoundDivide64(static_cast<int64_t>(waterNodes) * ACT_ONE, nodeCount), 0, ACT_ONE)
			: 0;
		sit[108] = evCount > 0
			? ClampRangeQ10(RoundDivide64(static_cast<int64_t>(totalEventFailures) * ACT_ONE, evCount), 0, ACT_ONE)
			: 0;
		sit[109] = evCount > 0
			? ClampRangeQ10(RoundDivide64(static_cast<int64_t>(totalEventSuccesses) * ACT_ONE, evCount), 0, ACT_ONE)
			: 0;
		sit[110] = 0;
		sit[111] = 0;

		// Own SideIndex One-Hot [112..143] — strictly disjoint
		static_assert(112 + 32 == 144);

		if (pHouse->SideIndex >= 0 && pHouse->SideIndex < 32)
			sit[112 + pHouse->SideIndex] = ACT_ONE;

		// Scouted Enemy SideIndex Multi-Hot [144..175] — strictly fog-fair and disjoint
		static_assert(144 + 32 == 176);

		for (auto const pOther : HouseClass::Array)
		{
			if (!pOther || pOther == pHouse || pOther->IsNeutral() || pHouse->IsAlliedWith(pOther))
				continue;

			const int32_t otherIdx = pOther->ArrayIndex;

			if (otherIdx < 0 || otherIdx >= 32)
				continue;

			if ((intel.ScoutedEnemyMask & (1u << static_cast<uint32_t>(otherIdx))) == 0u)
				continue;

			if (pOther->SideIndex >= 0 && pOther->SideIndex < 32)
				sit[144 + pOther->SideIndex] = ACT_ONE;
		}

		// Recent Outcomes & Combat State [176..191]
		sit[176] = Log1pScaledQ10(winKills1800, 1500);
		sit[177] = Log1pScaledQ10(winLosses1800, 1500);
		sit[178] = ClampRangeQ10(RoundDivide64(static_cast<int64_t>(winKills1800 - winLosses1800) * ACT_ONE,
			static_cast<int64_t>(winKills1800) + winLosses1800 + 500), -ACT_ONE, ACT_ONE);
		sit[179] = ScaleLinearQ10(recentCaptures, 3, 2048);
		sit[180] = ScaleLinearQ10(recentInfiltrations, 3, 2048);
		sit[181] = ScaleLinearQ10(recentTaskSuccesses, 4, 2048);
		sit[182] = ScaleLinearQ10(recentTaskFailures, 4, 2048);

		const int32_t baseRaidAge = nowFrame - intel.LastBaseRaidedFrame;
		sit[183] = (baseRaidAge >= 0 && baseRaidAge < 900)
			? ClampRangeQ10(RoundDivide64(static_cast<int64_t>(900 - baseRaidAge) * ACT_ONE, 900), 0, ACT_ONE)
			: 0;

		const int32_t harvRaidAge = nowFrame - intel.LastHarvRaidedFrame;
		sit[184] = (harvRaidAge >= 0 && harvRaidAge < 900)
			? ClampRangeQ10(RoundDivide64(static_cast<int64_t>(900 - harvRaidAge) * ACT_ONE, 900), 0, ACT_ONE)
			: 0;

		sit[185] = intel.BridgeContested ? ACT_ONE : 0;
		sit[186] = intel.NavalCombatActive ? ACT_ONE : 0;
		sit[187] = intel.AirCombatActive ? ACT_ONE : 0;
		sit[188] = 0;
		sit[189] = 0;
		sit[190] = 0;
		sit[191] = 0;

		// Final defensive Q4.10 saturation sweep over SitIn and SeqTokens
		for (size_t i = 0u; i < D_SIT_IN; ++i)
			outPacket.SitIn[i] = ClampQ10(outPacket.SitIn[i]);

		for (size_t s = 0u; s < N_SEQ_FIXED; ++s)
		{
			for (size_t d = 0u; d < D_TOK_IN; ++d)
				outPacket.SeqTokens[s][d] = ClampQ10(outPacket.SeqTokens[s][d]);
		}
	}

	void BuildObservationPacket(const HouseClass* pHouse, const V2SpatialGraph& graph,
		const V2OwnForceSummary& force, const NeuralTacticalEventRing& events,
		Phv2ObservationPacket& outPacket, bool isHumanRecorded) noexcept
	{
		std::array<V2HistoryPickEntry, MAX_HISTORY_TOKENS> histBuf {};
		V2ObservationHouseContext ctx {};
		BuildDefaultHouseContext(pHouse, isHumanRecorded, histBuf, ctx);
		BuildObservationPacketWithContext(pHouse, graph, force, events, ctx, outPacket);
	}

	void BuildObservationPacket(const HouseClass* pHouse, Phv2ObservationPacket& outPacket) noexcept
	{
		BuildObservationPacketForAI(pHouse, outPacket);
	}

	void BuildObservationPacketForAI(const HouseClass* pHouse, Phv2ObservationPacket& outPacket) noexcept
	{
		if (!pHouse)
		{
			std::memset(&outPacket, 0, sizeof(outPacket));
			return;
		}

		BuildObservationPacket(pHouse, GetSpatialGraph(pHouse), GetForceSummary(pHouse),
			GetEventRing(pHouse), outPacket, false);
	}

	void FillCandidateDynQ10WithContext(const HouseClass* pHouse, const V2OwnForceSummary& force,
		const NeuralTacticalEventRing& events, const V2ObservationHouseContext& ctx, uint8_t queueId,
		const V2CandidateDescriptor& desc, int32_t totalOwnedInQueue, int16_t outDyn[D_CAND_DYN]) noexcept
	{
		std::memset(outDyn, 0, sizeof(int16_t) * D_CAND_DYN);

		if (!desc.Type || desc.TypeIndex < 0)
		{
			outDyn[0] = ACT_ONE;
			return;
		}

		const int32_t availMoney = pHouse ? std::max(0, static_cast<int32_t>(pHouse->Available_Money())) : 0;
		const int32_t cost = std::max(1, desc.Cost > 0 ? desc.Cost : desc.Type->Cost);
		const int32_t owned = std::max(0, desc.OwnedCount);

		outDyn[0] = 0;
		outDyn[1] = Log1pScaledQ10(owned, 2);
		outDyn[2] = desc.InProductionNow ? ACT_ONE : 0;
		outDyn[3] = ClampRangeQ10(RoundDivide64(static_cast<int64_t>(availMoney) * ACT_ONE, cost), 0, 4096);

		if (availMoney >= cost)
		{
			outDyn[4] = 0;
		}
		else
		{
			const int32_t incomeRate = std::max(100, ctx.IncomeRatePer1000);
			const int64_t framesToAfford = RoundDivide64(static_cast<int64_t>(cost - availMoney) * 1000, incomeRate);
			outDyn[4] = ScaleLinearQ10(framesToAfford, 900, 4096);
		}

		outDyn[5] = ClampRangeQ10(RoundDivide64(static_cast<int64_t>(owned) * ACT_ONE, std::max(1, totalOwnedInQueue)), 0, ACT_ONE);

		const V2RoleId role = GetCachedRoleId(desc.Type);
		const uint8_t roleIdx = static_cast<uint8_t>(role);

		if (roleIdx < NUM_FORCE_ROLES)
		{
			const auto& acc = force.Roles[roleIdx];
			outDyn[6] = ClampRangeQ10(RoundDivide64(static_cast<int64_t>(acc.TotalCount) * ACT_ONE,
				std::max(1, force.TotalCombatUnits)), 0, ACT_ONE);
			outDyn[7] = Log1pScaledQ10(acc.StateCount[static_cast<size_t>(V2CommitState::Idle)], 4);
		}

		if (queueId == 0u && desc.Type->WhatAmI() == AbstractType::BuildingType)
		{
			auto const pBld = static_cast<const BuildingTypeClass*>(desc.Type);
			const int32_t netPower = pHouse ? (pHouse->PowerOutput - pHouse->PowerDrain) : 0;
			const int32_t afterPower = netPower + pBld->PowerBonus - pBld->PowerDrain;
			outDyn[8] = ClampRangeQ10(RoundDivide64(static_cast<int64_t>(afterPower) * ACT_ONE, 400), -4096, 4096);
			outDyn[9] = pBld->BuildCat == BuildCat::Combat ? ACT_ONE : 0;
		}
		else
		{
			outDyn[8] = 0;
			outDyn[9] = 0;
		}

		outDyn[10] = (queueId == 4u) ? (desc.FreeDockAvailable ? ACT_ONE : 0) : ACT_ONE;

		// Check HistoryPick[0..3] of this queue
		if (ctx.HistoryNewestFirst)
		{
			const uint8_t lim = std::min<uint8_t>(ctx.HistoryCount, 4u);

			for (uint8_t h = 0u; h < lim; ++h)
			{
				const auto& prev = ctx.HistoryNewestFirst[h];

				if (prev.QueueOrAction == queueId && prev.TypeIndex == desc.TypeIndex && prev.IsWaitSave == 0u)
				{
					outDyn[11] = ACT_ONE;
					break;
				}
			}
		}

		// Check recent failed/raided tactical events[0..7] matching role
		const uint32_t evLim = std::min<uint32_t>(events.Count, 8u);

		for (uint32_t k = 0u; k < evLim; ++k)
		{
			const uint32_t idx = (events.Head + NeuralTacticalEventRing::Capacity - 1u - k)
				& (NeuralTacticalEventRing::Capacity - 1u);
			const auto& ev = events.Entries[idx];
			const bool isLoss = ((ev.OutcomeFlags & OutcomeFailed) != 0u)
				|| ev.EventKind == static_cast<uint8_t>(NeuralTacticalEventKind::BaseRaided);

			if (isLoss && ev.PrimaryRole == roleIdx)
			{
				outDyn[12] = ACT_ONE;
				break;
			}
		}

		outDyn[13] = desc.MatchesDirective ? ACT_ONE : 0;

		if (desc.Type->BuildLimit > 0)
		{
			const int32_t rem = std::max(0, desc.Type->BuildLimit - owned);
			outDyn[14] = ClampRangeQ10(RoundDivide64(static_cast<int64_t>(rem) * ACT_ONE, desc.Type->BuildLimit), 0, ACT_ONE);
		}
		else
		{
			outDyn[14] = ACT_ONE;
		}

		int32_t buildFrames = desc.BuildTimeFrames;

		if (buildFrames <= 0)
			buildFrames = std::max(15, cost / 2);

		outDyn[15] = Log1pScaledQ10(buildFrames, 300);

		for (size_t i = 0u; i < D_CAND_DYN; ++i)
			outDyn[i] = ClampQ10(outDyn[i]);
	}

	void FillCandidateDynQ10(const HouseClass* pHouse, const V2OwnForceSummary& force,
		const NeuralTacticalEventRing& events, uint8_t queueId, const V2CandidateDescriptor& desc,
		int32_t totalOwnedInQueue, int16_t outDyn[D_CAND_DYN]) noexcept
	{
		std::array<V2HistoryPickEntry, MAX_HISTORY_TOKENS> histBuf {};
		V2ObservationHouseContext ctx {};
		BuildDefaultHouseContext(pHouse, false, histBuf, ctx);
		FillCandidateDynQ10WithContext(pHouse, force, events, ctx, queueId, desc, totalOwnedInQueue, outDyn);
	}

	void TruncateQueueCandidates(uint8_t queueId, std::vector<V2CandidateDescriptor>& ioCandidates,
		int16_t mustKeepTypeIndex) noexcept
	{
		const uint16_t cap = queueId < NUM_PROD_QUEUES ? QUEUE_MAX_CANDS[queueId] : static_cast<uint16_t>(12u);
		const size_t maxReal = cap > 1u ? static_cast<size_t>(cap - 1u) : 0u;

		if (ioCandidates.size() > maxReal)
		{
			std::sort(ioCandidates.begin(), ioCandidates.end(),
				[mustKeepTypeIndex](const V2CandidateDescriptor& a, const V2CandidateDescriptor& b)
			{
				const bool aKeep = (mustKeepTypeIndex >= 0 && a.TypeIndex == mustKeepTypeIndex);
				const bool bKeep = (mustKeepTypeIndex >= 0 && b.TypeIndex == mustKeepTypeIndex);

				if (aKeep != bKeep)
					return aKeep > bKeep;

				if (a.InProductionNow != b.InProductionNow)
					return a.InProductionNow > b.InProductionNow;

				if (a.OwnsNativeSide != b.OwnsNativeSide)
					return a.OwnsNativeSide > b.OwnsNativeSide;

				if (a.Cost != b.Cost)
					return a.Cost > b.Cost;

				return a.TypeIndex < b.TypeIndex;
			});

			ioCandidates.resize(maxReal);
		}

		std::sort(ioCandidates.begin(), ioCandidates.end(),
			[](const V2CandidateDescriptor& a, const V2CandidateDescriptor& b)
		{
			return a.TypeIndex < b.TypeIndex;
		});
	}

	void ComputeTypeStaticTraitsQ10(const TechnoTypeClass* pType, int16_t outTraits[D_CAND_STATIC]) noexcept
	{
		std::memset(outTraits, 0, sizeof(int16_t) * D_CAND_STATIC);

		if (!pType)
			return;

		const AbstractType rtti = pType->WhatAmI();
		int32_t catIdx = -1;

		if (rtti == AbstractType::BuildingType)
			catIdx = 0;
		else if (rtti == AbstractType::InfantryType)
			catIdx = 1;
		else if (rtti == AbstractType::UnitType)
			catIdx = pType->Naval ? 3 : 2;
		else if (rtti == AbstractType::AircraftType)
			catIdx = 4;

		// Category one-hot [0..4]
		if (catIdx >= 0 && catIdx < 5)
			outTraits[catIdx] = ACT_ONE;

		// Functional role one-hot [5..18]
		const V2RoleId role = GetCachedRoleId(pType);

		if (static_cast<uint8_t>(role) < NUM_FORCE_ROLES)
			outTraits[5 + static_cast<int>(role)] = ACT_ONE;

		// Core economy, survivability, mobility, and sensing [19..46]
		outTraits[19] = Log1pScaledQ10(std::max(0, pType->Cost), 1000);
		outTraits[20] = ScaleLinearQ10(std::max(0, pType->Cost), 5000, 4096);
		outTraits[21] = Log1pScaledQ10(std::max(0, pType->Strength), 300);
		outTraits[22] = ScaleLinearQ10(std::clamp(pType->TechLevel, 0, 10), 10, ACT_ONE);
		outTraits[23] = ScaleLinearQ10(std::max(0, pType->Speed), 10, 2048);
		outTraits[24] = ScaleLinearQ10(std::max(0, pType->Sight), 10, 2048);
		outTraits[25] = ScaleLinearQ10(std::max(0, pType->SensorsSight), 10, 2048);
		outTraits[26] = ScaleLinearQ10(std::max(0, pType->Passengers), 8, 2048);
		outTraits[27] = ScaleLinearQ10(std::max(0, DoubleToScaledInt(pType->Size, 100)), 600, 2048);
		outTraits[28] = ScaleLinearQ10(std::max(0, DoubleToScaledInt(pType->SizeLimit, 100)), 600, 2048);
		outTraits[29] = ScaleLinearQ10(std::max(0, pType->Storage), 40, 2048);
		outTraits[30] = ScaleLinearQ10(std::max(0, pType->WeaponCount), 4, 2048);
		outTraits[31] = pType->BuildLimit > 0 ? ScaleLinearQ10(pType->BuildLimit, 4, 2048) : 0;
		outTraits[32] = ScaleLinearQ10(std::max(0, pType->Ammo), 6, 2048);
		outTraits[33] = Log1pScaledQ10(std::max(0, pType->Points), 30);
		outTraits[34] = Log1pScaledQ10(GetCombatValueV2(pType, false), 150);
		outTraits[35] = Log1pScaledQ10(GetCombatValueV2(pType, true), 120);

		// Armor one-hot [36..46] (11 YR armor types)
		const int armorIdx = static_cast<int>(pType->Armor);

		if (armorIdx >= 0 && armorIdx < 11)
			outTraits[36 + armorIdx] = ACT_ONE;

		// SpeedType one-hot [47..54] (8 common speed classes)
		const int speedTypeIdx = static_cast<int>(pType->SpeedType);

		if (speedTypeIdx >= 0 && speedTypeIdx < 8)
			outTraits[47 + speedTypeIdx] = ACT_ONE;

		// MovementZone one-hot [55..67] (13 movement zone enums)
		const int mzIdx = static_cast<int>(pType->MovementZone);

		if (mzIdx >= 0 && mzIdx < 13)
			outTraits[55 + mzIdx] = ACT_ONE;

		// Common techno capability flags [68..91]
		outTraits[68] = pType->Naval ? ACT_ONE : 0;
		outTraits[69] = pType->ResourceGatherer ? ACT_ONE : 0;
		outTraits[70] = pType->ResourceDestination ? ACT_ONE : 0;
		outTraits[71] = pType->Crusher ? ACT_ONE : 0;
		outTraits[72] = pType->OmniCrusher ? ACT_ONE : 0;
		outTraits[73] = pType->Sensors ? ACT_ONE : 0;
		outTraits[74] = pType->Cloakable ? ACT_ONE : 0;
		outTraits[75] = pType->Underwater ? ACT_ONE : 0;
		outTraits[76] = pType->ConsideredAircraft ? ACT_ONE : 0;
		outTraits[77] = pType->Organic ? ACT_ONE : 0;
		outTraits[78] = pType->OpenTopped ? ACT_ONE : 0;
		outTraits[79] = pType->DeployFire ? ACT_ONE : 0;
		outTraits[80] = pType->JumpJet ? ACT_ONE : 0;
		outTraits[81] = pType->ImmuneToPsionics ? ACT_ONE : 0;
		outTraits[82] = pType->ImmuneToRadiation ? ACT_ONE : 0;
		outTraits[83] = pType->ImmuneToVeins ? ACT_ONE : 0;
		outTraits[84] = pType->Teleporter ? ACT_ONE : 0;
		outTraits[85] = pType->SelfHealing ? ACT_ONE : 0;
		outTraits[86] = pType->Explodes ? ACT_ONE : 0;
		outTraits[87] = pType->Crewed ? ACT_ONE : 0;
		outTraits[88] = pType->Spawns != nullptr ? ACT_ONE : 0;
		outTraits[89] = ScaleLinearQ10(std::max(0, pType->SpawnsNumber), 5, 2048);
		outTraits[90] = pType->DeploysInto != nullptr ? ACT_ONE : 0;
		outTraits[91] = pType->UndeploysInto != nullptr ? ACT_ONE : 0;

		// Subclass-specific traits [92..135]
		if (rtti == AbstractType::BuildingType)
		{
			auto const pBld = static_cast<const BuildingTypeClass*>(pType);
			outTraits[92] = ClampRangeQ10(RoundDivide64(static_cast<int64_t>(pBld->PowerBonus) * ACT_ONE, 200), 0, 4096);
			outTraits[93] = ClampRangeQ10(RoundDivide64(static_cast<int64_t>(pBld->PowerDrain) * ACT_ONE, 200), 0, 4096);
			outTraits[94] = ClampRangeQ10(RoundDivide64(static_cast<int64_t>(pBld->PowerBonus - pBld->PowerDrain) * ACT_ONE, 200),
				-4096, 4096);
			outTraits[95] = ScaleLinearQ10(std::max(0, pBld->NumberOfDocks), 4, 2048);
			int32_t resProdAmount = std::max(0, pBld->ProduceCashAmount);

			if (auto const pTypeExt = TechnoTypeExt::TryFetch(pBld))
			{
				for (auto const& prod : pTypeExt->ResourceProductions)
				{
					if (prod.Amount > 0)
						resProdAmount += prod.Amount * 20;
				}
			}

			outTraits[96] = Log1pScaledQ10(resProdAmount, 50);
			outTraits[97] = pBld->BuildCat == BuildCat::Combat ? ACT_ONE : 0;
			outTraits[98] = pBld->ConstructionYard ? ACT_ONE : 0;
			outTraits[99] = pBld->Factory == AbstractType::InfantryType ? ACT_ONE : 0;
			outTraits[100] = (pBld->Factory == AbstractType::UnitType && !pBld->Naval) ? ACT_ONE : 0;
			outTraits[101] = (pBld->Factory == AbstractType::UnitType && pBld->Naval) ? ACT_ONE : 0;
			outTraits[102] = (pBld->Factory == AbstractType::AircraftType || pBld->Helipad) ? ACT_ONE : 0;
			outTraits[103] = pBld->Refinery ? ACT_ONE : 0;
			outTraits[104] = (pBld->OrePurifier || pBld->FactoryPlant) ? ACT_ONE : 0;
			outTraits[105] = pBld->Powered ? ACT_ONE : 0;
			outTraits[106] = pBld->Radar ? ACT_ONE : 0;
			outTraits[107] = pBld->SpySat ? ACT_ONE : 0;
			outTraits[108] = pBld->UnitRepair ? ACT_ONE : 0;
			outTraits[109] = pBld->Cloning ? ACT_ONE : 0;
			outTraits[110] = pBld->Grinding ? ACT_ONE : 0;
			outTraits[111] = pBld->IsBaseDefense ? ACT_ONE : 0;
			outTraits[112] = pBld->Capturable ? ACT_ONE : 0;
			outTraits[113] = pBld->CanBeOccupied ? ACT_ONE : 0;
			outTraits[114] = ScaleLinearQ10(std::max(0, pBld->MaxNumberOccupants), 10, 2048);
			outTraits[115] = pBld->Wall ? ACT_ONE : 0;
			outTraits[116] = pBld->SensorArray ? ACT_ONE : 0;
			outTraits[117] = pBld->CloakGenerator ? ACT_ONE : 0;
			outTraits[118] = pBld->Hospital ? ACT_ONE : 0;
			outTraits[119] = pBld->Armory ? ACT_ONE : 0;
			outTraits[120] = pBld->HasSuperWeapon() ? ACT_ONE : 0;
			outTraits[121] = pBld->FreeUnit != nullptr ? ACT_ONE : 0;
			outTraits[122] = (pBld->PowersUpBuilding[0] != '\0') ? ACT_ONE : 0;
			outTraits[123] = ScaleLinearQ10(std::max(0, pBld->Upgrades), 3, 2048);

			if (auto const pBldExt = BuildingTypeExt::TryFetch(pBld))
			{
				if (!pBldExt->PowersUp_Buildings.empty())
					outTraits[122] = ACT_ONE;
			}
		}
		else if (rtti == AbstractType::InfantryType)
		{
			auto const pInf = static_cast<const InfantryTypeClass*>(pType);
			outTraits[124] = pInf->Engineer ? ACT_ONE : 0;
			outTraits[125] = pInf->Infiltrate ? ACT_ONE : 0;
			outTraits[126] = pInf->Agent ? ACT_ONE : 0;
			outTraits[127] = pInf->Thief ? ACT_ONE : 0;
			outTraits[128] = pInf->C4 ? ACT_ONE : 0;
			outTraits[129] = pInf->Ivan ? ACT_ONE : 0;
			outTraits[130] = pInf->Occupier ? ACT_ONE : 0;
			outTraits[131] = pInf->Assaulter ? ACT_ONE : 0;
			outTraits[132] = pInf->Cyborg ? ACT_ONE : 0;
			outTraits[133] = pInf->Fearless ? ACT_ONE : 0;
		}
		else if (rtti == AbstractType::UnitType)
		{
			auto const pUnit = static_cast<const UnitTypeClass*>(pType);
			outTraits[124] = pUnit->Harvester ? ACT_ONE : 0;
			outTraits[125] = pUnit->Weeder ? ACT_ONE : 0;
			outTraits[126] = (pUnit->DeploysInto && pUnit->DeploysInto->ConstructionYard) ? ACT_ONE : 0;
			outTraits[127] = (pUnit->DeploysInto && pUnit->DeploysInto->Refinery) ? ACT_ONE : 0;
			outTraits[128] = (pUnit->DeploysInto && pUnit->DeploysInto->IsBaseDefense) ? ACT_ONE : 0;
		}
		else if (rtti == AbstractType::AircraftType)
		{
			auto const pAir = static_cast<const AircraftTypeClass*>(pType);
			outTraits[130] = pAir->Carryall ? ACT_ONE : 0;
			outTraits[131] = pAir->AirportBound ? ACT_ONE : 0;
			outTraits[132] = pAir->Landable ? ACT_ONE : 0;
			outTraits[133] = pAir->Fighter ? ACT_ONE : 0;
		}

		// Primary weapon [136..177] (42 dims) and Secondary weapon [178..219] (42 dims)
		EncodeWeaponBlockQ10(pType, pType->GetWeapon(0, false).WeaponType, &outTraits[136]);
		EncodeWeaponBlockQ10(pType, pType->GetWeapon(1, false).WeaponType, &outTraits[178]);

		// Elite weapon upgrade summary & compact tactical signature [220..226] (7 dims)
		auto const pElite0 = pType->GetWeapon(0, true).WeaponType;
		auto const pElite1 = pType->GetWeapon(1, true).WeaponType;
		auto resolveDps = [pType](const WeaponTypeClass* pW, bool isElite) noexcept -> int32_t
		{
			int32_t d = 0, b = 1, r = 1, dps = 0;
			const WarheadTypeClass* wh = nullptr;
			ResolveSpawnerWeaponStats(pType, pW, isElite, d, b, r, dps, wh);
			return dps;
		};
		const int32_t eliteDps = resolveDps(pElite0, true) + resolveDps(pElite1, true);
		const int32_t baseDps = resolveDps(pType->GetWeapon(0, false).WeaponType, false)
			+ resolveDps(pType->GetWeapon(1, false).WeaponType, false);

		outTraits[220] = Log1pScaledQ10(eliteDps, 100);
		outTraits[221] = baseDps > 0
			? ClampRangeQ10(RoundDivide64(static_cast<int64_t>(eliteDps) * ACT_ONE, baseDps), 0, 4096)
			: 0;
		outTraits[222] = (pElite0 && pElite0->Projectile && pElite0->Projectile->AA) ? ACT_ONE : 0;
		{
			int32_t ed = 0, eb = 1, er = 1, edps = 0;
			const WarheadTypeClass* pEliteWh = nullptr;
			ResolveSpawnerWeaponStats(pType, pElite0, true, ed, eb, er, edps, pEliteWh);
			outTraits[223] = pEliteWh
				? ClampRangeQ10(FloatToScaledInt(pEliteWh->CellSpread, 256), 0, 4096)
				: 0;
		}

		// Deployer/FreeUnit bonus summary
		if (pType->DeploysInto)
			outTraits[224] = Log1pScaledQ10(std::max(0, pType->DeploysInto->Cost), 1000);

		if (rtti == AbstractType::BuildingType)
		{
			auto const pBld = static_cast<const BuildingTypeClass*>(pType);

			if (pBld->FreeUnit)
				outTraits[225] = Log1pScaledQ10(std::max(0, pBld->FreeUnit->Cost), 1000);
		}

		// Prerequisite depth proxy
		if (auto const pExt = TechnoTypeExt::TryFetch(pType))
			outTraits[226] = ScaleLinearQ10(static_cast<int32_t>(pExt->Prerequisite.size()), 4, 2048);
		else
			outTraits[226] = ScaleLinearQ10(pType->Prerequisite.Count, 4, 2048);

		for (size_t i = 0u; i < D_CAND_STATIC; ++i)
			outTraits[i] = ClampQ10(outTraits[i]);
	}

	void FillPrivilegedCriticTelemetry(const HouseClass* pHouse, const V2SpatialGraph& graph,
		const V2OwnForceSummary& force, V2RolloutStep& outStep) noexcept
	{
		(void)force;
		std::memset(outStep.PrivCriticFeatsQ10, 0, sizeof(outStep.PrivCriticFeatsQ10));

		if (!pHouse)
			return;

		int32_t ownProdVal = 0;
		int32_t ownDefVal = 0;
		int32_t ownAirVal = 0;
		int32_t ownNavVal = 0;

		ComputeHousePrivilegedStats(pHouse, outStep.OwnNetWorth, outStep.OwnArmyValue, outStep.OwnCredits,
			outStep.OwnConYards, outStep.OwnFactories, outStep.OwnPowerRatioPct, outStep.OwnMaxTechTier,
			outStep.OwnTechDerricks, outStep.OwnHarvesterCount, ownProdVal, ownDefVal, ownAirVal, ownNavVal);

		// Aggregate strongest hostile opponent (and sum across all enemies for team/FFA parity)
		int32_t bestOppNet = -1;
		int32_t oppProdVal = 0;
		int32_t oppDefVal = 0;
		int32_t oppAirVal = 0;
		int32_t oppNavVal = 0;
		uint16_t oppHarvesters = 0u;
		const HouseClass* pBestEnemy = nullptr;

		outStep.OppNetWorth = 0;
		outStep.OppArmyValue = 0;
		outStep.OppCredits = 0;
		outStep.OppConYards = 0u;
		outStep.OppFactories = 0u;
		outStep.OppPowerRatioPct = 100u;
		outStep.OppMaxTechTier = 0u;
		outStep.OppTechDerricks = 0;

		for (auto const pOther : HouseClass::Array)
		{
			if (!pOther || pOther == pHouse || pOther->Defeated || pOther->IsNeutral()
				|| pOther->IsObserver() || pHouse->IsAlliedWith(pOther))
			{
				continue;
			}

			int32_t net = 0;
			int32_t army = 0;
			int32_t cred = 0;
			uint16_t cy = 0u;
			uint16_t fac = 0u;
			uint8_t pwr = 100u;
			uint8_t tech = 0u;
			int16_t derr = 0;
			uint16_t harv = 0u;
			int32_t pv = 0;
			int32_t dv = 0;
			int32_t av = 0;
			int32_t nv = 0;

			ComputeHousePrivilegedStats(pOther, net, army, cred, cy, fac, pwr, tech, derr, harv, pv, dv, av, nv);

			if (net > bestOppNet)
			{
				bestOppNet = net;
				pBestEnemy = pOther;
				outStep.OppNetWorth = net;
				outStep.OppArmyValue = army;
				outStep.OppCredits = cred;
				outStep.OppConYards = cy;
				outStep.OppFactories = fac;
				outStep.OppPowerRatioPct = pwr;
				outStep.OppMaxTechTier = tech;
				outStep.OppTechDerricks = derr;
				oppHarvesters = harv;
				oppProdVal = pv;
				oppDefVal = dv;
				oppAirVal = av;
				oppNavVal = nv;
			}
		}

		// Count active economic nodes (ore fields + cash-generating tech structures such as Oil Derricks)
		// controlled by own vs best enemy so PPO receives map-control reward on both Ore and Oil-Control modes.
		uint16_t ownOreNodes = 0u;
		uint16_t oppOreNodes = 0u;
		uint16_t totalOreNodes = 0u;
		const uint8_t nodeCount = std::min<uint8_t>(graph.NodeCount, MAX_SPATIAL_NODES);

		for (uint8_t i = 0u; i < nodeCount; ++i)
		{
			const bool isActiveOre = (graph.NodeMeta[i].AnchorFlags & AnchorOreField) != 0u
				&& (graph.NodeStats[i].FogFairOreVal > 0 || graph.NodeStats[i].OreSpawnerFlag);
			const bool isCashTech = (graph.NodeMeta[i].AnchorFlags & AnchorTechBuilding) != 0u
				&& (graph.NodeStats[i].NeutralTechScore >= 60
					|| graph.NodeStats[i].OwnRefineryCount > 0
					|| graph.NodeStats[i].EnemyEcoVal > 0);

			if (!isActiveOre && !isCashTech)
				continue;

			totalOreNodes++;

			if (graph.NodeStats[i].OwnRefineryCount > 0 || (isActiveOre && graph.NodeStats[i].OwnGroundPower > 300))
				ownOreNodes++;
			else if (graph.NodeStats[i].EnemyEcoVal > 0 || (isActiveOre && graph.NodeStats[i].EnemyGroundArmyVal > 300))
				oppOreNodes++;
		}

		outStep.OwnOreNodesControlled = ownOreNodes;
		outStep.OppOreNodesControlled = oppOreNodes;
		outStep.TotalActiveOreNodes = totalOreNodes;

		// Pack compact actor-invisible 128-dim CTDE critic features (Q4.10)
		int16_t* cf = outStep.PrivCriticFeatsQ10;
		cf[0] = Log1pScaledQ10(outStep.OwnNetWorth, 5000);
		cf[1] = Log1pScaledQ10(outStep.OppNetWorth, 5000);
		cf[2] = ClampRangeQ10(RoundDivide64(static_cast<int64_t>(outStep.OwnNetWorth - outStep.OppNetWorth) * ACT_ONE,
			static_cast<int64_t>(outStep.OwnNetWorth) + outStep.OppNetWorth + 1000), -ACT_ONE, ACT_ONE);
		cf[3] = Log1pScaledQ10(outStep.OwnArmyValue, 2000);
		cf[4] = Log1pScaledQ10(outStep.OppArmyValue, 2000);
		cf[5] = ClampRangeQ10(RoundDivide64(static_cast<int64_t>(outStep.OwnArmyValue - outStep.OppArmyValue) * ACT_ONE,
			static_cast<int64_t>(outStep.OwnArmyValue) + outStep.OppArmyValue + 500), -ACT_ONE, ACT_ONE);
		cf[6] = Log1pScaledQ10(outStep.OwnCredits, 1500);
		cf[7] = Log1pScaledQ10(outStep.OppCredits, 1500);
		cf[8] = ScaleLinearQ10(outStep.OwnConYards, 2, 2048);
		cf[9] = ScaleLinearQ10(outStep.OppConYards, 2, 2048);
		cf[10] = ScaleLinearQ10(outStep.OwnFactories, 6, 2048);
		cf[11] = ScaleLinearQ10(outStep.OppFactories, 6, 2048);
		cf[12] = ScaleLinearQ10(outStep.OwnPowerRatioPct, 100, 2048);
		cf[13] = ScaleLinearQ10(outStep.OppPowerRatioPct, 100, 2048);
		cf[14] = ScaleLinearQ10(outStep.OwnMaxTechTier, 10, ACT_ONE);
		cf[15] = ScaleLinearQ10(outStep.OppMaxTechTier, 10, ACT_ONE);
		cf[16] = ScaleLinearQ10(outStep.OwnHarvesterCount, 6, 2048);
		cf[17] = ScaleLinearQ10(oppHarvesters, 6, 2048);
		cf[18] = Log1pScaledQ10(ownProdVal, 3000);
		cf[19] = Log1pScaledQ10(oppProdVal, 3000);
		cf[20] = Log1pScaledQ10(ownDefVal, 2000);
		cf[21] = Log1pScaledQ10(oppDefVal, 2000);
		cf[22] = Log1pScaledQ10(ownAirVal, 2000);
		cf[23] = Log1pScaledQ10(oppAirVal, 2000);
		cf[24] = Log1pScaledQ10(ownNavVal, 2000);
		cf[25] = Log1pScaledQ10(oppNavVal, 2000);
		cf[26] = ScaleLinearQ10(outStep.OwnTechDerricks, 4, 2048);
		cf[27] = ScaleLinearQ10(outStep.OppTechDerricks, 4, 2048);
		cf[28] = ScaleLinearQ10(ownOreNodes, 4, 2048);
		cf[29] = ScaleLinearQ10(oppOreNodes, 4, 2048);
		cf[30] = ScaleLinearQ10(totalOreNodes, 8, 2048);

		// True omniscient enemy superweapon readiness (actor never sees this!)
		if (pBestEnemy)
		{
			int32_t maxSwProgress = 0;
			int32_t readyCount = 0;

			for (auto const pSuper : pBestEnemy->Supers)
			{
				if (!pSuper || !pSuper->IsPresent || !pSuper->Type)
					continue;

				if (pSuper->IsReady)
				{
					readyCount++;
					maxSwProgress = ACT_ONE;
				}
				else
				{
					const int32_t rech = std::max(1, pSuper->Type->RechargeTime);
					const int32_t left = std::max(0, pSuper->RechargeTimer.GetTimeLeft());
					const int32_t p = static_cast<int32_t>(RoundDivide64(static_cast<int64_t>(std::max(0, rech - left)) * ACT_ONE, rech));

					if (p > maxSwProgress)
						maxSwProgress = p;
				}
			}

			cf[31] = ClampRangeQ10(maxSwProgress, 0, ACT_ONE);
			cf[32] = ScaleLinearQ10(readyCount, 2, 2048);

			// True enemy force role breakdown [33..46] (14 roles, actor-invisible CTDE ground truth)
			std::array<int32_t, NUM_FORCE_ROLES> oppRoleCost {};

			for (auto const pTech : TechnoClass::Array)
			{
				if (!pTech || !pTech->IsAlive || pTech->InLimbo || pTech->Owner != pBestEnemy
					|| pTech->WhatAmI() == AbstractType::Building)
				{
					continue;
				}

				auto const pType = pTech->GetTechnoType();

				if (!pType)
					continue;

				const uint8_t r = static_cast<uint8_t>(GetCachedRoleId(pType));

				if (r < NUM_FORCE_ROLES)
					oppRoleCost[r] += std::max(0, pType->Cost);
			}

			for (uint8_t r = 0u; r < NUM_FORCE_ROLES; ++r)
				cf[33u + r] = Log1pScaledQ10(oppRoleCost[r], 2000);

			// True enemy presence per spatial graph node [47..70] (24 nodes)
			std::array<int32_t, MAX_SPATIAL_NODES> oppNodeVal {};

			for (auto const pTech : TechnoClass::Array)
			{
				if (!pTech || !pTech->IsAlive || pTech->InLimbo || pTech->Owner != pBestEnemy)
					continue;

				auto const pType = pTech->GetTechnoType();

				if (!pType)
					continue;

				const uint8_t n = FindNearestSpatialNode(graph, pTech->GetMapCoords(), 196);

				if (n < nodeCount)
					oppNodeVal[n] += std::max(0, pType->Cost);
			}

			for (uint8_t i = 0u; i < nodeCount; ++i)
				cf[47u + i] = Log1pScaledQ10(oppNodeVal[i], 2000);

			// True opponent SideIndex one-hot [71..102]
			if (pBestEnemy->SideIndex >= 0 && pBestEnemy->SideIndex < 32)
				cf[71 + pBestEnemy->SideIndex] = ACT_ONE;
		}

		// True live ore remaining across map nodes [103..126] (24 nodes, strictly critic-only!)
		for (uint8_t i = 0u; i < nodeCount; ++i)
		{
			int32_t liveOre = 0;
			const CellStruct c = { graph.NodeMeta[i].CellX, graph.NodeMeta[i].CellY };

			for (int dy = -6; dy <= 6; dy += 3)
			{
				for (int dx = -6; dx <= 6; dx += 3)
				{
					CellStruct sample = { static_cast<short>(c.X + dx), static_cast<short>(c.Y + dy) };

					if (auto const pCell = MapClass::Instance.TryGetCellAt(sample))
						liveOre += pCell->GetContainedTiberiumValue();
				}
			}

			cf[103u + i] = Log1pScaledQ10(liveOre * 9, 3000);
		}

		cf[127] = pBestEnemy ? ACT_ONE : 0;

		for (size_t i = 0u; i < 128u; ++i)
			cf[i] = ClampQ10(cf[i]);
	}
}
