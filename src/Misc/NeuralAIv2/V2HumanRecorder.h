#pragma once

#include "V2Types.h"

#include <cstdint>

class HouseClass;
class TechnoClass;

namespace NeuralAIv2
{
	// Strictly const, zero-mutation Human Match Recorder for Trainer v2 Launch Game (PHV2REC v1).
	// Activates ONLY when PHOBOS_V2_RECORD_HUMAN=1 with valid PHOBOS_V2_RECORD_TOKEN and PHOBOS_V2_RECORD_DIR.
	// Uses isolated private vision/spatial/event state and a wait-free SPSC ring to a background disk writer thread.

	void StartHumanRecorder() noexcept;
	void StopHumanRecorder(uint8_t matchOutcome = 0u) noexcept;
	void StopHumanRecorderWithWinner(int winnerHouseIdx) noexcept;
	void OnHumanRecorderSavedGameLoaded() noexcept;
	void OnHumanRecorderMapReshroud(const HouseClass* pHouse = nullptr) noexcept;
	void OnHumanRecorderRevealWarhead(const HouseClass* pHouse, const CoordStruct& coords, int radius) noexcept;
	void OnHumanRecorderHarvestIncome(const HouseClass* pHouse, int money) noexcept;
	void OnHumanRecorderTechnoDestroyed(const TechnoClass* pVictim, const TechnoClass* pKiller) noexcept;
	void SampleHumanRecorderFrameConst() noexcept;
	bool IsHumanRecorderActive() noexcept;
}
