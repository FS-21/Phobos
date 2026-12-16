#include "V2IPC.h"

#include <Utilities/Debug.h>

#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>

namespace NeuralAIv2
{
	namespace
	{
		constexpr uint64_t Fnv64OffsetBasis = 14695981039346656037ULL;
		constexpr uint64_t Fnv64Prime = 1099511628211ULL;
		constexpr DWORD ShmSeqlockSpinMs = 50u;
		constexpr DWORD RolloutFullWaitMs = 2u;

		HANDLE ControlShmHandle = nullptr;
		const V2ControlShm* ControlShmView = nullptr;

		HANDLE RolloutShmHandle = nullptr;
		V2RolloutShmLayout* RolloutShmView = nullptr;

		HANDLE TelemetryShmHandle = nullptr;
		V2TelemetryShm* TelemetryShmView = nullptr;

		HANDLE ViewShmHandle = nullptr;
		const volatile uint32_t* ViewShmView = nullptr;
		int ViewShmSlot = -1;

		constexpr const char* ShmPrefixView = "Local\\PhobosAIv2_View_";

		uint32_t UpdateCrc32Raw(uint32_t crc, const void* pData, size_t len) noexcept
		{
			if (!pData || len == 0)
				return crc;

			const uint8_t* pBytes = static_cast<const uint8_t*>(pData);

			for (size_t i = 0; i < len; ++i)
			{
				crc ^= static_cast<uint32_t>(pBytes[i]);

				for (int bit = 0; bit < 8; ++bit)
				{
					const uint32_t mask = static_cast<uint32_t>(-static_cast<int32_t>(crc & 1u));
					crc = (crc >> 1) ^ (0xEDB88320u & mask);
				}
			}

			return crc;
		}

		bool WaitForEvenSeqNo(const volatile uint32_t& seqRef, DWORD maxWaitMs, uint32_t& outSeq) noexcept
		{
			const DWORD startTick = GetTickCount();

			for (;;)
			{
				const uint32_t seq = seqRef;
				std::atomic_thread_fence(std::memory_order_acquire);

				if ((seq & 1u) == 0u)
				{
					outSeq = seq;
					return true;
				}

				if ((GetTickCount() - startTick) >= maxWaitMs)
					return false;

				SwitchToThread();
			}
		}

		void CloseViewShm() noexcept
		{
			if (ViewShmView)
			{
				UnmapViewOfFile(const_cast<const uint32_t*>(ViewShmView));
				ViewShmView = nullptr;
			}

			if (ViewShmHandle)
			{
				CloseHandle(ViewShmHandle);
				ViewShmHandle = nullptr;
			}

			ViewShmSlot = -1;
		}

		void CloseControlShm() noexcept
		{
			if (ControlShmView)
			{
				UnmapViewOfFile(ControlShmView);
				ControlShmView = nullptr;
			}

			if (ControlShmHandle)
			{
				CloseHandle(ControlShmHandle);
				ControlShmHandle = nullptr;
			}
		}

		void CloseRolloutShm() noexcept
		{
			if (RolloutShmView)
			{
				UnmapViewOfFile(RolloutShmView);
				RolloutShmView = nullptr;
			}

			if (RolloutShmHandle)
			{
				CloseHandle(RolloutShmHandle);
				RolloutShmHandle = nullptr;
			}
		}

		void CloseTelemetryShm() noexcept
		{
			if (TelemetryShmView)
			{
				UnmapViewOfFile(TelemetryShmView);
				TelemetryShmView = nullptr;
			}

			if (TelemetryShmHandle)
			{
				CloseHandle(TelemetryShmHandle);
				TelemetryShmHandle = nullptr;
			}
		}
	}

	uint64_t ComputeFnv1a64(const void* pData, size_t len) noexcept
	{
		uint64_t hash = Fnv64OffsetBasis;

		if (!pData || len == 0)
			return hash;

		const uint8_t* pBytes = static_cast<const uint8_t*>(pData);

		for (size_t i = 0; i < len; ++i)
		{
			hash ^= static_cast<uint64_t>(pBytes[i]);
			hash *= Fnv64Prime;
		}

		return hash;
	}

	uint32_t ComputeCrc32(const void* pData, size_t len, uint32_t init) noexcept
	{
		return UpdateCrc32Raw(init, pData, len) ^ 0xFFFFFFFFu;
	}

	uint32_t ComputeControlHeaderCrc32(const V2ControlShm& ctrl) noexcept
	{
		const uint8_t* pBytes = reinterpret_cast<const uint8_t*>(&ctrl);
		constexpr size_t crcOffset = offsetof(V2ControlShm, HeaderCrc32);
		constexpr size_t tailOffset = crcOffset + sizeof(uint32_t);
		constexpr size_t tailLen = sizeof(V2ControlShm) - tailOffset;

		uint32_t state = 0xFFFFFFFFu;
		state = UpdateCrc32Raw(state, pBytes, crcOffset);
		state = UpdateCrc32Raw(state, pBytes + tailOffset, tailLen);

		return state ^ 0xFFFFFFFFu;
	}

	bool OpenControlShm(int slotIndex, V2ControlShm& outSnapshot) noexcept
	{
		CloseControlShm();
		std::memset(&outSnapshot, 0, sizeof(V2ControlShm));

		if (slotIndex < 0 || slotIndex > 63)
			return false;

		char shmName[96] {};
		std::snprintf(shmName, sizeof(shmName), "%s%d", SHM_PREFIX_CONTROL, slotIndex);

		HANDLE hMapping = OpenFileMappingA(FILE_MAP_READ, FALSE, shmName);

		if (!hMapping)
			return false;

		const V2ControlShm* pView = static_cast<const V2ControlShm*>(
			MapViewOfFile(hMapping, FILE_MAP_READ, 0, 0, sizeof(V2ControlShm)));

		if (!pView)
		{
			CloseHandle(hMapping);
			return false;
		}

		bool stableRead = false;
		V2ControlShm localCopy {};

		for (int attempt = 0; attempt < 8; ++attempt)
		{
			uint32_t seqBefore = 0u;

			if (!WaitForEvenSeqNo(pView->SeqNo, ShmSeqlockSpinMs, seqBefore))
				break;

			std::memcpy(&localCopy, const_cast<const void*>(static_cast<const volatile void*>(pView)), sizeof(V2ControlShm));
			std::atomic_thread_fence(std::memory_order_acquire);

			if (pView->SeqNo == seqBefore)
			{
				stableRead = true;
				break;
			}
		}

		if (!stableRead)
		{
			Debug::Log("[NeuralAIv2] Control SHM %s seqlock unstable; ignoring.\n", shmName);
			UnmapViewOfFile(pView);
			CloseHandle(hMapping);
			return false;
		}

		if (std::memcmp(localCopy.Magic, "PHV2CTL\0", 8) != 0
			|| localCopy.AbiVersion != SHM_ABI_VERSION
			|| localCopy.TotalBytes != sizeof(V2ControlShm))
		{
			Debug::Log("[NeuralAIv2] Control SHM %s header mismatch (abi=%u bytes=%u).\n",
				shmName, localCopy.AbiVersion, localCopy.TotalBytes);
			UnmapViewOfFile(pView);
			CloseHandle(hMapping);
			return false;
		}

		if (localCopy.HeaderCrc32 != 0u)
		{
			const uint32_t computedCrc = ComputeControlHeaderCrc32(localCopy);

			if (computedCrc != localCopy.HeaderCrc32)
			{
				Debug::Log("[NeuralAIv2] Control SHM %s CRC mismatch (expected=%08X got=%08X).\n",
					shmName, localCopy.HeaderCrc32, computedCrc);
				UnmapViewOfFile(pView);
				CloseHandle(hMapping);
				return false;
			}
		}

		ControlShmHandle = hMapping;
		ControlShmView = pView;
		outSnapshot = localCopy;

		return true;
	}

	uint8_t PollControlStopRequested() noexcept
	{
		if (!ControlShmView)
			return 0u;

		std::atomic_thread_fence(std::memory_order_acquire);
		return ControlShmView->StopRequested;
	}

	uint8_t PollControlViewRequestMode() noexcept
	{
		if (!ControlShmView)
			return 0u;

		std::atomic_thread_fence(std::memory_order_acquire);
		return ControlShmView->ViewRequestMode;
	}

	bool LoadBrainsFromShm(int slotIndex, V2BrainSlotBuffer outSlots[2]) noexcept
	{
		outSlots[0] = V2BrainSlotBuffer {};
		outSlots[1] = V2BrainSlotBuffer {};

		if (slotIndex < 0 || slotIndex > 63)
			return false;

		char shmName[96] {};
		std::snprintf(shmName, sizeof(shmName), "%s%d", SHM_PREFIX_BRAIN, slotIndex);

		HANDLE hMapping = OpenFileMappingA(FILE_MAP_READ, FALSE, shmName);

		if (!hMapping)
			return false;

		bool loadedAny = false;

		for (int attempt = 0; attempt < 4; ++attempt)
		{
			const V2BrainShmHeader* pHdrView = static_cast<const V2BrainShmHeader*>(
				MapViewOfFile(hMapping, FILE_MAP_READ, 0, 0, sizeof(V2BrainShmHeader)));

			if (!pHdrView)
				break;

			uint32_t seqBefore = 0u;
			const bool evenSeq = WaitForEvenSeqNo(pHdrView->WriteSeq, ShmSeqlockSpinMs, seqBefore);
			V2BrainShmHeader hdrCopy {};

			if (evenSeq)
			{
				std::memcpy(&hdrCopy, const_cast<const void*>(static_cast<const volatile void*>(pHdrView)),
					sizeof(V2BrainShmHeader));
				std::atomic_thread_fence(std::memory_order_acquire);
			}

			const bool headerStable = evenSeq && (pHdrView->WriteSeq == seqBefore);
			UnmapViewOfFile(pHdrView);

			if (!headerStable)
				continue;

			if (std::memcmp(hdrCopy.Magic, "PHV2BMEM", 8) != 0
				|| hdrCopy.AbiVersion != SHM_ABI_VERSION
				|| hdrCopy.HeaderBytes != sizeof(V2BrainShmHeader)
				|| hdrCopy.TotalMappedBytes < sizeof(V2BrainShmHeader)
				|| hdrCopy.TotalMappedBytes > MAX_BRAIN_SHM_BYTES)
			{
				Debug::Log("[NeuralAIv2] Brain SHM %s invalid header (abi=%u mapped=%u).\n",
					shmName, hdrCopy.AbiVersion, hdrCopy.TotalMappedBytes);
				break;
			}

			const uint8_t* pFullView = static_cast<const uint8_t*>(
				MapViewOfFile(hMapping, FILE_MAP_READ, 0, 0, hdrCopy.TotalMappedBytes));

			if (!pFullView)
				break;

			const V2BrainShmHeader* pFullHdr = reinterpret_cast<const V2BrainShmHeader*>(pFullView);
			V2BrainSlotBuffer candidateSlots[2] {};
			bool boundsValid = true;

			for (int s = 0; s < 2; ++s)
			{
				const uint32_t slotOff = hdrCopy.SlotOffset[s];
				const uint32_t slotSize = hdrCopy.SlotSize[s];

				if (slotSize == 0u || slotOff == 0u)
					continue;

				if (slotOff < sizeof(V2BrainShmHeader)
					|| slotSize > MAX_BRAIN_BYTES
					|| (static_cast<uint64_t>(slotOff) + static_cast<uint64_t>(slotSize)) > hdrCopy.TotalMappedBytes)
				{
					boundsValid = false;
					break;
				}

				candidateSlots[s].Bytes.resize(slotSize);
				std::memcpy(candidateSlots[s].Bytes.data(), pFullView + slotOff, slotSize);
				candidateSlots[s].BrainGen = hdrCopy.BrainGen[s];
				candidateSlots[s].Fnv1a64 = hdrCopy.SlotFnv1a64[s];
				candidateSlots[s].StepNum = hdrCopy.SlotStepNum[s];
				candidateSlots[s].Format = hdrCopy.SlotFormat[s];
				std::memcpy(candidateSlots[s].Tag, hdrCopy.SlotTag[s], sizeof(candidateSlots[s].Tag));
				candidateSlots[s].Tag[sizeof(candidateSlots[s].Tag) - 1] = '\0';
				candidateSlots[s].Loaded = true;
			}

			std::atomic_thread_fence(std::memory_order_acquire);
			const bool seqUnchanged = (pFullHdr->WriteSeq == seqBefore);
			UnmapViewOfFile(pFullView);

			if (!seqUnchanged)
				continue;

			if (!boundsValid)
			{
				Debug::Log("[NeuralAIv2] Brain SHM %s slot offsets exceed mapped size.\n", shmName);
				break;
			}

			bool hashValid = true;

			for (int s = 0; s < 2; ++s)
			{
				if (!candidateSlots[s].Loaded)
					continue;

				const uint64_t actualHash = ComputeFnv1a64(candidateSlots[s].Bytes.data(), candidateSlots[s].Bytes.size());

				if (candidateSlots[s].Fnv1a64 != 0ULL && actualHash != candidateSlots[s].Fnv1a64)
				{
					Debug::Log("[NeuralAIv2] Brain SHM %s slot %d FNV1a64 mismatch (expected=%016llX got=%016llX).\n",
						shmName, s, candidateSlots[s].Fnv1a64, actualHash);
					hashValid = false;
					break;
				}

				candidateSlots[s].Fnv1a64 = actualHash;
			}

			if (!hashValid)
				break;

			for (int s = 0; s < 2; ++s)
			{
				if (candidateSlots[s].Loaded)
				{
					outSlots[s] = std::move(candidateSlots[s]);
					loadedAny = true;
				}
			}

			break;
		}

		CloseHandle(hMapping);

		return loadedAny;
	}

	bool LoadBrainFromFile(const char* pPath, V2BrainSlotBuffer& outSlot) noexcept
	{
		outSlot = V2BrainSlotBuffer {};

		if (!pPath || !pPath[0])
			return false;

		HANDLE hFile = CreateFileA(
			pPath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

		if (hFile == INVALID_HANDLE_VALUE)
			return false;

		LARGE_INTEGER fileSize {};

		if (!GetFileSizeEx(hFile, &fileSize)
			|| fileSize.QuadPart < 128LL
			|| fileSize.QuadPart > static_cast<LONGLONG>(MAX_BRAIN_BYTES))
		{
			CloseHandle(hFile);
			return false;
		}

		const size_t totalBytes = static_cast<size_t>(fileSize.QuadPart);
		std::vector<uint8_t> buffer(totalBytes);
		DWORD bytesRead = 0u;
		const BOOL readOk = ReadFile(hFile, buffer.data(), static_cast<DWORD>(totalBytes), &bytesRead, nullptr);
		CloseHandle(hFile);

		if (!readOk || bytesRead != totalBytes)
			return false;

		if (std::memcmp(buffer.data(), "PHV2BRN\0", 8) != 0)
			return false;

		uint32_t version = 0u;
		std::memcpy(&version, buffer.data() + 8, sizeof(uint32_t));

		outSlot.Fnv1a64 = ComputeFnv1a64(buffer.data(), buffer.size());
		outSlot.Bytes = std::move(buffer);
		outSlot.BrainGen = 0ULL;
		outSlot.StepNum = 0u;
		outSlot.Format = static_cast<uint8_t>(version <= 255u ? version : 0u);
		std::snprintf(outSlot.Tag, sizeof(outSlot.Tag), "disk");
		outSlot.Loaded = true;

		return true;
	}

	bool OpenOrCreateRolloutShm(int slotIndex, const V2RolloutInitParams& params) noexcept
	{
		CloseRolloutShm();

		if (slotIndex < 0 || slotIndex > 63)
			return false;

		char shmName[96] {};
		std::snprintf(shmName, sizeof(shmName), "%s%d", SHM_PREFIX_ROLLOUT, slotIndex);

		HANDLE hMapping = CreateFileMappingA(
			INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, ROLLOUT_SHM_TOTAL_BYTES, shmName);

		if (!hMapping)
			return false;

		V2RolloutShmLayout* pView = static_cast<V2RolloutShmLayout*>(
			MapViewOfFile(hMapping, FILE_MAP_ALL_ACCESS, 0, 0, ROLLOUT_SHM_TOTAL_BYTES));

		if (!pView)
		{
			CloseHandle(hMapping);
			return false;
		}

		std::memset(&pView->Header, 0, sizeof(V2RolloutHeader));
		std::memset(&pView->Outcomes, 0, sizeof(pView->Outcomes));

		std::memcpy(pView->Header.Magic, "PHV2RLO\0", 8);
		pView->Header.AbiVersion = SHM_ABI_VERSION;
		pView->Header.TotalShmBytes = ROLLOUT_SHM_TOTAL_BYTES;
		pView->Header.StepBytes = sizeof(V2RolloutStep);
		pView->Header.StepCapacity = ROLLOUT_CAPACITY;
		pView->Header.MatchId = params.MatchId;
		pView->Header.SlotIndex = params.SlotIndex;
		pView->Header.ProcessId = GetCurrentProcessId();
		pView->Header.ScenarioId = params.ScenarioId;
		pView->Header.RulesSignature = params.RulesSignature;
		pView->Header.FeatureSchemaHash = params.FeatureSchemaHash;
		pView->Header.BrainFnv1a64[0] = params.BrainFnv1a64[0];
		pView->Header.BrainFnv1a64[1] = params.BrainFnv1a64[1];
		pView->Header.BrainGen[0] = params.BrainGen[0];
		pView->Header.BrainGen[1] = params.BrainGen[1];
		pView->Header.MatchSeed = params.MatchSeed;
		pView->Header.TypeTableOffset = ROLLOUT_TYPE_TABLE_OFFSET;
		pView->Header.TypeTableCount = 0u;
		pView->Header.OutcomesOffset = ROLLOUT_OUTCOMES_OFFSET;
		pView->Header.FatesOffset = ROLLOUT_FATES_OFFSET;
		pView->Header.FatesCapacity = MAX_FATE_RECORDS;
		pView->Header.StepsOffset = ROLLOUT_STEPS_OFFSET;
		pView->Header.WinnerPolicySlot = 255u;
		pView->Header.WinnerHouseIdx = 255u;
		std::memcpy(pView->Header.MatchToken, params.MatchToken, sizeof(pView->Header.MatchToken));
		std::memcpy(pView->Header.MapName, params.MapName, sizeof(pView->Header.MapName));

		std::atomic_thread_fence(std::memory_order_release);
		pView->Header.WriteIndex = 0u;
		pView->Header.ReadIndex = 0u;
		pView->Header.DroppedSteps = 0u;
		pView->Header.FateWriteCount = 0u;
		pView->Header.MatchFinished = 0u;

		RolloutShmHandle = hMapping;
		RolloutShmView = pView;

		return true;
	}

	bool IsRolloutOpen() noexcept
	{
		return RolloutShmView != nullptr;
	}

	uint32_t GetRolloutStepsWritten() noexcept
	{
		if (!RolloutShmView)
			return 0u;

		return RolloutShmView->Header.WriteIndex;
	}

	bool PushRolloutStep(const V2RolloutStep& step) noexcept
	{
		if (!RolloutShmView)
			return false;

		V2RolloutHeader& hdr = RolloutShmView->Header;
		const uint32_t writeIdx = hdr.WriteIndex;
		uint32_t readIdx = hdr.ReadIndex;
		std::atomic_thread_fence(std::memory_order_acquire);

		if ((writeIdx - readIdx) >= ROLLOUT_CAPACITY)
		{
			// Only yield when a live consumer is actively draining the ring
			if (readIdx > 0u)
			{
				const DWORD startTick = GetTickCount();

				while ((writeIdx - readIdx) >= ROLLOUT_CAPACITY && (GetTickCount() - startTick) < RolloutFullWaitMs)
				{
					SwitchToThread();
					readIdx = hdr.ReadIndex;
					std::atomic_thread_fence(std::memory_order_acquire);
				}
			}

			if ((writeIdx - readIdx) >= ROLLOUT_CAPACITY)
			{
				hdr.DroppedSteps = hdr.DroppedSteps + 1u;
				return false;
			}
		}

		const uint32_t ringSlot = writeIdx & (ROLLOUT_CAPACITY - 1u);
		std::memcpy(&RolloutShmView->Steps[ringSlot], &step, sizeof(V2RolloutStep));
		std::atomic_thread_fence(std::memory_order_release);
		hdr.WriteIndex = writeIdx + 1u;

		return true;
	}

	void WriteRolloutTypeEntry(uint32_t index, const V2TypeTraitEntry& entry) noexcept
	{
		if (!RolloutShmView || index >= MAX_TYPE_TABLE)
			return;

		std::memcpy(&RolloutShmView->TypeTable[index], &entry, sizeof(V2TypeTraitEntry));
	}

	void CommitRolloutTypeTable(uint32_t count, const uint16_t typeCounts[4]) noexcept
	{
		if (!RolloutShmView)
			return;

		RolloutShmView->Header.TypeTableCount = std::min(count, MAX_TYPE_TABLE);

		for (int i = 0; i < 4; ++i)
			RolloutShmView->Header.TypeCounts[i] = typeCounts[i];

		std::atomic_thread_fence(std::memory_order_release);
	}

	void WriteRolloutOutcome(uint32_t activeSlot, const V2RolloutOutcome& outcome) noexcept
	{
		if (!RolloutShmView || activeSlot >= 8u)
			return;

		std::memcpy(&RolloutShmView->Outcomes[activeSlot], &outcome, sizeof(V2RolloutOutcome));
	}

	void WriteRolloutFate(uint32_t index, const V2UnitFateRecord& fate) noexcept
	{
		if (!RolloutShmView || index >= MAX_FATE_RECORDS)
			return;

		std::memcpy(&RolloutShmView->Fates[index], &fate, sizeof(V2UnitFateRecord));
	}

	void FinalizeRollout(uint32_t finalFrame, V2EndReason endReason, uint8_t activeHouses,
		uint8_t winnerPolicySlot, uint8_t winnerHouseIdx, uint32_t fateCount) noexcept
	{
		if (!RolloutShmView)
			return;

		V2RolloutHeader& hdr = RolloutShmView->Header;
		hdr.FateWriteCount = std::min(fateCount, MAX_FATE_RECORDS);
		hdr.FinalFrame = finalFrame;
		hdr.EndReason = static_cast<uint8_t>(endReason);
		hdr.ActiveHouses = std::min<uint8_t>(activeHouses, 8u);
		hdr.WinnerPolicySlot = winnerPolicySlot;
		hdr.WinnerHouseIdx = winnerHouseIdx;

		std::atomic_thread_fence(std::memory_order_release);
		hdr.MatchFinished = 1u;
	}

	bool OpenOrCreateTelemetryShm(int slotIndex) noexcept
	{
		CloseTelemetryShm();

		if (slotIndex < 0 || slotIndex > 63)
			return false;

		char shmName[96] {};
		std::snprintf(shmName, sizeof(shmName), "%s%d", SHM_PREFIX_TELEMETRY, slotIndex);

		HANDLE hMapping = CreateFileMappingA(
			INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(V2TelemetryShm), shmName);

		if (!hMapping)
			return false;

		V2TelemetryShm* pView = static_cast<V2TelemetryShm*>(
			MapViewOfFile(hMapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(V2TelemetryShm)));

		if (!pView)
		{
			CloseHandle(hMapping);
			return false;
		}

		std::memset(pView, 0, sizeof(V2TelemetryShm));
		std::memcpy(pView->Magic, "PHV2TEL\0", 8);
		pView->AbiVersion = SHM_ABI_VERSION;
		pView->SlotIndex = static_cast<uint32_t>(slotIndex);
		pView->ProcessId = GetCurrentProcessId();
		pView->WinnerPolicySlot = 255u;

		std::atomic_thread_fence(std::memory_order_release);
		pView->SeqNo = 0u;

		TelemetryShmHandle = hMapping;
		TelemetryShmView = pView;

		return true;
	}

	bool IsTelemetryOpen() noexcept
	{
		return TelemetryShmView != nullptr;
	}

	void PublishTelemetry(const V2TelemetrySnapshot& snap, const char* pJson, uint32_t jsonLen) noexcept
	{
		if (!TelemetryShmView)
			return;

		V2TelemetryShm& shm = *TelemetryShmView;
		uint32_t baseSeq = shm.SeqNo;

		if ((baseSeq & 1u) != 0u)
			baseSeq++;

		shm.SeqNo = baseSeq + 1u;
		std::atomic_thread_fence(std::memory_order_release);

		std::memcpy(shm.Magic, "PHV2TEL\0", 8);
		shm.AbiVersion = SHM_ABI_VERSION;
		shm.SlotIndex = snap.SlotIndex;
		shm.ProcessId = GetCurrentProcessId();
		shm.MatchId = snap.MatchId;
		shm.Frame = snap.Frame;
		shm.MaxFrames = snap.MaxFrames;
		shm.MeasuredFps = snap.MeasuredFps;
		shm.AvgInferenceUs = snap.AvgInferenceUs;
		shm.P99InferenceUs = snap.P99InferenceUs;
		shm.RolloutStepsWritten = snap.RolloutStepsWritten;
		shm.Finished = snap.Finished;
		shm.EndReason = snap.EndReason;
		shm.WinnerPolicySlot = snap.WinnerPolicySlot;
		shm.ScenarioId = snap.ScenarioId;
		shm.BrainRefusalCode[0] = snap.BrainRefusalCode[0];
		shm.BrainRefusalCode[1] = snap.BrainRefusalCode[1];
		shm.RuntimeErrorCode[0] = snap.RuntimeErrorCode[0];
		shm.RuntimeErrorCode[1] = snap.RuntimeErrorCode[1];
		shm.BrainFnv1a64[0] = snap.BrainFnv1a64[0];
		shm.BrainFnv1a64[1] = snap.BrainFnv1a64[1];

		constexpr uint32_t maxPayload = static_cast<uint32_t>(sizeof(shm.JsonPayload)) - 1u;
		const uint32_t copyLen = (pJson && jsonLen > 0u) ? std::min(jsonLen, maxPayload) : 0u;
		shm.JsonLen = copyLen;

		if (copyLen > 0u)
			std::memcpy(shm.JsonPayload, pJson, copyLen);

		shm.JsonPayload[copyLen] = '\0';

		std::atomic_thread_fence(std::memory_order_release);
		shm.SeqNo = baseSeq + 2u;
	}

	uint32_t PollViewRequest(int slotIndex) noexcept
	{
		if (slotIndex < 0 || slotIndex > 63)
			return 0u;

		if (ViewShmView && ViewShmSlot != slotIndex)
			CloseViewShm();

		if (!ViewShmView)
		{
			char shmName[96] {};
			std::snprintf(shmName, sizeof(shmName), "%s%d", ShmPrefixView, slotIndex);

			HANDLE hMapping = OpenFileMappingA(FILE_MAP_READ, FALSE, shmName);

			if (!hMapping)
				return 0u;

			const void* pView = MapViewOfFile(hMapping, FILE_MAP_READ, 0, 0, sizeof(uint32_t));

			if (!pView)
			{
				CloseHandle(hMapping);
				return 0u;
			}

			ViewShmHandle = hMapping;
			ViewShmView = static_cast<const volatile uint32_t*>(pView);
			ViewShmSlot = slotIndex;
		}

		std::atomic_thread_fence(std::memory_order_acquire);
		return *ViewShmView;
	}

	void CloseAllIpc() noexcept
	{
		CloseViewShm();
		CloseControlShm();
		CloseRolloutShm();
		CloseTelemetryShm();
	}
}
