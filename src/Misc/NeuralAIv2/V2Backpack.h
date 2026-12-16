#pragma once

#include "V2Types.h"

#include <cstddef>
#include <cstdint>

class HouseClass;

namespace NeuralAIv2
{
	inline constexpr uint32_t V2BackpackVersion = 1u;
	inline constexpr uint32_t V2BackpackTotalBytes = 16384u;
	inline constexpr uint32_t V2BackpackHeaderBytes = 128u;
	inline constexpr size_t V2BackpackNumContexts = 32u;
	inline constexpr size_t V2BackpackNumPrimitives = 12u;
	inline constexpr size_t V2BackpackNumFracs = 4u;
	inline constexpr size_t V2BackpackNumPostures = 4u;
	inline constexpr size_t V2BackpackNumRoles = 14u;
	inline constexpr size_t V2BackpackNumQueues = 5u;
	inline constexpr size_t V2BackpackNumProdRoles = 16u;
	inline constexpr size_t V2BackpackProdRoleWaitSave = 15u;
	inline constexpr size_t V2BackpackNumTypeBuckets = 512u;
	inline constexpr int16_t V2BackpackMaxBiasQ10 = 512;

	inline constexpr uint32_t V2BackpackFlagLearnedInSkirmish = 1u << 0;
	inline constexpr uint32_t V2BackpackFlagSharedCopy = 1u << 1;

#pragma pack(push, 1)
	struct V2BackpackFile
	{
		// Header (128 bytes)
		char Magic[8];
		uint32_t Version;
		uint32_t TotalBytes;
		uint32_t HeaderBytes;
		uint32_t Crc32;
		uint64_t LineageId;
		uint64_t BaseBrainFnv1a64;
		uint64_t BaseBrainGen;
		uint64_t RulesSignature;
		uint64_t BackpackFnv1a64;
		uint32_t MatchesCount;
		uint32_t WinsCount;
		uint32_t LossesCount;
		uint32_t DrawsCount;
		uint32_t TotalTacticalUpdates;
		uint32_t TotalProdUpdates;
		uint32_t LastMatchFrame;
		uint32_t Flags;
		uint8_t ReservedHeader[32];

		// Payload (16,256 bytes)
		int16_t TacPrimBiasQ10[V2BackpackNumContexts][V2BackpackNumPrimitives];
		int16_t TacFracBiasQ10[V2BackpackNumContexts][V2BackpackNumFracs];
		int16_t TacPostureBiasQ10[V2BackpackNumContexts][V2BackpackNumPostures];
		int16_t TacRoleBiasQ10[V2BackpackNumContexts][V2BackpackNumRoles];
		int16_t ProdRoleBiasQ10[V2BackpackNumContexts][V2BackpackNumQueues][V2BackpackNumProdRoles];
		int16_t ProdTypeBiasQ10[V2BackpackNumTypeBuckets];
		uint16_t TacPrimSamples[V2BackpackNumContexts][V2BackpackNumPrimitives];
		uint16_t ProdRoleSamples[V2BackpackNumContexts][V2BackpackNumQueues][V2BackpackNumProdRoles];
		uint16_t ProdTypeSamples[V2BackpackNumTypeBuckets];
		uint8_t ReservedPayload[1024];
	};
#pragma pack(pop)

	static_assert(sizeof(V2BackpackFile) == 16384u);
	static_assert(offsetof(V2BackpackFile, Magic) == 0u);
	static_assert(offsetof(V2BackpackFile, Version) == 8u);
	static_assert(offsetof(V2BackpackFile, TotalBytes) == 12u);
	static_assert(offsetof(V2BackpackFile, HeaderBytes) == 16u);
	static_assert(offsetof(V2BackpackFile, Crc32) == 20u);
	static_assert(offsetof(V2BackpackFile, LineageId) == 24u);
	static_assert(offsetof(V2BackpackFile, BaseBrainFnv1a64) == 32u);
	static_assert(offsetof(V2BackpackFile, BaseBrainGen) == 40u);
	static_assert(offsetof(V2BackpackFile, RulesSignature) == 48u);
	static_assert(offsetof(V2BackpackFile, BackpackFnv1a64) == 56u);
	static_assert(offsetof(V2BackpackFile, MatchesCount) == 64u);
	static_assert(offsetof(V2BackpackFile, WinsCount) == 68u);
	static_assert(offsetof(V2BackpackFile, LossesCount) == 72u);
	static_assert(offsetof(V2BackpackFile, DrawsCount) == 76u);
	static_assert(offsetof(V2BackpackFile, TotalTacticalUpdates) == 80u);
	static_assert(offsetof(V2BackpackFile, TotalProdUpdates) == 84u);
	static_assert(offsetof(V2BackpackFile, LastMatchFrame) == 88u);
	static_assert(offsetof(V2BackpackFile, Flags) == 92u);
	static_assert(offsetof(V2BackpackFile, ReservedHeader) == 96u);
	static_assert(offsetof(V2BackpackFile, TacPrimBiasQ10) == 128u);
	static_assert(offsetof(V2BackpackFile, TacFracBiasQ10) == 896u);
	static_assert(offsetof(V2BackpackFile, TacPostureBiasQ10) == 1152u);
	static_assert(offsetof(V2BackpackFile, TacRoleBiasQ10) == 1408u);
	static_assert(offsetof(V2BackpackFile, ProdRoleBiasQ10) == 2304u);
	static_assert(offsetof(V2BackpackFile, ProdTypeBiasQ10) == 7424u);
	static_assert(offsetof(V2BackpackFile, TacPrimSamples) == 8448u);
	static_assert(offsetof(V2BackpackFile, ProdRoleSamples) == 9216u);
	static_assert(offsetof(V2BackpackFile, ProdTypeSamples) == 14336u);
	static_assert(offsetof(V2BackpackFile, ReservedPayload) == 15360u);

	// Pure-integer context and type-bucket hashing matching Python and Rust 1:1
	uint8_t ComputeBackpackContext(int32_t frame, int32_t ownSideIndex, bool aheadInNetWorth) noexcept;
	uint16_t ComputeBackpackTypeHash512(const char* pTypeId) noexcept;

	// Lifecycle management invoked from V2Lifecycle
	void ResetBackpackState() noexcept;
	void LoadBackpackForMatch(
		bool headlessMode,
		uint64_t loadedBrainFnv1a64,
		uint64_t loadedBrainGen,
		uint64_t rulesSignature,
		int32_t matchSerial) noexcept;
	void FinalizeBackpackOnMatchEnd(
		int32_t finalFrame,
		uint8_t winnerHouseIdx,
		const bool* pHouseAssignedToV2,
		const int32_t* pHouseScores) noexcept;

	// Fast read-only bias lookups used during V2Commander inference (< 0.5 us)
	bool IsBackpackActive() noexcept;
	bool IsBackpackLearningEnabled() noexcept;
	int16_t GetBackpackTacPrimBiasQ10(uint8_t ctx, uint8_t primId) noexcept;
	int16_t GetBackpackTacFracBiasQ10(uint8_t ctx, uint8_t fracId) noexcept;
	int16_t GetBackpackTacPostureBiasQ10(uint8_t ctx, uint8_t postureId) noexcept;
	int16_t GetBackpackTacRoleBiasQ10(uint8_t ctx, uint8_t roleId) noexcept;
	int16_t GetBackpackProdRoleBiasQ10(uint8_t ctx, uint8_t queueId, uint8_t roleSlot) noexcept;
	int16_t GetBackpackProdTypeBiasQ10(uint16_t typeBucket) noexcept;

	// Match-local pick recording for Skirmish end-of-match learning (no-op in MP or headless)
	void RecordBackpackTacticalPick(
		int houseIdx,
		uint8_t ctx,
		uint8_t primId,
		uint8_t fracId,
		uint8_t postureId,
		uint16_t roleMask) noexcept;
	void RecordBackpackProdPick(
		int houseIdx,
		uint8_t ctx,
		uint8_t queueId,
		uint8_t roleSlot,
		uint16_t typeBucket) noexcept;
}
