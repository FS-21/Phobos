#pragma once

#include "V2Bridge.h"
#include "V2Types.h"

#include <cstdint>

namespace NeuralAIv2
{
	// Resets commander per-house cadence, event cursors, and match-level static candidate caches
	void ResetCommanderForMatch(int32_t matchSerial) noexcept;

	// Releases cached candidate embeddings and loaded policy models on process shutdown
	void ShutdownCommander() noexcept;
}
