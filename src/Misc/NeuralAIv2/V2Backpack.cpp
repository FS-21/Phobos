#include "V2Backpack.h"
#include "V2IPC.h"

#include <HouseClass.h>
#include <SessionClass.h>
#include <Utilities/Debug.h>

#include <Windows.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <memory>

namespace NeuralAIv2
{
	namespace
	{
		constexpr const char* BackpackPrimaryPath = "Resources\\AIv2\\ai_v2_backpack.dat";
		constexpr const char* BackpackMirrorPath = "AIv2\\ai_v2_backpack.dat";
		constexpr int32_t MinLearnFrames = 1800;

		struct HouseBackpackPicks
		{
			bool HasAnyPick { false };
			uint8_t TacPrimVisited[V2BackpackNumContexts][V2BackpackNumPrimitives] {};
			uint8_t TacFracVisited[V2BackpackNumContexts][V2BackpackNumFracs] {};
			uint8_t TacPostureVisited[V2BackpackNumContexts][V2BackpackNumPostures] {};
			uint8_t TacRoleVisited[V2BackpackNumContexts][V2BackpackNumRoles] {};
			uint8_t ProdRoleVisited[V2BackpackNumContexts][V2BackpackNumQueues][V2BackpackNumProdRoles] {};
			uint8_t ProdTypeVisited[V2BackpackNumTypeBuckets] {};
		};

		struct BackpackRuntimeState
		{
			bool Active { false };
			bool LearningEnabled { false };
			bool SavedThisMatch { false };
			int32_t MatchSerial { -1 };
			std::unique_ptr<V2BackpackFile> Data;
			std::unique_ptr<std::array<HouseBackpackPicks, MAX_HOUSES>> Picks;
		};

		BackpackRuntimeState BpkState {};

		bool ReadEnvBool(const char* pName) noexcept
		{
			char buf[16] {};
			const DWORD len = GetEnvironmentVariableA(pName, buf, static_cast<DWORD>(sizeof(buf)));

			if (len == 0u || len >= sizeof(buf))
				return false;

			return buf[0] == '1' || _stricmp(buf, "true") == 0;
		}

		void InitZeroBackpack(
			V2BackpackFile& file,
			uint64_t baseBrainFnv1a64,
			uint64_t baseBrainGen,
			uint64_t rulesSignature) noexcept
		{
			std::memset(&file, 0, sizeof(V2BackpackFile));
			std::memcpy(file.Magic, "PHV2BPK\0", 8u);
			file.Version = V2BackpackVersion;
			file.TotalBytes = V2BackpackTotalBytes;
			file.HeaderBytes = V2BackpackHeaderBytes;
			file.BaseBrainFnv1a64 = baseBrainFnv1a64;
			file.BaseBrainGen = baseBrainGen;
			file.RulesSignature = rulesSignature;
			file.Flags = V2BackpackFlagLearnedInSkirmish;
			file.BackpackFnv1a64 = ComputeFnv1a64(
				reinterpret_cast<const uint8_t*>(&file) + V2BackpackHeaderBytes,
				sizeof(V2BackpackFile) - V2BackpackHeaderBytes);
			file.Crc32 = ComputeCrc32(
				reinterpret_cast<const uint8_t*>(&file) + 24u,
				sizeof(V2BackpackFile) - 24u);
		}

		bool ValidateBackpackBytes(
			const V2BackpackFile& file,
			uint64_t expectedBrainFnv1a64,
			uint64_t expectedRulesSignature) noexcept
		{
			if (std::memcmp(file.Magic, "PHV2BPK\0", 8u) != 0)
				return false;

			if (file.Version != V2BackpackVersion)
				return false;

			if (file.TotalBytes != V2BackpackTotalBytes || file.HeaderBytes != V2BackpackHeaderBytes)
				return false;

			const uint32_t actualCrc = ComputeCrc32(
				reinterpret_cast<const uint8_t*>(&file) + 24u,
				sizeof(V2BackpackFile) - 24u);

			if (actualCrc != file.Crc32)
				return false;

			const uint64_t actualPayloadFnv = ComputeFnv1a64(
				reinterpret_cast<const uint8_t*>(&file) + V2BackpackHeaderBytes,
				sizeof(V2BackpackFile) - V2BackpackHeaderBytes);

			if (actualPayloadFnv != file.BackpackFnv1a64)
				return false;

			if (expectedBrainFnv1a64 != 0ULL && file.BaseBrainFnv1a64 != expectedBrainFnv1a64)
				return false;

			if (expectedRulesSignature != 0ULL && file.RulesSignature != 0ULL
				&& file.RulesSignature != expectedRulesSignature)
			{
				return false;
			}

			return true;
		}

		bool LoadBackpackFromDisk(
			const char* pPath,
			uint64_t expectedBrainFnv1a64,
			uint64_t expectedRulesSignature,
			V2BackpackFile& outFile) noexcept
		{
			if (!pPath || !pPath[0])
				return false;

			HANDLE hFile = CreateFileA(
				pPath,
				GENERIC_READ,
				FILE_SHARE_READ | FILE_SHARE_WRITE,
				nullptr,
				OPEN_EXISTING,
				FILE_ATTRIBUTE_NORMAL,
				nullptr);

			if (hFile == INVALID_HANDLE_VALUE)
				return false;

			LARGE_INTEGER fileSize {};

			if (!GetFileSizeEx(hFile, &fileSize) || fileSize.QuadPart != static_cast<LONGLONG>(sizeof(V2BackpackFile)))
			{
				CloseHandle(hFile);
				return false;
			}

			DWORD bytesRead = 0u;
			const BOOL readOk = ReadFile(hFile, &outFile, static_cast<DWORD>(sizeof(V2BackpackFile)), &bytesRead, nullptr);
			CloseHandle(hFile);

			if (!readOk || bytesRead != sizeof(V2BackpackFile))
				return false;

			return ValidateBackpackBytes(outFile, expectedBrainFnv1a64, expectedRulesSignature);
		}

		bool AtomicSaveBackpackToPath(const char* pPath, const V2BackpackFile& file) noexcept
		{
			if (!pPath || !pPath[0])
				return false;

			char tmpPath[MAX_PATH] {};
			const int n = std::snprintf(tmpPath, sizeof(tmpPath), "%s.tmp", pPath);

			if (n <= 0 || static_cast<size_t>(n) >= sizeof(tmpPath))
				return false;

			HANDLE hFile = CreateFileA(
				tmpPath,
				GENERIC_WRITE,
				0u,
				nullptr,
				CREATE_ALWAYS,
				FILE_ATTRIBUTE_NORMAL,
				nullptr);

			if (hFile == INVALID_HANDLE_VALUE)
				return false;

			DWORD bytesWritten = 0u;
			const BOOL writeOk = WriteFile(
				hFile, &file, static_cast<DWORD>(sizeof(V2BackpackFile)), &bytesWritten, nullptr);
			FlushFileBuffers(hFile);
			CloseHandle(hFile);

			if (!writeOk || bytesWritten != sizeof(V2BackpackFile))
			{
				DeleteFileA(tmpPath);
				return false;
			}

			if (!MoveFileExA(tmpPath, pPath, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
			{
				DeleteFileA(tmpPath);
				return false;
			}

			return true;
		}

		int16_t ClampBiasQ10(int32_t value) noexcept
		{
			if (value > V2BackpackMaxBiasQ10)
				return V2BackpackMaxBiasQ10;

			if (value < -V2BackpackMaxBiasQ10)
				return static_cast<int16_t>(-V2BackpackMaxBiasQ10);

			return static_cast<int16_t>(value);
		}

		int32_t ComputeScaledDelta(int32_t baseStep, uint16_t samples) noexcept
		{
			if (baseStep == 0)
				return 0;

			const int32_t denom = 1 + static_cast<int32_t>(samples / 16u);
			int32_t delta = baseStep / denom;

			if (delta == 0 && samples < 64u)
				delta = (baseStep > 0) ? 1 : -1;

			return delta;
		}

		void ApplyBiasUpdate(int16_t& biasRef, uint16_t* pSamplesRef, int32_t baseStep) noexcept
		{
			const uint16_t curSamples = pSamplesRef ? *pSamplesRef : 0u;
			const int32_t delta = ComputeScaledDelta(baseStep, curSamples);
			biasRef = ClampBiasQ10(static_cast<int32_t>(biasRef) + delta);

			if (pSamplesRef && *pSamplesRef < 65535u)
				(*pSamplesRef)++;
		}
	}

	uint8_t ComputeBackpackContext(int32_t frame, int32_t ownSideIndex, bool aheadInNetWorth) noexcept
	{
		const int32_t phase = (frame < 4500) ? 0
			: (frame < 10800 ? 1 : (frame < 19800 ? 2 : 3));
		const int32_t sideBucket = (ownSideIndex >= 0) ? (ownSideIndex & 3) : 0;
		const int32_t aheadBit = aheadInNetWorth ? 1 : 0;
		return static_cast<uint8_t>((phase * 8) + (sideBucket * 2) + aheadBit);
	}

	uint16_t ComputeBackpackTypeHash512(const char* pTypeId) noexcept
	{
		if (!pTypeId || !pTypeId[0])
			return 0xFFFFu;

		uint32_t hash = 2166136261u;

		for (const unsigned char* p = reinterpret_cast<const unsigned char*>(pTypeId); *p != 0u; ++p)
		{
			hash ^= static_cast<uint32_t>(*p);
			hash *= 16777619u;
		}

		return static_cast<uint16_t>(hash & 511u);
	}

	void ResetBackpackState() noexcept
	{
		BpkState.Active = false;
		BpkState.LearningEnabled = false;
		BpkState.SavedThisMatch = false;
		BpkState.MatchSerial = -1;
		BpkState.Data.reset();
		BpkState.Picks.reset();
	}

	void LoadBackpackForMatch(
		bool headlessMode,
		uint64_t loadedBrainFnv1a64,
		uint64_t loadedBrainGen,
		uint64_t rulesSignature,
		int32_t matchSerial) noexcept
	{
		ResetBackpackState();
		BpkState.MatchSerial = matchSerial;

		if (loadedBrainFnv1a64 == 0ULL)
			return;

		const bool testHeadlessBpk = headlessMode && ReadEnvBool("PHOBOS_V2_TEST_BACKPACK");

		if (headlessMode && !testHeadlessBpk)
			return;

		auto pFile = std::make_unique<V2BackpackFile>();
		const char* loadedPath = nullptr;

		if (LoadBackpackFromDisk(BackpackPrimaryPath, loadedBrainFnv1a64, rulesSignature, *pFile))
			loadedPath = BackpackPrimaryPath;
		else if (LoadBackpackFromDisk(BackpackMirrorPath, loadedBrainFnv1a64, rulesSignature, *pFile))
			loadedPath = BackpackMirrorPath;

		const bool isSkirmish = (!headlessMode && SessionClass::Instance.GameMode == GameMode::Skirmish);

		if (loadedPath)
		{
			BpkState.Data = std::move(pFile);
			BpkState.Active = true;
			BpkState.LearningEnabled = isSkirmish;

			if (isSkirmish)
				BpkState.Picks = std::make_unique<std::array<HouseBackpackPicks, MAX_HOUSES>>();

			if (testHeadlessBpk)
			{
				Debug::Log("[NeuralAIv2] BACKPACK_LOADED (read-only test): path=%s matches=%u W/L/D=%u/%u/%u baseFnv=%016llX bpkFnv=%016llX\n",
					loadedPath,
					BpkState.Data->MatchesCount,
					BpkState.Data->WinsCount,
					BpkState.Data->LossesCount,
					BpkState.Data->DrawsCount,
					static_cast<unsigned long long>(BpkState.Data->BaseBrainFnv1a64),
					static_cast<unsigned long long>(BpkState.Data->BackpackFnv1a64));
			}
			else
			{
				Debug::Log("[NeuralAIv2] Backpack loaded: matches=%u W/L/D=%u/%u/%u baseFnv=%016llX bpkFnv=%016llX (%s)\n",
					BpkState.Data->MatchesCount,
					BpkState.Data->WinsCount,
					BpkState.Data->LossesCount,
					BpkState.Data->DrawsCount,
					static_cast<unsigned long long>(BpkState.Data->BaseBrainFnv1a64),
					static_cast<unsigned long long>(BpkState.Data->BackpackFnv1a64),
					isSkirmish ? "Skirmish learn" : "Multiplayer read-only");
			}

			return;
		}

		if (isSkirmish)
		{
			InitZeroBackpack(*pFile, loadedBrainFnv1a64, loadedBrainGen, rulesSignature);
			BpkState.Data = std::move(pFile);
			BpkState.Active = true;
			BpkState.LearningEnabled = true;
			BpkState.Picks = std::make_unique<std::array<HouseBackpackPicks, MAX_HOUSES>>();
			Debug::Log("[NeuralAIv2] Backpack initialized fresh for Skirmish learning (baseFnv=%016llX).\n",
				static_cast<unsigned long long>(loadedBrainFnv1a64));
		}
	}

	void FinalizeBackpackOnMatchEnd(
		int32_t finalFrame,
		uint8_t winnerHouseIdx,
		const bool* pHouseAssignedToV2,
		const int32_t* pHouseScores) noexcept
	{
		if (!BpkState.Active || !BpkState.LearningEnabled || BpkState.SavedThisMatch
			|| !BpkState.Data || !BpkState.Picks || !pHouseAssignedToV2 || !pHouseScores)
		{
			return;
		}

		if (SessionClass::Instance.GameMode != GameMode::Skirmish || finalFrame < MinLearnFrames)
			return;

		BpkState.SavedThisMatch = true;
		V2BackpackFile& file = *BpkState.Data;
		const HouseClass* pWinnerHouse = (winnerHouseIdx < MAX_HOUSES
			&& static_cast<int>(winnerHouseIdx) < HouseClass::Array.Count)
			? HouseClass::Array.GetItem(static_cast<int>(winnerHouseIdx))
			: nullptr;

		bool updatedAnyHouse = false;
		uint32_t tacUpdates = 0u;
		uint32_t prodUpdates = 0u;

		for (auto const pHouse : HouseClass::Array)
		{
			if (!pHouse || pHouse->ArrayIndex < 0 || pHouse->ArrayIndex >= static_cast<int>(MAX_HOUSES))
				continue;

			const size_t h = static_cast<size_t>(pHouse->ArrayIndex);

			if (!pHouseAssignedToV2[h])
				continue;

			const HouseBackpackPicks& picks = (*BpkState.Picks)[h];

			if (!picks.HasAnyPick)
				continue;

			const int32_t ownScore = std::max<int32_t>(0, pHouseScores[h]);
			int32_t bestOppScore = 0;

			for (auto const pOther : HouseClass::Array)
			{
				if (!pOther || pOther == pHouse || pOther->IsNeutral() || pHouse->IsAlliedWith(pOther))
					continue;

				if (pOther->ArrayIndex < 0 || pOther->ArrayIndex >= static_cast<int>(MAX_HOUSES))
					continue;

				bestOppScore = std::max(bestOppScore, pHouseScores[static_cast<size_t>(pOther->ArrayIndex)]);
			}

			int32_t advQ10 = 0;
			int outcomeKind = 0;

			if (pHouse->IsWinner || (pWinnerHouse && (pHouse == pWinnerHouse || pHouse->IsAlliedWith(pWinnerHouse))))
			{
				advQ10 = 1024;
				outcomeKind = 1;
			}
			else if (pHouse->Defeated || pWinnerHouse)
			{
				advQ10 = -1024;
				outcomeKind = -1;
			}
			else
			{
				const int64_t denom = std::max<int64_t>(1LL, static_cast<int64_t>(ownScore) + static_cast<int64_t>(bestOppScore));
				const int64_t diff = static_cast<int64_t>(ownScore) - static_cast<int64_t>(bestOppScore);
				advQ10 = std::clamp<int32_t>(static_cast<int32_t>((diff * 1024LL) / denom), -1024, 1024);

				if (advQ10 >= 128)
					outcomeKind = 1;
				else if (advQ10 <= -128)
					outcomeKind = -1;
			}

			const int32_t baseStep = std::clamp<int32_t>((advQ10 * 24) / 1024, -24, 24);

			for (size_t ctx = 0u; ctx < V2BackpackNumContexts; ++ctx)
			{
				for (size_t p = 0u; p < V2BackpackNumPrimitives; ++p)
				{
					if (picks.TacPrimVisited[ctx][p] != 0u)
					{
						ApplyBiasUpdate(file.TacPrimBiasQ10[ctx][p], &file.TacPrimSamples[ctx][p], baseStep);
						tacUpdates++;
					}
				}

				for (size_t f = 0u; f < V2BackpackNumFracs; ++f)
				{
					if (picks.TacFracVisited[ctx][f] != 0u)
						ApplyBiasUpdate(file.TacFracBiasQ10[ctx][f], nullptr, baseStep);
				}

				for (size_t po = 0u; po < V2BackpackNumPostures; ++po)
				{
					if (picks.TacPostureVisited[ctx][po] != 0u)
						ApplyBiasUpdate(file.TacPostureBiasQ10[ctx][po], nullptr, baseStep);
				}

				for (size_t r = 0u; r < V2BackpackNumRoles; ++r)
				{
					if (picks.TacRoleVisited[ctx][r] != 0u)
						ApplyBiasUpdate(file.TacRoleBiasQ10[ctx][r], nullptr, baseStep);
				}

				for (size_t q = 0u; q < V2BackpackNumQueues; ++q)
				{
					for (size_t r = 0u; r < V2BackpackNumProdRoles; ++r)
					{
						if (picks.ProdRoleVisited[ctx][q][r] != 0u)
						{
							ApplyBiasUpdate(file.ProdRoleBiasQ10[ctx][q][r], &file.ProdRoleSamples[ctx][q][r], baseStep);
							prodUpdates++;
						}
					}
				}
			}

			for (size_t tb = 0u; tb < V2BackpackNumTypeBuckets; ++tb)
			{
				if (picks.ProdTypeVisited[tb] != 0u)
				{
					ApplyBiasUpdate(file.ProdTypeBiasQ10[tb], &file.ProdTypeSamples[tb], baseStep);
					prodUpdates++;
				}
			}

			file.MatchesCount++;

			if (outcomeKind > 0)
				file.WinsCount++;
			else if (outcomeKind < 0)
				file.LossesCount++;
			else
				file.DrawsCount++;

			updatedAnyHouse = true;
		}

		if (!updatedAnyHouse)
			return;

		file.TotalTacticalUpdates += tacUpdates;
		file.TotalProdUpdates += prodUpdates;
		file.LastMatchFrame = static_cast<uint32_t>(finalFrame);
		file.Flags |= V2BackpackFlagLearnedInSkirmish;
		file.BackpackFnv1a64 = ComputeFnv1a64(
			reinterpret_cast<const uint8_t*>(&file) + V2BackpackHeaderBytes,
			sizeof(V2BackpackFile) - V2BackpackHeaderBytes);
		file.Crc32 = ComputeCrc32(
			reinterpret_cast<const uint8_t*>(&file) + 24u,
			sizeof(V2BackpackFile) - 24u);

		CreateDirectoryA("Resources", nullptr);
		CreateDirectoryA("Resources\\AIv2", nullptr);
		CreateDirectoryA("AIv2", nullptr);

		const bool savedPrimary = AtomicSaveBackpackToPath(BackpackPrimaryPath, file);
		const bool savedMirror = AtomicSaveBackpackToPath(BackpackMirrorPath, file);

		Debug::Log("[NeuralAIv2] Backpack saved: matches=%u W/L/D=%u/%u/%u tacUpd=%u prodUpd=%u bpkFnv=%016llX (primary=%d mirror=%d).\n",
			file.MatchesCount,
			file.WinsCount,
			file.LossesCount,
			file.DrawsCount,
			tacUpdates,
			prodUpdates,
			static_cast<unsigned long long>(file.BackpackFnv1a64),
			savedPrimary ? 1 : 0,
			savedMirror ? 1 : 0);
	}

	bool IsBackpackActive() noexcept
	{
		return BpkState.Active && BpkState.Data != nullptr;
	}

	bool IsBackpackLearningEnabled() noexcept
	{
		return BpkState.Active && BpkState.LearningEnabled && BpkState.Picks != nullptr;
	}

	int16_t GetBackpackTacPrimBiasQ10(uint8_t ctx, uint8_t primId) noexcept
	{
		if (!BpkState.Active || !BpkState.Data || ctx >= V2BackpackNumContexts || primId >= V2BackpackNumPrimitives)
			return 0;

		return BpkState.Data->TacPrimBiasQ10[ctx][primId];
	}

	int16_t GetBackpackTacFracBiasQ10(uint8_t ctx, uint8_t fracId) noexcept
	{
		if (!BpkState.Active || !BpkState.Data || ctx >= V2BackpackNumContexts || fracId >= V2BackpackNumFracs)
			return 0;

		return BpkState.Data->TacFracBiasQ10[ctx][fracId];
	}

	int16_t GetBackpackTacPostureBiasQ10(uint8_t ctx, uint8_t postureId) noexcept
	{
		if (!BpkState.Active || !BpkState.Data || ctx >= V2BackpackNumContexts || postureId >= V2BackpackNumPostures)
			return 0;

		return BpkState.Data->TacPostureBiasQ10[ctx][postureId];
	}

	int16_t GetBackpackTacRoleBiasQ10(uint8_t ctx, uint8_t roleId) noexcept
	{
		if (!BpkState.Active || !BpkState.Data || ctx >= V2BackpackNumContexts || roleId >= V2BackpackNumRoles)
			return 0;

		return BpkState.Data->TacRoleBiasQ10[ctx][roleId];
	}

	int16_t GetBackpackProdRoleBiasQ10(uint8_t ctx, uint8_t queueId, uint8_t roleSlot) noexcept
	{
		if (!BpkState.Active || !BpkState.Data || ctx >= V2BackpackNumContexts
			|| queueId >= V2BackpackNumQueues || roleSlot >= V2BackpackNumProdRoles)
		{
			return 0;
		}

		return BpkState.Data->ProdRoleBiasQ10[ctx][queueId][roleSlot];
	}

	int16_t GetBackpackProdTypeBiasQ10(uint16_t typeBucket) noexcept
	{
		if (!BpkState.Active || !BpkState.Data || typeBucket >= V2BackpackNumTypeBuckets)
			return 0;

		return BpkState.Data->ProdTypeBiasQ10[typeBucket];
	}

	void RecordBackpackTacticalPick(
		int houseIdx,
		uint8_t ctx,
		uint8_t primId,
		uint8_t fracId,
		uint8_t postureId,
		uint16_t roleMask) noexcept
	{
		if (!BpkState.LearningEnabled || !BpkState.Picks)
			return;

		if (houseIdx < 0 || houseIdx >= static_cast<int>(MAX_HOUSES) || ctx >= V2BackpackNumContexts)
			return;

		HouseBackpackPicks& picks = (*BpkState.Picks)[static_cast<size_t>(houseIdx)];
		picks.HasAnyPick = true;

		if (primId < V2BackpackNumPrimitives)
			picks.TacPrimVisited[ctx][primId] = 1u;

		if (fracId < V2BackpackNumFracs)
			picks.TacFracVisited[ctx][fracId] = 1u;

		if (postureId < V2BackpackNumPostures)
			picks.TacPostureVisited[ctx][postureId] = 1u;

		for (size_t r = 0u; r < V2BackpackNumRoles; ++r)
		{
			if ((roleMask & static_cast<uint16_t>(1u << r)) != 0u)
				picks.TacRoleVisited[ctx][r] = 1u;
		}
	}

	void RecordBackpackProdPick(
		int houseIdx,
		uint8_t ctx,
		uint8_t queueId,
		uint8_t roleSlot,
		uint16_t typeBucket) noexcept
	{
		if (!BpkState.LearningEnabled || !BpkState.Picks)
			return;

		if (houseIdx < 0 || houseIdx >= static_cast<int>(MAX_HOUSES) || ctx >= V2BackpackNumContexts)
			return;

		HouseBackpackPicks& picks = (*BpkState.Picks)[static_cast<size_t>(houseIdx)];
		picks.HasAnyPick = true;

		if (queueId < V2BackpackNumQueues && roleSlot < V2BackpackNumProdRoles)
			picks.ProdRoleVisited[ctx][queueId][roleSlot] = 1u;

		if (typeBucket < V2BackpackNumTypeBuckets)
			picks.ProdTypeVisited[typeBucket] = 1u;
	}
}
